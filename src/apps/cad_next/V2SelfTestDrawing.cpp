#include <QComboBox>
//! 作図の棚(V1 の「作図」タブ)のケース。
//!
//! 円弧の作り方、補助線として作図、指定した点を作図点として残す、数値で線を作る。
//! core(ToolSettings / DirectWireEntry)は前から揃っていたが、画面から触る道が無かった。
//! ここでは「棚を通って道具の振る舞いと文書が変わるか」を見る。

#include "V2SelfTest.h"

#include "V2DisplayDock.h"
#include "V2CornerDock.h"
#include "V2OperationPanelHost.h"
#include "V2DrawingDock.h"
#include "V2EntityTree.h"
#include "V2GridDock.h"
#include "V2MeasureDock.h"
#include "V2ParameterDock.h"
#include "V2MainWindow.h"
#include "V2Ribbon.h"
#include "V2Viewport.h"

#include "kachakacha/app/CommandParameters.h"
#include "kachakacha/app/DirectWireEntry.h"
#include "kachakacha/app/MeasurePanel.h"
#include "kachakacha/app/Selection.h"
#include "kachakacha/modeling/ToolController.h"
#include "kachakacha/geometry/CurveIntersection.h"
#include "kachakacha/geometry/WireChain.h"

#include <QColor>
#include <QAction>
#include <QContextMenuEvent>
#include <QDoubleSpinBox>
#include <QApplication>
#include <QMouseEvent>
#include <QEvent>
#include <QFileInfo>
#include <QMenu>
#include <QObject>
#include <QPoint>
#include <QPointF>
#include <QPushButton>
#include <QString>
#include <QTemporaryDir>
#include <QTimer>
#include <QTreeWidgetItem>

#include <cmath>
#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <utility>

