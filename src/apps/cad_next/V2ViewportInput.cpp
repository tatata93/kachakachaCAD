#include "V2DrawingSelection.h"
#include "V2ToolSelection.h"
#include "V2GeneratedWirePicking.h"
#include "V2RenderSelection.h"
#include "V2TransformPreview.h"
#include "V2PointTarget.h"
#include "V2ExtrudeGapFeedback.h"
#include "V2NavigatorHelp.h"
//! マウスとキーの土台(V1同等、docs/v2/v1-input-parity.md)。
//!
//! ここに集めたのは、V1にあって V2 に無かったものである。
//!   - 中ボタン(と右ボタン)のドラッグで画面を移動
//!   - Shift+中ボタンで軌道回転
//!   - Esc は入力と下見を取り消し、現在の道具と設定を維持する
//!   - 作図中の S で吸着を一時停止、Shift で水平・垂直・正方形へ固定
//!   - 掴めるかどうかが分かるカーソル
//!   - 重なった候補を Tab で送り、Alt+クリックで奥を選ぶ(ui-ux-integrated-spec §4.2)
//!   - 左ドラッグの矩形選択。左から右は完全包含、右から左は交差(同 §4.2)
//!
//! どれも「画面が無いと確かめられない」ものではない。
//! 判断は core(app/EscapeAction、modeling/DrawingConstraint)にある。
//! ここはそれを Qt へつなぐだけである。

#include "V2Viewport.h"
#include "V2ReferencePlanePicking.h"
#include <QApplication>
#include <QBrush>
#include <QColor>
#include <QCursor>
#include <QFocusEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPen>
#include <QPixmap>
#include <QPoint>
#include <QPointF>
#include <QRectF>
#include <QString>
#include <QWidget>
#include <QScopedValueRollback>

#include "kachakacha/app/ControlPointPick.h"
#include "kachakacha/app/GrabToMove.h"
#include "kachakacha/modeling/DrawingConstraint.h"
#include "kachakacha/modeling/MeshPick.h"
#include "kachakacha/geometry/WireChain.h"

#include <cmath>
#include <iterator>
#include <map>
#include <string>
#include <utility>

void V2Viewport::focusOutEvent(QFocusEvent* event)
{
    // 押している間に焦点が外れると、離した知らせはこの画面へ来ない。
    // S の吸着抑止と Shift の拘束が残らないよう、両方を解除する。
    SetSnapSuppressedByKey(false);
    SetAxisConstraintByKey(false);
    EndCameraDrag();
    QWidget::focusOutEvent(event);
}

namespace {

//! 1px あたり何度回すか。ビューキューブと同じにする。
//! 別の値にすると、同じ手つきなのに回り方が変わる。
constexpr double kOrbitDegreesPerPixel = 0.5;

kachakacha::v2::view::AxisArrowModifier NavigatorModifier(Qt::KeyboardModifiers modifiers)
{
    using kachakacha::v2::view::AxisArrowModifier;
    if (modifiers & Qt::ShiftModifier) return AxisArrowModifier::Fine;
    if (modifiers & Qt::ControlModifier) return AxisArrowModifier::Coarse;
    return AxisArrowModifier::None;
}


//! 候補の並びが前と同じか。同じなら Tab の番号を持ち越せる。
//!
//! 位置(距離)は比べない。カーソルが1px動くたびに距離は変わるので、
//! 距離まで見ると同じ場所でも毎回「別の並び」になってしまう。
[[nodiscard]] bool SameCandidateOrder(
    const std::vector<kachakacha::v2::app::PickCandidate>& before,
    const std::vector<kachakacha::v2::app::PickCandidate>& after)
{
    if (before.size() != after.size()) {
        return false;
    }
    for (std::size_t index = 0; index < before.size(); ++index) {
        if (before[index].entityId != after[index].entityId
            || before[index].segmentId != after[index].segmentId
            || before[index].kind != after[index].kind) {
            return false;
        }
    }
    return true;
}

//! 候補の種類を一言で。帯に「何を出しているか」を書くために使う。
[[nodiscard]] const char* CandidateKindNameJa(kachakacha::v2::app::SelectionElementKind kind)
{
    using kachakacha::v2::app::SelectionElementKind;
    switch (kind) {
    case SelectionElementKind::Object:       return "形";
    case SelectionElementKind::Vertex:       return "点";
    case SelectionElementKind::Edge:         return "線";
    case SelectionElementKind::Face:         return "面";
    case SelectionElementKind::ControlPoint: return "制御点";
    case SelectionElementKind::WorkPlane:    return "作業平面";
    }
    return "不明";
}

} // namespace

void V2Viewport::PanByPixels(double dxPx, double dyPx)
{
    if (!(visibleWidthMm_ > 0.0) || width() <= 0) {
        return;
    }
    // 画面のpxをmmへ直す。倍率が変わっても、掴んだ点が指から離れない。
    const double millimetersPerPixel = visibleWidthMm_ / static_cast<double>(width());
    const auto right = kachakacha::v2::view::RightOf(orientation_);
    const auto up = kachakacha::v2::view::UpOf(orientation_);
    center_ = center_ - right * (dxPx * millimetersPerPixel)
        + up * (dyPx * millimetersPerPixel);
    RebuildMapping();
    update();
}

void V2Viewport::OrbitByPixels(double dxPx, double dyPx)
{
    using kachakacha::v2::view::RotateByScreenAxis;
    using kachakacha::v2::view::ViewGadgetDirection;
    // 横は画面の縦軸まわり、縦は画面の横軸まわり。操作板の矢印と同じ決め方。
    const auto turnedSide = RotateByScreenAxis(orientation_,
        dxPx >= 0.0 ? ViewGadgetDirection::Right : ViewGadgetDirection::Left,
        std::abs(dxPx) * kOrbitDegreesPerPixel);
    if (!turnedSide.HasValue()) {
        return;
    }
    const auto turned = RotateByScreenAxis(turnedSide.Value(),
        dyPx >= 0.0 ? ViewGadgetDirection::Down : ViewGadgetDirection::Up,
        std::abs(dyPx) * kOrbitDegreesPerPixel);
    if (!turned.HasValue()) {
        return;
    }
    orientation_ = turned.Value();
    RebuildMapping();
    update();
}

void V2Viewport::SetBackToSelectCallback(std::function<void()> callback)
{
    backToSelect_ = std::move(callback);
}

void V2Viewport::SetSnapSuppressedByKey(bool suppressed)
{
    if (snapSuppressedByKey_ == suppressed) {
        return;
    }
    snapSuppressedByKey_ = suppressed;
    ApplySnapSettings();
}

void V2Viewport::SetAxisConstraintByKey(bool constrained)
{
    if (axisConstrainedByKey_ == constrained) {
        return;
    }
    axisConstrainedByKey_ = constrained;
    // Axis constraint only affects a preview with an existing drawing point.
    // Shift before an orbit in selection mode needs no geometry query.
    if (session_->PlacedPointCount() > 0 && !panning_ && !gadgetDrag_ && !cubeDrag_.active) {
        HoverAt(cursorPosition_);
    }
}

//! 吸着のあとに点を寄せる(Shift の拘束と、直角スナップ)。当て方は core が決める。
//! 据え付けは窓を作ったときの1回だけ。Shift を押した瞬間に据え付け直すと、
//! 押す前に動かしたぶんが取りこぼされる。
void V2Viewport::InstallPointAdjuster()
{
    session_->SetPointAdjuster(
        [this](const kachakacha::v2::geometry::Vector3& point, bool snapped) {
            return ConstrainedPoint(point, snapped);
        });
}

kachakacha::v2::geometry::Vector3 V2Viewport::ConstrainedPoint(
    const kachakacha::v2::geometry::Vector3& point, bool snapped) const
{
    if (session_->PlacedPointCount() == 0) {
        return point;
    }
    // 基準は、ポリラインとスプラインなら直前の点、それ以外は1点目。V1と同じ。
    const auto anchor = session_->ConstraintAnchor();
    if (axisConstrainedByKey_) {
        // Shift は固定。近い遠いにかかわらず水平か垂直へ倒す。
        return kachakacha::v2::modeling::ApplyAxisConstraint(session_->CurrentTool(),
            workPlane_, anchor, point);
    }
    // 点の吸着先(端点・グリッドなど)があるなら、そちらが正。向きは触らない。
    if (snapped || snapSuppressedBySetting_ || snapSuppressedByKey_) {
        return point;
    }
    if (!session_->DrawingPlaneOnly()) return point;
    // 自由な点のときだけ、ほぼ直角の向きを直角へ寄せる。
    // 真下へ引いたつもりの -89.95 度が、黙って文書へ入るのを防ぐ。
    const auto squared = kachakacha::v2::modeling::SnapDirectionToRightAngle(
        session_->CurrentTool(), workPlane_, anchor, point);
    return squared.value_or(point);
}

