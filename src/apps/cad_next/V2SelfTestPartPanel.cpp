//! 部品モードの押し出しの欄(HP-PA)。正本 part mock(2026-09-18、Inventor 風)、指示書 P-02〜P-07。
//!
//! 範囲(距離/対称/非対称/面まで/貫通)と方向(7通り)が **棚に全部** 出ていて、選ぶと
//! 要る欄だけが生え、その値が作る形(ExtrudeChoice)へ届くこと。
//! 核に無い From とテーパーは押せない形で理由が出ていること。

#include "V2SelfTest.h"

#include "V2ExtrudeDock.h"
#include "V2MaterialPreview.h"
#include "V2MainWindow.h"
#include "V2Viewport.h"

#include "kachakacha/app/ShelfLayout.h"
#include "kachakacha/app/UiMode.h"
#include "kachakacha/domain/Feature.h"
#include "kachakacha/modeling/ExtrudeInput.h"

#include <QString>
#include <QComboBox>
#include <QPushButton>
#include <QDoubleSpinBox>
#include <QPointF>
#include <QApplication>
#include <QEvent>
#include <QEventLoop>
#include <QKeyEvent>
#include <QObject>
#include <QTimer>
#include <QImage>
#include <QPainter>
#include <QRgb>
#include <QMouseEvent>
#include "kachakacha/app/Selection.h"
#include "kachakacha/modeling/ToolController.h"

#include <algorithm>
#include <cmath>
#include <variant>
#include <string>
#include <vector>

