#include <QVariant>
//! 視点の操作板(V1同等)。V2Viewport の一部だが、ファイルを分ける。
//!
//! 1ファイル1500行の決まりがあり、Viewport 本体はもう一杯である。
//! 操作板は「輪と矢印を並べて、押されたら core へ渡す」だけの塊なので、
//! ここへ切り出しても本体の読みやすさは落ちない。

#include "V2Viewport.h"

#include <QColor>
#include <QFont>
#include <QLineF>
#include <QPainter>
#include <QPen>
#include <QPointF>
#include <QPolygonF>
#include <QRectF>
#include <QString>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

namespace {

//! これ以上動かしたら「引きずった」とみなす。V2Viewport.cpp と同じ値にする。
//! 別の値にすると、キューブと操作板で押した感じが変わってしまう。
constexpr double kGadgetDragThresholdPx = 3.0;

void CompactNavigator(kachakacha::v2::view::ViewGadgetLayout& layout,QPointF center,bool compact)
{
    using namespace kachakacha::v2::view;
    const double x=center.x(),y=center.y();
    layout.cubeXPx=x-44;layout.cubeYPx=y-44;layout.cubeSizePx=88;
    for (auto& button : layout.gadgets) {
        if (button.kind == ViewGadgetKind::AxisRing) continue;
        double dx=0,dy=0,w=30,h=28;
        if(button.kind==ViewGadgetKind::Home){dx=-78;dy=-110;w=32;}
        if(button.kind==ViewGadgetKind::Roll){dx=button.direction==ViewGadgetDirection::Positive?-38:8;dy=-110;}
        if (button.kind == ViewGadgetKind::AlignSelection || button.kind == ViewGadgetKind::AlignHorizontal) {
            dx = button.xPx - x;
            dy = 102;
            w = button.widthPx;
        }
        if(button.kind==ViewGadgetKind::Orbit) {
            const bool vertical=button.direction==ViewGadgetDirection::Up||button.direction==ViewGadgetDirection::Down;
            dx=vertical?90:(button.direction==ViewGadgetDirection::Left?-58:8);
            dy=vertical?(button.direction==ViewGadgetDirection::Up?-58:8):74;
            w=vertical?28:50;h=vertical?50:28;
        }
        if (dy == -110) { dy = compact ? -120 : -125; h = compact ? 24 : 28; }
        if (dy == 102) { dy = compact ? 95 : 125; h = compact ? 25 : 28; }
        if (dx == 90) { dx = 95; w = compact ? 20 : 28; }
        if (dy == 74) {
            if (compact) {
                dy = -120; h = 24; w = 32;
                dx = button.direction == ViewGadgetDirection::Left ? 45 : 81;
            } else dy = 95;
        }
        button.xPx=x+dx;button.yPx=y+dy;button.widthPx=w;button.heightPx=h;
    }
    layout.xPx=x-95;layout.yPx=y-(compact?120:125);layout.widthPx=compact?210:218;layout.heightPx=compact?240:278;
}

} // namespace

QPointF V2Viewport::NavigatorCenter() const
{
    // 操作板の中心。右上に置く。ここから先の場所は全部 core が決める。
    // 画面側で別に持つと、寄せたときにずれる。
    return QPointF(static_cast<double>(width()) - 118.0, 104.0);
}

kachakacha::v2::view::ViewGadgetLayout V2Viewport::ViewGadgets() const
{
    const QPointF center = NavigatorCenter();
    auto layout = kachakacha::v2::view::BuildViewGadgets(center.x(), center.y(),
        kachakacha::v2::view::kNavigatorScalePx, orientation_);
    // With both docks open the lower orbit buttons can cover the exact
    // drawing centre. Use the compact top row in this range as well.
    const bool narrow = width() < 440 && height() < 560;
    if (!layout.gadgets.empty()) CompactNavigator(layout,center,narrow || height()<278 || width()<218);
    // はみ出していたら寄せる。入らなければ空にして、出さない判断をここで済ませる。
    if (!kachakacha::v2::view::FitViewGadgetsIntoScreen(layout,
            static_cast<double>(width()), static_cast<double>(height()))) {
        return kachakacha::v2::view::ViewGadgetLayout{};
    }
    return layout;
}

std::optional<std::size_t> V2Viewport::ViewGadgetAt(const QPointF& position) const
{
    return kachakacha::v2::view::ViewGadgetAtScreen(ViewGadgets(), position.x(),
        position.y());
}

std::optional<std::size_t> V2Viewport::ViewButtonAt(const QPointF& position) const
{
    return kachakacha::v2::view::ViewButtonAtScreen(ViewGadgets(), position.x(),
        position.y());
}