void V2Viewport::ApplySnapSettings()
{
    kachakacha::v2::modeling::SnapSettings settings;
    // 道具として切ってあるか、S を押している間は吸着しない。
    settings.suppressed = snapSuppressedBySetting_ || snapSuppressedByKey_;
    if (settings.suppressed) ReleasePointTarget();
    session_->SetSnapSettings(settings);
    // ポインタを動かさなくても、いまのカーソル位置の吸着・リング・プレビューへすぐ効かせる。
    // 待つと、S を押している間も古いリングとプレビューが出続ける。
    const std::string before = hover_.messageJa;
    const std::string previousStatus=status_;
    HoverAt(cursorPosition_);
    // 帯を書き換えるのは、いま出ているのが案内のときだけにする。
    // 断った理由や作った結果が出ているときに上書きすると、
    // 読む前に消える。実際、つぶれた移動を断った直後に吸着を戻すと、
    // 理由が案内に置き換わって消えていた。
    if (previousStatus != before && !previousStatus.empty()) {
        status_ = previousStatus;
        if (statusCallback_) {
            statusCallback_(status_);
        }
    }
    update();
}

void V2Viewport::SetSnapSuppressed(bool suppressed)
{
    snapSuppressedBySetting_ = suppressed;
    ApplySnapSettings();
}

//! 作図中の十字カーソル(V1 の DrawingCrossCursor)。
//!
//! 既定の Qt::CrossCursor は細く小さく、矢印との違いが手元で読めない。
//! V1 は白フチ付きの大きめの十字を自前で描いていた。作図中かどうかが
//! ひと目で分かるのは、この形の違いのおかげである。
//!
//! QCursor を関数 static の **値** で持つと、QApplication を畳んだ後の
//! デストラクタで落ちる。V1 と同じく、わざとポインタで持って解放しない。
QCursor V2Viewport::DrawingCrossCursor()
{
    static const QCursor* cursor = [] {
        constexpr int kSize = 33;
        constexpr int kCenter = kSize / 2;
        QPixmap pixmap(kSize, kSize);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing, false);
        painter.setPen(QPen(QColor(255, 255, 255, 235), 3.0));
        painter.drawLine(kCenter, 0, kCenter, kSize - 1);
        painter.drawLine(0, kCenter, kSize - 1, kCenter);
        painter.setPen(QPen(QColor(20, 46, 56, 255), 1.0));
        painter.drawLine(kCenter, 0, kCenter, kSize - 1);
        painter.drawLine(0, kCenter, kSize - 1, kCenter);
        // 中心は小さく開ける。開けないと、狙っている点が十字の下に隠れる。
        painter.setCompositionMode(QPainter::CompositionMode_Clear);
        painter.fillRect(kCenter - 2, kCenter - 2, 5, 5, QColor(Qt::transparent));
        painter.end();
        return new QCursor(pixmap, kCenter, kCenter);
    }();
    return *cursor;
}

//! 回転中のカーソル(§5.1「回転: 回転を示すカーソル」)。
//!
//! Qt には回転を示す形が無い。閉じた手で代用していたので、
//! パンと軌道回転が手元で見分けられなかった。V1 の十字と同じやり方で描く。
//! QApplication を畳んだ後に落ちないよう、わざとポインタで持って解放しない。
QCursor V2Viewport::RotateCursor()
{
    static const QCursor* cursor = [] {
        constexpr int kSize = 32;
        constexpr double kCenter = kSize / 2.0;
        QPixmap pixmap(kSize, kSize);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing, true);
        // 白フチ → 本体の順で2度描く。どんな背景でも輪郭が残る。
        for (int pass = 0; pass < 2; ++pass) {
            const QColor color = pass == 0 ? QColor(255, 255, 255, 235)
                                           : QColor(20, 46, 56, 255);
            painter.setPen(QPen(color, pass == 0 ? 4.0 : 2.0));
            painter.setBrush(Qt::NoBrush);
            // 三方だけの円。開けておかないと、ただの丸に見える。
            painter.drawArc(QRectF(5.0, 5.0, kSize - 10.0, kSize - 10.0), 30 * 16,
                280 * 16);
            // 矢の頭。円の終わりに付ける。
            painter.setBrush(QBrush(color));
            const QPointF tip[3] = {
                QPointF(kCenter + 9.0, 3.0),
                QPointF(kCenter + 2.0, 9.0),
                QPointF(kCenter + 11.0, 11.0),
            };
            painter.drawPolygon(tip, 3);
        }
        painter.end();
        return new QCursor(pixmap, static_cast<int>(kCenter), static_cast<int>(kCenter));
    }();
    return *cursor;
}

//! いまの様子を core へ渡す形にまとめる。
kachakacha::v2::app::PointerCursorContext V2Viewport::CursorContextNow() const
{
    kachakacha::v2::app::PointerCursorContext context;
    context.panning = panning_ && !orbiting_;
    context.orbiting = orbiting_;
    context.draggingBody = bodyDrag_.active;
    context.draggingControlPoint = controlDrag_.active;
    context.draggingViewGadget = gadgetDrag_.has_value() || cubeDrag_.active;
    context.overViewGadget = gadgetHoverIndex_.has_value() || cubeHoverZone_.has_value();
    // 薄く出ている(作業平面の外の)線の上は、押しても拾えない。
    // 拾えないことは、押してみるまで分からないと困る(§5.1「禁止対象」)。
    context.overForbidden = hoverOffPlane_&&!V2ToolSelection::Active(*this);
    const auto tool = session_->CurrentTool();
    // 押すと作図点が置かれる道具かどうか。選択と測るは点を置かない。
    context.placingPoints = !V2ToolSelection::Active(*this)&&tool != kachakacha::v2::modeling::DrawingTool::Select
        && tool != kachakacha::v2::modeling::DrawingTool::Measure;
    return context;
}

void V2Viewport::RefreshCursorShape()
{
    // 形の決め方は core(app/PointerCursor)にある。ここは Qt へ写すだけ。
    // §5.1「クリック可能な通常形状に指カーソルを使わない」。
    // 以前は線や形の上で指にしていた。指は「別の場所へ行く」印であって、
    // 図形の印ではない。図形の上に来たことは Hover の強調で伝える。
    using kachakacha::v2::app::CursorShape;
    // どの道具で作り直したかを覚える。診断がここを見て、
    // 「道具を替えたのにカーソルを作り直していない」を見つける。
    cursorTool_ = session_->CurrentTool();
    const CursorShape shape = kachakacha::v2::app::ChooseCursorShape(CursorContextNow());
    drawingCursor_ = shape == CursorShape::Cross;
    switch (shape) {
    case CursorShape::ClosedHand:
        setCursor(Qt::ClosedHandCursor);
        return;
    case CursorShape::OpenHand:
        setCursor(Qt::OpenHandCursor);
        return;
    case CursorShape::Rotate:
        setCursor(RotateCursor());
        return;
    case CursorShape::Move:
        setCursor(Qt::SizeAllCursor);
        return;
    case CursorShape::Forbidden:
        setCursor(Qt::ForbiddenCursor);
        return;
    case CursorShape::Cross:
        setCursor(DrawingCrossCursor());
        return;
    case CursorShape::Arrow:
        break;
    }
    setCursor(Qt::ArrowCursor);
}

void V2Viewport::SetContextMenuCallback(
    std::function<std::optional<int>(const QPoint&, const std::vector<QString>&)> callback)
{
    contextMenu_ = std::move(callback);
}

