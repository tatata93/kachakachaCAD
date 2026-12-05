//! 面にする(線から面)。見出しは V2LoopFacesTool.h。

#include "V2LoopFacesTool.h"

#include "V2DocumentTiming.h"
#include "V2LoopFacesDock.h"
#include "V2MainWindow.h"
#include "V2Viewport.h"

#include "kachakacha/app/ExplorerModel.h"
#include "kachakacha/app/GuideTableBuild.h"
#include "kachakacha/app/Ribbon.h"
#include "kachakacha/app/Selection.h"
#include "kachakacha/app/ToolRoleLabels.h"
#include "kachakacha/document/Commands.h"
#include "kachakacha/document/Document.h"
#include "kachakacha/domain/Feature.h"
#include "kachakacha/geometry/CurveSampling.h"
#include "kachakacha/kernel/OcctGuideSurface.h"

#include <QMenu>
#include <QString>
#include <QScopedValueRollback>
#include <Qt>

#include <algorithm>
#include <numeric>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using kachakacha::v2::app::LoopFace;
using kachakacha::v2::app::LoopFaceMethod;
using kachakacha::v2::app::LoopGap;
using kachakacha::v2::app::LoopSplit;
using kachakacha::v2::base::EntityId;
using kachakacha::v2::domain::EntityKind;
using kachakacha::v2::geometry::CurveSegment;
using kachakacha::v2::modeling::SurfaceContinuity;

namespace {

[[nodiscard]] QString Text(const std::string& text)
{
    return QString::fromUtf8(text.c_str());
}

constexpr const char* kLabelJa = "面にする";

bool WireHasUses(const kachakacha::v2::document::DocumentSnapshot& snapshot,EntityId id)
{
    for(const auto& feature:snapshot.features)
        if(std::find(feature.inputEntityIds.begin(),feature.inputEntityIds.end(),id)!=feature.inputEntityIds.end())return true;
    for(const auto& dimension:snapshot.referenceDimensions)
        if(std::find(dimension.targets.begin(),dimension.targets.end(),id)!=dimension.targets.end()
            ||std::any_of(dimension.segments.begin(),dimension.segments.end(),[&](const auto& ref){return ref.entityId==id;}))return true;
    return false;
}


//! 作った面(形状ガイド)の名前。「平面」だけだと作業平面と紛れる(オーナー指摘 2026-09-23)ので、
//! 「面を作る」と同じく「面」を頭に付け、作り方は括弧で言う。
[[nodiscard]] std::string MethodLabel(LoopFaceMethod method)
{
    switch (method) {
    case LoopFaceMethod::Planar:       return "面(平面)";
    case LoopFaceMethod::FourEdge:     return "面(四辺面)";
    case LoopFaceMethod::BoundaryFill: return "面(境界面)";
    case LoopFaceMethod::Loft:         return "面(ロフト)";
    }
    return "面";
}

} // namespace

void V2LoopFacesTool::ApplyStyle(int face,int style,bool all)
{
    if(face<0 || static_cast<std::size_t>(face)>=styles_.size() || style<0 || style>3)return;
    for(std::size_t i=0;i<styles_.size();++i) {
        const auto method=MethodOf(i);
        if(PreservesSource(i))continue;
        if((!all && i==static_cast<std::size_t>(face)) || (all && make_[i]
            && (method==LoopFaceMethod::FourEdge || method==LoopFaceMethod::BoundaryFill)))
            styles_[i]=static_cast<kachakacha::v2::modeling::FourEdgeStyle>(style);
    }
    ShowPreview();
}

V2LoopFacesTool::V2LoopFacesTool(V2MainWindow& window) : window_(window)
{
    dock_ = new V2LoopFacesDock(&window);
    auto* methods = new QMenu(dock_);
    using namespace kachakacha::v2::app;
    for (const auto& category : RibbonCategoriesFor(UiMode::Drawing)) {
        if (category.key != "surface") continue;
        for (const auto& tool : category.tools) {
            if (!tool.surfaceMethod && tool.commandId != "surface.gpt_create"
                && tool.commandId != "guide.revolve") continue;
            methods->addAction(QString::fromUtf8(tool.labelJa.data(),
                static_cast<qsizetype>(tool.labelJa.size())),
                [this, tool] { window_.RunRibbonVariant(tool); });
        }
    }
    dock_->SetAlternativeMethods(methods);
    dock_->SetMethodHandler([this](int face, int methodIndex) {
        if (!plan_.has_value() || face < 0 || static_cast<std::size_t>(face) >= plan_->faces.size()) {
            return;
        }
        if (SetSourceMethod(static_cast<std::size_t>(face), methodIndex)) {
            ShowPreview();
            return;
        }
        const auto choices = MethodChoices(static_cast<std::size_t>(face));
        if (methodIndex >= 0 && static_cast<std::size_t>(methodIndex) < choices.size()) {
            methodOverride_[static_cast<std::size_t>(face)] = choices[static_cast<std::size_t>(methodIndex)];
            ShowPreview();
        }
    });
    dock_->SetStyleHandler([this](int face,int style) {
        ApplyStyle(face,style,false);
    });
    dock_->SetApplyStyleHandler([this](int style){ApplyStyle(0,style,true);});
    dock_->SetMakeHandler([this](int face, bool make) {
        if (plan_.has_value() && face >= 0 && static_cast<std::size_t>(face) < make_.size()) {
            make_[static_cast<std::size_t>(face)] = make;
            ShowPreview();
        }
    });
    dock_->SetGapHandlers(
        [this](int gap) { CloseOneGap(gap); },
        [this](int gap) {
            if (plan_.has_value() && gap >= 0 && static_cast<std::size_t>(gap) < leaveGap_.size()) {
                leaveGap_[static_cast<std::size_t>(gap)] = !leaveGap_[static_cast<std::size_t>(gap)];
                ShowPreview();
            }
        });
    dock_->SetContinuityHandler([this](int face, int edge) {
        if (face >= 0 && edge >= 0
            && CycleContinuity(static_cast<std::size_t>(face), static_cast<std::size_t>(edge))) {
            ShowPreview();
        }
    });
    dock_->SetToleranceHandler([this](double joinMm) {
        joinMm_ = joinMm;
        if (!selections_.empty() && Replan()) {
            ShowPreview();
        }
    });
    dock_->SetReopenHandler([this] { (void)ReopenRecent(); });
    dock_->SetWholeWiresHandler([this]{UseWholeWires();});
    dock_->SetActionHandlers([this] { (void)Confirm(); },
        [this] {
            Clear(true);
            window_.SetStatus(QStringLiteral("面にする: 入力を取り消しました。次の線を選べます。"));
        });
}

