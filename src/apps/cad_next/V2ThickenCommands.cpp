//! 「厚み」を道具から始める(指示書 matrix P-10)。
//!
//! 厚みを押す → 面待ち → 3D で形状ガイドの面を押すと入る(押し直すと外れる) →
//! 作り方(外側/中央/内側/平面まで)を選ぶ → **実際に厚みを付けて** 出来上がりの稜線を
//! 下見 → Enter で確定。確定は下見に使った形をそのまま文書へ入れる
//! (V2BooleanCommands.cpp と同じ役目分け)。
//!
//! 面は 3D の札(SURFACE)と右の棚の欄に出て、「選び直す」で外せ、
//! 3D で押し直しても外れる。何が欄に入るかは core(app/ThickenInputState)が決める。

#include "V2MainWindow.h"
#include "V2ThickenPreviewState.h"
#include "V2ContactStopInput.h"
#include "V2GeometryJob.h"
#include "V2Calculation.h"
#include "V2SolidOutputPreview.h"
#include "V2GeneratedCurves.h"
#include "V2GeneratedBoundaryOutput.h"
#include "V2GeneratedBoundaryLinks.h"
#include "V2OutputPreview.h"
#include "V2SweptMaterialNote.h"

#include "V2ThickenDock.h"
#include "V2StockPanel.h"
#include "V2Viewport.h"

#include "kachakacha/app/CommandParameters.h"
#include "kachakacha/app/Selection.h"
#include "kachakacha/app/ThickenInputState.h"
#include "kachakacha/app/ToolRoleLabels.h"
#include "kachakacha/domain/Feature.h"
#include "kachakacha/kernel/OcctThicken.h"
#include "kachakacha/kernel/OcctThickenInspection.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctTessellate.h"

#include <QString>
#include <QCheckBox>
#include <QDialog>
#include <QFileDialog>
#include <QLabel>
#include <QObject>
#include <QPushButton>
#include <QScopeGuard>
#include <QVBoxLayout>
#include <QWidget>
#include "kachakacha/app/ExplorerModel.h"
#include "kachakacha/document/Commands.h"
#include <QScopedValueRollback>

#include <algorithm>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

using kachakacha::v2::base::EntityId;
using kachakacha::v2::domain::EntityKind;
using kachakacha::v2::fabrication::ThicknessPlacement;

