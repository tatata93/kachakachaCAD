#pragma once

#include "kachakacha/app/ShapeRebuild.h"
#include "kachakacha/modeling/GuideSurfaceResult.h"
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace v2ui {
struct PartHistoryPlan {
    std::vector<std::string> removed;
    std::vector<kachakacha::v2::app::ShapeRebuildStep> added;
    std::optional<kachakacha::v2::app::ShapeRebuildStep> replacement;
};

// Reuse requires equal source definitions and coherent native maps. A single
// edited wire can also qualify when only one existing extrusion consumes it.
// Fabrication model additions and removals preserve the unchanged native shapes.
[[nodiscard]] std::optional<PartHistoryPlan> PlanPartHistory(
    const kachakacha::v2::document::DocumentSnapshot& before,
    const kachakacha::v2::document::Document& afterDocument,
    const std::map<std::string,kachakacha::v2::modeling::KernelShapeHandle>& parts,
    const std::map<std::string,kachakacha::v2::modeling::KernelShapeHandle>& guides);

void RemoveHistoryParts(const PartHistoryPlan&,
    std::map<std::string,kachakacha::v2::modeling::KernelShapeHandle>& parts,
    std::map<std::string,kachakacha::v2::modeling::KernelShapeHandle>& guides);
}
