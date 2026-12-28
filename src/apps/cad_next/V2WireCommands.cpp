#include "V2SelectionRoleInputs.h"
#include "kachakacha/app/PlaneFocus.h"
#include "V2OffsetTool.h"
#include "V2WireEditEvaluation.h"
#include "V2WireSource.h"
#include "V2GeneratedWirePicking.h"
#include "V2PointTransform.h"
#include "V2TrimSourcePolicy.h"
#include "kachakacha/document/Dimension.h"
//! 線の編集コマンド(V2MainWindow の一部)。
//!
//! 分割・結合・端点一致・接線接続・曲率接続・面取り・丸め・オフセットを、
//! すべて同じ道で通す。ここでやるのは3つだけである。
//!   1. 選んでいる線を、選んだ順のまま core へ渡す
//!   2. core が計算した結果で Feature を1つ作る
//!   3. 使い切った線を消す
//! 幾何の判断は1つもしない。判断は core にある。

#include "V2MainWindow.h"
#include "V2CornerSelection.h"
#include "V2SurfaceEditTool.h"

#include "kachakacha/app/PointSources.h"

#include "kachakacha/app/CommandParameters.h"
#include "kachakacha/app/DirectWireEntry.h"
#include "kachakacha/app/IntersectionPoints.h"
#include "kachakacha/app/SceneBuilder.h"
#include "kachakacha/app/Selection.h"
#include "kachakacha/app/ShapeRebuild.h"
#include "kachakacha/document/Commands.h"
#include "kachakacha/fabrication/SurfaceProjection.h"
#include "kachakacha/fabrication/WrapProjection.h"
#include "kachakacha/document/FeatureReevaluation.h"
#include "kachakacha/geometry/CurveProjection.h"
#include "kachakacha/geometry/CurveTrim.h"
#include "kachakacha/geometry/Measurement.h"

#include <QString>
#include <QStringList>

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

using kachakacha::v2::domain::WireTransformMethod;
using kachakacha::v2::document::OutputGroup;

//! 台帳のIDと編集の対応。ここに無いものは線の編集ではない。
struct WireEditBinding {
    std::string_view commandId;
    WireTransformMethod method;
    const char* labelJa;
    //! 使い切ったら元の線を消すか。結合は消す。オフセットは残す。
    bool consumesInputs;
    //! 1本目だけを使い切るか。分割の刃(2本目以降)は残す。
    //! 残さないと、切っただけで刃が消える。実際にそうなっていた。
    bool consumesFirstOnly;
    //! 大きさ(面取り量・丸め半径・オフセット距離)が要るか。
    bool needsSize;
    //! 線ごとに別々に直すか(オフセット・角の加工)。何本選んでも 1 本ずつ直し、1 回の取り消しで戻る。
    //! 偽の命令(分割・結合・面取り…)は、選んだ線どうしの関係で 1 本を作る。
    bool perWire = false;
};

constexpr WireEditBinding kWireEdits[] = {
    {"wire.split", WireTransformMethod::Split, "分割", true, true, false},
    {"wire.join", WireTransformMethod::Join, "結合", true, false, false},
    {"wire.coincident", WireTransformMethod::Coincident, "端点一致", true, false, false},
    {"wire.tangent", WireTransformMethod::Tangent, "接線接続", true, false, false},
    {"wire.curvature", WireTransformMethod::Curvature, "曲率接続", true, false, false},
    {"wire.chamfer", WireTransformMethod::Chamfer, "C面取り", true, false, true},
    {"wire.fillet", WireTransformMethod::Fillet, "R丸め", true, false, true},
    // オフセットは元の線を残す(V1 と同じ)。距離は数の棚「オフセット距離」。
    {"wire.offset", WireTransformMethod::Offset, "オフセット", false, false, true, true},
    {"wire.meet_lines", WireTransformMethod::MeetLines, "2線を交点まで", true, false, false},
    {"wire.corner_chamfer", WireTransformMethod::CornerChamfer, "角の加工(落とす)", true, false, true,
        true},
    {"wire.corner_fillet", WireTransformMethod::CornerFillet, "角の加工(丸める)", true, false, true,
        true},
};

[[nodiscard]] const WireEditBinding* FindWireEdit(std::string_view id)
{
    for (const WireEditBinding& binding : kWireEdits) {
        if (binding.commandId == id) {
            return &binding;
        }
    }
    return nullptr;
}

// Only selected wire segments can be consumed. Unpicked siblings remain in the result.
std::vector<kachakacha::v2::base::EntityId> EditedWireIds(
    const kachakacha::v2::app::SelectionSet& selection,
    const kachakacha::v2::modeling::SnapScene& scene)
{
    std::vector<kachakacha::v2::base::EntityId> ids;
    for (const auto& id : selection.entityIds) {
        for (const auto& curve : scene.curves) {
            if (curve.entityId == id && kachakacha::v2::app::IsCurveSelected(
                    selection, id, curve.segmentId)) {
                ids.push_back(id);
                break;
            }
        }
    }
    return ids;
}

void KeepUneditedSegments(std::vector<kachakacha::v2::geometry::CurveSegment>& result,
    const kachakacha::v2::app::SelectionSet& selection,
    const kachakacha::v2::modeling::SnapScene& scene,
    const std::vector<kachakacha::v2::base::EntityId>& consumed, bool firstOnly)
{
    std::optional<kachakacha::v2::base::SegmentId> firstSegment;
    if (firstOnly && !selection.ordered.empty()) {
        const auto& ref = selection.ordered.front();
        for (const auto& curve : scene.curves) {
            if (curve.entityId == ref.entityId && (!ref.segmentId || curve.segmentId == *ref.segmentId)) {
                firstSegment = curve.segmentId;
                break;
            }
        }
    }
    bool firstUsed = false;
    for (const auto& id : consumed) {
        for (const auto& curve : scene.curves) {
            if (curve.entityId != id) continue;
            const bool selected = kachakacha::v2::app::IsCurveSelected(selection, id, curve.segmentId);
            const bool used = selected && (!firstOnly || (firstSegment
                ? curve.segmentId == *firstSegment : !firstUsed));
            if (used) firstUsed = true;
            else result.push_back(curve.segment);
        }
    }
}

auto EvaluateWireInputs(V2MainWindow& window,const kachakacha::v2::domain::TransformWireDefinition& definition,
    const std::vector<kachakacha::v2::geometry::CurveSegment>& curves,const kachakacha::v2::geometry::GeometryTolerance& tolerance)
{
    return definition.method == WireTransformMethod::Offset
        ? V2OffsetTool::Evaluate(window, definition, curves, tolerance)
        : v2ui::EvaluateWireEdit(definition, curves, tolerance);
}
} // namespace

bool V2MainWindow::IsWireEditCommand(std::string_view id)
{
    return FindWireEdit(id) != nullptr || id == "wire.project"
        || id == "wire.project_surface" || id == "wire.wrap_project"
        || id == "wire.trim" || id == "wire.extend"
        || id == "wire.intersection_points" || id == "wire.center_points"
        || id == "wire.key_points" || id == "wire.set_datum"
        || id == "wire.clear_datum";
}

void V2MainWindow::ProjectSelectedWires()
{
    using kachakacha::v2::document::AddFeatureCommand;
    using kachakacha::v2::domain::Entity;
    using kachakacha::v2::domain::EntityKind;
    using kachakacha::v2::domain::Feature;
    using kachakacha::v2::domain::FeatureOutput;
    using kachakacha::v2::domain::FeatureType;
    using kachakacha::v2::geometry::ProjectCurvesOntoPlane;
    using kachakacha::v2::geometry::ProjectionPlane;

    const auto& selection = viewport_->Selection();
    const auto inputs = kachakacha::v2::app::SelectedCurves(selection, session_->Scene());
    if (inputs.empty()) {
        SetStatus(QStringLiteral("面へ投影: 先に線を選んでください。"));
        return;
    }
    // 落とす先は、いまの作業平面。どの面へ落としたのかが後から分かるように、
    // 元の線は消さずに残す。
    ProjectionPlane plane;
    plane.origin = viewport_->WorkPlane().origin;
    plane.normal = viewport_->WorkPlane().normal;
    const auto& tolerance = session_->GetDocument().Snapshot().settings.tolerance;
    const auto projected = ProjectCurvesOntoPlane(inputs, plane, tolerance);
    if (!projected.HasValue()) {
        ReportDiagnostics(projected.Diagnostics());
        return;
    }

    Feature feature;
    feature.id = ids_->NextTyped<kachakacha::v2::base::IdKind::Feature>();
    feature.type = FeatureType::ProjectWire;
    feature.displayName = "面へ投影";
    feature.inputEntityIds = selection.entityIds;
    kachakacha::v2::domain::CreateWireDefinition wire;
    wire.segments = projected.Value();
    for (std::size_t index = 0; index < wire.segments.size(); ++index) {
        wire.segmentIds.push_back(ids_->NextTyped<kachakacha::v2::base::IdKind::Segment>());
    }
    feature.definition = std::move(wire);

    Entity entity;
    entity.id = ids_->NextTyped<kachakacha::v2::base::IdKind::Entity>();
    entity.kind = EntityKind::Wire;
    entity.displayName = "面へ投影";
    entity.createdBy = feature.id;
    feature.outputs.push_back(FeatureOutput{"wire", entity.id, EntityKind::Wire});

    const auto added = session_->GetDocument().Run(
        AddFeatureCommand(feature, {entity}, "面へ投影"));
    if (!added.committed) {
        ReportDiagnostics(added.diagnostics);
        return;
    }
    AdoptCurrentDocument();
    SetStatus(QStringLiteral("面へ投影: %1本を作業平面へ落としました。元の線は残しています。")
            .arg(static_cast<int>(projected.Value().size())));
}