void V2LoopFacesTool::Start()
{
    Clear();
    recent_.reset();
    dock_->HideRecent();
    selections_.clear();
    joinMm_.reset();
    methodOverride_.clear();
    make_.clear();
    continuity_.clear();
    leaveGap_.clear();
    waitingAfterCancel_ = true;
    window_.viewport_->SetToolPickActive(true);
    window_.viewport_->SetToolPickToggle(true, true);
    window_.viewport_->SetToolCandidateFilter([this](const auto& pick){
        const auto* e=window_.Session().GetDocument().FindEntity(pick.entityId);
        return e&&e->kind==kachakacha::v2::domain::EntityKind::Wire;
    });
    HandleSelectionChanged();
    window_.RefreshRightShelves();
}

void V2LoopFacesTool::HandleSelectionChanged(bool confirming)
{
    if (!Active() || updating_) return;
    selections_.clear();
    inputSelection_ = window_.viewport_->Selection();
    for (const EntityId& id : window_.viewport_->Selection().entityIds) {
        auto chosen = kachakacha::v2::app::GuideSelectionOf(
            window_.session_->GetDocument(), window_.session_->Scene(), id);
        if (chosen.has_value()) {
            const auto& selection = window_.viewport_->Selection();
            const bool partial = std::any_of(selection.ordered.begin(),selection.ordered.end(),[&](const auto& ref){
                return ref.entityId==id&&ref.segmentId.has_value();});
            const bool whole = std::any_of(selection.ordered.begin(),selection.ordered.end(),[&](const auto& ref){
                return ref.entityId==id&&ref.kind==kachakacha::v2::app::SelectionElementKind::Object;});
            if (partial && !whole) {
                kachakacha::v2::app::SelectionSet part;
                for (const auto& ref : selection.ordered) if (ref.entityId == id) part.ordered.push_back(ref);
                chosen->segments = kachakacha::v2::app::SelectedCurves(part, window_.session_->Scene());
                if(chosen->segments.empty()) {
                    const auto* entity=window_.session_->GetDocument().FindEntity(id);
                    const auto* feature=entity?window_.session_->GetDocument().FindFeature(entity->createdBy):nullptr;
                    const auto* stored=feature?std::get_if<kachakacha::v2::domain::CreateWireDefinition>(&feature->definition):nullptr;
                    if(stored)for(std::size_t i=0;i<stored->segmentIds.size()&&i<stored->segments.size();++i)
                        if(std::any_of(part.ordered.begin(),part.ordered.end(),[&](const auto& ref){return ref.segmentId==stored->segmentIds[i];}))
                            chosen->segments.push_back(stored->segments[i]);
                }
                if (chosen->segments.empty()) continue;
            }
            selections_.push_back(*chosen);
        }
    }
    if (selections_.empty()) {
        ResetSurfacePreview();
        plan_.reset();
        window_.viewport_->HideToolPreview();
        window_.viewport_->HideEditPreview();
        window_.viewport_->HideToolRoleLabels();
        V2LoopFacesView view; view.summaryJa = QStringLiteral("ワイヤーをクリックして追加・解除します。閉じた輪ができたらEnterで面を作ります。");
        dock_->ShowView(view);
        window_.SetStatus(QStringLiteral("面にする: ワイヤーを選んでください。選び足すたびに輪の下見を更新します。"));
        return;
    }
    if (!Replan(confirming)) {
        return;
    }
    ShowPreview();
    window_.RefreshRightShelves();
}

void V2LoopFacesTool::UseWholeWires()
{
    if(!Active()||updating_)return;
    auto selected=inputSelection_;
    // Explicit action only: partial edges must never silently widen on replan.
    for(const auto& wire:selections_){
        std::erase_if(selected.ordered,[&](const auto& ref){return ref.entityId==wire.sourceWireId;});
        kachakacha::v2::app::SelectionRef whole;whole.entityId=wire.sourceWireId;
        selected.ordered.push_back(whole);
    }
    window_.viewport_->SetSelection(std::move(selected));
}

kachakacha::v2::geometry::GeometryTolerance V2LoopFacesTool::ToleranceNow() const
{
    auto tolerance = window_.session_->GetDocument().Snapshot().settings.tolerance;
    if (joinMm_.has_value()) {
        tolerance.interactiveJoinMm = *joinMm_;
    }
    return tolerance;
}

bool V2LoopFacesTool::Replan(bool confirming)
{
    namespace app = kachakacha::v2::app;
    V2DocumentTiming timing("loop-face-selection");
    timing.Mark("begin");
    ResetSurfacePreview();
    networkTables_.clear();
    networkTranslation_.reset();
    solidBoundarySource_.reset();
    networkUnusedJa_.clear();
    const bool exceedsWireLimit = selections_.size() > app::detail::kLoopFaceMaximumWires;
    const auto intervalCount = std::accumulate(selections_.begin(), selections_.end(), std::size_t{0},
        [](std::size_t count, const auto& wire) { return count + wire.segments.size(); });
    // Keep the network route for compound boundaries. An oversized bulk
    // selection already rejected by the loop planner should not start the
    // contact solver on the UI thread.
    const bool oversized = exceedsWireLimit && intervalCount > kMaximumContactIntervals;
    if (exceedsWireLimit && !oversized && TryStoredNetworkPlan()) {
        timing.Mark("stored-boundaries");
        return true;
    }
    if (exceedsWireLimit && TrySolidBoundaryPlan()) {
        timing.Mark("solid-boundaries");
        return true;
    }
    if (!oversized && TryNetworkPlan()) {
        timing.Mark("network");
        return true;
    }
    timing.Mark(oversized ? "bulk-limit" : "network");
    auto planned = app::PlanLoopFaces(selections_, ToleranceNow(),
        exceedsWireLimit ? std::vector<app::LoopNeighborCurve>{} : Neighbors());
    timing.Mark("loop-plan");
    if (!planned.HasValue()) {
        plan_.reset();
        window_.viewport_->HideToolPreview();
        window_.viewport_->HideEditPreview();
        window_.viewport_->HideToolRoleLabels();
        V2LoopFacesView view; view.summaryJa = QString::fromStdString(planned.FirstSummaryJa());
        DescribeSelection(view);
        dock_->ShowView(view);
        const auto& diagnostics = planned.Diagnostics();
        const bool incompleteContour = diagnostics.size() == 1
            && diagnostics.front().code == "UI-R011";
        if (!confirming && incompleteContour) {
            window_.SetStatus(view.summaryJa);
        } else {
            window_.ReportDiagnostics(diagnostics);
        }
        return false;
    }
    plan_ = planned.Value();
    if (styles_.size()!=plan_->faces.size()) styles_.assign(plan_->faces.size(),kachakacha::v2::modeling::FourEdgeStyle::Coons);
    // 輪やずれの数が同じなら、人が決めたこと(作り方・作るか・そのまま)は持ち越す。
    if (methodOverride_.size() != plan_->faces.size()) {
        methodOverride_.assign(plan_->faces.size(), std::nullopt);
        make_.assign(plan_->faces.size(), true);
        continuity_.assign(plan_->faces.size(), {});
    }
    for (std::size_t at = 0; at < plan_->faces.size(); ++at) {
        if (continuity_[at].size() != plan_->faces[at].edges.size()) {
            continuity_[at].assign(plan_->faces[at].edges.size(), SurfaceContinuity::G0);
        }
    }
    if (leaveGap_.size() != plan_->gaps.size()) {
        leaveGap_.assign(plan_->gaps.size(), false);
    }
    return true;
}

