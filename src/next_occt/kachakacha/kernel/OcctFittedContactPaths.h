#pragma once

#ifdef KACHACAD_V2_WITH_OCCT
#include <Geom_BSplineSurface.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Solid.hxx>
#include <gp_Pnt2d.hxx>

#include <array>
#include <optional>
#include <vector>

namespace kachakacha::v2::kernel::detail {

struct CorrectedFitBoundary;

// The start and fitted opposite face use the same parameters. Material
// travels on the line between corresponding points on those two surfaces.
struct FittedContactPaths {
    using Surface = occ::handle<Geom_BSplineSurface>;
    Surface start, opposite, middle, beyond;
    std::array<double, 4> bounds;

    struct Position {
        double u, v, depth;
    };

    gp_Pnt At(const Position& position) const;
    std::optional<Position> Invert(const gp_Pnt& point, const std::array<double, 4>& range,
                                  std::optional<gp_Pnt2d> seed = {}) const;
};

std::optional<FittedContactPaths> MakeFittedContactPaths(const CorrectedFitBoundary& fit);
std::optional<TopoDS_Solid> FittedContactShadow(const TopoDS_Face& patch, const FittedContactPaths& paths,
                                               double tolerance, double& projectionError);
std::vector<TopoDS_Face> SplitFittedConeContact(const TopoDS_Face& patch, const FittedContactPaths& paths,
                                                double tolerance);

} // namespace kachakacha::v2::kernel::detail
#endif