namespace {
using kachakacha::v2::modeling::KernelShapeHandle;

class ThickenSourceShape {
public:
    ThickenSourceShape(KernelShapeHandle original, const std::string* brep) : handle(original)
    {
        if (!brep) return;
        const auto restored = kachakacha::v2::kernel::RestoreOutputShape(*brep);
        if (restored.HasValue()) {
            handle = restored.Value();
            owned_ = true;
        } else {
            error = restored.FirstSummaryJa();
        }
    }
    ~ThickenSourceShape() { if (owned_) kachakacha::v2::kernel::ReleaseShape(handle); }
    ThickenSourceShape(const ThickenSourceShape&) = delete;
    ThickenSourceShape& operator=(const ThickenSourceShape&) = delete;
    KernelShapeHandle handle;
    std::string error;
private:
    bool owned_ = false;
};

ThicknessPlacement EffectivePlacement(ThicknessPlacement placement, bool reversed)
{
    if (!reversed || placement == ThicknessPlacement::Centered) return placement;
    return placement == ThicknessPlacement::Outside ? ThicknessPlacement::Inside : ThicknessPlacement::Outside;
}

QString ConfirmationText(const char* label,std::size_t count,const kachakacha::v2::app::ThickenPreviewOutcome& outcome,
    bool toPlane,bool directed)
{
    if(directed)
        return QStringLiteral("%1　%2 部品を作りました。体積の合計 %3 mm³。")
            .arg(QString::fromUtf8(label)).arg(outcome.count).arg(outcome.volumeMm3,0,'g',6);
    if(toPlane)
        return QStringLiteral("%1　%2 部品を作りました。軸方向の範囲 %3 mm、体積の合計 %4 mm³。")
            .arg(QString::fromUtf8(label)).arg(outcome.count).arg(outcome.thicknessMm,0,'f',3).arg(outcome.volumeMm3,0,'g',6);
    if(outcome.corrected)return QStringLiteral("厚み: 反対面を補正しました。法線厚み（対応点・標本）%1〜%2 mm、位置ずれ最大 %3 mm / RMS（最大部材）%4 mm。")
        .arg(outcome.normalThicknessMinMm,0,'f',3).arg(outcome.normalThicknessMaxMm,0,'f',3)
        .arg(outcome.maxOffsetDeviationMm,0,'f',3).arg(outcome.rmsOffsetDeviationMm,0,'f',3);
    if(outcome.count>1)return QStringLiteral("%1: %2 枚の面から部品を %3 個作りました(体積の合計 %4 mm3)。")
        .arg(QString::fromUtf8(label)).arg(static_cast<int>(count)).arg(static_cast<int>(outcome.count))
        .arg(outcome.volumeMm3,0,'f',3);
    return QStringLiteral("%1: 厚み %2 mm、体積 %3 mm3 の部品を作りました。")
        .arg(QString::fromUtf8(label)).arg(outcome.thicknessMm,0,'f',3).arg(outcome.volumeMm3,0,'f',3);
}

void ReleaseThickenPreview(V2ThickenPreviewState& state)
{
    for(const auto handle:state.built)kachakacha::v2::kernel::ReleaseShape(handle);
    state.built.clear();
    state.builtSourceIndices.clear();
    state.builtEdges.clear();
    state.builtThickness.clear();
    state.builtMesh = {};
    state.builtMeshes.clear();state.builtWires.clear();state.materialWarnings.clear();
    state.outcome.available = false;
    state.outcome.count = 0;
}

void AppendThickenPreviewMesh(V2ThickenPreviewState& state, KernelShapeHandle handle,
    kachakacha::v2::modeling::ShapeMesh preparedMesh)
{
    using namespace kachakacha::v2;
    auto mesh = preparedMesh.Empty() ? kernel::BuildShapeMesh(handle)
        : base::Result<modeling::ShapeMesh>::Success(std::move(preparedMesh));
    if (!mesh.HasValue()) return;
    auto& preview = state.builtMesh;
    preview.edges.insert(preview.edges.end(), mesh.Value().edges.begin(), mesh.Value().edges.end());
    preview.triangles.insert(preview.triangles.end(), mesh.Value().triangles.begin(), mesh.Value().triangles.end());
    state.builtMeshes.emplace(handle.value, std::move(mesh.Value()));
}
template<class Lookup>
bool ApplyStockToThickness(V2ThickenPreviewState& preview, V2ThickenDock& dock,
    double thickness, double tolerance, Lookup lookup)
{
    auto& stock = V2StockPanel::Of(dock);
    if (!stock.Enabled()) return true;
    if (!kachakacha::v2::app::IncludesSolid(dock.OutputMode())) {
        ReleaseThickenPreview(preview);
        preview.outcome.refusalJa = "加工する場合は生成対象にソリッドを含めてください。";
        return false;
    }
    const auto cut = stock.Apply(preview.built, lookup, tolerance);
    ReleaseThickenPreview(preview);
    if (!cut.HasValue()) {
        preview.outcome.refusalJa = cut.FirstSummaryJa();
        return false;
    }
    preview.outcome.volumeMm3 = cut.Value().totalVolumeMm3;
    for (const auto& part : cut.Value().parts) {
        preview.built.push_back(part.handle);
        preview.builtSourceIndices.push_back(0);
        preview.builtThickness.push_back(thickness);
        preview.builtEdges.emplace_back();
        AppendThickenPreviewMesh(preview, part.handle, {});
    }
    if (preview.builtMeshes.size() == preview.built.size()) return true;
    preview.outcome.refusalJa = "加工結果を表示できません。";
    ReleaseThickenPreview(preview);
    return false;
}

auto BoundaryWiresFor(const V2ThickenPreviewState& state,
    kachakacha::v2::modeling::KernelShapeHandle handle,double tolerance)
{
    using namespace kachakacha::v2;
    using Result=base::Result<std::vector<std::vector<geometry::CurveSegment>>>;
    const auto found=state.builtWires.find(handle.value);
    if(found==state.builtWires.end()) {
        return V2GeneratedShapeBoundaries(handle,tolerance);
    }
    if(found->second.empty())return Result::Failure(base::MakeWarning("EXP-W002",
        "厚みの境界ワイヤーを作れません。","ソリッドのみを選んでください。"));
    return Result::Success(V2GeneratedBoundaryRuns(found->second,tolerance));
}
void AddThickenMeasurements(kachakacha::v2::app::ThickenPreviewOutcome& outcome,
    const kachakacha::v2::kernel::ThickenedSolid& built,bool first)
{
    outcome.volumeMm3+=built.volumeMm3;
    outcome.thicknessMm=std::max(outcome.thicknessMm,built.thicknessMm);
    outcome.corrected=outcome.corrected||built.corrected;
    outcome.normalThicknessMinMm=first?built.normalThicknessMinMm:std::min(outcome.normalThicknessMinMm,built.normalThicknessMinMm);
    outcome.normalThicknessMaxMm=std::max(outcome.normalThicknessMaxMm,built.normalThicknessMaxMm);
    outcome.maxOffsetDeviationMm=std::max(outcome.maxOffsetDeviationMm,built.maxOffsetDeviationMm);
    outcome.rmsOffsetDeviationMm=std::max(outcome.rmsOffsetDeviationMm,built.rmsOffsetDeviationMm);
}

V2ContactThicknessCache::Result AsThicknessBuild(
    const kachakacha::v2::base::Result<kachakacha::v2::kernel::ThickenedSolid>& result)
{
    using Result = V2ContactThicknessCache::Result;
    if (!result.HasValue()) return Result::Failure(result.Diagnostics());
    kachakacha::v2::kernel::ContactThicknessBuild build;
    build.parts.push_back(result.Value());
    return Result::Success(std::move(build), result.Diagnostics());
}

void AppendThicknessParts(V2ThickenPreviewState& state, std::size_t sourceIndex,
    const V2ContactThicknessCache::Result& built, kachakacha::v2::modeling::ShapeMesh preparedMesh,
    std::optional<std::vector<std::vector<kachakacha::v2::geometry::CurveSegment>>> preparedWires)
{
    for (const auto& note : built.Diagnostics()) state.outcome.boundaryNotesJa.push_back(
        (note.code=="THK-010"?"警告: ":"")+note.summaryJa+(note.code=="THK-010"?" "+note.detailsJa:std::string{}));
    const auto warnings = v2ui::SweptMaterialWarnings(built.Diagnostics());
    for (const auto& part : built.Value().parts) {
        const auto handle = part.handle;
        AddThickenMeasurements(state.outcome, part, state.built.empty());
        state.built.push_back(handle);
        state.builtSourceIndices.push_back(sourceIndex);
        state.builtEdges.push_back(part.edges);
        state.builtThickness.push_back(part.thicknessMm);
        state.materialWarnings[handle.value] = warnings;
        if (preparedWires) state.builtWires.emplace(handle.value, std::move(*preparedWires));
        AppendThickenPreviewMesh(state, handle, std::move(preparedMesh));
    }
}

V2ContactStopInput::Sources ThicknessContactSources(const std::vector<EntityId>& ids, const V2ThickenSourceFaces& faces,
    const V2StockPanel& stock)
{
    V2ContactStopInput::Sources sources;
    sources.reserve(ids.size());
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const auto& picked = faces[i];
        sources.push_back({ids[i], picked ? picked->ref.pickedFaceIndex : std::nullopt,
            picked ? picked->parentAtPick : KernelShapeHandle{}});
    }
    if (stock.Enabled()) for (const auto id : stock.stocks) sources.push_back({id, {}, {}});
    return sources;
}

auto BuildLinearThickness(V2MainWindow& window, V2ContactStopInput* contact,
    const V2ContactStopInput::Sources& sources, KernelShapeHandle source,
    const kachakacha::v2::kernel::DirectedThickness& request,
    const kachakacha::v2::geometry::GeometryTolerance& tolerance)
{
    using Result = V2ContactThicknessCache::Result;
    V2ContactStopInput::Targets stops;
    if (contact) {
        const auto targets=contact->Resolve(sources);
        if (!targets.HasValue()) return Result::Failure(targets.Diagnostics());
        stops=targets.Value();
        contact->RememberPreviewTargets(stops);
    }
    auto result=V2Calculation::Call(&window,"指定方向の立体を計算しています…",
        kachakacha::v2::kernel::ThickenAlongDirection,source,request,stops,tolerance);
    if (result.HasValue() || !contact) return result;
    auto diagnostics=result.Diagnostics();
    for (auto& d:diagnostics) d=contact->NameDiagnosticStops(std::move(d));
    return Result::Failure(std::move(diagnostics));
}