void V2MainWindow::WrapProjectSelectedWires()
{
    using kachakacha::v2::document::AddFeatureCommand;
    using kachakacha::v2::domain::Entity;
    using kachakacha::v2::domain::EntityKind;
    using kachakacha::v2::domain::Feature;
    using kachakacha::v2::domain::FeatureOutput;
    using kachakacha::v2::domain::FeatureType;

    // 角をまたぐ窓(V1 の「複数の面へ回り込み投影」)。線を面ごとの区間に分けて落とす。
    // どの面へ載るかは core が決める。ここは材料を集めて、出来た区間を文書へ入れるだけ。
    const auto& selection = viewport_->Selection();
    const auto inputs = kachakacha::v2::app::SelectedCurves(selection, session_->Scene());
    std::vector<kachakacha::v2::base::EntityId> surfaceIds;
    std::vector<kachakacha::v2::fabrication::SurfacePatchSamples> samples;
    for (const auto& id : selection.entityIds) {
        const auto* entity = session_->GetDocument().FindEntity(id);
        if (entity == nullptr || entity->kind != EntityKind::GuideSurface) {
            continue;
        }
        const auto found = guideSamples_.find(id.ToString());
        if (found == guideSamples_.end()) {
            SetStatus(QStringLiteral("回り込み投影: 選んだ面の形がまだありません。"));
            return;
        }
        surfaceIds.push_back(id);
        samples.push_back(found->second);
    }
    if (inputs.empty()) {
        SetStatus(QStringLiteral("回り込み投影: 落とす線も一緒に選んでください。"));
        return;
    }
    const auto& tolerance = session_->GetDocument().Snapshot().settings.tolerance;
    const auto runs = kachakacha::v2::fabrication::WrapProjectOntoSurfaces(samples, inputs,
        viewport_->WorkPlane().normal, tolerance.interactiveJoinMm);
    if (!runs.HasValue()) {
        ReportDiagnostics(runs.Diagnostics());
        return;
    }
    // 区間はひとまとまりで入れる。元に戻すのは一度で済む。元の線は残す。
    session_->GetDocument().BeginCompound("回り込み投影");
    int made = 0;
    for (const auto& run : runs.Value()) {
        const auto* surface = session_->GetDocument().FindEntity(surfaceIds[run.surfaceIndex]);
        const std::string label = "回り込み投影"
            + (surface != nullptr ? "(" + surface->displayName + ")" : std::string());
        Feature feature;
        feature.id = ids_->NextTyped<kachakacha::v2::base::IdKind::Feature>();
        feature.type = FeatureType::ProjectWire;
        feature.displayName = label;
        feature.inputEntityIds = selection.entityIds;
        kachakacha::v2::domain::CreateWireDefinition wire;
        wire.segments = run.curves;
        for (std::size_t index = 0; index < wire.segments.size(); ++index) {
            wire.segmentIds.push_back(ids_->NextTyped<kachakacha::v2::base::IdKind::Segment>());
        }
        feature.definition = std::move(wire);
        Entity entity;
        entity.id = ids_->NextTyped<kachakacha::v2::base::IdKind::Entity>();
        entity.kind = EntityKind::Wire;
        entity.displayName = label;
        entity.createdBy = feature.id;
        feature.outputs.push_back(FeatureOutput{"wire", entity.id, EntityKind::Wire});
        const auto added = session_->GetDocument().Run(
            AddFeatureCommand(feature, {entity}, label));
        if (added.committed) {
            ++made;
        } else {
            ReportDiagnostics(added.diagnostics);
        }
    }
    session_->GetDocument().EndCompound();
    AdoptCurrentDocument();
    SetStatus(QStringLiteral("回り込み投影: %1 枚の面へ %2 区間を落としました。元の線は残しています。")
            .arg(static_cast<int>(samples.size()))
            .arg(made));
}

void V2MainWindow::ProjectSelectedWiresOntoSurface()
{
    using kachakacha::v2::document::AddFeatureCommand;
    using kachakacha::v2::domain::Entity;
    using kachakacha::v2::domain::EntityKind;
    using kachakacha::v2::domain::Feature;
    using kachakacha::v2::domain::FeatureOutput;
    using kachakacha::v2::domain::FeatureType;

    // 曲がった面に窓を開けるための道。平らに描いた線を、作業平面の向きに沿って
    // 形状ガイドの面へ落とす。落ちた線は折れ線で、元の線は残す。
    const auto& selection = viewport_->Selection();
    const auto inputs = kachakacha::v2::app::SelectedCurves(selection, session_->Scene());
    kachakacha::v2::base::EntityId surfaceId;
    for (const auto& id : selection.entityIds) {
        const auto* entity = session_->GetDocument().FindEntity(id);
        if (entity != nullptr && entity->kind == EntityKind::GuideSurface) {
            surfaceId = id;
        }
    }
    // 面の形があれば、核で厳密に落とす(面の上の曲線。折れ線にしない)。
    if (!inputs.empty() && !surfaceId.IsNil() && surfaceEdit_ != nullptr
        && surfaceEdit_->ProjectSelectionExactly(surfaceId)) {
        return;
    }
    const auto samples = guideSamples_.find(surfaceId.ToString());
    if (inputs.empty() || surfaceId.IsNil() || samples == guideSamples_.end()) {
        SetStatus(QStringLiteral(
            "曲面へ投影: 線を1つ以上と、落とす先の形状ガイドの面を1つ選んでください。"));
        return;
    }
    const auto& tolerance = session_->GetDocument().Snapshot().settings.tolerance;
    const auto projected = kachakacha::v2::fabrication::ProjectCurvesOntoSampledSurface(
        samples->second, inputs, viewport_->WorkPlane().normal, tolerance.interactiveJoinMm);
    if (!projected.HasValue()) {
        ReportDiagnostics(projected.Diagnostics());
        return;
    }

    Feature feature;
    feature.id = ids_->NextTyped<kachakacha::v2::base::IdKind::Feature>();
    feature.type = FeatureType::ProjectWire;
    feature.displayName = "曲面へ投影";
    feature.inputEntityIds = selection.entityIds;
    kachakacha::v2::domain::CreateWireDefinition wire;
    wire.segments = projected.Value();
    for (std::size_t index = 0; index < wire.segments.size(); ++index) {
        wire.segmentIds.push_back(ids_->NextTyped<kachakacha::v2::base::IdKind::Segment>());
    }
    feature.definition = std::move(wire);

    Entity entity;
    entity.id = ids_->NextTyped<kachakacha::v2::base::IdKind::Entity>();
    entity.kind = EntityKind::Wire;
    entity.displayName = "曲面へ投影";
    entity.createdBy = feature.id;
    feature.outputs.push_back(FeatureOutput{"wire", entity.id, EntityKind::Wire});

    const auto added = session_->GetDocument().Run(
        AddFeatureCommand(feature, {entity}, "曲面へ投影"));
    if (!added.committed) {
        ReportDiagnostics(added.diagnostics);
        return;
    }
    AdoptCurrentDocument();
    SetStatus(QStringLiteral("曲面へ投影: %1本を面へ落とし、%2本の折れ線にしました。"
                             "元の線は残しています。")
            .arg(static_cast<int>(inputs.size()))
            .arg(static_cast<int>(projected.Value().size())));
}

