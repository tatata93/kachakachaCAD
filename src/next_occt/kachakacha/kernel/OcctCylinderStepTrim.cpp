#include "kachakacha/kernel/OcctStepRoundTrip.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BSplCLib.hxx>
#include <ElSLib.hxx>
#include <Geom2d_BSplineCurve.hxx>
#include <Geom2d_Curve.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_CylindricalSurface.hxx>
#include <NCollection_Array1.hxx>
#include <ShapeUpgrade_RemoveLocations.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Shape.hxx>
#include <gp_Cylinder.hxx>
#include <algorithm>
#include <cmath>

namespace kachakacha::v2::kernel::detail {
namespace {

// Keep the spatial curve's parameter and knots. The nonlinear angular
// coordinate can require a higher degree than the spatial spline. This
// constructs a proposal only. Its precision is checked after transfer.
occ::handle<Geom2d_Curve> CylinderTrim(const occ::handle<Geom_BSplineCurve>& curve,
    const occ::handle<Geom2d_Curve>& old, const Geom_CylindricalSurface& cylinder,
    double first, double last, int& remainingPoles)
{
    if (!(first < last) || !std::isfinite(last - first) || curve->IsPeriodic()) return {};
    const int degree = std::max(8, curve->Degree());
    const int start = curve->FirstUKnotIndex();
    const int end = curve->LastUKnotIndex();
    std::vector<double> breaks{first};
    for (int i = start; i <= end; ++i) {
        const double knot = curve->Knot(i);
        if (first < knot && knot < last) {
            if (static_cast<int>(breaks.size()) >= remainingPoles / (degree - 1)) return {};
            breaks.push_back(knot);
        }
    }
    breaks.push_back(last);
    const int count = static_cast<int>(breaks.size());
    NCollection_Array1<double> knots(1, count);
    NCollection_Array1<int> mult(1, count);
    for (int i = 1; i <= count; ++i) {
        knots(i) = breaks[i-1];
        mult(i) = i == 1 || i == count ? degree + 1 : degree - 1;
    }
    const int n = BSplCLib::NbPoles(degree, false, mult);
    if (n <= 0 || n > remainingPoles) return {};
    remainingPoles -= n;
    NCollection_Array1<double> flat(1, n + degree + 1), params(1, n);
    BSplCLib::KnotSequence(knots, mult, flat);
    BSplCLib::BuildSchoenbergPoints(degree, flat, params);
    NCollection_Array1<int> orders(1, n);
    orders.Init(0);
    NCollection_Array1<gp_Pnt2d> poles(1, n);
    const auto surface = cylinder.Cylinder();
    const double period = cylinder.UPeriod();
    for (int j = 1; j <= n; ++j) {
        const double t = params(j);
        double u, v;
        ElSLib::Parameters(surface, curve->Value(t), u, v);
        // Stay on the branch used by this occurrence of the trim.
        u += period * std::round((old->Value(t).X() - u) / period);
        if (!std::isfinite(u) || !std::isfinite(v)) return {};
        poles(j) = gp_Pnt2d(u, v);
    }
    int error = 0;
    BSplCLib::Interpolate(degree, flat, params, orders, poles, error);
    if (error) return {};
    return new Geom2d_BSplineCurve(poles, knots, mult, degree);
}

} // namespace

TopoDS_Shape CylinderStepCopy(const TopoDS_Shape& original)
{
    auto copy = BRepBuilderAPI_Copy(original, true, false).Shape();
    int remainingPoles = 16384;
    bool changed = false;
    BRep_Builder builder;
    for (TopExp_Explorer f(copy, TopAbs_FACE); f.More(); f.Next()) {
        const auto face = TopoDS::Face(f.Current());
        const auto cylinder = occ::down_cast<Geom_CylindricalSurface>(BRep_Tool::Surface(face));
        if (cylinder.IsNull()) continue;
        for (TopExp_Explorer e(face, TopAbs_EDGE); e.More(); e.Next()) {
            const auto edge = TopoDS::Edge(e.Current());
            if (BRep_Tool::Degenerated(edge) || BRep_Tool::IsClosed(edge, face)
                || !BRep_Tool::SameParameter(edge)) continue;
            double first, last, u, v;
            const auto curve = occ::down_cast<Geom_BSplineCurve>(BRep_Tool::Curve(edge, first, last));
            if (curve.IsNull()) continue;
            const auto old = BRep_Tool::CurveOnSurface(edge, face, u, v);
            if (old.IsNull() || u != first || v != last) return {};
            const auto trim = CylinderTrim(curve, old, *cylinder, first, last, remainingPoles);
            if (trim.IsNull()) return {};
            builder.UpdateEdge(edge, trim, face, BRep_Tool::Tolerance(edge));
            builder.Range(edge, face, first, last);
            changed = true;
        }
    }
    if (!changed) return {};
    // The writer can replace a located arc and lose its transfer mapping.
    // Bake locations on the copy before indexing and proving all edges.
    ShapeUpgrade_RemoveLocations locations;
    locations.SetRemoveLevel(TopAbs_SOLID);
    locations.Remove(copy);
    return locations.GetResult();
}

} // namespace kachakacha::v2::kernel::detail
#endif