LoopFaceMethod V2LoopFacesTool::MethodOf(std::size_t face) const
{
    if (!plan_.has_value() || face >= plan_->faces.size()) {
        return LoopFaceMethod::Planar;
    }
    return methodOverride_[face].value_or(plan_->faces[face].method);
}

SurfaceContinuity V2LoopFacesTool::ContinuityOf(std::size_t face, std::size_t edge) const
{
    if (!plan_.has_value() || face >= continuity_.size() || edge >= continuity_[face].size()) {
        return SurfaceContinuity::G0;
    }
    const LoopFaceMethod method = MethodOf(face);
    if (method != LoopFaceMethod::FourEdge && method != LoopFaceMethod::BoundaryFill) {
        return SurfaceContinuity::G0;   // 平面・ロフトに辺の連続は付かない
    }
    const auto& item = plan_->faces[face].edges[edge];
    if (!item.neighborSurface.has_value() && !item.neighborFace.has_value()) {
        return SurfaceContinuity::G0;   // 隣が無ければ相手が無い
    }
    return continuity_[face][edge];
}

bool V2LoopFacesTool::CycleContinuity(std::size_t face, std::size_t edge)
{
    if (!plan_.has_value() || face >= continuity_.size() || edge >= continuity_[face].size()) {
        return false;
    }
    const auto& item = plan_->faces[face].edges[edge];
    if (!item.neighborSurface.has_value() && !item.neighborFace.has_value()) {
        window_.SetStatus(QStringLiteral("面にする: 輪 %1 の辺 %2 には隣の面が無いので、連続は付けられません。")
                .arg(static_cast<int>(face + 1)).arg(static_cast<int>(edge + 1)));
        return false;
    }
    const LoopFaceMethod method = MethodOf(face);
    if (method != LoopFaceMethod::FourEdge && method != LoopFaceMethod::BoundaryFill) {
        window_.SetStatus(QStringLiteral("面にする: 輪 %1 は平面なので辺の連続は付けられません。"
                                         "作り方を境界面に変えると付けられます。")
                .arg(static_cast<int>(face + 1)));
        return false;
    }
    auto& value = continuity_[face][edge];
    value = value == SurfaceContinuity::G0 ? SurfaceContinuity::G1
        : value == SurfaceContinuity::G1  ? SurfaceContinuity::G2
                                          : SurfaceContinuity::G0;
    window_.SetStatus(QStringLiteral("面にする: 輪 %1 の辺 %2 を %3 にしました。")
            .arg(static_cast<int>(face + 1)).arg(static_cast<int>(edge + 1))
            .arg(QString::fromUtf8(std::string(kachakacha::v2::modeling::SurfaceContinuityName(value)).c_str())));
    return true;
}

//! 3D で置いている点にいちばん近い、隣のある辺。無ければ偽。
bool V2LoopFacesTool::CycleContinuityAtHover()
{
    if (!plan_.has_value()) {
        return false;
    }
    const auto hover = window_.viewport_->HoverPosition();
    if (!hover.has_value()) {
        window_.SetStatus(QStringLiteral("面にする: Tab は、3D で辺の上に置いてから押します。"));
        return true;
    }
    std::optional<std::pair<std::size_t, std::size_t>> best;
    double bestMm = 0.0;
    for (std::size_t f = 0; f < plan_->faces.size(); ++f) {
        const LoopFace& face = plan_->faces[f];
        for (std::size_t e = 0; e < face.edges.size(); ++e) {
            if (!face.edges[e].neighborSurface.has_value() && !face.edges[e].neighborFace.has_value()) {
                continue;
            }
            const std::size_t piece = face.selections[e];
            if (piece >= plan_->pieces.size()) {
                continue;
            }
            for (const CurveSegment& segment : plan_->pieces[piece].segments) {
                const double d = segment.ClosestPoint(*hover).distance;
                if (!best.has_value() || d < bestMm) {
                    best = std::make_pair(f, e);
                    bestMm = d;
                }
            }
        }
    }
    if (!best.has_value()) {
        window_.SetStatus(QStringLiteral("面にする: 隣の面がある辺が無いので、連続を付ける辺がありません。"));
        return true;
    }
    if (CycleContinuity(best->first, best->second)) {
        ShowPreview();
    }
    return true;
}

std::vector<kachakacha::v2::app::LoopNeighborCurve> V2LoopFacesTool::Neighbors() const
{
    std::vector<kachakacha::v2::app::LoopNeighborCurve> curves;
    const double tol = std::max(ToleranceNow().interactiveJoinMm, 0.01) * 0.5;
    for (const auto& [key, boundary] : window_.guideEdges_) {
        const auto id = EntityId::Parse(key);
        if (!id.has_value()) {
            continue;
        }
        for (const CurveSegment& segment : boundary) {
            kachakacha::v2::app::LoopNeighborCurve curve;
            curve.surface = *id;
            curve.polyline = kachakacha::v2::geometry::SampleChain({segment}, tol);
            curves.push_back(std::move(curve));
        }
    }
    return curves;
}

std::vector<std::size_t> V2LoopFacesTool::BuildOrder() const
{
    std::vector<std::size_t> order;
    std::vector<bool> placed(plan_->faces.size(), false);
    bool progress = true;
    while (progress) {
        progress = false;
        for (std::size_t f = 0; f < plan_->faces.size(); ++f) {
            if (placed[f] || !make_[f]) {
                continue;
            }
            bool ready = true;
            const LoopFace& face = plan_->faces[f];
            for (std::size_t e = 0; e < face.edges.size() && ready; ++e) {
                const auto& other = face.edges[e].neighborFace;
                if (other.has_value() && *other < placed.size() && make_[*other] && !placed[*other]
                    && ContinuityOf(f, e) != SurfaceContinuity::G0) {
                    ready = false;   // 相手の輪を先に作る
                }
            }
            if (ready) {
                order.push_back(f);
                placed[f] = true;
                progress = true;
            }
        }
    }
    for (std::size_t f = 0; f < plan_->faces.size(); ++f) {
        if (!placed[f] && make_[f]) {
            order.push_back(f);   // 互いに相手(輪どうし)。番号順に作り、後の辺は G0 になる
        }
    }
    return order;
}

