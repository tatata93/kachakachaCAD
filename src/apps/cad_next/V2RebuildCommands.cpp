#include "V2ExtrudeReferenceState.h"
//! 開き直したときに、立体と面を作り直す。
//!
//! 実形状(OCCT の形)は文書に持たない。持つと、入力を直したのに形が古いまま、
//! という食い違いが起きる。そのかわり **開いたときに作り方から作り直す** 必要がある。
//! これをしていなかったので、保存して開き直すと立体も面も消えていた。
//! 一覧には名前が残り、線も残るので、消えたことに気づきにくい。
//! 気づかないまま STEP で出そうとして、はじめて「立体がありません」と言われる。
//!
//! どれをどの順で作り直すかは core(app/ShapeRebuild.h)が決める。
//! ここはその段取りに従って、作ったときと同じ道をもう一度通すだけである。

#include "V2MainWindow.h"
#include "V2PatternDock.h"
#include "V2WireSource.h"
#include "V2ShapeLifetime.h"
#include "V2DocumentOpen.h"
#include "V2DocumentTiming.h"
#include "V2EvaluationCache.h"
#include "V2GeometryJob.h"
#include "V2GuideBuildJobs.h"
#include "V2ExtrudeBuildJobs.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctFaceQuery.h"
#include "V2EdgeFinishTool.h"
#include "V2ShellSplitTool.h"
#include "V2SolidTool.h"
#include "V2SurfaceEditTool.h"

#include "kachakacha/app/ShapeRebuild.h"
#include "kachakacha/domain/Feature.h"
#include "kachakacha/modeling/GuideSurfaceInput.h"
#include "kachakacha/modeling/WireCage.h"

#include "kachakacha/kernel/OcctExtrude.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctBoolean.h"
#include "kachakacha/kernel/OcctRuledCut.h"
#include "kachakacha/kernel/OcctThicken.h"
#include "kachakacha/kernel/OcctWireCage.h"

#include <QString>

#include <string>
#include <vector>

using kachakacha::v2::base::EntityId;
using kachakacha::v2::geometry::CurveSegment;

kachakacha::v2::modeling::ExtrudeRequest v2ui::SavedExtrudeRequest(
    const kachakacha::v2::domain::ExtrudeDefinition& definition,
    std::vector<kachakacha::v2::modeling::ExtrudeProfile> profiles) {
    using namespace kachakacha::v2;
    modeling::ExtrudeRequest request;request.profiles=std::move(profiles);
    request.directionMode=modeling::ExtrudeDirectionMode::CustomXYZ;request.customDirection=definition.direction;
    request.extent=static_cast<modeling::ExtrudeExtentMode>(definition.extentMode);
    request.distanceMm=definition.distance.value;request.secondDistanceMm=definition.secondDistanceMm;
    request.outputs.part=true;request.outputs.endProfileWire=true;request.outputs.sideBoundaryWires=true;
    request.booleanMode=static_cast<modeling::ExtrudeBooleanMode>(definition.booleanMode);
    return request;
}