void V2MainWindow::RunWireEditCommand(std::string_view id)
{
    using kachakacha::v2::document::AddFeatureCommand;
    using kachakacha::v2::document::RemoveFeatureCommand;
    using kachakacha::v2::document::RemovePolicy;
    using kachakacha::v2::domain::Entity;
    using kachakacha::v2::domain::EntityKind;
    using kachakacha::v2::domain::Feature;
    using kachakacha::v2::domain::FeatureOutput;
    using kachakacha::v2::domain::FeatureType;
    using kachakacha::v2::domain::TransformWireDefinition;

    if (id == "wire.project") {
        ProjectSelectedWires();
        return;
    }
    if (id == "wire.wrap_project") {
        WrapProjectSelectedWires();
        return;
    }
    if (id == "wire.project_surface") {
        ProjectSelectedWiresOntoSurface();
        return;
    }
    if (id == "wire.trim") {
        return;   // 道具だけ(EnterToolFor)。線の上に置いて押す(V2HoverEditTool)
    }
    if (id == "wire.extend") {
        if (BeginSelectedWireExtension()) return;
        SelectTool(kachakacha::v2::modeling::DrawingTool::Extend);
        SetStatus(QStringLiteral("延長: 伸ばしたい線の端の近くに置くと伸びる先が見えます。押すと伸びます。Esc でやめます。"));
        return;
    }
    const auto& selected = viewport_->Selection();
    if (id == "wire.split" && (kachakacha::v2::app::SelectionItemCount(selected) < 2
            || kachakacha::v2::app::SelectedCurves(selected, session_->Scene()).size() < 2)) {
        SelectTool(kachakacha::v2::modeling::DrawingTool::Split);
        SetStatus(QStringLiteral("分割: 線の上に置くと分かれる点が見えます。押すとそこで 2 本になります。Esc でやめます。"));
        return;
    }
    if (id == "wire.intersection_points") {
        MakeIntersectionPoints();
        return;
    }
    if (id == "wire.center_points" || id == "wire.key_points") {
        MakePointsFromCurves(id == "wire.center_points");
        return;
    }
    if (id == "wire.set_datum" || id == "wire.clear_datum") {
        SetSelectedDatum(id == "wire.set_datum");
        return;
    }
    const WireEditBinding* binding = FindWireEdit(id);
    if (binding == nullptr) {
        return;
    }
    const auto& selection = viewport_->Selection();
    if (binding->method == WireTransformMethod::Join) return RunWireJoin(selection, QString::fromUtf8(binding->labelJa));
    const auto inputs = kachakacha::v2::app::SelectedCurves(selection, session_->Scene());
    if (inputs.empty()) {
        SetStatus(QStringLiteral("%1: 先に線を選んでください。")
                .arg(QString::fromUtf8(binding->labelJa)));
        return;
    }
    TransformWireDefinition definition;
    definition.method = binding->method;
    if (binding->needsSize) {
        // 面取り・丸めは「面取り量」、オフセットは「オフセット距離」。どちらも数の棚。
        const double size = binding->method == WireTransformMethod::Offset
            ? kachakacha::v2::app::ParameterValueOf(parameterDock_->Values(),
                  kachakacha::v2::app::ParameterId::OffsetDistanceMm)
            : CornerSizeMm();
        definition.scalarArgument.value = size;
        definition.scalarArgument.expression = std::to_string(size);
        definition.scalarArgument.kind = kachakacha::v2::geometry::QuantityKind::Length;
    }
    if (binding->method == WireTransformMethod::Offset) {
        const auto plane=V2OffsetTool::PlaneFor(*this,inputs);
        if(!plane.HasValue()){ReportDiagnostics(plane.Diagnostics());return;}
        definition.vectorArgument = plane.Value().normal;
    }
    if (binding->method == WireTransformMethod::Chamfer
        || binding->method == WireTransformMethod::Fillet) {
        // 面取りの棚の欄(B の切戻し・残す側)。**下見と同じ定義**(V2CornerPreview.cpp)。
        definition = CornerDefinitionFromDock();
        definition.method = binding->method;
    }
    if (binding->method == WireTransformMethod::CornerChamfer
        || binding->method == WireTransformMethod::CornerFillet) {
        const V2CornerChoice choice = cornerDock_->Choice();
        definition.cornerIndex = choice.onlyVertex ? choice.vertexIndex : -1;
    }
    RunWireTransform(definition, QString::fromUtf8(binding->labelJa),
        binding->consumesFirstOnly, binding->consumesInputs, binding->perWire);
}

void V2MainWindow::RefreshCornerDock()
{
    RefreshSelectionRoleInputs(*this);
    if (cornerDock_ == nullptr || viewport_ == nullptr || parameterDock_ == nullptr) {
        return;
    }
    // 量は数の棚が正。直線 A / B は選んだ順の 1 本目と 2 本目。
    cornerDock_->SetSizeMm(CornerSizeMm());
    QString names[2];
    int found = 0;
    const auto& selection = viewport_->Selection();
    const auto pairIds=V2LogicalCurveSelectionOwners(*viewport_,*session_,selection);
    for (const auto& id : pairIds) {
        const auto* entity = session_->GetDocument().FindEntity(id);
        if (entity == nullptr || entity->kind != kachakacha::v2::domain::EntityKind::Wire) {
            continue;
        }
        if (found < 2) {
            names[found] = QString::fromStdString(entity->displayName);
        }
        ++found;
    }
    const auto count=pairIds.size();
    if(count>2)names[1]=QStringLiteral("合計 %1 辺を一括加工").arg(count);
    cornerDock_->SetPairText(names[0], names[1]);
    // 相手がそろっていれば下見。道具を持っていなければ片づける。
    RefreshCornerPreview();
}

void V2MainWindow::MakeIntersectionPoints()
{
    using kachakacha::v2::document::AddFeatureCommand;
    using kachakacha::v2::domain::CreatePointDefinition;
    using kachakacha::v2::domain::Entity;
    using kachakacha::v2::domain::EntityKind;
    using kachakacha::v2::domain::Feature;
    using kachakacha::v2::domain::FeatureOutput;
    using kachakacha::v2::domain::FeatureType;

    // 交点は core が求める。無ければ理由(UI-X001)を出して、何も作らない。
    const auto& selection = viewport_->Selection();
    const auto inputs = kachakacha::v2::app::SelectedCurves(selection, session_->Scene());
    const auto points = kachakacha::v2::app::IntersectionPointsOf(inputs,
        session_->GetDocument().Snapshot().settings.tolerance.modelLinearMm);
    if (!points.HasValue()) {
        ReportDiagnostics(points.Diagnostics());
        return;
    }
    // 点はひとまとまりで入れる。元に戻すのは一度で済む。線は変えない。
    session_->GetDocument().BeginCompound("交点に点");
    int made = 0;
    for (std::size_t index = 0; index < points.Value().size(); ++index) {
        const auto& point = points.Value()[index];
        Feature feature;
        feature.id = ids_->NextTyped<kachakacha::v2::base::IdKind::Feature>();
        feature.type = FeatureType::CreatePoint;
        feature.displayName = "交点" + std::to_string(index + 1);
        feature.inputEntityIds = selection.entityIds;
        CreatePointDefinition definition;
        definition.positionMm = point;
        definition.xExpression = {"", point.x, kachakacha::v2::geometry::QuantityKind::Length};
        definition.yExpression = {"", point.y, kachakacha::v2::geometry::QuantityKind::Length};
        definition.zExpression = {"", point.z, kachakacha::v2::geometry::QuantityKind::Length};
        feature.definition = std::move(definition);
        Entity entity;
        entity.id = ids_->NextTyped<kachakacha::v2::base::IdKind::Entity>();
        entity.kind = EntityKind::Point;
        entity.displayName = feature.displayName;
        entity.createdBy = feature.id;
        feature.outputs.push_back(FeatureOutput{"point", entity.id, EntityKind::Point});
        const auto added = session_->GetDocument().Run(
            AddFeatureCommand(feature, {entity}, feature.displayName));
        if (added.committed) {
            ++made;
        } else {
            ReportDiagnostics(added.diagnostics);
        }
    }
    session_->GetDocument().EndCompound();
    AdoptCurrentDocument();
    SetStatus(QStringLiteral("交点に点: %1 か所に作図点を作りました。線は変わっていません。")
            .arg(made));
}