namespace kachakacha::v2::selftest {
namespace {

using kachakacha::v2::domain::EntityKind;
using kachakacha::v2::modeling::ArcMode;
using kachakacha::v2::modeling::DrawingTool;
using kachakacha::v2::modeling::ToolSettings;

//! 上から見て、幅 200mm が画面に入る状態。1mm が何 px かを返す。
[[nodiscard]] double PrepareTopView(V2MainWindow& window)
{
    auto& viewport = window.Viewport();
    viewport.SetViewDirection(ViewDirection::Top);
    viewport.SetVisibleWidthMm(200.0);
    return viewport.width() / 200.0;
}

[[nodiscard]] bool CaseArcModeFromDock(V2MainWindow& window)
{
    // 「両端 + 半径」にすると、円弧は2点で決まり、半径は欄の値になる。
    const double pxPerMm = PrepareTopView(window);
    auto& viewport = window.Viewport();
    ToolSettings settings;
    settings.arcMode = ArcMode::EndpointsAndRadius;
    settings.radiusMm = 30.0;
    window.DrawingDock().SetSettings(settings);
    window.SelectTool(DrawingTool::Arc);
    const int before = CountOfKind(window, EntityKind::Wire);
    const QPointF center(viewport.width() * 0.5, viewport.height() * 0.5);
    viewport.ClickAt(center);
    viewport.ClickAt(QPointF(center.x() + 40.0 * pxPerMm, center.y()));
    if (!Explain((std::string("2点で円弧ができる(") + window.StatusText().toStdString()
                     + ")").c_str(),
            CountOfKind(window, EntityKind::Wire) == before + 1)) {
        return false;
    }
    const auto& curves = window.Session().Scene().curves;
    if (!Explain("種類が円弧",
            !curves.empty()
                && curves.back().segment.Kind() == kachakacha::v2::geometry::CurveKind::CircularArc)) {
        return false;
    }
    // 弦 40mm、半径 30mm。中点から円弧の中央までの矢高は r - sqrt(r² - 20²)。
    const auto start = curves.back().segment.StartPoint();
    const auto end = curves.back().segment.EndPoint();
    const auto middle = curves.back().segment.Evaluate(0.5);
    const double sagitta = (middle - (start + end) * 0.5).Length();
    const double expected = 30.0 - std::sqrt(30.0 * 30.0 - 20.0 * 20.0);
    if (!Explain((std::string("半径 30 の矢高(") + std::to_string(sagitta) + " と "
                     + std::to_string(expected) + ")").c_str(),
            std::abs(sagitta - expected) < 0.05)) {
        return false;
    }
    auto* flip = window.findChild<QPushButton*>(QStringLiteral("arcFlipNormal"));
    if (!Explain("反転ボタンがある", flip != nullptr)) return false;
    viewport.ClickAt(center);
    flip->click();
    if (!Explain("反転しても始点を保持", window.Session().PlacedPointCount() == 1)) return false;
    if (!Explain("反転が設定に反映", window.DrawingDock().Settings().sweepAngleRad < 0)) return false;
    // 3点へ戻すと、また3点要る。
    settings.arcMode = ArcMode::ThreePoints;
    window.DrawingDock().SetSettings(settings);
    window.SelectTool(DrawingTool::Arc);
    viewport.ClickAt(center);
    viewport.ClickAt(QPointF(center.x() + 40.0 * pxPerMm, center.y()));
    return Explain("3点では2点で確定しない",
        CountOfKind(window, EntityKind::Wire) == before + 1);
}

[[nodiscard]] bool CaseConstructionAndKeepPointsFromDock(V2MainWindow& window)
{
    // 補助線として作図・指定した点を作図点として残す。線と点はひとまとまりで戻せる。
    const double pxPerMm = PrepareTopView(window);
    auto& viewport = window.Viewport();
    ToolSettings settings;
    settings.construction = true;
    settings.keepPoints = true;
    window.DrawingDock().SetSettings(settings);
    window.SelectTool(DrawingTool::Line);
    const int wires = CountOfKind(window, EntityKind::Wire);
    const int points = CountOfKind(window, EntityKind::Point);
    const QPointF center(viewport.width() * 0.5, viewport.height() * 0.5);
    viewport.ClickAt(center);
    viewport.ClickAt(QPointF(center.x() + 50.0 * pxPerMm, center.y()));
    if (!Explain("線が1本増える", CountOfKind(window, EntityKind::Wire) == wires + 1)) {
        return false;
    }
    if (!Explain((std::string("指した2点が作図点として残る(実際は ")
                     + std::to_string(CountOfKind(window, EntityKind::Point) - points) + ")")
                     .c_str(),
            CountOfKind(window, EntityKind::Point) == points + 2)) {
        return false;
    }
    bool construction = false;
    for (const auto& entity : window.Session().GetDocument().Snapshot().entities) {
        if (entity.kind == EntityKind::Wire) {
            construction = entity.construction;
        }
    }
    if (!Explain("補助線になっている", construction)) {
        return false;
    }
    // 元に戻すのは一度で線も点も消える。
    window.RunCommand("edit.undo");
    if (!Explain("一度の取り消しで線も点も消える",
            CountOfKind(window, EntityKind::Wire) == wires
                && CountOfKind(window, EntityKind::Point) == points)) {
        return false;
    }
    // 外せば元どおり。
    window.DrawingDock().SetSettings(ToolSettings{});
    window.SelectTool(DrawingTool::Line);
    viewport.ClickAt(center);
    viewport.ClickAt(QPointF(center.x() + 50.0 * pxPerMm, center.y()));
    return Explain("既定では点を残さない",
        CountOfKind(window, EntityKind::Point) == points
            && CountOfKind(window, EntityKind::Wire) == wires + 1);
}

[[nodiscard]] bool CaseCoordinateRectangle(V2MainWindow& window)
{
    using Kind = kachakacha::v2::app::DirectWireKind;
    auto& dock = window.DrawingDock();
    for (const auto& [command, kind] : std::array<std::pair<const char*, Kind>, 5>{{
            {"draw.circle", Kind::PlanarCircle}, {"draw.arc", Kind::PlanarArc},
            {"draw.bezier", Kind::PlanarBezier}, {"draw.line", Kind::PlanarLine},
            {"draw.rectangle", Kind::PlanarRectangle}}}) {
        window.RunCommand(command);
        dock.SetInputModeIndex(1);
        if (!Explain(command, dock.DirectWire().kind == kind)) return false;
    }
    auto* create = window.findChild<QPushButton*>("drawingCreateCoordinates");
    if (!Explain("rectangle coordinate action", create && create->isVisible()
        && create->text().contains(QStringLiteral("矩形")))) return false;
    const auto set = [&window](const char* field, double value) {
        auto* spin = window.findChild<QDoubleSpinBox*>(field);
        if (!spin || !spin->isVisible()) return false;
        spin->setValue(value);
        return true;
    };
    const int before = CountOfKind(window, EntityKind::Wire);
    if (!set("drawingCoordinateP1_0", 7.25) || !set("drawingCoordinateP1_1", 2.5)
        || !set("drawingCoordinateP2_0", 7.25) || !set("drawingCoordinateP2_1", -6.5)) return false;
    create->click();
    if (!Explain("same column rejected", CountOfKind(window, EntityKind::Wire) == before)
        || !set("drawingCoordinateP2_0", -3.25)) return false;
    create->click();
    return Explain("diagonal creates a single wire", CountOfKind(window, EntityKind::Wire) == before + 1);
}

[[nodiscard]] bool CaseDirectWireFromDock(V2MainWindow& window)
{
    // 数値で線を作る。座標を打って「線を作る」。作れないときは理由が棚に出る。
    (void)PrepareTopView(window);
    kachakacha::v2::app::DirectWireRequest request;
    request.kind = kachakacha::v2::app::DirectWireKind::PlanarLine;
    request.points = {kachakacha::v2::geometry::Vector3{0.0, 0.0, 0.0},
        kachakacha::v2::geometry::Vector3{25.0, 0.0, 0.0}};
    window.DrawingDock().SetDirectWire(request, QStringLiteral("基準線"));
    const int before = CountOfKind(window, EntityKind::Wire);
    window.DrawingDock().PressCreateWire();
    if (!Explain((std::string("線が増える(") + window.StatusText().toStdString() + ")").c_str(),
            CountOfKind(window, EntityKind::Wire) == before + 1)) {
        return false;
    }
    bool named = false;
    for (const auto& entity : window.Session().GetDocument().Snapshot().entities) {
        named = named || entity.displayName == "基準線";
    }
    if (!Explain("付けた名前で一覧に出る", named)) {
        return false;
    }
    const auto& curves = window.Session().Scene().curves;
    const auto delta = curves.back().segment.EndPoint() - curves.back().segment.StartPoint();
    if (!Explain((std::string("長さ 25(実際は ") + std::to_string(delta.Length()) + ")").c_str(),
            std::abs(delta.Length() - 25.0) < 1.0e-9)) {
        return false;
    }
    // 半径 0 の円は断る。文書は変わらない。
    request.kind = kachakacha::v2::app::DirectWireKind::PlanarCircle;
    request.radiusMm = 0.0;
    window.DrawingDock().SetDirectWire(request, QString());
    window.DrawingDock().PressCreateWire();
    if (!Explain((std::string("半径 0 は断る(") + window.StatusText().toStdString() + ")").c_str(),
            CountOfKind(window, EntityKind::Wire) == before + 1
                && window.StatusText().contains(QStringLiteral("半径")))) {
        return false;
    }
    // 3D 直線は世界座標のまま。
    request.kind = kachakacha::v2::app::DirectWireKind::SpatialLine;
    request.points = {kachakacha::v2::geometry::Vector3{0.0, 0.0, 5.0},
        kachakacha::v2::geometry::Vector3{0.0, 0.0, 45.0}};
    window.DrawingDock().SetDirectWire(request, QStringLiteral("柱"));
    window.DrawingDock().PressCreateWire();
    if (!Explain("平面内では面外座標を拒否", CountOfKind(window, EntityKind::Wire) == before + 1
        && window.StatusText().contains(QStringLiteral("3D作図")))) return false;
    auto* scope = window.findChild<QComboBox*>(QStringLiteral("drawingScope"));
    if (!scope) return false;
    scope->setCurrentIndex(1);
    window.DrawingDock().PressCreateWire();
    const auto& made = window.Session().Scene().curves.back().segment;
    return Explain("3D 直線は z へ伸びる",
        CountOfKind(window, EntityKind::Wire) == before + 2
            && std::abs(made.EndPoint().z - 45.0) < 1.0e-9);
}

[[nodiscard]] bool CaseGridDockAppliesSpacingSubdivisionAndOrigin(V2MainWindow& window)
{
    // グリッドの棚(V1 のグリッド欄)。間隔は式で、副点・基準も棚から。文書は変わらない。
    const auto revision = window.Session().GetDocument().Revision();
    auto& dock = window.GridDock();
    window.RunCommand("grid.edit");
    if (!Explain("式が読める", dock.ApplySpacingExpression(QStringLiteral("25.4/8")))) {
        return false;
    }
    if (!Explain((std::string("間隔が 3.175(実際は ")
                     + std::to_string(window.Session().Scene().grid.majorSpacingMm) + ")").c_str(),
            std::abs(window.Session().Scene().grid.majorSpacingMm - 3.175) < 1.0e-9)) {
        return false;
    }
    if (!Explain("読めない式は当てず理由が出る",
            !dock.ApplySpacingExpression(QStringLiteral("abc")) && !dock.MessageText().isEmpty()
                && std::abs(window.Session().Scene().grid.majorSpacingMm - 3.175) < 1.0e-9)) {
        return false;
    }
    V2GridChoice choice = dock.Choice();
    choice.grid.subdivision = 4;
    choice.grid.originUmm = 5.0;
    choice.grid.originVmm = 7.0;
    choice.showInAllModes = false;
    dock.SetChoice(choice);
    dock.Apply();
    const auto& grid = window.Session().Scene().grid;
    if (!Explain("副点 1/4", grid.subdivision == 4)) {
        return false;
    }
    const auto expected = window.Viewport().WorkPlane().PointAt(5.0, 7.0);
    if (!Explain("基準が作業平面の (5, 7)", (grid.origin - expected).Length() < 1.0e-9)) {
        return false;
    }
    // 「作図モード以外でも表示」を外すと、部品モードではグリッドが出ない。
    window.SetMode(kachakacha::v2::app::UiMode::Part);
    if (!Explain("部品モードではグリッドを出さない", window.Viewport().GridSuppressedByMode())) {
        return false;
    }
    window.SetMode(kachakacha::v2::app::UiMode::Drawing);
    if (!Explain("作図モードでは出す", !window.Viewport().GridSuppressedByMode())) {
        return false;
    }
    return Explain("文書は変わらない", window.Session().GetDocument().Revision() == revision);
}

[[nodiscard]] bool CaseDisplayDockStylesAndStages(V2MainWindow& window)
{
    // 表示の棚(V1 の表示タブ)。太さ・様式・色と、設計/完成形/選択だけ。形は変わらない。
    const auto revision = window.Session().GetDocument().Revision();
    auto& dock = window.DisplayDock();
    window.RunCommand("view.display_settings");
    V2DisplayChoice choice = dock.Choice();
    choice.settings.wireWidthPx = 3.5;
    choice.settings.wireStyle = kachakacha::v2::app::LineStyle::Dotted;
    choice.backgroundColor = QColor(10, 20, 30);
    dock.SetChoice(choice, kachakacha::v2::app::DisplayStage::All);
    dock.Apply();
    const auto& shown = window.Viewport().DisplaySettingsNow();
    if (!Explain("太さ 3.5 と点線が効く",
            std::abs(shown.wireWidthPx - 3.5) < 1.0e-9
                && shown.wireStyle == kachakacha::v2::app::LineStyle::Dotted)) {
        return false;
    }
    if (!Explain("背景色が効く", window.Viewport().Colors().background == QColor(10, 20, 30))) {
        return false;
    }
    // 段を変えても太さは残る。
    dock.PressStage(kachakacha::v2::app::DisplayStage::SelectionOnly);
    if (!Explain("選択だけになる", window.Viewport().DisplaySettingsNow().selectionOnly)) {
        return false;
    }
    if (!Explain("段を変えても太さは残る",
            std::abs(window.Viewport().DisplaySettingsNow().wireWidthPx - 3.5) < 1.0e-9)) {
        return false;
    }
    window.RunCommand("view.stage_all");
    if (!Explain("設計に戻る",
            !window.Viewport().DisplaySettingsNow().selectionOnly
                && window.Viewport().DisplaySettingsNow().gridVisible)) {
        return false;
    }
    return Explain("文書は変わらない", window.Session().GetDocument().Revision() == revision);
}

//! 上から見て 2本の線を引く。1本目は横、2本目は縦(十字)。
void ClickOnPlane(V2Viewport& viewport, double x, double y)
{
    const auto at = viewport.Mapping().Project(viewport.WorkPlane().PointAt(x, y));
    if (at) viewport.ClickAt(QPointF(at->x, at->y));
}

[[nodiscard]] bool DrawCross(V2MainWindow& window)
{
    auto& viewport = window.Viewport();
    window.SelectTool(DrawingTool::Line);
    ClickOnPlane(viewport, -30, 0);
    ClickOnPlane(viewport, 30, 0);
    ClickOnPlane(viewport, 0, 30);
    ClickOnPlane(viewport, 0, -30);
    window.SelectTool(DrawingTool::Select);
    viewport.SetSelection(kachakacha::v2::app::SelectAllOfKind(
        window.Session().GetDocument().Snapshot(), EntityKind::Wire));
    return CountOfKind(window, EntityKind::Wire) == 2;
}

[[nodiscard]] bool CaseClosedOffsetViaVisiblePanel(V2MainWindow& window)
{
    using namespace kachakacha::v2;
    const double scale=PrepareTopView(window);auto& view=window.Viewport();
    const QPointF center(view.width()*.5,view.height()*.5);
    const auto click=[&](double x,double y){view.ClickAt(center+QPointF(x*scale,-y*scale));};
    window.SelectTool(DrawingTool::Line);
    for(const auto edge:std::vector<std::array<double,4>>{
        {-30,-20,10,-20},{10,20,-30,20},{10,20,10,-20},{-30,-20,-30,20}}){
        click(edge[0],edge[1]);click(edge[2],edge[3]);
    }
    window.SelectTool(DrawingTool::Select);
    view.SetSelection(app::SelectAllOfKind(window.Session().GetDocument().Snapshot(),EntityKind::Wire));
    auto& ribbon=window.Ribbon();
    if(!ribbon.ClickCategory(QStringLiteral("編集"))||!ribbon.ClickTool(QStringLiteral("結合"))
        ||CountOfKind(window,EntityKind::Wire)!=1)return false;
    window.SelectTool(DrawingTool::Rectangle);click(30,-20);click(60,20);
    window.SelectTool(DrawingTool::Select);
    view.SetSelection(app::SelectAllOfKind(window.Session().GetDocument().Snapshot(),EntityKind::Wire));
    const auto originalIds=view.Selection().entityIds;
    const auto originalCurves=window.Session().Scene().curves;
    if(originalIds.size()!=2||!ribbon.ClickCategory(QStringLiteral("編集"))
        ||!ribbon.ClickTool(QStringLiteral("オフセット")))return false;
    auto* distance=window.findChild<QDoubleSpinBox*>(QStringLiteral("offsetDistance"));
    auto* confirm=window.findChild<QPushButton*>(QStringLiteral("offsetConfirm"));
    if(!distance||!distance->isVisible()||!confirm||!confirm->isVisible())return false;
    distance->setValue(2);QApplication::processEvents();const auto preview=view.ToolPreview();
    if(!Explain("two selected contours have eight preview edges",preview.size()==8))return false;
    const auto originalRow=window.ItemOfEntity(originalIds.front());
    const auto builds=window.property("explorerBuilds").toInt();
    confirm->click();QApplication::processEvents();
    if(!Explain("offset retains both originals and creates two wires",CountOfKind(window,EntityKind::Wire)==4))return false;
    if(!Explain("offset appends rows and clears the shelf selection",
        originalRow && window.ItemOfEntity(originalIds.front()) == originalRow
        && window.property("explorerBuilds").toInt() == builds && view.Selection().entityIds.empty()))return false;
    app::SelectionSet made;
    for(const auto& entity:window.Session().GetDocument().Snapshot().entities)
        if(entity.kind==EntityKind::Wire&&std::find(originalIds.begin(),originalIds.end(),entity.id)==originalIds.end())
            made.entityIds.push_back(entity.id);
    std::vector<geometry::CurveSegment> outputs;
    for(const auto id:made.entityIds){
        if(!Explain("new offset wire is in the explorer",window.ItemOfEntity(id)!=nullptr))return false;
        app::SelectionSet one;one.entityIds={id};const auto curves=app::SelectedCurves(one,window.Session().Scene());
        if(!Explain("each offset is a closed contour",geometry::SegmentsFormClosedLoop(curves,{})))return false;
        outputs.insert(outputs.end(),curves.begin(),curves.end());
    }
    for(const auto& line:preview)for(const auto point:line){
        double nearest=1e9;
        for(const auto& curve:outputs)nearest=std::min(nearest,geometry::Distance(point,geometry::ClosestOnCurve(curve,point).point));
        if(!Explain("visible preview matches the committed wire",nearest<1e-6))return false;
    }
    for(const auto& original:originalCurves){
        const auto& now=window.Session().Scene().curves;
        const auto found=std::find_if(now.begin(),now.end(),[&](const auto& curve){
            return curve.entityId==original.entityId&&curve.segmentId==original.segmentId;
        });
        if(found==now.end())return false;
        for(double t:{0.,.25,.5,.75,1.})if(geometry::Distance(found->segment.Evaluate(t),original.segment.Evaluate(t))>1e-9)return false;
    }
    window.RunCommand("edit.undo");if(CountOfKind(window,EntityKind::Wire)!=2)return false;
    window.RunCommand("edit.redo");if(CountOfKind(window,EntityKind::Wire)!=4)return false;
    window.RunCommand("selection.activate");view.SetSelection(made);
    if(!ribbon.ClickCategory(QStringLiteral("面作成"))||!ribbon.ClickTool(QStringLiteral("面にする"))
        ||!window.HandleToolKey(Qt::Key_Return,nullptr))return false;
    return Explain("offset contours can be made into faces",CountOfKind(window,EntityKind::GuideSurface)==2)
        &&window.SaveAndReopen(QStringLiteral("closed-offset-ui.kcd2"))&&window.RebuildProblems().isEmpty();
}

[[nodiscard]] bool CaseOffsetKeepsOriginalAndMeetLinesJoins(V2MainWindow& window)
{
    // オフセットは元の線を残して平行に写す。2線を交点まで は2本を交点で合わせる。
    (void)PrepareTopView(window);
    if (!Explain("十字を引ける", DrawCross(window))) {
        return false;
    }
    // 横線だけを選んでオフセット。数の棚の「オフセット距離」を 5 にする。
    auto& viewport = window.Viewport();
    kachakacha::v2::app::SelectionSet one;
    one.entityIds.push_back(viewport.Selection().entityIds.front());
    viewport.SetSelection(one);
    if (!Explain("距離を入れられる",
            window.ParameterDock().Apply(kachakacha::v2::app::ParameterId::OffsetDistanceMm,
                QStringLiteral("5")))) {
        return false;
    }
    window.RunCommand("wire.offset");
    if (!Explain((std::string("線が増え元は残る(") + window.StatusText().toStdString() + ")")
                     .c_str(),
            CountOfKind(window, EntityKind::Wire) == 3)) {
        return false;
    }
    const auto& made = window.Session().Scene().curves.back().segment;
    const double gap = std::abs(made.StartPoint().y - viewport.WorkPlane().origin.y);
    if (!Explain((std::string("5mm 離れる(実際は ") + std::to_string(gap) + ")").c_str(),
            std::abs(gap - 5.0) < 1.0e-6)) {
        return false;
    }
    // 2線を交点まで: 離れた2本の直線を引いて合わせる。
    window.RunCommand("file.new");
    (void)PrepareTopView(window);
    window.SelectTool(DrawingTool::Line);
    ClickOnPlane(viewport, -40, 0);
    ClickOnPlane(viewport, -10, 0);
    ClickOnPlane(viewport, 10, 10);
    ClickOnPlane(viewport, 10, 40);
    window.SelectTool(DrawingTool::Select);
    viewport.SetSelection(kachakacha::v2::app::SelectAllOfKind(
        window.Session().GetDocument().Snapshot(), EntityKind::Wire));
    window.RunCommand("wire.meet_lines");
    if (!Explain((std::string("交点まで延びる(") + window.StatusText().toStdString() + ")")
                     .c_str(),
            window.StatusText().contains(QStringLiteral("2線を交点まで")))) {
        return false;
    }
    // 出来た線は、交点(横線の高さ・縦線の位置)で端が合う。
    const auto& curves = window.Session().Scene().curves;
    bool meets = false;
    for (const auto& a : curves) {
        for (const auto& b : curves) {
            if (&a == &b) {
                continue;
            }
            for (const auto& pa : {a.segment.StartPoint(), a.segment.EndPoint()}) {
                for (const auto& pb : {b.segment.StartPoint(), b.segment.EndPoint()}) {
                    meets = meets || (pa - pb).Length() < 1.0e-6;
                }
            }
        }
    }
    return Explain("端が交点で合う", meets);
}

[[nodiscard]] bool CaseShelfFollowsTheTool(V2MainWindow& window)
{
    // オーナー指摘 2026-09-13:
    // 直線や円弧を引いたあとベジェ曲線に持ち替えても、
    // 右がまだ円弧のままで、ベジェの画面にならなかった。
    auto& dock = window.DrawingDock();

    window.SelectTool(DrawingTool::Arc);
    if (!Explain("円弧では棚が円弧を向く", dock.Tool() == DrawingTool::Arc)) {
        return false;
    }
    if (!Explain((std::string("見出しに円弧の名前が入る(実際 ")
                     + dock.windowTitle().toStdString() + ")")
                     .c_str(),
            dock.windowTitle().contains(QStringLiteral("円弧")))) {
        return false;
    }
    if (!Explain("現在の道具名がパネル内にも出る",
            dock.ActiveToolText().contains(QStringLiteral("円弧")))) {
        return false;
    }
    dock.SetInputModeIndex(1);
    if (!Explain("座標で作成へ切り替えられる", dock.InputModeIndex() == 1)) {
        return false;
    }

    window.SelectTool(DrawingTool::Bezier);
    if (!Explain("ベジェでは棚がベジェを向く", dock.Tool() == DrawingTool::Bezier)) {
        return false;
    }
    if (!Explain("道具を替えると画面作図へ戻る", dock.InputModeIndex() == 0)) {
        return false;
    }
    if (!Explain((std::string("見出しが円弧のままにならない(実際 ")
                     + dock.windowTitle().toStdString() + ")")
                     .c_str(),
            !dock.windowTitle().contains(QStringLiteral("円弧")))) {
        return false;
    }
    // 決める欄が無い道具では、代わりに使い方の一文が出る。空の棚を出さない。
    if (!Explain((std::string("使い方の一文が出る(実際 ")
                     + dock.HintText().toStdString() + ")")
                     .c_str(),
            !dock.HintText().isEmpty())) {
        return false;
    }

    window.SelectTool(DrawingTool::Line);
    const bool lineTitle = dock.windowTitle().contains(QStringLiteral("直線"));
    window.SelectTool(DrawingTool::Select);
    return Explain("直線でも道具の名前が入る", lineTitle);
}

[[nodiscard]] bool CasePointsFromCurveShape(V2MainWindow& window)
{
    // 車輪の中心も窓の中心も、それまでは座標を目で読んで手で打ち直すしかなかった。
    // core(app/PointSources)は書けていたのに、画面から呼ぶ道が無かった。
    auto& viewport = window.Viewport();
    window.RunCommand("file.new");
    (void)PrepareTopView(window);

    // 円を1つ引く。中心と、円周上の1点。
    window.SelectTool(DrawingTool::Circle);
    ClickOnPlane(viewport, 0, 0);
    ClickOnPlane(viewport, 20, 0);
    window.SelectTool(DrawingTool::Select);
    if (!Explain("円を1つ引ける", CountOfKind(window, EntityKind::Wire) == 1)) {
        return false;
    }
    viewport.SetSelection(kachakacha::v2::app::SelectAllOfKind(
        window.Session().GetDocument().Snapshot(), EntityKind::Wire));
    window.RunCommand("wire.center_points");
    if (!Explain((std::string("中心に点が1つ(") + window.StatusText().toStdString() + ")")
                     .c_str(),
            CountOfKind(window, EntityKind::Point) == 1)) {
        return false;
    }
    // 中心は、引きはじめに押した場所である。
    const auto& made = window.Session().Scene().points.back().position;
    if (!Explain("点は円の中心にある",
            (made - viewport.WorkPlane().origin).Length() < 0.5)) {
        return false;
    }
    if (!Explain("線は変わっていない", CountOfKind(window, EntityKind::Wire) == 1)) {
        return false;
    }
    window.RunCommand("edit.undo");
    if (!Explain("一度で消える", CountOfKind(window, EntityKind::Point) == 0)) {
        return false;
    }

    // 直線には中心が無い。断って、何も作らない。
    window.RunCommand("file.new");
    (void)PrepareTopView(window);
    window.SelectTool(DrawingTool::Line);
    ClickOnPlane(viewport, -30, 0);
    ClickOnPlane(viewport, 30, 0);
    window.SelectTool(DrawingTool::Select);
    viewport.SetSelection(kachakacha::v2::app::SelectAllOfKind(
        window.Session().GetDocument().Snapshot(), EntityKind::Wire));
    window.RunCommand("wire.center_points");
    if (!Explain((std::string("直線では中心を作らない(")
                     + window.StatusText().toStdString() + ")")
                     .c_str(),
            CountOfKind(window, EntityKind::Point) == 0)) {
        return false;
    }
    // 端点と中点なら、直線からも作れる。始点・終点・中点の3つ。
    window.RunCommand("wire.key_points");
    if (!Explain((std::string("端点と中点で3つ(実際 ")
                     + std::to_string(CountOfKind(window, EntityKind::Point)) + ")")
                     .c_str(),
            CountOfKind(window, EntityKind::Point) == 3)) {
        return false;
    }
    window.RunCommand("edit.undo");
    return Explain("こちらも一度で消える", CountOfKind(window, EntityKind::Point) == 0);
}

[[nodiscard]] bool CaseIntersectionPointsAndDatum(V2MainWindow& window)
{
    // 交点に点: 十字の交点に作図点が1つ。線は変わらない。基準線: 印だけ付く。
    (void)PrepareTopView(window);
    if (!Explain("十字を引ける", DrawCross(window))) {
        return false;
    }
    window.RunCommand("wire.intersection_points");
    if (!Explain((std::string("交点に点が1つ(") + window.StatusText().toStdString() + ")")
                     .c_str(),
            CountOfKind(window, EntityKind::Point) == 1
                && CountOfKind(window, EntityKind::Wire) == 2)) {
        return false;
    }
    const auto& point = window.Session().Scene().points.back().position;
    if (!Explain("交点は原点", (point - window.Viewport().WorkPlane().origin).Length() < 1.0e-6)) {
        return false;
    }
    window.RunCommand("edit.undo");
    if (!Explain("一度で消える", CountOfKind(window, EntityKind::Point) == 0)) {
        return false;
    }
    // 平行な2本では断る。
    window.RunCommand("file.new");
    auto& viewport = window.Viewport();
    (void)PrepareTopView(window);
    window.SelectTool(DrawingTool::Line);
    ClickOnPlane(viewport, -30, 0);
    ClickOnPlane(viewport, 30, 0);
    ClickOnPlane(viewport, -30, -20);
    ClickOnPlane(viewport, 30, -20);
    window.SelectTool(DrawingTool::Select);
    viewport.SetSelection(kachakacha::v2::app::SelectAllOfKind(
        window.Session().GetDocument().Snapshot(), EntityKind::Wire));
    window.RunCommand("wire.intersection_points");
    if (!Explain((std::string("交わらなければ断る(") + window.StatusText().toStdString() + ")")
                     .c_str(),
            CountOfKind(window, EntityKind::Point) == 0
                && window.StatusText().contains(QStringLiteral("交点")))) {
        return false;
    }
    // 基準線に設定 → 場面の線に印が付く → 解除で消える。形は同じ。
    const auto before = window.Session().Scene().curves.front().segment.StartPoint();
    window.RunCommand("wire.set_datum");
    const auto& curves = window.Session().Scene().curves;
    bool allDatum = !curves.empty();
    for (const auto& curve : curves) {
        allDatum = allDatum && curve.datum;
    }
    if (!Explain("基準線の印が付く", allDatum)) {
        return false;
    }
    if (!Explain("形は同じ",
            (window.Session().Scene().curves.front().segment.StartPoint() - before).Length()
                < 1.0e-9)) {
        return false;
    }
    viewport.SetSelection(kachakacha::v2::app::SelectAllOfKind(
        window.Session().GetDocument().Snapshot(), EntityKind::Wire));
    window.RunCommand("wire.clear_datum");
    bool anyDatum = false;
    for (const auto& curve : window.Session().Scene().curves) {
        anyDatum = anyDatum || curve.datum;
    }
    return Explain("解除で消える", !anyDatum);
}

[[nodiscard]] bool CasePolylineCornersFromCommand(V2MainWindow& window)
{
    // 角の加工: ポリラインの直線どうしの角を全部、面取り量で落とす(V1 の「角の加工」)。
    const double pxPerMm = PrepareTopView(window);
    auto& viewport = window.Viewport();
    const QPointF center(viewport.width() * 0.5, viewport.height() * 0.5);
    const auto drawU = [&] {
        window.SelectTool(DrawingTool::Polyline);
        viewport.ClickAt(QPointF(center.x() - 30.0 * pxPerMm, center.y()));
        viewport.ClickAt(QPointF(center.x(), center.y()));
        viewport.ClickAt(QPointF(center.x(), center.y() - 30.0 * pxPerMm));
        viewport.ClickAt(QPointF(center.x() + 30.0 * pxPerMm, center.y() - 30.0 * pxPerMm));
        viewport.FinishTool();
        window.SelectTool(DrawingTool::Select);
        viewport.SetSelection(kachakacha::v2::app::SelectAllOfKind(
            window.Session().GetDocument().Snapshot(), EntityKind::Wire));
        return window.Session().Scene().curves.size() == 3;
    };
    if (!Explain("コの字のポリラインが1本", drawU())) {
        return false;
    }
    if (!Explain("面取り量を入れられる",
            window.ParameterDock().Apply(kachakacha::v2::app::ParameterId::CornerSize,
                QStringLiteral("4")))) {
        return false;
    }
    window.ActivateCommand("wire.corner_chamfer");
    window.CornerDock().PressCreate();
    // 加工前の線は結果に置き換わる。見えている線は 5 本。
    if (!Explain((std::string("2つの角が落ちて5本になる(") + window.StatusText().toStdString()
                     + ", 見える線 " + std::to_string(window.Session().Scene().curves.size())
                     + ")").c_str(),
            window.Session().Scene().curves.size() == 5)) {
        return false;
    }
    // 丸めは円弧になる。新しい文書で同じ形を引いて丸める。
    window.RunCommand("file.new");
    if (!Explain("もう一度引ける", drawU())) {
        return false;
    }
    window.ActivateCommand("wire.corner_fillet");
    window.CornerDock().PressCreate();
    int arcs = 0;
    for (const auto& curve : window.Session().Scene().curves) {
        arcs += curve.segment.Kind() == kachakacha::v2::geometry::CurveKind::CircularArc ? 1 : 0;
    }
    return Explain((std::string("丸めは円弧2つ(実際は ") + std::to_string(arcs) + ")").c_str(),
        arcs == 2);
}

//! 角の加工は何本選んでも線ごとに 1 つずつ作り、1 回の元に戻すで消える。
//! 全部を 1 本につないで加工していたので、別々のコの字が 1 本の線に化け、閉じ角も落ちていた。
[[nodiscard]] bool CasePolylineCornersPerWire(V2MainWindow& window)
{
    const double pxPerMm = PrepareTopView(window);
    auto& viewport = window.Viewport();
    const QPointF center(viewport.width() * 0.5, viewport.height() * 0.5);
    const auto drawUAt = [&](double dxMm) {
        window.SelectTool(DrawingTool::Polyline);
        viewport.ClickAt(QPointF(center.x() + (dxMm - 30.0) * pxPerMm, center.y()));
        viewport.ClickAt(QPointF(center.x() + dxMm * pxPerMm, center.y()));
        viewport.ClickAt(QPointF(center.x() + dxMm * pxPerMm, center.y() - 30.0 * pxPerMm));
        viewport.ClickAt(QPointF(center.x() + (dxMm + 30.0) * pxPerMm, center.y() - 30.0 * pxPerMm));
        viewport.FinishTool();
        window.SelectTool(DrawingTool::Select);
    };
    drawUAt(-40.0);
    drawUAt(50.0);
    viewport.SetSelection(kachakacha::v2::app::SelectAllOfKind(
        window.Session().GetDocument().Snapshot(), EntityKind::Wire));
    if (!Explain((std::string("コの字が 2 本(線 ") + std::to_string(viewport.Selection().entityIds.size())
                     + " 本、区間 " + std::to_string(window.Session().Scene().curves.size()) + ")").c_str(),
            viewport.Selection().entityIds.size() == 2 && window.Session().Scene().curves.size() == 6)
        || !Explain("面取り量を入れられる",
            window.ParameterDock().Apply(kachakacha::v2::app::ParameterId::CornerSize,
                QStringLiteral("4")))) {
        return false;
    }
    const int wiresBefore = CountOfKind(window, EntityKind::Wire);
    window.ActivateCommand("wire.corner_chamfer");
    window.CornerDock().PressCreate();
    // 1 本につき 2 つの角が落ちて 5 区間。2 本で 10 区間、加工前の重複は残さない。
    if (!Explain((std::string("線ごとに角が落ちる(") + window.StatusText().toStdString() + "、見える区間 "
                     + std::to_string(window.Session().Scene().curves.size()) + ")").c_str(),
            window.Session().Scene().curves.size() == 10
                && CountOfKind(window, EntityKind::Wire) == wiresBefore)) {
        return false;
    }
    window.RunCommand("edit.undo");
    return Explain("1 回の元に戻すで 2 本とも加工前へ戻る",
        CountOfKind(window, EntityKind::Wire) == wiresBefore
            && window.Session().Scene().curves.size() == 6);
}

// Regression: a viewport edge pick must process the complete selected polyline.
[[nodiscard]] bool CaseCornerToolFirstEdgePick(V2MainWindow& window)
{
    for (const char* command : {"wire.corner_fillet", "wire.corner_chamfer"}) {
        window.RunCommand("file.new");
        const double scale = PrepareTopView(window);
        auto& view = window.Viewport();
        const QPointF center(view.width() * .5, view.height() * .5);
        window.SelectTool(DrawingTool::Rectangle);
        view.ClickAt(center + QPointF(-20 * scale, -20 * scale));
        view.ClickAt(center + QPointF(20 * scale, 20 * scale));
        const auto middle = view.Mapping().Project(window.Session().Scene().curves.front().segment.Evaluate(.5));
        if (!middle) return false;
        view.SetSelection({});
        const auto revision = window.Session().GetDocument().Revision();
        window.ActivateCommand(command);
        if (!Explain("corner tool opens before selection", window.OperationHost().CurrentShelf()
            == kachakacha::v2::app::Shelf::Corner && window.ToolWantsConfirmKeys())) return false;
        window.HandleToolKey(Qt::Key_Escape, nullptr);
        view.ClickAt(QPointF(middle->x, middle->y));
        if (!Explain("single picked edge previews whole rectangle without committing",
            !view.Selection().ordered.empty() && view.Selection().ordered.front().segmentId.has_value()
            && !view.ToolPreview().empty() && window.Session().GetDocument().Revision() == revision)) return false;
        window.CornerDock().SetOnlyVertex(true, 1);
        const auto singleSize = view.ToolPreview().size();
        window.CornerDock().SetOnlyVertex(false, 1);
        if (!Explain("vertex option immediately refreshes preview", singleSize > 0
            && view.ToolPreview().size() > singleSize)) return false;
        window.CornerDock().PressCreate();
        if (!Explain("confirm processes all four corners", window.Session().Scene().curves.size() == 8)) return false;
        window.RunCommand("edit.undo");
        if (!Explain("one undo restores four original edges", window.Session().Scene().curves.size() == 4)) return false;
        window.RunCommand("edit.redo");
        if (!Explain("redo restores corner processing", window.Session().Scene().curves.size() == 8)) return false;
    }
    return true;
}

[[nodiscard]] bool CaseV1KcdOpensAsDocument(V2MainWindow& window)
{
    // V1 の受入例(railway-nose-acceptance.kcd)が「開く」で V2 の文書になる。
    // 読めないもの(投影・板の範囲と開口・治具)は名前を挙げて知らせ、線と平面とロフトは入る。
    QString path;
    const QString fixtureRoot = qEnvironmentVariable("KACHACAD_SELF_TEST_FIXTURE_DIR");
    const QString explicitFixture = fixtureRoot + "/railway-nose-acceptance.kcd";
    if (!fixtureRoot.isEmpty() && QFileInfo::exists(explicitFixture)) {
        path = explicitFixture;
    }
    for (const char* candidate : {"examples/railway-nose-acceptance.kcd",
             "../examples/railway-nose-acceptance.kcd",
             "../../examples/railway-nose-acceptance.kcd"}) {
        if (path.isEmpty() && std::filesystem::exists(candidate)) {
            path = QString::fromUtf8(candidate);
            break;
        }
    }
    if (!Explain("受入例が見つかる(隔離実行では試験fixtureを指定)", !path.isEmpty())) {
        return false;
    }
    const int before = window.DiagnosticRowCount();
    if (!Explain((std::string("開ける(") + window.StatusText().toStdString() + ")").c_str(),
            window.OpenDocumentFile(path))) {
        return false;
    }
    if (!Explain((std::string("平面が 6 + 原点3(実際は ")
                     + std::to_string(CountOfKind(window, EntityKind::WorkPlane)) + ")").c_str(),
            CountOfKind(window, EntityKind::WorkPlane) == 9)) {
        return false;
    }
    if (!Explain((std::string("線が 18(実際は ")
                     + std::to_string(CountOfKind(window, EntityKind::Wire)) + ")").c_str(),
            CountOfKind(window, EntityKind::Wire) == 18)) {
        return false;
    }
    if (!Explain("ロフトが1つ", CountOfKind(window, EntityKind::GuideSurface) == 1)) {
        return false;
    }
    if (!Explain("読み飛ばしたものが知らせに並ぶ", window.DiagnosticRowCount() > before)) {
        return false;
    }
    return Explain((std::string("V1 の文書として読んだと言う(") + window.StatusText().toStdString()
                       + ")").c_str(),
        window.StatusText().contains(QStringLiteral("V1 の文書")));
}

[[nodiscard]] bool CaseMeasureModesPickPointsAndKeepDimension(V2MainWindow& window)
{
    // 測定の3モード(V1 と同じ)。2点間は押した2点で測り、寸法は文書の線を相手にして残せる。
    const double pxPerMm = PrepareTopView(window);
    auto& viewport = window.Viewport();
    auto& dock = window.MeasureDock();
    const QPointF center(viewport.width() * 0.5, viewport.height() * 0.5);
    // 相手になる線を1本引いてから測る。
    window.SelectTool(DrawingTool::Line);
    viewport.ClickAt(QPointF(center.x() - 30.0 * pxPerMm, center.y()));
    viewport.ClickAt(QPointF(center.x() + 30.0 * pxPerMm, center.y()));
    window.RunCommand("measure.open");
    dock.SetMode(kachakacha::v2::app::MeasureMode::TwoPoints);
    if (!Explain("点を押せと言う", dock.RowCount() == 1
            && dock.RowValue(0).contains(QStringLiteral("あと 2")))) {
        return false;
    }
    // 線の両端(吸着する)を押す。
    viewport.ClickAt(QPointF(center.x() - 30.0 * pxPerMm, center.y()));
    viewport.ClickAt(QPointF(center.x() + 30.0 * pxPerMm, center.y()));
    if (!Explain((std::string("2点で測れる(行 ") + std::to_string(dock.RowCount()) + ")").c_str(),
            viewport.MeasurePicks().size() == 2 && dock.RowCount() > 3
                && viewport.LiveMeasureOverlay().lines.size() == 1
                && viewport.LiveMeasureOverlay().rows.size() == static_cast<std::size_t>(dock.RowCount()))) {
        return false;
    }
    bool distance = false;
    for (int row = 0; row < dock.RowCount(); ++row) {
        if (dock.RowLabel(row) == QStringLiteral("距離")) {
            distance = dock.RowValue(row) == QStringLiteral("60.000 mm");
        }
    }
    if (!Explain("距離が 60.000 mm", distance)) {
        return false;
    }
    // 寸法を残す。押した点は線の端に吸着しているので、相手はその線。
    dock.SetDimensionName(QStringLiteral("幅"));
    dock.PressKeep();
    if (!Explain((std::string("寸法が文書に入る(") + window.StatusText().toStdString() + ")")
                     .c_str(),
            window.Session().GetDocument().Snapshot().referenceDimensions.size() == 1
                && window.Session().GetDocument().Snapshot().referenceDimensions.front().label
                    == "幅")) {
        return false;
    }
    // D-33: 残した寸法は、測った 2 点を結ぶ線と名前・値として 3D に描かれる。
    if (!Explain("残した寸法が 3D に描かれる", viewport.KeptDimensionCount() == 1)) {
        return false;
    }
    // 測定を消去 → 押した点が消えて、また点を押せと言う。
    dock.PressClear();
    if (!Explain("消去で点が消える", viewport.MeasurePicks().empty()
            && dock.RowValue(0).contains(QStringLiteral("あと 2"))
            && viewport.LiveMeasureOverlay().lines.empty()
            && viewport.LiveMeasureOverlay().points.empty())) {
        return false;
    }
    // 3点角度: 頂点を真ん中にして 90 度。
    dock.SetMode(kachakacha::v2::app::MeasureMode::ThreePointAngle);
    viewport.ClickAt(QPointF(center.x() + 20.0 * pxPerMm, center.y() + 40.0 * pxPerMm));
    viewport.ClickAt(QPointF(center.x(), center.y() + 40.0 * pxPerMm));
    viewport.ClickAt(QPointF(center.x(), center.y() + 20.0 * pxPerMm));
    bool ninety = false;
    for (int row = 0; row < dock.RowCount(); ++row) {
        if (dock.RowLabel(row) == QStringLiteral("角度")) {
            ninety = dock.RowValue(row).startsWith(QStringLiteral("90.0"));
        }
    }
    if (!Explain("3点角度が 90 度", ninety)) {
        return false;
    }
    dock.PressClear();
    window.SelectTool(DrawingTool::Line);
    return Explain("測定終了で一時表示も消える", viewport.MeasurePicks().empty()
        && viewport.LiveMeasureOverlay().rows.empty());
}

//! HP-ME-02(C-15)。手で矩形を引き、1 辺を押して選び、帯の 測定 → 面積 を押すと、測定の棚が
//! 面積で開き、線の全体が囲む面積(幅 × 高さ)と「厳密」が出る。寸法としては残さず理由を言う。
[[nodiscard]] bool CaseAreaMeasureFromRibbon(V2MainWindow& window)
{
    window.RunCommand("file.new");
    window.SetMode(kachakacha::v2::app::UiMode::Drawing);
    const auto wire = DrawRectangleAtByHand(window, 0.40, 0.40, 0.60, 0.55);
    if (!Explain("矩形を手で引ける", !wire.IsNil())
        || !Explain("矩形の 1 辺を押して選べる", ClickOnCurveOf(window, wire))) {
        return false;
    }
    double minX = 1.0e18;
    double maxX = -1.0e18;
    double minY = 1.0e18;
    double maxY = -1.0e18;
    for (const auto& curve : window.Session().Scene().curves) {
        if (curve.entityId == wire) {
            for (const auto& p : {curve.segment.StartPoint(), curve.segment.EndPoint()}) {
                minX = std::min(minX, p.x);
                maxX = std::max(maxX, p.x);
                minY = std::min(minY, p.y);
                maxY = std::max(maxY, p.y);
            }
        }
    }
    auto& ribbon = window.Ribbon();
    if (!Explain("帯の「測定」を押せる", ribbon.ClickCategory(QStringLiteral("測定")))
        || !Explain("帯の「面積」を押せる", ribbon.ClickTool(QStringLiteral("面積")))) {
        return false;
    }
    if (!Explain("面積を押しても帯は測定のまま(先に並ぶ注記へ飛ばない)",
            ribbon.CategoryLabel(ribbon.CurrentCategory()) == QStringLiteral("測定"))) {
        return false;
    }
    auto& dock = window.MeasureDock();
    QString area;
    QString how;
    for (int row = 0; row < dock.RowCount(); ++row) {
        if (dock.RowLabel(row) == QStringLiteral("面積")) {
            area = dock.RowValue(row);
        } else if (dock.RowLabel(row) == QStringLiteral("求め方")) {
            how = dock.RowValue(row);
        }
    }
    const double expected = (maxX - minX) * (maxY - minY);
    const bool matches = area.endsWith(QStringLiteral(" mm²"))
        && std::abs(std::strtod(area.toStdString().c_str(), nullptr) - expected)
            <= std::max(expected * 1.0e-6, 1.0e-3);
    if (!Explain("測定の棚が面積で開く", dock.Mode() == kachakacha::v2::app::MeasureMode::Area)
        || !Explain((std::string("線の全体が囲む面積が出る(") + area.toStdString() + " / "
                        + std::to_string(expected) + ")").c_str(), matches)
        || !Explain("直線だけなので厳密と言う", how.contains(QStringLiteral("厳密")))) {
        return false;
    }
    const auto before = window.Session().GetDocument().Snapshot().referenceDimensions.size();
    dock.PressKeep();
    return Explain((std::string("面積は寸法として残さず理由を言う(") + window.StatusText().toStdString()
                       + ")").c_str(),
        window.Session().GetDocument().Snapshot().referenceDimensions.size() == before
            && window.StatusText().contains(QStringLiteral("面積は寸法として残せません")));
}

// Tool-first picking must measure geometry without returning to Select.
[[nodiscard]] bool CaseMeasureToolFirst(V2MainWindow& window)
{
    window.RunCommand("file.new");
    const double scale = PrepareTopView(window);
    auto& view = window.Viewport();
    auto& dock = window.MeasureDock();
    const QPointF center(view.width() * 0.5, view.height() * 0.5);
    window.SelectTool(DrawingTool::Line);
    view.ClickAt(center + QPointF(-30 * scale, 0));
    view.ClickAt(center + QPointF(30 * scale, 0));
    view.ClickAt(center + QPointF(-30 * scale, 20 * scale));
    view.ClickAt(center + QPointF(30 * scale, 20 * scale));
    view.SetSelection({});
    window.RunCommand("measure.open");
    dock.SetMode(kachakacha::v2::app::MeasureMode::Selection);
    view.ClickAt(center + QPointF(10 * scale, 0));
    if (!Explain("測定を先に選び線をクリックして測れる", !view.Selection().entityIds.empty()
        && dock.RowCount() > 5 && view.MeasurePicks().empty())) return false;
    const QPointF second = center + QPointF(10 * scale, 20 * scale);
    QMouseEvent press(QEvent::MouseButtonPress, second, second,
        Qt::LeftButton, Qt::LeftButton, Qt::ControlModifier);
    QApplication::sendEvent(&view, &press);
    if (!Explain("測定中もCtrlで2本を選べる", view.Selection().entityIds.size() == 2)) return false;
    dock.PressClear();
    dock.SetMode(kachakacha::v2::app::MeasureMode::Element);
    view.ClickAt(center + QPointF(10 * scale, 0));
    if (!Explain("要素測定はクリックで線と位置を拾う", !view.Selection().entityIds.empty()
        && view.MeasurePicks().size() == 1 && dock.RowCount() > 2)) return false;
    dock.SetMode(kachakacha::v2::app::MeasureMode::TwoPoints);
    view.ClickAt(center);
    view.ClickAt(center + QPointF(10 * scale, 0));
    view.ClickAt(center + QPointF(20 * scale, 0));
    if (!Explain("次の測定は新しい1点目から始まる", view.MeasurePicks().size() == 1)) return false;
    view.SetSelection({});
    window.SelectTool(DrawingTool::Line);
    window.RunCommand("edit.numeric");
    if (!Explain("数値編集は前の作図を終了して対象を待つ", window.Session().CurrentTool() == DrawingTool::Select)) return false;
    view.SelectAt(center + QPointF(10 * scale, 0), Qt::NoModifier);
    if (!Explain("数値編集で後から対象が拾える", !view.Selection().entityIds.empty())) return false;
    view.SetSelection({});
    window.SelectTool(DrawingTool::Line);
    window.RunCommand("wire.offset");
    return Explain("対象待ちの命令が前の作図を残さない", window.Session().CurrentTool() == DrawingTool::Select);

}

bool ChooseExplorerEndpoint(V2MainWindow& window, base::EntityId entity, const QString& label,
    Qt::KeyboardModifiers modifiers)
{
    auto* tree = window.EntityTree();
    auto* row = window.ItemOfEntity(entity);
    if (!tree || !row) return false;
    tree->scrollToItem(row);
    QApplication::processEvents();
    const auto pixel = tree->visualItemRect(row).intersected(tree->viewport()->rect()).center();
    if (tree->itemAt(pixel) != row) return false;
    bool chosen = false;
    QTimer choose;
    choose.setSingleShot(true);
    QObject::connect(&choose, &QTimer::timeout, &choose, [&] {
        auto* popup = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!popup) return;
        const auto* parts = popup->findChild<QMenu*>(QStringLiteral("explorerElements"));
        if (parts && !parts->actions().empty()) {
            if (const auto* segment = parts->actions().front()->menu()) {
                for (auto* action : segment->actions()) {
                    if (action->text() != label) continue;
                    action->trigger();
                    chosen = true;
                    break;
                }
            }
        }
        popup->close();
    });
    auto* target = tree->viewport();
    const auto at = target->mapToGlobal(pixel);
    for (const auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
        QMouseEvent mouse(type, pixel, at, Qt::RightButton,
            type == QEvent::MouseButtonPress ? Qt::RightButton : Qt::NoButton, modifiers);
        QApplication::sendEvent(target, &mouse);
    }
    choose.start(0);
    QContextMenuEvent menu(QContextMenuEvent::Mouse, pixel, at, modifiers);
    QApplication::sendEvent(target, &menu);
    return chosen;
}

[[nodiscard]] bool CaseCurvatureCentersFromViewportAndTree(V2MainWindow& window)
{
    window.RunCommand("file.new");
    const auto curve = geometry::CurveSegment::MakeCubicBezier(
        {{10,15,0},{10+16./3.,15,0},{10+32./3.,15+16./3.,0},{26,31,0}}).Value();
    const auto wire = window.AddPlainWire({curve}, "曲率中心の検証曲線");
    window.RunCommand("edit.undo");
    window.RunCommand("edit.redo");
    auto& view = window.Viewport();
    (void)PrepareTopView(window);
    window.SelectTool(DrawingTool::Select);
    const auto at = view.Mapping().Project(curve.Evaluate(.25));
    if (!Explain("the curve is visible in the 3D view", at.has_value())) return false;
    view.SelectAt(QPointF(at->x, at->y), Qt::NoModifier);
    window.RunCommand("wire.center_points");
    const auto hasPoint = [&](const geometry::Vector3& position) {
        const auto& points = window.Session().Scene().points;
        return std::any_of(points.begin(), points.end(), [&](const auto& point) {
            return geometry::Distance(point.position, position) < 1.e-3;
        });
    };
    if (!Explain("3D selection uses the clicked quarter of the curve", hasPoint({9,26,0}))) return false;
    if (!Explain("the left tree exposes the start of the same curve",
            ChooseExplorerEndpoint(window, wire, QStringLiteral("始点"), Qt::NoModifier))) return false;
    window.RunCommand("wire.center_points");
    if (!Explain("the tree's start point uses the local curvature center", hasPoint({10,23,0}))) return false;
    window.RunCommand("edit.undo");
    if (!Explain("undo removes just the tree point", !hasPoint({10,23,0}) && hasPoint({9,26,0}))) return false;
    window.RunCommand("edit.redo");
    QTemporaryDir directory;
    if (!directory.isValid()) return false;
    const auto path = directory.filePath(QStringLiteral("curvature-centers.kcd2"));
    window.SetPathChooser([path](bool) { return path; });
    window.RunCommand("file.save_as");
    window.RunCommand("file.open");
    window.SetPathChooser({});
    const auto& curves = window.Session().Scene().curves;
    return Explain("the original wire and both 3D centers survive reopening",
        QFileInfo::exists(path) && window.DocumentPath() == path && hasPoint({9,26,0}) && hasPoint({10,23,0})
            && curves.size() == 1 && curves.front().entityId == wire
            && curves.front().segment.ControlPoints() == curve.ControlPoints());
}

[[nodiscard]] bool CaseAutomaticSelectionMeasurements(V2MainWindow& window)
{
    window.RunCommand("file.new");
    auto& view = window.Viewport();
    using geometry::Vector3;
    const Vector3 first{0,0,0}, last{3,4,12};
    const Vector3 otherStart{0,-10,0}, otherEnd{0,-2,0};
    auto* scope = window.findChild<QComboBox*>(QStringLiteral("drawingScope"));
    if (!Explain("the drawing scope control is available", scope != nullptr)) return false;
    scope->setCurrentIndex(1);
    app::DirectWireRequest request;
    request.kind = app::DirectWireKind::SpatialLine;
    request.points = {first,last};
    window.DrawingDock().SetDirectWire(request, QStringLiteral("水平と高さが変わる線"));
    window.DrawingDock().PressCreateWire();
    request.points = {otherStart,otherEnd};
    window.DrawingDock().SetDirectWire(request, QStringLiteral("Y軸に平行な線"));
    window.DrawingDock().PressCreateWire();
    if (!Explain("both spatial test wires were created", CountOfKind(window, EntityKind::Wire) == 2)) return false;
    view.SetViewDirection(ViewDirection::Isometric);
    view.FitToDocument();
    view.SetVisibleWidthMm(70);
    window.SelectTool(DrawingTool::Select);
    const auto click = [&](const Vector3& world, Qt::KeyboardModifiers modifiers) {
        const auto point = view.Mapping().Project(world);
        if (!point) return false;
        view.SelectAt(QPointF(point->x, point->y), modifiers);
        return true;
    };
    const auto measurement = [&](const std::string& label, const std::string& value) {
        const auto& overlay = view.LiveMeasureOverlay();
        return overlay.automatic && std::any_of(overlay.rows.begin(), overlay.rows.end(),
            [&](const auto& row) { return row.labelJa == label && row.valueJa == value; });
    };
    if (!Explain("the sloped line is in the view", click((first+last)*.5,Qt::NoModifier))
        || !Explain("selecting a sloped line shows its real length",
            measurement("長さ",app::FormatMillimetersJa(13)) && view.LiveMeasureOverlay().components.size()==3)) return false;
    if (!Explain("the second line is in the view", click((otherStart+otherEnd)*.5,Qt::ControlModifier))
        || !Explain("two lines show finite distance and angle",
            measurement("最短距離",app::FormatMillimetersJa(2))
            && measurement("なす角",app::FormatDegreesJa(std::acos(4./13.))))) return false;
    view.SetContextMenuCallback([&view](const QPoint&, const std::vector<QString>&) -> std::optional<int> {
        const auto candidate = view.OrdinaryCurvePointCandidate();
        return candidate ? std::optional{static_cast<int>(*candidate)} : std::nullopt;
    });
    const auto pickPoint = [&](const Vector3& world, Qt::KeyboardModifiers modifiers) {
        const auto point = view.Mapping().Project(world);
        if (!point) return false;
        view.PressRightWithoutMoving(QPointF(point->x, point->y), modifiers);
        return !view.Selection().ordered.empty()
            && view.Selection().ordered.back().kind == app::SelectionElementKind::Vertex;
    };
    if (!Explain("the two endpoints are available as viewport point candidates",
            pickPoint(first,Qt::NoModifier) && pickPoint(last,Qt::ControlModifier))
        || !Explain("two actual endpoints of one wire show signed 3D differences",
            measurement("距離",app::FormatMillimetersJa(13))
            && measurement("ΔX",app::FormatMillimetersJa(3))
            && measurement("ΔY",app::FormatMillimetersJa(4))
            && measurement("ΔZ",app::FormatMillimetersJa(12))
            && view.LiveMeasureOverlay().components.size()==3)) return false;
    window.SelectTool(DrawingTool::Line);
    if (!Explain("an active drawing tool hides the automatic measurements", view.LiveMeasureOverlay().rows.empty())) return false;
    window.SelectTool(DrawingTool::Select);
    view.SetSelection({});
    if (!Explain("clearing selection clears measurement", view.LiveMeasureOverlay().rows.empty())) return false;

    const auto& curves = window.Session().Scene().curves;
    if (!Explain("left-pane point choices span two separate wires",
            curves.size() == 2
            && ChooseExplorerEndpoint(window,curves[0].entityId,QStringLiteral("終点"),Qt::NoModifier)
            && ChooseExplorerEndpoint(window,curves[1].entityId,QStringLiteral("終点"),Qt::ControlModifier)
            && measurement("距離",app::FormatMillimetersJa(std::sqrt(189.)))
            && measurement("ΔX",app::FormatMillimetersJa(-3))
            && measurement("ΔY",app::FormatMillimetersJa(-6))
            && measurement("ΔZ",app::FormatMillimetersJa(-12)))) return false;

    request.kind = app::DirectWireKind::PlanarArc;
    request.points = {{16,0,0},{20,4,0},{24,0,0}};
    window.DrawingDock().SetDirectWire(request, QStringLiteral("測定用の半円弧"));
    window.DrawingDock().PressCreateWire();
    view.SetViewDirection(ViewDirection::Top);
    view.FitToDocument();
    view.SetVisibleWidthMm(70);
    if (!click(request.points[1],Qt::NoModifier) || !Explain("an arc displays its physical arc length and radius",
            measurement("弧長",app::FormatMillimetersJa(4.*std::acos(-1.)))
            && measurement("半径",app::FormatMillimetersJa(4))
            && measurement("直径",app::FormatMillimetersJa(8)))) return false;
    if (!click((otherStart+otherEnd)*.5,Qt::ControlModifier)
        || !Explain("an arc pair labels the sampled distance and tangent location",
            measurement("最短距離（近似）",app::FormatMillimetersJa(std::sqrt(260.)))
            && measurement("最短点での接線角",app::FormatDegreesJa(0))
            && view.LiveMeasureOverlay().points.size()==2)) return false;
    window.RunCommand("edit.undo");
    if (!Explain("undoing the arc recomputes the remaining line's measurement",
            CountOfKind(window, EntityKind::Wire) == 2
            && view.Selection().ordered.size() == 1
            && measurement("長さ",app::FormatMillimetersJa(8))
            && view.LiveMeasureOverlay().lines.empty())) return false;
    click((otherStart+otherEnd)*.5,Qt::NoModifier);
    window.RunCommand("file.new");
    if (!Explain("opening a new document clears measurement", view.LiveMeasureOverlay().rows.empty())) return false;

    // The middle curve stays outside the circle but its box overlaps the disk's
    // box. The final edge starts far away and approaches the bore at its end.
    using geometry::CurveSegment;
    const auto bore = window.AddPlainWire(
        {CurveSegment::MakeCircle({0,0,0}, {0,0,1}, {1,0,0}, 1).Value()}, "軸穴", false);
    const auto rim = window.AddPlainWire({
        CurveSegment::MakeLine({1.25,0,0}, {1.25,1.25,0}).Value(),
        CurveSegment::MakeCubicBezier({{1.25,1.25,0}, {1.2,1.21,0}, {1.14,1.12,0}, {1.1,1.1,0}}).Value(),
        CurveSegment::MakeLine({1.1,1.1,0}, {0,1.1,0}).Value()}, "外周", false);
    if (bore.IsNil() || rim.IsNil() || !window.SaveAndReopen("measured-bore.kcd2")) return false;
    window.SelectTool(DrawingTool::Select);
    for (bool boreFirst : {false, true}) {
        app::SelectionSet pair;
        pair.entityIds = {boreFirst ? bore : rim, boreFirst ? rim : bore};
        view.SetSelection(pair);
        const auto& points = view.LiveMeasureOverlay().points;
        if (!Explain("the closest rim segment and both endpoints survive either selection order",
                measurement("最短距離（近似）",app::FormatMillimetersJa(.1))
                && measurement("最短点での接線角",app::FormatDegreesJa(0))
                && points.size() == 2
                && geometry::Distance(points[boreFirst ? 0 : 1], {0,1,0}) < 1e-6
                && geometry::Distance(points[boreFirst ? 1 : 0], {0,1.1,0}) < 1e-6)) return false;
    }
    window.RunCommand("file.new");
    return true;
}

} // namespace