auto BuildStoppedThickness(V2MainWindow& window, V2ContactStopInput& contact,
    const kachakacha::v2::app::ThickenInputState& input, const V2ContactStopInput::Sources& sources,
    KernelShapeHandle source,
    ThicknessPlacement placement, const kachakacha::v2::geometry::GeometryTolerance& tolerance,
    V2ContactThicknessCache& cache, std::uint64_t revision, const std::string* pickedFace)
{
    using namespace kachakacha::v2;
    using Result = V2ContactThicknessCache::Result;
    const auto targets = contact.Resolve(sources);
    if (!targets.HasValue()) return Result::Failure(targets.Diagnostics());
    contact.RememberPreviewTargets(targets.Value());
    V2ContactThicknessCache::Request request{revision, pickedFace ? 0 : source.value,
        pickedFace ? *pickedFace : std::string{}, targets.Value(), input.thicknessMm,
        placement, input.correctOpposite, tolerance, input.sideMethod};
    auto cached = cache.Find(request);
    auto result = cached ? std::move(*cached) : V2Calculation::Call(&window,
        "厚みの接触停止を計算しています…", kernel::ThickenPartsUntilContact,
        source, input.thicknessMm, placement, targets.Value(), tolerance, input.correctOpposite,
        input.sideMethod);
    if (!cached) cache.Remember(std::move(request), result);
    if (result.HasValue()) return result;
    auto diagnostics = result.Diagnostics();
    for (auto& diagnostic : diagnostics) diagnostic = contact.NameDiagnosticStops(std::move(diagnostic));
    return Result::Failure(std::move(diagnostics));
}
}

//! 「厚み」を押す。構えていなければ構え、構えていれば何もしない
//! (足す・引くと違い、操作の切り替えが無いので2度目に意味が無い)。
void V2MainWindow::RunThickenTool(bool toPlane, bool fromExtrude)
{
    if (thicken_->shelfShown) {
        // 構えている間の2度目は確定(回転体・足す引くと同じ文法)。
        ConfirmThicken();
        return;
    }
    auto draft = fromExtrude ? std::move(thicken_->extrusionDraft) : std::nullopt;
    const auto linearSelection = fromExtrude ? viewport_->Selection() : kachakacha::v2::app::SelectionSet{};
    EndArmedTools();
    thicken_->fromExtrude = fromExtrude;
    thicken_->linearSelection = linearSelection;
    thicken_->reverseNormal = draft && draft->reverseNormal;
    thicken_->ClearSources();
    thicken_->sourceHint.clear();
    // 選んであった形状ガイドの面は、そのまま欄へ入れる(選んでから押す道も残す)。
    thicken_->input = kachakacha::v2::app::ThickenInputState{};
    thicken_->input.toPlane = toPlane;
    thicken_->input.placement = thicknessPlacement_;
    thicken_->input.thicknessMm = kachakacha::v2::app::ParameterValueOf(parameterDock_->Values(), kachakacha::v2::app::ParameterId::ThickenThicknessMm);
    const auto& document = session_->GetDocument();
    for (const EntityId& id : viewport_->Selection().entityIds) {
        const auto* entity = document.FindEntity(id);
        if (entity != nullptr && entity->kind == EntityKind::GuideSurface) {
            thicken_->AppendSource(id);
        }
        if(toPlane && entity && entity->kind==EntityKind::WorkPlane)thicken_->input.targetPlane=id;
    }
    if (draft) {
        thicken_->input = std::move(draft->input);
        thicken_->faces = std::move(draft->faces);
        thicken_->sourceHint = std::move(draft->sourceHint);
    } else {
        for (const auto& ref : viewport_->Selection().ordered) AddThickenFace(ref);
        if (fromExtrude && thicken_->input.surfaces.empty()) PrepareThickenProfile();
    }
    thicken_->shelfShown = true;
    RefreshRightShelves();
    viewport_->SetToolPickActive(true);
    viewport_->SetToolPickToggle(true);
    viewport_->SetToolCandidateFilter([this](const auto& pick) {
        const auto* entity = session_->GetDocument().FindEntity(pick.entityId);
        return entity && (entity->kind == EntityKind::GuideSurface
            || (entity->kind == EntityKind::Part && pick.pickedFaceIndex.has_value()));
    });
    MirrorThickenToSelection();
    RefreshThickenAll();
}

bool V2MainWindow::ExtrusionThicknessShown() const
{
    return thicken_->shelfShown && thicken_->fromExtrude;
}

void V2MainWindow::SwitchExtrusionDirectionMode()
{
    if (thicken_->refreshing || V2GeometryJob::Active()) return;
    if (!ExtrusionThicknessShown()) {
        RunThickenTool(false, true);
        return;
    }
    const auto selection = thicken_->linearSelection;
    auto draft = V2ThickenDraft{thicken_->input,thicken_->faces,thicken_->sourceHint,thicken_->reverseNormal};
    EndArmedTools();
    thicken_->extrusionDraft = std::move(draft);
    EndExtrudePreview(true);
    // Rebuild the regular preview from its own selection, with the existing dock settings.
    viewport_->SetSelection(selection);
    RefreshPendingCommand(false);
}

//! 3D の選択の印を、面の欄に合わせる。欄が正本。
void V2MainWindow::MirrorThickenToSelection()
{
    kachakacha::v2::app::SelectionSet mirrored;
    std::set<EntityId> seen;
    for (std::size_t i = 0; i < thicken_->input.surfaces.size(); ++i) {
        const auto id = thicken_->input.surfaces[i];
        if (seen.insert(id).second) mirrored.entityIds.push_back(id);
        const auto& face = thicken_->faces[i];
        if (face) {
            mirrored.ordered.push_back(face->ref);
            continue;
        }
        kachakacha::v2::app::SelectionRef ref;
        ref.entityId = id;
        mirrored.ordered.push_back(ref);
    }
    thicken_->mirror = mirrored.entityIds;
    thicken_->mirroring = true;
    viewport_->SetSelection(std::move(mirrored));
    thicken_->mirroring = false;
}

