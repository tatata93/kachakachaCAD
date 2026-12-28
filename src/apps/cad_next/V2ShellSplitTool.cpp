#include "V2Calculation.h"
//! 「シェル・分割」の道具。V2ShellSplitTool.h の頭の注記を見よ。

#include "V2ShellSplitTool.h"
#include "V2GeneratedBoundaryOutput.h"
#include "V2GeneratedBoundaryLinks.h"

#include "V2MainWindow.h"
#include "V2Viewport.h"
#include "V2SolidOutputPreview.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctGuideSurface.h"

#include "kachakacha/app/Selection.h"
#include "kachakacha/app/ToolRoleLabels.h"
#include "kachakacha/document/Commands.h"
#include "kachakacha/kernel/OcctFaceQuery.h"
#include "kachakacha/kernel/OcctShellSplit.h"
#include "kachakacha/kernel/OcctTessellate.h"
#include "kachakacha/modeling/ToolController.h"

#include <QKeyEvent>
#include <QScopedValueRollback>
#include <QString>

#include <cstdio>
#include <string>
#include <utility>
#include <variant>
#include <vector>

using kachakacha::v2::base::EntityId;
using kachakacha::v2::domain::EntityKind;
using kachakacha::v2::domain::ShellSplitDefinition;
using kachakacha::v2::geometry::Vector3;

namespace {

[[nodiscard]] QString Text(const std::string& text)
{
    return QString::fromUtf8(text.c_str());
}

[[nodiscard]] std::string LabelOf(int method)
{
    return std::string(kachakacha::v2::app::ShellSplitMethodNameJa(method));
}

[[nodiscard]] std::string Triple(const Vector3& value, const char* format)
{
    char buffer[128];
    std::snprintf(buffer, sizeof(buffer), format, value.x, value.y, value.z);
    return buffer;
}

//! 作れなかった理由(一文と、あれば詳しい話)。
template <class R>
[[nodiscard]] std::string RefusalOf(const R& made)
{
    std::string text = made.FirstSummaryJa();
    const auto first = made.FirstDiagnostic();
    if (!first.detailsJa.empty()) {
        text += "(" + first.detailsJa + ")";
    }
    return text;
}

} // namespace

V2ShellSplitTool::V2ShellSplitTool(V2MainWindow& window)
    : window_(window)
{
    dock_ = new V2ShellSplitDock(&window);
    dock_->armRole = [this](bool faces) {
        pickingFaces_ = faces; dock_->ShowActiveRole(faces);
        window_.SetStatus(faces ? QStringLiteral("選択した部品の抜く面を追加します。他の部品は対象になりません。")
                               : QStringLiteral("部品を選択中。別の部品に替えると抜く面も選び直します。"));
    };
    dock_->removeFace = [this](int i) {
        if (i<0 || i>=static_cast<int>(input_.faces.size())) return;
        input_.faces.erase(input_.faces.begin()+i); Refresh();
    };
    dock_->SetOutputHandler([this] {
        if(built_ && input_.method==0)ShowSolidOutputPreview(*window_.viewport_,builtMesh_,dock_->OutputMode());
        RefreshDock();
    });
    dock_->SetMethodHandler([this](int method) {
        input_ = kachakacha::v2::app::WithShellSplitMethod(input_, method);
        Refresh();
    });
    dock_->SetValueHandlers(
        [this](double value) {
            input_.thicknessMm = value;
            Refresh();
        },
        [this](double value) {
            input_.splitOffsetMm = value;
            Refresh();
        });
    dock_->SetClearHandlers(
        [this] {
            input_ = kachakacha::v2::app::WithoutShellSplitPart(input_);
            MirrorToSelection();
            Refresh();
        },
        [this] {
            input_ = kachakacha::v2::app::WithoutShellSplitFaces(input_);
            Refresh();
        });
    dock_->SetActionHandlers([this] { Confirm(); },
        [this] {
            const std::string label = LabelOf(input_.method);
            End(true);
            window_.SetStatus(Text(label + ": やめました。何も作っていません。"));
        });
}

