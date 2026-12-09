#pragma once

#include "kachakacha/modeling/ExtrudeInput.h"
#include <cstddef>
#include <vector>

class QPainter;
class QPointF;
class V2Viewport;

// Private, temporary display of the ordered extrusion input. Never joins or edits wires.
std::size_t V2ShowExtrudeGaps(V2Viewport& view,
    const std::vector<kachakacha::v2::modeling::ExtrudeProfile>& profiles,
    const kachakacha::v2::geometry::GeometryTolerance& tolerance);
void V2ClearExtrudeGaps(V2Viewport& view);
void V2DrawExtrudeGaps(QPainter& painter, const V2Viewport& view);
bool V2ClickExtrudeGap(V2Viewport& view, const QPointF& point);
