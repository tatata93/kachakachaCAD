#pragma once

#include "kachakacha/geometry/CurveSegment.h"

#include <cstddef>
#include <string>
#include <vector>

namespace kachakacha::v2::app {
struct FabricationEvaluation;
struct FabricationSource;

// Root first. Each hinge is expressed in the same developed coordinates.
// Keep the owner of each span, including arcs that straddle a line extension.
struct SheetHinge {
    std::size_t parent = 0;
    geometry::Vector3 a{}, b{};
    double angle = 0.;
};

struct JoinedSheet {
    std::vector<SheetHinge> joints;
    std::vector<std::vector<geometry::CurveSegment>> contours;
    std::vector<std::vector<std::size_t>> owners;
};

[[nodiscard]] bool JoinPlanarFaces(const std::vector<FabricationSource>& sources,
    double allowance, FabricationEvaluation& result, std::string& reason);

// Paths in order: one perimeter, windows, then the nonzero creases.
[[nodiscard]] std::vector<std::vector<geometry::CurveSegment>> SheetPaths(
    const FabricationEvaluation& result, double fraction);
} // namespace kachakacha::v2::app