V2ShellSplitTool::~V2ShellSplitTool()
{
    if (built_) kachakacha::v2::kernel::ReleaseShape(*built_);
    if (builtOther_) kachakacha::v2::kernel::ReleaseShape(*builtOther_);
}

bool V2ShellSplitTool::Handles(std::string_view commandId)
{
    int method = 0;
    return kachakacha::v2::app::ShellSplitMethodForCommand(commandId, method);
}

void V2ShellSplitTool::Begin(std::string_view commandId)
{
    int method = 0;
    if (!kachakacha::v2::app::ShellSplitMethodForCommand(commandId, method)) {
        return;
    }
    if (active_) {
        // 構えている間の2度目は確定。違う作り方なら作り方だけ替える(部品はそのまま)。
        if (method == input_.method) {
            Confirm();
            return;
        }
        input_ = kachakacha::v2::app::WithShellSplitMethod(input_, method);
        Refresh();
        return;
    }
    if (window_.session_->CurrentTool() != kachakacha::v2::modeling::DrawingTool::Select) {
        window_.SelectTool(kachakacha::v2::modeling::DrawingTool::Select);
    }
    const double previousThickness = input_.thicknessMm;
    input_ = kachakacha::v2::app::ShellSplitInputState{};
    input_.method = method;
    input_.thicknessMm = previousThickness > 0.0 ? previousThickness : 2.0;
    // 選んであった部品は相手に入れる(シェルの面は 3D で押して選ぶ)。
    for (const EntityId& id : window_.viewport_->Selection().entityIds) {
        const auto* entity = window_.session_->GetDocument().FindEntity(id);
        if (entity != nullptr && entity->kind == EntityKind::Part) {
            input_ = kachakacha::v2::app::WithShellSplitPick(input_, id, std::nullopt, std::nullopt);
            break;
        }
    }
    pickingFaces_ = true; dock_->ShowActiveRole(true);
    active_ = true;
    window_.RefreshRightShelves();
    window_.viewport_->SetToolPickActive(true);
    window_.viewport_->SetToolPickToggle(true);
    MirrorToSelection();
    Refresh();
    if (method == 0) {
        window_.SetStatus(QStringLiteral("シェル: 3Dビューか左一覧の「部分を指定」で抜く面を選んでください"
                                         "(選択済みの面を押すと外れます)。肉厚は右の棚で決めます。"));
    }
}

void V2ShellSplitTool::End(bool keepTool)
{
    pickingFaces_ = true; dock_->ShowActiveRole(true);
    active_ = keepTool;
    if (keepTool) { input_.part = {}; input_.faces.clear(); }
    if(built_)kachakacha::v2::kernel::ReleaseShape(*built_);
    if(builtOther_)kachakacha::v2::kernel::ReleaseShape(*builtOther_);
    builtMesh_ = {};
    built_.reset();
    builtOther_.reset();
    outcome_ = kachakacha::v2::app::ShellSplitOutcome{};
    if (window_.viewport_ != nullptr) {
        window_.viewport_->HideToolPreview();
        window_.viewport_->HideToolRoleLabels();
        window_.viewport_->SetToolPickActive(keepTool);
        window_.viewport_->SetToolPickToggle(keepTool);
        mirroring_ = true;
        window_.viewport_->SetSelection(kachakacha::v2::app::SelectionSet{});
        mirroring_ = false;
    }
    if (keepTool) RefreshDock();
    window_.ShowToolFooter(QString());
    window_.RefreshRightShelves();
}

bool V2ShellSplitTool::HandleKey(int key)
{
    if (!active_) {
        return false;
    }
    if (key == Qt::Key_Escape) {
        const std::string label = LabelOf(input_.method);
        End(true);
        window_.SetStatus(Text(label + ": やめました。何も作っていません。"));
        return true;
    }
    if (key == Qt::Key_Return || key == Qt::Key_Enter) {
        Confirm();
        return true;
    }
    return false;
}

//! 3D の選択の印を、相手の部品に合わせる(面は下見の線で見える)。
void V2ShellSplitTool::MirrorToSelection()
{
    kachakacha::v2::app::SelectionSet mirrored;
    if (!input_.part.IsNil()) {
        mirrored.entityIds.push_back(input_.part);
        kachakacha::v2::app::SelectionRef ref;
        ref.entityId = input_.part;
        mirrored.ordered.push_back(ref);
    }
    mirroring_ = true;
    window_.viewport_->SetSelection(std::move(mirrored));
    mirroring_ = false;
}