void V2MainWindow::MakePointsFromCurves(bool centersOnly)
{
    using kachakacha::v2::app::PointCandidate;
    using kachakacha::v2::app::PointCandidatesOfCurve;
    using kachakacha::v2::app::PointSourceKind;
    using kachakacha::v2::document::AddFeatureCommand;
    using kachakacha::v2::domain::Entity;
    using kachakacha::v2::domain::EntityKind;
    using kachakacha::v2::domain::Feature;
    using kachakacha::v2::domain::FeatureOutput;
    using kachakacha::v2::domain::FeatureType;

    // 候補を挙げるのは core(app/PointSources)。ここは選り分けて文書へ入れるだけ。
    const auto& selection = viewport_->Selection();
    const QString label = centersOnly ? QStringLiteral("中心に点")
                                      : QStringLiteral("端点と中点に点");
    std::vector<PointCandidate> wanted;
    std::size_t undefinedCount = 0;
    if (centersOnly) {
        const auto tolerance = session_->GetDocument().Snapshot().settings.tolerance;
        auto centers = kachakacha::v2::app::SelectedCurveCenterPoints(selection, session_->Scene(), tolerance);
        undefinedCount = centers.undefinedCount;
        wanted = std::move(centers.points);
    } else {
        for (const auto& curve : kachakacha::v2::app::SelectedCurves(selection, session_->Scene())) {
            for (const auto& candidate : PointCandidatesOfCurve(curve, std::nullopt)) {
                if (candidate.kind != PointSourceKind::CurveCenter) wanted.push_back(candidate);
            }
        }
    }
    if (wanted.empty()) {
        SetStatus(undefinedCount ? QStringLiteral("直線や、曲率または接線が定まらない位置には中心を作れません。")
                                 : QStringLiteral("先に線を選んでください。"));
        return;
    }
    // ひとまとまりで入れる。元に戻すのは一度で済む。線は変えない。
    session_->GetDocument().BeginCompound(label.toStdString());
    int made = 0;
    for (const PointCandidate& candidate : wanted) {
        const auto definition = kachakacha::v2::app::MakePointDefinition(candidate);
        if (!definition.HasValue()) {
            ReportDiagnostics(definition.Diagnostics());
            continue;
        }
        Feature feature;
        feature.id = ids_->NextTyped<kachakacha::v2::base::IdKind::Feature>();
        feature.type = FeatureType::CreatePoint;
        // 名前に由来を入れる。「点17」では、あとから何の点か分からない。
        feature.displayName = kachakacha::v2::app::PointDisplayNameJa(candidate, "選んだ線");
        feature.inputEntityIds = selection.entityIds;
        feature.definition = definition.Value();
        Entity entity;
        entity.id = ids_->NextTyped<kachakacha::v2::base::IdKind::Entity>();
        entity.kind = EntityKind::Point;
        entity.displayName = feature.displayName;
        entity.createdBy = feature.id;
        feature.outputs.push_back(FeatureOutput{"point", entity.id, EntityKind::Point});
        const auto added = session_->GetDocument().Run(
            AddFeatureCommand(feature, {entity}, feature.displayName));
        if (added.committed) {
            ++made;
        } else {
            ReportDiagnostics(added.diagnostics);
        }
    }
    session_->GetDocument().EndCompound();
    AdoptCurrentDocument();
    auto status = QStringLiteral("%1で%2か所に作図点を作りました。").arg(label).arg(made);
    if (undefinedCount) status += QStringLiteral("曲率中心を定められない位置が%1か所あります。").arg(undefinedCount);
    SetStatus(status);
}

void V2MainWindow::SetSelectedDatum(bool datum)
{
    // 基準線は印だけ。形も向きも変わらない(V1 と同じ)。
    const auto& selection = viewport_->Selection();
    std::vector<kachakacha::v2::base::EntityId> wires;
    for (const auto& id : selection.entityIds) {
        const auto* entity = session_->GetDocument().FindEntity(id);
        if (entity != nullptr && entity->kind == kachakacha::v2::domain::EntityKind::Wire) {
            wires.push_back(id);
        }
    }
    const auto changed = session_->GetDocument().Run(
        kachakacha::v2::document::SetDatumCommand(wires, datum));
    if (!changed.committed) {
        ReportDiagnostics(changed.diagnostics);
        return;
    }
    AdoptCurrentDocument();
    SetStatus(datum ? QStringLiteral("%1 本を基準線にしました(一点鎖線で出ます)。")
                          .arg(static_cast<int>(wires.size()))
                    : QStringLiteral("%1 本の基準線をやめました。")
                          .arg(static_cast<int>(wires.size())));
}

void V2MainWindow::RunWireTransform(
    const kachakacha::v2::domain::TransformWireDefinition& definition,
    const QString& labelJa, bool consumesFirstOnly, bool consumesInputs, bool perWire)
{
    using kachakacha::v2::document::AddFeatureCommand;
    using namespace kachakacha::v2::domain;

    if (perWire && viewport_->Selection().entityIds.size() > 1) {
        RunWireTransformEach(definition, labelJa, consumesInputs);
        return;
    }
    auto selection = viewport_->Selection();
    const bool wholeWire = definition.method == WireTransformMethod::CornerChamfer
        || definition.method == WireTransformMethod::CornerFillet;
    if (wholeWire || definition.method == WireTransformMethod::Chamfer
        || definition.method == WireTransformMethod::Fillet)
        selection = CornerWireSelection(std::move(selection), session_->GetDocument(), wholeWire);
    auto consumed = EditedWireIds(selection, session_->Scene());
    const auto inputIds = consumed;
    if (consumesFirstOnly && !consumed.empty()) consumed.resize(1);
    if (!consumesInputs) consumed.clear();
    const auto inputs = kachakacha::v2::app::SelectedCurves(selection, session_->Scene());
    if (inputs.empty()) {
        SetStatus(QStringLiteral("%1: 先に線を選んでください。").arg(labelJa));
        return;
    }
    const auto computed=EvaluateWireInputs(*this,definition,inputs,session_->GetDocument().Snapshot().settings.tolerance);
    if (!computed.HasValue()) {
        ReportDiagnostics(computed.Diagnostics());
        return;
    }
    auto segments = computed.Value();
    KeepUneditedSegments(segments, selection, session_->Scene(), consumed, consumesFirstOnly);
    if (definition.method == WireTransformMethod::Split && !consumed.empty()) {
        if (CommitWireSplit(consumed.front(), {std::move(segments)})) {
            SetStatus(QStringLiteral("分割: 1本目を%1本にしました。相手の線は残っています。")
                .arg(static_cast<int>(computed.Value().size())));
        }
        return;
    }

    Feature feature;
    feature.id = ids_->NextTyped<kachakacha::v2::base::IdKind::Feature>();
    feature.type = FeatureType::TransformWire;
    feature.displayName = labelJa.toStdString();
    // Consumed wires are replaced by this complete, baked definition. Retaining
    // an input link prevents their removal and accumulates hidden copies per edit.
    for (const auto id : inputIds)
        if (std::find(consumed.begin(), consumed.end(), id) == consumed.end()) feature.inputEntityIds.push_back(id);
    kachakacha::v2::domain::CreateWireDefinition wire;
    wire.segments = std::move(segments);
    for (std::size_t index = 0; index < wire.segments.size(); ++index) {
        wire.segmentIds.push_back(
            ids_->NextTyped<kachakacha::v2::base::IdKind::Segment>());
    }
    feature.definition = std::move(wire);

    Entity entity;
    entity.id = ids_->NextTyped<kachakacha::v2::base::IdKind::Entity>();
    entity.kind = EntityKind::Wire;
    entity.displayName = labelJa.toStdString();
    const auto* source = inputIds.empty() ? nullptr : session_->GetDocument().FindEntity(inputIds.front());
    if (source) {
        if (consumesInputs) entity.groupId = source->groupId;
        entity.datum = source->datum;
        entity.construction = source->construction;
    }
    entity.createdBy = feature.id;
    feature.outputs.push_back(FeatureOutput{"wire", entity.id, EntityKind::Wire});

    // 足す + 使い切った線を消す をひとまとまりに。1回の取り消しで元の 2 本へ戻る
    // (別々だと面取りの取り消しが 3 回要った: PC 自己試験 HP-CN-01 2026-09-19)。
    kachakacha::v2::document::Document::Transaction transaction(session_->GetDocument(),
        labelJa.toStdString());
    const auto added = session_->GetDocument().Run(
        AddFeatureCommand(feature, {entity}, labelJa.toStdString(),
            consumesInputs ? OutputGroup::PreserveExplicit : OutputGroup::ActiveByDefault));
    if (!added.committed) {
        ReportDiagnostics(added.diagnostics);
        return;   // Transaction が捨てる
    }
    RemoveConsumedWires(consumed);
    if (!transaction.Commit()) {
        SetStatus(labelJa + QStringLiteral(": 途中で失敗したので、何も変えていません。"));
        AdoptCurrentDocument();
        return;
    }
    if (!consumesInputs && definition.method == WireTransformMethod::Offset) {
        V2OffsetTool::AdoptAddedWires(*this, std::span{&entity.id, 1}, [this]{AdoptCurrentDocument();});
    } else AdoptCurrentDocument();
    const int outputCount = static_cast<int>(computed.Value().size());
    if (!consumesInputs) {
        SetStatus(QStringLiteral("%1: %2本の線を写しました。元の線は残っています。").arg(labelJa).arg(outputCount));
    } else if (consumesFirstOnly) {
        SetStatus(QStringLiteral("%1: 1本目を%2本にしました。相手の線は残っています。").arg(labelJa).arg(outputCount));
    } else {
        SetStatus(QStringLiteral("%1: %2本の線から%3本にしました。").arg(labelJa).arg(static_cast<int>(inputs.size())).arg(outputCount));
    }
}

