#include "V2Viewport.h"
#include "V2MeasureOverlayLayout.h"
#include "V2ToolSelection.h"
#include <QColor>
#include <QFontMetrics>
#include <QLineF>
#include <QPainter>
#include <QStringList>
#include <QPen>
#include <QPointF>
#include <QRegion>
#include <QRectF>
#include <QString>
#include <utility>

void V2Viewport::SetMeasureOverlay(kachakacha::v2::app::MeasureOverlay overlay)
{
    measureOverlay_ = std::move(overlay);
    update();
}

void V2Viewport::DrawMeasureOverlay(QPainter& painter) const
{
    if (!session_) return;
    using kachakacha::v2::modeling::DrawingTool;
    if (measureOverlay_.automatic) {
        if (session_->CurrentTool() != DrawingTool::Select || ToolPickActive() || PickPending()
            || ReferencePickPending() || V2ToolSelection::Active(*this)) return;
    } else if (session_->CurrentTool() != DrawingTool::Measure) {
        return;
    }
    painter.save();
    const auto nav = ViewGadgets();
    const QRectF reserved(nav.xPx, nav.yPx, nav.widthPx, nav.heightPx);
    painter.setClipRegion(QRegion(rect()).subtracted(QRegion(reserved.toAlignedRect())), Qt::IntersectClip);
    painter.setPen(QPen(palette_.selected, 2.0));
    painter.setBrush(palette_.background);
    std::optional<QPointF> anchor;
    for (const auto& line : measureOverlay_.lines) {
        for (std::size_t index = 1; index < line.size(); ++index) {
            const auto a = ToScreen(line[index - 1]);
            const auto b = ToScreen(line[index]);
            if (a && b) {
                painter.drawLine(*a, *b);
                if (!anchor) anchor = (*a + *b) * 0.5;
            }
        }
    }
    for (const auto& point : measureOverlay_.points) {
        if (const auto screen = ToScreen(point)) {
            painter.drawEllipse(*screen, 4.0, 4.0);
            if (!anchor) anchor = *screen;
        }
    }
    const QFontMetrics metrics(painter.font());
    if (measureOverlay_.automatic) {
        const QColor axisColors[] = {palette_.axisX, palette_.axisY, palette_.axisZ};
        const char* labels[] = {"X ", "Y ", "Z "};
        for (const auto& component : measureOverlay_.components) {
            const auto first = ToScreen(component.first);
            const auto last = ToScreen(component.last);
            if (!first || !last) continue;
            const auto projected = QLineF(*first, *last);
            if (projected.length() < 4.0) continue;
            painter.setPen(QPen(axisColors[component.axis], 1.5, Qt::DashLine));
            painter.drawLine(projected);
            const auto mid = (*first + *last) * 0.5;
            const auto label = QString::fromLatin1(labels[component.axis]) + QString::fromStdString(
                kachakacha::v2::app::FormatMillimetersJa(component.signedLengthMm));
            const QRectF textBox(mid.x() + 2, mid.y() - metrics.height() - 2,
                metrics.horizontalAdvance(label) + 6, metrics.height() + 2);
            painter.fillRect(textBox, palette_.background);
            painter.setPen(axisColors[component.axis]);
            painter.drawText(textBox.adjusted(3, 0, -3, 0), Qt::AlignVCenter, label);
            if (!anchor) anchor = mid;
        }
        painter.setPen(QPen(palette_.selected, 2.0));
    }
    const int lineHeight = metrics.height() + 4;
    const auto label = V2LayoutMeasureLabel(measureOverlay_, metrics, size(), reserved, anchor);
    const auto& lines = label.lines;
    if (lines.empty()) { painter.restore(); return; }
    const QRectF box = label.box;
    const auto x = box.x(), y = box.y(), boxWidth = box.width();
    if (anchor) painter.drawLine(*anchor, box.topLeft());
    painter.setPen(QPen(palette_.text, 1.0));
    painter.drawRect(box);
    painter.setClipRect(box.adjusted(5, 3, -5, -3), Qt::IntersectClip);
    for (int index = 0; index < lines.size(); ++index) {
        const auto text = metrics.elidedText(lines[index], Qt::ElideRight, boxWidth - 16);
        painter.drawText(QPointF(x + 8, y + 6 + metrics.ascent() + index * lineHeight), text);
    }
    painter.restore();
}