void V2ShellSplitTool::HandleSelectionChanged()
{
    if (!active_ || mirroring_ || window_.viewport_ == nullptr) {
        return;
    }
    if (const auto pick = window_.viewport_->TakeLastToolPick(); pick.has_value()) {
        ApplyPick(*pick, window_.viewport_->LastToolPickPoint());
    } else {
        for(const auto& id:window_.viewport_->Selection().entityIds) {
            const auto* entity=window_.session_->GetDocument().FindEntity(id);
            if(!entity || entity->kind!=EntityKind::Part)continue;
            if(!pickingFaces_ || input_.part.IsNil()) {
                const bool previous=pickingFaces_;pickingFaces_=false;ApplyPick(id);pickingFaces_=previous;
            } else window_.SetStatus(QStringLiteral("抜く面は3Dビューか左一覧の「部分を指定」から選んでください。部品を替える場合は①を押します。"));
            break;
        }
    }
    MirrorToSelection();   // 受けなかったもの(線など)を選択に残さない。
    Refresh();
}

bool V2ShellSplitTool::PickListedFace(const EntityId& id, std::size_t faceIndex, const Vector3& hit)
{
    if (!active_ || !pickingFaces_ || input_.method != 0) return false;
    ApplyPick(id, hit, faceIndex);
    MirrorToSelection();
    Refresh();
    return true;
}

//! 部品を押した。シェルなら押した点に一番近い面を核に尋ね、入っている面と同じなら外す。
void V2ShellSplitTool::ApplyPick(const EntityId& id, std::optional<Vector3> hit, std::optional<std::size_t> faceIndex)
{
    const auto* entity = window_.session_->GetDocument().FindEntity(id);
    if (entity == nullptr || entity->kind != EntityKind::Part) {
        window_.SetStatus(Text(LabelOf(input_.method) + ": 部品を押してください。"));
        return;
    }
    if (input_.method == 1 || !pickingFaces_) {
        input_ = kachakacha::v2::app::WithShellSplitPick(input_, id, std::nullopt, std::nullopt);
        return;
    }
    if (!input_.part.IsNil() && input_.part != id) {
        window_.SetStatus(QStringLiteral("抜く面は選択中の部品から選んでください。部品の変更は①から行います。"));
        return;
    }
    const auto shape = window_.partShapes_.find(id.ToString());
    std::optional<Vector3> facePoint;
    std::optional<std::size_t> sameFaceAs;
    if (shape != window_.partShapes_.end() && hit.has_value()) {
        const auto& tolerance = window_.session_->GetDocument().Snapshot().settings.tolerance;
        if (faceIndex) {
            const auto pose = kachakacha::v2::kernel::FacePoseNear(shape->second, *faceIndex, *hit, tolerance);
            if (!pose.HasValue()) {
                window_.ReportDiagnostics(pose.Diagnostics());
                return;
            }
            hit = pose.Value().point;
        }
        const auto nearest = kachakacha::v2::kernel::NearestSolidFace(shape->second, *hit);
        if (nearest.HasValue()) {
            if (faceIndex && *faceIndex != static_cast<std::size_t>(nearest.Value().faceIndex)) {
                window_.SetStatus(QStringLiteral("指定した面を特定できませんでした。面を選び直してください。"));
                return;
            }
            facePoint = nearest.Value().point;
            for (std::size_t index = 0; input_.part == id && index < input_.faces.size(); ++index) {
                const auto existing = kachakacha::v2::kernel::SolidFaceAt(shape->second,
                    input_.faces[index], tolerance);
                if (existing.HasValue() && existing.Value().faceIndex == nearest.Value().faceIndex) {
                    sameFaceAs = index;
                    break;
                }
            }
        } else {
            window_.ReportDiagnostics(nearest.Diagnostics());
            if (faceIndex) return;
        }
    }
    input_ = kachakacha::v2::app::WithShellSplitPick(input_, id, facePoint, sameFaceAs);
}

