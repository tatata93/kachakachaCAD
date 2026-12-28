#include <QApplication>
#include <QMouseEvent>
#include <QDir>
#include <QPixmap>
#include <QComboBox>
#include <QCheckBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QEvent>
#include <QListWidget>
#include <QListWidgetItem>
#include <QPushButton>
#include <QLabel>
#include <QWidget>
#include <algorithm>
//! 足す・引くの人の道(HP-BO)。引継ぎ 2026-09-17 の 4。
//!
//! 足す/引くを押す → 土台待ち → 3D で部品を押すと土台に入り、自動で相手待ちへ →
//! 相手を押す → 実際に足し引きした稜線が下見に出る → Enter で確定、1回の取り消しで消える。
//! 土台・相手は 3D の札と棚の欄に別々に出て、「ここへ選ぶ」で選び直せる。
//!
//! 選ぶのは実際に拾う道(`SelectAt`)だけ。ID の注入も、見えない widget を叩くこともしない。

#include "V2SelfTest.h"
#include "V2SelfTestPrimitiveUi.h"

#include "V2BooleanDock.h"
#include "V2ExtrudeDock.h"
#include "V2ThickenDock.h"
#include "kachakacha/kernel/OcctContact.h"
#include "kachakacha/kernel/OcctExtrude.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "V2MainWindow.h"
#include "V2GeometryJob.h"
#include <QTimer>
#include <QObject>
#include <QElapsedTimer>
#include "V2Viewport.h"

#include "kachakacha/app/BooleanInputState.h"
#include "kachakacha/app/Selection.h"
#include "kachakacha/app/ShelfLayout.h"
#include "kachakacha/modeling/ToolController.h"
#include "kachakacha/domain/Feature.h"

#include <QPointF>
#include <QString>

#include <cstdint>
#include <cmath>
#include <string>
#include <variant>
#include <vector>