void V2LoopFacesTool::EdgeSupports(std::size_t face, const std::vector<EntityId>& builtIds,
    std::vector<SurfaceContinuity>& continuity, std::vector<EntityId>& supports) const
{
    const LoopFace& item = plan_->faces[face];
    continuity.assign(item.edges.size(), SurfaceContinuity::G0);
    supports.assign(item.edges.size(), EntityId{});
    for (std::size_t e = 0; e < item.edges.size(); ++e) {
        const SurfaceContinuity order = ContinuityOf(face, e);
        if (order == SurfaceContinuity::G0) {
            continue;
        }
        const auto& edge = item.edges[e];
        if (edge.neighborSurface.has_value()) {
            supports[e] = *edge.neighborSurface;
        } else if (edge.neighborFace.has_value() && *edge.neighborFace < builtIds.size()) {
            supports[e] = builtIds[*edge.neighborFace];   // まだ作っていなければ Nil → G0 のまま
        }
        continuity[e] = order;
    }
}

//! 輪は実線の下見、ずれは赤系の破線と × 印。棚に輪の表、一番下の一行に内訳、案内に次の手。
void V2LoopFacesTool::ShowPreview()
{
    if (!plan_.has_value()) {
        return;
    }
    std::vector<std::vector<kachakacha::v2::geometry::Vector3>> lines;
    std::vector<kachakacha::v2::app::ToolRoleLabel> labels;
    for (std::size_t at = 0; at < plan_->faces.size(); ++at) {
        if (!make_[at]) {
            continue;
        }
        const LoopFace& face = plan_->faces[at];
        for (const auto& line : face.previewLines) {
            lines.push_back(line);
        }
        // 輪の番号の札は、輪の最初の線に付ける(片なら元の線)。
        if (!face.selections.empty()) {
            const std::size_t piece = face.selections.front();
            const std::size_t source = piece < plan_->pieces.size() ? plan_->pieces[piece].source : piece;
            if (source < selections_.size()) {
                labels.push_back({selections_[source].sourceWireId, std::to_string(at + 1)});
            }
        }
        // 辺の連続(G1/G2)は、その辺の線に札で出す。
        for (std::size_t e = 0; e < face.edges.size(); ++e) {
            const SurfaceContinuity order = ContinuityOf(at, e);
            if (order == SurfaceContinuity::G0) {
                continue;
            }
            const std::size_t piece = face.selections[e];
            const std::size_t source = piece < plan_->pieces.size() ? plan_->pieces[piece].source : piece;
            if (source < selections_.size()) {
                labels.push_back({selections_[source].sourceWireId,
                    std::string(kachakacha::v2::modeling::SurfaceContinuityName(order))});
            }
        }
    }
    window_.viewport_->ShowToolPreview(lines);
    window_.ShowRoleLabels(labels);
    V2Viewport::EditPreview gaps;
    gaps.removing = true;
    for (const LoopGap& gap : plan_->gaps) {
        const auto& first = plan_->pieces[gap.firstSelection].segments;
        const auto& second = plan_->pieces[gap.secondSelection].segments;
        const auto a = gap.firstAtEnd ? first.back().EndPoint() : first.front().StartPoint();
        const auto b = gap.secondAtEnd ? second.back().EndPoint() : second.front().StartPoint();
        gaps.lines.push_back({a, b});
        gaps.markers.push_back(a);
        gaps.markers.push_back(b);
    }
    for (const LoopSplit& split : plan_->splits) {
        for (const auto& point : split.points) {
            gaps.markers.push_back(point);
        }
    }
    if (gaps.lines.empty() && gaps.markers.empty()) {
        window_.viewport_->HideEditPreview();
    } else {
        window_.viewport_->ShowEditPreview(std::move(gaps));
    }
    ScheduleSurfacePreview();
    ShowDock();
    window_.ShowToolFooter(QStringLiteral("面にする: %1 / Preview only").arg(Text(plan_->summaryJa)));
    bool pending = false;
    for (std::size_t at = 0; at < plan_->gaps.size(); ++at) {
        pending = pending || (plan_->gaps[at].movable && !leaveGap_[at]);
    }
    if (pending) {
        window_.SetStatus(QStringLiteral("面にする: 端が離れているところがあります(棚の 3.)。"
                                         "Enter で寄せてから作ります。寄せたくなければ[そのまま]を押してください。Esc でやめます。"));
        return;
    }
    if (plan_->faces.empty()) {
        window_.SetStatus(Text(plan_->summaryJa));
        return;
    }
    window_.SetStatus(QStringLiteral("面にする: %1 の輪が見つかりました(%2)。"
                                     "Enter で作ります(元の線は残ります)。Esc でやめます。")
            .arg(static_cast<int>(plan_->faces.size()))
            .arg(Text(plan_->summaryJa)));
}

//! 棚に映す。作り方の選択肢は core が決める(平面 ↔ 境界面など)。
void V2LoopFacesTool::DescribeSelection(V2LoopFacesView& view) const
{
    int partialWires=0,segments=0;
    for(const auto& wire:selections_){
        segments+=static_cast<int>(wire.segments.size());
        const bool partial=std::any_of(inputSelection_.ordered.begin(),inputSelection_.ordered.end(),[&](const auto& ref){
            return ref.entityId==wire.sourceWireId&&ref.segmentId.has_value();});
        const bool whole=std::any_of(inputSelection_.ordered.begin(),inputSelection_.ordered.end(),[&](const auto& ref){
            return ref.entityId==wire.sourceWireId&&ref.kind==kachakacha::v2::app::SelectionElementKind::Object;});
        if(partial&&!whole)++partialWires;
    }
    view.canUseWholeWires=partialWires>0;
    view.selectionJa=QStringLiteral("入力: ワイヤー%1本・%2区間").arg(selections_.size()).arg(segments);
    if(partialWires) view.selectionJa+=QStringLiteral("\n%1本は区間を指定して使用中です。選んでいない区間は含みません。輪郭全体が必要なら下のボタンを押してください。").arg(partialWires);
    else view.selectionJa+=QStringLiteral("（全体を使用）");
}