std::string V2ShellSplitTool::NameOf(const EntityId& id) const
{
    const auto* entity = id.IsNil() ? nullptr : window_.session_->GetDocument().FindEntity(id);
    return entity != nullptr && !entity->displayName.empty() ? entity->displayName
                                                              : std::string("名前のないもの");
}

//! 分ける平面: いまの作業平面を、その法線の向きへ「ずらす」だけ動かしたもの。
V2ShellSplitTool::SplitPlane V2ShellSplitTool::CurrentSplitPlane() const
{
    const auto& frame = window_.viewport_->WorkPlane();
    SplitPlane plane;
    plane.normal = kachakacha::v2::geometry::Normalized(frame.normal);
    plane.origin = frame.origin + plane.normal * input_.splitOffsetMm;
    return plane;
}

std::string V2ShellSplitTool::PlaneTextJa() const
{
    const SplitPlane plane = CurrentSplitPlane();
    return "いまの作業平面をずらした平面(点 " + Triple(plane.origin, "(%.3f, %.3f, %.3f)")
        + "、向き " + Triple(plane.normal, "(%.3f, %.3f, %.3f)") + ")";
}

void V2ShellSplitTool::Refresh()
{
    RefreshPreview();
    RefreshDock();
    if (!active_ || input_.method != 1) return;
    if (input_.part.IsNil()) {
        window_.SetStatus(QStringLiteral("分割　3Dビューか左一覧で分けたい部品を選んでください。"));
    } else if (!built_ || !builtOther_ || !outcome_.available) {
        window_.SetStatus(QStringLiteral("分割　") + (outcome_.refusalJa.empty()
                ? QStringLiteral("分割できません。部品と作業平面の位置を確認してください。")
                : Text(outcome_.refusalJa)));
    } else {
        window_.SetStatus(QStringLiteral("分割　%1を2つに分けます。「ずらす」で位置を調整し、Enter で確定します。")
            .arg(Text(NameOf(input_.part))));
    }
}

void V2ShellSplitTool::RefreshPreview()
{
    outcome_ = kachakacha::v2::app::ShellSplitOutcome{};
    if(built_)kachakacha::v2::kernel::ReleaseShape(*built_);
    if(builtOther_)kachakacha::v2::kernel::ReleaseShape(*builtOther_);
    builtMesh_ = {};
    built_.reset();
    builtOther_.reset();
    window_.viewport_->HideToolPreview();
    const auto shape = input_.part.IsNil() ? window_.partShapes_.end()
                                           : window_.partShapes_.find(input_.part.ToString());
    if (shape == window_.partShapes_.end()) {
        return;
    }
    if (input_.method == 1) {
        RefreshSplitPreview(shape->second);
    } else {
        RefreshShellPreview(shape->second);
    }
}

//! そろっていれば **実際に核でシェルにして** 稜線を下見に出す。作れなければ選んだ面の縁だけ。
void V2ShellSplitTool::RefreshShellPreview(const kachakacha::v2::modeling::KernelShapeHandle& shape)
{
    const auto& tolerance = window_.session_->GetDocument().Snapshot().settings.tolerance;
    std::vector<std::vector<Vector3>> chosen;
    for (const auto& point : input_.faces) {
        const auto face = kachakacha::v2::kernel::SolidFaceAt(shape, point, tolerance);
        if (face.HasValue()) {
            for (const auto& edge : face.Value().outline) {
                chosen.push_back(edge);
            }
        }
    }
    if (!kachakacha::v2::app::ShellSplitReady(input_)) {
        if (!chosen.empty()) {
            window_.viewport_->ShowToolPreview(std::move(chosen));
        }
        return;
    }
    outcome_.evaluated = true;
    const auto made = V2Calculation::Call(nullptr, "部品のシェルを計算しています…",
        [](const auto&... values) { return kachakacha::v2::kernel::ShellSolid(values...); }, shape, input_.faces, input_.thicknessMm,
        tolerance);
    if (!made.HasValue()) {
        outcome_.refusalJa = RefusalOf(made);
        window_.viewport_->ShowToolPreview(std::move(chosen));   // どの面かは見せる
        return;
    }
    outcome_.available = true;
    outcome_.volumeMm3 = made.Value().volumeMm3;
    outcome_.previousVolumeMm3 = made.Value().previousVolumeMm3;
    built_ = made.Value().handle;
    const auto mesh = kachakacha::v2::kernel::BuildShapeMesh(made.Value().handle);
    if (mesh.HasValue()) {
        builtMesh_ = mesh.Value();
        ShowSolidOutputPreview(*window_.viewport_,builtMesh_,dock_->OutputMode());
    }
}

