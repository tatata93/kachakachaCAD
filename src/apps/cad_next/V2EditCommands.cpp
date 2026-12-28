// V2MainWindow の棚(測る棚・編集の棚)の受け口。
//
// 「測定」と「数値で編集」は道具ではなく棚を出す命令。ここにまとめる。
// 欄と定義の往復は core(app/MeasurePanel, app/EntityEdit)が持ち、ここは
// 選んでいるものを core へ渡し、返った定義を文書へ入れるだけ。
#include "V2MainWindow.h"
#include "V2Autosave.h"
#include "V2DrawingSelection.h"
#include "V2SelectionMeasurement.h"
#include "V2SelectionRoleInputs.h"
#include "V2ToolSelection.h"
#include "V2DimensionTool.h"
#include "V2SketchText.h"
#include "V2SpurGear.h"
#include "V2ExtrudeDock.h"
#include "V2HistoryShapePlan.h"
#include "V2ShellSplitTool.h"
#include "V2ExtrudeBuildJobs.h"
#include "V2ShapeLifetime.h"

#include "kachakacha/app/EntityEdit.h"
#include "kachakacha/app/GuideTableBuild.h"
#include "kachakacha/app/Selection.h"
#include "kachakacha/app/WireFacts.h"
#include "kachakacha/document/Commands.h"
#include "kachakacha/io/DocumentFile.h"
#include "kachakacha/app/ShapeRebuild.h"
#include <set>
#include <algorithm>

#include <QString>

#include <cstddef>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

bool V2MainWindow::IsShelfCommand(std::string_view id)
{
    return id == "sketch.gear" || id == "sketch.text" || id == "measure.open" || id == "dimension.open" || id == "edit.numeric";
}

void V2MainWindow::RunShelfCommand(std::string_view id)
{
    if (id == "sketch.gear") {
        OpenSpurGear(*this, [this](double width) {
            if (width == 0.) { AdoptCurrentDocument(); return; }
            RunCommand("part.extrude");
            if (extrudeDock_ && extrudeSnapshot_) extrudeDock_->TypeDistanceMm(width);
        });
        return;
    }
    if(id=="sketch.text"){
        OpenSketchText(*this,[this]{ AdoptCurrentDocument(); });
        return;
    }
    if(id=="dimension.open"){V2DimensionTool::Open(*this);return;}
    if (id == "measure.open") {
        // 選んでいるものを測って出す。何も選んでいなければ、何を選ぶかを言う。
        ShowShelf(kachakacha::v2::app::Shelf::Measure);
        RefreshMeasurements();
        SetStatus(measureDock_->SummaryText());
        return;
    }
    if (id == "edit.numeric") {
        EndArmedTools();
        SelectTool(kachakacha::v2::modeling::DrawingTool::Select);
        // 選んでいるものの数値を欄に出す。何も選んでいなければ、何を選ぶかを言う。
        RefreshEditDock();
        ShowShelf(kachakacha::v2::app::Shelf::Edit);
        SetStatus(editDock_->SelectionText());
    }
}

void V2MainWindow::RefreshMeasurements()
{
    if (measureDock_ == nullptr || viewport_ == nullptr) {
        return;
    }
    using namespace kachakacha::v2;
    const auto tool = session_->CurrentTool();
    const bool measuring = tool == modeling::DrawingTool::Measure;
    app::MeasureOverlay overlay;
    if (measuring || ShelfShown(app::Shelf::Measure)) {
        viewport_->SetMeasurePointCount(app::MeasurePointCount(measureDock_->Mode()));
        const auto request = CurrentMeasureRequest();
        measureDock_->SetRequest(request);
        measureDock_->SetKeptCount(static_cast<int>(
            session_->GetDocument().Snapshot().referenceDimensions.size()));
        if (measuring) overlay = app::BuildMeasureOverlay(request);
    }
    if (tool == modeling::DrawingTool::Select && !viewport_->ToolPickActive()
        && !viewport_->PickPending() && !viewport_->ReferencePickPending()) {
        overlay = v2ui::BuildSelectionMeasure(viewport_->Selection(),
            session_->GetDocument(), session_->Scene());
    }
    viewport_->SetMeasureOverlay(std::move(overlay));
}

