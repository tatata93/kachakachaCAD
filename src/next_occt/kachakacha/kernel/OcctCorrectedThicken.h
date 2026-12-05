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
    const geometry::GeometryTolerance& tolerance,
    std::optional<geometry::Vector3>* sweep = nullptr);

// The sweep is populated only when the returned solid is the translated source.
base::Result<ThickenedSolid> ThickenSurfaceWithCorrectionSweep(modeling::KernelShapeHandle source,
    double thickness, fabrication::ThicknessPlacement placement, const geometry::GeometryTolerance& tolerance,
    bool correctOpposite, std::optional<geometry::Vector3>& sweep);

// One-sided correction for a bounded trimmed spline using a fitted opposite face.
std::optional<ThickenedSolid> FitTrimmedCorrectedThicken(modeling::KernelShapeHandle source,
    double thickness, fabrication::ThicknessPlacement placement,
    const geometry::GeometryTolerance& tolerance);
}