namespace kachakacha::v2::selftest {
namespace {

using kachakacha::v2::app::BooleanSlot;
using kachakacha::v2::app::Shelf;
using kachakacha::v2::base::EntityId;
using kachakacha::v2::domain::EntityKind;

//! 重なる箱を2つ作り、選択を空にして「足す」を構えるところまで。
[[nodiscard]] bool ArmUnionOnTwoBoxes(V2MainWindow& window, EntityId* first, EntityId* second)
{
    window.RunCommand("file.new");
    *first = MakeBoxByHand(window, 0.25, 0.35, 0.45, 0.65);
    *second = MakeBoxByHand(window, 0.40, 0.35, 0.60, 0.65);   // 少し重なる
    if (first->IsNil() || second->IsNil()) {
        return false;
    }
    window.Viewport().SelectAt(QPointF(2.0, 2.0), Qt::NoModifier);   // 空所を押して選択を外す
    window.RunCommand("part.boolean_add");
    return Explain("足すを押すと棚が構える",
               window.BooleanShelfShown() && window.ShelfShown(Shelf::Boolean))
        && Explain("構えただけでは部品は増えない", CountOfKind(window, EntityKind::Part) == 2)
        && Explain("土台待ちが見えている",
            window.BooleanDock().ActiveSlotShown() == BooleanSlot::Target
                && window.ToolFooterTextJa().contains(QStringLiteral("NEXT=TARGET")));
}

//! HP-BO-01。土台 → 相手へ自動で移り、札と欄に別々に出て、押し直すと外れる。
[[nodiscard]] bool CaseHumanPathBooleanSlotsFollowClicks(V2MainWindow& window)
{
    EntityId first;
    EntityId second;
    if (!ArmUnionOnTwoBoxes(window, &first, &second)
        || !Explain("土台を画面で押せる", PressPart(window, first))) {
        return false;
    }
    auto& dock = window.BooleanDock();
    if (!Explain("押したものが土台の欄に入る", window.BooleanInput().target == first)
        || !Explain("自動で相手待ちへ移る", dock.ActiveSlotShown() == BooleanSlot::Tool)
        || !Explain("一番下の一行が NEXT=TOOL",
            window.ToolFooterTextJa().contains(QStringLiteral("NEXT=TOOL")))) {
        return false;
    }
    bool sawTarget = false;
    for (const auto& label : window.Viewport().ToolRoleLabels()) {
        sawTarget = sawTarget || label.text == QStringLiteral("TARGET");
    }
    if (!Explain("3D に TARGET の札が出る", sawTarget)
        || !Explain("相手を画面で押せる", PressPart(window, second))
        || !Explain("相手の欄に入る", window.BooleanInput().tools.size() == 1
                && window.BooleanInput().tools.front() == second)) {
        return false;
    }
    bool sawTool = false;
    for (const auto& label : window.Viewport().ToolRoleLabels()) {
        sawTool = sawTool || label.text == QStringLiteral("TOOL");
    }
    const std::string footer = window.ToolFooterTextJa().toStdString();
    if (!Explain("3D に TOOL の札も出る", sawTool)
        || !Explain((std::string("一番下の一行に両方が出る(") + footer + ")").c_str(),
            footer.find("TARGET=") != std::string::npos
                && footer.find("TOOL=") != std::string::npos)
        || !Explain("欄には名前が別々に出る",
            dock.TargetTextJa() != QStringLiteral("(選んでいません)")
                && dock.ToolTextJa() != QStringLiteral("(選んでいません)")
                && dock.TargetTextJa() != dock.ToolTextJa())) {
        return false;
    }
    // 土台をもう一度押すと外れ、土台の欄が次のクリックを待つ。
    if (!Explain("土台をもう一度押せる", PressPart(window, first))
        || !Explain("押し直すと土台だけ外れる",
            window.BooleanInput().target.IsNil() && window.BooleanInput().tools.size() == 1
                && window.BooleanInput().tools.front() == second)
        || !Explain("土台待ちへ戻る", dock.ActiveSlotShown() == BooleanSlot::Target)) {
        return false;
    }
    // 「ここへ選ぶ」で相手を選び直す。見えているボタンを押す。
    if (!Explain("相手の「ここへ選ぶ」を押せる", dock.ClickActivate(BooleanSlot::Tool))
        || !Explain("次のクリックは相手へ", dock.ActiveSlotShown() == BooleanSlot::Tool)
        || !Explain("別の部品を押せる", PressPart(window, first))
        || !Explain("相手に足される(相手は何個でも)", window.BooleanInput().tools.size() == 2
                && window.BooleanInput().tools.back() == first)) {
        return false;
    }
    if (!Explain("Escでやめられる", window.HandleToolKey(Qt::Key_Escape, nullptr))) {
        return false;
    }
    return Explain("取消後も道具を維持する", window.BooleanShelfShown())
        && Explain("部品は2つのまま", CountOfKind(window, EntityKind::Part) == 2)
        && Explain("札も一行も消える",
            window.Viewport().ToolRoleLabels().empty() && window.ToolFooterTextJa().isEmpty());
}

//! HP-BO-02。両方入ると実際に足した稜線が下見に出て、Enter で 1回で戻せる部品になる。
[[nodiscard]] bool CaseHumanPathBooleanPreviewThenConfirm(V2MainWindow& window)
{
    EntityId first;
    EntityId second;
    if (!ArmUnionOnTwoBoxes(window, &first, &second)
        || !Explain("土台を画面で押せる", PressPart(window, first))
        || !Explain("下見はまだ出ない", window.Viewport().ToolPreview().empty())
        || !Explain("相手を画面で押せる", PressPart(window, second))) {
        return false;
    }
    auto& dock = window.BooleanDock();
    const std::string status = dock.StatusTextJa().toStdString();
    if (!Explain((std::string("実際に足した結果が状態に出る(") + status + ")").c_str(),
            status.find("生成可能") != std::string::npos
                && status.find("mm3") != std::string::npos)
        || !Explain("下見が 3D に出ている", !window.Viewport().ToolPreview().empty())
        || !Explain("下見の間は両方の入力を輪郭だけにする",
            window.Viewport().FaceOutlineOnly(first, 0) && window.Viewport().FaceOutlineOnly(second, 1))
        || !Explain("下見の間、部品は増えない", CountOfKind(window, EntityKind::Part) == 2)
        || !Explain("一番下の一行は Preview only",
            window.ToolFooterTextJa().contains(QStringLiteral("Preview only")))) {
        return false;
    }
    const auto previewEdges = window.Viewport().ToolPreview();
    const std::uint64_t before = window.Session().GetDocument().Revision();
    if (!Explain("Enterで確定できる", window.HandleToolKey(Qt::Key_Return, nullptr))
        || !Explain("足した部品が1つできる(元の2つは隠れる)",
            CountOfKind(window, EntityKind::Part) == 3)
        || !Explain("確定すると構えが解ける", !window.BooleanShelfShown())
        || !Explain("確定後の入力には下見の輪郭指定が残らない",
            !window.Viewport().FaceOutlineOnly(first, 0) && !window.Viewport().FaceOutlineOnly(second, 1))
        || !Explain("文書が変わっている", window.Session().GetDocument().Revision() != before)) {
        return false;
    }
    int visibleParts = 0;
    for (const auto& entity : window.Session().GetDocument().Snapshot().entities) {
        if (entity.kind == EntityKind::Part
            && entity.visibility == kachakacha::v2::domain::Visibility::Visible) {
            ++visibleParts;
        }
    }
    if (!Explain("見えている部品は足した1つだけ", visibleParts == 1)) {
        return false;
    }
    const auto& views = window.Viewport().ShapeViews();
    if (!Explain("確定した部品に下見と同じ稜線が出る",
            std::any_of(views.begin(), views.end(), [&](const auto& view) {
                return !view.surface && view.mesh.closed && view.mesh.edges == previewEdges;
            }))) return false;
    window.RunCommand("edit.undo");
    visibleParts = 0;
    for (const auto& entity : window.Session().GetDocument().Snapshot().entities) {
        if (entity.kind == EntityKind::Part
            && entity.visibility == kachakacha::v2::domain::Visibility::Visible) {
            ++visibleParts;
        }
    }
    return Explain("1回の取り消しで元の2つに戻る(隠したのも戻る)",
        CountOfKind(window, EntityKind::Part) == 2 && visibleParts == 2);
}

//! 見えている部品の数。
[[nodiscard]] int VisiblePartCount(V2MainWindow& window)
{
    int count = 0;
    for (const auto& entity : window.Session().GetDocument().Snapshot().entities) {
        if (entity.kind == EntityKind::Part
            && entity.visibility == kachakacha::v2::domain::Visibility::Visible) {
            ++count;
        }
    }
    return count;
}

//! HP-BO-03。交差(P-17): 重なる 2 つの箱の共通部分だけを残す部品になり、1 回で戻り、
//! 保存して開き直しても作り直せる(文書には交差として残る)。
[[nodiscard]] bool CaseHumanPathIntersectKeepsOnlyTheOverlap(V2MainWindow& window)
{
    window.RunCommand("file.new");
    const EntityId first = MakeBoxByHand(window, 0.25, 0.35, 0.45, 0.65);
    const EntityId second = MakeBoxByHand(window, 0.40, 0.35, 0.60, 0.65);   // 少し重なる
    if (first.IsNil() || second.IsNil()) {
        return false;
    }
    window.Viewport().SelectAt(QPointF(2.0, 2.0), Qt::NoModifier);   // 空所を押して選択を外す
    window.RunCommand("part.boolean_intersect");
    auto& dock = window.BooleanDock();
    if (!Explain("交差を押すと棚が構える", window.BooleanShelfShown())
        || !Explain("棚の作り方は交差", dock.KindShown() == kachakacha::v2::app::BooleanKind::Intersect)
        || !Explain("土台を画面で押せる", PressPart(window, first))
        || !Explain("相手を画面で押せる", PressPart(window, second))) {
        return false;
    }
    const std::string status = dock.StatusTextJa().toStdString();
    if (!Explain((std::string("交差した結果が状態に出る(") + status + ")").c_str(),
            status.find("生成可能") != std::string::npos)
        || !Explain("一番下の一行は交差",
            window.ToolFooterTextJa().startsWith(QStringLiteral("交差")))
        || !Explain("Enterで確定できる", window.HandleToolKey(Qt::Key_Return, nullptr))
        || !Explain("交差の部品が1つできる(元の2つは隠れる)",
            CountOfKind(window, EntityKind::Part) == 3 && VisiblePartCount(window) == 1)) {
        return false;
    }
    bool recorded = false;
    for (const auto& feature : window.Session().GetDocument().Snapshot().features) {
        if (const auto* boolean =
                std::get_if<kachakacha::v2::domain::BooleanDefinition>(&feature.definition)) {
            recorded = recorded || boolean->mode == 2;
        }
    }
    if (!Explain("文書には交差(mode 2)として残る", recorded)) {
        return false;
    }
    window.RunCommand("edit.undo");
    if (!Explain("1回の取り消しで元の2つに戻る",
            CountOfKind(window, EntityKind::Part) == 2 && VisiblePartCount(window) == 2)) {
        return false;
    }
    window.RunCommand("edit.redo");
    if (!Explain("やり直すと交差の部品に戻る", VisiblePartCount(window) == 1)
        || !Explain("保存して開き直せる",
            window.SaveAndReopen(QStringLiteral("kacha_selftest_intersect.kcd2")))) {
        return false;
    }
    // 開き直したあと、見えている部品(交差の結果)に形がある = 交差として作り直せた。
    kachakacha::v2::app::SelectionSet visible;
    for (const auto& entity : window.Session().GetDocument().Snapshot().entities) {
        if (entity.kind == EntityKind::Part
            && entity.visibility == kachakacha::v2::domain::Visibility::Visible) {
            visible.entityIds.push_back(entity.id);
        }
    }
    window.Viewport().SetSelection(visible);
    return Explain("開き直しても交差の部品は形があり、書き出せる",
        visible.entityIds.size() == 1 && window.CanExportSelectedParts());
}

[[nodiscard]] EntityId PolygonPart(V2MainWindow& window,
    const std::vector<kachakacha::v2::geometry::Vector3>& points, const char* name)
{
    using namespace kachakacha::v2;
    std::vector<geometry::CurveSegment> curves;
    for(std::size_t i=0;i<points.size();++i) curves.push_back(geometry::CurveSegment::MakeLine(points[i],points[(i+1)%points.size()]).Value());
    const auto wire=window.Session().AddWire(curves,false,name);
    if(!wire.committed || !window.SaveAndReopen(QStringLiteral("contact-fixture.kcd2")))return {};
    app::SelectionSet selection;selection.entityIds=wire.createdEntityIds;window.Viewport().SetSelection(selection);
    window.SetMode(app::UiMode::Part);window.RunCommand("part.extrude");
    auto& dock=window.ExtrudeDock();(void)dock.PickDirection(modeling::ExtrudeDirectionMode::WorldZ);
    dock.TypeDistanceMm(4);dock.PressConfirm();
    EntityId result;
    for(const auto& e:window.Session().GetDocument().Snapshot().entities)if(e.kind==EntityKind::Part)result=e.id;
    return result;
}

[[nodiscard]] bool ContactFixture(V2MainWindow& window,EntityId& a,EntityId& b)
{
    window.RunCommand("file.new");
    a=PolygonPart(window,{{0,0,0},{10,0,0},{10,10,0},{7,10,0},{7,3,0},{3,3,0},{3,10,0},{0,10,0}},"U字");
    b=PolygonPart(window,{{-1,6,0},{11,6,0},{11,8,0},{-1,8,0}},"横棒");
    return !a.IsNil()&&!b.IsNil()&&VisiblePartCount(window)==2;
}

[[nodiscard]] bool CaseContactWireOnly(V2MainWindow& window)
{
    EntityId a,b;if(!ContactFixture(window,a,b))return false;
    const int wires=CountOfKind(window,EntityKind::Wire);
    window.RunCommand("part.contact_wire");
    kachakacha::v2::app::SelectionSet selected;selected.entityIds={a,b};window.Viewport().SetSelection(selected);
    if(!Explain("接触境界を下見できる",!window.Viewport().ToolPreview().empty()))return false;
    if(!Explain("ワイヤーだけ確定できる",window.BooleanDock().ClickConfirm()))return false;
    if(!Explain("元の2部品を残しワイヤーだけ増える",VisiblePartCount(window)==2 && CountOfKind(window,EntityKind::Wire)>wires))return false;
    if(!window.SaveAndReopen(QStringLiteral("contact-wire.kcd2")))return false;
    for(const auto& curve:window.Session().Scene().curves) {
        if(curve.segment.Kind()!=kachakacha::v2::geometry::CurveKind::Line)return Explain("箱の境界は直線を保つ",false);
    }
    return true;
}

[[nodiscard]] bool CaseContactOverviewAndLocalTrim(V2MainWindow& window)
{
    using namespace kachakacha::v2;
    EntityId a,b;if(!ContactFixture(window,a,b))return false;
    window.Viewport().SetSelection({});window.RunCommand("part.overlap_inspect");
    auto* browser=window.findChild<QWidget*>(QStringLiteral("overlapBrowser"));
    if(browser==nullptr || browser->isWindow())return Explain("右ペインで処理し専用ウインドウを開かない",false);
    auto* list=browser->findChild<QListWidget*>(QStringLiteral("overlapList"));
    auto* wire=browser->findChild<QPushButton*>(QStringLiteral("overlapWire"));
    auto* first=browser->findChild<QPushButton*>(QStringLiteral("overlapSideA"));
    auto* second=browser->findChild<QPushButton*>(QStringLiteral("overlapSideB"));
    auto* confirm=browser->findChild<QPushButton*>(QStringLiteral("overlapConfirm"));
    if(!list || !wire || !first || !second || !confirm)return false;
    QElapsedTimer timer;timer.start();
    while(timer.elapsed()<30000) {
        QApplication::processEvents(QEventLoop::AllEvents,20);
        if(list->count()>0)list->setCurrentRow(0);
        if(wire->isEnabled())break;
    }
    if(!Explain("通常3Dビューで全領域を表示",list->count()==2 && wire->isEnabled()
        && window.Viewport().findChild<QWidget*>(QStringLiteral("overlapOverlay"))))return false;
    if(!Explain("側を選ぶ前には確定できない",!confirm->isEnabled()))return false;
    window.Viewport().SetViewDirection(ViewDirection::Top);window.Viewport().FitToDocument();
    const auto click=[&](geometry::Vector3 point) {
        const auto s=window.Viewport().Mapping().Project(point);if(!s)return false;
        const QPointF local(s->x,s->y);
        QMouseEvent event(QEvent::MouseButtonPress,local,local,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(&window.Viewport(),&event);return true;
    };
    list->setCurrentRow(-1);
    if(!click({1.5,7,4}) || list->currentRow()!=0)return Explain("3Dでめり込み部分を選択",false);
    auto* mode=browser->findChild<QComboBox*>(QStringLiteral("overlapDisposition"));
    if(!mode)return false;mode->setCurrentIndex(1);
    if(!click({-0.5,7,4}) || !confirm->isEnabled())return Explain("3Dで横棒を残す側に選択",false);
    list->setCurrentRow(1);mode->setCurrentIndex(0);second->click();
    QApplication::processEvents();
    window.grab().save(QDir::tempPath()+QStringLiteral("/kachakacha-overlap-main-view.png"));
    if(!confirm->isEnabled())return false;
    window.SendKeyToViewport(Qt::Key_Return);QApplication::processEvents();
    bool sideA=false,sideB=false;
    for(const auto& f:window.Session().GetDocument().Snapshot().features) {
        const auto* def=std::get_if<domain::BooleanDefinition>(&f.definition);
        if(def!=nullptr&&def->mode==3) {
            if(def->contactRemovals!=std::vector<int>{1,2})return false;
            sideA=sideA||def->contactSide==0;sideB=sideB||def->contactSide==1;
        }
    }
    if(!Explain("双方の領域指定が保存される",sideA&&sideB))return false;
    const int visible=VisiblePartCount(window);
    window.RunCommand("edit.undo");
    if(!Explain("1回のUndoで両部品とも戻る",VisiblePartCount(window)==2&&CountOfKind(window,EntityKind::Part)==2))return false;
    window.RunCommand("edit.redo");
    if(!window.SaveAndReopen(QStringLiteral("contact-local-trim.kcd2")))return false;
    if(!Explain("領域指定から再生成できる",VisiblePartCount(window)==visible))return false;
    int solids=0;
    for(const auto& view:window.Viewport().ShapeViews())if(!view.surface){if(!view.mesh.closed)return false;++solids;}
    return Explain("再生成後も各部品が閉じた立体",solids==visible);
}

[[nodiscard]] bool CaseContactViewportCancelAndWire(V2MainWindow& window)
{
    EntityId a,b;if(!ContactFixture(window,a,b))return false;
    const int wires=CountOfKind(window,EntityKind::Wire);
    window.Viewport().SetSelection({});window.RunCommand("part.overlap_inspect");
    window.SendKeyToViewport(Qt::Key_Escape);QApplication::processEvents();
    if(!Explain("取消で文書と部品を維持",VisiblePartCount(window)==2
        && CountOfKind(window,EntityKind::Wire)==wires
        && window.Viewport().findChild<QWidget*>(QStringLiteral("overlapOverlay"))))return false;
    auto* browser=window.findChild<QWidget*>(QStringLiteral("overlapBrowser"));
    if(!browser)return false;
    auto* list=browser->findChild<QListWidget*>(QStringLiteral("overlapList"));
    auto* wire=browser->findChild<QPushButton*>(QStringLiteral("overlapWire"));
    if(!list || !wire)return false;
    QElapsedTimer timer;timer.start();
    while(timer.elapsed()<30000) {
        QApplication::processEvents(QEventLoop::AllEvents,20);
        if(list->count()>0)list->setCurrentRow(0);
        if(wire->isEnabled())break;
    }
    if(!Explain("取消後も一覧からワイヤー生成へ進める",wire->isEnabled()))return false;
    wire->click();QApplication::processEvents();
    if(!Explain("主画面の操作で交差ワイヤーのみ生成",CountOfKind(window,EntityKind::Wire)>wires
        && VisiblePartCount(window)==2))return false;
    window.RunCommand("edit.undo");
    return Explain("ワイヤー生成も1回で戻る",CountOfKind(window,EntityKind::Wire)==wires);
}

[[nodiscard]] kachakacha::v2::modeling::KernelShapeHandle ContactPrism(
    const std::vector<kachakacha::v2::geometry::CurveSegment>& curves,double distance)
{
    using namespace kachakacha::v2;
    modeling::ExtrudeRequest request;request.profiles.push_back({curves,true,{},{}});
    request.directionMode=modeling::ExtrudeDirectionMode::WorldZ;request.distanceMm=distance;request.outputs.part=true;
    geometry::GeometryTolerance tolerance;
    const auto analysis=modeling::AnalyzeExtrudeRequest(request,tolerance);if(!analysis.HasValue())return {};
    const auto built=kernel::BuildExtrude(request,analysis.Value(),tolerance);
    return built.HasValue() ? built.Value().parts.front().handle : modeling::KernelShapeHandle{};
}
[[nodiscard]] std::vector<kachakacha::v2::geometry::CurveSegment> ContactRectangle(double x0,double y0,double x1,double y1,double z)
{
    using namespace kachakacha::v2::geometry;
    const std::vector<Vector3> points{{x0,y0,z},{x1,y0,z},{x1,y1,z},{x0,y1,z}};
    std::vector<CurveSegment> result;
    for(int i=0;i<4;++i)result.push_back(CurveSegment::MakeLine(points[i],points[(i+1)%4]).Value());
    return result;
}

[[nodiscard]] bool CaseContactExtrudeSplit(V2MainWindow& window)
{
    using namespace kachakacha::v2;
    window.RunCommand("file.new");
    const auto stopProfile = window.Session().AddWire(ContactRectangle(4,-1,6,11,0), false, "停止部品の輪郭");
    if (!stopProfile.committed || !window.SaveAndReopen(QStringLiteral("contact-split-stop.kcd2"))) return false;
    app::SelectionSet selection;
    selection.entityIds = stopProfile.createdEntityIds;
    window.Viewport().SetSelection(selection);
    window.SetMode(app::UiMode::Part);
    window.RunCommand("part.extrude");
    auto& dock = window.ExtrudeDock();
    if (!dock.PickDirection(modeling::ExtrudeDirectionMode::WorldZ)) return false;
    dock.TypeDistanceMm(1.);
    dock.PressConfirm();
    if (!Explain("元の停止部品を作る", VisiblePartCount(window) == 1)) return false;

    const auto source = window.Session().AddWire(ContactRectangle(0,0,10,10,0), false, "押し出す輪郭");
    if (!source.committed || !window.SaveAndReopen(QStringLiteral("contact-split-start.kcd2"))) return false;
    selection.entityIds = source.createdEntityIds;
    window.Viewport().SetSelection(selection);
    window.SetMode(app::UiMode::Part);
    window.RunCommand("part.extrude");
    if (!dock.PickDirection(modeling::ExtrudeDirectionMode::WorldZ)) return false;
    dock.TypeDistanceMm(5.);
    auto outputs = dock.Outputs();
    outputs.body = true;
    outputs.endWire = true;
    dock.ShowOutputs(outputs);
    auto* stop = window.findChild<QComboBox*>("extrudeContactStop");
    const auto* status = window.findChild<QLabel*>("extrudeResult");
    if (!stop || !status || !stop->isVisible()) return false;
    const auto revision = window.Session().GetDocument().Revision();
    const int wires = CountOfKind(window, EntityKind::Wire);
    stop->setCurrentIndex(2);
    if (!Explain("下見の分割数が見え、文書へはまだ追加しない",
        status->text().contains(QStringLiteral("2 個の部品"))
            && window.Session().GetDocument().Revision() == revision)) return false;
    dock.PressConfirm();
    const int resultWires = CountOfKind(window, EntityKind::Wire);
    if (!Explain("停止部品を保持し、分かれた2部品と境界を一緒に確定する",
        VisiblePartCount(window) == 3 && resultWires > wires)) return false;
    window.RunCommand("edit.undo");
    if (!Explain("1回の取り消しで両部品と境界が消える",
        VisiblePartCount(window) == 1 && CountOfKind(window, EntityKind::Wire) == wires)) return false;
    window.RunCommand("edit.redo");
    if (!window.SaveAndReopen(QStringLiteral("contact-split-result.kcd2"))) return false;
    const auto& shapes = window.Viewport().ShapeViews();
    return Explain("再読込で全ての立体と境界が残る",
        VisiblePartCount(window) == 3 && CountOfKind(window, EntityKind::Wire) == resultWires
            && shapes.size() == 3 && std::ranges::all_of(shapes, [](const auto& shape) { return shape.mesh.closed; })
            && window.RebuildProblems().isEmpty());
}

[[nodiscard]] bool CaseContactThickenSplit(V2MainWindow& window)
{
    using namespace kachakacha::v2;
    window.RunCommand("file.new");
    const auto barrier = window.Session().AddWire(ContactRectangle(4,-1,6,11,-.25), false, "停止立体の輪郭");
    const auto split = window.Session().AddWire(ContactRectangle(0,0,10,10,0), false, "分かれる面の輪郭");
    const auto clear = window.Session().AddWire(ContactRectangle(12,0,15,2,0), false, "厚みを保つ面の輪郭");
    if (!barrier.committed || !split.committed || !clear.committed
        || !window.SaveAndReopen(QStringLiteral("contact-thickness-split-inputs.kcd2"))) return false;
    app::SelectionSet selection;
    selection.entityIds = barrier.createdEntityIds;
    window.Viewport().SetSelection(selection);
    window.SetMode(app::UiMode::Part);
    window.RunCommand("part.extrude");
    auto& extrude = window.ExtrudeDock();
    if (!extrude.PickDirection(modeling::ExtrudeDirectionMode::WorldZ)) return false;
    extrude.TypeDistanceMm(.5);
    extrude.PressConfirm();
    if (VisiblePartCount(window) != 1) return false;
    for (const auto* wire : {&split, &clear}) {
        selection.entityIds = wire->createdEntityIds;
        window.Viewport().SetSelection(selection);
        window.RunCommand("surface.create");
        if (!window.HandleToolKey(Qt::Key_Return, nullptr)) return false;
    }
    selection.entityIds.clear();
    for (const auto& entity : window.Session().GetDocument().Snapshot().entities)
        if (entity.kind == EntityKind::GuideSurface) selection.entityIds.push_back(entity.id);
    if (selection.entityIds.size() != 2) return false;
    window.Viewport().SetSelection(selection);
    window.SetMode(app::UiMode::Part);
    window.RunCommand("part.thicken");
    auto& thicken = window.ThickenDock();
    auto* stop = window.findChild<QComboBox*>("thickenContactStop");
    auto* amount = window.findChild<QDoubleSpinBox*>("thickenAmount");
    auto* output = window.findChild<QComboBox*>("thickenOutput");
    if (!stop || !stop->isVisible() || !amount || !output
        || !thicken.ClickPlacementCard(fabrication::ThicknessPlacement::Outside)) return false;
    amount->setValue(.50);
    output->setCurrentIndex(2);
    const auto revision = window.Session().GetDocument().Revision();
    const int oldWires = CountOfKind(window, EntityKind::Wire);
    stop->setCurrentIndex(2);
    const auto status = thicken.StatusTextJa();
    if (!Explain(status.toStdString().c_str(), status.contains(QStringLiteral("3 個"))
            && window.Session().GetDocument().Revision() == revision)) return false;
    stop->setCurrentIndex(0);
    stop->setCurrentIndex(2);
    if (!Explain("再選択した下見から3部品を一括確定する", thicken.StatusTextJa().contains(QStringLiteral("3 個"))
            && thicken.ClickConfirm())) return false;
    const int wires = CountOfKind(window, EntityKind::Wire);
    if (!Explain("元面2枚と停止立体を保持する", VisiblePartCount(window) == 4
            && CountOfKind(window, EntityKind::GuideSurface) == 2 && wires > oldWires)) return false;
    window.RunCommand("edit.undo");
    if (!Explain("1回で3部品とそのワイヤーを取り消す",
        VisiblePartCount(window) == 1 && CountOfKind(window, EntityKind::Wire) == oldWires)) return false;
    window.RunCommand("edit.redo");
    if (!window.SaveAndReopen(QStringLiteral("contact-thickness-split-result.kcd2"))) return false;
    return Explain("閉じた立体と境界を再読込できる", VisiblePartCount(window) == 4
        && CountOfKind(window, EntityKind::Wire) == wires && window.RebuildProblems().isEmpty()
        && std::ranges::count_if(window.Viewport().ShapeViews(), [](const auto& item) { return item.mesh.closed; }) == 4);
}

[[nodiscard]] bool CaseContactTouchAndCircle(V2MainWindow&)
{
    using namespace kachakacha::v2;
    const auto a=ContactPrism(ContactRectangle(0,0,10,10,0),4);
    const auto b=ContactPrism(ContactRectangle(10,2,15,8,0),4);
    const auto touch=kernel::BuildContact(a,b,true,false,false,1e-6);
    if(!Explain("面接触は境界ワイヤーを作れる",touch.HasValue()&&!touch.Value().wires.empty()))return false;
    if(!Explain("体積ゼロの面接触は削除と区別",!kernel::BuildContact(a,b,false,false,true,1e-6).HasValue()))return false;
    const auto circle=geometry::CurveSegment::MakeCircle({0,0,0},{0,0,1},{1,0,0},5);
    const auto cylinder=ContactPrism({circle.Value()},4);
    const auto cap=ContactPrism(ContactRectangle(-8,-8,8,8,2),4);
    const auto boundary=kernel::BuildContact(cylinder,cap,true,false,false,1e-6);
    if(!Explain("曲面の交線を生成できる",boundary.HasValue()))return false;
    bool curved=false;
    for(const auto& wire:boundary.Value().wires)for(const auto& curve:wire)
        curved=curved||curve.Kind()==geometry::CurveKind::Circle||curve.Kind()==geometry::CurveKind::CircularArc;
    if(!Explain("円の交線を短い直線群にせず保持",curved))return false;
    const std::vector<geometry::Vector3> uPoints{{0,0,0},{10,0,0},{10,10,0},{7,10,0},{7,3,0},{3,3,0},{3,10,0},{0,10,0}};
    std::vector<geometry::CurveSegment> uCurves;
    for(std::size_t i=0;i<uPoints.size();++i)uCurves.push_back(geometry::CurveSegment::MakeLine(uPoints[i],uPoints[(i+1)%uPoints.size()]).Value());
    const auto u=ContactPrism(uCurves,4),bar=ContactPrism(ContactRectangle(-1,6,11,8,0),4);
    const auto local=kernel::BuildLocalTrim(u,bar,{1,2},1e-6);
    if(!Explain("異なる領域を双方から別々に削れる",local.HasValue()))return false;
    double aVolume=0,bVolume=0;
    for(const auto& piece:local.Value().pieces){if(piece.sourceSide==0)aVolume+=piece.volumeMm3;else bVolume+=piece.volumeMm3;}
    return Explain("AとBそれぞれから指定した24mm3だけ除去",std::abs(aVolume-264)<1e-5&&std::abs(bVolume-72)<1e-5);
}
[[nodiscard]] bool CaseContactSplitSelection(V2MainWindow& window)
{
    using namespace kachakacha::v2;
    EntityId a,b;if(!ContactFixture(window,a,b))return false;
    app::SelectionSet selected;selected.entityIds={a,b};window.Viewport().SetSelection(selected);
    window.RunCommand("part.split_overlap");
    auto* regions=window.findChild<QListWidget*>(QStringLiteral("contactRegions"));
    if(!Explain("分割後の各連結領域を選べる",regions!=nullptr&&regions->count()>=4))return false;
    for(int i=1;i<regions->count();++i)regions->item(i)->setCheckState(Qt::Unchecked);
    if(!window.BooleanDock().ClickConfirm())return false;
    if(!Explain("選んだ領域だけ生成し相手を残す",VisiblePartCount(window)==2&&CountOfKind(window,EntityKind::Part)==3))return false;
    return window.SaveAndReopen(QStringLiteral("contact-split.kcd2"))&&VisiblePartCount(window)==2;
}

[[nodiscard]] bool CaseSolidTrimModes(V2MainWindow& window)
{
    using namespace kachakacha::v2;
    EntityId a,b;if(!ContactFixture(window,a,b))return false;
    const auto output=qEnvironmentVariable("KACHACAD_SOLID_TRIM_GUIDE_OUTPUT");
    const auto capture=[&](const char* name){if(!output.isEmpty()){
        QDir().mkpath(output);QApplication::processEvents();window.grab().save(output+"/"+name);}};
    window.resize(1500,950);window.Viewport().SetViewDirection(ViewDirection::Top);window.Viewport().FitToDocument();
    window.Viewport().SetSelection({});
    window.RunCommand("part.trim_overlap");capture("01-start.png");
    const auto click=[&](geometry::Vector3 p){const auto q=window.Viewport().Mapping().Project(p);if(!q)return false;
        window.Viewport().SelectAt(QPointF(q->x,q->y),Qt::NoModifier);return true;};
    if(!click({1,2,4})||!click({5,7,4}))return false;
    auto* mode=window.findChild<QComboBox*>("solidTrimMode");
    auto* regions=window.findChild<QListWidget*>("contactRegions");
    auto* wire=window.findChild<QCheckBox*>("contactWireAlso");
    if(!Explain("TRIM mode and two intersections visible",mode&&mode->isVisible()&&regions&&regions->count()==2&&wire))return false;
    window.Viewport().SetViewDirection(ViewDirection::Isometric);window.Viewport().FitToDocument();capture("02-select-solids.png");
    const auto choose=[&](app::BooleanKind kind){mode->setCurrentIndex(mode->findData(static_cast<int>(kind)));QApplication::processEvents();};
    choose(app::BooleanKind::SplitOverlap);
    if(!Explain("TRIM switching keeps both inputs",regions->count()>=4))return false;
    capture("03-split-mode.png");choose(app::BooleanKind::TrimOverlap);
    if(regions->count()!=2)return false;
    auto* second=regions->itemWidget(regions->item(1))->findChild<QComboBox*>();
    second->setCurrentIndex(0);wire->setChecked(true);capture("04-remove-one-keep-wire.png");
    const int beforeWires=CountOfKind(window,EntityKind::Wire);
    if(!window.BooleanDock().ClickConfirm())return false;
    window.RunCommand("selection.activate");window.Viewport().SetSelection({});capture("05-result.png");
    // Removing one full-width overlap splits that leg into two connected solids.
    if(!Explain("TRIM removes only chosen overlap and retains boundary wires",VisiblePartCount(window)==3
        &&CountOfKind(window,EntityKind::Wire)>beforeWires))return false;
    window.RunCommand("edit.undo");
    if(!Explain("TRIM one Undo restores parts and removes generated wires",CountOfKind(window,EntityKind::Part)==2
        &&CountOfKind(window,EntityKind::Wire)==beforeWires))return false;
    window.RunCommand("edit.redo");
    return window.SaveAndReopen(QStringLiteral("solid-trim-modes.kcd2"))&&VisiblePartCount(window)==3&&window.RebuildProblems().isEmpty();
}

bool CaseMixedTrim(V2MainWindow& window)
{
    window.RunCommand("file.new");
    const auto source=window.Session().AddWire(ContactRectangle(0,0,10,8,0),false,"対象輪郭");
    if(!source.committed)return false;
    app::SelectionSet selected;selected.entityIds=source.createdEntityIds;window.Viewport().SetSelection(selected);
    window.RunCommand("surface.create");if(!window.HandleToolKey(Qt::Key_Return,nullptr))return false;
    EntityId surface;
    for(const auto& e:window.Session().GetDocument().Snapshot().entities)if(e.kind==EntityKind::GuideSurface)surface=e.id;
    const auto line=geometry::CurveSegment::MakeLine({0,3,0},{10,3,0}).Value();
    const auto tool=window.Session().AddWire({line},false,"切断線");if(!tool.committed)return false;
    const int count=CountOfKind(window,EntityKind::GuideSurface);
    selected.entityIds={surface,tool.createdEntityIds.front()};window.Viewport().SetSelection(selected);
    window.RunCommand("part.split_overlap");
    auto* regions=window.findChild<QListWidget*>("contactRegions");
    const auto* keep=window.findChild<QCheckBox*>(QStringLiteral("trimKeepOriginalMixed"));
    if(!Explain("surface and wire produce two selectable regions without wire retention option",regions&&regions->count()==2&&keep&&!keep->isVisible()))return false;
    const auto shapes=kernel::CachedShapeCount();
    for(int i=0;i<6;++i)regions->item(1)->setCheckState(i%2?Qt::Unchecked:Qt::Checked);
    if(!Explain("changing selected regions reuses native preview",kernel::CachedShapeCount()==shapes))return false;
    if(!window.BooleanDock().ClickConfirm())return false;
    if(!Explain("selected surface region committed",CountOfKind(window,EntityKind::GuideSurface)==count+1))return false;
    window.RunCommand("edit.undo");
    if(CountOfKind(window,EntityKind::GuideSurface)!=count)return false;
    window.RunCommand("edit.redo");
    return Explain("surface trim save/reopen and Undo/Redo",window.SaveAndReopen("surface-region-trim.kcd2")
        &&CountOfKind(window,EntityKind::GuideSurface)==count+1&&window.RebuildProblems().isEmpty());
}

bool CaseWireTrimOriginal(V2MainWindow& window, bool keepOriginal)
{
    using namespace kachakacha::v2;
    window.RunCommand("file.new");
    const auto a = window.Session().AddWire({geometry::CurveSegment::MakeLine({-10,0,0},{10,0,0}).Value()}, false, "元の線");
    const auto b = window.Session().AddWire({geometry::CurveSegment::MakeLine({0,-5,0},{0,5,0}).Value()}, false, "切断線");
    if (!a.committed || !b.committed) return false;
    const auto original = a.createdEntityIds.front(), boundary = b.createdEntityIds.front();
    app::SelectionSet selected; selected.entityIds = {original, boundary}; window.Viewport().SetSelection(selected);
    window.RunCommand("part.split_overlap");
    auto* regions = window.findChild<QListWidget*>(QStringLiteral("contactRegions"));
    auto* keep = window.findChild<QCheckBox*>(QStringLiteral("trimKeepOriginalMixed"));
    const auto state = QStringLiteral("保持欄 visible=%1 checked=%2 / 区画=%3 / %4").arg(keep && keep->isVisible()).arg(keep && keep->isChecked()).arg(regions ? regions->count() : -1).arg(window.ToolFooterTextJa()).toStdString();
    if (!Explain(state.c_str(), keep && keep->isVisible() && !keep->isChecked()
        && regions && regions->count() == 2)) return false;
    keep->setChecked(keepOriginal); regions->item(1)->setCheckState(Qt::Unchecked);
    if (!window.BooleanDock().ClickConfirm()) return false;
    auto& doc = window.Session().GetDocument(); const int count = keepOriginal ? 3 : 2;
    if (!Explain("選択に従い別結果を作るか対象を局所更新し切断線を残す", doc.FindEntity(original)
        && doc.FindEntity(boundary) && CountOfKind(window, EntityKind::Wire) == count)) return false;
    if (keepOriginal && doc.FindEntity(original)->visibility != domain::Visibility::Visible) return false;
    window.RunCommand("edit.undo"); if (!doc.FindEntity(original) || CountOfKind(window, EntityKind::Wire) != 2) return false;
    window.RunCommand("edit.redo");
    return window.SaveAndReopen(keepOriginal ? "region-trim-keep.kcd2" : "region-trim-delete.kcd2")
        && doc.FindEntity(original) && CountOfKind(window, EntityKind::Wire) == count && window.RebuildProblems().isEmpty();
}

bool CaseWindowWireTrim(V2MainWindow& window)
{
    window.RunCommand("file.new");
    const auto output=qEnvironmentVariable("KACHACAD_SOLID_TRIM_GUIDE_OUTPUT");
    const auto capture=[&](const char* name){if(!output.isEmpty()){QDir().mkpath(output);QApplication::processEvents();window.grab().save(output+"/"+name);}};
    const auto part=PolygonPart(window,{{0,0,0},{10,0,0},{10,8,0},{0,8,0}},"車体");
    const auto source=window.Session().AddWire(ContactRectangle(2,2,8,6,0),false,"窓輪郭");
    if(part.IsNil()||!source.committed)return false;
    window.resize(1500,950);window.Viewport().SetViewDirection(ViewDirection::Isometric);
    window.Viewport().SetViewCenter({5,4,2});window.Viewport().SetVisibleWidthMm(22);capture("window-01-input.png");
    app::SelectionSet selection;selection.entityIds={part,source.createdEntityIds.front()};window.Viewport().SetSelection(selection);
    window.RunCommand("part.split_overlap");
    auto* regions=window.findChild<QListWidget*>("contactRegions");
    auto* wire=window.findChild<QCheckBox*>("contactWireAlso");
    auto* direction=window.findChild<QComboBox*>("trimCutDirection");
    if(!regions||!wire||!direction||!direction->isVisible())return false;
    direction->setCurrentIndex(3);wire->setChecked(true);
    if(!Explain("closed window wire partitions the solid",regions->count()==2))return false;
    capture("window-02-regions.png");
    // Keep the larger body region; remove the window plug.
    for(int i=0;i<regions->count();++i) {
        const auto name=regions->item(i)->text();
        regions->item(i)->setCheckState(name.contains("224")?Qt::Checked:Qt::Unchecked);
    }
    const int before=CountOfKind(window,EntityKind::Wire);
    capture("window-03-keep-body.png");
    if(!window.BooleanDock().ClickConfirm())return false;
    if(!Explain("window cut retains independent cut boundary",VisiblePartCount(window)==1&&CountOfKind(window,EntityKind::Wire)>before))return false;
    window.RunCommand("edit.undo");
    if(VisiblePartCount(window)!=1||CountOfKind(window,EntityKind::Part)!=1||CountOfKind(window,EntityKind::Wire)!=before)return false;
    window.RunCommand("edit.redo");
    if(!window.SaveAndReopen("window-wire-trim.kcd2")||VisiblePartCount(window)!=1||!window.RebuildProblems().isEmpty())return false;
    bool closed=false;for(const auto& view:window.Viewport().ShapeViews())if(!view.surface)
        closed=closed||(view.mesh.closed&&view.mesh.faceCount==10&&!view.mesh.triangles.empty());
    if(!Explain("window cut is a closed ten-face solid after reopening",closed))return false;
    window.RunCommand("selection.activate");window.Viewport().SetSelection({});
    window.Viewport().SetViewDirection(ViewDirection::Isometric);window.Viewport().SetViewCenter({5,4,2});
    window.Viewport().SetVisibleWidthMm(22);capture("window-04-result.png");return true;
}

bool CaseSingleFaceTrim(V2MainWindow& window)
{
    window.RunCommand("file.new");
    const auto part=PolygonPart(window,{{0,0,0},{10,0,0},{10,8,0},{0,8,0}},"元の部品");
    const auto line=window.Session().AddWire({geometry::CurveSegment::MakeLine({0,3,4},{10,3,4}).Value()},false,"切断線");
    if(part.IsNil()||!line.committed)return false;
    app::SelectionRef face;face.entityId=part;face.kind=app::SelectionElementKind::Face;
    for(const auto& view:window.Viewport().ShapeViews())if(view.entityId==part)
        for(const auto& tri:view.mesh.triangles)if(tri.normal.z>.9){face.pickedFaceIndex=tri.faceIndex;break;}
    if(!face.pickedFaceIndex)return false;
    app::SelectionSet selected;selected.entityIds={part,line.createdEntityIds.front()};selected.ordered={face};
    window.Viewport().SetSelection(selected);window.RunCommand("part.split_overlap");
    auto* scope=window.findChild<QComboBox*>("trimTargetScope");if(!scope||!scope->isVisible())return false;
    scope->setCurrentIndex(1);
    if(auto* direction=window.findChild<QComboBox*>("trimCutDirection"))direction->setCurrentIndex(1);
    auto* regions=window.findChild<QListWidget*>("contactRegions");
    if(!Explain("picked solid face is split as a surface",regions&&regions->count()==2))return false;
    regions->item(1)->setCheckState(Qt::Unchecked);
    if(!window.BooleanDock().ClickConfirm())return false;
    return Explain("trimmed face is an independent surface and reopens",CountOfKind(window,EntityKind::GuideSurface)==1
        &&window.SaveAndReopen("single-face-trim.kcd2")&&window.RebuildProblems().isEmpty());
}

//! 実際のマウスイベントでツールからフェイスを拾い、平面と近似入力へ進める。
[[nodiscard]] bool CaseFaceToolFirst(V2MainWindow& window)
{
    window.resize(1600,1000);QApplication::processEvents();
    window.RunCommand("file.new");
    const auto part = MakeBoxByHand(window, 0.25, 0.35, 0.55, 0.65);
    if (part.IsNil()) return false;
    auto& viewport = window.Viewport();
    viewport.SetViewDirection(ViewDirection::Top); viewport.FitToDocument();
    geometry::Vector3 center;
    for (const auto& shape : viewport.ShapeViews()) if (shape.entityId == part)
        center = (shape.mesh.minimum + shape.mesh.maximum) * 0.5;
    const auto click = [&] {
        QApplication::processEvents(); // The new shelf can change the viewport size.
        const auto screen = viewport.Mapping().Project(center);
        if (!screen) return;
        const QPointF point(screen->x,screen->y);
        QMouseEvent press(QEvent::MouseButtonPress,point,point,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(&viewport,&press);
        QMouseEvent release(QEvent::MouseButtonRelease,point,point,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
        QApplication::sendEvent(&viewport,&release); QApplication::processEvents();
    };
    const auto nativeBefore=kernel::CachedShapeCount();
    viewport.SetSelection({}); window.RunCommand("workplane.from_face"); click();
    const auto* plane = window.Session().GetDocument().FindEntity(window.ActiveWorkPlaneId());
    if (!Explain((std::string("HP-FA フェイスを直接作図面にする: ")+window.StatusText().toStdString()+" planes="+std::to_string(CountOfKind(window,EntityKind::WorkPlane))).c_str(), plane && plane->id == part
            && CountOfKind(window,EntityKind::WorkPlane) == 3)) return false;
    if(!Explain("face workplane releases its temporary native face",kernel::CachedShapeCount()==nativeBefore))return false;
    window.SelectTool(modeling::DrawingTool::Select);
    for (const auto command : {"fabrication.from_face"}) {
        const int before = CountOfKind(window,EntityKind::GuideSurface);
        viewport.SetViewDirection(ViewDirection::Top);viewport.FitToDocument();
        viewport.SetSelection({});window.RunCommand(command);
        // 作業面生成後はカメラが変わるので投影位置を取り直す。
        const auto at = viewport.Mapping().Project(center);if(!at)return false;
        QMouseEvent press(QEvent::MouseButtonPress,QPointF(at->x,at->y),QPointF(at->x,at->y),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(&viewport,&press);QApplication::processEvents();
        if (!Explain("HP-FA 元ソリッドを残して独立面が増える",CountOfKind(window,EntityKind::Part)==1
                && CountOfKind(window,EntityKind::GuideSurface)==before+1))return false;
        if (std::string(command)=="fabrication.from_face") {
            if (!Explain("HP-FA 従来近似の入力を受け付ける",window.ApproxShelfShown()
                    && !window.ApproxInput().sources.empty() && !viewport.ToolPreview().empty())) return false;
        } else {
            auto* preview=window.findChild<QPushButton*>(QStringLiteral("gptFabricationPreview"));
            if (!preview || !preview->isEnabled())return false;
            preview->click();
            if (!Explain("HP-FA GPT近似の面プレビュー",viewport.ToolPreviewFaceCount()>0))return false;
        }
        window.HandleToolKey(Qt::Key_Escape,nullptr);
        window.RunCommand("selection.activate");
        if(!Explain("face extraction retains only the independent native guide",
            kernel::CachedShapeCount()==nativeBefore+before+1))return false;
    }
    for(const auto command:{"fabrication.create"}){
        const int before=CountOfKind(window,EntityKind::GuideSurface);
        app::SelectionRef face;face.entityId=part;face.kind=app::SelectionElementKind::Face;face.pickedFaceIndex=0;
        app::SelectionSet source;source.entityIds={part};source.ordered={face};viewport.SetSelection(source);window.RunCommand(command);
        if(!Explain("HP-FA usual approximation honors selected solid face",CountOfKind(window,EntityKind::GuideSurface)==before+1))return false;
        window.HandleToolKey(Qt::Key_Escape,nullptr);
    }
    window.RunCommand("selection.activate");
    const auto nativeAfter=kernel::CachedShapeCount();
    const int guidesAfter=CountOfKind(window,EntityKind::GuideSurface);
    window.RunCommand("edit.undo");
    if(!Explain("independent face Undo releases only the removed guide",
        CountOfKind(window,EntityKind::GuideSurface)==guidesAfter-1
        &&CountOfKind(window,EntityKind::Part)==1&&kernel::CachedShapeCount()==nativeAfter-1))return false;
    window.RunCommand("edit.redo");
    if(!Explain("independent face Redo restores one guide without leaked native handles",
        CountOfKind(window,EntityKind::GuideSurface)==guidesAfter
        &&kernel::CachedShapeCount()==nativeAfter&&window.RebuildProblems().isEmpty()))return false;
    if(!window.SaveAndReopen(QStringLiteral("face-actions.kcd2")))return false;
    app::SelectionSet selected;
    for(const auto& entity:window.Session().GetDocument().Snapshot().entities)
        if(entity.kind==EntityKind::GuideSurface){selected.entityIds={entity.id};break;}
    viewport.SetSelection(selected);window.RunCommand("fabrication.create");
    return Explain("HP-FA 保存後の独立フェイスも近似できる",!viewport.ToolPreview().empty());
}

bool CaseBooleanPreviewOwnership(V2MainWindow& window)
{
    EntityId first,second;
    if(!ArmUnionOnTwoBoxes(window,&first,&second))return false;
    const auto baseline=kachakacha::v2::kernel::CachedShapeCount();
    if(!PressPart(window,first)||!PressPart(window,second))return false;
    for(int i=0;i<8;++i) {
        const auto kind=i%2?app::BooleanKind::Add:app::BooleanKind::Cut;
        if(!window.BooleanDock().ClickOperation(kind))return false;
        if(!Explain("only current boolean preview is retained",
            kachakacha::v2::kernel::CachedShapeCount()==baseline+1))return false;
    }
    if(!window.HandleToolKey(Qt::Key_Escape,nullptr))return false;
    if(!Explain("cancel releases boolean preview without changing parts",
        kachakacha::v2::kernel::CachedShapeCount()==baseline&&CountOfKind(window,EntityKind::Part)==2))return false;
    if(!Explain("cancel clears operand roles and selection for a new base",window.BooleanInput().target.IsNil()
        &&window.BooleanInput().tools.empty()&&window.Viewport().Selection().entityIds.empty()))return false;
    if(!PressPart(window,second)||!Explain("retry can start with a different base",window.BooleanInput().target==second&&window.BooleanInput().tools.empty()))return false;
    if(!window.HandleToolKey(Qt::Key_Escape,nullptr))return false;
    if(!PressPart(window,first)||!PressPart(window,second)||!window.BooleanDock().ClickConfirm())return false;
    window.RunCommand("edit.undo");window.RunCommand("edit.redo");
    return Explain("boolean retry and undo/redo preserve a usable result",
        CountOfKind(window,EntityKind::Part)==3&&window.RebuildProblems().isEmpty());
}

bool CaseCancelRunningBoolean(V2MainWindow& window)
{
    EntityId first,second;if(!ArmUnionOnTwoBoxes(window,&first,&second)||!PressPart(window,first))return false;
    const auto revision=window.Session().GetDocument().Revision();const auto baseline=kernel::CachedShapeCount();
    int ticks=0;bool cancelled=false;QElapsedTimer elapsed;elapsed.start();QTimer timer;timer.setInterval(1);
    QObject::connect(&timer,&QTimer::timeout,&window,[&]{
        if(!V2GeometryJob::Active())return;++ticks;
        auto* dialog=QApplication::activeModalWidget();
        if(!dialog||dialog->objectName()!="geometryJobDialog"||dialog->property("calculationPid").toLongLong()==0)return;
        auto* button=dialog->findChild<QPushButton*>("geometryJobCancel");
        if(button&&button->isEnabled()){cancelled=true;button->click();}
    });
    timer.start();const auto picked=PressPart(window,second);timer.stop();
    if(!Explain("boolean job cancels responsively without modifying the document",picked&&cancelled&&ticks>0&&elapsed.elapsed()<10000
        &&window.Session().GetDocument().Revision()==revision&&kernel::CachedShapeCount()==baseline
        &&CountOfKind(window,EntityKind::Part)==2&&!V2GeometryJob::Active()))return false;
    if(!window.BooleanDock().ClickOperation(app::BooleanKind::Cut)||!window.BooleanDock().ClickConfirm())return false;
    window.RunCommand("edit.undo");window.RunCommand("edit.redo");
    return Explain("boolean retry survives undo/redo and save/reopen",CountOfKind(window,EntityKind::Part)==3
        &&window.SaveAndReopen(QStringLiteral("cancelled-boolean-retry.kcd2"))&&window.RebuildProblems().isEmpty());
}

bool CaseRefusedCutKeepsReason(V2MainWindow& window)
{
    window.RunCommand("file.new");
    const auto target = MakeBoxByHand(window, .20, .35, .35, .60);
    const auto tool = MakeBoxByHand(window, .55, .35, .70, .60);
    if (target.IsNil() || tool.IsNil()) return false;
    window.Viewport().SelectAt(QPointF(2.0, 2.0), Qt::NoModifier);
    window.RunCommand("part.boolean_cut");
    if (!PressPart(window, target) || !PressPart(window, tool)) return false;
    const auto revision = window.Session().GetDocument().Revision();
    const auto reason = QStringLiteral("重なっていない");
    const auto panel = window.BooleanDock().StatusTextJa();
    return Explain("引けない理由が下見と操作案内に出る",
               panel.contains(reason) && window.StatusText().contains(reason))
        && Explain("拒否した下見では確定を促さず、中止と選択の案内を残す",
            !panel.contains("Enter") && !window.StatusText().contains("Enter")
            && !window.StatusRightText().contains("Enter") && window.StatusRightText().contains("Esc")
            && window.StatusRightText().contains("Ctrl") && window.StatusRightText().contains("Tab"))
        && Explain("Enterでも同じ理由が表示される",
            window.HandleToolKey(Qt::Key_Return, nullptr) && window.StatusText().contains(reason))
        && Explain("拒否した演算は部品を追加しない",
            window.Session().GetDocument().Revision() == revision
                && CountOfKind(window, EntityKind::Part) == 2);
}
} // namespace

std::vector<SelfTestCase> HumanPathBooleanCases()
{
    return {
        {"HP-EX-CONTACT-SPLIT 接触停止の2部品と境界を保存し取り消せる", CaseContactExtrudeSplit},
        {"HP-TH-CONTACT-SPLIT 厚みの分割部品を他の元面と一緒に確定できる", CaseContactThickenSplit},
        {"HP-CT-TRIM default removes original wire with saved Undo Redo", [](auto& w) { return CaseWireTrimOriginal(w, false); }},
        {"HP-CT-TRIM keep checkbox retains original visible wire", [](auto& w) { return CaseWireTrimOriginal(w, true); }},
        {"HP-CT-07 surface and wire trim, cached regions and saved Undo",CaseMixedTrim},
        {"HP-CT-08 window wire cuts solid and retains boundaries",CaseWindowWireTrim},
        {"HP-CT-09 single picked solid face trims as an independent surface",CaseSingleFaceTrim},
        {"HP-BO-05 running job cancellation and saved retry",CaseCancelRunningBoolean},
        {"HP-BO-06 refused cut keeps its reason after Enter", CaseRefusedCutKeepsReason},
        {"HP-BO-04 boolean preview release, cancel and retry",CaseBooleanPreviewOwnership},
        {"HP-FA-01 フェイスから作図と近似", CaseFaceToolFirst},
        {"HP-CT-06 ソリッドトリムのモード切替と境界ワイヤー保持", CaseSolidTrimModes},
        {"HP-CT-05 主画面で取消して再開し交差ワイヤーのみ生成", CaseContactViewportCancelAndWire},
        {"HP-CT-03 面接触と体積重なりを区別し曲面の円交線を保持", CaseContactTouchAndCircle},
        {"HP-CT-04 分割領域を選択して生成し保存再生成", CaseContactSplitSelection},
        {"HP-CT-01 接触境界ワイヤーのみ生成し元の両部品を保持", CaseContactWireOnly},
        {"HP-CT-02 KCDの3Dめり込み一覧から領域別に双方を削り保存再生成", CaseContactOverviewAndLocalTrim},
        {"HP-BO-01 足す引くは土台→相手へ自動で移り、札と欄に別々に出て押し直すと外れる",
            CaseHumanPathBooleanSlotsFollowClicks},
        {"HP-BO-02 両方入ると実際の結果が下見に出て、Enter で 1回で戻せる部品になる",
            CaseHumanPathBooleanPreviewThenConfirm},
        {"HP-BO-03 交差は重なりだけを残す部品になり1回で戻り開き直しても作り直せる",
            CaseHumanPathIntersectKeepsOnlyTheOverlap},
    };
}

} // namespace kachakacha::v2::selftest