//! 線ごとに別々に直す(オフセット・角の加工)。何本選んでも 1 本ずつ直し、1 回の取り消しで戻る。
//! 1 本でも直せなければ、どれも直さない(半分だけ直したことにしない)。
void V2MainWindow::RunWireTransformEach(
    const kachakacha::v2::domain::TransformWireDefinition& definition, const QString& labelJa,
    bool consumesInputs)
{
    using kachakacha::v2::document::AddFeatureCommand;
    using kachakacha::v2::domain::EntityKind;
    const std::vector<kachakacha::v2::base::EntityId> selected = viewport_->Selection().entityIds;
    auto& document = session_->GetDocument();
    std::vector<kachakacha::v2::base::EntityId> addedWires;
    bool failed = false;
    bool committed = false;
    {
        kachakacha::v2::document::Document::Transaction transaction(document, labelJa.toStdString());
        for (const auto& id : selected) {
            const auto* source = document.FindEntity(id);
            kachakacha::v2::app::SelectionSet one;
            one.entityIds.push_back(id);
            for (const auto& ref : viewport_->Selection().ordered)
                if (ref.entityId == id) one.ordered.push_back(ref);
            if (definition.method == WireTransformMethod::CornerChamfer
                || definition.method == WireTransformMethod::CornerFillet) one.ordered.clear();
            const auto curves = kachakacha::v2::app::SelectedCurves(one, session_->Scene());
            if (source == nullptr || source->kind != EntityKind::Wire || curves.empty()) {
                continue;   // 線でないもの(点など)は直す相手にしない
            }
            const auto computed=EvaluateWireInputs(*this,definition,curves,document.Snapshot().settings.tolerance);
            if (!computed.HasValue()) {
                ReportDiagnostics(computed.Diagnostics());
                SetStatus(labelJa + QStringLiteral(": 「%1」を直せなかったので、どの線も変えていません。")
                        .arg(QString::fromStdString(source->displayName)));
                failed = true;
                break;   // まとめごと捨てる
            }
            kachakacha::v2::domain::Feature feature;
            feature.id = ids_->NextTyped<kachakacha::v2::base::IdKind::Feature>();
            feature.type = kachakacha::v2::domain::FeatureType::TransformWire;
            feature.displayName = labelJa.toStdString();
            if (!consumesInputs) feature.inputEntityIds = one.entityIds;
            kachakacha::v2::domain::CreateWireDefinition wire;
            wire.segments = computed.Value();
            if (consumesInputs) KeepUneditedSegments(wire.segments, one, session_->Scene(), {id}, false);
            for (std::size_t index = 0; index < wire.segments.size(); ++index) {
                wire.segmentIds.push_back(ids_->NextTyped<kachakacha::v2::base::IdKind::Segment>());
            }
            feature.definition = std::move(wire);
            kachakacha::v2::domain::Entity entity;
            entity.id = ids_->NextTyped<kachakacha::v2::base::IdKind::Entity>();
            entity.kind = EntityKind::Wire;
            entity.displayName = source->displayName.empty() ? labelJa.toStdString() : source->displayName;
            entity.construction = source->construction;
            if (consumesInputs) entity.groupId = source->groupId;
            entity.createdBy = feature.id;
            feature.outputs.push_back(
                kachakacha::v2::domain::FeatureOutput{"wire", entity.id, EntityKind::Wire});
            const auto added = document.Run(AddFeatureCommand(feature, {entity}, labelJa.toStdString(),
                consumesInputs ? OutputGroup::PreserveExplicit : OutputGroup::ActiveByDefault));
            if (!added.committed) {
                ReportDiagnostics(added.diagnostics);
                failed = true;
                break;
            }
            if (consumesInputs) {
                RemoveConsumedWires({id});
            }
            addedWires.push_back(entity.id);
        }
        committed = !failed && !addedWires.empty() && transaction.Commit();
    }
    // まとめが捨てられても通っても、いまの文書から画面を作り直す(途中で映した分を残さない)。
    if (committed && !consumesInputs && definition.method == WireTransformMethod::Offset) {
        V2OffsetTool::AdoptAddedWires(*this, addedWires, [this]{AdoptCurrentDocument();});
    } else AdoptCurrentDocument();
    if (!committed) {
        if (!failed) {
            SetStatus(labelJa + QStringLiteral(": 直せる線がありませんでした。何も変えていません。"));
        }
        return;
    }
    const auto made = addedWires.size();
    SetStatus(consumesInputs
            ? QStringLiteral("%1: %2 本の線をそれぞれ直しました(1 回の取り消しで戻ります)。")
                  .arg(labelJa).arg(made)
            : QStringLiteral("%1: %2 本の線をそれぞれ写しました。元の線は残っています。")
                  .arg(labelJa).arg(made));
}

void V2MainWindow::RemoveConsumedWires(
    const std::vector<kachakacha::v2::base::EntityId>& entityIds)
{
    using kachakacha::v2::document::RemoveFeatureCommand;
    using kachakacha::v2::document::RemovePolicy;
    // 使い切った線を消す。作った Feature が下流にいるので、まとめて消す指定にする。
    // 断られたら残す。黙って消さない。
    for (const auto& id : entityIds) {
        const auto* entity = session_->GetDocument().FindEntity(id);
        if (entity == nullptr || entity->kind != kachakacha::v2::domain::EntityKind::Wire) {
            continue;
        }
        const auto* feature = session_->GetDocument().FindFeature(entity->createdBy);
        const auto& dimensions = session_->GetDocument().Snapshot().referenceDimensions;
        const bool dimensionUses = std::any_of(dimensions.begin(),dimensions.end(),[&](const auto& dimension) {
            return std::find(dimension.targets.begin(),dimension.targets.end(),id)!=dimension.targets.end()
                ||std::any_of(dimension.segments.begin(),dimension.segments.end(),[&](const auto& ref){return ref.entityId==id;});
        });
        if (dimensionUses || (feature && feature->outputs.size() > 1)) {
            (void)session_->GetDocument().Run(kachakacha::v2::document::SetVisibilityCommand(
                {id}, kachakacha::v2::domain::Visibility::Hidden));
            continue;
        }
        const auto removed = session_->GetDocument().Run(RemoveFeatureCommand(
            entity->createdBy, RemovePolicy::RefuseIfUsed, "使い切った線を消す"));
        if (!removed.committed) {
            // 下流がいるので消せない。表示だけ消して、形は残す。
            (void)session_->GetDocument().Run(
                kachakacha::v2::document::SetVisibilityCommand({id},
                    kachakacha::v2::domain::Visibility::Hidden));
        }
    }
}