//! 3D の選択が変わった。形状ガイドの面が足されれば欄へ、外れれば欄からも外す(何枚でも)。
void V2MainWindow::RefreshThickenForSelectionChange()
{
    if (!thicken_->shelfShown || thicken_->mirroring || viewport_ == nullptr) {
        return;
    }
    const auto& now = viewport_->Selection().entityIds;
    // 押した当人が分かるなら、入っていれば外し、入っていなければ足す。
    if (const auto pick = viewport_->TakeLastToolPick(); pick.has_value()) {
        const auto* entity = session_->GetDocument().FindEntity(*pick);
        if (entity != nullptr && entity->kind == EntityKind::GuideSurface) {
            thicken_->ToggleGuide(*pick);
            MirrorThickenToSelection();
            RefreshThickenAll();
            return;
        }
    }
    bool changed = false;
    const auto& ordered=viewport_->Selection().ordered;
    for (std::size_t i=thicken_->input.surfaces.size();i>0;--i) {
        const auto id=thicken_->input.surfaces[i-1];
        const auto& face=thicken_->faces[i-1];
        bool selected=std::find(now.begin(),now.end(),id)!=now.end();
        if (selected && face && face->ref.pickedFaceIndex) {
            const auto sameOwner=[id](const auto& ref) { return ref.entityId==id && ref.pickedFaceIndex.has_value(); };
            if (std::any_of(ordered.begin(),ordered.end(),sameOwner))
                selected=std::any_of(ordered.begin(),ordered.end(),[&](const auto& ref) {
                    return sameOwner(ref) && ref.pickedFaceIndex==face->ref.pickedFaceIndex;
                });
        }
        if(!selected) {
            thicken_->RemoveSource(i-1);
            changed = true;
        }
    }
    for (const auto& ref : ordered) changed = AddThickenFace(ref) || changed;
    const auto& document = session_->GetDocument();
    for (const EntityId& id : now) {
        if (std::find(thicken_->mirror.begin(), thicken_->mirror.end(), id) != thicken_->mirror.end()) {
            continue;   // すでに映しているもの。
        }
        const auto* entity = document.FindEntity(id);
        if (entity != nullptr && entity->kind == EntityKind::GuideSurface) {
            thicken_->AppendSource(id);
            changed = true;
        }
    }
    MirrorThickenToSelection();   // 受けなかったもの(部品・線など)を選択に残さない。
    if (changed) {
        RefreshThickenAll();
    }
}

//! 面と作り方がそろっていれば **実際に厚みを付けて** 稜線を下見に出す。文書へは書かない。
void V2MainWindow::RefreshThickenPreview()
{
    const auto input=thicken_->input;
    const auto faces=thicken_->faces;
    const bool reversed = thicken_->reverseNormal;
    thicken_->outcome = kachakacha::v2::app::ThickenPreviewOutcome{};
    thicken_->refusedSource.reset();
    ReleaseThickenPreview(*thicken_);
    viewport_->HideToolPreview();
    auto* contact = thickenDock_->ContactStop();
    const bool stopped = !input.toPlane && contact && contact->Active();
    const auto sources = stopped ? ThicknessContactSources(input.surfaces, faces, V2StockPanel::Of(*thickenDock_)) : V2ContactStopInput::Sources{};
    if (contact) contact->SetDisplaySources(sources);
    if (!kachakacha::v2::app::ThickenReadyToBuild(thicken_->input)) return;
    thicken_->outcome.evaluated = true;
    const auto tolerance = session_->GetDocument().Snapshot().settings.tolerance;
    const auto revision = session_->GetDocument().Revision();
    std::optional<kachakacha::v2::modeling::WorkPlaneFrame> frame;
    if (thicken_->input.toPlane) {
        frame = WorkPlaneFrameOf(thicken_->input.targetPlane);
        if (!frame.has_value() && thicken_->input.targetFaceBrep.empty() && !guideShapes_.contains(thicken_->input.targetPlane.ToString())) {
            thicken_->outcome.refusalJa = "相手の作業平面の形がまだありません";
            return;
        }
    }
    RefreshThickenDock();
    using namespace kachakacha::v2;
    const auto end=guideShapes_.find(input.targetPlane.ToString());
    const ThickenSourceShape stop(end==guideShapes_.end()?KernelShapeHandle{}:end->second,
        input.toPlane&&!input.targetFaceBrep.empty()?&input.targetFaceBrep:nullptr);
    if (!stop.error.empty()) { thicken_->outcome.refusalJa=stop.error; return; }
    for (std::size_t index = 0; index < input.surfaces.size(); ++index) {
        const auto id=input.surfaces[index];
        const auto found = guideShapes_.find(id.ToString());
        const auto& face = faces[index];
        const ThickenSourceShape source(found==guideShapes_.end()?KernelShapeHandle{}:found->second,
            face ? &face->brep : nullptr);
        const auto* entity = session_->GetDocument().FindEntity(id);
        const std::string name = entity != nullptr ? entity->displayName : std::string("面");
        if (!source.error.empty() || source.handle.value == 0) {
            thicken_->outcome.refusalJa = name + ": " + (source.error.empty()?"面の形がまだありません":source.error);
            ReleaseThickenPreview(*thicken_);
            return;
        }
        kachakacha::v2::modeling::ShapeMesh preparedMesh;
        std::vector<std::vector<kachakacha::v2::geometry::CurveSegment>> preparedWires;
        const auto placement = EffectivePlacement(input.placement, reversed);
        const kernel::DirectedThickness linear{
            input.direction.value_or(geometry::Vector3{}) * (reversed ? -1. : 1.),input.thicknessMm,
            input.placement,input.toPlane,stop.handle,frame,input.targetOffsetMm};
        auto built = input.direction ? BuildLinearThickness(*this,stopped?contact:nullptr,sources,source.handle,linear,tolerance)
            : stopped ? BuildStoppedThickness(*this, *contact, input, sources, source.handle, placement, tolerance,
            thicken_->contactThicknessCache, revision, face ? &face->brep : nullptr)
            : AsThicknessBuild(input.toPlane ? V2Calculation::Call(this,"終端の面まで計算しています…",
            [](const auto&... args){return kachakacha::v2::kernel::ThickenSurfaceToFace(args...);},
            source.handle,stop.handle,frame,input.targetOffsetMm,tolerance)
            : V2GeometryJob::Thicken(this,source.handle,input.thicknessMm,placement,frame,tolerance,
                true,input.correctOpposite,&preparedMesh,false,&preparedWires,input.sideMethod));
        auto releaseUnused = qScopeGuard([&] { if (built.HasValue()) V2Calculation::Discard(built.Value()); });
        if(thicken_->refreshPending||!thicken_->shelfShown||input.surfaces!=thicken_->input.surfaces
            ||faces!=thicken_->faces
            ||input.thicknessMm!=thicken_->input.thicknessMm||input.placement!=thicken_->input.placement
            ||input.correctOpposite!=thicken_->input.correctOpposite
            ||input.sideMethod!=thicken_->input.sideMethod
            ||reversed!=thicken_->reverseNormal||input.direction!=thicken_->input.direction
            ||input.toPlane!=thicken_->input.toPlane||input.targetPlane!=thicken_->input.targetPlane
            ||input.targetOffsetMm!=thicken_->input.targetOffsetMm||input.targetFaceBrep!=thicken_->input.targetFaceBrep) {
            ReleaseThickenPreview(*thicken_);return;
        }
        if(session_->GetDocument().Revision()!=revision) {
            ReleaseThickenPreview(*thicken_);
            thicken_->outcome.refusalJa="文書が変更されたため、古い計算結果を採用しませんでした。";
            return;
        }
        if (!built.HasValue()) {
            if (!input.direction && !input.toPlane && !stopped && built.FirstDiagnostic().code == kernel::kThickenFailed)
                thicken_->refusedSource = index;
            thicken_->outcome.refusalJa = (thicken_->input.surfaces.size() > 1 ? name + ": " : std::string())
                + built.FirstSummaryJa();
            if(!built.Diagnostics().empty()&&!built.Diagnostics().front().detailsJa.empty())
                thicken_->outcome.refusalJa += "\n" + built.Diagnostics().front().detailsJa;
            ReleaseThickenPreview(*thicken_);
            return;
        }
        releaseUnused.dismiss();
        AppendThicknessParts(*thicken_, index, built, std::move(preparedMesh),
            !input.direction && !input.toPlane && !stopped ? std::optional{std::move(preparedWires)} : std::nullopt);
    }
    if (!ApplyStockToThickness(*thicken_, *thickenDock_, input.thicknessMm, tolerance.modelLinearMm,
            [this](auto id) {
                const auto found = partShapes_.find(id.ToString());
                return found == partShapes_.end() ? KernelShapeHandle{} : found->second;
            })) return;
    thicken_->outcome.available = true;
    thicken_->outcome.count = thicken_->built.size();
    thicken_->previewRevision = revision;
    if (!thicken_->builtMesh.edges.empty()) {
        ShowSolidOutputPreview(*viewport_, thicken_->builtMesh, thickenDock_->OutputMode());
        if (stopped) contact->SetDisplaySources(sources, true);
    }
}

