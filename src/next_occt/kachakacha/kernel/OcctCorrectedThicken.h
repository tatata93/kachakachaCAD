#pragma once
#include "kachakacha/kernel/OcctThicken.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include <Geom_BSplineSurface.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Solid.hxx>
#endif

namespace kachakacha::v2::kernel::detail {
inline constexpr double kCorrectedOffsetErrorFraction = .75;

struct CorrectedFitBoundary;
#ifdef KACHACAD_V2_WITH_OCCT
struct CorrectedFitBoundary {
    TopoDS_Face source;
    occ::handle<Geom_BSplineSurface> opposite;
};

std::optional<TopoDS_Solid> TrimOccupiedFittedStart(const CorrectedFitBoundary& fit,
    const TopoDS_Solid& obstacle, double tolerance);
std::optional<TopoDS_Solid> BuildFittedStartWall(const CorrectedFitBoundary& fit,
    const TopoDS_Face& start, const TopoDS_Face& retained, double sewing);
#endif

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
    bool correctOpposite, std::optional<geometry::Vector3>& sweep, CorrectedFitBoundary* fit = nullptr,
    domain::ThickenSideMethod sideMethod = domain::ThickenSideMethod::Legacy);

// One-sided correction for a bounded trimmed spline using a fitted opposite face.
std::optional<ThickenedSolid> FitTrimmedCorrectedThicken(modeling::KernelShapeHandle source,
    double thickness, fabrication::ThicknessPlacement placement,
    const geometry::GeometryTolerance& tolerance, CorrectedFitBoundary* fit = nullptr);
}