std::vector<QString> V2Viewport::CandidateLabels() const
{
    const auto& snapshot = session_->GetDocument().Snapshot();
    std::vector<QString> labels;
    labels.reserve(cycle_.candidates.size());
    for (const auto& candidate : cycle_.candidates) {
        // 名前は文書のものをそのまま出す。画面で付け直すと、一覧と食い違う。
        const auto* entity = session_->GetDocument().FindEntity(candidate.entityId);
        const QString name = (entity != nullptr && !entity->displayName.empty())
            ? QString::fromStdString(entity->displayName)
            : QStringLiteral("名前のないもの");
        QString label = name + QStringLiteral(" / ")
            + QString::fromUtf8(CandidateKindNameJa(candidate.kind));
        if(!candidate.segmentId.IsNil()) {
            int ordinal=0;
            for(const auto& curve:session_->Scene().curves)if(curve.entityId==candidate.entityId) {
                ++ordinal;if(curve.segmentId!=candidate.segmentId)continue;
                label+=QStringLiteral(" 区間%1").arg(ordinal);break;
            }
        }
        // 所属するまとまりも出す(ui-workflows.md §3.2)。
        // 同じ名前の物が別のまとまりにあるとき、これが無いと見分けられない。
        if (entity != nullptr && entity->groupId.has_value()) {
            for (const auto& group : snapshot.groups) {
                if (group.id == *entity->groupId && !group.displayName.empty()) {
                    label += QStringLiteral(" (")
                        + QString::fromStdString(group.displayName) + QStringLiteral(")");
                    break;
                }
            }
        }
        labels.push_back(label);
    }
    // 同じ見出しになったものへ通し番号を足す。同じ名前の物体も、
    // 同じ物体の別の線分・別の面も、番号が無いと一覧の上で区別できない。
    std::map<QString, int> total;
    for (const QString& label : labels) {
        ++total[label];
    }
    std::map<QString, int> seen;
    for (QString& label : labels) {
        if (total[label] < 2) {
            continue;
        }
        const int order = ++seen[label];
        label += QStringLiteral(" #") + QString::number(order);
    }
    return labels;
}

bool V2Viewport::SelectCandidate(std::size_t index, Qt::KeyboardModifiers modifiers)
{
    if (index >= cycle_.candidates.size()) {
        return false;
    }
    // 出している候補もそこへ移す。移さないと、献立で選んだものと
    // 次のクリックで選ばれるものが食い違う。
    cycle_.index = index;
    SyncHoverWithCandidate();
    if (PointInputActive()) {
        AdoptPointTarget();HoverAt(cursorPosition_);return true;
    }
    auto picked = CurrentCandidate();
    if(ReferencePickPending()&&!V2ToolSelection::Active(*this)) {
        if(picked&&elementPickHandler_)return AcceptElementPick(*picked);
        if(picked&&referencePickHandler_) {
            auto handler=std::move(referencePickHandler_);referencePickIds_.clear();ForgetPickCycle();
            handler(picked->entityId);update();return true;
        }
        return false;
    }
    picked=AsSolidIfProfileTaken(picked);
    lastToolPick_=toolPickToggle_&&picked?std::optional{picked->entityId}:std::nullopt;
    lastToolPickPoint_=toolPickToggle_&&picked?std::optional{picked->hitPoint}:std::nullopt;
    using namespace kachakacha::v2;
    const bool addPoint = picked && picked->kind == app::SelectionElementKind::Vertex
        && session_->CurrentTool() == modeling::DrawingTool::Select && !toolPickActive_
        && modifiers.testFlag(Qt::ControlModifier);
    const auto mode = ModeForTogglePick(picked, ModeForToolPick(picked,
        addPoint ? app::SelectionMode::Toggle : app::SelectionMode::Replace));
    const bool smooth=V2UseLogicalCurvePicks(*this,*session_);
    SetSelection(smooth?V2ApplySmoothCurvePick(*this,*session_,selection_,picked,mode)
        :kachakacha::v2::app::ApplySelection(selection_,picked,mode));
    ReportSelectionCount();
    update();
    return true;
}

bool V2Viewport::PreviewCandidate(std::size_t index)
{
    if(index>=cycle_.candidates.size())return false;
    cycle_.index=index;SyncHoverWithCandidate();update();return true;
}

bool V2Viewport::StepBackInputPoint()
{
    if (!session_->UndoLastPoint()) return false;
    DiscardHoverState();
    SyncCursorInputWithTool(false, false);
    RefreshHoverInPlace();
    status_ = "1点戻しました。";
    if (statusCallback_) statusCallback_(status_);
    update();
    return true;
}

void V2Viewport::PressRightWithoutMoving()
{
    // 場所を渡されなければ、最後にカーソルがあった場所で同じことをする。
    PressRightWithoutMoving(cursorPosition_, QApplication::keyboardModifiers());
}

void V2Viewport::PressRightWithoutMoving(const QPointF& position, Qt::KeyboardModifiers modifiers)
{
    if (!contextMenu_) return;
    cursorPosition_=position;
    // Right-click never commits, cancels or clears inputs by itself.
    // Every tool uses the same contextual actions and candidate chooser.
    RefreshPickCycle(position);
    const bool selecting = session_->CurrentTool()
        == kachakacha::v2::modeling::DrawingTool::Select || toolPickActive_ || ReferencePickPending()
        || V2DrawingSelection::CanSelect(*session_,*this) || PointInputActive();
    const auto previousIndex=cycle_.index;
    const auto previousCandidates=cycle_.candidates;
    const auto labels = selecting && cycle_.candidates.size() >= 2
        ? CandidateLabels() : std::vector<QString>{};
    const bool offeredPoint = AppendOrdinaryPointCandidate(position);
    const QScopedValueRollback pointChoice(ordinaryCurvePointCandidate_,
        offeredPoint ? std::optional{previousCandidates.size()} : std::nullopt);
    const QScopedValueRollback<bool> menuOpen(candidateMenuOpen_,true);
    const auto chosen = contextMenu_(mapToGlobal(position.toPoint()), labels);
    if (chosen.has_value() && *chosen >= 0) {
        (void)SelectCandidate(static_cast<std::size_t>(*chosen), modifiers);
        if(!PointInputActive()&&V2DrawingSelection::CanSelect(*session_,*this))V2DrawingSelection::Of(*this).Select();
    } else if ((offeredPoint && cycle_.candidates.size() == previousCandidates.size() + 1)
        || SameCandidateOrder(previousCandidates, cycle_.candidates)) {
        cycle_.candidates = previousCandidates;
        cycle_.index=previousIndex;SyncHoverWithCandidate();update();
    }
}

bool V2Viewport::BeginBodyDrag(const QPointF& position)
{
    using kachakacha::v2::geometry::ScreenPoint;
    bodyDrag_ = BodyDrag{};
    if (toolPickActive_ || PickPending()
        || session_->CurrentTool() != kachakacha::v2::modeling::DrawingTool::Select) {
        return false;
    }
    const ScreenPoint pointer{position.x(), position.y()};
    const auto& tolerance = session_->GetDocument().Snapshot().settings.tolerance;
    if (!kachakacha::v2::app::PointerGrabsSelection(session_->Scene(), selection_,
            mapping_, pointer, tolerance)) {
        return false;
    }
    // 掴んだ位置は作業平面の上で読む。画面の px のままだと、
    // 視点を回したときにどれだけ動いたのかが決まらない。
    const auto onPlane = mapping_.UnprojectOntoPlane(pointer, workPlane_.origin,
        workPlane_.normal);
    if (!onPlane.has_value()) {
        return false;
    }
    bodyDrag_.active = true;
    bodyDrag_.startPx = position;
    bodyDrag_.startPoint = *onPlane;
    bodyDrag_.gesture.Begin(pointer);
    RefreshCursorShape();
    return true;
}

void V2Viewport::DragBody(const QPointF& position)
{
    using kachakacha::v2::geometry::ScreenPoint;
    if (!bodyDrag_.active) {
        return;
    }
    (void)bodyDrag_.gesture.Update(ScreenPoint{position.x(), position.y()});
    if (!bodyDrag_.gesture.IsDrag()) {
        // まだ「押しただけ」である。ここで先に進むと、選ぼうとして
        // 1px 手が揺れただけで、掴んだ物が画面の上を滑って見える。
        // 門を越えるまでは、仮の見せかけも作らない(UI-P1-008)。
        return;
    }
    const auto onPlane = mapping_.UnprojectOntoPlane(
        ScreenPoint{position.x(), position.y()}, workPlane_.origin, workPlane_.normal);
    if (!onPlane.has_value()) {
        return;
    }
    kachakacha::v2::geometry::Vector3 target = *onPlane;
    if (axisConstrainedByKey_) {
        // Shift を押していれば、掴んだ場所から水平・垂直へ寄せる。作図と同じ扱い。
        target = kachakacha::v2::modeling::ApplyAxisConstraint(
            kachakacha::v2::modeling::DrawingTool::Move, workPlane_,
            bodyDrag_.startPoint, target);
    }
    bodyDrag_.delta = kachakacha::v2::app::DragDelta(bodyDrag_.startPoint, target);
    if (statusCallback_) {
        status_ = "移動中: " + std::to_string(
            std::round(bodyDrag_.delta.Length() * 100.0) / 100.0) + "mm";
        statusCallback_(status_);
    }
    update();
}