void V2LoopFacesTool::ShowDock()
{
    V2LoopFacesView view;
    DescribeSelection(view);
    for (std::size_t at = 0; at < plan_->faces.size(); ++at) {
        const LoopFace& face = plan_->faces[at];
        V2LoopFaceRow row;
        row.number = static_cast<int>(at + 1);
        const LoopFaceMethod current = MethodOf(at);
        const auto sourceMethods = SourceMethods(at);
        if (solidBoundarySource_) {
            row.methodChoicesJa = {QStringLiteral("立体から固定面を取り出す")};
        } else if (!sourceMethods.empty()) {
            for (const auto& label : sourceMethods) row.methodChoicesJa.push_back(label);
            row.methodIndex = SourceMethodIndex(at);
        } else {
            const auto choices = MethodChoices(at);
            for (std::size_t index = 0; index < choices.size(); ++index) {
                row.methodChoicesJa.push_back(Text(kachakacha::v2::app::LoopFaceMethodLabelJa(choices[index])));
                if (choices[index] == current) row.methodIndex = static_cast<int>(index);
            }
        }
        // 辺の数は「側」(角で区切った辺の束)。裾の直線 2 本は 1 辺と数える。線の本数が違えば括弧で言う。
        row.edgeCount = static_cast<int>(face.method == LoopFaceMethod::Loft ? face.selections.size()
                                                                              : face.sideCount);
        row.lineCount = static_cast<int>(face.selections.size());
        row.statusJa = face.method == LoopFaceMethod::Planar || face.method == LoopFaceMethod::Loft
            ? QStringLiteral("✓")
            : QStringLiteral("平面から %1 mm").arg(face.planeDeviationMm, 0, 'f', 3);
        if (at < previewFaceStatus_.size()) row.statusJa = previewFaceStatus_[at];
        else row.statusJa = QStringLiteral("輪郭検出（面未計算）");
        row.styleEnabled = !solidBoundarySource_ && !PreservesSource(at);
        if (OffersRefill(at) || (row.styleEnabled && (current == LoopFaceMethod::FourEdge
            || (current == LoopFaceMethod::BoundaryFill
                && (face.selections.size() >= 4 || (!networkTables_.empty() && networkTables_[at].rows.size() >= 4))))))
            row.styleIndex=static_cast<int>(styles_[at]);
        row.make = make_[at];
        const bool allowed = !PreservesSource(at)&&(current == LoopFaceMethod::FourEdge || current == LoopFaceMethod::BoundaryFill);
        for (std::size_t e = 0; e < face.edges.size(); ++e) {
            const auto& edge = face.edges[e];
            if (!edge.neighborSurface.has_value() && !edge.neighborFace.has_value()) {
                continue;
            }
            V2LoopEdgeCell cell;
            cell.edge = static_cast<int>(e);
            std::string neighborLabel;
            if (edge.neighborSurface.has_value()) {
                const auto* entity = window_.session_->GetDocument().FindEntity(*edge.neighborSurface);
                neighborLabel = entity != nullptr ? entity->displayName : std::string("?");
            }
            cell.neighborJa = Text(kachakacha::v2::app::LoopFaceEdgeTextJa(edge, neighborLabel));
            cell.continuityIndex = static_cast<int>(ContinuityOf(at, e));
            cell.allowed = allowed;
            row.edges.push_back(cell);
        }
        view.faces.push_back(row);
    }
    for (std::size_t at = 0; at < plan_->gaps.size(); ++at) {
        const LoopGap& gap = plan_->gaps[at];
        V2LoopGapRow row;
        row.textJa = Text(kachakacha::v2::app::LoopPieceLabelJa(selections_, *plan_, gap.firstSelection)
            + " と " + kachakacha::v2::app::LoopPieceLabelJa(selections_, *plan_, gap.secondSelection)
            + " の端が " + QString::number(gap.distanceMm, 'f', 3).toStdString() + " mm 離れています"
            + (gap.movable ? "" : "(どちらも直線でないので寄せられません)"));
        row.movable = gap.movable;
        row.leave = leaveGap_[at];
        view.gaps.push_back(row);
    }
    for (const LoopSplit& split : plan_->splits) {
        view.splitsJa.push_back(Text(kachakacha::v2::app::LoopSplitTextJa(selections_, split)));
    }
    QString unused;
    for (const std::size_t index : plan_->unused) {
        unused += (unused.isEmpty() ? QStringLiteral("") : QStringLiteral("、")) + Text(selections_[index].label);
    }
    view.unusedJa = unused.isEmpty() ? QString() : QStringLiteral("使わない線: %1").arg(unused);
    if (!networkUnusedJa_.isEmpty())
        view.unusedJa = QStringLiteral("輪に使わない区間（元の線は保持）: %1").arg(networkUnusedJa_);
    view.joinMm = ToleranceNow().interactiveJoinMm;
    view.summaryJa = SurfaceSummary();
    bool alternatives = plan_->faces.size() > 1;
    for (std::size_t i=0; i<plan_->faces.size(); ++i) alternatives = alternatives || MethodChoices(i).size()>1 || view.faces[i].styleIndex>=0;
    if (alternatives && !solidBoundarySource_) view.summaryJa.prepend(QStringLiteral("複数の面候補・作り方があります。「作る」「作り方」「張り方」で選び、3Dの面を確認してください。\n"));
    if (!previewSummary_.isEmpty()) view.summaryJa += QStringLiteral("\n") + previewSummary_;
    bool any = false;
    for (const bool make : make_) {
        any = any || make;
    }
    view.canConfirm = any && (!solidBoundarySource_ || previewReady_);
    dock_->ShowView(view);
}

bool V2LoopFacesTool::HandleKey(int key)
{
    if (!Active()) {
        return false;
    }
    if (key == Qt::Key_Escape) {
        Clear(true);
        window_.SetStatus(QStringLiteral("面にする: やめました。何も変えていません。"));
        return true;
    }
    if (key == Qt::Key_Tab) {
        return CycleContinuityAtHover();
    }
    if (key != Qt::Key_Return && key != Qt::Key_Enter) {
        return false;
    }
    if (!plan_.has_value()) { HandleSelectionChanged(true); return true; }
    return Confirm();
}

//! Enter: T 字を分け、寄せると決めたずれを寄せ、計画し直してから作る。全部 1 回で戻る。
bool V2LoopFacesTool::Confirm()
{
    if (!plan_.has_value()) {
        return false;
    }
    if (plan_->faces.empty() && plan_->gaps.empty()) {
        window_.SetStatus(Text(plan_->summaryJa));
        return true;
    }
    if (previewPending_) BuildSurfacePreview();
    if (!plan_) return true;
    if (!plan_->faces.empty() && !previewReady_) {
        window_.SetStatus(previewSummary_);
        return true;
    }
    dock_->SetProgressText(QStringLiteral("面を生成中…"));
    window_.SetStatus(QStringLiteral("面を生成中…"));
    const QScopedValueRollback<bool> updateGuard(updating_, true);
    auto& document = window_.session_->GetDocument();
    const auto originalSelections = selections_;
    const auto originalInput = inputSelection_;
    // Reopen undoes the compound operation: remember UUIDs before splitting or gap repair.
    Recent recent;
    recent.selection = inputSelection_;
    int made = 0;
    // AbortCompound を先に終えてから場面を戻す。失敗時も入力とツールを保持する。
    const bool committed = [&]() {
        kachakacha::v2::document::Document::Transaction transaction(document, kLabelJa);
        if (ApplySplits() && !Replan()) return false;
        const auto closed=CloseGaps();
        if(!closed.has_value()||(*closed&&!Replan()))return false;
        if (plan_->faces.empty()) {
            window_.SetStatus(QStringLiteral("面にする: 閉じた輪が無いので、面は作りません。線を追加・解除してください。"));
            return false;
        }
        made = BuildFaces();
        return made > 0 && transaction.Commit();
    }();
    if (!committed) {
        const QString problem = window_.StatusText();
        selections_ = originalSelections;
        inputSelection_ = originalInput;
        window_.AdoptCurrentDocument();
        window_.RebuildKernelShapes();
        if (Replan()) {
            ShowPreview();
            // Finish the restored preview before restoring the failure text.
            // A queued preview must not replace the reason confirmation failed.
            if (previewPending_) BuildSurfacePreview();
        }
        window_.SetStatus(problem);
        return true;
    }
    const QString summary = SurfaceSummary();
    QString unused;
    for (const std::size_t index : plan_->unused) {
        unused += (unused.isEmpty() ? QStringLiteral("") : QStringLiteral("、")) + Text(selections_[index].label);
    }
    recent.methods = methodOverride_;
    for (const auto& table : networkTables_) recent.selectedOpeningsOnly.push_back(table.selectedOpeningsOnly);
    recent.make = make_;
    recent.styles = styles_;
    recent.continuity = continuity_;
    recent.leaveGap = leaveGap_;
    recent.joinMm = joinMm_;
    recent.made = made;
    Clear();
    window_.AdoptCurrentDocument();
    window_.RefreshShapeViews();
    window_.RefreshEntityList();
    recent.revision = document.Revision();
    recent_ = std::move(recent);
    ShowRecent();
    window_.SetStatus(QStringLiteral("面にする: %1 枚作りました(%2)。元の線は残しています。%3")
            .arg(made)
            .arg(summary)
            .arg(unused.isEmpty() ? QString() : QStringLiteral("使わなかった線: %1。").arg(unused)));
    return true;
}

