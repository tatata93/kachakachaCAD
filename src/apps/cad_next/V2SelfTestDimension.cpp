#include "V2SelfTest.h"
#include "V2MainWindow.h"
#include "V2Viewport.h"
#include "V2DimensionTool.h"
#include "V2DrawingDock.h"
#include "kachakacha/document/Dimension.h"
#include <QApplication>
#include <QLineEdit>
#include <QTemporaryDir>
#include <QPushButton>
#include <QWidget>
#include <QDoubleSpinBox>
#include <QCheckBox>
#include <QComboBox>
#include <QEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPointF>
#include <QPixmap>
#include <QString>
#include <cmath>
namespace kachakacha::v2::selftest {
namespace {
bool DimensionFlow(V2MainWindow& window)
{
    window.resize(1500,900);QApplication::processEvents();
    auto& viewport=window.Viewport();viewport.SetViewDirection(ViewDirection::Top);viewport.SetVisibleWidthMm(200);
    const double scale=viewport.width()/200.0;const QPointF center(viewport.width()*0.5,viewport.height()*0.5);
    window.SelectTool(modeling::DrawingTool::Line);
    viewport.ClickAt(center+QPointF(-30*scale,-20*scale));viewport.ClickAt(center+QPointF(30*scale,-20*scale));
    window.RunCommand("dimension.open");QApplication::processEvents();
    auto* tool=dynamic_cast<V2DimensionTool*>(window.findChild<QWidget*>(QStringLiteral("dimensionTool")));
    if(!Explain("寸法コマンドで右ペインの道具を開く",tool!=nullptr))return false;
    const auto& curve=window.Session().Scene().curves.back();
    app::SelectionRef ref;ref.entityId=curve.entityId;ref.segmentId=curve.segmentId;
    tool->Reset();
    const auto screen=viewport.Mapping().Project((curve.segment.StartPoint()+curve.segment.EndPoint())*0.5);
    if(!screen)return false;
    const QPointF at(screen->x,screen->y);
    QMouseEvent pick(QEvent::MouseButtonPress,at,viewport.mapToGlobal(at),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(&viewport,&pick);
    auto* value=tool->findChild<QDoubleSpinBox*>(QStringLiteral("dimensionValue"));
    if(!Explain("道具を先に選び3Dクリックで対象を拾う",std::abs(value->value()-(curve.segment.EndPoint()-curve.segment.StartPoint()).Length())<1e-4))return false;
    value->setValue(20);
    if(!Explain("数値指定で寸法を作れる",tool->Commit()))return false;
    auto dim=window.Session().GetDocument().Snapshot().referenceDimensions.back();
    if(!Explain("線の長さが寸法値へ変わる",std::abs(document::EvaluateDimension(window.Session().GetDocument().Snapshot(),dim).Value().value-20)<1e-5))return false;
    if(!Explain("連続作成のパネルが残る",tool->isVisible()))return false;
    auto* driving=tool->findChild<QCheckBox*>(QStringLiteral("dimensionDriving"));
    if(!tool->AddTarget(ref))return false;
    value->setValue(99);driving->setChecked(false);
    if(!Explain("参照へ切替で右ペインの値も現在の形に戻る",std::abs(value->value()-20)<1e-5))return false;
    if(!tool->Commit())return false;
    if(!Explain("参照寸法も作れる",window.Session().GetDocument().Snapshot().referenceDimensions.size()==2))return false;
    tool->Load(dim.id);value->setValue(30);
    if(!tool->Commit())return false;
    if(!Explain("保存済み寸法を編集できる",std::abs(document::EvaluateDimension(window.Session().GetDocument().Snapshot(),dim).Value().value-30)<1e-5))return false;
    tool->Load(dim.id);
    tool->findChild<QComboBox*>(QStringLiteral("dimensionKind"))->setCurrentIndex(1);value->setValue(35);
    if(!tool->Commit())return false;
    if(!Explain("種類の変更でも同じ寸法を編集する",window.Session().GetDocument().Snapshot().referenceDimensions.size()==2
        && std::abs(document::EvaluateDimension(window.Session().GetDocument().Snapshot(),dim).Value().value-35)<1e-5))return false;
    if(qEnvironmentVariableIsSet("KACHACAD_DIMENSION_SCREENSHOT"))
        viewport.grab().save(window.Theme()==UiTheme::Normal ? QStringLiteral("_claudeout/dimension-normal.png") : QStringLiteral("_claudeout/dimension-win95.png"));
    QKeyEvent escape(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);QApplication::sendEvent(&viewport,&escape);
    return Explain("Escでも寸法ツールを維持",tool->isVisible() && viewport.KeptDimensionCount()==2);
}
bool DirectDimension(V2MainWindow& window)
{
    window.RunCommand("file.new");
    const auto wire=DrawRectangleAtByHand(window,0.3,0.3,0.7,0.7);
    if(wire.IsNil())return false;
    std::vector<app::SelectionRef> refs;
    for(const auto& c:window.Session().Scene().curves)if(c.entityId==wire){
        app::SelectionRef ref;ref.entityId=wire;ref.segmentId=c.segmentId;refs.push_back(ref);
    }
    if(refs.size()!=4)return false;
    window.Viewport().SetSelection({});window.RunCommand("dimension.open");
    auto* tool=dynamic_cast<V2DimensionTool*>(window.findChild<QWidget*>(QStringLiteral("dimensionTool")));
    if(!tool)return false;
    auto* kind=tool->findChild<QComboBox*>(QStringLiteral("dimensionKind"));
    auto* amount=tool->findChild<QDoubleSpinBox*>(QStringLiteral("editValue"));
    if(!kind || !amount)return false;
    auto selectPair=[&](int mode,int second) {
        kind->setCurrentIndex(mode);tool->Reset();
        return tool->AddTarget(refs[0]) && tool->AddTarget(refs[second]) && amount->isEnabled();
    };
    if(!selectPair(9,2))return false;
    const double old=amount->value();
    amount->setValue(old+2.);
    if(!Explain("move opposite edge",tool->Commit() && selectPair(9,2)
        && std::abs(amount->value()-old-2.)<1.e-5))return false;
    if(!selectPair(10,1) || std::abs(amount->value()-90.)>1.e-4)return false;
    amount->setValue(72.);
    if(!Explain("rotate about shared end",tool->Commit() && selectPair(10,1)
        && std::abs(amount->value()-72.)<1.e-5))return false;
    window.RunCommand("edit.undo");
    if(!selectPair(10,1) || std::abs(amount->value()-90.)>1.e-5)return false;
    window.RunCommand("edit.redo");
    return Explain("redo angle",selectPair(10,1) && std::abs(amount->value()-72.)<1.e-5);
}
bool DimensionRoleReplacement(V2MainWindow& window)
{
    window.RunCommand("file.new");
    const auto wire=DrawRectangleAtByHand(window,0.3,0.3,0.7,0.7);
    if(wire.IsNil())return false;
    std::vector<app::SelectionRef> refs;
    for(const auto& curve:window.Session().Scene().curves)if(curve.entityId==wire) {
        app::SelectionRef ref;ref.entityId=wire;ref.segmentId=curve.segmentId;refs.push_back(ref);
    }
    if(refs.size()<3)return false;
    window.Viewport().SetSelection({});window.RunCommand("dimension.open");
    auto* tool=dynamic_cast<V2DimensionTool*>(window.findChild<QWidget*>(QStringLiteral("dimensionTool")));
    if(!tool)return false;
    tool->findChild<QComboBox*>(QStringLiteral("dimensionKind"))->setCurrentIndex(5);
    tool->findChild<QCheckBox*>(QStringLiteral("dimensionDriving"))->setChecked(false);
    auto* a=tool->findChild<QPushButton*>(QStringLiteral("dimensionPickRole0"));
    auto* b=tool->findChild<QPushButton*>(QStringLiteral("dimensionPickRole1"));
    auto* clear=tool->findChild<QPushButton*>(QStringLiteral("dimensionClearRole0"));
    if(!a||!b||!clear)return false;
    b->click();(void)tool->AddTarget(refs[1]);
    a->click();if(!tool->AddTarget(refs[0]))return false;
    clear->click();if(!tool->AddTarget(refs[2]))return false;
    if(!tool->Commit())return false;
    const auto& dim=window.Session().GetDocument().Snapshot().referenceDimensions.back();
    return Explain("Bを先に選びAのみ交換してもBを保持する",dim.segments.size()==2
        &&dim.segments[0].segmentId==*refs[2].segmentId&&dim.segments[1].segmentId==*refs[1].segmentId);
}

void DimKey(QWidget& target,int code,const QString& text={})
{
    QKeyEvent key(QEvent::KeyPress,code,Qt::NoModifier,text);
    QApplication::sendEvent(&target,&key);
}
void DimClick(V2Viewport& view,QPointF p,QEvent::Type type=QEvent::MouseButtonPress)
{
    const QPointF screen=view.mapToGlobal(p);
    QMouseEvent mouse(type,p,screen,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(&view,&mouse);
    QMouseEvent release(QEvent::MouseButtonRelease,p,screen,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(&view,&release);
}
QLineEdit* DimEditor(V2Viewport& view)
{
    for(auto* e:view.findChildren<QLineEdit*>(QStringLiteral("dimensionInlineValue")))if(e->isVisible())return e;
    return nullptr;
}
bool DimType(V2Viewport& view,double value)
{
    auto* field=DimEditor(view);
    if(!field || !field->hasSelectedText())return false;
    for(const auto c:QString::number(value,'f',3))DimKey(*field,c.unicode(),QString(c));
    DimKey(*field,Qt::Key_Return);
    return !DimEditor(view);
}
bool DimMeasured(V2MainWindow& w,const std::string& kind,double expected)
{
    const auto& doc=w.Session().GetDocument().Snapshot();
    if(doc.referenceDimensions.size()!=1)return false;
    const auto& dim=doc.referenceDimensions.front();
    if(!dim.driving || dim.kind!=kind || !dim.labelPosition)return false;
    const auto measure=document::EvaluateDimension(doc,dim);
    return measure.HasValue() && std::abs(measure.Value().value*(dim.unit=="rad"?180./std::acos(-1.):1.)-expected)<1.e-4;
}
void DimBegin(V2MainWindow& w)
{
    w.SelectTool(modeling::DrawingTool::Select);
    auto& view=w.Viewport();
    view.SetSelection({});view.setFocus();DimKey(view,Qt::Key_D,QStringLiteral("d"));QApplication::processEvents();
}
bool DimRoundTrip(V2MainWindow& w,const std::string& kind,double value)
{
    if(!Explain("D → pick → place → type once",DimType(w.Viewport(),value) && DimMeasured(w,kind,value)))return false;
    auto& view=w.Viewport();
    DimKey(view,Qt::Key_Escape);
    QApplication::processEvents();
    const auto& doc=w.Session().GetDocument().Snapshot();
    const auto label=view.Mapping().Project(*doc.referenceDimensions.front().labelPosition);
    if(!label)return false;
    const QPointF pos(label->x+4,label->y-4);
    if(!Explain("saved label can be picked",view.DimensionAt(pos).has_value()))return false;
    DimClick(view,pos);DimClick(view,pos,QEvent::MouseButtonDblClick);
    if(!Explain("double click without opening a panel",DimType(view,value+1) && DimMeasured(w,kind,value+1)))return false;
    DimKey(view,Qt::Key_Escape);
    w.RunCommand("edit.undo");
    if(!Explain("single Undo",DimMeasured(w,kind,value)))return false;
    w.RunCommand("edit.redo");
    return Explain("single Redo",DimMeasured(w,kind,value+1));
}
bool DimensionMouseSequence(V2MainWindow& w)
{
    QTemporaryDir folder;
    if(!folder.isValid())return false;
    auto& view=w.Viewport();
    for(int i=0;i<20;++i) {
        w.RunCommand("file.new");
        w.resize(i<10?1500:1280,900);QApplication::processEvents();
        view.SetViewDirection(ViewDirection::Top);view.SetVisibleWidthMm(200);
        const double s=view.width()/200.;
        const QPointF c(view.width()*0.5,view.height()*0.5);
        const int mode=i%5;
        const bool circle=mode==1;
        const bool pair=mode>=3;
        if(pair) {
            if(DrawRectangleAtByHand(w,0.33,0.33,0.60,0.65).IsNil())return false;
        }else{
            w.SelectTool(circle?modeling::DrawingTool::Circle:modeling::DrawingTool::Line);
            view.ClickAt(c+QPointF(-25*s,-15*s));
            view.ClickAt(c+QPointF(circle?-10*s:25*s,-15*s));
        }
        DimBegin(w);
        const auto& curves=w.Session().Scene().curves;
        if(curves.size()<(pair?4u:1u))return false;
        const auto project=[&](int offset,double t){
            const auto p=view.Mapping().Project(curves[curves.size()-1-offset].segment.Evaluate(t));
            return p?QPointF(p->x,p->y):QPointF();
        };
        if(mode==2){DimClick(view,project(0,0));DimClick(view,project(0,1));}
        else DimClick(view,project(0,0.5));
        if(pair)DimClick(view,project(mode==3?2:1,0.5));
        const auto revision=w.Session().GetDocument().Revision();
        const QPointF pos(view.width()*0.23,view.height()*0.47);
        DimClick(view,pos);
        auto* field=DimEditor(view);
        if(!field || !field->hasSelectedText()){
            Note(("dimension sketch "+std::to_string(i)+" "+w.StatusText().toStdString()).c_str());
            if(qEnvironmentVariableIsSet("KACHACAD_DIMENSION_SCREENSHOT"))
                w.grab().save(QStringLiteral("_claudeout/dim-failure.png"));
        }
        if(!Explain("placement focuses the value without committing",field && field->hasSelectedText()
            && revision==w.Session().GetDocument().Revision()))return false;
        if(qEnvironmentVariableIsSet("KACHACAD_DIMENSION_SCREENSHOT") && i<5)
            view.grab().save(QStringLiteral("_claudeout/dimension-input-%1.png").arg(i));
        if(i==0) {
            field->setText(QStringLiteral("abc"));DimKey(*field,Qt::Key_Return);
            if(!Explain("invalid input stays open",DimEditor(view)!=nullptr))return false;
            DimKey(*field,Qt::Key_Escape);
            if(!Explain("Esc left document unchanged",!DimEditor(view) && revision==w.Session().GetDocument().Revision()))return false;
            DimClick(view,project(0,0.5));DimClick(view,pos);
        }
        const auto kind=circle?"dim_diameter":mode==3?"dim_horizontal":mode==4?"dim_angle":"dim_length";
        const double value=(mode==4?70.:mode==3?40.:22.)+i*0.125;
        if(!DimRoundTrip(w,kind,value))return false;
        if(!w.SaveAndReopen(folder.filePath(QStringLiteral("dim%1.kcd2").arg(i)))
            || !Explain("reopen keeps the driven value",DimMeasured(w,kind,value+1)))return false;
    }
    return true;
}
bool DimensionPlacement(V2MainWindow& w)
{
    auto& view=w.Viewport();
    w.resize(1400,900);QApplication::processEvents();
    for(int i=0;i<4;++i){
        w.RunCommand("file.new");
        view.SetViewDirection(ViewDirection::Top);view.SetVisibleWidthMm(200);
        const QPointF center(view.width()/2.,view.height()/2.);
        if(i==3){
            modeling::ToolSettings settings;
            settings.arcMode=modeling::ArcMode::EndpointsAndRadius;settings.radiusMm=50.;
            w.DrawingDock().SetSettings(settings);
        }
        w.SelectTool(i==3?modeling::DrawingTool::Arc:modeling::DrawingTool::Line);
        view.ClickAt(center-QPointF(75,42));view.ClickAt(center+QPointF(75,42));
        DimBegin(w);
        const auto& curves=w.Session().Scene().curves;
        if(curves.empty())return false;
        const auto p=view.Mapping().Project(curves.back().segment.Evaluate(0.5));
        if(!p)return false;
        DimClick(view,{p->x,p->y});
        const auto c=QPointF(p->x,p->y);
        const auto move=[&](QPointF pt){
            QMouseEvent event(QEvent::MouseMove,pt,view.mapToGlobal(pt),Qt::NoButton,Qt::NoButton,Qt::NoModifier);
            QApplication::sendEvent(&view,&event);
        };
        move(c+QPointF(-140,0));move(c+QPointF(0,-102));
        const auto place=c+(i==0?QPointF(0,-122):i==1?QPointF(-160,0):QPointF(-160,116));
        move(place);DimClick(view,place);
        const auto kind=i==0?"dim_horizontal":i==1?"dim_vertical":i==2?"dim_length":"dim_radius";
        if(!Explain(kind,DimRoundTrip(w,kind,32.75)))return false;
    }
    return true;
}
bool DimensionDrawingPoints(V2MainWindow& w)
{
    auto& view=w.Viewport();
    for(int count:{2,3}){
        w.RunCommand("file.new");
        view.SetViewDirection(ViewDirection::Top);view.SetVisibleWidthMm(200);
        const QPointF center(view.width()/2.,view.height()/2.);
        view.setFocus();
        QKeyEvent pointKey(QEvent::KeyPress,Qt::Key_D,Qt::ShiftModifier,QStringLiteral("D"));
        QApplication::sendEvent(&view,&pointKey);
        if(!Explain("Shift+D opens point tool",w.Session().CurrentTool()==modeling::DrawingTool::Point))return false;
        view.ClickAt(center-QPointF(96,0));view.ClickAt(center);
        if(count==3)view.ClickAt(center+QPointF(0,84));
        DimBegin(w);
        const auto& points=w.Session().Scene().points;
        if(points.size()!=static_cast<std::size_t>(count))return false;
        for(const auto& point:points){
            const auto pos=view.Mapping().Project(point.position);
            if(!pos)return false;
            DimClick(view,{pos->x,pos->y});
        }
        const auto revision=w.Session().GetDocument().Revision();
        DimClick(view,center-QPointF(128,114));
        if(!Explain("drawing points edit",DimType(view,45.)
            && w.Session().GetDocument().Revision()!=revision
            && w.Session().GetDocument().Snapshot().referenceDimensions.empty()))return false;
        const auto& after=w.Session().Scene().points;
        const auto u=after[0].position-after[1].position;
        if(count==2 && !Explain("point distance",std::abs(u.Length()-45.)<1e-5))return false;
        if(count==3){
            const auto v=after[2].position-after[1].position;
            if(!Explain("point angle",std::abs(Dot(Normalized(u),Normalized(v))-std::sqrt(0.5))<1e-5))return false;
        }
        DimKey(view,Qt::Key_Escape);
    }
    return true;
}
bool DimensionNormal(V2MainWindow& window){window.ApplyTheme(UiTheme::Normal);return DimensionFlow(window);}
bool DimensionWin95(V2MainWindow& window){window.ApplyTheme(UiTheme::Windows95);return DimensionFlow(window);}
bool CloseFocusedViewport(V2MainWindow&)
{
    for(int iteration=0;iteration<5;++iteration) {
        auto child=std::make_unique<V2MainWindow>();child->show();QApplication::processEvents();
        child->Viewport().setFocus();QApplication::processEvents();
        child->Viewport().SetAxisConstraintByKey(true);
        child->Viewport().SetSnapSuppressedByKey(true);
        child.reset();QApplication::processEvents();
    }
    return true;
}
}
std::vector<SelfTestCase> DimensionCases()
{
    return {{"HP-DIM-05 D place edit cancel and reopen 20 sketches",&DimensionMouseSequence},
        {"HP-DIM-06 projected length and arc radius",&DimensionPlacement},
        {"HP-DIM-07 point distance and angle",&DimensionDrawingPoints},
        {"HP-DIM-04 selected distance and angle",&DirectDimension},{"HP-DIM-03 role replacement preserves the other input",&DimensionRoleReplacement},{"HP-DIM-01 寸法作成と編集を続ける",&DimensionNormal},{"HP-DIM-02 Win95寸法操作",&DimensionWin95},
        {"HP-LIFE-01 拘束中のビューを持つウインドウを終了できる",&CloseFocusedViewport}};
}
}
