#pragma once
#include "kachakacha/geometry/CurveSegment.h"
#include <utility>
#include <vector>
class V2Viewport;
bool V2WireThroughEnabled(const V2Viewport& view);
void V2SetWireThrough(V2Viewport& view, bool enabled);
// Display intervals only. Source curves, selection, snapping and output stay exact.
std::vector<std::pair<double,double>> V2VisibleWireIntervals(const V2Viewport& view,
    const kachakacha::v2::geometry::CurveSegment& curve);