bool V2Viewport::ReleaseBodyDrag(const QPointF& position)
{
    if (!bodyDrag_.active) {
        return false;
    }
    DragBody(position);
    const bool moved = bodyDrag_.gesture.Release(
        kachakacha::v2::geometry::ScreenPoint{position.x(), position.y()})
        == kachakacha::v2::app::PointerGesture::Drag;
    const auto delta = bodyDrag_.delta;
    bodyDrag_ = BodyDrag{};
    RefreshCursorShape();
    update();
    if (!moved) {
        // 押しただけ。0mm 動かしたことにはしない。
        return false;
    }
    if (!transform_) {
        return false;
    }
    kachakacha::v2::modeling::TransformPlan plan;
    plan.kind = kachakacha::v2::modeling::TransformKind::Move;
    plan.vectorArgument = delta;
    plan.keepsSource = false;
    plan.summaryJa = "移動: " + std::to_string(
        std::round(delta.Length() * 100.0) / 100.0) + "mm";
    transform_(plan);
    return true;
}

void V2Viewport::SetControlPointCallback(
    std::function<void(kachakacha::v2::base::EntityId, kachakacha::v2::base::SegmentId,
        const kachakacha::v2::geometry::CurveSegment&)> callback)
{
    controlPointChanged_ = std::move(callback);
}

bool V2Viewport::BeginControlPointDrag(const QPointF& position)
{
    using kachakacha::v2::geometry::ScreenPoint;
    controlDrag_ = ControlDrag{};
    if (toolPickActive_ || PickPending()
        || session_->CurrentTool() != kachakacha::v2::modeling::DrawingTool::Select) {
        return false;
    }
    const auto found = kachakacha::v2::app::PickControlPoint(session_->Scene(),
        selection_, mapping_, ScreenPoint{position.x(), position.y()});
    if (!found.has_value()) {
        return false;
    }
    controlDrag_.active = true;
    controlDrag_.startPx = position;
    controlDrag_.handle = *found;
    controlDrag_.gesture.Begin(ScreenPoint{position.x(), position.y()});
    status_ = std::string(found->labelJa) + " を掴みました。";
    if (statusCallback_) {
        statusCallback_(status_);
    }
    RefreshCursorShape();
    return true;
}

void V2Viewport::DragControlPoint(const QPointF& position)
{
    using kachakacha::v2::geometry::ScreenPoint;
    if (!controlDrag_.active) {
        return;
    }
    (void)controlDrag_.gesture.Update(ScreenPoint{position.x(), position.y()});
    if (!controlDrag_.gesture.IsDrag()) {
        // 掴んだだけ。門を越えるまでは形を作り直さない。
        return;
    }
    const auto onPlane = mapping_.UnprojectOntoPlane(
        ScreenPoint{position.x(), position.y()}, workPlane_.origin, workPlane_.normal);
    if (!onPlane.has_value()) {
        return;
    }
    // 掴んでいる曲線を場面から探し直す。持ち歩くと、途中で文書が変わったときに古くなる。
    for (const auto& curve : session_->Scene().curves) {
        if (curve.segmentId != controlDrag_.handle.segmentId) {
            continue;
        }
        auto moved = kachakacha::v2::geometry::WithControlPointMoved(curve.segment,
            controlDrag_.handle.index, *onPlane);
        if (moved.HasValue()) {
            controlDrag_.preview = moved.Value();
        } else if (!moved.Diagnostics().empty()) {
            // つぶれる位置では形を作らない。前の形のまま出して、理由を言う。
            status_ = moved.FirstSummaryJa();
            if (statusCallback_) {
                statusCallback_(status_);
            }
        }
        break;
    }
    update();
}

bool V2Viewport::ReleaseControlPointDrag(const QPointF& position)
{
    if (!controlDrag_.active) {
        return false;
    }
    DragControlPoint(position);
    const bool moved = controlDrag_.gesture.Release(
        kachakacha::v2::geometry::ScreenPoint{position.x(), position.y()})
        == kachakacha::v2::app::PointerGesture::Drag;
    const auto handle = controlDrag_.handle;
    const auto preview = controlDrag_.preview;
    controlDrag_ = ControlDrag{};
    RefreshCursorShape();
    update();
    if (!moved || !preview.has_value() || !controlPointChanged_) {
        // 掴んだだけ。形が変わっていないなら文書へ入れない。
        return false;
    }
    controlPointChanged_(handle.entityId, handle.segmentId, *preview);
    return true;
}

//! 塗った形(立体・面)を画面の点で、手前から順に拾う(棚卸し A-2)。
//!
//! 見えているのに掴めない、をなくすためのもの。判断は core(modeling/CollectMeshHits)。
//! 手前から並ぶので、Alt+クリックと Tab はこの並びのまま奥へ進める。
std::vector<kachakacha::v2::app::PickCandidate> V2Viewport::CollectShapeCandidatesAt(
    const QPointF& position) const
{
    using kachakacha::v2::geometry::ScreenPoint;
    std::vector<kachakacha::v2::app::PickCandidate> candidates;
    if (pickMeshes_.empty() || !display_.shapesVisible) {
        return candidates;
    }
    if(hoverPickReuse_&&position==cursorPosition_&&hoverShapeCandidates_)return *hoverShapeCandidates_;
    const auto ray = mapping_.RayThrough(ScreenPoint{position.x(), position.y()});
    if (!ray.has_value()) {
        return candidates;
    }
    // 面ごとに1つ拾う。面を選べないと、押し引き(EX-02)が始められない。
    // 三角形ごとに出すと、1枚の面が何十もの候補になって Tab が回らない。
    ++interactionMetrics_.meshTraversals;
    const auto hits = kachakacha::v2::modeling::CollectFaceHits(pickMeshes_, ray->origin,
        ray->direction);
    candidates.reserve(hits.size());
    for (const auto& hit : hits) {
        if (hit.shapeIndex >= shapeViews_.size()) {
            continue;
        }
        kachakacha::v2::app::PickCandidate candidate;
        candidate.entityId = shapeViews_[hit.shapeIndex].entityId;
        if (!EntityShown(candidate.entityId)) continue;
        // 面の番号が付いていれば面として拾う。付いていなければ物体のまま。
        candidate.kind = hit.faceIndex == kachakacha::v2::modeling::kNoFaceIndex
            ? kachakacha::v2::app::SelectionElementKind::Object
            : kachakacha::v2::app::SelectionElementKind::Face;
        if (hit.faceIndex != kachakacha::v2::modeling::kNoFaceIndex) {
            // 押し引き(EX-02)で、この面の縁を取り出すために番号を持つ。
            // その場限りの値である。保存はしない。
            candidate.pickedFaceIndex = hit.faceIndex;
        }
        candidate.hitPoint = hit.point;
        // 形には線の番号が無い。距離は画面上の px ではなく目からの mm である。
        // 形どうしの前後を決めるためだけに使い、線の px と比べない。
        candidate.distancePx = hit.distanceMm;
        candidates.push_back(candidate);
    }
    if(hoverPickReuse_&&position==cursorPosition_)hoverShapeCandidates_=candidates;
    return candidates;
}

std::vector<kachakacha::v2::app::PickCandidate> V2Viewport::CollectBoxShapeCandidates(
    const kachakacha::v2::app::BoxSelection& request) const
{
    std::vector<kachakacha::v2::app::PickCandidate> candidates;
    if (!display_.shapesVisible) {
        return candidates;
    }
    for (const auto& shape : shapeViews_) {
        // 数えるのは稜線だけにする。三角形の網まで見ると、面の内側の継ぎ目が
        // 「触れた」を作ってしまい、塗りの中を少しかすめただけで選ばれる。
        kachakacha::v2::app::BoxReach reach;
        for (const auto& edge : shape.mesh.edges) {
            kachakacha::v2::app::AccumulateBoxReach(reach, request.box, mapping_, edge);
        }
        if (!reach.Taken(request.kind)) {
            continue;
        }
        kachakacha::v2::app::PickCandidate candidate;
        candidate.entityId = shape.entityId;
        candidate.kind = kachakacha::v2::app::SelectionElementKind::Object;
        if (reach.hitPoint.has_value()) {
            candidate.hitPoint = *reach.hitPoint;
        }
        candidates.push_back(candidate);
    }
    return candidates;
}