//! **実際に核で分けて** 両側の稜線を下見に出す。
void V2ShellSplitTool::RefreshSplitPreview(const kachakacha::v2::modeling::KernelShapeHandle& shape)
{
    outcome_.evaluated = true;
    const SplitPlane plane = CurrentSplitPlane();
    const auto made = V2Calculation::Call(nullptr, "部品を分割しています…",
        [](const auto&... values) { return kachakacha::v2::kernel::SplitSolidByPlane(values...); }, shape, plane.origin, plane.normal,
        window_.session_->GetDocument().Snapshot().settings.tolerance);
    if (!made.HasValue()) {
        outcome_.refusalJa = RefusalOf(made);
        return;
    }
    outcome_.available = true;
    outcome_.volumeMm3 = made.Value().positiveVolumeMm3;
    outcome_.otherVolumeMm3 = made.Value().negativeVolumeMm3;
    outcome_.previousVolumeMm3 = made.Value().positiveVolumeMm3 + made.Value().negativeVolumeMm3;
    outcome_.positivePieces = made.Value().positiveSolidCount;
    outcome_.negativePieces = made.Value().negativeSolidCount;
    built_ = made.Value().positive;
    builtOther_ = made.Value().negative;
    builtPlane_ = plane;
    std::vector<std::vector<Vector3>> edges;
    for (const auto& handle : {made.Value().positive, made.Value().negative}) {
        const auto mesh = kachakacha::v2::kernel::BuildShapeMesh(handle);
        if (mesh.HasValue()) {
            edges.insert(edges.end(), mesh.Value().edges.begin(), mesh.Value().edges.end());
        }
    }
    if (!edges.empty()) {
        window_.viewport_->ShowToolPreview(std::move(edges));
    }
}

void V2ShellSplitTool::RefreshDock()
{
    if(active_)window_.viewport_->SetToolCandidateFilter([this](const auto& pick) {
        const auto* entity=window_.session_->GetDocument().FindEntity(pick.entityId);
        return entity && entity->kind==EntityKind::Part;
    });
    const bool previewShown = !window_.viewport_->ToolPreview().empty() && outcome_.available;
    std::vector<QString> lines;
    for (const std::string& line :
        kachakacha::v2::app::ShellSplitStatusLinesJa(input_, outcome_, previewShown)) {
        lines.push_back(Text(line));
    }
    const std::string part = NameOf(input_.part);
    dock_->ShowInput(input_, Text(part), Text(PlaneTextJa()), lines, built_.has_value());
    window_.ShowToolFooter(active_
            ? Text(kachakacha::v2::app::ShellSplitFooterLine(input_, part, outcome_, previewShown))
            : QString());
    if (!active_) {
        return;
    }
    std::vector<kachakacha::v2::app::ToolRoleLabel> labels;
    if (!input_.part.IsNil()) {
        labels.push_back({input_.part, "PART"});
    }
    window_.ShowRoleLabels(labels);
}

void V2ShellSplitTool::Confirm()
{
    if (!built_.has_value()) {
        window_.SetStatus(Text(LabelOf(input_.method) + ": まだ作れません。"
            + (outcome_.refusalJa.empty() ? kachakacha::v2::app::ShellSplitHintJa(input_)
                                          : outcome_.refusalJa)));
        RefreshDock();
        return;
    }
    if (input_.method == 1) {
        ConfirmSplit();
    } else {
        ConfirmShell();
    }
}