void V2MainWindow::InspectThickenRefusal()
{
    using namespace kachakacha::v2;
    if (!thicken_->shelfShown || thicken_->refreshing || !thicken_->refusedSource
        || V2GeometryJob::Active()) return;
    const auto index = *thicken_->refusedSource;
    const auto id = thicken_->input.surfaces.at(index);
    const auto& picked = thicken_->faces.at(index);
    const auto found = guideShapes_.find(id.ToString());
    const ThickenSourceShape source(found==guideShapes_.end()?KernelShapeHandle{}:found->second,
        picked ? &picked->brep : nullptr);
    if (!source.error.empty() || !source.handle.Valid()) return;
    const auto revision = session_->GetDocument().Revision();
    const auto amount = thicken_->input.thicknessMm;
    const auto placement = EffectivePlacement(thicken_->input.placement,thicken_->reverseNormal);
    const auto result = V2Calculation::Call(this,"指定厚みの形状と自己交差を検査しています…",
        kernel::detail::InspectThickenAppearance,source.handle,amount,placement,
        session_->GetDocument().Snapshot().settings.tolerance);
    if (!thicken_->shelfShown || session_->GetDocument().Revision()!=revision
        || thicken_->refusedSource!=index || index>=thicken_->input.surfaces.size()
        || thicken_->input.surfaces[index]!=id || thicken_->input.thicknessMm!=amount
        || EffectivePlacement(thicken_->input.placement,thicken_->reverseNormal)!=placement) return;
    if (!result.HasValue()) {
        SetStatus(QString::fromStdString(result.FirstMessageJa()));
        return;
    }

    const auto& inspection = result.Value();
    if (inspection.mesh.Empty()) {
        SetStatus(QStringLiteral("指定厚みの診断用形状を表示できませんでした。"));
        return;
    }
    for (auto* previous : findChildren<QDialog*>("thickenRefusalInspection")) {
        previous->setObjectName({});
        previous->close();
    }
    auto* dialog = new QDialog(this);
    dialog->setObjectName("thickenRefusalInspection");
    dialog->setWindowTitle(QStringLiteral("厚みの診断"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    auto* layout = new QVBoxLayout(dialog);
    auto* picture = new QWidget(dialog);
    auto* pictureLayout = new QVBoxLayout(picture);
    const auto direction = placement==ThicknessPlacement::Inside ? QStringLiteral("内側")
        : placement==ThicknessPlacement::Outside ? QStringLiteral("外側") : QStringLiteral("中央");
    const auto* entity = session_->GetDocument().FindEntity(id);
    pictureLayout->addWidget(new QLabel(QStringLiteral("%1　%2 %3 mm")
        .arg(entity ? QString::fromStdString(entity->displayName) : QStringLiteral("選んだ面"),
            direction,QString::number(amount,'g',10)),picture));
    auto* preview = new V2OutputPreview(picture);
    preview->SetModels({inspection.mesh});
    preview->SetInspectionHighlights(inspection.intersectingFaces,inspection.intersectingEdges,
        inspection.intersectingVertices,inspection.foldOnSource);
    pictureLayout->addWidget(preview,1);
    auto text = inspection.selfIntersects ? QStringLiteral("自己交差あり。赤は検出に関係する面・辺・点です。")
        : inspection.intersectionTestCompleted ? QStringLiteral("自己交差の位置は特定できませんでした。")
        : QStringLiteral("自己交差の検査を完了できませんでした。");
    if (inspection.foldOnSource) text += QStringLiteral(" 橙は元面上の折返し検出点です。");
    text += QStringLiteral("\n指定厚みの診断表示です。確定はできません。");
    auto* notes = new QLabel(text,picture);
    notes->setObjectName("thickenInspectionStatus");
    notes->setWordWrap(true);
    pictureLayout->addWidget(notes);
    layout->addWidget(picture,1);
    auto* save = new QPushButton(QStringLiteral("画像を保存…"),dialog);
    save->setObjectName("thickenSaveInspectionImage");
    QObject::connect(save,&QPushButton::clicked,dialog,[this,dialog,picture] {
        const auto capture = picture->grab();
        const auto path = QFileDialog::getSaveFileName(dialog,QStringLiteral("厚みの診断画像を保存"),
                QStringLiteral("厚み診断.png"),QStringLiteral("PNG (*.png)"));
        if (!path.isEmpty() && !capture.save(path,"PNG"))
            SetStatus(QStringLiteral("厚みの診断画像を保存できませんでした。"));
    });
    layout->addWidget(save);
    dialog->resize(700,570);
    dialog->show();
}

//! 棚・札・一番下の一行を、いまの入力に合わせる。
void V2MainWindow::RefreshThickenDock()
{
    if (thickenDock_ == nullptr) {
        return;
    }
    const auto& document = session_->GetDocument();
    const auto nameOf = [&document](const EntityId& id) {
        const auto* entity = id.IsNil() ? nullptr : document.FindEntity(id);
        return entity != nullptr && !entity->displayName.empty() ? entity->displayName
                                                                  : std::string("名前のないもの");
    };
    const bool previewShown = !viewport_->ToolPreview().empty();
    const bool calculating=thicken_->refreshing&&kachakacha::v2::app::ThickenReadyToBuild(thicken_->input)
        &&!thicken_->outcome.available&&thicken_->outcome.refusalJa.empty();
    auto shownOutcome=thicken_->outcome;
    if(calculating)shownOutcome.evaluated=false;
    std::vector<QString> lines;
    for (const std::string& line : kachakacha::v2::app::ThickenStatusLinesJa(thicken_->input,
             shownOutcome, previewShown)) {
        lines.push_back(QString::fromStdString(line));
    }
    if(calculating)lines.front()=QStringLiteral("計算中です。3D表示と設定は操作できます。設定を変えると計算し直します。");
    else if (thicken_->input.surfaces.empty()&&!thicken_->sourceHint.empty())
        lines.front()=QString::fromStdString(thicken_->sourceHint);
    else if(!thicken_->input.surfaces.empty()&&!kachakacha::v2::app::ThickenReadyToBuild(thicken_->input))
        lines.front()=thicken_->input.toPlane?QStringLiteral("相手の作業平面、面、部品のフェイスを選んでください。")
            :QStringLiteral("厚みを0より大きくしてください。");
    else if(thicken_->outcome.evaluated&&!thicken_->outcome.available&&!thicken_->input.surfaces.empty())
        lines.front()=QString::fromStdString(thicken_->outcome.refusalJa.empty()
            ?"この条件では作れません。厚みや方向を変更してください。":thicken_->outcome.refusalJa);
    const bool needsWires=kachakacha::v2::app::IncludesWires(thickenDock_->OutputMode());
    const bool boundariesReady=!needsWires || (!thicken_->builtEdges.empty()&&std::all_of(thicken_->builtEdges.begin(),thicken_->builtEdges.end(),
        [](const auto& curves){return !curves.empty();}));
    if(thicken_->outcome.available&&!boundariesReady)lines.push_back(QStringLiteral("境界ワイヤーを作れません。ソリッドのみを選ぶか、面を分けてください。"));
    if(thicken_->outcome.available)lines.push_back(thickenDock_->OutputMode()==kachakacha::v2::app::SolidOutputMode::WiresOnly
        ? QStringLiteral("境界ワイヤーを生成します。ソリッドは保存しません。")
        : thickenDock_->OutputMode()==kachakacha::v2::app::SolidOutputMode::Both
        ? QStringLiteral("ソリッドと独立した境界ワイヤーを生成します。") : QStringLiteral("ソリッドのみを生成します。"));
    if (thicken_->input.direction) {
        const bool inside=!thicken_->input.toPlane && thicken_->input.placement==ThicknessPlacement::Inside;
        const bool both=!thicken_->input.toPlane && thicken_->input.placement==ThicknessPlacement::Centered;
        const auto axis=*thicken_->input.direction * (inside!=thicken_->reverseNormal ? -1. : 1.);
        lines.push_back(QStringLiteral("%1 (%2, %3, %4) に平行に伸ばし、独立保存します。曲面の法線厚みは位置により変わります。")
            .arg(both ? QStringLiteral("両方向 ±") : QStringLiteral("移動方向")).arg(axis.x).arg(axis.y).arg(axis.z));
    } else if (!thicken_->input.toPlane) lines.push_back(thicken_->input.placement == ThicknessPlacement::Inside
        ? QStringLiteral("元の面を外面に固定します。矢印は材料が増える側を示します。")
        : thicken_->input.placement == ThicknessPlacement::Outside
        ? QStringLiteral("元の面を内面に固定します。矢印は材料が増える側を示します。")
        : QStringLiteral("元の面を中央として両側に材料を作ります。"));
    // 面の名前を並べる(何枚でも)。
    std::string names;
    for (const EntityId& id : thicken_->input.surfaces) {
        names += (names.empty() ? "" : " / ") + nameOf(id);
    }
    if (thicken_->input.surfaces.size() > 1) {
        names += "(" + std::to_string(thicken_->input.surfaces.size()) + " 枚)";
    }
    BindThickenInputs();
    thickenDock_->ShowInput(thicken_->input, QString::fromStdString(names), lines,
        thicken_->outcome.available&&boundariesReady&&!thicken_->refreshPending&&!V2GeometryJob::Active()
            &&thicken_->outcome.available&&!thicken_->built.empty());
    thickenDock_->SetExtrusionMode(thicken_->fromExtrude, thicken_->reverseNormal);
    thickenDock_->SetInspectionAvailable(thicken_->refusedSource.has_value() && !thicken_->refreshPending);
    if(thicken_->shelfShown&&!lines.empty())SetStatus(QStringLiteral("厚み: ")+lines.front());
    ShowToolFooter(thicken_->shelfShown
            ? QString::fromStdString(kachakacha::v2::app::ThickenFooterLine(thicken_->input,
                  names, nameOf(thicken_->input.targetPlane), thicken_->outcome, previewShown))
            : QString());
    std::vector<kachakacha::v2::app::ToolRoleLabel> labels;
    for (std::size_t index = 0; index < thicken_->input.surfaces.size(); ++index) {
        labels.push_back({thicken_->input.surfaces[index], thicken_->input.surfaces.size() == 1
                ? std::string("SURFACE")
                : "SURFACE " + std::to_string(index + 1)});
    }
    ShowRoleLabels(labels);
    ShowThickenDirectionLabels();
}

void V2MainWindow::RefreshThickenAll()
{
    if(thicken_->refreshing) {
        thicken_->refreshPending=true;
        V2GeometryJob::CancelPreview(this);
        RefreshThickenDock();return;
    }
    QScopedValueRollback<bool> refreshing(thicken_->refreshing,true);
    do {
        thicken_->refreshPending=false;
        // Show selected faces and new values before starting the calculation.
        RefreshThickenDock();
        RefreshThickenPreview();
    } while(thicken_->refreshPending&&thicken_->shelfShown);
    if(thicken_->shelfShown)RefreshThickenDock();
}

//! 「選び直す」。面の欄を空にし、次のクリックを待つ。
void V2MainWindow::ReselectThicken()
{
    thicken_->ClearSources();
    thicken_->sourceHint.clear();
    MirrorThickenToSelection();
    RefreshThickenAll();
}

//! 作り方のカード(外側・中央・内側)。「平面まで」は解いて、指定の作り方にする。
void V2MainWindow::ChooseThickenPlacement(ThicknessPlacement value)
{
    if(thicken_->input.placement==value&&!thicken_->input.toPlane
        && (thicken_->outcome.available || thicken_->refreshing || thicken_->input.surfaces.empty())) return;
    thicken_->input.placement = value;
    thicken_->input.toPlane = false;
    thicknessPlacement_ = value;   // 部品の棚の組み合わせ欄とも値をそろえる(RefreshPartDock)。
    RefreshThickenAll();
}

//! 「平面まで」のカード。相手の作業平面は、既定でいちばん上のものにしておく。
void V2MainWindow::ChooseThickenToPlane()
{
    if(!thicken_->shelfShown){RunThickenTool(true);return;}
    thicken_->input.toPlane = true;
    thicken_->input.sideMethod = kachakacha::v2::domain::ThickenSideMethod::Legacy;
    RefreshThickenAll();
}

//! 相手の作業平面を選んだ。
void V2MainWindow::ChooseThickenTarget(const EntityId& planeId)
{
    viewport_->CancelReferencePick();
    thicken_->input.targetPlane = planeId;
    thicken_->input.targetFaceBrep.clear();
    RefreshThickenAll();
}

//! 厚み(mm)の欄を打った。数の棚(板厚)とも値をそろえる。
void V2MainWindow::ApplyThickenThicknessMm(double value)
{
    if(thicken_->input.thicknessMm==value)return;
    thicken_->input.thicknessMm = value;
    (void)parameterDock_->Apply(kachakacha::v2::app::ParameterId::ThickenThicknessMm,
        QString::number(value, 'f', 3));
    RefreshThickenAll();
}

//! やめる。文書は始める前とまったく同じ。
void V2MainWindow::EndThicken(bool keepTool)
{
    V2GeometryJob::CancelPreview(this);
    thicken_->contactThicknessCache.Clear();
    thicken_->shelfShown = keepTool;
    if(thickenDock_) V2StockPanel::Of(*thickenDock_).Reset();
    viewport_->CancelReferencePick();
    if (thickenDock_ && thickenDock_->ContactStop()) {
        if (keepTool) thickenDock_->ContactStop()->SetDisplaySources({});
        else thickenDock_->ContactStop()->Reset();
    }
    if (!keepTool) {
        thicken_->fromExtrude = false;
        thicken_->reverseNormal = false;
        thicken_->linearSelection = {};
        thicken_->extrusionDraft.reset();
        viewport_->SetToolCandidateFilter({});
    }
    thicken_->ClearSources();
    thicken_->sourceHint.clear();
    if (keepTool) { thicken_->input.targetPlane = {}; thicken_->input.targetFaceBrep.clear(); }
    ReleaseThickenPreview(*thicken_);
    thicken_->outcome = kachakacha::v2::app::ThickenPreviewOutcome{};
    thicken_->mirror.clear();
    if (viewport_ != nullptr) {
        viewport_->HideToolPreview();
        viewport_->HideToolRoleLabels();
        viewport_->SetToolPickActive(keepTool);
        viewport_->SetToolPickToggle(keepTool);
        // 欄の印を選択に残さない。残すと、次に構えたときに勝手に欄へ入る(HP-TH-02)。
        thicken_->mirroring = true;
        viewport_->SetSelection(kachakacha::v2::app::SelectionSet{});
        thicken_->mirroring = false;
    }
    ShowToolFooter(QString());
    if (keepTool) RefreshThickenDock();
    RefreshRightShelves();
}

namespace {
kachakacha::v2::domain::ThickenSurfaceDefinition SavedThickness(
    const kachakacha::v2::app::ThickenInputState& input,EntityId surface,double thickness,bool reversed)
{
    using namespace kachakacha::v2;
    domain::ThickenSurfaceDefinition definition;
    definition.surface=surface;
    definition.correctOpposite=!input.toPlane&&input.correctOpposite;
    if (!input.toPlane && !input.direction) definition.sideMethod = input.sideMethod;
    definition.thickness.value=thickness;
    definition.thickness.kind=geometry::QuantityKind::Length;
    if(input.toPlane) {
        definition.targetPlane=input.targetPlane;
        definition.targetOffsetMm=input.targetOffsetMm;
        definition.targetFaceBrep=input.targetFaceBrep;
    } else definition.placement=static_cast<int>(EffectivePlacement(input.placement,reversed));
    return definition;
}
}

//! 確定。**下見に使った形をそのまま**文書へ入れる。何枚でも 1 回の取り消しで戻る。
void V2MainWindow::ConfirmThicken()
{
    if(thicken_->refreshing||V2GeometryJob::Active())return;
    if (!thicken_->outcome.available || thicken_->built.empty()) {
        SetStatus(QStringLiteral("厚み: まだ作れません。面と作り方を確認してください。"));
        RefreshThickenDock();
        return;
    }
    const bool toPlane = thicken_->input.toPlane;
    auto* contact = thickenDock_->ContactStop();
    const bool stopped = !toPlane && contact && contact->Active();
    if (stopped && (thicken_->previewRevision != session_->GetDocument().Revision()
                   || !contact->PreviewTargetsMatch(ThicknessContactSources(thicken_->input.surfaces, thicken_->faces, V2StockPanel::Of(*thickenDock_))))) {
        RefreshThickenAll();
        return;
    }
    const bool directed = thicken_->input.direction.has_value();
    auto& stock=V2StockPanel::Of(*thickenDock_);
    if(stock.Enabled() && thicken_->previewRevision!=session_->GetDocument().Revision()){RefreshThickenAll();return;}
    const char* label = stock.Enabled() ? (stock.Subtract()?"厚みで引く":"厚みで足す") : directed ? (toPlane ? "指定方向で面まで" : stopped ? "指定方向の厚み（接触停止）" : "指定方向の厚み")
        : stopped ? "厚み（接触停止）" : (toPlane ? "面を終端まで" : "面に厚み");
    const auto outcome = thicken_->outcome;
    const auto surfaces = thicken_->input.surfaces;
    const auto built = thicken_->built;
    const auto sourceIndices = thicken_->builtSourceIndices;
    const auto edges = thicken_->builtEdges;
    const auto thickness = thicken_->builtThickness;
    const auto warnings=thicken_->materialWarnings;
    const auto outputMode = thickenDock_->OutputMode();
    const auto* choice=findChild<QCheckBox*>(QStringLiteral("thickenIndependent"));
    const bool independent=stock.Enabled() || directed || stopped || (choice&&choice->isChecked());
    const bool makeSolid=kachakacha::v2::app::IncludesSolid(outputMode);
    std::vector<std::string> stagedParts;
    auto cleanup=qScopeGuard([&]{
        for(const auto& id:stagedParts) {
            partShapes_.erase(id);
            partEdges_.erase(id);
        }
    });
    kachakacha::v2::document::Document::Transaction transaction(session_->GetDocument(), label);
    for (std::size_t index = 0; index < built.size(); ++index) {
        const auto sourceIndex = sourceIndices[index];
        v2ui::BoundaryLinks boundaries;
        EntityId part;
        auto definition=SavedThickness(thicken_->input,surfaces[sourceIndex],thickness[index],thicken_->reverseNormal);
        if(kachakacha::v2::app::IncludesWires(outputMode)) {
            const auto wires=BoundaryWiresFor(*thicken_,built[index],
                session_->GetDocument().Snapshot().settings.tolerance.modelLinearMm);
            if(!wires.HasValue()){ReportDiagnostics(wires.Diagnostics());return;}
            for(const auto& wire:wires.Value())if(!boundaries.Add(AddPlainWire(wire,"厚みの境界")))return;
        }
        if(makeSolid&&independent) {
            const auto fixedName = stopped ? std::string(label) : std::string(label)+"（独立）";
            part = contact->AddFixedPart(built[index], fixedName.c_str());
            if (part.IsNil()) return;
            const auto key=part.ToString();
            partShapes_[key]=built[index];
            partEdges_[key]=edges[index];
        } else if(makeSolid) {
            const auto& face = thicken_->faces[sourceIndex];
            if (face) {
                definition.surface = AddFrozenToolFace(face->brep,
                    face->ref.pickedFaceIndex ? "厚み元フェイス" : "厚み元の平面輪郭");
                if (definition.surface.IsNil()) return;
            }
            std::vector<EntityId> inputs{definition.surface};
            if(toPlane)inputs.push_back(thicken_->input.targetPlane);
            part = AddPartFeature(kachakacha::v2::domain::FeatureType::ThickenSurface,
                std::move(definition), built[index], edges[index], label, inputs,
                PartSceneUpdate::AfterCommit);
            if (part.IsNil()) return;
        }
        if(makeSolid) {
            stagedParts.push_back(part.ToString());
            if(const auto found=warnings.find(built[index].value);found!=warnings.end())
                if(!v2ui::SaveSweptMaterialNote(session_->GetDocument(),part,found->second))return;
        }
        if(!boundaries.Attach(session_->GetDocument(),part))return;
    }
    if(makeSolid && !stock.HideInputs(session_->GetDocument()))return;
    if (!transaction.Commit()) {
        SetStatus(QStringLiteral("厚み: 途中で失敗したので、何も作っていません。"));
        return;
    }
    cleanup.dismiss();
    if(makeSolid) {
        for(const auto handle:built) {
            const auto mesh=thicken_->builtMeshes.find(handle.value);
            if(mesh!=thicken_->builtMeshes.end()&&!mesh->second.Empty())
                shapeMeshes_[handle.value]=std::move(mesh->second);
        }
        thicken_->built.clear();
    }
    EndThicken();
    AdoptCurrentDocument();
    if(outputMode==kachakacha::v2::app::SolidOutputMode::WiresOnly) {
        SetStatus(QStringLiteral("厚み: 出来上がりの境界ワイヤーを生成しました。"));return;
    }
    SetStatus(ConfirmationText(label,surfaces.size(),outcome,toPlane,directed));
    for(const auto& [handle,notes]:warnings)if(!notes.empty())ReportDiagnostics(notes);
}

bool V2MainWindow::ThickenShelfShown() const noexcept { return thicken_->shelfShown; }

const kachakacha::v2::app::ThickenInputState& V2MainWindow::ThickenInput() const
{
    return thicken_->input;
}
