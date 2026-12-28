#pragma once

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctExtrude.h"
#include <TopoDS_Face.hxx>

namespace kachakacha::v2::kernel::detail {

//! 距離・終端指定とも、解析済みの外周と穴の向きを同じ平面で揃える。
[[nodiscard]] base::Result<TopoDS_Face> ProfileFace(const modeling::ExtrudeRequest& request,
    const modeling::ExtrudeAnalysis& analysis, const modeling::ExtrudeLoop& loop,
    const geometry::GeometryTolerance& tolerance);

} // namespace kachakacha::v2::kernel::detail
#endif