kachakacha::v2::app::MeasureRequest V2MainWindow::CurrentMeasureRequest() const
{
    kachakacha::v2::app::MeasureRequest request;
    // 選んだものだけを測る。見えているだけのものを勝手に足さない。
    request.curves = kachakacha::v2::app::SelectedCurves(viewport_->Selection(),
        session_->Scene());
    request.toleranceMm =
        session_->GetDocument().Snapshot().settings.tolerance.interactiveJoinMm;
    request.mode = measureDock_->Mode();
    request.workPlane = viewport_->WorkPlane();
    if (request.mode == kachakacha::v2::app::MeasureMode::Area) {
        // 面積は閉じた輪の性質。1 辺を押しただけでも、その線の全体で測る(C-15)。
        request.curves = kachakacha::v2::app::SelectedWholeCurves(viewport_->Selection(),
            session_->Scene());
    }
    request.targetIds = viewport_->Selection().entityIds;
    for (const auto& pick : viewport_->MeasurePicks()) {
        request.pickedPoints.push_back(pick.point);
        if (!pick.entityId.IsNil()) {
            request.targetIds.push_back(pick.entityId);
        }
    }
    return request;
}

void V2MainWindow::KeepMeasuredDimension()
{
    // 名前と値から参照寸法を作るのは core。文書へ入れるのはここ。形は変わらない。
    const auto dimension = kachakacha::v2::app::MeasureDimensionOf(CurrentMeasureRequest(),
        measureDock_->DimensionName().toStdString(),
        ids_->NextTyped<kachakacha::v2::base::IdKind::Dimension>());
    if (!dimension.HasValue()) {
        ReportDiagnostics(dimension.Diagnostics());
        return;
    }
    const auto added = session_->GetDocument().Run(
        kachakacha::v2::document::AddReferenceDimensionCommand(dimension.Value()));
    if (!added.committed) {
        ReportDiagnostics(added.diagnostics);
        return;
    }
    AdoptCurrentDocument();   // 残した寸法を 3D に描く(D-33)
    RefreshMeasurements();
    SetStatus(QStringLiteral("寸法「%1」を残しました(%2 %3)。")
            .arg(QString::fromStdString(dimension.Value().label))
            .arg(dimension.Value().recordedValue, 0, 'f', 3)
            .arg(QString::fromStdString(dimension.Value().unit)));
}

void V2MainWindow::ClearMeasurement()
{
    viewport_->ClearMeasurePicks();
    viewport_->SetSelection(kachakacha::v2::app::SelectionSet{});
    RefreshMeasurements();
    SetStatus(QStringLiteral("測定を消しました。"));
}

namespace {
using namespace kachakacha::v2;
using NativeEdges = std::map<std::string, std::vector<geometry::CurveSegment>>;

const domain::ExtrudeDefinition* IndependentDistanceExtrude(const document::Document& document,
    std::span<const app::ShapeRebuildStep> affected,
    const v2ui::NativeShapes& parts, const v2ui::NativeShapes& surfaces);
base::Result<kernel::ExtrudeBuildResult> BuildIndependentDistanceExtrude(
    const domain::ExtrudeDefinition& definition, std::vector<modeling::ExtrudeProfile> profiles,
    const geometry::GeometryTolerance& tolerance);
bool AdoptIndependentDistanceExtrude(const kernel::ExtrudeBuildResult& result, const std::string& output,
    v2ui::NativeShapes& parts, const v2ui::NativeShapes& surfaces,
    NativeEdges& edges, NativeEdges& flatBoundaries, document::Document::Transaction* transaction);

// Compare the complete transitive source definitions, never a revision number.
// Independent sketch/visibility/annotation Undo needs no native recalculation.
std::string ShapeInputs(const kachakacha::v2::document::DocumentSnapshot& snapshot) {
    using namespace kachakacha::v2;
    std::set<base::FeatureId> needed;
    for(const auto& step:app::PlanShapeRebuild(snapshot))needed.insert(step.featureId);
    bool changed=true;
    while(changed) {
        changed=false;
        for(const auto& f:snapshot.features)if(needed.contains(f.id))for(const auto id:f.inputEntityIds) {
            const auto e=std::find_if(snapshot.entities.begin(),snapshot.entities.end(),[&](const auto& x){return x.id==id;});
            if(e!=snapshot.entities.end())changed=needed.insert(e->createdBy).second||changed;
        }
    }
    io::DocumentFile file;file.snapshot.id=snapshot.id;file.snapshot.settings.tolerance=snapshot.settings.tolerance;
    for(const auto& f:snapshot.features)if(needed.contains(f.id))file.snapshot.features.push_back(f);
    for(auto e:snapshot.entities)if(needed.contains(e.createdBy)) {
        e.visibility=domain::Visibility::Visible;e.groupId.reset();e.displayName.clear();file.snapshot.entities.push_back(e);
    }
    for(const auto id:snapshot.evaluationOrder)if(needed.contains(id))file.snapshot.evaluationOrder.push_back(id);
    return io::WriteDocumentJson(file);
}
}

