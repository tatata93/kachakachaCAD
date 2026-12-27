#include "kachakacha/kernel/OcctContactStop.h"
#include "kachakacha/kernel/OcctContactStopDetail.h"
#include "kachakacha/kernel/OcctExtrude.h"
#include "kachakacha/kernel/OcctSurfaceExtrude.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctSolidExport.h"

#include <cmath>
#include <iomanip>
#include <sstream>
#include <utility>

#ifdef KACHACAD_V2_WITH_OCCT
#include <Standard_Failure.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRep_Builder.hxx>
#include <TopoDS_Compound.hxx>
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
    const geometry::GeometryTolerance& tolerance, bool correctOpposite, bool separate, domain::ThickenSideMethod sideMethod)
{
#ifdef KACHACAD_V2_WITH_OCCT
    if (targets.empty()) {
        const auto nominal = ThickenSurface(source, thickness, placement, tolerance, correctOpposite, sideMethod);
        if (!nominal.HasValue()) return PartsResult::Failure(nominal.Diagnostics());
        return PartsResult::Success({{nominal.Value()}}, nominal.Diagnostics());
    }
    try {
        std::string correction;
        auto stopped = detail::BuildStoppedThicknessShape(source, thickness, placement, targets,
            tolerance, correctOpposite, separate, correction, sideMethod);
        if (!stopped.HasValue() && sideMethod == domain::ThickenSideMethod::Legacy
            && !correctOpposite && placement != fabrication::ThicknessPlacement::Centered) {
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
    const geometry::GeometryTolerance& tolerance, bool correctOpposite, domain::ThickenSideMethod sideMethod)
{
    using Result = base::Result<ThickenedSolid>;
    const auto parts = BuildThicknessParts(source, thickness, placement, targets, tolerance, correctOpposite, false, sideMethod);
    if (!parts.HasValue()) return Result::Failure(parts.Diagnostics());
    return Result::Success(parts.Value().parts.front(), parts.Diagnostics());
}

PartsResult ThickenPartsUntilContact(modeling::KernelShapeHandle source, double thickness,
    fabrication::ThicknessPlacement placement, const std::vector<ContactStopTarget>& targets,
    const geometry::GeometryTolerance& tolerance, bool correctOpposite, domain::ThickenSideMethod sideMethod)
{
    return BuildThicknessParts(source, thickness, placement, targets, tolerance, correctOpposite, true, sideMethod);
}

#ifdef KACHACAD_V2_WITH_OCCT
namespace {
using SweepResult = base::Result<ExtrudeBuildResult>;

struct SweepOwner {
    const ExtrudeBuildResult& value;
    ~SweepOwner() { for (const auto& part : value.parts) ReleaseShape(part.handle); }
};

SweepResult LinearSide(modeling::KernelShapeHandle source, const DirectedThickness& request,
    const geometry::Vector3& axis, const std::vector<ContactStopTarget>& contacts,
    const geometry::GeometryTolerance& tolerance)
{
    if (request.toFace) {
        modeling::ExtrudeRequest end;
        end.customDirection = axis;
        if (request.plane) {
            end.targetKind = modeling::ExtrudeTargetKind::Plane;
            end.targetPlane = *request.plane;
        }
        return BuildExtrudeToFace(end, source, request.target, tolerance, request.offsetMm);
    }
    const bool centered = request.placement == fabrication::ThicknessPlacement::Centered;
    const double length = centered ? request.distanceMm / 2 : request.distanceMm;
    auto nominal = BuildSurfaceExtrude(source,axis,centered && contacts.empty() ? -length : 0.,length,tolerance);
    if (!nominal.HasValue() || contacts.empty()) return nominal;
    SweepOwner cleanup{nominal.Value()};
    auto clipped = StopExtrusionAtContacts(nominal.Value(),axis,length,contacts,tolerance);
    if (!clipped.HasValue()) return clipped;
    auto notes = nominal.Diagnostics();
    for (const auto& d : clipped.Diagnostics()) notes.push_back(d);
    notes.push_back(base::MakeInformation("KER-I006",
        clipped.Value().totalVolumeMm3 < nominal.Value().totalVolumeMm3
            ? "指定方向の最初の接触で止めました。" : "指定距離内で切り詰めた箇所はありません。"));
    return SweepResult::Success(std::move(clipped.Value()),std::move(notes));
}

TopoDS_Compound CompoundOf(const ExtrudeBuildResult& parts)
{
    BRep_Builder builder;
    TopoDS_Compound compound;
    builder.MakeCompound(compound);
    for (const auto& part:parts.parts) {
        TopoDS_Shape solid;
        if (!LookupShape(part.handle,solid)) return {};
        builder.Add(compound,solid);
    }
    return compound;
}
}
#endif

PartsResult ThickenAlongDirection(modeling::KernelShapeHandle source, const DirectedThickness& request,
    const std::vector<ContactStopTarget>& contacts, const geometry::GeometryTolerance& tolerance)
{
#ifdef KACHACAD_V2_WITH_OCCT
    if (!request.direction.IsFinite() || request.direction.Length()<1.e-9)
        return PartsResult::Failure(base::MakeError("EXT-007","方向にゼロ以外のベクトルを指定してください。",{}));
    if (!request.toFace && (!std::isfinite(request.distanceMm) || request.distanceMm<=tolerance.modelLinearMm))
        return PartsResult::Failure(base::MakeError("EXT-007","移動距離を正の値にしてください。",{}));
    if (request.toFace && !contacts.empty())
        return PartsResult::Failure(base::MakeError("EXT-003","終端の面と接触停止は同時に使えません。",{}));
    try {
        using Placement = fabrication::ThicknessPlacement;
        const auto axis=geometry::Normalized(request.direction,1.e-12)
            * (!request.toFace && request.placement==Placement::Inside ? -1. : 1.);
        const auto first = LinearSide(source,request,axis,contacts,tolerance);
        if (!first.HasValue()) return PartsResult::Failure(first.Diagnostics());
        SweepOwner cleanup{first.Value()};
        auto notes=first.Diagnostics();
        TopoDS_Shape material=CompoundOf(first.Value());
        if (!request.toFace && request.placement==Placement::Centered && !contacts.empty()) {
            const auto second=LinearSide(source,request,axis*-1.,contacts,tolerance);
            if (!second.HasValue()) return PartsResult::Failure(second.Diagnostics());
            SweepOwner other{second.Value()};
            for (const auto& note:second.Diagnostics()) notes.push_back(note);
            BRepAlgoAPI_Fuse join;
            if (!detail::Perform(join,material,CompoundOf(second.Value())))
                return PartsResult::Failure(detail::ContactFailure("中央の両側を結合できません。",{}));
            material=join.Shape();
        }
        const auto pieces=detail::ContactPieces(material,true);
        if (pieces.empty()) return PartsResult::Failure(detail::ContactFailure("指定方向に材料が残りません。",{}));
        PendingThicknessParts pending;
        for (const auto& piece : pieces) {
            if (auto error = AppendStoppedPart(pending.parts,piece,request.toFace ? 0. : request.distanceMm,
                    tolerance.modelLinearMm,true,std::nullopt)) return PartsResult::Failure(std::move(*error));
        }
        return PartsResult::Success({std::exchange(pending.parts,{})},std::move(notes));
    } catch (const Standard_Failure& e) {
        return PartsResult::Failure(base::MakeError("EXT-008","指定方向で立体化できません。",e.what()));
    }
#else
    (void)source; (void)request; (void)contacts; (void)tolerance;
    return PartsResult::Failure(base::MakeError("KER-E005","幾何カーネルが必要です。",{}));
#endif
}
} // namespace kachakacha::v2::kernel
