#pragma once

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/geometry/GeometryTolerance.h"
#include <Geom_BSplineSurface.hxx>
#include <gp_Vec.hxx>
#include <span>

namespace kachakacha::v2::kernel::detail {

struct OppositeSkinSample {
    double u, v;
    gp_Vec normal;
};

[[nodiscard]] bool CanFitOppositeSkin(const Geom_BSplineSurface& surface);

// Fit on the given spline basis. A compact basis can use the exact support
// as its position and differential-area reference over the same UV domain.
[[nodiscard]] occ::handle<Geom_BSplineSurface> FitOppositeSkin(
    const occ::handle<Geom_BSplineSurface>& source, std::span<const OppositeSkinSample> stations,
    std::span<const gp_Vec> initialNormals, double orientation, double signedThickness,
    const geometry::GeometryTolerance& tolerance, const Geom_BSplineSurface* exactSupport = nullptr);

[[nodiscard]] bool HasPlanarSupportingEnd(const Geom_BSplineSurface& source, double tolerance);

// If one planar end bounds the original surface and the opposite skin
// crosses it, fit that edge into the plane. The caller validates the solid.
[[nodiscard]] occ::handle<Geom_BSplineSurface> CloseOppositeSkinAtSupportingEnd(
    const Geom_BSplineSurface& source, const Geom_BSplineSurface& fitted, double tolerance);

// Retry a fitted skin whose sewn wall self-intersects at a planar seam end.
// Keep the skin's corner points and the source surface fixed.
[[nodiscard]] occ::handle<Geom_BSplineSurface> RepairOppositeSkinSeamEnds(
    const occ::handle<Geom_BSplineSurface>& source,
    const occ::handle<Geom_BSplineSurface>& fitted,
    std::span<const OppositeSkinSample> stations, double signedThickness,
    const geometry::GeometryTolerance& tolerance);

}
#endif
