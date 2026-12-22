#include <QRectF>
//! 押し出しの矢印ハンドル(オーナー指示 2026-09-14 §6)。
//!
//! 押し出しを始めると、輪郭の重心から押し出しの向きへ矢印が出る。
//! 掴んで引くと距離が変わり、矢印の横に「15.0 mm」と出る。
//! 右の欄の数字とは常に同じ値を出す ── 片方だけ動くと、
//! どちらが本当の距離なのか分からなくなる。
//!
//! 距離の計算は core(app/ExtrudeDrag)にある。ここは描くことと、
//! マウスの便りをそちらへ渡すことだけをする。

#include "V2Viewport.h"

#include "kachakacha/app/ExtrudeDrag.h"
#include "kachakacha/geometry/ScreenMapping.h"

#include <QColor>
#include <QFont>
#include <QPainter>
#include <QPen>
#include <QPointF>
#include <QPolygonF>
#include <QString>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace {

//! 矢印の頭の長さ(画面 px)。
constexpr double kHeadPx = 14.0;
//! 矢印を掴める太さ(画面 px)。細すぎると掴めない。
constexpr double kGrabPx = 12.0;

//! 点と線分の距離(画面 px)。
[[nodiscard]] double DistanceToSegment(const QPointF& point, const QPointF& from,
    const QPointF& to)
{
    const double dx = to.x() - from.x();
    const double dy = to.y() - from.y();
    const double lengthSquared = dx * dx + dy * dy;
    if (lengthSquared <= 1.0e-12) {
        return std::hypot(point.x() - from.x(), point.y() - from.y());
    }
    double t = ((point.x() - from.x()) * dx + (point.y() - from.y()) * dy) / lengthSquared;
    t = std::max(0.0, std::min(1.0, t));
    return std::hypot(point.x() - (from.x() + dx * t), point.y() - (from.y() + dy * t));
}