bool V2MainWindow::RebuildExtrudeShape(const kachakacha::v2::domain::Feature& feature,
    const EntityId& output, std::size_t ordinal)
{
    using kachakacha::v2::modeling::AnalyzeExtrudeRequest;
    using kachakacha::v2::modeling::ExtrudeRequest;

    const auto* definition =
        std::get_if<kachakacha::v2::domain::ExtrudeDefinition>(&feature.definition);
    if (definition == nullptr) {
        return false;
    }
    if (!definition->profiles.empty()
        && guideShapes_.count(definition->profiles.front().ToString()) != 0) {
        return RebuildSurfaceExtrude(*definition, output, ordinal);
    }
    // Independent jobs have already resolved and validated their immutable source profiles.
    const bool takeBeforeProfiles = V2DocumentOpen::IsWorker()
        && !qEnvironmentVariableIsSet("KACHACAD_OPEN_RECHECK_EXTRUDE_PROFILE");
    auto result = takeBeforeProfiles ? V2ExtrudeBuildJobs::Take(*this,feature.id) : std::nullopt;
    if (!result) {
        const auto& tolerance = session_->GetDocument().Snapshot().settings.tolerance;
        ExtrudeRequest request=v2ui::SavedExtrudeRequest(*definition,ExtrudeProfilesFor(definition->profiles,definition->profileSeeds));
        if (request.profiles.empty()) {
            return false;
        }
        // 足す・引くも作り直す。相手は定義が覚えている立体である。
        kachakacha::v2::modeling::KernelShapeHandle booleanTarget;
        if (request.booleanMode != kachakacha::v2::modeling::ExtrudeBooleanMode::NewPart) {
            if (definition->targets.empty()) {
                return false;
            }
            const auto found = partShapes_.find(definition->targets.front().ToString());
            if (found == partShapes_.end()) {
                return false;
            }
            booleanTarget = found->second;
            request.hasSelectedPart = true;
        }
        result = [&]() {
            if (!takeBeforeProfiles) {
                if (auto ready=V2ExtrudeBuildJobs::Take(*this,feature.id)) return std::move(*ready);
            }
            if (request.extent == kachakacha::v2::modeling::ExtrudeExtentMode::ToTarget || definition->endCap.Planar()) {
                kachakacha::v2::app::ExtrudeChoice choice;
                choice.customDirection = definition->direction;
                choice.direction = kachakacha::v2::modeling::ExtrudeDirectionMode::CustomXYZ;
                choice.extent = request.extent;
                choice.distanceMm = request.distanceMm; choice.secondDistanceMm = request.secondDistanceMm;
                RestoreExtrudeReference(choice, *definition);
                if (!choice.targetEntityId.has_value() && !definition->targets.empty()) choice.targetEntityId = definition->targets.back();
                auto targeted = BuildToTarget(choice, request.profiles);
                if (targeted.HasValue() && request.hasSelectedPart && targeted.Value().parts.size() == 1) {
                    const auto operation = request.booleanMode == kachakacha::v2::modeling::ExtrudeBooleanMode::AddToPart
                        ? kachakacha::v2::kernel::BooleanOperation::Union : kachakacha::v2::kernel::BooleanOperation::Difference;
                    const auto combined = kachakacha::v2::kernel::BuildBoolean(operation, booleanTarget,
                        targeted.Value().parts[0].handle, tolerance.modelLinearMm);
                    if (!combined.HasValue()) return decltype(targeted)::Failure(combined.Diagnostics());
                    auto updated = targeted.Value();
                    updated.parts[0].handle = combined.Value().handle;
                    targeted = decltype(targeted)::Success(std::move(updated));
                }
                return targeted;
            }
            const auto analysis = AnalyzeExtrudeRequest(request, tolerance);
            if (!analysis.HasValue()) return kachakacha::v2::base::Result<kachakacha::v2::kernel::ExtrudeBuildResult>::Failure(analysis.Diagnostics());
            return kachakacha::v2::kernel::BuildExtrude(request, analysis.Value(), tolerance, booleanTarget);
        }();
    }
    const auto& built = *result;
    // 同じ定義の押し出しが並ぶとき(1 回で N 個できた部品)は、作った順の番号の立体を取る。
    // 先頭だけを取ると、2 個目以降が 1 個目の写しになる。数が合わなければ作り直せない。
    if (!built.HasValue() || ordinal >= built.Value().parts.size()) {
        if (!built.HasValue()) ReportDiagnostics(built.Diagnostics());
        else SetStatus(QStringLiteral("押し出しの再生成: 出力の数が保存時と一致しません。"));
        return false;
    }
    const auto& made = built.Value();
    // 画面に出す辺は 1 つ目にだけ持たせる(同じ押し出しの辺を部品の数だけ重ねて描かない)。
    std::vector<CurveSegment> edges;
    if (ordinal == 0) {
        for (const auto& wire : made.endProfileWires) {
            edges.insert(edges.end(), wire.begin(), wire.end());
        }
        for (const auto& wire : made.sideBoundaryWires) {
            edges.insert(edges.end(), wire.begin(), wire.end());
        }
    }
    partShapes_[output.ToString()] = made.parts[ordinal].handle;
    partEdges_[output.ToString()] = std::move(edges);
    // 端の輪郭は外周ごとに 1 本(部品と同じ並び)。数が合うときだけ番号で取る。
    if (made.endProfileWires.size() == made.parts.size()) {
        partFlatBoundary_[output.ToString()] = made.endProfileWires[ordinal];
    } else if (ordinal == 0 && !made.endProfileWires.empty()) {
        partFlatBoundary_[output.ToString()] = made.endProfileWires.front();
    }
    return true;
}

