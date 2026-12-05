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

// The fitting domain has the same knots and weights as the original support.
// The caller retains the original face and validates the result after sewing.
[[nodiscard]] occ::handle<Geom_BSplineSurface> FitOppositeSkin(
    const occ::handle<Geom_BSplineSurface>& source, std::span<const OppositeSkinSample> stations,
    std::span<const gp_Vec> initialNormals, double orientation, double signedThickness,
    const geometry::GeometryTolerance& tolerance);

// Retry a fitted skin whose sewn wall self-intersects at a planar seam end.
// Keep the skin's corner points and the source surface fixed.
[[nodiscard]] occ::handle<Geom_BSplineSurface> RepairOppositeSkinSeamEnds(
    const occ::handle<Geom_BSplineSurface>& source,
    const occ::handle<Geom_BSplineSurface>& fitted,
    std::span<const OppositeSkinSample> stations, double signedThickness,
    const geometry::GeometryTolerance& tolerance);

}
#endif
