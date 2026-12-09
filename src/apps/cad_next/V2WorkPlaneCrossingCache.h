#pragma once
#include "kachakacha/geometry/CurveSegment.h"
#include "kachakacha/geometry/GeometryTolerance.h"
#include "kachakacha/modeling/SnapEngine.h"
#include <cstdint>
#include <vector>
class V2Viewport;
void V2BeginPlaneCrossings(const V2Viewport& view,std::uint64_t revision,
    const kachakacha::v2::modeling::SnapWorkPlane& plane,
    const kachakacha::v2::geometry::GeometryTolerance& tolerance);
const std::vector<kachakacha::v2::geometry::Vector3>& V2CachedPlaneCrossings(
    const V2Viewport& view,const kachakacha::v2::geometry::CurveSegment& curve);
