#pragma once

#include "kachakacha/base/Diagnostic.h"
#include "kachakacha/fabrication/FabricationSettings.h"
#include "kachakacha/geometry/GeometryTolerance.h"
#include "kachakacha/modeling/GuideSurfaceResult.h"
#include "kachakacha/modeling/ShapeMesh.h"

#include <optional>

namespace kachakacha::v2::kernel::detail {

// Inspection data own no solid handle. The mesh can be shown or captured as an
// image, including when the original thickness command refused the geometry.
struct ThickenInspection {
    modeling::ShapeMesh mesh;
    std::vector<std::size_t> intersectingFaces;
    std::vector<std::vector<geometry::Vector3>> intersectingEdges;
    std::vector<geometry::Vector3> intersectingVertices;
    std::optional<geometry::Vector3> foldOnSource;
    bool selfIntersects = false;
    bool intersectionTestCompleted = false;
};

[[nodiscard]] base::Result<ThickenInspection> InspectThickenAppearance(
    modeling::KernelShapeHandle source, double thicknessMm,
    fabrication::ThicknessPlacement placement, const geometry::GeometryTolerance& tolerance);

} // namespace kachakacha::v2::kernel::detail