void V2MainWindow::RunHistoryCommand(bool undo)
{
    auto& drawingSelection=V2DrawingSelection::Of(*viewport_);
    if (undo && !V2ToolSelection::Active(*viewport_) && !drawingSelection.PreferDocumentUndo(*session_)
        && viewport_->StepBackInputPoint()) {
        RefreshSelectionRoleInputs(*this);
        return;
    }
    const auto beforeRevision=session_->GetDocument().Revision();
    const auto before=session_->GetDocument().Snapshot();
    const auto oldGeometry=ShapeInputs(before);
    const bool hadErrors=!rebuildProblems_.isEmpty();
    // Keep the pre-history native edge identities until AdoptCurrentDocument
    // replaces overlays. The standalone session rebuilds only document geometry.
    const bool moved = undo ? session_->GetDocument().Undo() : session_->GetDocument().Redo();
    if (!moved) {
        SetStatus(undo ? QStringLiteral("戻せる操作がありません。")
                       : QStringLiteral("やり直せる操作がありません。"));
        return;
    }
    V2Autosave::HistoryMoved(*this);
    drawingSelection.HistoryMoved(*session_,undo,beforeRevision);
    const bool geometryChanged=hadErrors||oldGeometry!=ShapeInputs(session_->GetDocument().Snapshot());
    // Dispose pending previews while their committed input handles are still
    // alive. A queued surface preview must not run inside the history rebuild.
    if(geometryChanged)EndArmedTools();
    if(!V2DrawingSelection::IsDrawing(session_->CurrentTool())&&!V2ToolSelection::Active(*viewport_))session_->CancelTool();
    // 文書だけ戻して場面を作り直さないと、消したはずの線が画面に残り、
    // 立体も古いままになる。文書が変わったあとの後始末を全部通す。
    //
    // 形も作り直す。覚えている形は文書の写しでしかない。作り直さないと、
    // 取り消したはずの近似モデルが数のうえでは残り、
    // 作り方を戻したのに形が前のまま、ということが起きる。
    AdoptCurrentDocument();
    if(geometryChanged) {
        const auto& document = session_->GetDocument();
        const auto plan=hadErrors ? std::optional<v2ui::PartHistoryPlan>{}
            : v2ui::PlanPartHistory(before,document,partShapes_,guideShapes_);
        bool reused=plan.has_value();
        bool fabricationChanged=false;
        if (plan && plan->replacement) {
            reused = false;
            const auto& step = *plan->replacement;
            const auto* extrude = IndependentDistanceExtrude(document, {&step, 1}, partShapes_, guideShapes_);
            if (extrude) {
                const auto built = BuildIndependentDistanceExtrude(*extrude,
                    ExtrudeProfilesFor(extrude->profiles, extrude->profileSeeds), document.Snapshot().settings.tolerance);
                reused = built.HasValue() && AdoptIndependentDistanceExtrude(built.Value(),
                    step.outputEntityId.ToString(), partShapes_, guideShapes_, partEdges_, partFlatBoundary_, nullptr);
            }
        } else if (plan) {
            V2ShellSplitTool::RebuildBatch splitBatch(*shellSplitTool_);
            v2ui::RemoveHistoryParts(*plan,partShapes_,guideShapes_);
            for (const auto& id:plan->removed) {
                partEdges_.erase(id);partFlatBoundary_.erase(id);
                guideEdges_.erase(id);guideSamples_.erase(id);
                if (fabricationModels_.erase(id) != 0) fabricationChanged = true;
            }
            for (const auto& step:plan->added) {
                if (step.kind == kachakacha::v2::app::ShapeRebuildKind::FabricationModel) fabricationChanged = true;
                const auto* feature=session_->GetDocument().FindFeature(step.featureId);
                if (!feature||!RebuildOneShape(step,*feature)) {reused=false;break;}
            }
        }
        if (reused) {
            RefreshPartEdges();
            if (fabricationChanged) RefreshFabricationView();
            else RefreshShapeViews();
            RefreshExportCounts();
        }
        else RebuildKernelShapes();
    }
    // 作り直せなかった形があれば、その知らせを「元に戻しました」で上書きしない。
    const QString problems = rebuildProblems_.isEmpty()
        ? QString()
        : QStringLiteral(" 作り直せなかった形: %1(知らせを見てください)。").arg(rebuildProblems_);
    SetStatus((undo ? QStringLiteral("元に戻しました。") : QStringLiteral("やり直しました。")) + problems);
}