bool V2MainWindow::RebuildWireCageShape(const kachakacha::v2::domain::Feature& feature,
    const EntityId& output)
{
    using kachakacha::v2::modeling::AnalyzeWireCage;
    using kachakacha::v2::modeling::CageEdgeInput;
    using kachakacha::v2::modeling::PlanWireCageParts;

    const auto* definition =
        std::get_if<kachakacha::v2::domain::CreatePartFromWireCageDefinition>(
            &feature.definition);
    if (definition == nullptr) {
        return false;
    }
    std::vector<CageEdgeInput> inputs;
    for(const auto& id:definition->wires) {
        if(std::any_of(inputs.begin(),inputs.end(),[&](const auto& c){return c.entityId==id;}))continue;
        for(const auto& curve:v2ui::SourceWireCurves(session_->GetDocument(),session_->Scene(),id))
            inputs.push_back(CageEdgeInput{curve.entityId,curve.segmentId,curve.segment});
    }
    if (inputs.size() < 3) {
        return false;
    }
    const auto& tolerance = session_->GetDocument().Snapshot().settings.tolerance;
    const auto analysis = AnalyzeWireCage(inputs, tolerance);
    if (!analysis.HasValue()) {
        return false;
    }
    std::vector<std::size_t> shells;
    for (std::size_t index = 0; index < analysis.Value().shells.size(); ++index) {
        shells.push_back(index);
    }
    const auto planned = PlanWireCageParts(analysis.Value(), shells);
    if (!planned.HasValue()) {
        return false;
    }
    const auto built = kachakacha::v2::kernel::BuildWireCageParts(inputs,
        analysis.Value(), planned.Value(), tolerance);
    if (!built.HasValue() || built.Value().empty()) {
        return false;
    }
    std::vector<CurveSegment> edges;
    for (const auto& input : inputs) {
        edges.push_back(input.segment);
    }
    partShapes_[output.ToString()] = built.Value().front().handle;
    partEdges_[output.ToString()] = std::move(edges);
    return true;
}

namespace {
// Match both sides of the preview worker's BRep transfer. Using native
// operands directly can select a different mesh diagonal on redo or reopen.
auto RebuildPanelBoolean(kachakacha::v2::modeling::KernelShapeHandle stock,
    const std::vector<kachakacha::v2::modeling::KernelShapeHandle>& tools, double tolerance,
    kachakacha::v2::domain::CutMethod method)
{
    using namespace kachakacha::v2;
    using Out = base::Result<kernel::BooleanBuildResult>;
    v2ui::ShapeListOwner copies{{}};
    auto inputs = tools;
    inputs.insert(inputs.begin(), stock);
    for (const auto input : inputs) {
        const auto data = kernel::CaptureOutputShape(input);
        if (!data.HasValue()) return Out::Failure(data.Diagnostics());
        const auto copy = kernel::RestoreOutputShape(data.Value());
        if (!copy.HasValue()) return Out::Failure(copy.Diagnostics());
        copies.values.push_back(copy.Value());
    }
    bool usedRuledCut = false;
    bool usedSeamCut = false;
    const bool seam = method == domain::CutMethod::TangentSeamV1;
    const bool common = method == domain::CutMethod::KnotIntersectionV1;
    if (common && tools.size() != 1)
        return Out::Failure(base::MakeError(kernel::kBooleanFailed, "交差する相手が1個必要です。", {}));
    bool usedKnots = false;
    const auto built = common
        ? kernel::detail::BuildPanelIntersection(copies.values.front(), copies.values.back(), tolerance, usedKnots)
        : kernel::detail::BuildPanelCuts(copies.values.front(),
            {copies.values.begin() + 1, copies.values.end()}, tolerance, usedRuledCut,
            seam ? &usedSeamCut : nullptr);
    if (!built.HasValue()) return built;
    copies.values.push_back(built.Value().handle);
    if (common && !usedKnots)
        return Out::Failure(base::MakeError(kernel::kBooleanFailed,
            "保存時の曲面板の交差を再現できませんでした。",
            "部品の形状と位置を確認し、交差をやり直してください。"));
    if (seam && !usedSeamCut)
        return Out::Failure(base::MakeError(kernel::kBooleanFailed,
            "曲面板の継ぎ目を保存時と同じ方法で切削できませんでした。",
            "土台と工具の形状を確認し、切削を作り直してください。"));
    const auto saved = kernel::CaptureOutputShape(built.Value().handle);
    if (!saved.HasValue()) return Out::Failure(saved.Diagnostics());
    const auto restored = kernel::RestoreOutputShape(saved.Value());
    if (!restored.HasValue()) return Out::Failure(restored.Diagnostics());
    auto result = built.Value();
    result.handle = restored.Value();
    return Out::Success(result, built.Diagnostics());
}
}