void V2MainWindow::AdoptCurrentDocument(bool refreshEdges)
{
    // 文書が変わったので、場面を作り直して選択を掃除する。
    if(refreshEdges)RefreshPartEdges(); // A full rebuild has already installed these edges and scene.
    viewport_->PruneSelection();
    // 拾っていた物が消えた道具(近似・面を作る)は解く(消したあと・取り消しのあと)。
    EndToolsWhoseInputsVanished();
    RefreshEntityList();
    RefreshExportCounts();
    RefreshCommandVisibility();
    // 核の形を画面へ渡す。渡さないと、押し出しても面を作っても画面に何も出ない。
    RefreshShapeViews();
    // 残した寸法(D-33)。描く位置を持つものだけ、名前と値を 3D に描く。
    std::vector<V2Viewport::KeptDimensionView> dimensions;
    for (const auto& dimension : session_->GetDocument().Snapshot().referenceDimensions) {
        if (dimension.anchors.size() < 2) {
            continue;
        }
        auto anchors=dimension.anchors;
        double measured=dimension.recordedValue;
        if(!dimension.segments.empty()) {
            const auto current=kachakacha::v2::document::EvaluateDimension(session_->GetDocument().Snapshot(),dimension);
            if(current.HasValue()){anchors=current.Value().anchors;measured=current.Value().value;}
        }
        const bool angle = dimension.unit == "rad";
        const double value = angle ? measured * 180.0 / 3.14159265358979323846
                                   : measured;
        dimensions.push_back({anchors,
            QStringLiteral("%1 %2%3")
                .arg(QString::fromStdString(dimension.label + (dimension.driving ? "" : " (参照)") + (dimension.kind=="dim_radius" ? " R" : dimension.kind=="dim_diameter" ? " Ø" : "")))
                .arg(value, 0, 'f', angle ? 1 : 2)
                .arg(angle ? QStringLiteral("°") : QStringLiteral(" mm")), dimension.labelPosition, dimension.id,
            dimension.kind=="dim_horizontal" ? std::optional<kachakacha::v2::geometry::Vector3>{dimension.dimensionU}
            : dimension.kind=="dim_vertical" ? std::optional<kachakacha::v2::geometry::Vector3>{dimension.dimensionV} : std::nullopt});
    }
    viewport_->SetKeptDimensions(std::move(dimensions));
    viewport_->update();
}

bool V2MainWindow::CommitWireSplit(kachakacha::v2::base::EntityId source,
    const std::vector<std::vector<kachakacha::v2::geometry::CurveSegment>>& chains)
{
    constexpr auto label = "分割";
    auto replacement = v2ui::PrepareTrimSourceReplacement(*this, source, chains, false,
        *ids_, [this] { RefreshShapeViews(); }, label);
    if (!replacement.accepted || !replacement.command) {
        SetStatus(replacement.message);
        return false;
    }
    const auto previousProblems = rebuildProblems_;
    v2ui::TrimGenerationTransaction transaction(*session_, label);
    const auto changed = session_->GetDocument().Run(*replacement.command);
    if (!changed.committed) {
        ReportDiagnostics(changed.diagnostics);
        return false;
    }
    if (replacement.rebuildShapes) {
        RefreshPartEdges();
        RebuildKernelShapes();
    }
    if (rebuildProblems_ != previousProblems || !transaction.Commit()) {
        const auto error = rebuildProblems_;
        transaction.Rollback();
        if (replacement.rebuildShapes) RebuildKernelShapes();
        AdoptCurrentDocument(false);
        SetStatus(QStringLiteral("分割を取り消しました。 %1").arg(error));
        return false;
    }
    AdoptCurrentDocument(!replacement.rebuildShapes);
    return true;
}

bool V2MainWindow::BeginSelectedWireExtension()
{
    using namespace kachakacha::v2;
    const auto& document = session_->GetDocument();
    const auto& scene = session_->Scene();
    const auto selection = app::PruneSelection(viewport_->Selection(), document.Snapshot());
    std::vector<modeling::SnapCurve> targets;
    std::vector<geometry::CurveSegment> boundaries;
    for (const auto& ref : selection.ordered) {
        const app::SelectionSet selected{{ref.entityId}, {ref}};
        auto curves = v2ui::SourceWireCurves(document, scene, ref.entityId);
        std::erase_if(curves, [&](const auto& curve) {
            return !app::IsCurveSelected(selected, curve.entityId, curve.segmentId);
        });
        if (curves.empty()) continue;
        if (targets.empty()) {
            const auto* source = document.FindEntity(ref.entityId);
            if (!source || source->kind != domain::EntityKind::Wire) continue;
            targets = std::move(curves);
            continue;
        }
        for (const auto& curve : curves) {
            if (std::none_of(targets.begin(), targets.end(), [&](const auto& target) {
                    return curve.entityId == target.entityId && curve.segmentId == target.segmentId;
                })) boundaries.push_back(curve.segment);
        }
    }
    if (targets.empty() || boundaries.empty()) return false;
    viewport_->BeginPointPick(
        [this, revision = document.Revision(), targets = std::move(targets), boundaries = std::move(boundaries)]
        (const V2Viewport::PickedPoint& picked) {
            if (revision != session_->GetDocument().Revision()) {
                SetStatus(QStringLiteral("文書が変わりました。延長する線を選び直してください。"));
                return;
            }
            const auto distance = [&](const auto& curve) {
                return geometry::MeasurePointToCurve(picked.point, curve.segment).distanceMm;
            };
            const auto candidate = std::min_element(targets.begin(), targets.end(), [&](const auto& a, const auto& b) {
                return distance(a) < distance(b);
            });
            const auto closest = geometry::MeasurePointToCurve(picked.point, candidate->segment);
            const auto result = geometry::ExtendToNearestBoundary(candidate->segment, closest.secondParameter >= .5 ? 1 : 0,
                boundaries, session_->GetDocument().Snapshot().settings.tolerance);
            if (!result.HasValue()) { ReportDiagnostics(result.Diagnostics()); return; }
            ReplaceWireSegment(candidate->entityId, candidate->segmentId, result.Value().extended,
                QStringLiteral("延長"), QStringLiteral("延長: %1 mm 伸びて境界に届きました。").arg(result.Value().addedMm, 0, 'g', 8));
        }, "延長: 延ばしたい端の近くを1回押してください(Esc でやめます)。");
    return true;
}


namespace {

//! 変換の中身を、文書へ入れられる形へ写す。判断は core が済ませてある。
[[nodiscard]] kachakacha::v2::domain::TransformWireDefinition DefinitionFor(
    const kachakacha::v2::modeling::TransformPlan& plan)
{
    using kachakacha::v2::domain::TransformWireDefinition;
    using kachakacha::v2::domain::WireTransformMethod;
    using kachakacha::v2::modeling::TransformKind;

    TransformWireDefinition definition;
    switch (plan.kind) {
    case TransformKind::Move:
        definition.method = WireTransformMethod::Move;
        break;
    case TransformKind::Copy:
        definition.method = WireTransformMethod::Copy;
        break;
    case TransformKind::Mirror:
        definition.method = WireTransformMethod::Mirror;
        break;
    case TransformKind::Rotate:
        definition.method = WireTransformMethod::Rotate;
        break;
    case TransformKind::Scale:
        definition.method = WireTransformMethod::Scale;
        break;
    }
    definition.vectorArgument = plan.vectorArgument;
    definition.pointArgument = plan.pointArgument;
    // スケールは倍率(単位なし)、回転は角度、ほかは長さの欄として持つ。
    const double scalar = plan.kind == TransformKind::Scale ? plan.factor : plan.angleRad;
    definition.scalarArgument.value = scalar;
    definition.scalarArgument.expression = std::to_string(scalar);
    definition.scalarArgument.kind = plan.kind == TransformKind::Rotate
        ? kachakacha::v2::geometry::QuantityKind::Angle
        : plan.kind == TransformKind::Scale ? kachakacha::v2::geometry::QuantityKind::Scalar
                                            : kachakacha::v2::geometry::QuantityKind::Length;
    return definition;
}

using v2ui::ReplaceTransformedWire;

class ReplaceSelectedWires final : public kachakacha::v2::document::DocumentCommand {
public:
    using Commands = std::vector<std::unique_ptr<kachakacha::v2::document::DocumentCommand>>;
    ReplaceSelectedWires(Commands commands, std::string label)
        : commands_(std::move(commands)), label_(std::move(label)) {}