// ---- 編集の棚 ----

kachakacha::v2::modeling::WorkPlaneFrame V2MainWindow::EditAngleFrame(
    const std::optional<kachakacha::v2::base::EntityId>& sourcePlaneId, QString* name) const
{
    // 「平面内角度」の基準。作成元平面があればそれ、無ければ作業中の平面。
    if (sourcePlaneId.has_value()) {
        if (const auto frame = WorkPlaneFrameOf(*sourcePlaneId); frame.has_value()) {
            const auto* plane = session_->GetDocument().FindEntity(*sourcePlaneId);
            if (name != nullptr && plane != nullptr) {
                *name = QStringLiteral("作成元平面「%1」")
                            .arg(QString::fromStdString(plane->displayName));
            }
            return *frame;
        }
    }
    const auto* active = session_->GetDocument().FindEntity(activeWorkPlaneId_);
    if (name != nullptr) {
        *name = active != nullptr
            ? QStringLiteral("作業中の平面「%1」").arg(QString::fromStdString(active->displayName))
            : QStringLiteral("作業中の平面");
    }
    return viewport_->WorkPlane();
}

void V2MainWindow::RefreshEditDock()
{
    using kachakacha::v2::domain::EntityKind;
    if (editDock_ == nullptr || viewport_ == nullptr) {
        return;
    }
    std::vector<std::pair<kachakacha::v2::base::EntityId, QString>> planes;
    for (const auto& entity : session_->GetDocument().Snapshot().entities) {
        if (entity.kind == EntityKind::WorkPlane) {
            planes.emplace_back(entity.id, QString::fromStdString(entity.displayName));
        }
    }
    editDock_->SetPlanes(planes);

    const auto& selection = viewport_->Selection();
    if (selection.entityIds.size() != 1) {
        const auto why = kachakacha::v2::app::NothingToEditDiagnostic(selection.entityIds.size());
        editDock_->ShowNothing(QString::fromStdString(why.summaryJa + " " + why.detailsJa));
        return;
    }
    const auto* entity = session_->GetDocument().FindEntity(selection.entityIds.front());
    const auto* feature = entity != nullptr
        ? session_->GetDocument().FindFeature(entity->createdBy)
        : nullptr;
    if (entity == nullptr || feature == nullptr) {
        editDock_->ShowNothing(QStringLiteral("選んだものの作り方が見つかりません。"));
        return;
    }
    const QString name = QString::fromStdString(entity->displayName);
    if (const auto* plane = std::get_if<kachakacha::v2::domain::CreateWorkPlaneDefinition>(
            &feature->definition)) {
        editDock_->ShowPlane(name, kachakacha::v2::app::PlaneEditFieldsOf(*plane));
        if (plane->isOriginPlane) {
            editDock_->SetMessage(QStringLiteral("原点の基準平面は数値で変えられません(UI-E002)。"));
        }
        return;
    }
    if (const auto* wire = std::get_if<kachakacha::v2::domain::CreateWireDefinition>(
            &feature->definition)) {
        const auto fields = kachakacha::v2::app::WireEditFieldsOf(*wire);
        if (!fields.HasValue()) {
            editDock_->ShowNothing(QString::fromStdString(
                fields.FirstSummaryJa() + " " + fields.FirstDetailsJa()));
            return;
        }
        kachakacha::v2::app::WireEditFields shown = fields.Value();
        // 補助線の印は Entity が持つ(定義の印と食い違っていたら Entity を正とする)。
        shown.construction = entity->construction;
        QString frameName;
        const auto frame = EditAngleFrame(shown.sourcePlaneId, &frameName);
        kachakacha::v2::app::LineMeasure measure;
        if (shown.shape == kachakacha::v2::app::WireEditShape::Line) {
            measure = kachakacha::v2::app::MeasureLine(shown.points[0], shown.points[1], frame);
        }
        editDock_->ShowWire(name, shown, measure, frameName);
        ShowWireFacts(entity->id);
        return;
    }
    editDock_->ShowNothing(QStringLiteral("%1「%2」は数値で編集できません。作業平面か線を選んでください。")
            .arg(QString::fromUtf8(std::string(
                     kachakacha::v2::domain::EntityKindNameJa(entity->kind)).c_str()),
                name));
}