bool V2MainWindow::RebuildBooleanShape(const kachakacha::v2::domain::Feature& feature,
    const EntityId& output)
{

    const auto* definition =
        std::get_if<kachakacha::v2::domain::BooleanDefinition>(&feature.definition);
    if (definition == nullptr || definition->targets.empty()
        || definition->tools.empty()) {
        return false;
    }
    if (definition->fragmentIndex >= 0 && definition->tools.size() == 1) {
        const auto first = partShapes_.find(definition->targets.front().ToString());
        const auto second = partShapes_.find(definition->tools.front().ToString());
        if (first == partShapes_.end() || second == partShapes_.end()) return false;
        const auto tolerance = session_->GetDocument().Snapshot().settings.tolerance.modelLinearMm;
        const auto built = definition->mode == 3
            ? kachakacha::v2::kernel::BuildLocalTrim(first->second, second->second, definition->contactRemovals, tolerance)
            : kachakacha::v2::kernel::BuildContact(first->second, second->second,
            false, definition->mode == 1, definition->mode == 2,
            session_->GetDocument().Snapshot().settings.tolerance.modelLinearMm);
        if (!built.HasValue()) return false;
        for (const auto& piece : built.Value().pieces) {
            if (piece.fragmentIndex == definition->fragmentIndex && piece.sourceSide == definition->contactSide) {
                partShapes_[output.ToString()] = piece.handle;
                return true;
            }
        }
        return false;
    }
    // 材料は先に作り直してある。評価順に従っているので、ここでは必ず見つかる。
    // 見つからないなら、材料の作り直しが失敗している。黙って作らない。
    const auto base = partShapes_.find(definition->targets.front().ToString());
    if (base == partShapes_.end()) {
        return false;
    }
    // 下見と同じB-Rep精度で再生成する。候補探索の距離は使わない。
    const double tolerance =
        session_->GetDocument().Snapshot().settings.tolerance.modelLinearMm;
    // 相手を順に足す・引く(何個でも。古い文書は相手 1 個)。
    std::vector<kachakacha::v2::modeling::KernelShapeHandle> tools;
    for (const auto& tool : definition->tools) {
        const auto other = partShapes_.find(tool.ToString());
        if (other == partShapes_.end()) return false;
        tools.push_back(other->second);
    }
    const bool panel = definition->cutMethod != kachakacha::v2::domain::CutMethod::Legacy;
    const auto built = panel
        ? RebuildPanelBoolean(base->second, tools, tolerance, definition->cutMethod)
        : kachakacha::v2::kernel::BuildBooleans(
            KernelBooleanOperation(kachakacha::v2::app::BooleanKindOfMode(definition->mode)),
            base->second, tools, tolerance);
    if (!built.HasValue()) {
        ReportDiagnostics(built.Diagnostics());
        return false;
    }
    // Earlier files stored disconnected Boolean results in a single output.
    // Preserve their geometry and references; new features store one output per solid.
    if(!panel&&feature.outputs.size()==1&&feature.outputs.front().entityId==output) {
        partShapes_[output.ToString()]=built.Value().handle;
        return true;
    }
    const auto split=kachakacha::v2::kernel::BooleanSolidComponents(built.Value().handle);
    kachakacha::v2::kernel::ReleaseShape(built.Value().handle);
    if(!split.HasValue()){ReportDiagnostics(split.Diagnostics());return false;}
    v2ui::ShapeListOwner pieces{split.Value()};
    if(pieces.values.size()!=feature.outputs.size()) {
        SetStatus(QStringLiteral("足す・引くの再生成: 部品の数が保存時と一致しません。入力と分割結果を確認してください。"));
        return false;
    }
    const auto at=std::find_if(feature.outputs.begin(),feature.outputs.end(),[&](const auto& item){return item.entityId==output;});
    if(at==feature.outputs.end())return false;
    partShapes_[output.ToString()] = pieces.Take(static_cast<std::size_t>(at-feature.outputs.begin()));
    return true;
}