std::optional<std::size_t> V2Viewport::ViewRingAt(const QPointF& position) const
{
    return kachakacha::v2::view::ViewRingAtScreen(ViewGadgets(), position.x(),
        position.y());
}

void V2Viewport::SetViewAlignmentCallback(std::function<void(std::string_view)> callback)
{
    viewAlignmentCallback_ = std::move(callback);
}

bool V2Viewport::PressViewGadgetIndex(const QPointF& position,
    const std::optional<std::size_t>& index,
    kachakacha::v2::view::AxisArrowModifier modifier)
{
    if (!index.has_value()) {
        return false;
    }
    ViewGadgetDrag drag;
    drag.index = *index;
    drag.pressPosition = position;
    drag.orientationAtPress = orientation_;
    drag.modifier = modifier;
    gadgetDrag_ = drag;
    return true;
}

bool V2Viewport::PressViewGadget(const QPointF& position,
    kachakacha::v2::view::AxisArrowModifier modifier)
{
    return PressViewGadgetIndex(position, ViewGadgetAt(position), modifier);
}

bool V2Viewport::PressViewButton(const QPointF& position,
    kachakacha::v2::view::AxisArrowModifier modifier)
{
    return PressViewGadgetIndex(position, ViewButtonAt(position), modifier);
}

V2Viewport::ViewPress V2Viewport::PressViewNavigator(const QPointF& position,
    kachakacha::v2::view::AxisArrowModifier modifier)
{
    if (PressViewButton(position, modifier)) {
        return ViewPress::Button;
    }
    if (PressViewCube(position)) {
        return ViewPress::Cube;
    }
    if (PressViewRing(position, modifier)) {
        return ViewPress::Ring;
    }
    return ViewPress::None;
}

bool V2Viewport::PressViewRing(const QPointF& position,
    kachakacha::v2::view::AxisArrowModifier modifier)
{
    return PressViewGadgetIndex(position, ViewRingAt(position), modifier);
}

void V2Viewport::DragViewGadget(const QPointF& position)
{
    if (!gadgetDrag_.has_value()) {
        return;
    }
    const auto layout = ViewGadgets();
    if (gadgetDrag_->index >= layout.gadgets.size()) {
        return;
    }
    const kachakacha::v2::view::ViewGadget& gadget = layout.gadgets[gadgetDrag_->index];
    // 引きずって回せるのは、回すための部品だけである。
    // 家や「選択に正対」は引きずっても何も起きない。
    if (gadget.kind != kachakacha::v2::view::ViewGadgetKind::AxisRing
        && gadget.kind != kachakacha::v2::view::ViewGadgetKind::Orbit
        && gadget.kind != kachakacha::v2::view::ViewGadgetKind::Roll) {
        if(QLineF(gadgetDrag_->pressPosition,position).length()>kGadgetDragThresholdPx)gadgetDrag_->moved=true;
        return;
    }
    if (gadget.kind == kachakacha::v2::view::ViewGadgetKind::AxisRing) {
        const auto from = gadgetDrag_->pressPosition;
        if (std::hypot(position.x()-from.x(), position.y()-from.y()) <= kGadgetDragThresholdPx
            && !gadgetDrag_->moved) return;
        // Project the pointer motion onto the directed diameter. This
        // remains usable when the circle projects to a straight line.
        const auto ring = std::find_if(layout.rings.begin(), layout.rings.end(),
            [&](const auto& candidate) { return candidate.axis == gadget.axis; });
        if (ring == layout.rings.end()) return;
        const double tx = ring->positiveHead.x - ring->negativeHead.x;
        const double ty = ring->positiveHead.y - ring->negativeHead.y;
        const double travel = ((position.x()-from.x()) * tx + (position.y()-from.y()) * ty) / std::hypot(tx,ty);
        const double sign = gadget.direction == kachakacha::v2::view::ViewGadgetDirection::Positive ? 1. : -1.;
        ApplyGadgetRotation(gadget, travel * sign *
            kachakacha::v2::view::AxisArrowDegreesPerPixel(gadgetDrag_->modifier), orientation_);
        gadgetDrag_->pressPosition = position;
        gadgetDrag_->moved = true;
        return;
    }
    const double dx = position.x() - gadgetDrag_->pressPosition.x();
    const double dy = position.y() - gadgetDrag_->pressPosition.y();
    // 上下の部品は縦の動きで、それ以外は横の動きで回す。
    const bool vertical = gadget.kind == kachakacha::v2::view::ViewGadgetKind::Orbit
        && (gadget.direction == kachakacha::v2::view::ViewGadgetDirection::Up
            || gadget.direction == kachakacha::v2::view::ViewGadgetDirection::Down);
    const double dragPx = vertical ? dy : dx;
    if (std::abs(dragPx) <= kGadgetDragThresholdPx && !gadgetDrag_->moved) {
        return;
    }
    gadgetDrag_->moved = true;
    const bool reverse=gadget.direction==kachakacha::v2::view::ViewGadgetDirection::Left
        ||gadget.direction==kachakacha::v2::view::ViewGadgetDirection::Up
        ||gadget.direction==kachakacha::v2::view::ViewGadgetDirection::Negative;
    ApplyGadgetRotation(gadget, (reverse?-dragPx:dragPx)
            * kachakacha::v2::view::AxisArrowDegreesPerPixel(gadgetDrag_->modifier),
        gadgetDrag_->orientationAtPress);
}