namespace {

//! 文書の線を全部、表の束にする(事実の行は選んでいない線も相手にする)。target は wireId の番号。
[[nodiscard]] std::vector<kachakacha::v2::modeling::GuideTableSelection> AllWireSelections(
    const kachakacha::v2::document::Document& document, const kachakacha::v2::modeling::SnapScene& scene,
    const kachakacha::v2::base::EntityId& wireId, std::size_t* target)
{
    std::vector<kachakacha::v2::modeling::GuideTableSelection> wires;
    *target = std::numeric_limits<std::size_t>::max();
    for (const auto& entity : document.Snapshot().entities) {
        if (entity.kind != kachakacha::v2::domain::EntityKind::Wire
            || entity.visibility == kachakacha::v2::domain::Visibility::Hidden) {
            continue;
        }
        auto chosen = kachakacha::v2::app::GuideSelectionOf(document, scene, entity.id);
        if (!chosen.has_value()) {
            continue;
        }
        if (entity.id == wireId) {
            *target = wires.size();
        }
        wires.push_back(std::move(*chosen));
    }
    return wires;
}

} // namespace

void V2MainWindow::ShowWireFacts(const kachakacha::v2::base::EntityId& wireId)
{
    using kachakacha::v2::app::WireEndRelation;
    std::size_t target = 0;
    const auto wires = AllWireSelections(session_->GetDocument(), session_->Scene(), wireId, &target);
    if (target >= wires.size()) {
        editDock_->ClearFacts();
        return;
    }
    const auto facts = kachakacha::v2::app::DescribeWire(wires, target,
        session_->GetDocument().Snapshot().settings.tolerance);
    const auto closable = [](const kachakacha::v2::app::WireEndFact& fact) {
        return fact.relation == WireEndRelation::Near && fact.movable;
    };
    editDock_->ShowFacts(QString::fromStdString(kachakacha::v2::app::WireFactsTextJa(wires, facts)),
        !facts.closed && closable(facts.start), !facts.closed && closable(facts.end));
}

void V2MainWindow::CloseSelectedWireEnd(bool atEnd)
{
    using kachakacha::v2::app::WireEndRelation;
    const auto& selection = viewport_->Selection();
    if (selection.entityIds.size() != 1 || !editDock_->IsShowingWire()) {
        SetStatus(QStringLiteral("寄せる: 線を 1 本選んでください。"));
        return;
    }
    std::size_t target = 0;
    const auto wires = AllWireSelections(session_->GetDocument(), session_->Scene(),
        selection.entityIds.front(), &target);
    if (target >= wires.size()) {
        return;
    }
    const auto facts = kachakacha::v2::app::DescribeWire(wires, target,
        session_->GetDocument().Snapshot().settings.tolerance);
    const auto& fact = atEnd ? facts.end : facts.start;
    if (facts.closed || fact.relation != WireEndRelation::Near || !fact.movable) {
        SetStatus(QStringLiteral("寄せる: この端は寄せられません(離れていないか、直線ではありません)。"));
        return;
    }
    // 欄(小数 3 桁に丸まる)ではなく定義そのものから欄を作り、その端だけを相手の端(正確な点)に置き換えて、
    // いつもの「変更を適用」で入れる(1 回の取り消しで戻る)。動かさない端は丸めない。
    const auto* entity = session_->GetDocument().FindEntity(selection.entityIds.front());
    const auto* feature = entity != nullptr ? session_->GetDocument().FindFeature(entity->createdBy) : nullptr;
    const auto* wire = feature != nullptr
        ? std::get_if<kachakacha::v2::domain::CreateWireDefinition>(&feature->definition)
        : nullptr;
    if (wire == nullptr) {
        SetStatus(QStringLiteral("寄せる: 選んだものの作り方が見つかりません。"));
        return;
    }
    const auto made = kachakacha::v2::app::WireEditFieldsOf(*wire);
    if (!made.HasValue() || made.Value().points.size() < 2) {
        SetStatus(QStringLiteral("寄せる: 点の表が無いので寄せられません。"));
        return;
    }
    kachakacha::v2::app::WireEditFields fields = made.Value();
    fields.construction = entity->construction;
    fields.points[atEnd ? fields.points.size() - 1 : 0] = fact.target;
    ApplySelectedEdit(&fields);
    SetStatus(QStringLiteral("寄せる: %1 の%2を %3 へ ")
            .arg(QString::fromStdString(wires[target].label),
                atEnd ? QStringLiteral("終点") : QStringLiteral("始点"),
                QString::fromStdString(wires[fact.other].label))
        + QStringLiteral("%1 mm 動かしました。").arg(fact.distanceMm, 0, 'f', 3));
}