bool V2MainWindow::RebuildThickenShape(const kachakacha::v2::domain::Feature& feature,
    const EntityId& output)
{
    const auto* definition =
        std::get_if<kachakacha::v2::domain::ThickenSurfaceDefinition>(&feature.definition);
    if (definition == nullptr) {
        return false;
    }
    // 面は先に作り直してある。評価順に従っているので、ここでは必ず見つかる。
    const auto found = guideShapes_.find(definition->surface.ToString());
    if (found == guideShapes_.end()) {
        return false;
    }
    const auto& tolerance = session_->GetDocument().Snapshot().settings.tolerance;
    // 相手の平面があれば「平面まで」、無ければ厚みで。作ったときと同じ道を通す。
    const auto frame = definition->targetPlane.has_value()
        ? WorkPlaneFrameOf(*definition->targetPlane)
        : std::nullopt;
    kachakacha::v2::modeling::KernelShapeHandle stop;
    const bool snapshot=!definition->targetFaceBrep.empty();
    if(snapshot) {
        const auto restored=kachakacha::v2::kernel::RestoreOutputShape(definition->targetFaceBrep);
        if(!restored.HasValue()){ReportDiagnostics(restored.Diagnostics());return false;}
        stop=restored.Value();
    } else if(definition->targetPlane) {
        const auto target=guideShapes_.find(definition->targetPlane->ToString());
        if(target!=guideShapes_.end())stop=target->second;
    }
    kachakacha::v2::modeling::ShapeMesh preparedMesh;
    const auto built = [&]{
        if(definition->targetPlane.has_value())return kachakacha::v2::kernel::ThickenSurfaceToFace(found->second,stop,frame,definition->targetOffsetMm,tolerance);
        const auto placement=static_cast<kachakacha::v2::fabrication::ThicknessPlacement>(definition->placement);
        if(!V2DocumentOpen::IsWorker()){
            const auto cached=V2GeometryJob::Thicken(this,found->second,definition->thickness.value,
                placement,std::nullopt,tolerance,false,definition->correctOpposite,&preparedMesh,true,
                nullptr,definition->sideMethod);
            if(cached.HasValue())return cached;
        }
        return kachakacha::v2::kernel::ThickenSurface(found->second,definition->thickness.value,placement,
            tolerance,definition->correctOpposite,definition->sideMethod);
    }();
    if(snapshot)kachakacha::v2::kernel::ReleaseShape(stop);
    if (!built.HasValue()) {
        ReportDiagnostics(built.Diagnostics());
        return false;
    }
    partShapes_[output.ToString()] = built.Value().handle;
    partEdges_[output.ToString()] = built.Value().edges;
    if(!preparedMesh.Empty())shapeMeshes_[built.Value().handle.value]=std::move(preparedMesh);
    return true;
}

