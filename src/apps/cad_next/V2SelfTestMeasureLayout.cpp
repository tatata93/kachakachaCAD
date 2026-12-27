#include "V2SelfTestMeasureLayout.h"
#include "V2SelfTest.h"
#include "V2MainWindow.h"
#include "V2MeasureDock.h"
#include "V2MeasureOverlayLayout.h"
#include "V2Viewport.h"
#include <QApplication>
#include <QDir>
#include <QFont>
#include <QFontMetrics>
#include <QPointF>
#include <QPixmap>
#include <QRectF>
#include <QSize>
#include <QString>
#include <array>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace kachakacha::v2::selftest {
namespace {
struct RestoreViewport {
    V2MainWindow& window;
    QSize minimum = window.Viewport().minimumSize();
    QSize maximum = window.Viewport().maximumSize();
    QFont font = window.Viewport().font();
    QSize size = window.size();
    ~RestoreViewport() {
        window.Viewport().setMinimumSize(minimum);
        window.Viewport().setMaximumSize(maximum);
        window.Viewport().setFont(font);
        window.resize(size);
        QApplication::processEvents();
    }
};
}

bool CaseMeasureLabelLayout(V2MainWindow& window)
{
    window.RunCommand("file.new");
    if (!DrawRectangleByHand(window)) return false;
    auto& view = window.Viewport();
    view.SetSelection(app::SelectionSet{{window.Session().Scene().curves.front().entityId}});
    const auto revision = window.Session().GetDocument().Revision();
    window.RunCommand("measure.open");
    auto& dock = window.MeasureDock();
    std::vector<std::pair<QString, QString>> original;
    for (int row = 0; row < dock.RowCount(); ++row) original.emplace_back(dock.RowLabel(row), dock.RowValue(row));
    if (!Explain("ordinary selection and measure command populate the complete dock", !original.empty())) return false;
    RestoreViewport restore{window};
    const std::array<QSize, 4> sizes{QSize(320,240), QSize(440,300), QSize(550,525), QSize(1000,720)};
    const std::array<double, 4> fonts{8.25, 10, 12, 16};
    int cases = 0;
    for (std::size_t variant = 0; variant < sizes.size(); ++variant) {
        view.setFixedSize(sizes[variant]);
        QFont font = view.font(); font.setPointSizeF(fonts[variant]); view.setFont(font);
        QApplication::processEvents();
        const auto nav = view.ViewGadgets();
        const QRectF reserved(nav.xPx, nav.yPx, nav.widthPx, nav.heightPx);
        const std::array<QPointF, 3> anchors{reserved.center(), QPointF(0,0), QPointF(view.width(),view.height())};
        for (const int rows : {1,4,12,48,288}) for (const bool automatic : {false,true}) {
            app::MeasureOverlay overlay; overlay.automatic = automatic;
            for (int row = 0; row < rows; ++row)
                overlay.rows.push_back({"長い測定ラベル " + std::to_string(row), "123.456 mm"});
            for (const auto& anchor : anchors) {
                const auto label = V2LayoutMeasureLabel(overlay, QFontMetrics(view.font()), view.size(), reserved, anchor);
                if (label.lines.empty() || label.box.intersects(reserved)
                    || !QRectF(view.rect()).contains(label.box) || label.lines.size() > 7) {
                    std::ostringstream message;
                    message << "measure label rows=" << rows << " viewport=" << view.width() << "," << view.height()
                        << " box=" << label.box.x() << "," << label.box.y() << "," << label.box.width() << "," << label.box.height()
                        << " navigator=" << reserved.x() << "," << reserved.y() << "," << reserved.width() << "," << reserved.height();
                    Note(message.str().c_str());
                    return Explain("measurement label fits the viewport and stays clear of all navigator targets", false);
                }
                if (overlay.rows.size() != static_cast<std::size_t>(rows)
                    || overlay.rows.back().valueJa != "123.456 mm") return false;
                if (label.shownRows>0 && label.lines.front()!=QString::fromStdString(
                    overlay.rows.front().labelJa+"  "+overlay.rows.front().valueJa)) return false;
                if (rows>label.shownRows && (!label.lines.back().contains(QString::number(rows-label.shownRows))
                    || !label.lines.back().contains(automatic?QStringLiteral("測定"):QStringLiteral("右ペイン")))) return false;
                ++cases;
            }
        }
    }
    if (window.Session().GetDocument().Revision() != revision || dock.RowCount() != static_cast<int>(original.size())) return false;
    for (int row = 0; row < dock.RowCount(); ++row)
        if (original[static_cast<std::size_t>(row)] != std::make_pair(dock.RowLabel(row), dock.RowValue(row))) return false;
    const auto proofDirectory=qEnvironmentVariable("KACHACAD_MEASURE_PROOF_DIR");
    if (!proofDirectory.isEmpty()) {
        view.setFixedSize(550,525); view.setFont(restore.font); QApplication::processEvents();
        QDir directory(proofDirectory);
        if (!directory.mkpath(".") || !window.grab().save(directory.filePath("measurement.png"))) return false;
    }
    return Explain("120 layout conditions retain all dock values and document revision", cases == 120);
}
}
