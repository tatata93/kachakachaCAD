#pragma once
#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctThicken.h"
#include <TopoDS_Shape.hxx>
#include <optional>
class Geom_BSplineSurface;
class TopoDS_Face;
namespace kachakacha::v2::kernel::detail {
base::Result<TopoDS_Shape> RuledBandSolid(const TopoDS_Face& face,
    const Geom_BSplineSurface& surface, bool trimmed, const std::vector<geometry::Vector3>& normals,
    const std::vector<geometry::Vector3>& al, const std::vector<geometry::Vector3>& bl,
    const std::vector<geometry::Vector3>& ah, const std::vector<geometry::Vector3>& bh,
    const geometry::GeometryTolerance& tolerance);
std::optional<base::Result<TopoDS_Shape>> ThickenFoldedBand(
    const TopoDS_Shape& shape,double thickness,fabrication::ThicknessPlacement placement,
    const geometry::GeometryTolerance& tolerance, domain::ThickenSideMethod sideMethod);
}
#endif