namespace kachakacha::v2::selftest {
namespace {

using kachakacha::v2::app::Shelf;
using kachakacha::v2::app::UiMode;
using kachakacha::v2::modeling::ExtrudeDirectionMode;
using kachakacha::v2::modeling::ExtrudeExtentMode;

//! 矩形を引き、拾って、押し出しを構えるところまで。
[[nodiscard]] bool ArmExtrude(V2MainWindow& window)
{
    window.RunCommand("file.new");
    if (!Explain("手で矩形を引ける", DrawRectangleByHand(window))
        || !Explain("引いた線を画面から拾える", ClickOnAnyCurve(window, Qt::NoModifier))) {
        return false;
    }
    window.SetMode(UiMode::Part);
    window.RunCommand("part.extrude");
    return Explain("押し出しの棚が構える",
        window.Viewport().ExtrudeHandleShown() && window.ShelfShown(Shelf::Extrude));
}

[[nodiscard]] bool CaseLiveExtrudeFooter(V2MainWindow& window)
{
    if (!ArmExtrude(window)) return false;
    auto* field = window.findChild<QDoubleSpinBox*>("extrudeDistance");
    if (!field || !field->isVisible()) return false;
    const auto before = window.Session().GetDocument().Revision();
    for (const double sign : {1., -1.}) {
        for (const double length : {.1, .125, .3, .6, .75, 1., 1.5, 2.5, 10., 12.375}) {
            const double value = sign*length;
            field->setValue(value);
            const auto text = QString::number(value, 'f', std::floor(length) == length ? 1 : 3);
            auto number = text;
            while (number.endsWith('0') && !number.endsWith(".0")) number.chop(1);
            const auto expected = " / " + number + "mm / ";
            if (!Explain("typed distance updates footer", window.ToolFooterTextJa().contains(expected))) return false;
            window.UpdateExtrudePreview(-value);
            const auto opposite = sign == 1. ? "-" + number : number.mid(1);
            if (!Explain("handle distance updates footer", window.ToolFooterTextJa().contains(" / " + opposite + "mm / "))) return false;
        }
    }
    return Explain("preview leaves source intact", before == window.Session().GetDocument().Revision());
}

//! HP-PA-01。範囲 5 通り・方向 7 通りが棚に並び、選ぶと要る欄だけが生えて、作る形へ届く。
[[nodiscard]] bool CaseExtrudeShelfListsAllExtentsAndDirections(V2MainWindow& window)
{
    if (!ArmExtrude(window)) {
        return false;
    }
    auto& dock = window.ExtrudeDock();
    if (!Explain((std::string("範囲は 5 通り(実際 ") + std::to_string(dock.ExtentLabels().size()) + ")").c_str(),
            dock.ExtentLabels().size() == 5)
        || !Explain((std::string("方向は 7 通り(実際 ") + std::to_string(dock.DirectionLabels().size()) + ")").c_str(),
            dock.DirectionLabels().size() == 7)
        || !Explain("最初は距離で、逆側の距離も相手も出ていない",
            dock.ExtentMode() == ExtrudeExtentMode::Distance && !dock.SecondDistanceShown()
                && !dock.TargetRowShown())) {
        return false;
    }
    // 非対称(両方向に別々の距離)を選ぶと逆側の距離が生え、作る形へ届く。
    // **人が選んだのと同じ道**(combo の signal を通す)で選ぶ。映すだけの ChooseExtent で
    // 選んで RefreshExtrudeFromDock を手で呼ぶと、配線が切れていても気づけない。
    if (!Explain("棚で「両方向に別々」を選べる", dock.PickExtent(ExtrudeExtentMode::TwoDistances))) {
        return false;
    }
    if (!Explain("選んだだけで作る形の範囲が変わる(棚の配線が生きている)",
            window.ExtrudeChoice().extent == ExtrudeExtentMode::TwoDistances)) {
        return false;
    }
    dock.SetSecondDistanceMm(3.0);
    window.RefreshExtrudeFromDock();
    if (!Explain("非対称では逆側の距離の欄が生える", dock.SecondDistanceShown())
        || !Explain("作る形の範囲が非対称", window.ExtrudeChoice().extent == ExtrudeExtentMode::TwoDistances)
        || !Explain("逆側の距離が届く", std::abs(window.ExtrudeChoice().secondDistanceMm - 3.0) < 1.0e-9)) {
        return false;
    }
    // 面までを選ぶと相手の欄が生える(作業平面が無ければその旨)。
    dock.ChooseExtent(ExtrudeExtentMode::ToTarget);
    window.RefreshExtrudeFromDock();
    if (!Explain("面までは相手の欄が生える", dock.TargetRowShown() && !dock.SecondDistanceShown())
        || !Explain("作る形の範囲が面まで", window.ExtrudeChoice().extent == ExtrudeExtentMode::ToTarget)) {
        return false;
    }
    // 数値で決める向きを選ぶと x y z の欄が生え、その値が向きになる。
    dock.ChooseExtent(ExtrudeExtentMode::Distance);
    if (!Explain("棚で「数値で決める」向きを選べる",
            dock.PickDirection(ExtrudeDirectionMode::CustomXYZ))) {
        return false;
    }
    dock.SetCustomDirection(kachakacha::v2::geometry::Vector3{0.0, 3.0, 4.0});
    window.RefreshExtrudeFromDock();
    const auto direction = window.ExtrudeDirectionNow();
    if (!Explain("作る形の向きが数値で決める", window.ExtrudeChoice().direction == ExtrudeDirectionMode::CustomXYZ)
        || !Explain((std::string("矢印が (0, 0.6, 0.8) を向く(y=") + std::to_string(direction.y) + " z="
                        + std::to_string(direction.z) + ")").c_str(),
            std::abs(direction.y - 0.6) < 1.0e-6 && std::abs(direction.z - 0.8) < 1.0e-6)) {
        return false;
    }
    // 核に無い欄は押せない形で理由が読める。
    if (!Explain("From は押せない形で理由がある", dock.FromBlockedReasonJa().contains(QStringLiteral("核")))
        || !Explain("テーパーは押せない形で理由がある", dock.TaperBlockedReasonJa().contains(QStringLiteral("核")))) {
        return false;
    }
    dock.ChooseDirection(ExtrudeDirectionMode::ProfileNormal);
    window.RefreshExtrudeFromDock();
    return Explain("Esc でやめられる", window.HandleToolKey(Qt::Key_Escape, nullptr))
        && Explain("押し出しの棚を維持する", window.ShelfShown(Shelf::Extrude))
        && Explain("下見だけ取り消す", !window.Viewport().ExtrudeHandleShown());
}

//! HP-PA-02。左右対称を棚で選んで Enter すると、対称で作られる(下見と確定が同じ値)。
[[nodiscard]] bool CaseSymmetricExtentFromShelfReachesTheSolid(V2MainWindow& window)
{
    if (!ArmExtrude(window)) {
        return false;
    }
    auto& dock = window.ExtrudeDock();
    dock.ChooseExtent(ExtrudeExtentMode::SymmetricDistance);
    window.RefreshExtrudeFromDock();
    if (!Explain("作る形の範囲が左右対称",
            window.ExtrudeChoice().extent == ExtrudeExtentMode::SymmetricDistance)) {
        return false;
    }
    window.RunCommand("part.extrude");   // 確定
    if (!Explain((std::string("立体ができる(帯は ") + window.StatusText().toStdString() + ")").c_str(),
            CountOfKind(window, kachakacha::v2::domain::EntityKind::Part) == 1)) {
        return false;
    }
    bool symmetric = false;
    for (const auto& feature : window.Session().GetDocument().Snapshot().features) {
        const auto* definition =
            std::get_if<kachakacha::v2::domain::ExtrudeDefinition>(&feature.definition);
        if (definition != nullptr) {
            symmetric = definition->extentMode
                == static_cast<int>(ExtrudeExtentMode::SymmetricDistance);
        }
    }
    return Explain("保存された作り方も左右対称", symmetric);
}


[[nodiscard]] bool CaseExtrudeToolFirstAfterDrawing(V2MainWindow& window)
{
    window.RunCommand("file.new");
    if (!DrawRectangleByHand(window)) return false;
    window.Viewport().SelectAt(QPointF(2, 2), Qt::NoModifier);
    window.SelectTool(kachakacha::v2::modeling::DrawingTool::Line);
    window.SetMode(UiMode::Part);
    window.RunCommand("part.extrude");
    if (!Explain("描画道具から押し出しへ持ち替える", window.Session().CurrentTool()
            == kachakacha::v2::modeling::DrawingTool::Select)) return false;
    if (!ClickOnAnyCurve(window, Qt::NoModifier)) return false;
    if (!Explain("ツールから入って輪郭を拾うと下見になる", window.Viewport().ExtrudeHandleShown())) return false;
    auto& dock = window.ExtrudeDock();
    (void)dock.PickDirection(ExtrudeDirectionMode::WorldZ);
    dock.TypeDistanceMm(7.0);
    dock.SetSecondDistanceMm(3.0);
    (void)dock.PickExtent(ExtrudeExtentMode::TwoDistances);
    const auto& loops = window.Viewport().ExtrudeHandlePreview();
    if (!Explain("非対称の下見は -3 mm と +7 mm", loops.size() >= 2
            && std::abs(loops[0][0].z + 3.0) < 1.0e-6
            && std::abs(loops[1][0].z - 7.0) < 1.0e-6)) return false;
    dock.PressReverse();
    const auto& reversed = window.Viewport().ExtrudeHandlePreview();
    if (!Explain("反転は両方の側に作用する", std::abs(reversed[0][0].z - 3.0) < 1.0e-6
            && std::abs(reversed[1][0].z + 7.0) < 1.0e-6)) return false;
    dock.PressConfirm();
    if (!window.SaveAndReopen(QStringLiteral("extrude-two-sides.kcd2"))) return false;
    for (const auto& shape : window.Viewport().ShapeViews()) {
        if (!shape.surface) return Explain("再読込しても非対称の距離を保持する",
            std::abs(shape.mesh.minimum.z + 7.0) < 1.0e-5 && std::abs(shape.mesh.maximum.z - 3.0) < 1.0e-5);
    }
    return false;
}

[[nodiscard]] bool RefreshFixture(V2MainWindow& window)
{
    const auto selected = window.Viewport().Selection();
    if (!window.SaveAndReopen(QStringLiteral("extrude-fixture.kcd2"))) return false;
    window.Viewport().SetSelection(selected);
    return true;
}

[[nodiscard]] bool MakeCurvedGuide(V2MainWindow& window)
{
    using kachakacha::v2::geometry::CurveSegment;
    window.RunCommand("file.new");
    for (const double y : {0.0, 8.0}) {
        const auto curve = CurveSegment::MakeCubicBezier({{0,y,0}, {3,y,5}, {7,y,5}, {10,y,0}});
        if (!curve.HasValue() || !window.Session().AddWire({curve.Value()}, false, "曲面の断面").committed) return false;
    }
    if (!RefreshFixture(window)) return false;
    window.Viewport().SetSelection(kachakacha::v2::app::SelectAllOfKind(
        window.Session().GetDocument().Snapshot(), kachakacha::v2::domain::EntityKind::Wire));
    window.CreateGuideSurfaceFromSelection();
    return Explain("曲がった面の入力を用意できる", CountOfKind(window, kachakacha::v2::domain::EntityKind::GuideSurface) == 1);
}

[[nodiscard]] bool CaseCurvedFaceExtrudeWithDirectionLine(V2MainWindow& window)
{
    if (!MakeCurvedGuide(window)) return false;
    const auto line = kachakacha::v2::geometry::CurveSegment::MakeLine({20,0,0}, {20,3,4});
    if (!window.Session().AddWire({line.Value()}, false, "斜め方向").committed) return false;
    if (!RefreshFixture(window)) return false;
    window.Viewport().SetViewDirection(ViewDirection::Isometric);
    window.RunCommand("view.fit_all");
    window.Viewport().SelectAt(QPointF(2,2), Qt::NoModifier);
    window.SetMode(UiMode::Part);
    window.RunCommand("part.extrude");
    if (!ClickOnAnyGuideSurface(window)) return false;
    if (!Explain("面を後から選んで押し出しを開始できる", window.Viewport().ExtrudeHandleShown())) return false;
    auto& dock = window.ExtrudeDock();
    (void)dock.PickDirection(ExtrudeDirectionMode::SelectedVector);
    auto* reference = window.findChild<QComboBox*>(QStringLiteral("extrudeDirectionReference"));
    if (reference == nullptr) return false;
    reference->setCurrentIndex(reference->findText(QStringLiteral("斜め方向")));
    dock.TypeDistanceMm(5.0);
    if (!Explain("選んだ線の方向へ下見が向く", std::abs(window.Viewport().ExtrudeHandleDirection().y - 0.6) < 1.0e-6
            && !window.Viewport().ExtrudePreviewFaces().empty())) return false;
    dock.PressConfirm();
    if (!Explain("曲面のまま立体化できる", CountOfKind(window, kachakacha::v2::domain::EntityKind::Part) == 1)) return false;
    if (!window.SaveAndReopen(QStringLiteral("curved-face-extrude.kcd2"))) return false;
    for (const auto& shape : window.Viewport().ShapeViews()) {
        if (!shape.surface) return Explain("曲面の押し出しを保存・再生成できる", shape.mesh.closed && shape.mesh.maximum.y > 10.9);
    }
    return false;
}

[[nodiscard]] bool CaseExtrudeToInclinedLine(V2MainWindow& window)
{
    if (!ArmExtrude(window)) return false;
    window.ExtrudeDock().PressCancel();
    window.RunCommand("selection.activate");
    if (!ClickOnAnyCurve(window, Qt::NoModifier)) return false;
    const auto line = kachakacha::v2::geometry::CurveSegment::MakeLine({-200,0,20}, {200,0,40});
    if (!window.Session().AddWire({line.Value()}, false, "斜め終端").committed) return false;
    if (!RefreshFixture(window)) return false;
    window.RunCommand("part.extrude");
    auto& dock = window.ExtrudeDock();
    (void)dock.PickDirection(ExtrudeDirectionMode::WorldZ);
    (void)dock.PickExtent(ExtrudeExtentMode::ToTarget);
    auto* target = window.findChild<QComboBox*>(QStringLiteral("extrudeStopReference"));
    if (target == nullptr) return false;
    target->setCurrentIndex(target->findText(QStringLiteral("斜め終端（線の傾きまで）")));
    if (!Explain("線の斜面までプレビューされる", !window.Viewport().ExtrudePreviewFaces().empty())) return false;
    dock.PressConfirm();
    if (!Explain("斜め終端の立体になる", CountOfKind(window, kachakacha::v2::domain::EntityKind::Part) == 1)) return false;
    if (!window.SaveAndReopen(QStringLiteral("extrude-inclined-stop.kcd2"))) return false;
    for (const auto& shape : window.Viewport().ShapeViews()) {
        if (shape.surface) continue;
        bool onCap = false;
        for (const auto& edge : shape.mesh.edges) for (const auto& point : {edge.front(), edge.back()}) {
            if (point.z > 1.0) {
                if (std::abs(point.z - (0.05 * point.x + 30.0)) > 1.0e-4) return false;
                onCap = true;
            }
        }
        return Explain("再生成した終端も線を含む斜面", onCap);
    }
    return false;
}


[[nodiscard]] bool CaseBrowseExtrudeTargets(V2MainWindow& window, bool cancel)
{
    if (!ArmExtrude(window)) return false;
    auto& dock = window.ExtrudeDock();
    dock.PressCancel();
    window.RunCommand("selection.activate");
    if (!ClickOnAnyCurve(window, Qt::NoModifier)) return false;
    for (int i = 0; i < 10; ++i) {
        const double start = 1. + 2*i;
        const auto line = geometry::CurveSegment::MakeLine({-200,0,start}, {200,0,start+1});
        if (!window.Session().AddWire({line.Value()}, false, "limit" + std::to_string(i)).committed)
            return false;
    }
    if (!RefreshFixture(window)) return false;
    window.RunCommand("part.extrude");
    (void)dock.PickDirection(ExtrudeDirectionMode::WorldZ);
    (void)dock.PickExtent(ExtrudeExtentMode::ToTarget);
    auto* field = window.findChild<QComboBox*>("extrudeStopReference");
    if (!field) return false;
    auto* delay = field->findChild<QTimer*>("extrudeTargetDelay");
    if (!delay) return false;
    const auto revision = window.Session().GetDocument().Revision();
    const auto move = [&](int key) {
        QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
        QApplication::sendEvent(field, &press);
        QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
        QApplication::sendEvent(field, &release);
        return dock.TargetPreviewPending() && !dock.CanConfirm()
            && window.Viewport().ExtrudePreviewFaces().empty() && window.Viewport().ExtrudeHandlePreview().empty();
    };
    for (int i = 0; i < (cancel ? 1 : 10); ++i) {
        const int first = field->findText(QStringLiteral("limit%1（始点まで）").arg(i));
        if (first < 1) return false;
        field->setCurrentIndex(first-1);
        for (int j = 0; j < 2; ++j) {
            if (!Explain("連続選択中は旧結果を表示・確定しない",
                move(Qt::Key_Down) && move(Qt::Key_Up) && move(Qt::Key_Down))) return false;
            QEventLoop wait;
            QObject::connect(delay, &QTimer::timeout, &wait, &QEventLoop::quit);
            QTimer::singleShot(2000, &wait, &QEventLoop::quit);
            wait.exec(QEventLoop::ExcludeUserInputEvents);
            double maximum = 0;
            for (const auto& face : window.Viewport().ExtrudePreviewFaces())
                for (const auto& p : face) maximum = std::max(maximum, p.z);
            if (!Explain("最後の端点までの下見だけを表示する", !dock.TargetPreviewPending()
                && dock.CanConfirm() && field->currentIndex() == first+j && std::abs(maximum-(1.+2*i+j)) < 1.e-6
                && revision == window.Session().GetDocument().Revision())) return false;
        }
    }
    if (!move(Qt::Key_Up)) return false;
    if (cancel) {
        dock.PressCancel();
        return !dock.TargetPreviewPending() && revision == window.Session().GetDocument().Revision()
            && !window.Viewport().ExtrudeHandleShown();
    }
    dock.PressConfirm();
    if (dock.TargetPreviewPending() || CountOfKind(window, domain::EntityKind::Part) != 1
        || !window.SaveAndReopen(QStringLiteral("extrude-target-arrow.kcd2"))) return false;
    for (const auto& shape : window.Viewport().ShapeViews()) {
        if (!shape.surface) return shape.mesh.closed && std::abs(shape.mesh.maximum.z-19.) < 1.e-6;
    }
    return false;
}

[[nodiscard]] bool CheckExtrudeStopsAtCurvedFace(V2MainWindow& window, double offset, bool direct)
{
    using namespace kachakacha::v2;
    if (!MakeCurvedGuide(window)) return false;
    std::vector<geometry::CurveSegment> segments;
    const std::vector<geometry::Vector3> points{{1,1,-5},{9,1,-5},{9,7,-5},{1,7,-5}};
    for (std::size_t i = 0; i < points.size(); ++i) segments.push_back(
        geometry::CurveSegment::MakeLine(points[i], points[(i + 1) % points.size()]).Value());
    const auto wire = window.Session().AddWire(segments, false, "押す輪郭");
    if (!wire.committed || !RefreshFixture(window)) return false;
    app::SelectionSet selection;
    selection.entityIds = wire.createdEntityIds;
    window.Viewport().SetSelection(selection);
    window.SetMode(UiMode::Part);
    window.RunCommand("part.extrude");
    auto& dock = window.ExtrudeDock();
    (void)dock.PickDirection(ExtrudeDirectionMode::WorldZ);
    (void)dock.PickExtent(ExtrudeExtentMode::ToTarget);
    auto* target = window.findChild<QComboBox*>(QStringLiteral("extrudeStopReference"));
    if (target == nullptr) return false;
    if(direct) {
        auto* button=window.findChild<QPushButton*>(QStringLiteral("extrudePickStop"));
        if(!button || !button->isVisible())return false;
        const auto before=window.Viewport().Selection().entityIds;
        button->click();
        std::optional<QPointF> stopPoint;
        kachakacha::v2::base::EntityId stopId;
        for(const auto& shape:window.Viewport().ShapeViews()) {
            if(!shape.surface || shape.mesh.triangles.empty())continue;
            const auto& t=shape.mesh.triangles.front();
            const auto screen=window.Viewport().Mapping().Project((t.points[0]+t.points[1]+t.points[2])*(1.0/3.0));
            if(screen){stopPoint=QPointF(screen->x,screen->y);stopId=shape.entityId;break;}
        }
        if(!stopPoint)return false;
        window.Viewport().SelectAt(*stopPoint,Qt::NoModifier);
        if(!Explain("3Dで終端面を選択できる",dock.TargetEntityId()==stopId))return false;
        if(!Explain("終端の選択が押す輪郭を置き換えない",window.Viewport().Selection().entityIds==before))return false;
        auto* amount=window.findChild<QDoubleSpinBox*>(QStringLiteral("extrudeStopOffset"));
        if(!amount || !amount->isVisible())return false;
        amount->setValue(offset);
        if(!Explain("終端オフセットが作る形へ届く",window.ExtrudeChoice().targetOffsetMm==offset))return false;
    } else {
        for (int i = 0; i < target->count(); ++i) {
            if (target->itemText(i).contains(QStringLiteral("（面まで）"))) { target->setCurrentIndex(i); break; }
        }
    }
    if (!Explain("曲面で止まる実形状の下見", !window.Viewport().ExtrudePreviewFaces().empty())) return false;
    dock.PressConfirm();
    if (!Explain("曲面まで閉じた立体になる", CountOfKind(window, domain::EntityKind::Part) == 1)) return false;
    if (!window.SaveAndReopen(QStringLiteral("extrude-curved-stop.kcd2"))) return false;
    for (const auto& shape : window.Viewport().ShapeViews()) {
        if (!shape.surface) return Explain("再生成した終端に曲がりが残る", shape.mesh.closed
            && std::abs(shape.mesh.minimum.z + 5.0) < 1.0e-4 && shape.mesh.maximum.z > 3.5+offset && shape.mesh.maximum.z < 4.0+offset);
    }
    return false;
}

bool CaseSolidFaceTerminalOffset(V2MainWindow& window)
{
    using namespace kachakacha::v2;
    if(!ArmExtrude(window))return false;
    auto& dock=window.ExtrudeDock();
    (void)dock.PickExtent(ExtrudeExtentMode::Distance);
    (void)dock.PickDirection(ExtrudeDirectionMode::WorldZ);
    dock.SetDistanceMm(20);window.RefreshExtrudeFromDock();dock.PressConfirm();
    if(!Explain("終端に使う立体を作れる",CountOfKind(window,domain::EntityKind::Part)==1))return false;
    std::vector<geometry::CurveSegment> curves;
    const std::vector<geometry::Vector3> points{{-5,-5,-5},{5,-5,-5},{5,5,-5},{-5,5,-5}};
    for(std::size_t i=0;i<points.size();++i)curves.push_back(geometry::CurveSegment::MakeLine(points[i],points[(i+1)%points.size()]).Value());
    const auto added=window.Session().AddWire(curves,false,"フェイス終端の輪郭");
    if(!added.committed||!RefreshFixture(window))return false;
    app::SelectionSet selected;selected.entityIds=added.createdEntityIds;window.Viewport().SetSelection(selected);
    window.RunCommand("part.extrude");(void)dock.PickDirection(ExtrudeDirectionMode::WorldZ);
    (void)dock.PickExtent(ExtrudeExtentMode::ToTarget);
    auto* pick=window.findChild<QPushButton*>("extrudePickStop");if(!pick)return false;pick->click();
    (void)dock.PickExtent(ExtrudeExtentMode::Distance);
    if(!Explain("面までをやめたら隠れた終端選択を残さない",!window.Viewport().ReferencePickPending()))return false;
    (void)dock.PickExtent(ExtrudeExtentMode::ToTarget);pick->click();
    auto* offset=window.findChild<QDoubleSpinBox*>("extrudeStopOffset");if(!offset)return false;
    offset->setValue(-0.5);
    if(!Explain("終端オフセットを調整しても面選択を維持",window.Viewport().ReferencePickPending()))return false;
    const geometry::Vector3 facePoint{15, 0, 20};
    window.Viewport().SetViewCenter(facePoint);
    const auto point=window.Viewport().Mapping().Project(facePoint);if(!point)return false;
    const QPointF screen(point->x,point->y);
    QMouseEvent move(QEvent::MouseMove,screen,screen,Qt::NoButton,Qt::NoButton,Qt::NoModifier);
    QMouseEvent press(QEvent::MouseButtonPress,screen,screen,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
    QMouseEvent release(QEvent::MouseButtonRelease,screen,screen,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(&window.Viewport(),&move);
    const auto hit = window.Viewport().CurrentCandidate();
    if (!Explain("クリック位置に立体の上面が見えている", hit && hit->pickedFaceIndex
        && std::abs(hit->hitPoint.z - facePoint.z) < 1e-5)) return false;
    QApplication::sendEvent(&window.Viewport(),&press);
    QApplication::sendEvent(&window.Viewport(),&release);
    if(!Explain("3Dクリックで立体のフェイスを終端に保持",!dock.TargetFaceBrep().empty()
        &&window.Viewport().Selection().entityIds==selected.entityIds))return false;
    auto* capMode=window.findChild<QComboBox*>("endCapMode");
    auto* capPick=window.findChild<QPushButton*>("endCapPick");if(!capMode||!capPick)return false;
    capMode->setCurrentIndex(2);capPick->click();
    capMode->setCurrentIndex(0);
    if(!Explain("自動の向きへ戻すと基準面選択を解除",!window.Viewport().ReferencePickPending()))return false;
    capMode->setCurrentIndex(2);capPick->click();
    offset->setValue(-0.25);offset->setValue(-0.5);
    if(!Explain("向きの基準面も設定変更で選択解除されない",window.Viewport().ReferencePickPending()
        &&capPick->isChecked()))return false;
    QApplication::sendEvent(&window.Viewport(),&move);
    QApplication::sendEvent(&window.Viewport(),&press);
    QApplication::sendEvent(&window.Viewport(),&release);
    if(!Explain("マウスで終端の向きを選び元の輪郭を保持",!window.Viewport().ReferencePickPending()
        &&!capPick->isChecked()&&std::abs(dock.EndCap().referenceNormal.z)>0.999
        &&window.Viewport().Selection().entityIds==selected.entityIds))return false;
    if(!Explain("フェイスの手前0.5mmの下見",!window.Viewport().ExtrudePreviewFaces().empty()))return false;
    dock.PressConfirm();
    if(!Explain("フェイスまでの立体を確定",CountOfKind(window,domain::EntityKind::Part)==2))return false;
    window.RunCommand("edit.undo");if(CountOfKind(window,domain::EntityKind::Part)!=1)return false;
    window.RunCommand("edit.redo");if(CountOfKind(window,domain::EntityKind::Part)!=2)return false;
    if(!window.SaveAndReopen(QStringLiteral("extrude-solid-face-offset.kcd2")))return false;
    for(const auto& shape:window.Viewport().ShapeViews())if(!shape.surface&&shape.mesh.minimum.z < -4.0)
        return Explain("保存後も元面-5から終端19.5までの閉じた立体",shape.mesh.closed
            &&std::abs(shape.mesh.minimum.z+5)<1e-5&&std::abs(shape.mesh.maximum.z-19.5)<1e-5);
    return false;
}

bool CaseExtrudeStopsAtCurvedFace(V2MainWindow& window) {return CheckExtrudeStopsAtCurvedFace(window,0,false);}
bool CaseExtrudeDirectStopOffset(V2MainWindow& window) {return CheckExtrudeStopsAtCurvedFace(window,-0.5,true);}
} // namespace

static bool CaseEscapeRetainsExtrudeSettings(V2MainWindow& window)
{
    if (!ArmExtrude(window)) return false;
    auto& dock = window.ExtrudeDock();
    if (!dock.PickExtent(ExtrudeExtentMode::TwoDistances)) return false;
    dock.SetSecondDistanceMm(7.0);
    window.RefreshExtrudeFromDock();
    const auto revision = window.Session().GetDocument().Revision();
    for (int i = 0; i < 2; ++i) {
        if (!window.HandleToolKey(Qt::Key_Escape, nullptr)) return false;
    }
    if (!Explain("Esc twice keeps extrude and settings, discards preview without editing document",
        window.ShelfShown(Shelf::Extrude) && !window.Viewport().ExtrudeHandleShown()
        && window.Session().GetDocument().Revision() == revision
        && dock.ExtentMode() == ExtrudeExtentMode::TwoDistances
        && std::abs(window.ExtrudeChoice().secondDistanceMm - 7.0) < 1e-9)) return false;
    if (!ClickOnAnyCurve(window, Qt::NoModifier)) return false;
    if (!Explain("pick next profile without selecting extrude again",
        window.Viewport().ExtrudeHandleShown())) return false;
    if (!window.HandleToolKey(Qt::Key_Return, nullptr)) return false;
    return Explain("resumed extrusion creates exactly one solid",
        CountOfKind(window, kachakacha::v2::domain::EntityKind::Part) == 1);
}

[[nodiscard]] bool SignedWireExtent(V2MainWindow& window, ExtrudeExtentMode extent)
{
    using namespace kachakacha::v2;
    if (!ArmExtrude(window)) return false;
    auto& dock = window.ExtrudeDock();
    auto* field = window.findChild<QDoubleSpinBox*>("extrudeDistance");
    if (!field) return false;
    dock.ChooseDirection(ExtrudeDirectionMode::WorldZ);
    dock.ChooseExtent(extent);
    constexpr double second = .425;
    dock.SetSecondDistanceMm(second);
    const auto before = window.Session().GetDocument().Revision();
    for (bool reverse : {true, false}) {
        dock.SetReversed(reverse);
        for (double sign : {1., -1.}) {
            for (double length : {.1, .3, .6, 2.5, 10.}) {
                field->setValue(sign * length);
                window.RefreshExtrudeFromDock();
                const auto& paths = window.Viewport().ExtrudeHandlePreview();
                const double direction = reverse ? -sign : sign;
                const bool symmetric = extent == ExtrudeExtentMode::SymmetricDistance;
                const double from = symmetric ? -.5 * length :
                    extent == ExtrudeExtentMode::TwoDistances ? -second : 0.;
                const double to = symmetric ? .5 * length : length;
                if (!Explain("符号と反転が下見の両端に一度だけ反映される",
                    paths.size() >= 2 && !paths[0].empty() && !paths[1].empty()
                    && std::abs(paths[0].front().z - direction * from) < 1.e-8
                    && std::abs(paths[1].front().z - direction * to) < 1.e-8
                    && window.Session().GetDocument().Revision() == before)) return false;
            }
        }
    }
    if (!window.HandleToolKey(Qt::Key_Return, nullptr)
        || !Explain("負方向の下見を確定できる", CountOfKind(window, domain::EntityKind::Part) == 1)) return false;
    for (const auto& feature : window.Session().GetDocument().Snapshot().features) {
        if (const auto* def = std::get_if<domain::ExtrudeDefinition>(&feature.definition)) {
            return Explain("確定した形に負方向と距離の大きさを保存",
                def->direction.z < -0.999999 && def->distance.value == 10.
                && def->extentMode == static_cast<int>(extent)
                && (extent != ExtrudeExtentMode::TwoDistances || std::abs(def->secondDistanceMm - second) < 1.e-8));
        }
    }
    return false;
}

static bool CaseOpaqueMaterialPreview(V2MainWindow&)
{
    using namespace v2preview;
    // Concave profile with a counter and an island. Its rear edge must
    // disappear over stock without obscuring either empty region.
    const Paths loops{
        {{-8,-7,0},{8,-7,0},{8,2,0},{4,2,0},{4,7,0},{-8,7,0},{-8,-7,0}},
        {{-3,-3,0},{3,-3,0},{3,3,0},{-3,3,0},{-3,-3,0}},
        {{-1,-1,0},{1,-1,0},{1,1,0},{-1,1,0},{-1,-1,0}}
    };
    Paths faces;
    AppendCaps(loops, faces);
    for (int k = 0; k < 20; ++k) {
        const double sign = k % 2 ? -1. : 1.;
        const auto forward = geometry::Normalized(Point{.03 * (k - 10), .1 * (k % 3), sign});
        const auto map = geometry::MakeOrthographicMapping({}, forward, {0,1,0},
            22. + k % 5, 320, 280);
        const Paths edges{{Point{-7,0,0} + forward, Point{-4,0,0} + forward}};
        const auto render = [&](QRgb background, const Paths& lines) {
            QImage image(320, 280, QImage::Format_ARGB32);
            image.fill(background);
            QPainter painter(&image);
            DrawMaterial(painter, map, forward, lines, faces);
            painter.end();
            return image;
        };
        const auto dark = render(qRgb(0,0,0), edges);
        const auto light = render(qRgb(255,255,255), {});
        const auto solid = [&](Point point) {
            const auto p = map.Project(point);
            return p && dark.pixel(int(p->x), int(p->y)) == light.pixel(int(p->x), int(p->y));
        };
        if (!Explain("下見の手前は不透明で、窓穴と切欠きは背景を残す",
            solid({-5,0,0}) && solid({0,0,0}) && !solid({2,0,0}) && !solid({6,4,0}))) return false;
        if (!Explain("手前の面を通して裏側の線を描かない",
            dark == render(qRgb(0,0,0), {}))) return false;
    }
    return true;
}

std::vector<SelfTestCase> PartPanelCases()
{
    return {
        {"HP-PA-15 終端20か所の連続選択と直後の確定・再読込", [](V2MainWindow& w) {
            return CaseBrowseExtrudeTargets(w, false); }},
        {"HP-PA-16 終端選択の直後に中止すると下見も取り消す", [](V2MainWindow& w) {
            return CaseBrowseExtrudeTargets(w, true); }},
        {"HP-PA-10 不透明な下見の穴・切欠き・裏側の線を正逆20視点で検査", CaseOpaqueMaterialPreview},
        {"HP-PA-09 solid face terminal offset undo save",CaseSolidFaceTerminalOffset},
        {"HP-PA-08 direct surface stop and negative offset survive save", CaseExtrudeDirectStopOffset},
        {"HP-PA-07 Esc retains extrude settings and next profile can commit", CaseEscapeRetainsExtrudeSettings},
        {"HP-PA-06 任意曲面を終端として押し出し、保存・再生成", CaseExtrudeStopsAtCurvedFace},
        {"HP-PA-03 ツール先行で輪郭を選び、非対称と反転を保存後も維持", CaseExtrudeToolFirstAfterDrawing},
        {"HP-PA-04 曲面を後から選び、直線方向に押し出して保存・再生成", CaseCurvedFaceExtrudeWithDirectionLine},
        {"HP-PA-05 斜めの線の面まで押し出して保存・再生成", CaseExtrudeToInclinedLine},
        {"HP-PA-01 押し出しの棚に範囲 5 通り・方向 7 通りが並び、要る欄だけ生えて作る形へ届く",
            CaseExtrudeShelfListsAllExtentsAndDirections},
        {"HP-PA-11 押し出しの距離入力とドラッグを下部に反映", CaseLiveExtrudeFooter},
        {"HP-PA-12 負の距離でワイヤーを押し出す", [](V2MainWindow& w) {
            return SignedWireExtent(w, ExtrudeExtentMode::Distance); }},
        {"HP-PA-13 負の距離で対称に押し出す", [](V2MainWindow& w) {
            return SignedWireExtent(w, ExtrudeExtentMode::SymmetricDistance); }},
        {"HP-PA-14 負の距離で両側別に押し出す", [](V2MainWindow& w) {
            return SignedWireExtent(w, ExtrudeExtentMode::TwoDistances); }},
        {"HP-PA-02 棚で選んだ左右対称が確定した立体に残る", CaseSymmetricExtentFromShelfReachesTheSolid},
    };
}

} // namespace kachakacha::v2::selftest