kachakacha::v2::app::SelectionMode V2Viewport::SelectionModeFor(
    Qt::KeyboardModifiers modifiers)
{
    // Ctrl だけが選択の追加・解除。Shift は作図拘束、Alt は奥候補へ予約する。
    return (modifiers & Qt::ControlModifier) != 0
        ? kachakacha::v2::app::SelectionMode::Toggle
        : kachakacha::v2::app::SelectionMode::Replace;
}

void V2Viewport::BeginBoxSelect(const QPointF& position, Qt::KeyboardModifiers modifiers)
{
    boxSelect_ = BoxSelect{};
    boxSelect_.active = true;
    boxSelect_.startPx = position;
    boxSelect_.currentPx = position;
    // 押した時点の選択を覚える。離すときはここから当て直す。
    boxSelect_.selectionAtPress = selection_;
    boxSelect_.modifiers = modifiers;
    boxSelect_.gesture.Begin(
        kachakacha::v2::geometry::ScreenPoint{position.x(), position.y()});
}

void V2Viewport::DragBoxSelect(const QPointF& position)
{
    if (!boxSelect_.active) {
        return;
    }
    boxSelect_.currentPx = position;
    (void)boxSelect_.gesture.Update(
        kachakacha::v2::geometry::ScreenPoint{position.x(), position.y()});
    // 引いている間も「最後にカーソルがあった場所」は進める。
    // 止めると、離した直後の Tab が古い場所の候補を送る。
    cursorPosition_ = position;
    const auto kind = BoxSelectKind();
    // 離す前に、どちらの取り方になるのかを言う。向きで意味が変わることは
    // 引いている矩形を見るだけでは分からない。
    if (!kind.has_value()) {
        status_ = "矩形選択: あと少し引くと始まります。";
    } else if (*kind == kachakacha::v2::app::BoxSelectionKind::Contained) {
        status_ = "矩形選択(左から右): 完全に含まれるものだけを選びます。";
    } else {
        status_ = "矩形選択(右から左): 触れたものも選びます。";
    }
    if (statusCallback_) {
        statusCallback_(status_);
    }
    update();
}

QRectF V2Viewport::BoxSelectRect() const
{
    if (!boxSelect_.active) {
        return QRectF();
    }
    return QRectF(boxSelect_.startPx, boxSelect_.currentPx).normalized();
}

std::optional<kachakacha::v2::app::BoxSelectionKind> V2Viewport::BoxSelectKind() const
{
    using kachakacha::v2::geometry::ScreenPoint;
    if (!boxSelect_.active) {
        return std::nullopt;
    }
    if (!boxSelect_.gesture.IsDrag()) {
        return std::nullopt;   // まだ「押しただけ」。矩形として扱わない。
    }
    const ScreenPoint from{boxSelect_.startPx.x(), boxSelect_.startPx.y()};
    const ScreenPoint to{boxSelect_.currentPx.x(), boxSelect_.currentPx.y()};
    return kachakacha::v2::app::MakeBoxSelection(from, to).kind;
}

void V2Viewport::CancelBoxSelect()
{
    if (!boxSelect_.active) {
        return;
    }
    boxSelect_ = BoxSelect{};
    status_ = "矩形選択をやめました。";
    if (statusCallback_) {
        statusCallback_(status_);
    }
    update();
}

bool V2Viewport::ReleaseBoxSelect(const QPointF& position)
{
    using kachakacha::v2::app::BoxSelectionKind;
    using kachakacha::v2::geometry::ScreenPoint;
    if (!boxSelect_.active) {
        return false;
    }
    const ScreenPoint from{boxSelect_.startPx.x(), boxSelect_.startPx.y()};
    const ScreenPoint to{position.x(), position.y()};
    const auto base = boxSelect_.selectionAtPress;
    const auto mode = SelectionModeFor(boxSelect_.modifiers);
    // 引きずったかどうかは **道のり** で決める。離した場所だけを見ると、
    // 大きく引いてから押した場所へ戻して離したときに、
    // 引きずらなかったことになってしまう(UI-P1-008)。
    const bool dragged = boxSelect_.gesture.Release(to)
        == kachakacha::v2::app::PointerGesture::Drag;
    boxSelect_ = BoxSelect{};
    if (!dragged) {
        // 押しただけ。押した時点のクリック選択(SelectAt)をそのまま残す。
        update();
        return false;
    }
    cursorPosition_ = position;
    const auto request = kachakacha::v2::app::MakeBoxSelection(from, to);
    // 線と作図点は core が場面から集める。塗った形は画面が持つ網から集める。
    auto candidates = kachakacha::v2::app::CollectBoxPickCandidates(session_->Scene(),
        mapping_, request, session_->GetDocument().Snapshot().settings.tolerance,
        PickFocusNow());
    auto shapes = CollectBoxShapeCandidates(request);
    candidates.insert(candidates.end(), std::make_move_iterator(shapes.begin()),
        std::make_move_iterator(shapes.end()));
    std::erase_if(candidates,[this](const auto& c){return !EntityShown(c.entityId);});
    v2ui::FilterTransformCandidates(*session_,candidates,!V2ToolSelection::Active(*this)&&!ReferencePickPending());
    SetSelection(kachakacha::v2::app::ApplyBoxSelection(base, candidates, mode));
    // 離した場所の候補を集め直す。矩形の前の候補を出したままだと、
    // 次の Tab がどこの候補を送っているのか読めない。
    RefreshPickCycle(position);
    SyncHoverWithCandidate();
    status_ = std::string(request.kind == BoxSelectionKind::Contained
            ? "矩形に完全に含まれるものを選びました。選んでいるもの: "
            : "矩形に触れたものも選びました。選んでいるもの: ")
        + std::to_string(kachakacha::v2::app::SelectionItemCount(selection_)) + " 件";
    if (statusCallback_) {
        statusCallback_(status_);
    }
    update();
    return true;
}

std::optional<kachakacha::v2::app::PickCandidate> V2Viewport::PickShapeAt(
    const QPointF& position) const
{
    const auto candidates = CollectShapeCandidatesAt(position);
    return candidates.empty() ? std::nullopt
                              : std::optional<kachakacha::v2::app::PickCandidate>{
                                    candidates.front()};
}

//! 画面の1点で拾えるものを、優先順位の順に全部並べる。
//!
//! 順は ui-ux-integrated-spec §4.3 のとおり **点 → 線 → 形** とする。
//! 点と線の中の並びは core が決める(同順位は画面上の距離が近い順)。
//! 形をいちばん後ろに置くのは、線の上を押したのに塗りが勝つと、
//! 面の内側にある線が永久に掴めなくなるためである。
std::vector<kachakacha::v2::app::PickCandidate> V2Viewport::CollectCandidatesAt(
    const QPointF& position) const
{
    using kachakacha::v2::geometry::ScreenPoint;
    auto focus=PickFocusNow();
    const bool planePoint=PointInputActive() && !PickPending() && focus.drawing && focus.dimOffPlane;
    if (PointInputActive()) focus.dimOffPlane=false;
    auto candidates = kachakacha::v2::app::CollectPickCandidates(session_->Scene(), mapping_,
        ScreenPoint{position.x(), position.y()},
        session_->GetDocument().Snapshot().settings.tolerance, focus);
    if(planePoint)v2ui::KeepWorkPlanePointSources(candidates,session_->Scene(),mapping_,
        ScreenPoint{position.x(),position.y()},workPlane_,session_->GetDocument().Snapshot().settings.tolerance);
    if(sectionView_)std::erase_if(candidates,[this](const auto& c){
        const auto* e=session_->GetDocument().FindEntity(c.entityId);
        return e&&(e->kind==kachakacha::v2::domain::EntityKind::Part||e->kind==kachakacha::v2::domain::EntityKind::GuideSurface);
    }); // Section faces use clipped meshes; original native edges must not reappear on hover.
    if (!V2ToolSelection::Active(*this)&&session_->CurrentTool() == kachakacha::v2::modeling::DrawingTool::ChamferOrFilletPair) {
        std::erase_if(candidates, [](const auto& c) {
            return c.kind != kachakacha::v2::app::SelectionElementKind::Edge;
        });
        return candidates;
    }
    auto images = ImageCandidatesAt(position);
    candidates.insert(candidates.end(), images.begin(), images.end());
    auto shapes = CollectShapeCandidatesAt(position);
    candidates.insert(candidates.end(), std::make_move_iterator(shapes.begin()),
        std::make_move_iterator(shapes.end()));
    std::erase_if(candidates,[this](const auto& c){return !EntityShown(c.entityId);});
    v2ui::FilterTransformCandidates(*session_,candidates,!V2ToolSelection::Active(*this)&&!ReferencePickPending());
    if (ReferencePickPending()&&!V2ToolSelection::Active(*this)) {
        v2ui::AppendReferencePlaneCandidates(workPlaneViews_,mapping_,visibleWidthMm_,
            session_->GetDocument().Snapshot().settings.tolerance.edgePickPx,position,candidates);
        std::erase_if(candidates, [this](const auto& c) {
            if(!EntityShown(c.entityId))return true;
            if (elementPickFilter_) return !elementPickFilter_(c);
            return c.kind != kachakacha::v2::app::SelectionElementKind::Edge
                || std::find(referencePickIds_.begin(), referencePickIds_.end(), c.entityId) == referencePickIds_.end();
        });
    } else if (toolCandidateFilter_&&!V2ToolSelection::Active(*this)) {
        std::erase_if(candidates, [this](const auto& c) { return !toolCandidateFilter_(c); });
    }
    if (PointInputActive()) std::erase_if(candidates,[this](const auto& candidate) {
        if (!candidate.segmentId.IsNil()) return false;
        const auto* entity=session_->GetDocument().FindEntity(candidate.entityId);
        return !entity || entity->kind!=kachakacha::v2::domain::EntityKind::Point;
    });
    if(!PointInputActive()&&V2UseLogicalCurvePicks(*this,*session_))
        V2PickWholeSmoothCurves(*this,*session_,candidates);
    return SortCandidatesForSlot(std::move(candidates));
}

