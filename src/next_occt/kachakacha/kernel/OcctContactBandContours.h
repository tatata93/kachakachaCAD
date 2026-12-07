#pragma once

#ifdef KACHACAD_V2_WITH_OCCT
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <gp_Vec.hxx>

namespace kachakacha::v2::kernel::detail {

// Project the specified height contour of the source onto the finite stop plane.
// The footprint padding includes the possible lateral deviation of the sweep.
[[nodiscard]] TopoDS_Shape ContactBandContours(const TopoDS_Face& source, const TopoDS_Face& stop,
                                               const gp_Vec& direction, double level, double footprintPadding,
                                               double tolerance);

} // namespace kachakacha::v2::kernel::detail
#endif
