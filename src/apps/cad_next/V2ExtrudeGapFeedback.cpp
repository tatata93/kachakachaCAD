#include "V2ExtrudeGapFeedback.h"
#include "V2Viewport.h"
#include <QBrush>
#include <QColor>
#include <QFontMetricsF>
#include <QPainter>
#include <QPen>
#include <QPointF>
#include <QRectF>
#include <QString>
#include <QWidget>
#include <algorithm>
#include <cmath>

namespace {
using namespace kachakacha::v2;
struct Gap {
    geometry::Vector3 from, to;
    double distanceMm;
};
class GapDisplay final : public QWidget {
public:
    explicit GapDisplay(V2Viewport& view) : QWidget(&view) {
        setObjectName("extrudeGapFeedback"); hide();
    }
    std::vector<Gap> gaps;
};
GapDisplay* Display(const V2Viewport& view) {
    return static_cast<GapDisplay*>(view.findChild<QWidget*>(
        "extrudeGapFeedback", Qt::FindDirectChildrenOnly));
}
struct Label {
    const Gap* gap;
    QPointF from, to, center;
    QRectF box;
    QString text;
};
std::vector<Label> Labels(const V2Viewport& view) {
    const auto* display = Display(view);
    if (!display) return {};
    std::vector<Label> result;
    const QFontMetricsF metrics(view.font());
    const QRectF bounds(12, 58, std::max(1, view.width()-24), std::max(1, view.height()-96));
    for (std::size_t i=0; i<display->gaps.size(); ++i) {
        const auto& gap = display->gaps[i];
        const auto a=view.Mapping().Project(gap.from), b=view.Mapping().Project(gap.to);
        if (!a || !b) continue;
        const QPointF from(a->x,a->y), to(b->x,b->y), center=(from+to)*.5;
        if (!view.rect().adjusted(-16,-16,16,16).contains(center.toPoint())) continue;
        const auto text=QStringLiteral("切れ目%1: %2 mm（クリックで拡大）")
            .arg(i+1).arg(gap.distanceMm,0,'f',6);
        const double width=std::min(metrics.horizontalAdvance(text)+16,bounds.width());
        const double height=metrics.height()+12;
        const double x=std::clamp(center.x()+18,bounds.left(),std::max(bounds.left(),bounds.right()-width));
        const double y=std::clamp(center.y()-height-16,bounds.top(),std::max(bounds.top(),bounds.bottom()-height));
        QRectF box(x,y,width,height);
        // Nearby gaps get separate labels, while each leader retains its true endpoint position.
        for (std::size_t n=0; n<result.size(); ++n) {
            if (!box.intersects(result[n].box.adjusted(-3,-3,3,3))) continue;
            box.moveTop(result[n].box.bottom()+6);
            if (box.bottom()>bounds.bottom()) box.moveTop(std::max(bounds.top(),y-(n+1)*(height+6)));
        }
        result.push_back({&gap,from,to,center,box,text});
    }
    return result;
}
}

std::size_t V2ShowExtrudeGaps(V2Viewport& view,
    const std::vector<kachakacha::v2::modeling::ExtrudeProfile>& profiles,
    const kachakacha::v2::geometry::GeometryTolerance& tolerance) {
    auto* display=Display(view);
    if (!display) display=new GapDisplay(view);
    display->gaps.clear();
    // Match ToWire's existing rejection threshold; no interactive joining or repair here.
    const double limit=std::max(tolerance.modelLinearMm,1e-6)*100.0;
    const auto append=[&](const auto& from,const auto& to) {
        const double distance=(to-from).Length();
        if (std::isfinite(distance) && distance>limit) display->gaps.push_back({from,to,distance});
    };
    for (const auto& profile:profiles) {
        const auto& segments=profile.segments;
        for (std::size_t i=1; i<segments.size(); ++i)
            append(segments[i-1].EndPoint(),segments[i].StartPoint());
        if (profile.closed && !segments.empty())
            append(segments.back().EndPoint(),segments.front().StartPoint());
    }
    view.setProperty("extrudeGapCount",int(display->gaps.size()));
    view.update();
    return display->gaps.size();
}

void V2ClearExtrudeGaps(V2Viewport& view) {
    if (auto* display=Display(view)) display->gaps.clear();
    view.setProperty("extrudeGapCount",0); view.update();
}

void V2DrawExtrudeGaps(QPainter& painter,const V2Viewport& view) {
    const QColor red(205,32,28), white(255,255,255,245);
    painter.save(); painter.setFont(view.font());
    for (const auto& label:Labels(view)) {
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(white,5)); painter.drawLine(label.from,label.to);
        painter.drawEllipse(label.center,12,12);
        painter.setPen(QPen(red,2,Qt::DashLine)); painter.drawLine(label.from,label.to);
        painter.setPen(QPen(red,2)); painter.drawEllipse(label.from,6,6); painter.drawEllipse(label.to,6,6);
        painter.drawEllipse(label.center,12,12);
        const QPointF anchor(label.box.left(),label.box.center().y());
        painter.drawLine(label.center,anchor);
        painter.setBrush(QBrush(white)); painter.drawRoundedRect(label.box,4,4);
        painter.drawText(label.box.adjusted(8,0,-8,0),Qt::AlignVCenter|Qt::AlignLeft,label.text);
    }
    painter.restore();
}

bool V2ClickExtrudeGap(V2Viewport& view,const QPointF& point) {
    for (const auto& label:Labels(view)) {
        const auto delta=point-label.center;
        if (!label.box.contains(point) && delta.x()*delta.x()+delta.y()*delta.y()>16*16) continue;
        view.SetViewCenter((label.gap->from+label.gap->to)*.5);
        view.SetVisibleWidthMm(std::min(view.VisibleWidthMm(),std::max(.05,label.gap->distanceMm*40)));
        return true;
    }
    return false;
}
