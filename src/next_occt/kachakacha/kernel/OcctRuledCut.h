#pragma once
#include "kachakacha/kernel/OcctBoolean.h"
namespace kachakacha::v2::kernel::detail {
// New intersection previews and histories that explicitly require this retry.
[[nodiscard]] base::Result<BooleanBuildResult> BuildPanelIntersection(
    modeling::KernelShapeHandle first, modeling::KernelShapeHandle second,
    double toleranceMm, bool& usedKnots);
// Explicitly opted-in history only. Legacy callers use BuildBooleans.
[[nodiscard]] base::Result<BooleanBuildResult> BuildPanelCuts(
    modeling::KernelShapeHandle stock, const std::vector<modeling::KernelShapeHandle>& tools,
    double toleranceMm, bool& usedRecovery, bool* usedSeam = nullptr);
}
#ifdef KACHACAD_V2_WITH_OCCT
#include <TopoDS_Shape.hxx>
class gp_Pnt;
namespace kachakacha::v2::kernel::detail {
[[nodiscard]] TopoDS_Shape RetryKnotCommon(const TopoDS_Shape& a, const TopoDS_Shape& b,
    const gp_Pnt& witness, double toleranceMm);
// A scheduling hint only. Never used to establish actual interference.
[[nodiscard]] bool IsRuledCutPair(const TopoDS_Shape& stock, const TopoDS_Shape& tool);
// Single tool only, explicitly versioned separately from ruled band cuts.
[[nodiscard]] TopoDS_Shape RetrySeamCut(const TopoDS_Shape& stock, const TopoDS_Shape& tool,
    double stockVolume, double toolVolume, double volumeTolerance, double toleranceMm);
// For contradictory, nearly unchanged cuts only. The caller must still check
// residual material and apply the normal original-unit export checks.
[[nodiscard]] TopoDS_Shape RetryRuledCut(const TopoDS_Shape& stock, const TopoDS_Shape& tool,
    double stockVolume, double toolVolume, double volumeTolerance, double toleranceMm,
    const TopoDS_Shape& opposite = {}, double oppositeVolume = 0, bool parallel = false);
}
#endif