namespace {

bool NewlyCoincidentExtrudeCircles(const kachakacha::v2::document::Document& document,
    kachakacha::v2::base::EntityId source,
    const kachakacha::v2::domain::CreateWireDefinition& previous,
    const kachakacha::v2::domain::CreateWireDefinition& edited,
    const std::vector<kachakacha::v2::base::FeatureId>& affected)
{
    using namespace kachakacha::v2;
    const auto fullCircle = [](const domain::CreateWireDefinition& wire) -> const geometry::CurveSegment* {
        return wire.segments.size() == 1 && wire.segments.front().Kind() == geometry::CurveKind::Circle
            ? &wire.segments.front() : nullptr;
    };
    const auto* next = fullCircle(edited);
    if (!next) return false;
    const auto* before = fullCircle(previous);
    const auto& tolerance = document.Snapshot().settings.tolerance;
    const auto sameCircle = [&](const geometry::CurveSegment& a, const geometry::CurveSegment& b) {
        return geometry::Distance(a.Center(), b.Center()) <= tolerance.modelLinearMm
            && std::abs(a.Radius() - b.Radius()) <= tolerance.modelLinearMm
            && geometry::Cross(a.Normal(), b.Normal()).Length() <= tolerance.modelAngularRad;
    };
    for (const auto featureId : affected) {
        const auto* feature = document.FindFeature(featureId);
        if (!feature || !feature->enabled) continue;
        const auto* extrude = std::get_if<domain::ExtrudeDefinition>(&feature->definition);
        if (!extrude || std::find(extrude->profiles.begin(), extrude->profiles.end(), source)
                == extrude->profiles.end()) continue;
        for (const auto profile : extrude->profiles) {
            if (profile == source) continue;
            const auto* entity = document.FindEntity(profile);
            const auto* owner = entity ? document.FindFeature(entity->createdBy) : nullptr;
            const auto* wire = owner ? std::get_if<domain::CreateWireDefinition>(&owner->definition) : nullptr;
            const auto* other = wire ? fullCircle(*wire) : nullptr;
            if (other && sameCircle(*next, *other) && (!before || !sameCircle(*before, *other))) return true;
        }
    }
    return false;
}

const domain::ExtrudeDefinition* IndependentDistanceExtrude(const document::Document& document,
    std::span<const app::ShapeRebuildStep> affected,
    const v2ui::NativeShapes& parts, const v2ui::NativeShapes& surfaces)
{
    using namespace kachakacha::v2;
    if (affected.size() != 1) return nullptr;
    const auto& step = affected.front();
    if (step.kind != app::ShapeRebuildKind::Extrude || step.outputOrdinal != 0
        || !parts.contains(step.outputEntityId.ToString())) return nullptr;
    const auto* feature = document.FindFeature(step.featureId);
    if (!feature || feature->outputs.size() != 1
        || feature->outputs.front().kind != domain::EntityKind::Part) return nullptr;
    const auto* extrude = std::get_if<domain::ExtrudeDefinition>(&feature->definition);
    if (!extrude || extrude->profiles.empty() || !extrude->targets.empty()
        || extrude->extentTarget || extrude->endCap.Planar()
        || extrude->booleanMode != static_cast<int>(modeling::ExtrudeBooleanMode::NewPart)
        || extrude->extentMode != static_cast<int>(modeling::ExtrudeExtentMode::Distance)) return nullptr;
    const bool directWires = std::all_of(extrude->profiles.begin(), extrude->profiles.end(), [&](auto id) {
        const auto* entity = document.FindEntity(id);
        const auto* owner = entity ? document.FindFeature(entity->createdBy) : nullptr;
        return owner && std::holds_alternative<domain::CreateWireDefinition>(owner->definition)
            && !surfaces.contains(id.ToString());
    });
    return directWires ? extrude : nullptr;
}

base::Result<kernel::ExtrudeBuildResult> BuildIndependentDistanceExtrude(
    const domain::ExtrudeDefinition& definition, std::vector<modeling::ExtrudeProfile> profiles,
    const geometry::GeometryTolerance& tolerance)
{
    const auto request = v2ui::SavedExtrudeRequest(definition, std::move(profiles));
    const auto analysis = modeling::AnalyzeExtrudeRequest(request, tolerance);
    if (!analysis.HasValue()) return base::Result<kernel::ExtrudeBuildResult>::Failure(analysis.Diagnostics());
    return kernel::BuildExtrude(request, analysis.Value(), tolerance);
}

bool AdoptIndependentDistanceExtrude(const kernel::ExtrudeBuildResult& result, const std::string& output,
    v2ui::NativeShapes& parts, const v2ui::NativeShapes& surfaces,
    NativeEdges& edges, NativeEdges& flatBoundaries, document::Document::Transaction* transaction)
{
    using namespace kachakacha::v2;
    std::vector<modeling::KernelShapeHandle> handles;
    for (const auto& part : result.parts) handles.push_back(part.handle);
    v2ui::ShapeListOwner owned(handles);
    if (handles.size() != 1 || !handles.front().Valid()) return false;

    std::vector<geometry::CurveSegment> boundary;
    for (const auto* wires : {&result.endProfileWires, &result.sideBoundaryWires}) {
        for (const auto& wire : *wires) boundary.insert(boundary.end(), wire.begin(), wire.end());
    }
    if (transaction && !transaction->Commit()) return false;

    const auto previous = parts.at(output);
    parts.at(output) = owned.Take(0);
    edges[output] = std::move(boundary);
    if (result.endProfileWires.empty()) flatBoundaries.erase(output);
    else flatBoundaries[output] = result.endProfileWires.front();
    const auto retained = [&](const auto& shapes) {
        return std::any_of(shapes.begin(), shapes.end(), [&](const auto& entry) {
            return entry.second.value == previous.value;
        });
    };
    if (!retained(parts) && !retained(surfaces)) kernel::ReleaseShape(previous);
    return true;
}

} // namespace