void V2Viewport::ReleaseViewGadget(const QPointF& position)
{
    if (!gadgetDrag_.has_value()) {
        return;
    }
    const auto layout = ViewGadgets();
    const bool moved = gadgetDrag_->moved;
    const std::size_t index = gadgetDrag_->index;
    const auto press = gadgetDrag_->pressPosition;
    const auto orientationAtPress = gadgetDrag_->orientationAtPress;
    const auto modifier = gadgetDrag_->modifier;
    gadgetDrag_.reset();
    if (moved || index >= layout.gadgets.size()) {
        return; // 引きずったぶんはもう回してある。離した所では何も足さない。
    }
    const kachakacha::v2::view::ViewGadget& gadget = layout.gadgets[index];
    if (gadget.kind == kachakacha::v2::view::ViewGadgetKind::AxisRing) {
        const QPointF center(gadget.CenterXPx(), gadget.CenterYPx());
        if (QLineF(press, center).length() > gadget.widthPx * .5 ||
            QLineF(position, center).length() > gadget.widthPx * .5) return;
    } else if (ViewButtonAt(position) != index) return;
    switch (gadget.kind) {
    case kachakacha::v2::view::ViewGadgetKind::Home:
        SetViewDirection(ViewDirection::Isometric);
        viewMessage_ = "既定の視点へ戻しました。";
        break;
    case kachakacha::v2::view::ViewGadgetKind::AlignHorizontal:
    case kachakacha::v2::view::ViewGadgetKind::AlignSelection:
        if (viewAlignmentCallback_) {
            viewMessage_.clear();
            if (gadget.kind == kachakacha::v2::view::ViewGadgetKind::AlignHorizontal)
                viewAlignmentCallback_("view.align_horizontal");
            else
                viewAlignmentCallback_(gadget.direction == kachakacha::v2::view::ViewGadgetDirection::Negative
                    ? "view.align_selection_back" : "view.align_selection");
        }
        break;
    default:
        // 回すものは15度だけ回る。90度へは飛ばない。
        ApplyGadgetRotation(gadget, modifier==kachakacha::v2::view::AxisArrowModifier::Fine?5.0:kachakacha::v2::view::kAxisArrowClickDegrees,
            orientationAtPress);
        break;
    }
    if (statusCallback_ && !viewMessage_.empty()) {
        statusCallback_(viewMessage_);
    }
    update();
}

void V2Viewport::ApplyGadgetRotation(const kachakacha::v2::view::ViewGadget& gadget,
    double degrees, const kachakacha::v2::view::Quaternion& from)
{
    using kachakacha::v2::view::ViewGadgetDirection;
    using kachakacha::v2::view::ViewGadgetKind;
    kachakacha::v2::base::Result<kachakacha::v2::view::Quaternion> rotated =
        kachakacha::v2::base::Result<kachakacha::v2::view::Quaternion>::Success(from);
    if (gadget.kind == ViewGadgetKind::AxisRing) {
        kachakacha::v2::view::AxisArrowRequest request;
        request.orientation = from;
        request.mode = kachakacha::v2::view::RotationAxisMode::World;
        request.axis = gadget.axis;
        request.hasSelectionFrame = selectionFrame_.has_value();
        if (selectionFrame_.has_value()) {
            request.selectionFrame = *selectionFrame_;
        }
        rotated = kachakacha::v2::view::RotateByAxisAngle(request,
            gadget.direction == ViewGadgetDirection::Positive ? degrees : -degrees);
    } else {
        rotated = kachakacha::v2::view::RotateByScreenAxis(from, gadget.direction, degrees);
    }
    if (!rotated.HasValue()) {
        viewMessage_ = rotated.FirstSummaryJa();
        if (statusCallback_) {
            statusCallback_(viewMessage_);
        }
        return;
    }
    viewMessage_.clear();
    SetOrientation(rotated.Value());
}