//! 道具が求めているスロットに合うものを前へ出す(§6)。
//!
//! ふだんの順は 点 → 線 → 形 で固定だった。面の上に線が載っていると線が
//! 先に取れるので、**面を押したいのに元の輪郭が選ばれていた。**
//!
//! **候補は捨てない。並べ替えるだけ。**捨てると「見えているのに掴めない」が
//! 起きる。Tab と右クリックの送りは、この並びのまま奥へ進む。
std::vector<kachakacha::v2::app::PickCandidate> V2Viewport::SortCandidatesForSlot(
    std::vector<kachakacha::v2::app::PickCandidate> candidates) const
{
    using kachakacha::v2::app::ExtrudeSlot;
    using kachakacha::v2::app::PickedKind;
    if (V2ToolSelection::Active(*this)||pickSlot_ == ExtrudeSlot::None || candidates.size() < 2) {
        return candidates;
    }
    const auto kindOf = [this](const kachakacha::v2::app::PickCandidate& candidate) {
        return PickedKindOf(candidate);
    };
    std::vector<kachakacha::v2::app::PickCandidate> fits;
    std::vector<kachakacha::v2::app::PickCandidate> rest;
    for (auto& candidate : candidates) {
        if (kachakacha::v2::app::PickFitsSlot(pickSlot_, kindOf(candidate))) {
            fits.push_back(std::move(candidate));
        } else {
            rest.push_back(std::move(candidate));
        }
    }
    fits.insert(fits.end(), std::make_move_iterator(rest.begin()),
        std::make_move_iterator(rest.end()));
    return fits;
}

//! 拾った面を、その面ではなく立体として受け直す(§5)。決まりは core にある。
std::optional<kachakacha::v2::app::PickCandidate> V2Viewport::AsSolidIfProfileTaken(
    const std::optional<kachakacha::v2::app::PickCandidate>& picked) const
{
    if (V2ToolSelection::Active(*this)||!picked.has_value()) {
        return picked;
    }
    std::vector<kachakacha::v2::app::PickedKind> already;
    already.reserve(selection_.ordered.size());
    for (const auto& ref : selection_.ordered) {
        kachakacha::v2::app::PickCandidate existing;
        existing.entityId = ref.entityId;
        existing.kind = ref.kind;
        already.push_back(PickedKindOf(existing));
    }
    const auto* entity = session_->GetDocument().FindEntity(picked->entityId);
    const bool target = toolPickActive_ && pickSlot_ == kachakacha::v2::app::ExtrudeSlot::Target
        && entity && entity->kind == kachakacha::v2::domain::EntityKind::Part;
    if (!target && !kachakacha::v2::app::FacePickMeansItsSolid(toolPickActive_, PickedKindOf(*picked), already)) {
        return picked;
    }
    kachakacha::v2::app::PickCandidate solid = *picked;
    solid.kind = kachakacha::v2::app::SelectionElementKind::Object;
    solid.subshapeKey.reset();
    solid.pickedFaceIndex.reset();
    return solid;
}

//! その候補が、押し出しから見て何に当たるか。
kachakacha::v2::app::PickedKind V2Viewport::PickedKindOf(
    const kachakacha::v2::app::PickCandidate& candidate) const
{
    using kachakacha::v2::app::PickedKind;
    if (candidate.kind == kachakacha::v2::app::SelectionElementKind::Face) {
        return PickedKind::SolidFace;
    }
    const auto* entity = session_->GetDocument().FindEntity(candidate.entityId);
    if (entity == nullptr) {
        return PickedKind::Other;
    }
    if (entity->kind == kachakacha::v2::domain::EntityKind::Part) {
        return PickedKind::Solid;
    }
    if (entity->kind != kachakacha::v2::domain::EntityKind::Wire) {
        return PickedKind::Other;
    }
    kachakacha::v2::app::SelectionSet one;
    one.entityIds.push_back(candidate.entityId);
    const auto curves = kachakacha::v2::app::SelectedCurves(one, session_->Scene());
    const bool closed = !curves.empty()
        && kachakacha::v2::geometry::SegmentsFormClosedLoop(curves,
            session_->GetDocument().Snapshot().settings.tolerance);
    return closed ? PickedKind::ClosedWire : PickedKind::OpenWire;
}

//! 道具が入力を待っている間、素のクリックをどう読むか(§5)。
//!
//! これまでは素のクリックが必ず選択を置き換えていた。立体を選んでから
//! 輪郭をクリックすると立体が外れるので、**Ctrl を知らないと押し出せなかった。**
//!
//! 道具が待っている間は、**役割が違うものは足す**。立体と輪郭は役割が違うので、
//! 立体を選んだあとに輪郭を素でクリックしても立体は残る。
//! 同じ役割のものは、これまでどおり置き換える(輪郭を選び直せる)。
//! Ctrl はそのまま「任意の複数選択」として残る。
//! 面を作っている間は、押すたびに入れる/外す。置き換えない。
kachakacha::v2::app::SelectionMode V2Viewport::ModeForToolPick(
    const std::optional<kachakacha::v2::app::PickCandidate>& picked,
    kachakacha::v2::app::SelectionMode mode) const
{
    using kachakacha::v2::app::PickedKind;
    using kachakacha::v2::app::SelectionMode;
    if (V2ToolSelection::Active(*this)||mode != SelectionMode::Replace || !picked.has_value()) {
        return mode;
    }
    // A profile can contain many independent wires (including holes). Keep
    // normal boundary clicks additive/removable after a preview is available.
    const auto kind = PickedKindOf(*picked);
    if (toolPickActive_ && profileRegionPicking_ && !profileRegionWiresFirst_
        && pickSlot_ != kachakacha::v2::app::ExtrudeSlot::Target
        && (kind == PickedKind::OpenWire || kind == PickedKind::ClosedWire))
        return SelectionMode::Toggle;
    // 決まりは core にある。**スロットではなく「道具が動いているか」で決める。**
    // スロットは輪郭が入った時点で None になるので、それで判断すると
    // 次に相手の立体を押した瞬間に輪郭が消える。
    std::vector<PickedKind> already;
    already.reserve(selection_.ordered.size());
    for (const auto& ref : selection_.ordered) {
        kachakacha::v2::app::PickCandidate existing;
        existing.entityId = ref.entityId;
        existing.kind = ref.kind;
        already.push_back(PickedKindOf(existing));
    }
    return kachakacha::v2::app::PlainClickShouldAdd(toolPickActive_, kind,
               already)
        ? SelectionMode::Add
        : mode;
}