    std::string Label() const override { return label_; }
    std::vector<kachakacha::v2::base::Diagnostic> Apply(kachakacha::v2::document::DocumentSnapshot& snapshot) const override
    {
        std::vector<kachakacha::v2::base::Diagnostic> diagnostics;
        for (const auto& command : commands_) {
            const auto changed = command->Apply(snapshot);
            diagnostics.insert(diagnostics.end(), changed.begin(), changed.end());
            if (std::any_of(changed.begin(), changed.end(), [](const auto& result) { return result.IsError(); })) break;
        }
        return diagnostics;
    }

private:
    Commands commands_;
    std::string label_;
};

std::vector<kachakacha::v2::app::ShapeRebuildStep> ShapesFollowingWireEdit(
    const kachakacha::v2::document::Document& document,
    const std::vector<kachakacha::v2::base::EntityId>& selected)
{
    using namespace kachakacha::v2;
    std::vector<base::FeatureId> dependents;
    for (const auto id : selected) {
        const auto* entity = document.FindEntity(id);
        if (!entity || entity->kind != domain::EntityKind::Wire) continue;
        const auto uses = document.DownstreamFeatures(id);
        dependents.insert(dependents.end(), uses.begin(), uses.end());
    }
    if (dependents.empty()) return {};
    auto steps = app::PlanShapeRebuild(document.Snapshot());
    std::erase_if(steps, [&](const auto& step) {
        return std::find(dependents.begin(), dependents.end(), step.featureId) == dependents.end();
    });
    return steps;
}

QString TransformSelectionError(const kachakacha::v2::document::Document& document,
    const kachakacha::v2::app::SelectionSet& selection, kachakacha::v2::modeling::TransformKind kind,
    const std::vector<kachakacha::v2::app::ShapeRebuildStep>& steps)
{
    using namespace kachakacha::v2;
    const auto& selected = selection.entityIds;
    if (selected.empty()) return QStringLiteral("先に作図点・線・部品を選んでください。");
    if (kind == modeling::TransformKind::Scale
        && app::SelectedCountOfKind(selection, document.Snapshot(), domain::EntityKind::Part) > 0)
        return QStringLiteral("作図点か線を選んでください。部品はスケールできません。");
    if (std::any_of(steps.begin(), steps.end(), [&](const auto& step) {
        return std::find(selected.begin(), selected.end(), step.outputEntityId) != selected.end();
    })) return QStringLiteral("輪郭とそれを使う部品が選ばれています。輪郭だけを選ぶと部品も追従します。");
    return {};
}

using PartReplacements = std::unordered_map<kachakacha::v2::base::EntityId, kachakacha::v2::base::EntityId>;

struct TransformedParts {
    using Id = kachakacha::v2::base::EntityId;
    std::vector<Id> consumed;
    PartReplacements replacements;

    void Replace(Id source, Id output)
    {
        consumed.push_back(source);
        replacements.emplace(source, output);
    }
};

// 部品の変換は部品全体に作用する。元部品の一時的な面番号や辺は新しい形に渡さない。
void SelectTransformedParts(V2Viewport& viewport, const PartReplacements& replacements)
{
    using namespace kachakacha::v2;
    if (replacements.empty()) return;
    app::SelectionSet next;
    std::unordered_set<base::EntityId> seen;
    // AdoptCurrentDocument の選択整理後なので、線・点の部分選択と順序をそのまま保てる。
    for (const auto& ref : viewport.Selection().ordered) {
        const auto found = replacements.find(ref.entityId);
        if (found == replacements.end()) {
            if (seen.insert(ref.entityId).second) next.entityIds.push_back(ref.entityId);
            next.ordered.push_back(ref);
        } else if (seen.insert(found->second).second) {
            next.entityIds.push_back(found->second);
            app::SelectionRef part;
            part.entityId = found->second;
            next.ordered.push_back(part);
        }
    }
    viewport.SetSelection(std::move(next));
}

QString TransformResult(const kachakacha::v2::modeling::TransformPlan& plan, const QString& label,
    int points, int wires, int parts)
{
    QStringList counts;
    if (points) counts.push_back(QStringLiteral("作図点 %1 個").arg(points));
    if (wires) counts.push_back(QStringLiteral("線 %1 本").arg(wires));
    if (parts) counts.push_back(QStringLiteral("部品 %1 個").arg(parts));
    const QString what = counts.join(QStringLiteral("、"));
    if (plan.keepsSource) return QStringLiteral("%1: %2を写しました。元は残っています。").arg(label, what);
    if (plan.kind == kachakacha::v2::modeling::TransformKind::Scale)
        return QStringLiteral("%1: %2の大きさを変えました。").arg(label, what);
    return parts == 0 ? QStringLiteral("%1: %2を動かしました。").arg(label, what)
        : QStringLiteral("%1: %2を動かしました(元の部品は隠してあります)。").arg(label, what);
}

} // namespace

bool V2MainWindow::TransformOneWire(
    const kachakacha::v2::domain::TransformWireDefinition& definition,
    kachakacha::v2::base::EntityId entityId, const QString& labelJa, bool replacesSource,
    const kachakacha::v2::app::SelectionSet& selection, ReplaceSelectedWires::Commands* pending)
{
    using kachakacha::v2::document::AddFeatureCommand;
    using kachakacha::v2::domain::Entity;
    using kachakacha::v2::domain::EntityKind;
    using kachakacha::v2::domain::Feature;
    using kachakacha::v2::domain::FeatureOutput;
    using kachakacha::v2::domain::FeatureType;

    using namespace kachakacha::v2;
    auto& document = session_->GetDocument();
    const auto* source = document.FindEntity(entityId);
    const auto* owner = source ? document.FindFeature(source->createdBy) : nullptr;
    if (!source || source->kind != EntityKind::Wire || !owner || !owner->enabled) {
        SetStatus(QStringLiteral("%1: 選んだワイヤーの作り方が見つかりません。").arg(labelJa));
        return false;
    }
    const auto curves = v2ui::SourceWireCurves(document, session_->Scene(), entityId);
    app::SelectionSet wireSelection;
    for (const auto& ref : selection.ordered) if (ref.entityId == entityId) wireSelection.ordered.push_back(ref);
    if (!wireSelection.ordered.empty() || (selection.ordered.empty()
        && std::find(selection.entityIds.begin(), selection.entityIds.end(), entityId) != selection.entityIds.end()))
        wireSelection.entityIds.push_back(entityId);
    std::vector<std::size_t> indices;
    std::vector<geometry::CurveSegment> inputs;
    for (std::size_t index = 0; index < curves.size(); ++index) {
        if (!app::IsCurveSelected(wireSelection, entityId, curves[index].segmentId)) continue;
        indices.push_back(index);
        inputs.push_back(curves[index].segment);
    }
    if (inputs.empty()) {
        SetStatus(QStringLiteral("%1: 選んだワイヤーの区間が見つかりません。").arg(labelJa));
        return false;
    }
    const auto& tolerance = document.Snapshot().settings.tolerance;
    const auto computed = v2ui::EvaluateWireEdit(definition,inputs,tolerance);
    if (!computed.HasValue()) {
        ReportDiagnostics(computed.Diagnostics());
        return false;
    }
    if (computed.Value().size() != inputs.size()) {
        SetStatus(QStringLiteral("%1: 変換した区間を元のワイヤーと対応付けられません。").arg(labelJa));
        return false;
    }
    domain::CreateWireDefinition wire;
    wire.construction = source->construction;
    if (replacesSource) {
        for (const auto& curve : curves) {
            if (curve.segmentId.IsNil()) {
                SetStatus(QStringLiteral("%1: 区間の参照を保ったまま変換できません。").arg(labelJa));
                return false;
            }
            wire.segments.push_back(curve.segment);
            wire.segmentIds.push_back(curve.segmentId);
        }
        for (std::size_t index = 0; index < indices.size(); ++index)
            wire.segments[indices[index]] = computed.Value()[index];
        auto command = std::make_unique<ReplaceTransformedWire>(entityId, std::move(wire), labelJa.toStdString());
        if (pending) {
            pending->push_back(std::move(command));
            return true;
        }
        const auto changed = document.Run(*command);
        if (!changed.committed) ReportDiagnostics(changed.diagnostics);
        return changed.committed;
    }
    Feature feature;
    feature.id = ids_->NextTyped<kachakacha::v2::base::IdKind::Feature>();
    feature.type = FeatureType::TransformWire;
    feature.displayName = labelJa.toStdString();
    wire.segments = computed.Value();
    for (std::size_t index = 0; index < wire.segments.size(); ++index) {
        wire.segmentIds.push_back(
            ids_->NextTyped<kachakacha::v2::base::IdKind::Segment>());
    }
    feature.definition = std::move(wire);

    Entity entity;
    entity.id = ids_->NextTyped<kachakacha::v2::base::IdKind::Entity>();
    entity.kind = EntityKind::Wire;
    entity.displayName = source->displayName.empty() ? labelJa.toStdString() : source->displayName;
    entity.construction = source->construction;
    entity.datum = source->datum;
    entity.createdBy = feature.id;
    feature.outputs.push_back(FeatureOutput{"wire", entity.id, EntityKind::Wire});

    const auto added = session_->GetDocument().Run(
        AddFeatureCommand(feature, {entity}, labelJa.toStdString(),
            OutputGroup::ActiveByDefault));
    if (!added.committed) {
        ReportDiagnostics(added.diagnostics);
        return false;
    }
    return true;
}

