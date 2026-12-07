#include "kachakacha/kernel/OcctContactStop.h"
#include "kachakacha/kernel/OcctContactStopDetail.h"
#include "kachakacha/kernel/OcctExtrude.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctSolidExport.h"

#include <cmath>
#include <iomanip>
#include <sstream>
#include <utility>

#ifdef KACHACAD_V2_WITH_OCCT
#include <Standard_Failure.hxx>
#include <TopoDS_Shape.hxx>
#endif

namespace kachakacha::v2::kernel {
#ifdef KACHACAD_V2_WITH_OCCT
base::Result<double> detail::StoppedVolume(modeling::KernelShapeHandle handle, double tolerance, bool changed)
{
    if (!changed) return ShapeVolume(handle);
    const auto check = CheckSolidForExport(handle, tolerance);
    if (!check.HasValue() || !check.Value().Ok())
        return base::Result<double>::Failure(ContactFailure("停止後の閉鎖性・体積・自己交差の検査に失敗しました。", {}));
    return base::Result<double>::Success(check.Value().volumeMm3);
}
#endif
namespace {
using Parts = std::vector<ThickenedSolid>;
using PartsResult = base::Result<ContactThicknessBuild>;

#ifdef KACHACAD_V2_WITH_OCCT
struct PendingThicknessParts {
    Parts parts;
    ~PendingThicknessParts()
    {
        for (const auto& part : parts) ReleaseShape(part.handle);
    }
};

std::string ContactReport(const detail::StoppedShape& stopped, const std::string& correction)
{
    std::string message = stopped.changed ? "最初に接触した位置で厚みを切り詰めました。"
        : "指定した厚みの範囲に、接触停止で切り詰める箇所はありません。";
    message += correction;
    if (stopped.relievedJunction)
        message += "\n線で接していた箇所に、半径0.001 mmの逃げを設けました。";
    if (stopped.edgeProjectionBoundMm > 0) {
        std::ostringstream boundText;
        const double roundedUp = std::ceil(stopped.edgeProjectionBoundMm * 1e9) / 1e9;
        boundText << std::fixed << std::setprecision(9) << roundedUp;
        message += "\n停止範囲の縁の位置ずれ上限（" + boundText.str() + " mm）";
    }
    return message;
}

std::optional<base::Diagnostic> AppendStoppedPart(Parts& parts, const TopoDS_Shape& shape,
    double thickness, double tolerance, bool validate, std::optional<double> verifiedVolume)
{
    detail::ShapeGuard owned{StoreShape(shape)};
    const auto volume = verifiedVolume ? base::Result<double>::Success(*verifiedVolume)
        : detail::StoppedVolume(owned.handle, tolerance, validate);
    if (!volume.HasValue()) return volume.FirstDiagnostic();
    ThickenedSolid part;
    part.handle = owned.handle;
    part.volumeMm3 = volume.Value();
    part.thicknessMm = thickness;
    const auto wires = OutputBoundaryWires(part.handle, tolerance);
    if (wires.HasValue())
        for (const auto& wire : wires.Value()) part.edges.insert(part.edges.end(), wire.begin(), wire.end());
    parts.push_back(std::move(part));
    owned.handle = {};
    return {};
}
#endif

PartsResult BuildThicknessParts(modeling::KernelShapeHandle source, double thickness,
    fabrication::ThicknessPlacement placement, const std::vector<ContactStopTarget>& targets,
    const geometry::GeometryTolerance& tolerance, bool correctOpposite, bool separate)
{
#ifdef KACHACAD_V2_WITH_OCCT
    if (targets.empty()) {
        const auto nominal = ThickenSurface(source, thickness, placement, tolerance, correctOpposite);
        if (!nominal.HasValue()) return PartsResult::Failure(nominal.Diagnostics());
        return PartsResult::Success({{nominal.Value()}}, nominal.Diagnostics());
    }
    try {
        std::string correction;
        auto stopped = detail::BuildStoppedThicknessShape(source, thickness, placement, targets,
            tolerance, correctOpposite, separate, correction);
        if (!stopped.HasValue() && !correctOpposite && placement != fabrication::ThicknessPlacement::Centered) {
            if (auto nearPlane = detail::TryNearPlanarThicknessContact(source, thickness, placement, targets, tolerance,
                    separate, stopped.FirstDiagnostic().entityIds))
                stopped = base::Result<detail::StoppedShape>::Success(std::move(*nearPlane));
        }
        if (!stopped.HasValue()) return PartsResult::Failure(stopped.Diagnostics());

        const auto& value = stopped.Value();
        const auto components = detail::ContactPieces(value.shape,separate);
        if (components.empty())
            return PartsResult::Failure(detail::ContactFailure("接触停止後に立体が残りません。", value.contactOwners));

        PendingThicknessParts pending;
        pending.parts.reserve(components.size());
        const bool single = components.size() == 1;
        const bool validate = value.changed || placement == fabrication::ThicknessPlacement::Centered || !single;
        for (const auto& component : components) {
            if (auto error = AppendStoppedPart(pending.parts, component, thickness, tolerance.modelLinearMm,
                    validate, single ? value.verifiedVolumeMm3 : std::nullopt))
                return PartsResult::Failure(detail::WithContactOwners(std::move(*error), value.contactOwners));
        }
        auto report = base::MakeInformation("KER-I006", ContactReport(value, correction));
        return PartsResult::Success({std::exchange(pending.parts, {})},
            {std::move(report)});
    } catch (const Standard_Failure&) {
        return PartsResult::Failure(detail::ContactFailure("形状の演算中にエラーが起きました。", {}));
    }
#else
    return PartsResult::Failure(base::MakeError(kContactStopFailure, "接触で止めた閉じた立体を作れません。",
        "このビルドでは立体計算を使用できません。"));
#endif
}
} // namespace

base::Result<ThickenedSolid> ThickenUntilContact(modeling::KernelShapeHandle source, double thickness,
    fabrication::ThicknessPlacement placement, const std::vector<ContactStopTarget>& targets,
    const geometry::GeometryTolerance& tolerance, bool correctOpposite)
{
    using Result = base::Result<ThickenedSolid>;
    const auto parts = BuildThicknessParts(source, thickness, placement, targets, tolerance, correctOpposite, false);
    if (!parts.HasValue()) return Result::Failure(parts.Diagnostics());
    return Result::Success(parts.Value().parts.front(), parts.Diagnostics());
}

PartsResult ThickenPartsUntilContact(modeling::KernelShapeHandle source, double thickness,
    fabrication::ThicknessPlacement placement, const std::vector<ContactStopTarget>& targets,
    const geometry::GeometryTolerance& tolerance, bool correctOpposite)
{
    return BuildThicknessParts(source, thickness, placement, targets, tolerance, correctOpposite, true);
}

} // namespace kachakacha::v2::kernel