//! 作った直後の棚: 「直前: 面にする(n 枚)」と [開いて直す]。別の道具を持つと消える。
void V2LoopFacesTool::ShowRecent()
{
    if (!recent_.has_value()) {
        dock_->HideRecent();
        return;
    }
    dock_->ShowRecent(QStringLiteral("直前: 面にする(%1 枚)").arg(recent_->made));
    window_.RefreshRightShelves();
}

void V2LoopFacesTool::End()
{
    Clear();
    if (recent_.has_value()) {
        recent_.reset();
        dock_->HideRecent();
        window_.RefreshRightShelves();
    }
}

bool V2LoopFacesTool::ReopenRecent()
{
    if (!recent_.has_value()) {
        return false;
    }
    const Recent recent = *recent_;
    if (window_.session_->GetDocument().Revision() != recent.revision) {
        recent_.reset();
        dock_->HideRecent();
        window_.RefreshRightShelves();
        window_.SetStatus(QStringLiteral("面にする: そのあとに別の変更があるので、直前の操作は開けません。"
                                         "元に戻す(Ctrl+Z)で戻ってから、線を選んで面にし直してください。"));
        return false;
    }
    // 面にするは作図の道具。製作モードの棚から「開いて直す」を押しても、作図へ移ってから構える
    // (製作モードのまま構えると、帯は製作の道具なのに右は面にするの棚、という食い違いになる。
    // オーナーの画面 2026-09-29)。モードを替えると直前の記録も片づくので、上で控えてから移る。
    if (window_.Mode() != kachakacha::v2::app::UiMode::Drawing) {
        window_.SetMode(kachakacha::v2::app::UiMode::Drawing);
    }
    // 作ったものを 1 回の取り消しで戻し、同じ線で構え直す(選んだ作り方・作るか・連続・そのまま も戻す)。
    window_.RunCommand("edit.undo");
    window_.viewport_->SetSelection(recent.selection);
    Start();
    if (!plan_.has_value()) {
        return false;
    }
    joinMm_ = recent.joinMm;
    if (joinMm_.has_value() && !Replan()) return false;
    if (recent.methods.size() == methodOverride_.size()) {
        methodOverride_ = recent.methods;
        make_ = recent.make;
        continuity_ = recent.continuity;
    }
    if (recent.selectedOpeningsOnly.size() == networkTables_.size()) {
        for (std::size_t i=0; i<networkTables_.size(); ++i)
            networkTables_[i].selectedOpeningsOnly=recent.selectedOpeningsOnly[i];
    }
    if (recent.styles.size() == styles_.size()) styles_ = recent.styles;
    if (recent.leaveGap.size() == leaveGap_.size()) {
        leaveGap_ = recent.leaveGap;
    }
    ShowPreview();
    window_.SetStatus(QStringLiteral("面にする: 直前の操作を開きました(作ったものは戻しました)。"
                                     "作り方・連続・許容を変えて Enter で作り直します。Esc でやめます。"));
    return true;
}

void V2LoopFacesTool::Clear(bool keepTool)
{
    updating_ = true;
    ResetSurfacePreview();
    networkTables_.clear();
    networkTranslation_.reset();
    solidBoundarySource_.reset();
    networkUnusedJa_.clear();
    waitingAfterCancel_ = keepTool;
    window_.viewport_->SetToolPickActive(keepTool);
    window_.viewport_->SetToolPickToggle(keepTool, true);
    if (keepTool) {
        window_.viewport_->SetToolCandidateFilter([this](const auto& pick){
            const auto* e=window_.Session().GetDocument().FindEntity(pick.entityId);
            return e&&e->kind==kachakacha::v2::domain::EntityKind::Wire;
        });
        window_.viewport_->SetSelection(kachakacha::v2::app::SelectionSet{});
        dock_->ShowView({});
    }
    if (!plan_.has_value()) {
        updating_ = false;
        window_.RefreshRightShelves();
        return;
    }
    plan_.reset();
    if (window_.viewport_ != nullptr) {
        window_.viewport_->HideToolPreview();
        window_.viewport_->HideEditPreview();
        window_.viewport_->HideToolRoleLabels();
    }
    window_.ShowToolFooter(QString());
    window_.RefreshRightShelves();
    updating_ = false;
}

