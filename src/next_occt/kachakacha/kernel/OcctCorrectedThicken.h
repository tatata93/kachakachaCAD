#pragma once
#include "kachakacha/kernel/OcctThicken.h"

namespace kachakacha::v2::kernel::detail {
inline constexpr double kCorrectedOffsetErrorFraction = .75;

// Explicitly selected correction, never a silent fallback from strict mode.
base::Result<ThickenedSolid> CorrectedThicken(modeling::KernelShapeHandle source,
    double thickness, fabrication::ThicknessPlacement placement,
    const geometry::GeometryTolerance& tolerance);

std::optional<ThickenedSolid> DirectionalCorrectedThicken(modeling::KernelShapeHandle source,
    double thickness, fabrication::ThicknessPlacement placement,
    const geometry::GeometryTolerance& tolerance);
}