//! 確定(シェル)。**下見に使った形をそのまま**文書へ入れる。元の部品を隠すのも含めて 1 回で戻せる。
void V2ShellSplitTool::ConfirmShell()
{
    QScopedValueRollback<bool> confirming(mirroring_, true);
    const std::string label = LabelOf(0);
    ShellSplitDefinition definition;
    definition.method = 0;
    definition.source = input_.part;
    definition.thickness.value = input_.thicknessMm;
    definition.thickness.expression = std::to_string(input_.thicknessMm);
    definition.thickness.kind = kachakacha::v2::geometry::QuantityKind::Length;
    definition.facePoints = input_.faces;
    const auto handle = *built_;
    const auto outcome = outcome_;
    const EntityId source = input_.part;
    auto& document = window_.session_->GetDocument();
    kachakacha::v2::document::Document::Transaction transaction(document, label.c_str());
    const auto mode=dock_->OutputMode();
    v2ui::BoundaryLinks boundaries;
    if(kachakacha::v2::app::IncludesWires(mode)) {
        const auto edges=V2GeneratedShapeBoundaries(handle,document.Snapshot().settings.tolerance.modelLinearMm);
        if(!edges.HasValue()){window_.ReportDiagnostics(edges.Diagnostics());return;}
        if(!edges.Diagnostics().empty())window_.ReportDiagnostics(edges.Diagnostics());
        for(const auto& wire:edges.Value())if(!boundaries.Add(window_.AddPlainWire(wire,"シェルの境界")))return;
    }
    if(kachakacha::v2::app::IncludesSolid(mode)) {
        const auto part=window_.AddPartFeature(kachakacha::v2::domain::FeatureType::ShellSplit,
            definition,handle,{},label.c_str(),{source});
        if(part.IsNil()||!boundaries.Attach(document,part))return;
        const auto hidden=document.Run(kachakacha::v2::document::SetVisibilityCommand(
            {source},kachakacha::v2::domain::Visibility::Hidden));
        if(!hidden.committed){window_.ReportDiagnostics(hidden.diagnostics);return;}
    }
    if (!transaction.Commit()) {
        return;
    }
    if(kachakacha::v2::app::IncludesSolid(mode))built_.reset();
    End();
    window_.AdoptCurrentDocument();
    if(mode==kachakacha::v2::app::SolidOutputMode::WiresOnly) {
        window_.SetStatus(QStringLiteral("シェル: 境界ワイヤーを生成しました。元の部品はそのままです。"));return;
    }
    window_.SetStatus(QStringLiteral("シェル: 面を %1 枚抜いて肉厚 %2 mm を残し、体積が %3 mm3 から %4 mm3 に"
                                     "なりました。元の部品は隠しました。")
            .arg(static_cast<int>(definition.facePoints.size()))
            .arg(definition.thickness.value, 0, 'f', 3)
            .arg(outcome.previousVolumeMm3, 0, 'f', 4)
            .arg(outcome.volumeMm3, 0, 'f', 4));
}

//! 確定(分割)。両側を 2 つの部品として入れる(下見に使った形と平面をそのまま)。1 回で戻せる。
void V2ShellSplitTool::ConfirmSplit()
{
    if (!builtOther_.has_value()) {
        return;
    }
    QScopedValueRollback<bool> confirming(mirroring_, true);
    const std::string label = LabelOf(1);
    ShellSplitDefinition definition;
    definition.method = 1;
    definition.source = input_.part;
    definition.planeOrigin = builtPlane_.origin;
    definition.planeNormal = builtPlane_.normal;
    const auto positive = *built_;
    const auto negative = *builtOther_;
    const auto outcome = outcome_;
    const EntityId source = input_.part;
    auto& document = window_.session_->GetDocument();
    kachakacha::v2::document::Document::Transaction transaction(document, label.c_str());
    definition.side = 1;
    const auto positiveId = window_.AddPartFeature(kachakacha::v2::domain::FeatureType::ShellSplit,
        definition, positive, {}, "分割(法線の側)", {source});
    definition.side = -1;
    const auto negativeId = positiveId.IsNil() ? EntityId{}
        : window_.AddPartFeature(kachakacha::v2::domain::FeatureType::ShellSplit, definition,
              negative, {}, "分割(反対の側)", {source});
    if (negativeId.IsNil()) {
        return;
    }
    const auto hidden = document.Run(kachakacha::v2::document::SetVisibilityCommand(
        {source}, kachakacha::v2::domain::Visibility::Hidden));
    if (!hidden.committed) {
        window_.ReportDiagnostics(hidden.diagnostics);
        return;
    }
    if (!transaction.Commit()) {
        return;
    }
    built_.reset();
    builtOther_.reset();
    End();
    window_.AdoptCurrentDocument();
    window_.SetStatus(QStringLiteral("分割: 2 つに分けました(法線の側 %1 mm3 / 反対の側 %2 mm3)。"
                                     "元の部品は隠しました。")
            .arg(outcome.volumeMm3, 0, 'f', 4)
            .arg(outcome.otherVolumeMm3, 0, 'f', 4));
}

