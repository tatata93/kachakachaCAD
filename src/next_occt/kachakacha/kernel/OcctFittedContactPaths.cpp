#include "kachakacha/kernel/OcctFittedContactPaths.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctCorrectedThicken.h"

#include <BRepTools.hxx>
#include <BRep_Tool.hxx>
#include <GeomAPI_ProjectPointOnSurf.hxx>
#include <gp_Vec.hxx>

#include <algorithm>
#include <cmath>

namespace kachakacha::v2::kernel::detail {
namespace {
using Surface = FittedContactPaths::Surface;
using Position = FittedContactPaths::Position;

bool SameBasis(const Geom_BSplineSurface& a, const Geom_BSplineSurface& b)
{
    if (a.NbUPoles() != b.NbUPoles() || a.NbVPoles() != b.NbVPoles()
        || a.NbUKnots() != b.NbUKnots() || a.NbVKnots() != b.NbVKnots()
        || a.UDegree() != b.UDegree() || a.VDegree() != b.VDegree()
        || a.IsUPeriodic() != b.IsUPeriodic() || a.IsVPeriodic() != b.IsVPeriodic())
        return false;
    for (int i = 1; i <= a.NbUKnots(); ++i)
        if (std::abs(a.UKnot(i) - b.UKnot(i)) > 1e-12 || a.UMultiplicity(i) != b.UMultiplicity(i)) return false;
    for (int i = 1; i <= a.NbVKnots(); ++i)
        if (std::abs(a.VKnot(i) - b.VKnot(i)) > 1e-12 || a.VMultiplicity(i) != b.VMultiplicity(i)) return false;
    for (int u = 1; u <= a.NbUPoles(); ++u)
        for (int v = 1; v <= a.NbVPoles(); ++v)
            if (std::abs(a.Weight(u,v) - b.Weight(u,v)) > 1e-11) return false;
    return true;
}

Surface AtDepth(const Geom_BSplineSurface& a, const Geom_BSplineSurface& b, double depth)
{
    auto result = Surface::DownCast(a.Copy());
    for (int u = 1; u <= a.NbUPoles(); ++u)
        for (int v = 1; v <= a.NbVPoles(); ++v)
            result->SetPole(u, v, a.Pole(u,v).Translated(gp_Vec(a.Pole(u,v), b.Pole(u,v)) * depth));
    return result;
}

std::optional<Position> Refine(const FittedContactPaths& paths, const gp_Pnt& goal,
    const std::array<double, 4>& range, double u, double v)
{
    const auto [u0,u1,v0,v1] = range;
    Position current{std::clamp(u,u0,u1), std::clamp(v,v0,v1), 0.};
    const auto start = paths.start->Value(current.u, current.v);
    const gp_Vec travel(start, paths.opposite->Value(current.u, current.v));
    if (travel.SquareMagnitude() < 1e-12) return {};
    current.depth = gp_Vec(start, goal).Dot(travel) / travel.SquareMagnitude();
    for (int iteration = 0; iteration < 22; ++iteration) {
        gp_Pnt first, last;
        gp_Vec firstU, firstV, lastU, lastV;
        paths.start->D1(current.u,current.v,first,firstU,firstV);
        paths.opposite->D1(current.u,current.v,last,lastU,lastV);
        const gp_Vec depth(first,last);
        const auto du = firstU + (lastU-firstU) * current.depth;
        const auto dv = firstV + (lastV-firstV) * current.depth;
        const gp_Vec delta(first.Translated(depth * current.depth),goal);
        const double distance = delta.Magnitude();
        if (distance < 1e-9) return current;
        const auto normal = dv.Crossed(depth);
        const double det = du.Dot(normal);
        if (std::abs(det) < 1e-10) return {};
        const double moveU = delta.Dot(normal) / det;
        const double moveV = du.Dot(delta.Crossed(depth)) / det;
        const double moveDepth = du.Dot(dv.Crossed(delta)) / det;
        bool advanced = false;
        for (double step = 1.; step > 1e-4; step *= .5) {
            const Position next{std::clamp(current.u + step*moveU, u0, u1),
                                std::clamp(current.v + step*moveV, v0, v1),
                                current.depth + step*moveDepth};
            if (next.depth < -1. || next.depth > 2. || paths.At(next).Distance(goal) >= distance) continue;
            current = next;
            advanced = true;
            break;
        }
        if (!advanced) return {};
    }
    return {};
}
} // namespace

gp_Pnt FittedContactPaths::At(const Position& position) const
{
    const auto point = start->Value(position.u, position.v);
    return point.Translated(gp_Vec(point, opposite->Value(position.u, position.v)) * position.depth);
}

std::optional<Position> FittedContactPaths::Invert(const gp_Pnt& goal, const std::array<double, 4>& range,
                                                    std::optional<gp_Pnt2d> seed) const
{
    if (seed)
        if (auto value = Refine(*this, goal, range, seed->X(), seed->Y())) return value;
    const auto [u0,u1,v0,v1] = range;
    for (const auto& support : {middle, opposite, start}) {
        GeomAPI_ProjectPointOnSurf projected(goal, support, u0, u1, v0, v1, 1e-8);
        if (projected.NbPoints() == 0) continue;
        double u, v;
        projected.LowerDistanceParameters(u, v);
        if (auto value = Refine(*this, goal, range, u, v)) return value;
        for (int i = 1; i <= projected.NbPoints(); ++i) {
            projected.Parameters(i, u, v);
            if (auto value = Refine(*this, goal, range, u, v)) return value;
        }
    }
    constexpr std::array seeds{0., .02, .25, .50, .75, .98, 1.};
    for (const auto u : seeds)
        for (const auto v : seeds)
            if (auto value = Refine(*this, goal, range, std::lerp(u0,u1,u), std::lerp(v0,v1,v))) return value;
    return {};
}

std::optional<FittedContactPaths> MakeFittedContactPaths(const CorrectedFitBoundary& fit)
{
    if (fit.source.IsNull() || fit.opposite.IsNull()) return {};
    const auto source = Surface::DownCast(BRep_Tool::Surface(fit.source));
    if (source.IsNull() || !SameBasis(*source, *fit.opposite)) return {};
    // Close all tools on the same support just past the requested thickness.
    // The continuation is short enough to avoid folding shallow ruled exits.
    FittedContactPaths result{source, fit.opposite, AtDepth(*source,*fit.opposite,.5),
                              AtDepth(*source,*fit.opposite,1.04), {}};
    auto& [u0,u1,v0,v1] = result.bounds;
    BRepTools::UVBounds(fit.source, u0, u1, v0, v1);
    if (!(std::isfinite(u0) && std::isfinite(u1) && std::isfinite(v0) && std::isfinite(v1)
          && u0 < u1 && v0 < v1)) return {};
    return result;
}
} // namespace kachakacha::v2::kernel::detail
#endif