void V2MainWindow::ApplyTransformPlan(
    const kachakacha::v2::modeling::TransformPlan& plan)
{
    using namespace kachakacha::v2;
    const auto selection = viewport_->Selection();
    const auto& selected = selection.entityIds;
    auto& document = session_->GetDocument();
    const QString label = QString::fromStdString(plan.summaryJa);
    const auto affectedShapes = plan.keepsSource ? std::vector<app::ShapeRebuildStep>{}
        : ShapesFollowingWireEdit(document, selected);
    const auto selectionError = TransformSelectionError(document, selection, plan.kind, affectedShapes);
    if (!selectionError.isEmpty()) { SetStatus(label + QStringLiteral(": ") + selectionError); return; }
    const auto definition = DefinitionFor(plan);
    int wires = 0;
    int parts = 0;
    int points = 0;
    TransformedParts transformed;
    ReplaceSelectedWires::Commands pending;
    const auto previousProblems = rebuildProblems_;
    // 複数対象とその参照先を一度に確認し、どれかが失敗すれば文書を戻す。
    auto transaction = std::make_unique<document::Document::Transaction>(document,plan.summaryJa);
    bool rebuilt = false;
    const auto rollback = [&] {
        transaction.reset();
        if (parts || rebuilt) {
            RefreshPartEdges();
            RebuildKernelShapes();
        }
        AdoptCurrentDocument();
    };
    for (const auto& entityId : selected) {
        const auto* entity = document.FindEntity(entityId);
        if (!entity) continue;
        if (entity->kind == domain::EntityKind::Point) {
            const auto changed = v2ui::TransformDrawingPoint(document, *ids_,
                entityId, definition, plan.keepsSource, plan.summaryJa);
            if (!changed.committed) {
                rollback();
                ReportDiagnostics(changed.diagnostics);
                return;
            }
            ++points;
        } else if (entity->kind == domain::EntityKind::Part) {
            SetStatus(QStringLiteral("%1: 選んだ部品を変換できません。").arg(label));
            const auto output = TransformOnePart(definition, entityId, label, !plan.keepsSource);
            if (!output) {
                const auto problem = StatusText();
                rollback();
                SetStatus(problem);
                return;
            }
            ++parts;
            if (!plan.keepsSource) transformed.Replace(entityId, *output);
        } else if (TransformOneWire(definition, entityId, label, !plan.keepsSource, selection, &pending)) {
            ++wires;
        } else {
            const auto problem = StatusText();
            rollback();
            SetStatus(problem);
            return;
        }
    }
    if (points + wires + parts == 0) {
        SetStatus(QStringLiteral("%1: 動かせる作図点・線・部品がありませんでした。").arg(label));
        return;
    }
    if (!pending.empty()) {
        const auto applied = document.Run(ReplaceSelectedWires(std::move(pending), plan.summaryJa));
        if (!applied.committed) {
            rollback();
            ReportDiagnostics(applied.diagnostics);
            return;
        }
    }
    if (!HideConsumedParts(transformed.consumed)) {
        rollback();
        SetStatus(label + QStringLiteral(": 途中で失敗したので、何も変えていません。"));
        return;
    }
    if (!affectedShapes.empty()) {
        RefreshPartEdges();
        RebuildKernelShapes();
        rebuilt = true;
        if (rebuildProblems_ != previousProblems) {
            const auto problem = rebuildProblems_;
            rollback();
            SetStatus(QStringLiteral("%1: 参照先を作り直せないため、変更を取り消しました。%2").arg(label,problem));
            return;
        }
    }
    if (!transaction->Commit()) {
        rollback();
        SetStatus(label + QStringLiteral(": 途中で失敗したので、何も変えていません。"));
        return;
    }
    AdoptCurrentDocument(!rebuilt);
    SelectTransformedParts(*viewport_, transformed.replacements);
    SetStatus(TransformResult(plan, label, points, wires, parts));
}

void V2MainWindow::ReplaceWireSegment(kachakacha::v2::base::EntityId entityId,
    kachakacha::v2::base::SegmentId segmentId,
    const kachakacha::v2::geometry::CurveSegment& replacement, QString label, QString success)
{
    using namespace kachakacha::v2;
    auto& document = session_->GetDocument();
    const auto* source = document.FindEntity(entityId);
    const auto* owner = source ? document.FindFeature(source->createdBy) : nullptr;
    const auto* original = owner ? std::get_if<domain::CreateWireDefinition>(&owner->definition) : nullptr;
    if (!source || source->kind != domain::EntityKind::Wire || !owner || !owner->enabled) {
        SetStatus(QStringLiteral("%1: 編集する線が見つかりませんでした。").arg(label));
        return;
    }
    domain::CreateWireDefinition wire;
    if (original) wire = *original;
    else {
        wire.construction = source->construction;
        for (const auto& curve : v2ui::SourceWireCurves(document, session_->Scene(), entityId)) {
            wire.segments.push_back(curve.segment);
            wire.segmentIds.push_back(curve.segmentId);
        }
    }
    const auto segment = std::find(wire.segmentIds.begin(), wire.segmentIds.end(), segmentId);
    if (segment == wire.segmentIds.end()) {
        SetStatus(QStringLiteral("%1: 編集する区間が見つかりませんでした。").arg(label));
        return;
    }
    wire.segments[static_cast<std::size_t>(segment - wire.segmentIds.begin())] = replacement;
    const bool rebuild = !ShapesFollowingWireEdit(document, {entityId}).empty();
    const auto previousProblems = rebuildProblems_;
    auto transaction = std::make_unique<document::Document::Transaction>(document, label.toStdString());
    const auto changed = document.Run(ReplaceTransformedWire(entityId, std::move(wire), label.toStdString()));
    if (!changed.committed) {
        ReportDiagnostics(changed.diagnostics);
        return;
    }
    if (rebuild) {
        RefreshPartEdges();
        RebuildKernelShapes();
    }
    if (rebuildProblems_ != previousProblems || !transaction->Commit()) {
        const auto problem = rebuildProblems_;
        transaction.reset();
        RebuildKernelShapes();
        AdoptCurrentDocument(false);
        SetStatus(QStringLiteral("%1: 参照先を作り直せないため、変更を取り消しました。%2").arg(label, problem));
        return;
    }
    AdoptCurrentDocument(!rebuild);
    SetStatus(success);
}

void V2MainWindow::ApplyToolSettings(const kachakacha::v2::modeling::ToolSettings& settings)
{
    // 円弧の作り方・補助線・指定点を残す。作業平面の向きは置くときに場面から渡される。
    // 作り方を変えると最初から。同じ2点円弧の向き・半径の変更は始点を保つ。
    session_->SetToolSettings(settings);
    viewport_->OnToolChanged();
    RefreshGuide();
    viewport_->update();
}

void V2MainWindow::CreateWireFromDock()
{
    if (drawingDock_ == nullptr) {
        return;
    }
    // 欄の値を core へ。作れるかは core が決め、理由はそのまま棚と帯へ出す。
    const auto request = drawingDock_->DirectWire();
    const auto& tolerance = session_->GetDocument().Snapshot().settings.tolerance;
    const auto made = kachakacha::v2::app::BuildDirectWire(request, viewport_->WorkPlane(), tolerance);
    if (!made.HasValue()) {
        ReportDiagnostics(made.Diagnostics());
        drawingDock_->ShowMessage(QString::fromStdString(
            made.FirstSummaryJa() + " " + made.FirstDetailsJa()));
        return;
    }
    if (session_->DrawingPlaneOnly()) {
        for (const auto& curve : made.Value()) {
            if (!kachakacha::v2::app::CurveLiesOnPlane(curve, viewport_->WorkPlane(),
                    tolerance.modelLinearMm)) {
                const QString reason = QStringLiteral("作図面の外の座標です。作図面上の座標を指定するか、上部の「3D作図」へ切り替えてください。");
                drawingDock_->ShowMessage(reason);
                SetStatus(reason);
                return;
            }
        }
    }
    QString name = drawingDock_->DirectWireName();
    if (name.isEmpty()) name = request.kind == kachakacha::v2::app::DirectWireKind::PlanarRectangle
        ? QStringLiteral("矩形") : QStringLiteral("数値の線");
    const auto added = session_->AddWire(made.Value(), request.construction, name.toStdString());
    if (!added.committed) {
        ReportDiagnostics(added.diagnostics);
        return;
    }
    AdoptCurrentDocument();
    drawingDock_->ShowMessage(QString());
    SetStatus(QStringLiteral("%1: %2 を作りました。")
            .arg(QString::fromUtf8(std::string(
                kachakacha::v2::app::DirectWireKindNameJa(request.kind)).c_str()),
                name));
}
