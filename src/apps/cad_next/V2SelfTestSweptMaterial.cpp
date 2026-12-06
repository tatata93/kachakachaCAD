// AT-EXT-009: warnings survive actual tool preview, commit, history and reopen.
#include "V2SelfTest.h"
#include "V2MainWindow.h"
#include "V2Viewport.h"
#include "V2ExtrudeDock.h"
#include "V2ThickenDock.h"
#include "V2PartDock.h"
#include "kachakacha/app/UiMode.h"
#include "kachakacha/app/ExtrudeOptions.h"
#include "kachakacha/modeling/GuideSurfaceTable.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDir>
#include <QLabel>
#include <QPixmap>
#include <QString>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QPoint>
#include <QRect>
#include <QScrollArea>
#include <QScrollBar>
#include <cmath>

namespace kachakacha::v2::selftest {
namespace {
base::EntityId MakeGuide(V2MainWindow& w,bool cylinder)
{
    w.RunCommand("file.new");w.resize(1600,1000);
    modeling::GuideTable table;
    table.method=cylinder?modeling::GuideSurfaceMethod::Revolve:modeling::GuideSurfaceMethod::RuledSections;
    table.revolveAxisDirection={0,0,1};table.revolveAngleRad=2*std::acos(-1.);
    std::vector<base::EntityId> inputs;
    for(int i=0;i<(cylinder?1:2);++i) {
        const auto curve=cylinder?geometry::CurveSegment::MakeLine({2,0,0},{2,0,4}):
            geometry::CurveSegment::MakeCubicBezier({{0,i*4.,0},{6,i*4.,2},{-3,i*4.,4},{3,i*4.,6}});
        if(!curve.HasValue())return {};
        const auto id=w.AddPlainWire({curve.Value()},"掃引材料の元線");if(id.IsNil())return {};
        inputs.push_back(id);
        modeling::GuideTableRow row;row.role=modeling::ChainRole::Section;row.sourceWireIds={id};
        row.sourceLabels={"元線"};row.segments={curve.Value()};table.rows.push_back(row);
    }
    const auto built=w.BuildSurfaceFromTable(table,true);if(!built)return {};
    const auto id=w.AdoptGuideSurface(table,*built,inputs,"掃引材料の元面");
    w.Viewport().SetViewDirection(ViewDirection::Isometric);w.Viewport().SetViewCenter({1,1,2});
    w.Viewport().SetVisibleWidthMm(25);QApplication::processEvents();return id;
}
base::EntityId MaterialPart(V2MainWindow& w)
{
    for(const auto& e:w.Session().GetDocument().Snapshot().entities)
        if(e.kind==domain::EntityKind::Part&&e.manufacturing
            &&e.manufacturing->note.find("THK-010")!=std::string::npos
            &&e.manufacturing->note.find("均一")!=std::string::npos)return e.id;
    return {};
}
bool Capture(V2MainWindow& w,const char* name)
{
    const auto directory=qEnvironmentVariable("KACHACAD_TOOL_AUDIT_DIR");
    if(directory.isEmpty())return true;
    QDir dir(directory+QStringLiteral("/swept-material"));
    QApplication::processEvents();
    return dir.mkpath(".")&&w.grab().save(dir.filePath(QString::fromUtf8(name)+".png"));
}
bool SavedWarningTooltip(V2MainWindow& w)
{
    for(auto* tree:w.findChildren<QTreeWidget*>())for(QTreeWidgetItemIterator row(tree);*row;++row)
        if((*row)->toolTip(0).contains(QStringLiteral("THK-010"))
            &&(*row)->toolTip(0).contains(QStringLiteral("均一")))return true;
    return false;
}
bool CheckHistoryAndSave(V2MainWindow& w,const char* file)
{
    const auto id=MaterialPart(w);if(!Explain("warning saved on the created material part",!id.IsNil()))return false;
    w.RunCommand("edit.undo");
    if(!Explain("one Undo removes part and its manufacturing note",!w.Session().GetDocument().FindEntity(id)))return false;
    w.RunCommand("edit.redo");
    if(!Explain("Redo restores the same part and warning",MaterialPart(w)==id))return false;
    app::SelectionSet selection;selection.entityIds={id};w.Viewport().SetSelection(selection);
    w.ApplyMaterialToSelection(QStringLiteral("プラ板"),1);
    if(!Explain("assigning material preserves the warning",MaterialPart(w)==id))return false;
    w.RunCommand("edit.undo");
    if(!Explain("one material Undo retains the original part warning",MaterialPart(w)==id))return false;
    w.RunCommand("edit.redo");
    if(!Explain("reopen preserves material geometry and warning",w.SaveAndReopen(QString::fromUtf8(file))
        &&MaterialPart(w)==id&&w.RebuildProblems().isEmpty()))return false;
    w.Viewport().SetSelection(selection);w.RefreshPartDock();
    return Explain("selecting the saved part shows its warning",w.PartDock().SelectionText().contains(QStringLiteral("THK-010"))
        &&w.PartDock().SelectionText().contains(QStringLiteral("均一")))
        &&Explain("saved part warning is also readable from the model tree",SavedWarningTooltip(w))&&Capture(w,file);
}
bool CaseThicken(V2MainWindow& w,bool independent)
{
    if(MakeGuide(w,true).IsNil())return false;
    w.SetMode(app::UiMode::Part);w.RunCommand("part.thicken");
    if(!Explain("source is picked through the 3D viewport",ClickOnAnyGuideSurface(w)))return false;
    auto* amount=w.findChild<QDoubleSpinBox*>("thickenAmount");
    auto* fixed=w.findChild<QCheckBox*>("thickenIndependent");
    if(!amount||!fixed||!amount->isVisible()||!fixed->isVisible())return false;
    fixed->setChecked(independent);amount->setValue(2.5);
    if(!w.ThickenDock().ClickPlacementCard(fabrication::ThicknessPlacement::Inside))return false;
    QApplication::processEvents();
    if(!Explain("preview warns about crossing the focal axis",w.ThickenDock().StatusTextJa().contains(QStringLiteral("自己交差"))
        &&w.ThickenDock().StatusTextJa().contains(QStringLiteral("均一"))))return false;
    amount->setValue(.5);QApplication::processEvents();
    if(!Explain("ordinary thickness does not retain an old crossing warning",
        !w.ThickenDock().StatusTextJa().contains(QStringLiteral("自己交差"))))return false;
    amount->setValue(2.5);QApplication::processEvents();
    if(!Explain("retained thickening preview restores its warning",
        w.ThickenDock().StatusTextJa().contains(QStringLiteral("自己交差"))))return false;
    if(!Capture(w,independent?"thicken-independent-preview":"thicken-dependent-preview"))return false;
    if(!Explain("confirm uses the same preview",w.ThickenDock().ClickConfirm()))return false;
    if(!Explain("confirmation keeps the warning visible",w.StatusText().contains(QStringLiteral("THK-010"))))return false;
    return CheckHistoryAndSave(w,independent?"swept-material-independent.kcd2":"swept-material-dependent.kcd2");
}
bool CaseExtrude(V2MainWindow& w)
{
    if(MakeGuide(w,false).IsNil())return false;
    w.SetMode(app::UiMode::Part);w.RunCommand("part.extrude");
    if(!ClickOnAnyGuideSurface(w))return false;
    app::ExtrudeChoice choice;choice.direction=modeling::ExtrudeDirectionMode::CustomXYZ;
    choice.customDirection={0,0,1};choice.distanceMm=8;
    w.ApplyExtrudeChoice(choice);
    auto* result=w.findChild<QLabel*>("extrudeResult");
    if(!Explain("crossing sweep preview warns",result&&result->text().contains(QStringLiteral("自己交差"))))return false;
    w.ApplyExtrudeChoice(choice); // Reuses the retained native preview.
    if(!Explain("cached preview keeps its warning",result->text().contains(QStringLiteral("自己交差"))))return false;
    auto* warning=w.findChild<QLabel*>("extrudeMaterialWarning");
    auto* scroll=w.findChild<QScrollArea*>("extrudeSettingsScroll");
    if(!Explain("crossing warning is visible before confirmation",warning&&warning->isVisible()
        &&warning->text().contains(QStringLiteral("均一"))
        &&w.rect().contains(QRect(warning->mapTo(&w,QPoint(0,0)),warning->size()))))return false;
    if(!scroll)return false;
    const auto position=warning->mapTo(&w,QPoint(0,0));
    scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());QApplication::processEvents();
    if(!Explain("warning stays visible when the settings are scrolled",warning->isVisible()
        &&warning->mapTo(&w,QPoint(0,0))==position))return false;
    scroll->verticalScrollBar()->setValue(0);QApplication::processEvents();
    if(!Capture(w,"extrude-cached-warning-preview"))return false;
    w.ExtrudeDock().PressConfirm();
    return CheckHistoryAndSave(w,"swept-material-extrude.kcd2");
}
}
std::vector<SelfTestCase> SweptMaterialCases()
{
    return {{"HP-MATERIAL thicken independent warning history and save",[](auto& w){return CaseThicken(w,true);}},
        {"HP-MATERIAL thicken dependent warning history and rebuild",[](auto& w){return CaseThicken(w,false);}},
        {"HP-MATERIAL folded extrude cached warning history and save",CaseExtrude}};
}
}