//! 作り直しの 1 段(種類ごとに、作ったときと同じ道を通す)。RebuildKernelShapes から切り出した
//! (1 関数 100 行の門)。
bool V2MainWindow::RebuildOneShape(const kachakacha::v2::app::ShapeRebuildStep& step,
    const kachakacha::v2::domain::Feature& featureRef)
{
    const auto* feature = &featureRef;
    bool ok = false;
    switch (step.kind) {
    case kachakacha::v2::app::ShapeRebuildKind::FrozenShape: {
        const auto* frozen=std::get_if<kachakacha::v2::domain::FreezeDerivedDefinition>(&feature->definition);
        if(frozen==nullptr)break;
        const auto shape=kachakacha::v2::kernel::RestoreOutputShape(frozen->frozenBrep);
        if(!shape.HasValue()){ReportDiagnostics(shape.Diagnostics());break;}
        const auto* entity=session_->GetDocument().FindEntity(step.outputEntityId);
        if(entity==nullptr)break;
        if(entity->kind==kachakacha::v2::domain::EntityKind::Part) {
            partShapes_[step.outputEntityId.ToString()]=shape.Value();
            // The native BRep remains authoritative. Restore its pickable
            // edges too, as for an ordinary extrusion or thickened part.
            const auto edges=kachakacha::v2::kernel::OutputEdges(shape.Value(),
                session_->GetDocument().Snapshot().settings.tolerance.modelLinearMm);
            if(edges.HasValue())partEdges_[step.outputEntityId.ToString()]=edges.Value();
            else ReportDiagnostics(edges.Diagnostics());
        }
        else {
            guideShapes_[step.outputEntityId.ToString()]=shape.Value();
            const auto edges=kachakacha::v2::kernel::OutputEdges(shape.Value(),
                session_->GetDocument().Snapshot().settings.tolerance.modelLinearMm);
            if(edges.HasValue())guideEdges_[step.outputEntityId.ToString()]=edges.Value();
            else ReportDiagnostics(edges.Diagnostics());
            const auto count=kachakacha::v2::kernel::ShapeFaceCount(shape.Value());
            if(count.HasValue() && count.Value()==1) {
                const auto sampled=kachakacha::v2::kernel::FaceSamplesOf(shape.Value(),0);
                if(sampled.HasValue())guideSamples_[step.outputEntityId.ToString()]=sampled.Value().samples;
                else ReportDiagnostics(sampled.Diagnostics());
            }
        }
        ok=true;break;
    }
    case kachakacha::v2::app::ShapeRebuildKind::Extrude:
        ok = RebuildExtrudeShape(*feature, step.outputEntityId, step.outputOrdinal);
        break;
    case kachakacha::v2::app::ShapeRebuildKind::WireCage:
        ok = RebuildWireCageShape(*feature, step.outputEntityId);
        break;
    case kachakacha::v2::app::ShapeRebuildKind::Boolean:
        ok = RebuildBooleanShape(*feature, step.outputEntityId);
        break;
    case kachakacha::v2::app::ShapeRebuildKind::GuideSurface:
        ok = RebuildGuideSurfaceShape(*feature, step.outputEntityId);
        break;
    case kachakacha::v2::app::ShapeRebuildKind::ThickenSurface:
        ok = RebuildThickenShape(*feature, step.outputEntityId);
        break;
    case kachakacha::v2::app::ShapeRebuildKind::FabricationModel:
        ok = RebuildFabricationModel(*feature, step.outputEntityId);
        break;
    case kachakacha::v2::app::ShapeRebuildKind::EditSurface:
        ok = surfaceEdit_ != nullptr && surfaceEdit_->Rebuild(*feature, step.outputEntityId);
        break;
    case kachakacha::v2::app::ShapeRebuildKind::TransformPart:
        ok = RebuildTransformPartShape(*feature, step.outputEntityId);
        break;
    case kachakacha::v2::app::ShapeRebuildKind::Solid:
        ok = solidTool_ != nullptr && solidTool_->Rebuild(*feature, step.outputEntityId);
        break;
    case kachakacha::v2::app::ShapeRebuildKind::EdgeFinish:
        ok = edgeFinishTool_ != nullptr
            && edgeFinishTool_->Rebuild(*feature, step.outputEntityId);
        break;
    case kachakacha::v2::app::ShapeRebuildKind::ShellSplit:
        ok = shellSplitTool_ != nullptr && shellSplitTool_->Rebuild(*feature, step.outputEntityId);
        break;
    }
    return ok;
}

