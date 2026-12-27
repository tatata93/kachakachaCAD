#include "V2MeasureOverlayLayout.h"
#include <QFontMetrics>
#include <QLineF>
#include <QPointF>
#include <QRectF>
#include <QSize>
#include <QString>
#include <algorithm>
#include <cmath>
#include <tuple>
#include <vector>

namespace {
std::vector<QRectF> FreeAreas(const QSize& viewport, const QRectF& navigator)
{
    const QRectF content(12, 70, std::max(0, viewport.width()-24), std::max(0, viewport.height()-82));
    if (navigator.isEmpty() || !content.intersects(navigator.adjusted(-8,-8,8,8))) return {content};
    const auto blocked = content.intersected(navigator.adjusted(-8,-8,8,8));
    return {{content.left(), content.top(), blocked.left()-content.left(), content.height()},
        {blocked.right(), content.top(), content.right()-blocked.right(), content.height()},
        {content.left(), content.top(), content.width(), blocked.top()-content.top()},
        {content.left(), blocked.bottom(), content.width(), content.bottom()-blocked.bottom()}};
}

V2MeasureLabelLayout FitLabel(const kachakacha::v2::app::MeasureOverlay& overlay,
    const QFontMetrics& metrics, const QRectF& area, const QPointF& anchor)
{
    V2MeasureLabelLayout result;
    const int lineHeight = metrics.height()+4;
    const int capacity = std::min(7, static_cast<int>(std::floor((area.height()-12)/lineHeight)));
    if (area.width()<80 || capacity<1 || overlay.rows.empty()) return result;
    const int total = static_cast<int>(overlay.rows.size());
    result.shownRows = std::min(6, total);
    if (total>result.shownRows || result.shownRows>capacity)
        result.shownRows = std::min(result.shownRows, capacity-1);
    for (int index=0; index<result.shownRows; ++index) {
        const auto& row = overlay.rows[static_cast<std::size_t>(index)];
        result.lines.push_back(QString::fromStdString(row.labelJa+"  "+row.valueJa));
    }
    const int remaining = total-result.shownRows;
    if (remaining>0) result.lines.push_back(overlay.automatic
        ? QStringLiteral("残り %1 項目は「測定」で確認").arg(remaining)
        : QStringLiteral("残り %1 項目は右ペイン").arg(remaining));
    int textWidth=0;
    for (const auto& line : result.lines) textWidth=std::max(textWidth,metrics.horizontalAdvance(line));
    const double width=std::min(area.width(),std::clamp(static_cast<double>(textWidth+20),80.0,320.0));
    const double height=static_cast<int>(result.lines.size())*lineHeight+12;
    result.box=QRectF(std::clamp(anchor.x()+24,area.left(),area.right()-width),
        std::clamp(anchor.y()+24,area.top(),area.bottom()-height),width,height);
    return result;
}
}

V2MeasureLabelLayout V2LayoutMeasureLabel(
    const kachakacha::v2::app::MeasureOverlay& overlay, const QFontMetrics& metrics,
    const QSize& viewport, const QRectF& navigator, std::optional<QPointF> anchor)
{
    V2MeasureLabelLayout best;
    std::tuple<int,double,double> bestScore{-1,0,0};
    const auto at=anchor.value_or(QPointF(16,80));
    for (const auto& area : FreeAreas(viewport,navigator)) {
        const auto candidate=FitLabel(overlay,metrics,area,at);
        if (candidate.lines.empty()) continue;
        // Keep more values first, then readable width, then proximity to the measured point.
        const auto score=std::make_tuple(candidate.shownRows,candidate.box.width(),
            -QLineF(at,candidate.box.center()).length());
        if (score>bestScore) { best=candidate; bestScore=score; }
    }
    return best;
}