void V2Viewport::SetPickSlot(kachakacha::v2::app::ExtrudeSlot slot)
{
    if (pickSlot_ == slot) {
        return;
    }
    pickSlot_ = slot;
    // 並びが変わるので、出している候補の番号は先頭へ戻す。
    ForgetPickCycle();
}

std::optional<kachakacha::v2::app::PickCandidate> V2Viewport::CurrentCandidate() const
{
    if (cycle_.candidates.empty() || cycle_.index >= cycle_.candidates.size()) {
        return std::nullopt;
    }
    return cycle_.candidates[cycle_.index];
}

void V2Viewport::RefreshPickCycle(const QPointF& position)
{
    auto collected = CollectCandidatesAt(position);
    // 番号を持ち越すのは「同じ場所の、同じ並び」のときだけ。
    // どちらかが崩れたら先頭へ戻す。こうしないと、いくつ目を出しているのかが
    // カーソルを動かすたびに変わり、Tab の結果が読めなくなる。
    const double resetPx = session_->GetDocument().Snapshot().settings.tolerance
                               .displayPickPx;
    const bool sameSpot = cycle_.valid
        && std::hypot(position.x() - cycle_.anchorPx.x(),
               position.y() - cycle_.anchorPx.y()) <= resetPx;
    if (!sameSpot || !SameCandidateOrder(cycle_.candidates, collected)) {
        ReleasePointTarget();
        cycle_.anchorPx = position;
        cycle_.index = 0;
    }
    cycle_.candidates = std::move(collected);
    cycle_.valid = true;
    if (cycle_.index >= cycle_.candidates.size()) {
        cycle_.index = 0;
    }
}

void V2Viewport::ForgetPickCycle()
{
    ReleasePointTarget();
    hoverShapeCandidates_.reset();
    cycle_ = PickCycle{};
    hoverOffPlane_ = false;
    SyncHoverWithCandidate();
}

//! いまカーソルの下にあるものが「見えているのに掴めない」か(§5.1 の禁止対象)。
//!
//! 作図中は作業平面の外の線を薄くして、掴まないことにしている(PlaneFocus)。
//! 薄い線の上で押しても何も起きないので、押してみるまで理由が分からなかった。
//! 掴めないことはカーソルの形で先に言う。
//!
//! 拾えたときは調べない。調べるのは、絞った結果が空になったときだけである。
//! 毎回2度拾うと、線の多い文書でカーソルが重くなる。
void V2Viewport::RefreshForbiddenHover(const QPointF& position)
{
    using kachakacha::v2::geometry::ScreenPoint;
    hoverOffPlane_ = false;
    if (!cycle_.candidates.empty()) {
        return;   // 拾えた。禁止ではない。
    }
    const auto focus = PickFocusNow();
    if (!focus.drawing || !focus.dimOffPlane) {
        return;   // 絞っていない。空なのは、そこに何も無いからである。
    }
    // 絞りを外して拾い直す。ここで拾えるなら、絞りが弾いたということ。
    const auto loose = kachakacha::v2::app::PickCurve(session_->Scene(), mapping_,
        ScreenPoint{position.x(), position.y()},
        session_->GetDocument().Snapshot().settings.tolerance);
    hoverOffPlane_ = loose.has_value() && EntityShown(loose->entityId);
}

void V2Viewport::AdvanceCandidate(bool backward)
{
    const std::size_t count = cycle_.candidates.size();
    if (count == 0) {
        return;
    }
    cycle_.index = backward ? (cycle_.index + count - 1) % count
                            : (cycle_.index + 1) % count;
}

void V2Viewport::SyncHoverWithCandidate()
{
    const auto current = CurrentCandidate();
    const auto previous = hoveredEntityId_;
    const auto previousSegment = hoveredSegmentId_;
    const auto previousFace = hoveredFaceIndex_;
    hoveredEntityId_ = current.has_value() ? current->entityId
                                           : kachakacha::v2::base::EntityId{};
    hoveredSegmentId_ = current.has_value() ? current->segmentId
                                            : kachakacha::v2::base::SegmentId{};
    hoveredFaceIndex_ = current ? current->pickedFaceIndex : std::nullopt;
    if (previous != hoveredEntityId_ || previousFace != hoveredFaceIndex_) {
        if (previousFace || hoveredFaceIndex_) RefreshFaceRolePieces();
    }
    if (previous != hoveredEntityId_ || previousSegment != hoveredSegmentId_) {
        std::vector<kachakacha::v2::base::SegmentId> hoverSegments;
        if(current&&!ReferencePickPending()&&(V2ToolSelection::Active(*this)||toolPickActive_
            ||session_->CurrentTool()==kachakacha::v2::modeling::DrawingTool::Select))
            hoverSegments=V2SmoothCurvePickSegments(*this,*session_,*current);
        V2RenderSelectionOf(*this).UpdateHover(hoveredEntityId_,hoveredSegmentId_,hoverSegments);
        RefreshCursorShape();
    }
}

bool V2Viewport::CycleCandidate(bool backward)
{
    // 送る相手は、いまカーソルがあるところの候補。押していなくても送れる。
    RefreshPickCycle(cursorPosition_);
    if (cycle_.candidates.size() < 2) {
        return false;   // 重なっていない。送る先が無い。
    }
    AdvanceCandidate(backward);
    if (PointInputActive()) AdoptPointTarget();
    SyncHoverWithCandidate();
    if (PointInputActive()) HoverAt(cursorPosition_);
    // どれを出しているかを言う。強調だけでは、何個のうちの何番目かが読めない。
    const auto current = CurrentCandidate();
    status_ = std::string("候補 ") + std::to_string(cycle_.index + 1) + "/"
        + std::to_string(cycle_.candidates.size()) + "("
        + (current.has_value() ? CandidateKindNameJa(current->kind) : "なし")
        + ")。クリックで決まります。";
    if (statusCallback_) {
        statusCallback_(status_);
    }
    update();
    return true;
}

// ---------------------------------------------------------------------------
// マウスの便り。V2Viewport.cpp が行数の上限に近づいたのでこちらへ移した。
// 中身は移す前と同じで、クリックと引きずりの分け方だけ PointerGesture へ寄せた。
// ---------------------------------------------------------------------------

void V2Viewport::mouseMoveEvent(QMouseEvent* event)
{
    // A modal preview can consume the release; never continue a box without its button.
    if (boxSelect_.active && !(event->buttons() & Qt::LeftButton)) CancelBoxSelect();
    if (panning_ && !(event->buttons() & Qt::MiddleButton)) EndCameraDrag();
    // Shift はマウスの便りにも乗っているので、作図拘束へ反映する。
    // 一時スナップ解除の S は修飾キーではないため、キーイベントで保持する。
    SetAxisConstraintByKey((event->modifiers() & Qt::ShiftModifier) != 0);
    if (controlDrag_.active) {
        DragControlPoint(event->position());
        return;
    }
    if (bodyDrag_.active) {
        DragBody(event->position());
        return;
    }
    if (extrudeHandle_.dragging) {
        DragExtrude(event->position());
        return;
    }
    if (boxSelect_.active) {
        // 矩形を引いている。当たり判定もスナップも探さない。
        // 探すと、引いている途中に Hover が動いて、どこを囲っているのか読めなくなる。
        DragBoxSelect(event->position());
        return;
    }
    if (rightPressed_) {
        // 右で引きずってもカメラは1mmも動かさない(ui-ux-integrated-spec §5.2)。
        // 引きずったかどうかだけ覚えて、離すときに献立を出すか決める。
        (void)rightGesture_.Update(
            kachakacha::v2::geometry::ScreenPoint{event->position().x(),
                event->position().y()});
        return;
    }
    if (panning_) {
        const QPointF delta = event->position() - lastDragPosition_;
        if (orbiting_) {
            OrbitByPixels(delta.x(), delta.y());
        } else {
            PanByPixels(delta.x(), delta.y());
        }
        lastDragPosition_ = event->position();
        return;
    }
    if (gadgetDrag_.has_value()) {
        DragViewGadget(event->position());
        return;
    }
    if (cubeDrag_.active) {
        DragViewCube(event->position());
        return;
    }
    // 操作板の上に来たら光らせる。押せる場所が目で分かるようにする。
    // 見る順は押すときと同じ(ボタン → キューブ → 輪)。
    // 違う順で見ると、光る場所と実際に動く物が食い違う。
    const auto gadget = ViewGadgetAt(event->position());
    if (gadget.has_value() != gadgetHoverIndex_.has_value()
        || (gadget.has_value() && *gadget != *gadgetHoverIndex_)) {
        gadgetHoverIndex_ = gadget;
        update();
    }
    if (gadget.has_value()) {
        if (v2nav::KeepOperationHint(*this)) return;
        const auto layout = ViewGadgets();
        if (*gadget < layout.gadgets.size() && statusCallback_) {
            statusCallback_(kachakacha::v2::view::ViewGadgetTooltipJa(layout.gadgets[*gadget]));
        }
        return; // 操作板の上ではスナップを探さない。
    }
    const auto zone = ViewCubeZoneAtScreen(event->position());
    if (zone.has_value() != cubeHoverZone_.has_value()
        || (zone.has_value() && *zone != *cubeHoverZone_)) {
        cubeHoverZone_ = zone;
        update();
    }
    if (zone.has_value()) {
        return; // キューブの上ではスナップを探さない。
    }
    HoverAt(event->position());   // 窓への知らせは HoverAt が出す
}