// Screen decoration only. Drag hit testing continues to use the actual dimensional segment.
void DirectionGlyph(QPainter& p, QPointF start, QPointF delta, double depth, QString title,
    bool both, double travel = 0.)
{
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    const double projected = std::hypot(delta.x(),delta.y());
    const bool axial = projected < 1.e-8 || std::abs(depth) > .9999;
    const QPointF unit = axial ? QPointF(0.,-1.) : delta/projected;
    const auto ink = QColor(14,47,114);
    const double length = std::clamp(travel,58.,126.);
    auto arrow = [&](double sign) {
        const QPointF dir = sign*unit;
        const QPointF tip = start + length*dir;
        const QPointF base = tip - kHeadPx*dir, wing(-6.*dir.y(),6.*dir.x());
        const QPointF head[]{tip,base+wing,base-wing};
        for (int pass=0;pass<2;++pass) {
            QColor color = pass ? ink : QColor(255,255,255,240);
            p.setBrush(color);
            p.setPen(QPen(color,pass ? 3.5 : 7.5,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
            p.drawLine(start,base);
            p.setPen(QPen(color,pass ? 1. : 5.,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
            p.drawPolygon(head,3);
        }
    };
    if (!axial) {
        if (travel>length) {
            p.setPen(QPen(ink,1.8,Qt::DashLine));
            p.drawLine(start+unit*length,start+unit*travel);
        }
        arrow(1.);
        if (both) arrow(-1.);
    } else {
        title.prepend(both ? QStringLiteral("手前・奥  ") :
            depth>0 ? QStringLiteral("奥へ  ") : QStringLiteral("手前へ  "));
    }
    const double r=axial ? 9. : 5.;
    p.setBrush(Qt::white);p.setPen(QPen(Qt::white,6.));p.drawEllipse(start,r,r);
    p.setPen(QPen(ink,2.6));p.drawEllipse(start,r,r);
    if (axial && depth>0 && !both) {
        p.drawLine(start-QPointF(4,4),start+QPointF(4,4));
        p.drawLine(start-QPointF(4,-4),start+QPointF(4,-4));
    } else {
        p.setBrush(ink);p.drawEllipse(start,1.5,1.5);
    }
    const double w=p.fontMetrics().horizontalAdvance(title)+16,h=p.fontMetrics().height()+6;
    auto mid=axial ? start+QPointF(0.,-19.-h/2)
        : start+unit*(length*.58) + (std::abs(unit.x())>.65 ?
              QPointF(0.,-16.-h/2) : QPointF(17.+w/2,0.));
    QRectF box(std::clamp(mid.x()-w/2,3.,std::max(3.,p.viewport().width()-w-3.)),
        std::clamp(mid.y()-h/2,3.,std::max(3.,p.viewport().height()-h-3.)),w,h);
    p.setPen(QPen(Qt::white,1.5));p.setBrush(ink);p.drawRoundedRect(box,4.,4.);
    p.drawText(box,Qt::AlignCenter,title);
    p.restore();
}

} // namespace

void V2Viewport::ShowExtrudeHandle(const kachakacha::v2::app::ExtrudeHandle& handle,
    std::vector<std::vector<kachakacha::v2::geometry::Vector3>> preview)
{
    extrudeHandle_.shown = true;
    extrudeHandle_.handle = handle;
    extrudeHandle_.hint=ExtentHint::Distance;
    extrudeHandle_.faces.clear();
    extrudeHandle_.preview = std::move(preview);
    extrudeHandle_.dragging = false;
    update();
}

void V2Viewport::SetExtrudePreviewFaces(
    std::vector<std::vector<kachakacha::v2::geometry::Vector3>> faces, ExtentHint hint)
{
    extrudeHandle_.hint=hint;
    extrudeHandle_.faces = std::move(faces);
    update();
}

void V2Viewport::HideExtrudeHandle()
{
    extrudeHandle_ = ExtrudeHandleState{};
    update();
}

void V2Viewport::ShowToolPreview(
    std::vector<std::vector<kachakacha::v2::geometry::Vector3>> lines)
{
    toolPreview_ = std::move(lines);
    update();
}

void V2Viewport::HideToolPreview()
{
    if (toolPreview_.empty() && toolPreviewFaces_.empty()) {
        return;
    }
    toolPreview_.clear();
    toolPreviewFaces_.clear();
    toolPreviewMesh_ = {};
    update();
}

//! 道具の下見。押し出しの矢印と同じ描き方にする。
//! **出来上がりの線であって、文書の線ではない。**同じ見た目にすると取り違える。
void V2Viewport::DrawToolPreview(QPainter& painter) const
{
    // 下見の面の解析(面を作る・面の編集の最中も、ゼブラや曲率を見られる)。
    for (const AnalysisView& view : analysisViews_) {
        if (!view.entityId.IsNil()) {
            continue;
        }
        if (kachakacha::v2::app::AnalysisPaintsSurface(view.mode)) {
            DrawAnalysisShape(painter, view);
        }
        DrawAnalysisLines(painter, view);
    }
    if (toolPreview_.empty()) {
        return;
    }
    painter.setBrush(Qt::NoBrush);
    const bool thick=std::any_of(toolRoleLabels_.begin(),toolRoleLabels_.end(),[](const auto& label){
        return label.text.startsWith(QStringLiteral("SURFACE")) && label.arrowToward;
    });
    painter.setPen(thick ? QPen(QColor(137,12,147),2.) : QPen(palette_.preview, 1.0, Qt::DashLine));
    for (const auto& line : toolPreview_) {
        QPolygonF path;
        bool complete = true;
        for (const auto& point : line) {
            const auto screen = ToScreen(point);
            if (!screen.has_value()) {
                complete = false;
                break;
            }
            path << *screen;
        }
        if (complete && path.size() >= 2) {
            painter.drawPolyline(path);
        }
    }
}

void V2Viewport::ShowEditPreview(EditPreview preview)
{
    editPreview_ = std::move(preview);
    update();
}

void V2Viewport::HideEditPreview()
{
    if (editPreview_.lines.empty() && editPreview_.markers.empty()) {
        return;
    }
    editPreview_ = EditPreview{};
    update();
}

void V2Viewport::SetEditClickCallback(std::function<bool(const QPointF&)> callback)
{
    editClickCallback_ = std::move(callback);
}

//! 線の上に置いて押す編集の下見。消える区間は吸着と同じ赤系の太い破線(文書の線・選択・
//! 候補のどれとも違う色)、増える区間は下見の色。分かれる点は × 印。
void V2Viewport::DrawEditPreview(QPainter& painter) const
{
    if (editPreview_.lines.empty() && editPreview_.markers.empty()) {
        return;
    }
    painter.save();
    painter.setBrush(Qt::NoBrush);
    const QColor ink = editPreview_.removing ? palette_.snap : palette_.preview;
    painter.setPen(QPen(ink, 3.0, Qt::DashLine));
    for (const auto& line : editPreview_.lines) {
        QPolygonF path;
        bool complete = true;
        for (const auto& point : line) {
            const auto screen = ToScreen(point);
            if (!screen.has_value()) {
                complete = false;
                break;
            }
            path << *screen;
        }
        if (complete && path.size() >= 2) {
            painter.drawPolyline(path);
        }
    }
    painter.setPen(QPen(ink, 2.0));
    for (const auto& marker : editPreview_.markers) {
        const auto screen = ToScreen(marker);
        if (!screen.has_value()) {
            continue;
        }
        constexpr double kArm = 6.0;
        painter.drawLine(QPointF(screen->x() - kArm, screen->y() - kArm),
            QPointF(screen->x() + kArm, screen->y() + kArm));
        painter.drawLine(QPointF(screen->x() - kArm, screen->y() + kArm),
            QPointF(screen->x() + kArm, screen->y() - kArm));
    }
    painter.restore();
}

void V2Viewport::ShowToolRoleLabels(std::vector<PlacedRoleLabel> labels)
{
    toolRoleLabels_ = std::move(labels);
    update();
}

void V2Viewport::HideToolRoleLabels()
{
    if (toolRoleLabels_.empty()) {
        return;
    }
    toolRoleLabels_.clear();
    update();
}

//! 役割の札。白フチを下に敷いてから色を重ねる。どんな背景でも読める。
void V2Viewport::DrawToolRoleLabels(QPainter& painter) const
{
    for (const auto& label : toolRoleLabels_) {
        const auto screen = ToScreen(label.at);
        if (!screen.has_value()) {
            continue;
        }
        // 線の真上に置くと線に重なって読めない。少し上へ逃がす。
        const QPointF at(screen->x() + 6.0, screen->y() - 6.0);
        if (label.arrowToward && label.text.startsWith(QStringLiteral("SURFACE"))) {
            const auto toward=ToScreen(*label.arrowToward);
            if (!toward) continue;
            const auto axis=*label.arrowToward-label.at;
            const auto depth=kachakacha::v2::geometry::Dot(axis,kachakacha::v2::view::ForwardOf(orientation_));
            const auto text=label.text.mid(7)+(label.bidirectional ? QStringLiteral(" 両側") : QStringLiteral(" 厚み"));
            DirectionGlyph(painter,*screen,*toward-*screen,depth,
                text.trimmed()+(toolPreview_.empty()?QStringLiteral("・下見なし"):QString()),label.bidirectional);
            continue;
        }
        if (label.arrowToward.has_value()) {
            const auto toward = ToScreen(*label.arrowToward);
            if (toward.has_value()) {
                const double dx = toward->x() - screen->x(), dy = toward->y() - screen->y();
                const double length = std::sqrt(dx * dx + dy * dy);
                painter.setPen(QPen(label.color, label.emphasized ? 4.0 : 2.0));
                painter.drawEllipse(*screen, label.emphasized ? 6.0 : 3.0, label.emphasized ? 6.0 : 3.0);
                if (length > 0.01) {
                    const QPointF tip(screen->x() + dx / length * 28.0, screen->y() + dy / length * 28.0);
                    painter.drawLine(*screen, tip);
                    painter.drawLine(tip, QPointF(tip.x() - dx / length * 9.0 + dy / length * 5.0,
                        tip.y() - dy / length * 9.0 - dx / length * 5.0));
                    painter.drawLine(tip, QPointF(tip.x() - dx / length * 9.0 - dy / length * 5.0,
                        tip.y() - dy / length * 9.0 + dx / length * 5.0));
                }
            }
        }
        painter.setPen(QPen(QColor(255, 255, 255, 235), 3.0));
        painter.drawText(at, label.text);
        painter.setPen(QPen(label.color.isValid() ? label.color : palette_.selected, 1.0));
        painter.drawText(at, label.text);
    }
}

void V2Viewport::SetRoleColors(
    std::vector<std::pair<kachakacha::v2::base::EntityId, QColor>> colors)
{
    if (colors.empty() && roleColors_.empty()) {
        return;
    }
    roleColors_ = std::move(colors);
    update();
}

std::optional<QColor> V2Viewport::RoleColorOf(const kachakacha::v2::base::EntityId& id) const
{
    if(DeletionPreviewContains(id)) return QColor(235,65,55);
    for (const auto& [entity, color] : roleColors_) {
        if (entity == id) {
            return color;
        }
    }
    return std::nullopt;
}

void V2Viewport::SetExtrudeDistanceCallback(std::function<void(double)> callback)
{
    extrudeDistanceChanged_ = std::move(callback);
}

void V2Viewport::SetExtrudeCallbacks(std::function<void()> confirm,
    std::function<void()> cancel)
{
    confirmExtrude_ = std::move(confirm);
    cancelExtrude_ = std::move(cancel);
}

bool V2Viewport::BeginExtrudeDrag(const QPointF& position)
{
    using kachakacha::v2::app::ExtrudeHandleTip;
    if (!extrudeHandle_.shown) {
        return false;
    }
    const auto base = ToScreen(extrudeHandle_.handle.origin);
    const auto tip = ToScreen(ExtrudeHandleTip(extrudeHandle_.handle));
    if (!base.has_value() || !tip.has_value()) {
        return false;
    }
    // 距離が 0 のときは矢印が点になるので、根元の近くを掴めるようにする。
    const double distance = DistanceToSegment(position, *base, *tip);
    if (distance > kGrabPx) {
        return false;
    }
    // A thin profile can lie inside the arrow's grab radius. Its visible wire
    // remains selectable; the rest of the arrow still adjusts the distance.
    if (toolPickActive_ && profileRegionPicking_) {
        const auto candidates = kachakacha::v2::app::CollectPickCandidates(session_->Scene(), mapping_,
            {position.x(), position.y()}, session_->GetDocument().Snapshot().settings.tolerance, PickFocusNow());
        for (const auto& candidate : candidates) {
            const auto* entity = session_->GetDocument().FindEntity(candidate.entityId);
            if (entity && entity->kind == kachakacha::v2::domain::EntityKind::Wire
                && EntityShown(candidate.entityId) && candidate.distancePx <= 2.0) return false;
        }
    }
    extrudeHandle_.dragging = true;
    extrudeHandle_.pressedPx = position;
    extrudeHandle_.distanceAtPressMm = extrudeHandle_.handle.distanceMm;
    return true;
}

void V2Viewport::DragExtrude(const QPointF& position)
{
    using kachakacha::v2::geometry::ScreenPoint;
    if (!extrudeHandle_.dragging) {
        return;
    }
    // 掴んだ時点の距離を基準にする。掴んだ瞬間に飛ばないため。
    kachakacha::v2::app::ExtrudeHandle atPress = extrudeHandle_.handle;
    atPress.distanceMm = extrudeHandle_.distanceAtPressMm;
    const double distance = kachakacha::v2::app::ExtrudeDistanceAfterDrag(atPress, mapping_,
        ScreenPoint{extrudeHandle_.pressedPx.x(), extrudeHandle_.pressedPx.y()},
        ScreenPoint{position.x(), position.y()});
    if (distance == extrudeHandle_.handle.distanceMm) {
        return;
    }
    extrudeHandle_.handle.distanceMm = distance;
    // 右の欄へ知らせる。片方だけ動くと、どちらが本当の距離か分からなくなる。
    if (extrudeDistanceChanged_) {
        extrudeDistanceChanged_(distance);
    }
    update();
}

void V2Viewport::DrawExtrudeHandle(QPainter& painter) const
{
    using kachakacha::v2::app::ExtrudeDistanceLabel;
    using kachakacha::v2::app::ExtrudeHandleTip;
    if (!extrudeHandle_.shown) {
        return;
    }
    const auto base = ToScreen(extrudeHandle_.handle.origin);
    const auto tip = ToScreen(ExtrudeHandleTip(extrudeHandle_.handle));
    if (!base.has_value() || !tip.has_value()) {
        return;
    }
    // うすい面を一番下に敷く(§8)。線だけだと厚みがついたのか読めない。
    // 濃く塗ると元の図が沈むので、透かして塗る。縁は描かない(線が別に出る)。
    if (!extrudeHandle_.faces.empty()) {
        QColor fill(15,182,200,74);
        painter.setPen(Qt::NoPen);
        painter.setBrush(fill);
        for (const auto& face : extrudeHandle_.faces) {
            QPolygonF path;
            bool complete = true;
            for (const auto& point : face) {
                const auto screen = ToScreen(point);
                if (!screen.has_value()) {
                    complete = false;
                    break;
                }
                path << *screen;
            }
            if (complete && path.size() >= 3) {
                painter.drawPolygon(path);
            }
        }
    }

    // 出来上がる形を先に、細い破線で出す。矢印はその上に描く。
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(137,12,147), 2.0));
    for (const auto& loop : extrudeHandle_.preview) {
        QPolygonF path;
        bool complete = true;
        for (const auto& point : loop) {
            const auto screen = ToScreen(point);
            if (!screen.has_value()) {
                complete = false;
                break;
            }
            path << *screen;
        }
        if (complete && path.size() >= 2) {
            painter.drawPolyline(path);
        }
    }

    const auto& h=extrudeHandle_.handle;
    if (h.direction.Length()<1.e-10) return;
    const auto axis=h.direction*(h.distanceMm<0 ? -1. : 1.);
    const auto toward=ToScreen(h.origin+axis);
    if (!toward) return;
    const auto hint=extrudeHandle_.hint;
    const bool limited=hint==ExtentHint::Target || hint==ExtentHint::Contact;
    const auto depth=kachakacha::v2::geometry::Dot(axis,kachakacha::v2::view::ForwardOf(orientation_));
    const bool both=hint==ExtentHint::Both;
    const auto label=extrudeHandle_.preview.empty() && extrudeHandle_.faces.empty() ? QStringLiteral("下見なし") :
        limited ? (hint==ExtentHint::Target ? QStringLiteral("面まで") : QStringLiteral("接触停止")) :
        (both ? QStringLiteral("両側  ") : QString()) + QString::fromStdString(ExtrudeDistanceLabel(h.distanceMm));
    DirectionGlyph(painter,*base,*toward-*base,depth,label,both,
        limited || both ? 0. : std::hypot(tip->x()-base->x(),tip->y()-base->y()));
}