//! 1 本の線を片(1 本以上)に置き換える。元の線は入力にしない(形をそのまま持つので消してよい。
//! 隠れた線を残さない)。名前は元のまま(2 本目からは番号)。
std::vector<EntityId> V2LoopFacesTool::ReplaceWire(std::size_t selection,
    const std::vector<std::vector<CurveSegment>>& parts, const std::string& label)
{
    using kachakacha::v2::document::AddFeatureCommand;
    using kachakacha::v2::domain::Entity;
    using kachakacha::v2::domain::Feature;
    using kachakacha::v2::domain::FeatureOutput;
    using kachakacha::v2::domain::FeatureType;

    auto& document = window_.session_->GetDocument();
    const EntityId sourceId = selections_[selection].sourceWireId;
    const auto* source = document.FindEntity(sourceId);
    if (source == nullptr) {
        return {};
    }
    const std::string baseName = source->displayName;
    const bool construction = source->construction;
    const auto groupId = source->groupId;
    const bool datum = source->datum;
    const auto* oldFeature=document.FindFeature(source->createdBy);
    const auto* oldWire=oldFeature?std::get_if<kachakacha::v2::domain::CreateWireDefinition>(&oldFeature->definition):nullptr;
    std::optional<kachakacha::v2::domain::CreateWireDefinition> remaining;
    if(oldWire&&oldWire->segmentIds.size()==oldWire->segments.size()) {
        auto kept=*oldWire;kept.segments.clear();kept.segmentIds.clear();
        const bool whole=std::any_of(inputSelection_.ordered.begin(),inputSelection_.ordered.end(),[&](const auto& r){
            return r.entityId==sourceId&&r.kind==kachakacha::v2::app::SelectionElementKind::Object;});
        const bool partial=!whole&&std::any_of(inputSelection_.ordered.begin(),inputSelection_.ordered.end(),[&](const auto& r){
            return r.entityId==sourceId&&r.segmentId.has_value();});
        for(std::size_t i=0;i<oldWire->segments.size();++i)
            if(partial&&!std::any_of(inputSelection_.ordered.begin(),inputSelection_.ordered.end(),[&](const auto& r){
                return r.entityId==sourceId&&r.segmentId==oldWire->segmentIds[i];})) {
                kept.segments.push_back(oldWire->segments[i]);kept.segmentIds.push_back(oldWire->segmentIds[i]);
            }
        if(!kept.segments.empty())remaining=std::move(kept);
    }
    const auto oldFeatureId=source->createdBy;
    if(remaining&&(WireHasUses(document.Snapshot(),sourceId)||(oldFeature&&oldFeature->outputs.size()>1))) {
        window_.SetStatus(QStringLiteral("このワイヤーを使っている面・部品・寸法があるため、部分的な補正・分割は行いません。元のワイヤーを保持しています。独立したコピーで補正してください。"));
        return {};
    }
    const auto oldInputs=oldFeature?oldFeature->inputEntityIds:std::vector<EntityId>{};
    std::vector<EntityId> made;
    for (std::size_t index = 0; index < parts.size(); ++index) {
        Feature feature;
        feature.id = window_.ids_->NextTyped<kachakacha::v2::base::IdKind::Feature>();
        feature.type = FeatureType::TransformWire;
        feature.displayName = label;
        kachakacha::v2::domain::CreateWireDefinition wire;
        wire.segments = parts[index];
        wire.construction = construction;
        for (std::size_t k = 0; k < wire.segments.size(); ++k) {
            wire.segmentIds.push_back(window_.ids_->NextTyped<kachakacha::v2::base::IdKind::Segment>());
        }
        feature.definition = std::move(wire);
        Entity entity;
        entity.id = window_.ids_->NextTyped<kachakacha::v2::base::IdKind::Entity>();
        entity.kind = EntityKind::Wire;
        entity.displayName = index == 0 ? baseName
            : kachakacha::v2::app::UniqueDisplayName(document.Snapshot(), EntityKind::Wire, baseName);
        entity.groupId = groupId;
        entity.datum = datum;
        entity.construction = construction;
        entity.createdBy = feature.id;
        feature.outputs.push_back(FeatureOutput{"wire", entity.id, EntityKind::Wire});
        const auto added = document.Run(AddFeatureCommand(feature, {entity}, label,
            kachakacha::v2::document::OutputGroup::PreserveExplicit));
        if (!added.committed) {
            window_.ReportDiagnostics(added.diagnostics);
            return {};
        }
        made.push_back(entity.id);
    }
    if(remaining) {
        const auto changed=document.Run(kachakacha::v2::document::UpdateFeatureDefinitionCommand(
            oldFeatureId,*remaining,oldInputs,label));
        if(!changed.committed){window_.ReportDiagnostics(changed.diagnostics);return {};}
    } else window_.RemoveConsumedWires({sourceId});
    inputSelection_.entityIds.erase(std::remove(inputSelection_.entityIds.begin(),inputSelection_.entityIds.end(),sourceId),inputSelection_.entityIds.end());
    inputSelection_.ordered.erase(std::remove_if(inputSelection_.ordered.begin(),inputSelection_.ordered.end(),
        [&](const auto& ref){return ref.entityId==sourceId;}),inputSelection_.ordered.end());
    for(const auto id:made) {
        inputSelection_.entityIds.push_back(id);
        kachakacha::v2::app::SelectionRef ref;ref.entityId=id;inputSelection_.ordered.push_back(ref);
    }
    return made;
}

bool V2LoopFacesTool::ApplySplits()
{
    if (plan_->splits.empty()) {
        return false;
    }
    const std::vector<LoopSplit> splits = plan_->splits;
    std::vector<kachakacha::v2::modeling::GuideTableSelection> next = selections_;
    bool changed = false;
    for (const LoopSplit& split : splits) {
        const auto parts = kachakacha::v2::app::SplitLoopSource(selections_, split);
        if (!parts.HasValue()) {
            window_.ReportDiagnostics(parts.Diagnostics());
            return changed;
        }
        const std::string label = std::string(kLabelJa) + "(T 字で分ける)";
        const auto ids = ReplaceWire(split.source, parts.Value(), label);
        if (ids.size() != parts.Value().size()) {
            return changed;
        }
        // 元の選択を 1 つ目の片に差し替え、残りの片を後ろに足す。
        const std::string baseLabel = selections_[split.source].label;
        next[split.source].sourceWireId = ids.front();
        next[split.source].segments = parts.Value().front();
        for (std::size_t index = 1; index < ids.size(); ++index) {
            kachakacha::v2::modeling::GuideTableSelection piece;
            piece.sourceWireId = ids[index];
            piece.label = baseLabel + "(片 " + std::to_string(index + 1) + ")";
            piece.segments = parts.Value()[index];
            next.push_back(piece);
        }
        changed = true;
    }
    selections_ = next;
    return changed;
}

std::optional<bool> V2LoopFacesTool::CloseGaps()
{
    const std::vector<LoopGap> gaps = plan_->gaps;
    bool changed = false;
    for (std::size_t at = 0; at < gaps.size(); ++at) {
        const LoopGap& gap = gaps[at];
        if (!gap.movable || (at < leaveGap_.size() && leaveGap_[at])) {
            continue;
        }
        if (gap.firstSelection >= selections_.size() || gap.secondSelection >= selections_.size()) {
            continue;   // 片(まだ分けていない)の端。分けたあとに計画し直してから寄せる
        }
        const auto fix = kachakacha::v2::app::CloseLoopGap(selections_, gap);
        if (!fix.HasValue()) {
            window_.ReportDiagnostics(fix.Diagnostics());
            return std::nullopt;
        }
        const std::string label = std::string(kLabelJa) + "(端を寄せる)";
        const auto replace = [&](std::size_t selection, const CurveSegment& segment) {
            const auto ids = ReplaceWire(selection, {{segment}}, label);
            if (ids.empty()) {
                return false;
            }
            selections_[selection].sourceWireId = ids.front();
            selections_[selection].segments = {segment};
            return true;
        };
        if (fix.Value().first.has_value() && !replace(gap.firstSelection, *fix.Value().first)) {
            return std::nullopt;
        }
        if (fix.Value().second.has_value() && !replace(gap.secondSelection, *fix.Value().second)) {
            return std::nullopt;
        }
        changed = true;
    }
    return changed;
}

