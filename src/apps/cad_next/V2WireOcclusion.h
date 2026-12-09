#pragma once
#include "kachakacha/geometry/CurveSegment.h"
#include <QPainterPath>
#include <functional>
#include <cstdint>
#include <utility>
#include <vector>
class V2Viewport;
bool V2WireThroughEnabled(const V2Viewport& view);
void V2SetWireThrough(V2Viewport& view, bool enabled);
using V2WireIntervals = std::vector<std::pair<double,double>>;
// Prepare visibility once per paint, not once per wire. Paths are display-only
// and expire with the camera, visible occluders or document revision.
void V2BeginWireOcclusionFrame(const V2Viewport& view, std::uint64_t documentRevision);
QPainterPath V2OccludedWirePath(const V2Viewport& view,
    const kachakacha::v2::geometry::CurveSegment& curve,
    const std::function<QPainterPath(const V2WireIntervals&)>& buildPath);
// Display intervals only. Source curves, selection, snapping and output stay exact.
V2WireIntervals V2VisibleWireIntervals(const V2Viewport& view,
    const kachakacha::v2::geometry::CurveSegment& curve);