//! 矢じり1つ。置く点と、そこでの進む向きから三角を作る。
void V2Viewport::DrawArrowHead(QPainter& painter, const QPointF& head,
    const QPointF& tangent, double sizePx, const QColor& ink)
{
    const double normalX = -tangent.y();
    const double normalY = tangent.x();
    QPolygonF triangle;
    triangle << QPointF(head.x() + tangent.x() * sizePx, head.y() + tangent.y() * sizePx)
             << QPointF(head.x() + normalX * sizePx * 0.6, head.y() + normalY * sizePx * 0.6)
             << QPointF(head.x() - normalX * sizePx * 0.6, head.y() - normalY * sizePx * 0.6);
    painter.setBrush(ink);
    painter.setPen(Qt::NoPen);
    painter.drawPolygon(triangle);
}

//! その矢じりが、いま指されているか押されているか。
bool V2Viewport::IsRingHeadHot(kachakacha::v2::view::RotationAxis axis,
    bool positive) const
{
    const auto index = gadgetDrag_.has_value()
        ? std::optional<std::size_t>(gadgetDrag_->index)
        : gadgetHoverIndex_;
    if (!index) return false;
    const auto layout = ViewGadgets();
    if (*index >= layout.gadgets.size()) return false;
    const auto& gadget = layout.gadgets[*index];
    return gadget.kind == kachakacha::v2::view::ViewGadgetKind::AxisRing
        && gadget.axis == axis
        && (gadget.direction == kachakacha::v2::view::ViewGadgetDirection::Positive)
            == positive;
}

void V2Viewport::DrawViewRings(QPainter& painter,
    const kachakacha::v2::view::ViewGadgetLayout& layout) const
{
    // 輪はモデルの軸まわりなので、いつでも使える(V1と同じ)。
    const bool usable = true;
    for (const kachakacha::v2::view::ViewAxisRing& ring : layout.rings) {
        QColor ink = palette_.axisX;
        switch (ring.axis) {
        case kachakacha::v2::view::RotationAxis::X: ink = palette_.axisX; break;
        case kachakacha::v2::view::RotationAxis::Y: ink = palette_.axisY; break;
        case kachakacha::v2::view::RotationAxis::Z: ink = palette_.axisZ; break;
        }
        if (!usable) {
            ink = palette_.construction;
        }
        QPolygonF path;
        for (const auto& point : ring.points) {
            path << QPointF(point.x, point.y);
        }
        const QPointF center(layout.cubeXPx + layout.cubeSizePx / 2, layout.cubeYPx + layout.cubeSizePx / 2);
        const QPointF axisEnd((ring.positiveHead.x + ring.negativeHead.x) / 2,
            (ring.positiveHead.y + ring.negativeHead.y) / 2);
        painter.setPen(QPen(ink, 1.3));
        painter.drawLine(center, axisEnd);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(palette_.background, 4.));
        painter.drawPolyline(path);
        painter.setPen(QPen(ink, 2.));
        painter.drawPolyline(path);
        const auto& middle = ring.points[ring.points.size()/2];
        const char* axis = ring.axis == kachakacha::v2::view::RotationAxis::X ? "X"
            : ring.axis == kachakacha::v2::view::RotationAxis::Y ? "Y" : "Z";
        const QPointF label = QPointF(middle.x, middle.y) + (axisEnd - center) * .12;
        painter.drawText(QRectF(label.x()-6, label.y()-7, 12, 14), Qt::AlignCenter, QString::fromUtf8(axis));
        // 矢じりの下に丸い座を敷く。掴めるところがどこか、目で分かるようにする。
        // **座の大きさは当たり判定と同じにする。**
        // 見えている丸より当たり判定が小さいと、押したのに反応しない。
        const double grab = kachakacha::v2::view::kViewRingHeadSizePx;
        const double headSize = grab * 0.52;
        const std::pair<kachakacha::v2::geometry::ScreenPoint,
            kachakacha::v2::geometry::ScreenPoint> heads[] = {
            {ring.positiveHead, ring.positiveTangent},
            {ring.negativeHead, ring.negativeTangent},
        };
        for (const auto& head : heads) {
            const QPointF at(head.first.x, head.first.y);
            const bool hot = IsRingHeadHot(ring.axis, &head == &heads[0]);
            QColor seat = palette_.background;
            seat.setAlpha(usable ? 225 : 140);
            painter.setBrush(seat);
            painter.setPen(QPen(hot ? palette_.selected : ink, hot ? 2.0 : 1.4));
            painter.drawEllipse(at, grab * 0.5, grab * 0.5);
            DrawArrowHead(painter, at, QPointF(head.second.x, head.second.y), headSize,
                ink);
        }
    }
}