//! [寄せる] を 1 つ押した: そのずれだけ寄せて計画し直す(作るのは Enter)。T 字が残っていれば
//! 先に分ける(分けると番号が変わるので、端の位置で同じずれを探し直す)。
void V2LoopFacesTool::CloseOneGap(int index)
{
    if (!plan_.has_value() || index < 0 || static_cast<std::size_t>(index) >= plan_->gaps.size()) {
        return;
    }
    const QScopedValueRollback<bool> updateGuard(updating_,true);
    const LoopGap chosen = plan_->gaps[static_cast<std::size_t>(index)];
    const auto endOf = [&](std::size_t piece, bool atEnd) {
        const auto& segments = plan_->pieces[piece].segments;
        return atEnd ? segments.back().EndPoint() : segments.front().StartPoint();
    };
    const auto a = endOf(chosen.firstSelection, chosen.firstAtEnd);
    const auto b = endOf(chosen.secondSelection, chosen.secondAtEnd);
    kachakacha::v2::document::Document::Transaction transaction(
        window_.session_->GetDocument(), std::string(kLabelJa) + "(端を寄せる)");
    if (ApplySplits() && !Replan()) {
        Clear();
        window_.AdoptCurrentDocument();
        return;
    }
    // 同じずれを端の位置で探す。
    const double joinMm = ToleranceNow().interactiveJoinMm;
    std::optional<LoopGap> target;
    for (const LoopGap& gap : plan_->gaps) {
        const auto ga = endOf(gap.firstSelection, gap.firstAtEnd);
        const auto gb = endOf(gap.secondSelection, gap.secondAtEnd);
        if (((ga - a).Length() <= joinMm && (gb - b).Length() <= joinMm)
            || ((ga - b).Length() <= joinMm && (gb - a).Length() <= joinMm)) {
            target = gap;
            break;
        }
    }
    if (!target.has_value() || target->firstSelection >= selections_.size()
        || target->secondSelection >= selections_.size()) {
        window_.SetStatus(QStringLiteral("面にする: そのずれが見つからなくなりました。計画し直します。"));
        (void)transaction.Commit();
        window_.AdoptCurrentDocument();
        if (Replan()) {
            ShowPreview();
        }
        return;
    }
    const auto fix = kachakacha::v2::app::CloseLoopGap(selections_, *target);
    if (!fix.HasValue()) {
        window_.ReportDiagnostics(fix.Diagnostics());
        return;   // Transaction が捨てる
    }
    const std::string label = std::string(kLabelJa) + "(端を寄せる)";
    bool ok = true;
    if (fix.Value().first.has_value()) {
        const auto ids = ReplaceWire(target->firstSelection, {{*fix.Value().first}}, label);
        ok = ok && !ids.empty();
        if (ok) {
            selections_[target->firstSelection].sourceWireId = ids.front();
            selections_[target->firstSelection].segments = {*fix.Value().first};
        }
    }
    if (ok && fix.Value().second.has_value()) {
        const auto ids = ReplaceWire(target->secondSelection, {{*fix.Value().second}}, label);
        ok = ok && !ids.empty();
        if (ok) {
            selections_[target->secondSelection].sourceWireId = ids.front();
            selections_[target->secondSelection].segments = {*fix.Value().second};
        }
    }
    if (!ok || !transaction.Commit()) {
        Clear();
        window_.AdoptCurrentDocument();
        return;
    }
    window_.AdoptCurrentDocument();
    window_.viewport_->SetSelection(inputSelection_);
    if (Replan()) {
        ShowPreview();
    }
}

int V2LoopFacesTool::BuildFaces()
{
    const auto tolerance = ToleranceNow();
    // Splits, gap repairs, methods and changed sources invalidate the preview.
    const bool reuse=previewReady_&&plan_->splits.empty()
        &&previewRevision_==window_.Session().GetDocument().Revision()
        &&previewSources_==CurrentSurfaceSources()&&preparedFaces_.size()==plan_->faces.size();
    if ((networkTranslation_ || solidBoundarySource_) && !reuse) {
        window_.SetStatus(QStringLiteral("入力が変わりました。輪郭を選び直し、下見を確認してください。"));
        return 0;
    }
    if (solidBoundarySource_) return CommitSolidBoundaryFaces();
    int made = 0;
    std::vector<EntityId> builtIds(plan_->faces.size());
    for (const std::size_t at : BuildOrder()) {
        LoopFace face = plan_->faces[at];
        face.method = MethodOf(at);
        std::vector<SurfaceContinuity> continuity;
        std::vector<EntityId> supports;
        EdgeSupports(at, builtIds, continuity, supports);
        const auto table = networkTables_.empty() ? kachakacha::v2::app::LoopFaceTable(selections_, face, tolerance,
            continuity, supports) : kachakacha::v2::base::Result<kachakacha::v2::modeling::GuideTable>::Success(NetworkTable(at));
        if (!table.HasValue()) {
            window_.ReportDiagnostics(table.Diagnostics());
            return 0;
        }
        // 作る前に調べ、作れないものは理由を言って全部やめる(半分だけ作らない)。
        auto styled=table.Value();
        styled.fourEdgeStyle=styles_[at];
        const bool fromPreview=reuse&&preparedFaces_[at].built.handle.Valid();
        if (fromPreview && !preparedFaces_[at].translatedSupportBrep.empty()
            && !AdoptTranslatedSupport(styled,preparedFaces_[at].translatedSupportBrep)) return 0;
        const auto built = fromPreview
            ?std::optional<kachakacha::v2::modeling::GuideSurfaceResult>{preparedFaces_[at].built}
            :window_.BuildSurfaceFromTable(styled, true);
        if (!built.has_value()) {
            return 0;
        }
        std::vector<EntityId> inputs;
        for (const auto& row : styled.rows) for (const auto id : row.sourceWireIds)
            if (std::find(inputs.begin(), inputs.end(), id) == inputs.end()) inputs.push_back(id);
        bool smooth = false;
        for (const auto& row : styled.rows) {
            smooth = smooth || row.continuity != SurfaceContinuity::G0;
        }
        const std::string label = MethodLabel(face.method) + (smooth ? "(辺の連続あり)" : "");
        if(fromPreview)window_.shapeMeshes_[built->handle.value]=std::move(preparedFaces_[at].mesh);
        const EntityId id = window_.AdoptGuideSurface(styled, *built, inputs, label);
        if (id.IsNil()) {
            if(fromPreview)window_.shapeMeshes_.erase(built->handle.value);
            else kachakacha::v2::kernel::ReleaseShape(built->handle);
            return 0;
        }
        if(fromPreview) {
            preparedFaces_[at].built.handle={}; // Ownership passed to the document.
        }
        builtIds[at] = id;
        ++made;
    }
    return made;
}