void V2Viewport::mousePressEvent(QMouseEvent* event)
{
    setFocus();
    // 右ボタンはカメラへ割り当てない(ui-ux-integrated-spec §5.2)。
    // 押した場所だけ覚えて、離すときに「押しただけ」かどうかを決める。
    if (event->button() == Qt::RightButton) {
        // 左で掴んでいる最中・矩形を引いている最中は右を受けない。
        // 掴んだまま献立が出ると、どこで離したことになるのかが決まらない。
        if (controlDrag_.active || bodyDrag_.active || boxSelect_.active) {
            return;
        }
        rightPressed_ = true;
        rightGesture_.Begin(kachakacha::v2::geometry::ScreenPoint{event->position().x(),
            event->position().y()});
        return;
    }
    // 中ボタンは画面を動かす(V1同等)。Shift+中ボタンは軌道回転。
    // 押した時点では動かさず、引きずってから決める。
    if (event->button() == Qt::MiddleButton) {
        // 物を掴んでいる最中・矩形を引いている最中は、画面を動かさない(§5.2)。
        // 受けると、離したときにどちらの操作が終わったのか決まらない。
        if (controlDrag_.active || bodyDrag_.active || boxSelect_.active) {
            return;
        }
        panning_ = true;
        orbiting_ = (event->modifiers() & Qt::ShiftModifier) != 0;
        lastDragPosition_ = event->position();
        RefreshCursorShape();
        return;
    }
    // カメラ操作中は左押しでツール入力や選択を確定しない(§5.2)。
    if (panning_) {
        return;
    }
    const auto modifier = NavigatorModifier(event->modifiers());
    // 順は PressViewNavigator が持っている。ここで書き写さない。
    if (PressViewNavigator(event->position(), modifier) != ViewPress::None) {
        return;
    }
    if(event->button()==Qt::LeftButton&&!PickPending()&&!ReferencePickPending()&&V2ClickExtrudeGap(*this,event->position()))return;
    // A requested point owns the click, independently of the underlying tool.
    if(event->button()==Qt::LeftButton&&PickPending()&&!V2ToolSelection::Active(*this)) {
        ClickAt(event->position());return;
    }
    // Copy/Move targets are additive Ctrl picks, not temporary deletion inputs.
    if(v2ui::TransformTargetPick(*this,*session_,*event)){
        auto modifiers=event->modifiers()|Qt::ControlModifier;
        BeginBoxSelect(event->position(),modifiers);SelectAt(event->position(),modifiers);
        ReleasePointTarget();return;
    }
    // The visible navigator is in front of extrusion handles as well as model edges.
    // Ctrl is the active tool's additive selection. Enter scratch deletion only
    // through its explicit button; otherwise Ctrl silently disconnects all inputs.
    if(event->button()==Qt::LeftButton&&V2ToolSelection::Active(*this)){
        BeginBoxSelect(event->position(),event->modifiers());
        SelectAt(event->position(),event->modifiers());return;
    }
    if (!ReferencePickPending() && BeginExtrudeDrag(event->position())) return;
    if (ReferencePickPending()) {
        SelectAt(event->position(), event->modifiers());
        return;
    }
    if (event->button()==Qt::LeftButton && (event->modifiers()&Qt::ControlModifier)
        && V2DrawingSelection::CanSelect(*session_,*this)) {
        BeginBoxSelect(event->position(),event->modifiers());
        SelectAt(event->position(),event->modifiers());
        ReleasePointTarget(); // Preserve the highlighted Ctrl pick, then resume ordinary point snapping.
        V2DrawingSelection::Of(*this).Select();
        HoverAt(event->position());
        return;
    }
    if (session_->CurrentTool() == kachakacha::v2::modeling::DrawingTool::Select) {
        // 制御点 → 選んだ物、の順で掴む。順を逆にすると、
        // 制御点が線の上に乗っているので、いつまでも制御点を掴めない。
        if (event->modifiers() == Qt::NoModifier
            && BeginControlPointDrag(event->position())) {
            return;
        }
        // 選んでいる物の上を押したら、掴んだとみなす(V1同等)。
        // 引きずらずに離せば、ただの選び直しとして扱う。
        if (event->modifiers() == Qt::NoModifier && BeginBodyDrag(event->position())) {
            return;
        }
        // 押した瞬間は今までどおり1件を選ぶ。返りを離すまで待たせない。
        // 同時に矩形選択の構えへ入り、5px 以上引いて離したときだけ矩形として決める。
        // 構えるのを先にするのは、矩形が「押した時点の選択」から当て直すためである。
        if (event->button() == Qt::LeftButton && !PickPending()) {
            BeginBoxSelect(event->position(), event->modifiers());
        }
        SelectAt(event->position(), event->modifiers());
        return;
    }
    if (session_->CurrentTool() == kachakacha::v2::modeling::DrawingTool::Measure) {
        ClickForMeasure(event->position(), event->modifiers());
        return;
    }
    ClickAt(event->position());
}

void V2Viewport::mouseReleaseEvent(QMouseEvent* event)
{
    if (rightPressed_ && event->button() == Qt::RightButton) {
        const auto kind = rightGesture_.Release(
            kachakacha::v2::geometry::ScreenPoint{event->position().x(),
                event->position().y()});
        rightPressed_ = false;
        rightGesture_.Reset();
        // 引きずった後の解放では献立を出さない。出すと、画面をなぞっただけで
        // メニューが飛び出す。押しただけのときが右クリックである。
        if (kind == kachakacha::v2::app::PointerGesture::Click) {
            PressRightWithoutMoving(event->position(), event->modifiers());
        }
        return;
    }
    if (extrudeHandle_.dragging) {
        if (event->button() != Qt::LeftButton) {
            return;
        }
        DragExtrude(event->position());
        extrudeHandle_.dragging = false;
        return;
    }
    // 掴みを終えるのは、掴み始めた左ボタンだけである。
    // ボタンを見ないでいたころ、掴んでいる最中に中ボタンを押して離すと、
    // そこで移動が確定していた(§5.2「カメラ操作中に誤確定しない」)。
    if (controlDrag_.active) {
        if (event->button() == Qt::LeftButton) {
            (void)ReleaseControlPointDrag(event->position());
        }
        return;
    }
    if (bodyDrag_.active) {
        if (event->button() != Qt::LeftButton) {
            return;
        }
        // 引きずっていなければ選び直しになる。掴んだ場所で選び直す。
        if (!ReleaseBodyDrag(event->position())) {
            SelectAt(event->position(), event->modifiers());
        }
        return;
    }
    if (boxSelect_.active && event->button() == Qt::LeftButton) {
        // 引きずっていなければ何もしない。押した時点の選択がそのまま残る。
        (void)ReleaseBoxSelect(event->position());
        return;
    }
    if (panning_) {
        if (event->button() != Qt::MiddleButton) {
            return;   // 画面を動かし終えるのは中ボタンだけ。
        }
        EndCameraDrag();
        return;
    }
    if (gadgetDrag_.has_value()) {
        ReleaseViewGadget(event->position());
        if (statusCallback_ && !viewMessage_.empty()) {
            statusCallback_(viewMessage_);
        }
        return;
    }
    if (cubeDrag_.active) {
        ReleaseViewCube(event->position());
        if (statusCallback_ && !viewMessage_.empty()) {
            statusCallback_(viewMessage_);
        }
        return;
    }
    QWidget::mouseReleaseEvent(event);
}