V2ShellSplitTool::RebuildBatch::RebuildBatch(V2ShellSplitTool& tool)
    : tool_(tool), previous_(tool.rebuildBatch_)
{
    tool_.rebuildBatch_ = this;
}

V2ShellSplitTool::RebuildBatch::~RebuildBatch()
{
    tool_.rebuildBatch_ = previous_;
}

V2ShellSplitTool::RebuildBatch::Pair::~Pair() { Clear(); }

void V2ShellSplitTool::RebuildBatch::Pair::Clear()
{
    if (positive) kachakacha::v2::kernel::ReleaseShape(*positive);
    if (negative) kachakacha::v2::kernel::ReleaseShape(*negative);
    positive.reset();
    negative.reset();
}

std::optional<kachakacha::v2::modeling::KernelShapeHandle> V2ShellSplitTool::RebuildSplit(
    const ShellSplitDefinition& definition, kachakacha::v2::modeling::KernelShapeHandle source)
{
    RebuildBatch::Pair scratch;
    auto& pair = rebuildBatch_ ? rebuildBatch_->pair_ : scratch;
    auto& chosen = definition.side < 0 ? pair.negative : pair.positive;
    // Exact identity within an immutable evaluation pass; never a geometric
    // tolerance comparison or a cache across edits, Undo, or documents.
    if (pair.source.value != source.value || pair.origin != definition.planeOrigin
        || pair.normal != definition.planeNormal || !chosen) {
        pair.Clear();
        const auto made = V2Calculation::Call(nullptr, "部品を分割しています…",
            [](const auto&... values) { return kachakacha::v2::kernel::SplitSolidByPlane(values...); },
            source, definition.planeOrigin, definition.planeNormal,
            window_.session_->GetDocument().Snapshot().settings.tolerance);
        if (!made.HasValue()) {
            window_.ReportDiagnostics(made.Diagnostics());
            return {};
        }
        pair.source = source;
        pair.origin = definition.planeOrigin;
        pair.normal = definition.planeNormal;
        pair.positive = made.Value().positive;
        pair.negative = made.Value().negative;
    }
    return std::exchange(chosen, std::nullopt);
}

bool V2ShellSplitTool::Rebuild(const kachakacha::v2::domain::Feature& feature, const EntityId& output)
{
    const auto* definition = std::get_if<ShellSplitDefinition>(&feature.definition);
    if (definition == nullptr) {
        return false;
    }
    const auto source = window_.partShapes_.find(definition->source.ToString());
    if (source == window_.partShapes_.end()) {
        return false;   // 元がまだ出来ていない。黙って作らない。
    }
    const auto& tolerance = window_.session_->GetDocument().Snapshot().settings.tolerance;
    std::optional<kachakacha::v2::modeling::KernelShapeHandle> handle;
    if (definition->method == 1) {
        handle = RebuildSplit(*definition, source->second);
        if (!handle) return false;
    } else {
        const auto made = V2Calculation::Call(nullptr, "部品のシェルを計算しています…",
        [](const auto&... values) { return kachakacha::v2::kernel::ShellSolid(values...); }, source->second, definition->facePoints,
            definition->thickness.value, tolerance);
        if (!made.HasValue()) {
            window_.ReportDiagnostics(made.Diagnostics());
            return false;
        }
        handle = made.Value().handle;
    }
    window_.partShapes_[output.ToString()] = *handle;
    window_.partEdges_[output.ToString()] = {};
    return true;
}
