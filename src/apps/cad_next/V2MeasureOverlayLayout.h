#pragma once

#include "kachakacha/app/MeasurePanel.h"
#include <QPointF>
#include <QRectF>
#include <QSize>
#include <QStringList>
#include <optional>

class QFontMetrics;

//! Qt-side label only. The complete measurement and its dock rows remain unchanged.
struct V2MeasureLabelLayout {
    QRectF box;
    QStringList lines;
    int shownRows = 0;
};

[[nodiscard]] V2MeasureLabelLayout V2LayoutMeasureLabel(
    const kachakacha::v2::app::MeasureOverlay& overlay, const QFontMetrics& metrics,
    const QSize& viewport, const QRectF& navigator, std::optional<QPointF> anchor);