bool V2MainWindow::CommitNumericWireEdit(kachakacha::v2::base::EntityId entityId,
    const kachakacha::v2::domain::Feature& feature,
    const kachakacha::v2::domain::CreateWireDefinition& edited)
{
    using namespace kachakacha::v2;
    using kachakacha::v2::document::SetConstructionCommand;
    using kachakacha::v2::document::UpdateFeatureDefinitionCommand;
    auto& document = session_->GetDocument();
    const auto* entity = document.FindEntity(entityId);
    if (!entity) return false;
    const bool constructionChanged = entity->construction != edited.construction;
    const auto affected = document.DownstreamFeatures(entityId);
    const auto* previous = std::get_if<domain::CreateWireDefinition>(&feature.definition);
    if (previous && NewlyCoincidentExtrudeCircles(document, entityId, *previous, edited, affected)) {
        const auto message = QStringLiteral("押し出しの円形輪郭が重なり、穴の境界を区別できないため、変更を取り消しました。");
        SetStatus(message);
        editDock_->SetMessage(message);
        return false;
    }
    auto rebuildPlan = affected.empty() ? std::vector<app::ShapeRebuildStep>{}
        : app::PlanShapeRebuild(document.Snapshot());
    std::erase_if(rebuildPlan, [&](const auto& step) {
        return std::find(affected.begin(), affected.end(), step.featureId) == affected.end();
    });
    const bool rebuild = !rebuildPlan.empty();

    const std::string label = "線を数値で直す";
    auto transaction = std::make_unique<document::Document::Transaction>(document, label);
    // 数値編集の結果は曲線そのものを保存する。編集前の投影元などを再評価する入力にはしない。
    const auto changed = document.Run(UpdateFeatureDefinitionCommand(
        feature.id, edited, {}, label));
    if (!changed.committed) {
        ReportDiagnostics(changed.diagnostics);
        return false;
    }
    if (constructionChanged) {
        const auto updated = document.Run(SetConstructionCommand({entityId}, edited.construction));
        if (!updated.committed) {
            ReportDiagnostics(updated.diagnostics);
            return false;
        }
    }
    QString problems;
    const auto* independent = IndependentDistanceExtrude(document, rebuildPlan, partShapes_, guideShapes_);
    const bool rebuildAll = rebuild && !independent;
    if (rebuild) RefreshPartEdges();
    if (independent) {
        const auto built = BuildIndependentDistanceExtrude(*independent,
            ExtrudeProfilesFor(independent->profiles, independent->profileSeeds), document.Snapshot().settings.tolerance);
        if (built.HasValue() && AdoptIndependentDistanceExtrude(built.Value(), rebuildPlan.front().outputEntityId.ToString(),
                partShapes_, guideShapes_, partEdges_, partFlatBoundary_, transaction.get())) return true;
        if (!built.HasValue()) ReportDiagnostics(built.Diagnostics());
        problems = QStringLiteral("押し出しの出力を元の部品として更新できませんでした。");
    } else if (rebuildAll) {
        RebuildKernelShapes();
        problems = RebuildProblems();
    }
    if (problems.isEmpty() && transaction->Commit()) return true;

    transaction.reset();
    if (rebuildAll) RebuildKernelShapes();
    AdoptCurrentDocument(!rebuildAll);
    const auto message = problems.isEmpty()
        ? QStringLiteral("変更を確定できませんでした。")
        : QStringLiteral("参照先を再計算できないため変更を取り消しました。%1").arg(problems);
    SetStatus(message);
    editDock_->SetMessage(message);
    return false;
}