std::vector<SelfTestCase> DrawingCases()
{
    return {
        {"HP-CORNER-ENTRY whole wire from a real viewport edge pick", &CaseCornerToolFirstEdgePick},
        {"HP-ME-03 測定を先に選んで線と位置を拾う", &CaseMeasureToolFirst},
        {"HP-ME-04 ordinary selection measures lines and arbitrary endpoints", &CaseAutomaticSelectionMeasurements},
        {"HP-ME-01 測定の3モードと寸法を残す", &CaseMeasureModesPickPointsAndKeepDimension},
        {"HP-ME-02 面積は帯の測定から閉じた線の全体を測り厳密と言い寸法には残さない",
            &CaseAreaMeasureFromRibbon},
        {"V1 の .kcd を開くと V2 の文書になる", &CaseV1KcdOpensAsDocument},
        {"角の加工でポリラインの角が落ちて丸まる", &CasePolylineCornersFromCommand},
        {"角の加工は何本選んでも線ごとに作り1回で戻る", &CasePolylineCornersPerWire},
        {"オフセットは元を残し2線を交点まで合わせる", &CaseOffsetKeepsOriginalAndMeetLinesJoins},
        {"HP-OFFSET-LOOP 順不同の結合と複数輪郭オフセットの下見確定が一致する", &CaseClosedOffsetViaVisiblePanel},
        {"交点に点と基準線が効く", &CaseIntersectionPointsAndDatum},
        {"形から中心や端点に点を作れる", &CasePointsFromCurveShape},
        {"HP-DRAW-CURVATURE 曲率中心点を3Dビューと左一覧から作成できる", &CaseCurvatureCentersFromViewportAndTree},
        {"右の棚が道具に合わせて変わる", &CaseShelfFollowsTheTool},
        {"グリッドの棚で間隔・副点・基準が変わる", &CaseGridDockAppliesSpacingSubdivisionAndOrigin},
        {"表示の棚で太さ・様式・色と段が変わる", &CaseDisplayDockStylesAndStages},
        {"HP-ARC-FLIP 作図の棚で円弧の作り方を変えられる", &CaseArcModeFromDock},
        {"補助線として作図し指定点を残せる", &CaseConstructionAndKeepPointsFromDock},
        {"数値で線を作れる", &CaseDirectWireFromDock},
        {"HP-RECT-UV 道具に合わせた座標入力と矩形の対角2点", &CaseCoordinateRectangle},
    };
}

} // namespace kachakacha::v2::selftest
