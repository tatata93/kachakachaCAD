#include "kachakacha/app/DrawingSession.h"

#include <algorithm>
#include <cmath>
#include "kachakacha/app/PlaneFocus.h"
#include "kachakacha/app/SceneBuilder.h"

namespace kachakacha::v2::app {

using base::EntityId;
using base::FeatureId;
using base::IdKind;
using base::SegmentId;
using document::AddFeatureCommand;
using domain::CreatePointDefinition;
using domain::CreateWireDefinition;
using domain::Entity;
using domain::EntityKind;
using domain::Feature;
using domain::FeatureOutput;
using domain::FeatureType;
using modeling::SnapCurve;
using modeling::SnapDrawingPoint;
using modeling::ToolOutput;
using modeling::ToolSession;

namespace {

//! ツールから、作られるものの種類を決める。
[[nodiscard]] EntityKind KindFor(DrawingTool tool)
{
    switch (tool) {
    case DrawingTool::Point:
    case DrawingTool::SetGridOrigin:
        return EntityKind::Point;
    default:
        return EntityKind::Wire;
    }
}

[[nodiscard]] FeatureType FeatureTypeFor(DrawingTool tool)
{
    switch (tool) {
    case DrawingTool::Point:
    case DrawingTool::SetGridOrigin:
        return FeatureType::CreatePoint;
    default:
        return FeatureType::CreateWire;
    }
}

} // namespace

DrawingSession::DrawingSession(base::DocumentId documentId, base::IdGenerator& ids)
    : document_(documentId), ids_(&ids)
{
    session_ = std::make_unique<ToolSession>(tool_, toolSettings_,
        document_.Snapshot().settings.tolerance);
}

void DrawingSession::SelectTool(DrawingTool tool)
{
    // ツールを変えたら途中の点は捨てる。持ち越すと、前のツールの点が混ざる。
    // 吸着の持ち越しも捨てる。前のツールで選んでいた吸着先を、次のツールへ引き継がない。
    tool_ = tool;
    session_ = std::make_unique<ToolSession>(tool_, toolSettings_,
        document_.Snapshot().settings.tolerance);
    snapHysteresis_.Reset();
    SetSnapCandidateFilter({});
}

void DrawingSession::SetToolSettings(ToolSettings settings)
{
    // Changing the side/radius of the same two-point arc must keep its start.
    const bool keepArcStart = tool_ == DrawingTool::Arc && toolSettings_.arcMode == settings.arcMode
        && (settings.arcMode == modeling::ArcMode::StartTangent
            || settings.arcMode == modeling::ArcMode::EndpointsAndRadius)
        && session_->Points().size() == 1;
    const auto start = keepArcStart ? std::optional<geometry::Vector3>(session_->Points().front())
                                   : std::nullopt;
    toolSettings_ = std::move(settings);
    session_ = std::make_unique<ToolSession>(tool_, toolSettings_,
        document_.Snapshot().settings.tolerance);
    if (start) (void)session_->AddPoint(*start); // One previously validated point cannot finish an arc.
    snapHysteresis_.Reset();
    SetSnapCandidateFilter({});
}

void DrawingSession::SetScene(SnapScene scene)
{
    // 場面が入れ替わったら、持ち越していた吸着先は当てにならない。その場で捨てる。
    scene_ = std::move(scene);
    snapHysteresis_.Reset();
    SetSnapCandidateFilter({});
    NotifySceneChanged();
}

bool DrawingSession::Undo()
{
    if(!document_.Undo())return false;
    CancelTool();SetScene(RebuildSceneKeepingView(scene_,document_.Snapshot(),*ids_));return true;
}
bool DrawingSession::Redo()
{
    if(!document_.Redo())return false;
    CancelTool();SetScene(RebuildSceneKeepingView(scene_,document_.Snapshot(),*ids_));return true;
}

DrawingSession::SceneChangedConnection DrawingSession::OnSceneChanged(
    std::function<void()> callback)
{
    // 綱そのものは「生きているか」だけを表す。
    auto alive = std::make_shared<bool>(true);
    sceneListeners_.push_back(SceneListener{alive, std::move(callback)});
    return SceneChangedConnection(std::move(alive));
}

void DrawingSession::NotifySceneChanged()
{
    // 画面にも知らせる。持ち越しだけ捨てても、出しているリングは消えない。
    //
    // 呼ぶ前に写しを取る。聞き手の中で場面をもう一度替えられても、
    // いま回している並びが作り替えられないようにするためである。
    //
    // 写しは **綱ごと** 取る。関数だけを写すと、先に呼んだ相手が後の相手の綱を
    // 切っても、写しのほうが残っていて呼んでしまう。呼ぶ直前にもう一度見る。
    std::vector<SceneListener> snapshot;
    snapshot.reserve(sceneListeners_.size());
    for (auto listener = sceneListeners_.begin(); listener != sceneListeners_.end();) {
        const auto alive = listener->alive.lock();
        if (!alive || !*alive) {
            listener = sceneListeners_.erase(listener);   // 切れた相手は呼ばない
            continue;
        }
        snapshot.push_back(*listener);
        ++listener;
    }
    for (const auto& listener : snapshot) {
        const auto alive = listener.alive.lock();
        if (!alive || !*alive) {
            continue;   // 直前の相手がここの綱を切った。呼ばない。
        }
        listener.callback();
    }
}

void DrawingSession::SetSnapSettings(SnapSettings settings)
{
    if (settings.suppressed) {
        snapHysteresis_.Reset();
        SetSnapCandidateFilter({});
    }
    snapSettings_ = std::move(settings);
}

void DrawingSession::SetSnapCandidateFilter(std::function<bool(const SnapCandidate&)> filter)
{
    snapCandidateFilter_=std::move(filter);
    explicitHeldSnap_.reset();
    snapHysteresis_.Reset();
}

void DrawingSession::SetDrawingPlaneOnly(bool enabled)
{
    if (drawingPlaneOnly_ == enabled) return;
    drawingPlaneOnly_ = enabled;
    CancelTool();
}

bool DrawingSession::DrawingPlaneLimited() const noexcept
{
    return drawingPlaneOnly_ && UsesDrawingPlaneFocus(tool_);
}

HoverResult DrawingSession::Hover(const ScreenPoint& pointer)
{
    return Evaluate(pointer, true);
}

HoverResult DrawingSession::PeekHover(const ScreenPoint& pointer)
{
    return Evaluate(pointer, false);
}

HoverResult DrawingSession::Evaluate(const ScreenPoint& pointer, bool keepHold)
{
    HoverResult result;
    SnapSettings settings = snapSettings_;
    settings.includeScreenIntersections = false;
    if (DrawingPlaneLimited()) settings.limitPlane = scene_.workPlane;
    // 直前に置いた点があれば、接点と垂足の基準にする。
    if (!session_->Points().empty()) {
        settings.referencePoint = session_->Points().back();
    }
    const auto& tolerance = document_.Snapshot().settings.tolerance;
    std::optional<SnapScene> filtered;
    if(snapEntityFilter_){filtered=scene_;
        std::erase_if(filtered->curves,[this](const auto& c){return !snapEntityFilter_(c.entityId);});
        std::erase_if(filtered->points,[this](const auto& p){return !snapEntityFilter_(p.entityId);});}
    const auto& snapScene=filtered?*filtered:scene_;
    if (snapCandidateFilter_ && !settings.suppressed) {
        settings.heldSnap=explicitHeldSnap_;
        auto candidates=modeling::CollectSnapCandidates(snapScene,mapping_,pointer,settings,tolerance);
        std::erase_if(candidates,[this](const auto& candidate){return !snapCandidateFilter_(candidate);});
        result.snap=modeling::ChooseSnap(candidates,settings);
        if (keepHold) explicitHeldSnap_=result.snap;
    } else if (keepHold) {
        result.snap = snapHysteresis_.Resolve(snapScene, mapping_, pointer, settings, tolerance);
    } else {
        // 持ち越しを読むだけで書き換えない。答えは Hover と同じ規則で出す。
        settings.heldSnap = snapHysteresis_.Held();
        result.snap = modeling::ChooseSnap(
            modeling::CollectSnapCandidates(snapScene, mapping_, pointer, settings, tolerance),
            settings);
    }
    if (result.snap.has_value()) {
        result.position = result.snap->position;
    } else if (scene_.workPlane.active && !snapCandidateFilter_) {
        result.position = mapping_.UnprojectOntoPlane(pointer, scene_.workPlane.origin,
            scene_.workPlane.normal);
    }
    if (result.position.has_value() && adjustPoint_) {
        // 吸着したあとに寄せる。先に寄せると、寄せた先へまた吸着して元へ戻る。
        result.position = adjustPoint_(*result.position, result.snap.has_value()
            && result.snap->kind != modeling::SnapKind::FreeOnPlane);
    }
    if (result.position.has_value()) {
        if (scene_.workPlane.active) {
            session_->SetPlane(scene_.workPlane.normal,
                scene_.workPlane.uDirection.value_or(scene_.grid.uDirection));
        }
        result.preview = session_->Preview(*result.position);
    }
    result.messageJa = session_->Prompt().messageJa;
    if (result.snap.has_value()) {
        result.messageJa += "  [" + std::string(modeling::SnapKindLabelJa(result.snap->kind))
            + "]";
    } else if (snapSettings_.suppressed) {
        result.messageJa += "  [スナップなし]";
    }
    return result;
}

ClickResult DrawingSession::Click(const ScreenPoint& pointer)
{
    ClickResult result;
    const HoverResult hover = Hover(pointer);
    if (!hover.position.has_value()) {
        result.diagnostics.push_back(base::MakeError("UI-S001",
            "その場所では点を置けません。",
            "作業平面が選ばれていないか、視線が平面と平行です。"));
        return result;
    }
    return PlacePoint(*hover.position);
}

ClickResult DrawingSession::PlacePoint(const geometry::Vector3& world)
{
    ClickResult result;
    if (session_ == nullptr) {
        result.diagnostics.push_back(base::MakeError("UI-S001",
            "その場所では点を置けません。", "道具が選ばれていません。"));
        return result;
    }
    if (DrawingPlaneLimited() && (!scene_.workPlane.active
            || std::abs(geometry::Dot(world - scene_.workPlane.origin, scene_.workPlane.normal))
                > document_.Snapshot().settings.tolerance.modelLinearMm
                    * scene_.workPlane.normal.Length())) {
        result.diagnostics.push_back(base::MakeError("UI-S002", "作図面の外には点を置けません。",
            "作図面上の座標を指定するか、上部の「3D作図」へ切り替えてください。"));
        return result;
    }
    // 置く前に、いまの作業平面の向きを道具へ渡す。矩形の辺・円の面はこれで決まる。
    if (scene_.workPlane.active) {
        session_->SetPlane(scene_.workPlane.normal,
            scene_.workPlane.uDirection.value_or(scene_.grid.uDirection));
    }
    auto placed = session_->AddPoint(world);
    if (!placed.HasValue()) {
        result.diagnostics = placed.Diagnostics();
        return result;
    }
    result.placedPoint = true;
    if (!placed.Value().has_value()) {
        return result;   // まだ確定していない
    }
    return Commit(*placed.Value());
}

ClickResult DrawingSession::FinishTool()
{
    ClickResult result;
    auto finished = session_->Finish();
    if (!finished.HasValue()) {
        result.diagnostics = finished.Diagnostics();
        return result;
    }
    return Commit(finished.Value());
}

std::size_t DrawingSession::PlacedPointCount() const noexcept
{
    return session_ == nullptr ? 0 : session_->Points().size();
}

geometry::Vector3 DrawingSession::ConstraintAnchor() const noexcept
{
    if (session_ == nullptr || session_->Points().empty()) {
        return geometry::Vector3{};
    }
    const bool fromLast = tool_ == DrawingTool::Polyline || tool_ == DrawingTool::Spline;
    return fromLast ? session_->Points().back() : session_->Points().front();
}

void DrawingSession::CancelTool()
{
    session_->Cancel();
    snapHysteresis_.Reset();
    SetSnapCandidateFilter({});
}

bool DrawingSession::UndoLastPoint()
{
    return session_->UndoLastPoint();
}

ClickResult DrawingSession::AddWire(std::vector<geometry::CurveSegment> segments,
    bool construction, std::string_view label)
{
    ClickResult result;
    if (segments.empty()) {
        result.diagnostics.push_back(base::MakeError("UI-D001", "点が足りません。",
            "線が1本もありません。"));
        return result;
    }
    // 道具を通さずに置く線(数値入力)。文書へ入れる道はクリックと同じにする。
    ToolOutput output;
    output.segments = std::move(segments);
    output.construction = construction;
    const DrawingTool previous = tool_;
    tool_ = DrawingTool::Line;
    result = Commit(output, label);
    tool_ = previous;
    return result;
}

ClickResult DrawingSession::Commit(const ToolOutput& output, std::string_view label)
{
    ClickResult result;
    result.placedPoint = true;
    if (output.segments.empty() && output.points.empty()) {
        // 変換ツール。ここでは形を作らない。集めた点が何を意味するかだけを決める。
        result.commandLabel = std::string(modeling::DrawingToolNameJa(tool_));
        if (!output.transformPoints.empty()) {
            auto planned = modeling::PlanTransform(tool_, output.transformPoints,
                scene_.workPlane.normal, document_.Snapshot().settings.tolerance,
                toolSettings_.scaleFactor);
            if (!planned.HasValue()) {
                result.diagnostics = planned.Diagnostics();
                return result;
            }
            result.transform = planned.Value();
        }
        return result;
    }

    Feature feature;
    feature.id = ids_->NextTyped<IdKind::Feature>();
    feature.type = FeatureTypeFor(tool_);
    feature.displayName = label.empty() ? std::string(modeling::DrawingToolNameJa(tool_))
                                        : std::string(label);

    Entity entity;
    entity.id = ids_->NextTyped<IdKind::Entity>();
    entity.kind = KindFor(tool_);
    entity.displayName = feature.displayName;
    entity.createdBy = feature.id;
    entity.construction = output.construction;

    if (!output.points.empty()) {
        CreatePointDefinition definition;
        definition.positionMm = output.points.front();
        definition.xExpression = {"", definition.positionMm.x,
            geometry::QuantityKind::Length};
        definition.yExpression = {"", definition.positionMm.y,
            geometry::QuantityKind::Length};
        definition.zExpression = {"", definition.positionMm.z,
            geometry::QuantityKind::Length};
        feature.definition = std::move(definition);
        feature.outputs.push_back(FeatureOutput{"point", entity.id, EntityKind::Point});
    } else {
        CreateWireDefinition definition;
        definition.segments = output.segments;
        for (std::size_t index = 0; index < output.segments.size(); ++index) {
            definition.segmentIds.push_back(ids_->NextTyped<IdKind::Segment>());
        }
        definition.construction = output.construction;
        feature.definition = std::move(definition);
        feature.outputs.push_back(FeatureOutput{"wire", entity.id, EntityKind::Wire});
    }

    const EntityId createdId = entity.id;
    // 指した点や制御多角形も残すときは、線とひとまとまりにする(元に戻すのは一度で済む)。
    const bool keepPoints = !output.keptPoints.empty();
    const bool together = keepPoints || output.controlPolygon.size() >= 2;
    if (together) {
        document_.BeginCompound(feature.displayName);
    }
    const auto commandResult = document_.Run(
        AddFeatureCommand(feature, {entity}, feature.displayName));
    result.committed = commandResult.committed;
    result.diagnostics = commandResult.diagnostics;
    result.commandLabel = commandResult.delta.label;
    if (commandResult.committed) {
        // 作れたが言っておくこと(押した点からのずれなど)。案内に出す。
        result.diagnostics.insert(result.diagnostics.end(), output.warnings.begin(),
            output.warnings.end());
    }
    if (commandResult.committed) {
        result.createdEntityIds.push_back(createdId);
        AddToScene(output, createdId);
        if (keepPoints) {
            AddKeptPoints(output, result);
        }
        if (output.controlPolygon.size() >= 2) {
            AddControlPolygon(output, result);
        }
    }
    if (together) {
        document_.EndCompound();
    }
    return result;
}

void DrawingSession::AddControlPolygon(const ToolOutput& output, ClickResult& result)
{
    // 制御点を順に結んだ折れ線。**補助線**として残す(面や押し出しの輪郭に拾われない)。
    CreateWireDefinition definition;
    for (std::size_t index = 1; index < output.controlPolygon.size(); ++index) {
        const auto line = geometry::CurveSegment::MakeLine(output.controlPolygon[index - 1],
            output.controlPolygon[index]);
        if (!line.HasValue()) {
            continue;   // 重なった制御点は飛ばす
        }
        definition.segments.push_back(line.Value());
        definition.segmentIds.push_back(ids_->NextTyped<IdKind::Segment>());
    }
    if (definition.segments.empty()) {
        return;
    }
    definition.construction = true;
    Feature feature;
    feature.id = ids_->NextTyped<IdKind::Feature>();
    feature.type = FeatureTypeFor(DrawingTool::Polyline);
    feature.displayName = "制御多角形";
    Entity entity;
    entity.id = ids_->NextTyped<IdKind::Entity>();
    entity.kind = EntityKind::Wire;
    entity.displayName = feature.displayName;
    entity.createdBy = feature.id;
    entity.construction = true;
    const std::vector<geometry::CurveSegment> segments = definition.segments;
    const auto segmentIds = definition.segmentIds;
    feature.definition = std::move(definition);
    feature.outputs.push_back(FeatureOutput{"wire", entity.id, EntityKind::Wire});
    const auto added = document_.Run(AddFeatureCommand(feature, {entity}, "制御多角形"));
    if (!added.committed) {
        result.diagnostics.insert(result.diagnostics.end(), added.diagnostics.begin(),
            added.diagnostics.end());
        return;
    }
    result.createdEntityIds.push_back(entity.id);
    for (std::size_t index = 0; index < segments.size(); ++index) {
        scene_.curves.push_back(
            SnapCurve{entity.id, segmentIds[index], segments[index], true});
    }
}

void DrawingSession::AddKeptPoints(const ToolOutput& output, ClickResult& result)
{
    for (const Vector3& point : output.keptPoints) {
        Feature feature;
        feature.id = ids_->NextTyped<IdKind::Feature>();
        feature.type = FeatureTypeFor(DrawingTool::Point);
        feature.displayName = "指定点";
        Entity entity;
        entity.id = ids_->NextTyped<IdKind::Entity>();
        entity.kind = EntityKind::Point;
        entity.displayName = feature.displayName;
        entity.createdBy = feature.id;
        CreatePointDefinition definition;
        definition.positionMm = point;
        definition.xExpression = {"", point.x, geometry::QuantityKind::Length};
        definition.yExpression = {"", point.y, geometry::QuantityKind::Length};
        definition.zExpression = {"", point.z, geometry::QuantityKind::Length};
        feature.definition = std::move(definition);
        feature.outputs.push_back(FeatureOutput{"point", entity.id, EntityKind::Point});
        const auto added = document_.Run(AddFeatureCommand(feature, {entity}, "指定点"));
        if (!added.committed) {
            result.diagnostics.insert(result.diagnostics.end(), added.diagnostics.begin(),
                added.diagnostics.end());
            continue;
        }
        result.createdEntityIds.push_back(entity.id);
        scene_.points.push_back(SnapDrawingPoint{entity.id, point});
    }
}

void DrawingSession::AddToScene(const ToolOutput& output, EntityId entityId)
{
    // 作ったものは、すぐ次のスナップの相手になる。
    // V1はここが繋がっていなかったので、引いたばかりの線の端点へ吸着できなかった。
    for (const Vector3& point : output.points) {
        scene_.points.push_back(SnapDrawingPoint{entityId, point});
    }
    if (!output.segments.empty()) {
        // 作図直後も保存・Undo/Redo後も、同じSegment UUIDを参照する。
        const auto* entity = document_.FindEntity(entityId);
        const auto& wire = std::get<CreateWireDefinition>(document_.FindFeature(entity->createdBy)->definition);
        for (std::size_t index = 0; index < output.segments.size(); ++index) {
            scene_.curves.push_back(SnapCurve{entityId, wire.segmentIds[index],
                output.segments[index], output.construction});
        }
    }
}

} // namespace kachakacha::v2::app
