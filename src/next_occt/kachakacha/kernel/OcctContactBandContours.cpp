#include "kachakacha/kernel/OcctContactBandContours.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include <BRepAdaptor_Surface.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepTools.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <GeomAPI_Interpolate.hxx>
#include <GeomConvert_BSplineSurfaceToBezierSurface.hxx>
#include <Geom_BezierSurface.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Precision.hxx>
#include <Standard_Failure.hxx>
#include <NCollection_HArray1.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Shape.hxx>
#include <gp_Pln.hxx>
#include <gp_Trsf.hxx>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <vector>

namespace kachakacha::v2::kernel::detail {
namespace {

constexpr int grid = 192;
struct Sample {
    double u, v, distance;
};

// Bernstein coefficients enclose each cell. A monotone derivative and matching
// edge variation exclude untraced loops and extra boundary crossings.
struct LevelCell {
    double minimum = std::numeric_limits<double>::infinity();
    double maximum = -std::numeric_limits<double>::infinity();
    double minU = minimum, maxU = maximum, minV = minimum, maxV = maximum;
    std::array<int, 4> lastSigns{};
    std::array<int, 4> edgeChanges{};
    bool nearStop = false;
};

bool CertifiedCells(const TopoDS_Face& source, const TopoDS_Face& stop, const gp_Vec& axis, double padding,
                    double level, double tolerance)
{
    const auto spline = occ::handle<Geom_BSplineSurface>::DownCast(BRep_Tool::Surface(source));
    if (spline.IsNull() || spline->IsURational() || spline->IsVRational()) return false;
    const auto plane = BRepAdaptor_Surface(stop).Plane();
    gp_Trsf toPlane;
    toPlane.SetTransformation(plane.Position());
    Bnd_Box footprint;
    BRepBndLib::AddOptimal(stop.Moved(TopLoc_Location(toPlane)), footprint, false, false);
    double u0, u1, v0, v1;
    BRepTools::UVBounds(source, u0, u1, v0, v1);
    const auto sign = [resolution = tolerance * 1.e-5](double value) {
        return value > resolution ? 1 : value < -resolution ? -1 : 0;
    };
    const auto height = [&](const gp_Pnt& point) { return gp_Vec(plane.Location(), point).Dot(axis) + level; };

    for (int i = 0; i < grid; ++i)
        for (int j = 0; j < grid; ++j) {
            const double a = std::lerp(u0, u1, i / double(grid)), b = std::lerp(u0, u1, (i + 1) / double(grid));
            const double c = std::lerp(v0, v1, j / double(grid)), d = std::lerp(v0, v1, (j + 1) / double(grid));
            GeomConvert_BSplineSurfaceToBezierSurface patches(spline, a, b, c, d, Precision::PConfusion());
            if (patches.NbUPatches() == 0 || patches.NbVPatches() == 0) continue;
            LevelCell cell;
            const auto addSign = [&](int side, double value) {
                const auto next = sign(value);
                if (!next) return;
                auto& former = cell.lastSigns[side];
                if (former && former != next) ++cell.edgeChanges[side];
                former = next;
            };
            for (int m = 1; m <= patches.NbUPatches(); ++m)
                for (int n = 1; n <= patches.NbVPatches(); ++n) {
                    const auto piece = patches.Patch(m, n);
                    const auto& poles = piece->Poles();
                    Bnd_Box projected;
                    for (int u = 1; u <= poles.NbRows(); ++u)
                        for (int v = 1; v <= poles.NbColumns(); ++v) {
                            const auto point = poles(u, v);
                            auto local = point.Transformed(toPlane);
                            local.SetZ(0.);
                            projected.Add(local);
                            const double z = height(point);
                            cell.minimum = std::min(cell.minimum, z);
                            cell.maximum = std::max(cell.maximum, z);
                            if (u < poles.NbRows()) {
                                const auto dU = gp_Vec(point, poles(u + 1, v)).Dot(axis);
                                cell.minU = std::min(cell.minU, dU);
                                cell.maxU = std::max(cell.maxU, dU);
                            }
                            if (v < poles.NbColumns()) {
                                const auto dV = gp_Vec(point, poles(u, v + 1)).Dot(axis);
                                cell.minV = std::min(cell.minV, dV);
                                cell.maxV = std::max(cell.maxV, dV);
                            }
                            if (n == 1 && v == 1) addSign(0, z);
                            if (n == patches.NbVPatches() && v == poles.NbColumns()) addSign(1, z);
                            if (m == 1 && u == 1) addSign(2, z);
                            if (m == patches.NbUPatches() && u == poles.NbRows()) addSign(3, z);
                        }
                    if (!projected.IsVoid() && projected.GetXMax() + padding >= footprint.GetXMin() &&
                        projected.GetXMin() - padding <= footprint.GetXMax() &&
                        projected.GetYMax() + padding >= footprint.GetYMin() &&
                        projected.GetYMin() - padding <= footprint.GetYMax())
                        cell.nearStop = true;
                }
            if (!cell.nearStop) continue;
            if (sign(cell.minimum) > 0 || sign(cell.maximum) < 0) continue;
            const std::array cornerSigns{sign(height(spline->Value(a, c))), sign(height(spline->Value(b, c))),
                                         sign(height(spline->Value(a, d))), sign(height(spline->Value(b, d)))};
            if (std::find(cornerSigns.begin(), cornerSigns.end(), 0) != cornerSigns.end()) return false;
            const std::array observed{int(cornerSigns[0] != cornerSigns[1]), int(cornerSigns[2] != cornerSigns[3]),
                                      int(cornerSigns[0] != cornerSigns[2]), int(cornerSigns[1] != cornerSigns[3])};
            const bool monotone =
                sign(cell.minU) > 0 || sign(cell.maxU) < 0 || sign(cell.minV) > 0 || sign(cell.maxV) < 0;
            if (!monotone || observed != cell.edgeChanges || std::accumulate(observed.begin(), observed.end(), 0) > 2)
                return false;
        }
    return true;
}

TopoDS_Shape TraceContours(const TopoDS_Face& source, const TopoDS_Face& stop, const gp_Vec& axis, double level,
                           double tolerance)
{
    constexpr int stride = grid + 1;
    constexpr int samples = stride * stride;
    const auto support = BRep_Tool::Surface(source);
    const gp_Pln cap = BRepAdaptor_Surface(stop).Plane();
    double u0, u1, v0, v1;
    BRepTools::UVBounds(source, u0, u1, v0, v1);

    const auto signedDistance = [&](double u, double v) {
        return gp_Vec(cap.Location(), support->Value(u, v)).Dot(axis) + level;
    };
    std::vector<Sample> values(samples);
    for (int i = 0; i <= grid; ++i)
        for (int j = 0; j <= grid; ++j) {
            const double u = std::lerp(u0, u1, i / double(grid));
            const double v = std::lerp(v0, v1, j / double(grid));
            values[i * stride + j] = {u, v, signedDistance(u, v)};
        }
    std::map<std::array<int, 2>, int> ids;
    std::vector<gp_Pnt> points;
    std::vector<std::vector<int>> adjacent;
    const auto rootOnEdge = [&](int first, int second) {
        const std::array key{std::min(first, second), std::max(first, second)};
        const auto [entry, added] = ids.emplace(key, static_cast<int>(points.size()));
        if (!added) return entry->second;
        const auto a = values[first], b = values[second];
        const bool positive = a.distance > 0.;
        double low = 0., high = 1.;
        for (int i = 0; i < 54; ++i) {
            const auto t = std::midpoint(low, high);
            const auto d = signedDistance(std::lerp(a.u, b.u, t), std::lerp(a.v, b.v, t));
            if ((d > 0.) == positive)
                low = t;
            else
                high = t;
        }
        const auto t = std::midpoint(low, high);
        const auto point = support->Value(std::lerp(a.u, b.u, t), std::lerp(a.v, b.v, t));
        points.push_back(point.Translated(axis * (-gp_Vec(cap.Location(), point).Dot(axis))));
        adjacent.emplace_back();
        return entry->second;
    };
    const auto connect = [&](int a, int b) {
        adjacent[a].push_back(b);
        adjacent[b].push_back(a);
    };
    for (int i = 0; i < grid; ++i)
        for (int j = 0; j < grid; ++j) {
            const std::array corners{i * stride + j, (i + 1) * stride + j, (i + 1) * stride + j + 1,
                                     i * stride + j + 1};
            std::array<int, 4> edge{-1, -1, -1, -1};
            std::vector<int> hits;
            for (int k = 0; k < 4; ++k) {
                const auto a = corners[k], b = corners[(k + 1) % 4];
                if ((values[a].distance > 0.) == (values[b].distance > 0.)) continue;
                edge[k] = rootOnEdge(a, b);
                hits.push_back(edge[k]);
            }
            if (hits.size() == 2) connect(hits[0], hits[1]);
            if (hits.size() == 4) {
                const auto a = values[corners[0]], c = values[corners[2]];
                const bool pass = signedDistance(std::midpoint(a.u, c.u), std::midpoint(a.v, c.v)) > 0.;
                if (pass == (a.distance > 0.)) {
                    connect(edge[0], edge[1]);
                    connect(edge[2], edge[3]);
                } else {
                    connect(edge[3], edge[0]);
                    connect(edge[1], edge[2]);
                }
            }
        }
    std::vector<bool> visited(points.size(), false);
    BRep_Builder builder;
    TopoDS_Compound compound;
    builder.MakeCompound(compound);
    int count = 0;
    for (int pass = 0; pass < 2; ++pass)
        for (int origin = 0; origin < static_cast<int>(points.size()); ++origin) {
            if (visited[origin] || (pass == 0 && adjacent[origin].size() != 1)) continue;
            std::vector<int> chain;
            int current = origin, previous = -1;
            bool periodic = false;
            for (;;) {
                if (visited[current]) {
                    periodic = current == origin;
                    break;
                }
                visited[current] = true;
                chain.push_back(current);
                const auto& neighbors = adjacent[current];
                if (neighbors.empty() || neighbors.size() > 2) return {};
                const int next = neighbors[0] == previous ? (neighbors.size() == 2 ? neighbors[1] : -1) : neighbors[0];
                if (next < 0) break;
                previous = current;
                current = next;
            }
            if (chain.size() < 3) continue;
            occ::handle<NCollection_HArray1<gp_Pnt>> knot =
                new NCollection_HArray1<gp_Pnt>(1, static_cast<int>(chain.size()));
            for (std::size_t j = 0; j < chain.size(); ++j) knot->SetValue(static_cast<int>(j + 1), points[chain[j]]);
            GeomAPI_Interpolate curve(knot, periodic, tolerance * 1.e-4);
            curve.Perform();
            if (!curve.IsDone()) return {};
            BRepBuilderAPI_MakeEdge edge(curve.Curve());
            if (!edge.IsDone()) return {};
            builder.Add(compound, edge.Edge());
            ++count;
        }
    return count ? compound : TopoDS_Shape{};
}

} // namespace

TopoDS_Shape ContactBandContours(const TopoDS_Face& source, const TopoDS_Face& stop, const gp_Vec& direction,
                                 double level, double footprintPadding, double tolerance)
try {
    if (!CertifiedCells(source, stop, direction, footprintPadding, level, tolerance)) return {};
    return TraceContours(source, stop, direction, level, tolerance);
} catch (const Standard_Failure&) {
    return {};
}

} // namespace kachakacha::v2::kernel::detail
#endif
