#include "V2SelfTestFaceDrawingFixture.h"
#include "V2SelfTest.h"
#include "V2MainWindow.h"
#include "V2Viewport.h"
#include "V2SurfaceDock.h"
#include "V2OffsetTool.h"
#include "V2ParameterDock.h"
#include <QApplication>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QLineEdit>
#include <QEvent>
#include <QMouseEvent>
#include <QPointF>
#include <QWidget>
#include <QPushButton>
#include <QString>
#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

namespace kachakacha::v2::selftest::facefixture {
using geometry::Vector3;
using base::EntityId;
using domain::EntityKind;
EntityId MakeGuide(V2MainWindow& w, double height, bool tilted, bool holes)
{
    const auto initialPlane = w.ActiveWorkPlaneId();
    w.SetWorkPlaneChooser([height, tilted](app::WorkPlaneChoice choice, const app::WorkPlaneFacts&) {
        choice.method = modeling::WorkPlaneMethod::PointNormal;
        choice.origin = {0, 0, height};
        choice.normal = tilted ? Vector3{-.2, -.3, 1} : Vector3{0, 0, 1};
        choice.uAxis = tilted ? Vector3{1, 0, .2} : Vector3{1, 0, 0};
        return std::optional(choice);
    });
    w.RunCommand("workplane.create");
    const auto point = [height, tilted](double x, double y) {
        return Vector3{x, y, height + (tilted ? 0.2 * x + 0.3 * y : 0.0)};
    };
    const Vector3 corners[] = {point(-25, -20), point(25, -20), point(25, 20), point(-25, 20)};
    std::vector<geometry::CurveSegment> edges;
    for (int i = 0; i < 4; ++i) edges.push_back(geometry::CurveSegment::MakeLine(corners[i], corners[(i + 1) % 4]).Value());
    const auto wire = w.AddPlainWire(edges, "作図元の輪郭", false);
    if (wire.IsNil()) return {};
    app::SelectionSet boundary{{wire}};
    if (holes) for (const auto x : {-12.0, 12.0}) {
        const auto hole = w.AddPlainWire({geometry::CurveSegment::MakeCircle(point(x, 0),
            {0, 0, 1}, {1, 0, 0}, 4).Value()}, "内側の輪郭", false);
        if (hole.IsNil()) return {};
        boundary.entityIds.push_back(hole);
    }
    if (!w.SaveAndReopen("face-grid-source.kcd2")) return {};
    w.SelectTool(modeling::DrawingTool::Select);
    w.Viewport().SetSelection(boundary);
    w.RunCommand("surface.create");
    w.ChooseSurfaceMethod(modeling::GuideSurfaceMethod::PlanarBoundary);
    if (!Explain(("元の面の下見: " + w.StatusText().toStdString()).c_str(),
            w.SurfacePreviewShown() && w.SurfaceDock().CanConfirm())) return {};
    w.SurfaceDock().PressConfirm();
    EntityId newest;
    for (const auto& entity : w.Session().GetDocument().Snapshot().entities)
        if (entity.kind == EntityKind::GuideSurface) newest = entity.id;
    w.RunCommand("selection.activate");
    w.Viewport().SetSelection(app::SelectionSet{{initialPlane}});
    w.RunCommand("workplane.set_active");
    w.Viewport().SetSelection({});
    return newest;
}

void Click(QWidget& widget, QPointF at)
{
    QMouseEvent move(QEvent::MouseMove, at, widget.mapToGlobal(at.toPoint()), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(&widget, &move);
    for (const auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
        QMouseEvent event(type, at, widget.mapToGlobal(at.toPoint()), Qt::LeftButton,
            type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&widget, &event);
    }
    QApplication::processEvents();
}

bool ClickWorld(V2MainWindow& w, Vector3 point)
{
    QApplication::processEvents();
    auto& viewport = w.Viewport();
    const auto screen = viewport.Mapping().Project(point);
    if (!screen) return false;
    const QPointF at(screen->x, screen->y);
    if (!viewport.rect().contains(at.toPoint()) || viewport.ViewButtonAt(at)) return false;
    Click(viewport, at);
    return true;
}

bool DrawOnGrid(V2MainWindow& w)
{
    auto& v = w.Viewport();
    if (!Explain("面のグリッド作図が開始する", w.Session().CurrentTool() == modeling::DrawingTool::Line
            && w.Session().DrawingPlaneOnly() && v.DisplaySettingsNow().gridVisible
            && !v.ReferencePickPending())) return false;
    const auto grid = w.Session().Scene().grid;
    // Keep the grid exercise away from the guide's upper boundary: native edge
    // snaps intentionally outrank a grid point within the same pick radius.
    const auto a = grid.origin - grid.vDirection * grid.majorSpacingMm;
    const auto b = a + grid.uDirection * grid.majorSpacingMm;
    const auto before = w.Session().GetDocument().Revision();
    if (!Explain("面グリッドの始点を3Dビュー内で押せる", ClickWorld(w, a))
        || !Explain("面グリッドの終点を3Dビュー内で押せる", ClickWorld(w, b))) return false;
    if (!Explain("グリッドの交点2つから線ができる", w.Session().GetDocument().Revision() == before + 1)) return false;
    if (!Explain("格子から作図した線を場面に反映", !w.Session().Scene().curves.empty())) return false;
    const auto segment = w.Session().Scene().curves.back().segment;
    const bool exact = (segment.StartPoint() - a).Length() < 1e-6 && (segment.EndPoint() - b).Length() < 1e-6;
    w.RunCommand("selection.activate");
    const auto detail = QStringLiteral("線の端点が表示した格子と一致: actual (%1,%2,%3)-(%4,%5,%6), expected (%7,%8,%9)-(%10,%11,%12)")
        .arg(segment.StartPoint().x).arg(segment.StartPoint().y).arg(segment.StartPoint().z)
        .arg(segment.EndPoint().x).arg(segment.EndPoint().y).arg(segment.EndPoint().z)
        .arg(a.x).arg(a.y).arg(a.z).arg(b.x).arg(b.y).arg(b.z);
    return Explain(detail.toUtf8().constData(), exact);
}

void Setup(V2MainWindow& w)
{
    w.resize(1500, 950);
    QApplication::processEvents();
    w.RunCommand("file.new");
    w.Viewport().SetViewDirection(ViewDirection::Top);
    w.Viewport().SetViewCenter({0, 0, 12});
    w.Viewport().SetVisibleWidthMm(90);
}

bool OffsetUsesCurrentInputs(V2MainWindow& w)
{
    Setup(w);
    auto& viewport = w.Viewport();
    auto frame = modeling::WorkPlaneFrame{};
    frame.origin.z = 2;
    const auto lineA = geometry::CurveSegment::MakeLine({-8, -5, 12}, {8, -5, 12}).Value();
    const auto lineB = geometry::CurveSegment::MakeLine({-7, 11, 15}, {10, 11, 15}).Value();
    const auto first = w.AddPlainWire({lineA}, "元の線 A", false);
    const auto second = w.AddPlainWire({lineB}, "元の線 B", false);
    const auto narrowCircle = w.AddPlainWire({geometry::CurveSegment::MakeCircle({13, 11, 15},
        {0, 0, 1}, {1, 0, 0}, .3).Value()}, "小さい円", false);
    if (first.IsNil() || second.IsNil() || narrowCircle.IsNil()
        || !w.SaveAndReopen("offset-current-source.kcd2")) return false;
    viewport.SetWorkPlane(frame);
    V2OffsetTool::Open(w);
    auto* plane = w.findChild<QComboBox*>("offsetPlaneChoice");
    auto* distance = w.findChild<QDoubleSpinBox*>("offsetDistance");
    auto* confirm = w.findChild<QPushButton*>("offsetConfirm");
    if (!plane || !distance || !confirm) return false;
    plane->setCurrentIndex(1);
    viewport.SetSelection(app::SelectionSet{{first}});
    distance->setValue(.25);
    if (!Explain("最初の入力で下見が出る", !viewport.ToolPreview().empty())) return false;

    viewport.SetSelection(app::SelectionSet{{second}});
    frame.origin.z = 7;
    viewport.SetWorkPlane(frame);
    auto* editor = distance->findChild<QLineEdit*>();
    if (!editor) return false;
    editor->setText(QStringLiteral("0.65 mm"));
    const auto wireCount = [&w] {
        const auto& entities = w.Session().GetDocument().Snapshot().entities;
        return std::count_if(entities.begin(), entities.end(), [](const auto& entity) {
            return entity.kind == EntityKind::Wire;
        });
    };
    confirm->click();
    if (!Explain("変更後の条件で1本追加する", wireCount() == 4)) return false;
    w.RunCommand("selection.activate");
    w.RunCommand("edit.undo");
    if (wireCount() != 3) return false;
    w.RunCommand("edit.redo");
    if (!w.SaveAndReopen("offset-current-inputs.kcd2")) return false;

    bool matched = false;
    for (const auto& curve : w.Session().Scene().curves) {
        const auto a = curve.segment.StartPoint();
        const auto b = curve.segment.EndPoint();
        if (curve.entityId == first) {
            if (a != lineA.StartPoint() || b != lineA.EndPoint()) return false;
        } else if (curve.entityId == second) {
            if (a != lineB.StartPoint() || b != lineB.EndPoint()) return false;
        } else if (curve.entityId != narrowCircle) {
            matched = curve.segment.Kind() == geometry::CurveKind::Line
                && std::abs(a.x + 7) < 1e-9 && std::abs(b.x - 10) < 1e-9
                && std::abs(a.z - 7) < 1e-9 && std::abs(b.z - 7) < 1e-9
                && std::abs(std::abs(a.y - 11) - .65) < 1e-9 && std::abs(a.y - b.y) < 1e-9;
        }
    }
    if (!Explain("確定・再読込では最新の線、平面、確定前に入力した距離を使う",
        matched && wireCount() == 4 && w.RebuildProblems().isEmpty())) return false;

    viewport.SetWorkPlane(frame);
    V2OffsetTool::Open(w);
    auto* batchPlane = w.findChild<QComboBox*>("offsetPlaneChoice");
    if (!batchPlane) return false;
    batchPlane->setCurrentIndex(1);
    viewport.SetSelection(app::SelectionSet{{second, narrowCircle}});
    if (!w.ParameterDock().Apply(app::ParameterId::OffsetDistanceMm, QStringLiteral("-0.65"))) return false;
    const auto revision = w.Session().GetDocument().Revision();
    w.RunCommand("wire.offset");
    return Explain("直接命令でも半径が不足すれば2選択とも追加せずに戻す",
        wireCount() == 4 && w.Session().GetDocument().Revision() == revision);
}

}
