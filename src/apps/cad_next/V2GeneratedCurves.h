#pragma once
#include "kachakacha/geometry/CurveSegment.h"
#include <vector>
#include <utility>

// Only for newly generated wires. Existing segment UUIDs/references are untouched.
std::vector<kachakacha::v2::geometry::CurveSegment> V2CompactGeneratedCurves(
    const std::vector<kachakacha::v2::geometry::CurveSegment>& curves);

// Regroup new boundary edges without changing geometry. Lines, corners and
// ambiguous continuations remain separate; a smooth curved run is one wire.
std::vector<std::vector<kachakacha::v2::geometry::CurveSegment>> V2GeneratedBoundaryRuns(
    const std::vector<std::vector<kachakacha::v2::geometry::CurveSegment>>& edges,
    double modelTolerance);
bool V2IsSmoothCurvedWire(const std::vector<kachakacha::v2::geometry::CurveSegment>& curves);

using V2RailPoints = std::vector<kachakacha::v2::geometry::Vector3>;
std::pair<V2RailPoints,V2RailPoints> V2PairedRailPoints(const V2RailPoints& a, const V2RailPoints& b);
V2RailPoints V2MaterialStations(const V2RailPoints& samples, double modelTolerance);
