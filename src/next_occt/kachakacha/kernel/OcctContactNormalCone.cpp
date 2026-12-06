#include "kachakacha/kernel/OcctContactStopDetail.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include <BRepAdaptor_Surface.hxx>
#include <Geom_BezierSurface.hxx>
#include <Geom_BSplineSurface.hxx>
#include <GeomConvert_BSplineSurfaceToBezierSurface.hxx>
#include <NCollection_Array2.hxx>
#include <Precision.hxx>
#include <Standard_Failure.hxx>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

namespace kachakacha::v2::kernel::detail {
namespace {

struct Interval {
    double low = 0;
    double high = 0;

    static Interval Point(double value) { return {value, value}; }
    bool IsZero() const { return low == 0 && high == 0; }
};

constexpr double Infinity = std::numeric_limits<double>::infinity();

Interval Enclose(double low, double high)
{
    if (!std::isfinite(low) || !std::isfinite(high)) return {-Infinity, Infinity};
    return {std::nextafter(low, -Infinity), std::nextafter(high, Infinity)};
}

Interval operator+(Interval left, Interval right)
{
    if (left.IsZero()) return right;
    if (right.IsZero()) return left;
    return Enclose(left.low + right.low, left.high + right.high);
}

Interval operator-(Interval left, Interval right)
{
    if (left.low == left.high && right.low == right.high && left.low == right.low) return {};
    if (right.IsZero()) return left;
    return Enclose(left.low - right.high, left.high - right.low);
}

Interval operator*(Interval left, Interval right)
{
    if (left.IsZero() || right.IsZero()) return {};
    const std::array products{left.low * right.low, left.low * right.high,
        left.high * right.low, left.high * right.high};
    if (std::any_of(products.begin(), products.end(), [](double value) { return !std::isfinite(value); }))
        return {-Infinity, Infinity};
    const auto [minimum, maximum] = std::minmax_element(products.begin(), products.end());
    return Enclose(*minimum, *maximum);
}

using IntervalVector = std::array<Interval, 3>;

IntervalVector Difference(const gp_Pnt& from, const gp_Pnt& to)
{
    return {Interval::Point(to.X()) - Interval::Point(from.X()),
        Interval::Point(to.Y()) - Interval::Point(from.Y()),
        Interval::Point(to.Z()) - Interval::Point(from.Z())};
}

IntervalVector Cross(const IntervalVector& left, const IntervalVector& right)
{
    return {left[1] * right[2] - left[2] * right[1],
        left[2] * right[0] - left[0] * right[2],
        left[0] * right[1] - left[1] * right[0]};
}

std::vector<double> PascalRow(int degree)
{
    std::vector<double> row(static_cast<std::size_t>(degree + 1), 0);
    row.front() = 1;
    for (int n = 1; n <= degree; ++n)
        for (int k = n; k > 0; --k) row[k] += row[k - 1];
    return row;
}

std::optional<double> PatchSlope(const NCollection_Array2<gp_Pnt>& poles, const gp_Vec& axis)
{
    const int p = poles.NbRows() - 1;
    const int q = poles.NbColumns() - 1;
    // At OCCT's supported degrees the individual binomial coefficients are exact doubles.
    if (p < 1 || q < 1 || p > 25 || q > 25) return {};
    const auto uWeights = PascalRow(p);
    const auto vWeights = PascalRow(q);
    const auto duWeights = PascalRow(p - 1);
    const auto dvWeights = PascalRow(q - 1);
    const IntervalVector direction{Interval::Point(axis.X()), Interval::Point(axis.Y()), Interval::Point(axis.Z())};
    const int u0 = poles.LowerRow(), v0 = poles.LowerCol();
    double bound = 0;
    bool regular = false;
    for (int k = 0; k < 2 * p; ++k) for (int l = 0; l < 2 * q; ++l) {
        IntervalVector normal{};
        // Each coefficient is that of du x dv in Bernstein form. Its positive
        // binomial denominator and the common p*q factor do not affect direction.
        for (int i = std::max(0, k - p); i <= std::min(p - 1, k); ++i) {
            const int j = k - i;
            const auto uWeight = Interval::Point(duWeights[i]) * Interval::Point(uWeights[j]);
            for (int a = std::max(0, l - q + 1); a <= std::min(q, l); ++a) {
                const int b = l - a;
                const auto weight = uWeight * Interval::Point(vWeights[a]) * Interval::Point(dvWeights[b]);
                const auto du = Difference(poles(u0 + i, v0 + a), poles(u0 + i + 1, v0 + a));
                const auto dv = Difference(poles(u0 + j, v0 + b), poles(u0 + j, v0 + b + 1));
                const auto cross = Cross(du, dv);
                for (std::size_t c = 0; c < normal.size(); ++c) normal[c] = normal[c] + cross[c] * weight;
            }
        }
        if (std::all_of(normal.begin(), normal.end(), [](const auto& component) { return component.IsZero(); }))
            continue;
        const auto axial = normal[0] * direction[0] + normal[1] * direction[1] + normal[2] * direction[2];
        if (!(axial.low > 0) || !std::isfinite(axial.low)) return {};
        Interval perpendicular;
        for (const auto& component : Cross(normal, direction)) {
            perpendicular = perpendicular + Interval::Point(std::max(std::abs(component.low), std::abs(component.high)));
        }
        const double ratio = std::nextafter(perpendicular.high / axial.low, Infinity);
        if (!std::isfinite(ratio)) return {};
        bound = std::max(bound, ratio);
        regular = true;
    }
    // A nonzero coefficient is active everywhere in the patch interior.
    return regular ? std::optional(bound) : std::nullopt;
}

} // namespace

std::optional<NCollection_Array2<gp_Pnt>> SinglePatchPoles(const BRepAdaptor_Surface& surface)
{
    if (surface.GetType() == GeomAbs_BezierSurface) {
        const auto patch = surface.Bezier();
        if (!patch->IsURational() && !patch->IsVRational()) return patch->Poles();
    }
    if (surface.GetType() == GeomAbs_BSplineSurface) {
        const auto patch = surface.BSpline();
        if (!patch->IsURational() && !patch->IsVRational()
            && patch->NbUKnots() == 2 && patch->NbVKnots() == 2
            && patch->NbUPoles() == patch->UDegree() + 1 && patch->NbVPoles() == patch->VDegree() + 1
            && patch->UMultiplicity(1) == patch->NbUPoles() && patch->UMultiplicity(2) == patch->NbUPoles()
            && patch->VMultiplicity(1) == patch->NbVPoles() && patch->VMultiplicity(2) == patch->NbVPoles())
            return patch->Poles();
    }
    return {};
}

std::optional<double> NormalConeSlope(const NCollection_Array2<gp_Pnt>& poles, const gp_Vec& axis)
{
    std::vector<gp_Vec> uDirections, vDirections;
    for (int u=poles.LowerRow(); u<=poles.UpperRow(); ++u) {
        for (int v=poles.LowerCol(); v<=poles.UpperCol(); ++v) {
            if (u<poles.UpperRow()) uDirections.emplace_back(poles(u,v),poles(u+1,v));
            if (v<poles.UpperCol()) vDirections.emplace_back(poles(u,v),poles(u,v+1));
        }
    }
    // Each partial derivative is a positive combination of its control
    // differences. Cross products are contained in the cone generated by
    // the pairwise crosses, so the bound applies between sample points too.
    double slope = 0;
    for (const auto& du : uDirections) for (const auto& dv : vDirections) {
        const auto cross = du.Crossed(dv);
        const double axial = cross.Dot(axis);
        if (axial <= Precision::SquareConfusion()) return {};
        slope = std::max(slope, cross.Crossed(axis).Magnitude()/axial);
    }
    return slope;
}

bool NormalsFace(const TopoDS_Face& source, const gp_Vec& axis)
{
    const BRepAdaptor_Surface surface(source);
    if (const auto poles = SinglePatchPoles(surface)) return NormalConeSlope(*poles, axis).has_value();
    if (surface.GetType() != GeomAbs_BSplineSurface) return false;
    const auto spline = surface.BSpline();
    if (spline->IsURational() || spline->IsVRational()) return false;
    GeomConvert_BSplineSurfaceToBezierSurface patches(spline);
    for (int u = 1; u <= patches.NbUPatches(); ++u)
        for (int v = 1; v <= patches.NbVPatches(); ++v)
            if (!NormalConeSlope(patches.Patch(u, v)->Poles(), axis)) return false;
    return true;
}

std::optional<double> ContactNormalConeSlope(const TopoDS_Face& face, const gp_Vec& axis)
try {
    const BRepAdaptor_Surface surface(face);
    if (surface.GetType() == GeomAbs_BezierSurface) {
        const auto bezier = surface.Bezier();
        if (bezier->IsURational() || bezier->IsVRational()) return {};
        return PatchSlope(bezier->Poles(), axis);
    }
    if (surface.GetType() != GeomAbs_BSplineSurface) return {};
    const auto spline = surface.BSpline();
    if (spline->IsURational() || spline->IsVRational()) return {};
    GeomConvert_BSplineSurfaceToBezierSurface patches(spline,
        surface.FirstUParameter(), surface.LastUParameter(),
        surface.FirstVParameter(), surface.LastVParameter(), Precision::PConfusion());
    if (patches.NbUPatches() == 0 || patches.NbVPatches() == 0) return {};
    double bound = 0;
    for (int u = 1; u <= patches.NbUPatches(); ++u) {
        for (int v = 1; v <= patches.NbVPatches(); ++v) {
            const auto slope = PatchSlope(patches.Patch(u, v)->Poles(), axis);
            if (!slope) return {};
            bound = std::max(bound, *slope);
        }
    }
    return bound;
} catch (const Standard_Failure&) {
    return {};
}
} // namespace kachakacha::v2::kernel::detail
#endif