void V2MainWindow::RebuildKernelShapes()
{
    // Ignore temporary generation/visibility changes; invalidate changed source geometry.
    RefreshExportCounts();
    // 覚えていた形をいったん捨てる。捨てないと、開く前の文書の形が混ざる。
    v2ui::ReleaseDocumentShapes(partShapes_,guideShapes_);
    partEdges_.clear();
    partFlatBoundary_.clear();
    guideShapes_.clear();
    guideEdges_.clear();
    guideSamples_.clear();
    fabricationModels_.clear();
    rebuildProblems_.clear();
    // 役割表も文書の線を指している。前の文書の表を残すと、無い線の行が並ぶ。
    guideTable_ = kachakacha::v2::modeling::GuideTable{};

    const auto snapshot = session_->GetDocument().Snapshot();
    const auto steps = kachakacha::v2::app::PlanShapeRebuild(snapshot);
    if (steps.empty()) {
        // 作り直すものが無くても、表と画面は空にし直す。ここで返すと前の表が残った。
        RefreshGuideTable();
        RefreshPartEdges();
        RefreshFabricationView();
        return;
    }
    int made = 0, completed = 0;
    V2EvaluationCache evaluated(*this,steps);
    std::vector<kachakacha::v2::app::ShapeRebuildStep> missing;
    for(const auto& step:steps)if(!evaluated.Available(step))missing.push_back(step);
    V2ExtrudeBuildJobs independentParts(*this,missing,[&](const auto& definition) {
        return v2ui::SavedExtrudeRequest(definition,ExtrudeProfilesFor(definition.profiles,definition.profileSeeds));
    });
    V2GuideBuildJobs independentGuides(*this,missing);
    V2ShellSplitTool::RebuildBatch splitBatch(*shellSplitTool_);
    V2DocumentTiming timing("rebuild");
    std::vector<std::string> failed;
    for (const auto& step : steps) {
        V2DocumentOpen::Progress(completed++,static_cast<int>(steps.size()),step.displayName);
        const auto* feature = session_->GetDocument().FindFeature(step.featureId);
        if (feature == nullptr) {
            continue;
        }
        const bool reused=failed.empty()&&evaluated.Restore(step);
        const bool ok = reused||RebuildOneShape(step, *feature);
        timing.Mark(("step-"+std::to_string(completed)+"-kind-"+std::to_string(static_cast<int>(step.kind))
            +(reused?"-cache":"")).c_str());
        if (ok) {
            ++made;
        } else {
            // 名前だけでは直せない。**なぜ作れなかったか** を一緒に残す。
            // 断った理由は、いま帯に出ている一文がいちばん近い。
            std::string name = step.displayName.empty()
                ? std::string(ShapeRebuildKindNameJa(step.kind))
                : step.displayName;
            const std::string why = StatusText().toStdString();
            if (!why.empty()) {
                name += "(" + why + ")";
            }
            failed.push_back(std::move(name));
            if(V2DocumentOpen::IsWorker())break;
        }
    }
    RefreshPartEdges();
    RefreshFabricationView();
    RefreshExportCounts();
    // 最後に作り直した面の表が残る。開いた直後に表が空だと、何を元に作ったか見えない。
    RefreshGuideTable();
    if (failed.empty()) {
        return;
    }
    // 作り直せなかったものは黙って捨てない。名前を出す。
    // 黙って捨てると、出そうとしたときに初めて気づくことになる。
    QString names;
    for (const std::string& name : failed) {
        if (!names.isEmpty()) {
            names += QStringLiteral("、");
        }
        names += QString::fromStdString(name);
    }
    // 帯はすぐ次の操作で書き換わる。作り直せなかったものは窓が覚えておく。
    // 覚えていないと、試験が落ちたときに「何が作れなかったのか」が残らない。
    rebuildProblems_ = names;
    // 開いたときだけでなく、取り消し・部材の編集のあとにも通る。「開きました」と言わない。
    // 知らせにも残す。帯は次の操作ですぐ書き換わるので、面が 3D から消えた理由が追えなくなる
    // (オーナー報告 2026-09-29: 面が一覧に残ったまま 3D から消えた)。
    const QString problem = QStringLiteral("作り直せなかった形: %1 — 文書には残っていますが 3D には出ません"
                                           "(上の知らせが理由です。線を選び直して面にし直すか、元に戻してください)。")
                                .arg(names);
    AddDiagnostic(problem);
    SetStatus(QStringLiteral("%1個の形を作り直しました。%2").arg(made).arg(problem));
}