void V2Viewport::DrawViewButtons(QPainter& painter,
    const kachakacha::v2::view::ViewGadgetLayout& layout) const
{
    using kachakacha::v2::view::ViewGadgetDirection;
    using kachakacha::v2::view::ViewGadgetKind;
    // 記号はボタンいっぱいに出す。小さいと、何のボタンか分からない。
    const QFont previous = painter.font();
    QFont label = previous;
    label.setPointSizeF(previous.pointSizeF() + 3.0);
    painter.setFont(label);
    for (std::size_t index = 0; index < layout.gadgets.size(); ++index) {
        const kachakacha::v2::view::ViewGadget& gadget = layout.gadgets[index];
        if (gadget.kind == ViewGadgetKind::AxisRing) {
            continue; // 輪の矢じりは DrawViewRings が描いている。
        }
        const QRectF cell(gadget.xPx, gadget.yPx, gadget.widthPx, gadget.heightPx);
        if (property("instructionNavigator").toBool() &&
            (gadget.kind == ViewGadgetKind::AlignSelection || gadget.kind == ViewGadgetKind::AlignHorizontal)) continue;
        const bool usable = gadget.kind != ViewGadgetKind::AlignSelection
            || !selection_.entityIds.empty() || property("drawingFaceActive").toBool();
        const bool hot = (gadgetDrag_.has_value() && gadgetDrag_->index == index)
            || (gadgetHoverIndex_.has_value() && *gadgetHoverIndex_ == index);
        QColor face = palette_.background;
        face.setAlpha(usable ? 210 : 120);
        painter.setBrush(face);
        painter.setPen(QPen(hot ? palette_.selected : palette_.gridMajor, hot ? 1.6 : 1.0));
        painter.drawRoundedRect(cell, 3.0, 3.0);
        const QColor ink = usable ? palette_.text : palette_.construction;
        painter.setPen(QPen(ink, 1.4));
        painter.setBrush(Qt::NoBrush);
        QString text;
        switch (gadget.kind) {
        case ViewGadgetKind::Home:
            text = QStringLiteral("⌂");
            break;
        case ViewGadgetKind::Roll:
            text = gadget.direction == ViewGadgetDirection::Positive
                ? QStringLiteral("↺")
                : QStringLiteral("↻");
            break;
        case ViewGadgetKind::Orbit:
            switch (gadget.direction) {
            case ViewGadgetDirection::Up:    text = QStringLiteral("▲"); break;
            case ViewGadgetDirection::Down:  text = QStringLiteral("▼"); break;
            case ViewGadgetDirection::Left:  text = QStringLiteral("◀"); break;
            default:                         text = QStringLiteral("▶"); break;
            }
            break;
        case ViewGadgetKind::AlignHorizontal:
            painter.setFont(previous);
            text = QStringLiteral("水平線");
            break;
        case ViewGadgetKind::AlignSelection: {
            // この文字だけは長いので、元の大きさに戻す。
            painter.setFont(previous);
            text = gadget.direction == ViewGadgetDirection::Negative
                ? QStringLiteral("逆対") : (selection_.entityIds.empty() && property("drawingFaceActive").toBool()
                    ? QStringLiteral("作図面に正対") : QStringLiteral("選択に正対"));
            break;
        }
        default:
            break;
        }
        painter.drawText(cell, Qt::AlignCenter, text);
        if (gadget.kind == ViewGadgetKind::AlignSelection || gadget.kind == ViewGadgetKind::AlignHorizontal) {
            painter.setFont(label);
        }
    }
    painter.setFont(previous);
}

void V2Viewport::DrawViewGadgets(QPainter& painter) const
{
    // 輪だけを描く。キューブはこのあと、輪の上に描かれる。
    const auto layout = ViewGadgets();
    if (layout.gadgets.empty()) {
        return;
    }
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    DrawViewRings(painter, layout);
    painter.restore();
}

void V2Viewport::DrawViewButtonsOnTop(QPainter& painter) const
{
    // ボタンはいちばん上。キューブとは重ならないので順は見た目だけの話だが、
    // 押す順(ボタンが最優先)と合わせておく。
    const auto layout = ViewGadgets();
    if (layout.gadgets.empty()) {
        return;
    }
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    DrawViewButtons(painter, layout);
    painter.restore();
}


void V2Viewport::PaintNavigation(QPainter& painter) const
{
    DrawViewGadgets(painter);
    DrawViewCube(painter);
    DrawViewButtonsOnTop(painter);
}
