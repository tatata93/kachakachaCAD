#include "kachakacha/kernel/OcctContactStopDetail.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctShapeCache.h"

#include <BRepAdaptor_Surface.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepTools.hxx>
#include <IntCurvesFace_ShapeIntersector.hxx>
#include <Precision.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Shape.hxx>
#include <gp_Lin.hxx>
#include <gp_Pnt2d.hxx>

#include <algorithm>
#include <cmath>
#include <memory>
#include <numeric>

namespace kachakacha::v2::kernel::detail {
namespace {

struct StopProbe {
    IntCurvesFace_ShapeIntersector hits;
    std::unique_ptr<BRepClass3d_SolidClassifier> solid;
    TopoDS_Shape shape;
    bool nearStart{};
};

std::optional<double> FirstHit(StopProbe& target, const gp_Lin& ray, double limit, double tolerance)
{
    target.hits.Perform(ray, -tolerance / 16., limit);
    if (!target.hits.IsDone()) return {};
    if (!target.solid) {
        for (int index = 1; index <= target.hits.NbPnt(); ++index) {
            const auto distance = target.hits.WParameter(index);
            // Existing sheets that touch the source at the start do not
            // intercept positive travel. The finite plane being split has
            // an explicit band for start-level contact.
            if (distance > tolerance) return distance;
            if (target.nearStart && distance >= 0.) return 0.;
        }
        return limit;
    }

    double begin = 0.;
    for (int index = 1; index <= target.hits.NbPnt() + 1; ++index) {
        const auto end = index <= target.hits.NbPnt() ? target.hits.WParameter(index) : limit;
        if (end - begin <= tolerance / 8.) continue;
        target.solid->Perform(ray.Location().Translated(gp_Vec(ray.Direction()) * std::midpoint(begin, end)),
                              std::min(tolerance / 8., (end - begin) / 8.));
        if (target.solid->State() == TopAbs_IN) return begin;
        if (target.solid->State() != TopAbs_OUT) return {};
        begin = end;
    }
    return limit;
}

class MaterialProbe {
public:
    MaterialProbe(const TopoDS_Shape& shape, double tolerance)
    {
        boundaries_.Load(shape, tolerance / 16.);
        for (TopExp_Explorer it(shape, TopAbs_SOLID); it.More(); it.Next())
            solids_.push_back(std::make_unique<BRepClass3d_SolidClassifier>(it.Current()));
    }

    bool Matches(const gp_Lin& ray, double depth, double stop, double tolerance)
    {
        boundaries_.Perform(ray, -tolerance, depth + tolerance);
        if (!boundaries_.IsDone() || solids_.empty()) return false;
        std::vector<double> stations{0., stop, depth};
        for (int index = 1; index <= boundaries_.NbPnt(); ++index) {
            const auto distance = boundaries_.WParameter(index);
            if (distance > 0. && distance <= depth + tolerance) stations.push_back(distance);
        }
        std::sort(stations.begin(), stations.end());
        for (std::size_t index = 1; index < stations.size(); ++index) {
            const auto first = stations[index - 1], last = stations[index];
            if (last - first <= tolerance) continue;
            const auto middle = std::midpoint(first, last);
            const auto point = ray.Location().Translated(gp_Vec(ray.Direction()) * middle);
            bool occupied = false;
            for (auto& solid : solids_) {
                solid->Perform(point, tolerance / 8.);
                if (solid->State() == TopAbs_ON || solid->State() == TopAbs_UNKNOWN) return false;
                occupied |= solid->State() == TopAbs_IN;
            }
            if (occupied != (middle < stop)) return false;
        }
        return true;
    }

private:
    IntCurvesFace_ShapeIntersector boundaries_;
    std::vector<std::unique_ptr<BRepClass3d_SolidClassifier>> solids_;
};

} // namespace

bool NearPlanarContactMatches(const TopoDS_Face& source, const TopoDS_Face& nearPlane, const TopoDS_Shape& result,
                              double signedThickness, const std::vector<ContactStopTarget>& targets, double tolerance)
{
    std::vector<std::unique_ptr<StopProbe>> probes;
    for (const auto& target : targets) {
        TopoDS_Shape shape;
        if (!LookupShape(target.shape, shape)) return false;
        auto probe = std::make_unique<StopProbe>();
        if (target.face) {
            ContactShapeSet faces;
            TopExp::MapShapes(shape, TopAbs_FACE, faces);
            if (*target.face >= static_cast<std::size_t>(faces.Extent())) return false;
            shape = faces.FindKey(static_cast<int>(*target.face) + 1);
        } else if (TopExp_Explorer(shape, TopAbs_SOLID).More()) {
            const auto solid = OnlySolid(shape);
            if (!solid) return false;
            probe->solid = std::make_unique<BRepClass3d_SolidClassifier>(*solid);
        }
        probe->shape = shape;
        probe->nearStart = shape.IsSame(nearPlane);
        probe->hits.Load(probe->shape, tolerance / 16.);
        probes.push_back(std::move(probe));
    }
    MaterialProbe material(result, tolerance);
    const BRepAdaptor_Surface support(source);
    double u0, u1, v0, v1;
    BRepTools::UVBounds(source, u0, u1, v0, v1);
    const double depth = std::abs(signedThickness);
    const bool reverse = (source.Orientation() == TopAbs_REVERSED) != (signedThickness < 0.);

    // In addition to the Boolean and export checks, look for material past the
    // first stop or missing material on the approach side of a finite stop.
    constexpr int divisions = 17;
    bool hasStop = false;
    for (int i = 0; i < divisions; ++i)
        for (int j = 0; j < divisions; ++j) {
            const double u = std::lerp(u0, u1, (i + .5) / divisions);
            const double v = std::lerp(v0, v1, (j + .5) / divisions);
            if (BRepClass_FaceClassifier(source, gp_Pnt2d(u, v), Precision::PConfusion()).State() != TopAbs_IN)
                continue;
            gp_Pnt start;
            gp_Vec du, dv;
            support.D1(u, v, start, du, dv);
            const auto normal = du.Crossed(dv);
            if (normal.SquareMagnitude() <= Precision::SquareConfusion()) return false;
            const gp_Lin ray(start, gp_Dir(reverse ? normal.Reversed() : normal));
            double first = depth;
            for (const auto& probe : probes) {
                const auto hit = FirstHit(*probe, ray, depth, tolerance);
                if (!hit) return false;
                first = std::min(first, *hit);
            }
            hasStop |= first + tolerance < depth;
            if (!material.Matches(ray, depth, first, tolerance)) return false;
        }
    return hasStop;
}

} // namespace kachakacha::v2::kernel::detail
#endif