void V2MainWindow::ApplySelectedEdit(const kachakacha::v2::app::WireEditFields* wireOverride)
{
    using kachakacha::v2::document::UpdateFeatureDefinitionCommand;
    const auto& selection = viewport_->Selection();
    if (selection.entityIds.size() != 1) {
        ReportDiagnostics({kachakacha::v2::app::NothingToEditDiagnostic(selection.entityIds.size())});
        return;
    }
    const auto entityId = selection.entityIds.front();
    const auto* entity = session_->GetDocument().FindEntity(entityId);
    const auto* feature = entity != nullptr
        ? session_->GetDocument().FindFeature(entity->createdBy)
        : nullptr;
    if (entity == nullptr || feature == nullptr) {
        SetStatus(QStringLiteral("選んだものの作り方が見つかりません。"));
        return;
    }
    const auto tolerance = session_->GetDocument().Snapshot().settings.tolerance;
    bool applied = false;
    if (const auto* plane = std::get_if<kachakacha::v2::domain::CreateWorkPlaneDefinition>(
            &feature->definition)) {
        const auto edited = kachakacha::v2::app::EditedPlaneDefinition(*plane,
            editDock_->PlaneFields(), tolerance);
        if (!edited.HasValue()) {
            ReportDiagnostics(edited.Diagnostics());
            editDock_->SetMessage(QString::fromStdString(edited.FirstSummaryJa()));
            return;
        }
        const auto changed = session_->GetDocument().Run(UpdateFeatureDefinitionCommand(
            feature->id, edited.Value(), {}, "作業平面を数値で直す"));
        if (!changed.committed) {
            ReportDiagnostics(changed.diagnostics);
            return;
        }
        applied = true;
        if (activeWorkPlaneId_ == entityId) {
            // 作業中の平面を直したなら、グリッドと作図面も付いてくる。
            if (const auto frame = WorkPlaneFrameOf(entityId); frame.has_value()) {
                ApplyWorkPlane(*frame, entityId);
            }
        }
    } else if (const auto* wire = std::get_if<kachakacha::v2::domain::CreateWireDefinition>(
                   &feature->definition)) {
        const auto fields = wireOverride != nullptr ? *wireOverride : editDock_->WireFields();
        const auto edited = kachakacha::v2::app::EditedWireDefinition(*wire, fields,
            EditAngleFrame(fields.sourcePlaneId, nullptr), *ids_);
        if (!edited.HasValue()) {
            ReportDiagnostics(edited.Diagnostics());
            editDock_->SetMessage(QString::fromStdString(edited.FirstSummaryJa()));
            return;
        }
        if (!CommitNumericWireEdit(entityId, *feature, edited.Value())) return;
        applied = true;
    }
    if (!applied) {
        SetStatus(QStringLiteral("この種類は数値で編集できません。"));
        return;
    }
    AdoptCurrentDocument();
    // 直したものをそのまま選んでおく。選び直さずに続けて直せる。
    kachakacha::v2::app::SelectionSet next;
    next.entityIds.push_back(entityId);
    viewport_->SetSelection(next);
    RefreshEditDock();
    SetStatus(QStringLiteral("数値変更を適用しました。"));
}
