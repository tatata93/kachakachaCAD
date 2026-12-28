// Optional, reproducible UI scenarios. Geometry is made by visible controls,
// never by constructing features or passing shapes into the document.
#include "V2SelfTest.h"
#include "V2SelfTestToolbar.h"
#include "V2LoopFacesTool.h"
#include "V2MainWindow.h"
#include "V2GeometryJob.h"
#include "V2EntityTree.h"
#include "V2ParameterDock.h"
#include "V2InstructionSheet.h"
#include <QInputMethodEvent>
#include "V2DocumentTiming.h"
#include "kachakacha/app/Ribbon.h"
#include "kachakacha/app/GuideTableBuild.h"
#include "kachakacha/modeling/MeshPick.h"
#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAbstractSpinBox>
#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QChar>
#include <QCheckBox>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QCryptographicHash>
#include <QDir>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFocusEvent>
#include <QFormLayout>
#include <QHeaderView>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLineEdit>
#include <QLabel>
#include <QListWidget>
#include <QMouseEvent>
#include <QMenu>
#include <QMenuBar>
#include <QObject>
#include <QPixmap>
#include <QPoint>
#include <QPointF>
#include <QPointer>
#include <QPushButton>
#include <QPlainTextEdit>
#include <QTextEdit>
#include <QScrollArea>
#include <QScopeGuard>
#include <QStyle>
#include <QString>
#include <QStyleOptionViewItem>
#include <QTabWidget>
#include <QTabBar>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QTreeWidgetItemIterator>
#include <QWidget>
#include <QWheelEvent>
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <map>
#include <optional>
#include <utility>

namespace kachakacha::v2::selftest {
QJsonObject InspectDomeSections(V2MainWindow&, const QJsonArray& ids,
    const QJsonArray& sections, const QJsonArray& offsets, const QJsonArray& wires);

namespace {
using base::EntityId;
QString Utf8(std::string_view s){return QString::fromUtf8(s.data(),int(s.size()));}

void Reveal(QWidget& widget)
{
    for(auto* p=widget.parentWidget();p;p=p->parentWidget())
        if(auto* scroll=dynamic_cast<QScrollArea*>(p))scroll->ensureWidgetVisible(&widget);
    QApplication::processEvents();
}

bool ActivateForInput(QWidget& widget)
{
    auto* window=widget.window();
    if(!window||!window->isVisible())return false;
    if(auto* modal=QApplication::activeModalWidget();modal&&modal->window()!=window)
        return false;
    // A menu is a visible popup, not an activatable top-level editor window.
    // Dispatch only to the popup Qt actually owns, including an opened submenu.
    if(window->windowType()==Qt::Popup)
        return QApplication::activePopupWidget()==window;
    // sendEvent bypasses the platform activation caused by a person's click.
    // A finished calculation dialog can leave no active Qt window. Restore the
    // input window through the normal window API before dispatching shortcuts;
    // never trigger a QAction or alter document history to make the replay pass.
    if(!window->isActiveWindow()) {
        QElapsedTimer timeout;timeout.start();
        while(!window->isActiveWindow()&&timeout.elapsed()<1000) {
            window->activateWindow();
            QEventLoop wait;QTimer::singleShot(10,&wait,&QEventLoop::quit);
            wait.exec(QEventLoop::ExcludeUserInputEvents);
            if(auto* modal=QApplication::activeModalWidget();modal&&modal->window()!=window)
                return false;
        }
    }
    return window->isActiveWindow();
}

bool Mouse(QWidget& widget,QPointF p,Qt::KeyboardModifiers modifiers=Qt::NoModifier)
{
    if(!widget.isVisible()||!widget.isEnabled()||!widget.rect().contains(p.toPoint()))return false;
    if(!ActivateForInput(widget))return false;
    for(const auto type:{QEvent::MouseButtonPress,QEvent::MouseButtonRelease}){
        QMouseEvent event(type,p,QPointF(widget.mapToGlobal(p.toPoint())),Qt::LeftButton,
            type==QEvent::MouseButtonPress?Qt::LeftButton:Qt::NoButton,modifiers);
        QApplication::sendEvent(&widget,&event);
    }
    QApplication::processEvents();return true;
}

bool Key(QWidget& target,const QString& sequence)
{
    const QKeySequence keys(sequence);if(keys.isEmpty()||keys.count()!=1)return false;
    if(!ActivateForInput(target))return false;
    const auto chord=keys[0];
    QKeyEvent press(QEvent::KeyPress,chord.key(),chord.keyboardModifiers());
    QKeyEvent release(QEvent::KeyRelease,chord.key(),chord.keyboardModifiers());
    QApplication::sendEvent(&target,&press);QApplication::sendEvent(&target,&release);
    QApplication::processEvents();return true;
}

bool ChooseCurvePoint(V2Viewport& view, QPointF pixel, Qt::KeyboardModifiers modifiers)
{
    bool chosen = false;
    QTimer pick;
    pick.setSingleShot(true);
    QObject::connect(&pick, &QTimer::timeout, &pick, [&chosen] {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!menu) return;
        for (auto* action : menu->actions()) {
            if (action->objectName() != QStringLiteral("ordinaryCurvePoint")) continue;
            menu->setActiveAction(action);
            QKeyEvent accept(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
            QApplication::sendEvent(menu, &accept);
            chosen = true;
            return;
        }
        menu->close();
    });
    pick.start(0);
    view.PressRightWithoutMoving(pixel, modifiers);
    return chosen;
}

bool Text(QLineEdit& input,const QString& value,bool commit=true,bool exact=true)
{
    Reveal(input);if(!input.isVisible()||!input.isEnabled()||input.isReadOnly())return false;
    input.setFocus();QFocusEvent focus(QEvent::FocusIn);QApplication::sendEvent(&input,&focus);
    input.selectAll();
    for(const auto ch:value){
        const auto upper=ch.toUpper();
        QKeyEvent key(QEvent::KeyPress,upper.unicode(),Qt::NoModifier,QString(ch));
        QApplication::sendEvent(&input,&key);
    }
    if(exact&&input.text()!=value)return false;
    if(commit){Key(input,"Return");Key(input,"Tab");}
    QApplication::processEvents();return true;
}

bool Number(QWidget* field,double value)
{
    if(!field||!std::isfinite(value))return false;
    auto* spin=dynamic_cast<QAbstractSpinBox*>(field);
    if(!spin)return false;
    auto* input=field->findChild<QLineEdit*>();
    if(!input||!Text(*input,QString::number(value,'g',12),false,false))return false;
    // Enter is the normal tool confirmation shortcut. Leave a numeric field
    // with Tab so a multi-field tool can be configured before confirmation.
    if(!Key(*input,"Tab"))return false;
    // The embedded editor can receive our synthetic focus while its spin box
    // is not the platform focus widget (also with offscreen Qt). Complete the
    // departure at the owning control, as a real click on the next field does.
    // Qt validates/commits the text; never assign the value or skip comparison.
    QFocusEvent leave(QEvent::FocusOut,Qt::TabFocusReason);
    QApplication::sendEvent(spin,&leave);
    QApplication::processEvents();
    bool ok=false;const auto actual=field->property("value").toDouble(&ok);
    if(!ok||std::abs(actual-value)>1e-7*std::max(1.,std::abs(value)))
        std::cerr<<"UI numeric wanted="<<value<<" actual="<<actual<<" text="
                 <<input->text().toStdString()<<std::endl;
    return ok&&std::abs(actual-value)<=1e-7*std::max(1.,std::abs(value));
}

bool Mode(V2MainWindow& w,app::UiMode mode)
{
    if(w.Mode()==mode)return true;
    auto* bar=w.findChild<QToolBar*>("modeBar");if(!bar)return false;
    for(auto* b:bar->findChildren<QToolButton*>())if(b->text()==Utf8(app::UiModeNameJa(mode)))
        return Mouse(*b,b->rect().center())&&w.Mode()==mode;
    return false;
}

bool MenuCommand(V2MainWindow& w,const QString& command)
{
    auto* action=w.ActionFor(command.toStdString());auto* bar=w.menuBar();
    if(!action||!bar||!action->isEnabled())return false;
    std::vector<QMenu*> path;
    const std::function<bool(QMenu*)> find=[&](QMenu* menu) {
        path.push_back(menu);
        for(auto* entry:menu->actions())if(entry==action)return true;
        for(auto* entry:menu->actions())if(entry->menu()&&find(entry->menu()))return true;
        path.pop_back();return false;
    };
    for(auto* top:bar->actions())if(top->menu()&&find(top->menu())) {
        if(!Mouse(*bar,bar->actionGeometry(top).center()))return false;
        const auto opened=[](QMenu& menu) {
            QElapsedTimer timeout;timeout.start();
            while((!menu.isVisible()||QApplication::activePopupWidget()!=&menu)&&timeout.elapsed()<1000) {
                QEventLoop wait;QTimer::singleShot(10,&wait,&QEventLoop::quit);wait.exec();
            }
            return menu.isVisible()&&QApplication::activePopupWidget()==&menu;
        };
        if(!opened(*path.front()))return false;
        for(std::size_t i=1;i<path.size();++i) {
            if(!Mouse(*path[i-1],path[i-1]->actionGeometry(path[i]->menuAction()).center())
                ||!opened(*path[i]))return false;
        }
        return Mouse(*path.back(),path.back()->actionGeometry(action).center());
    }
    return false;
}

bool Tool(V2MainWindow& w,const QJsonObject& step)
{
    V2DocumentTiming timing("replay-tool");
    timing.Mark("begin");
    const auto command=step["command"].toString();const auto label=step["label"].toString();
    for(const auto mode:app::AllUiModes())for(const auto& category:app::RibbonCategoriesFor(mode))
        for(const auto& tool:category.tools)if((!command.isEmpty()||!label.isEmpty())
            &&(command.isEmpty()||Utf8(tool.commandId)==command)
            &&(label.isEmpty()||Utf8(tool.labelJa)==label)){
            if(!Mode(w,mode))return false;
            timing.Mark("mode");
            const auto press=[](QWidget* button){return Mouse(*button,button->rect().center());};
            if(!ClickRibbonItem(w.Ribbon(),"ribbonCategory",Utf8(category.labelJa),press))return false;
            timing.Mark("category");
            const bool result=ClickRibbonItem(w.Ribbon(),"ribbonTool",Utf8(tool.labelJa),press);
            timing.Mark("tool");return result;
        }
    return !command.isEmpty()&&MenuCommand(w,command);
}

// Read positions from displayed edge polylines, then send the same mouse input
// as a person. Never construct a selection reference or change model geometry.
std::optional<geometry::Vector3> NativeEdgePoint(V2MainWindow& w,EntityId id,int edge,double parameter)
{
    if(edge<0||!std::isfinite(parameter)||parameter<0||parameter>1)return std::nullopt;
    for(const auto& shape:w.Viewport().ShapeViews())if(shape.entityId==id){
        if(static_cast<std::size_t>(edge)>=shape.mesh.edges.size())return std::nullopt;
        const auto& points=shape.mesh.edges[static_cast<std::size_t>(edge)];
        if(points.size()<2)return std::nullopt;
        double length=0;for(std::size_t i=1;i<points.size();++i)length+=geometry::Distance(points[i-1],points[i]);
        if(length<=1e-12)return std::nullopt;
        double remaining=length*parameter;
        for(std::size_t i=1;i<points.size();++i){
            const double span=geometry::Distance(points[i-1],points[i]);
            if(span>0&&remaining<=span)return points[i-1]+(points[i]-points[i-1])*(remaining/span);
            remaining-=span;
        }
        return points.back();
    }
    return std::nullopt;
}

QJsonObject Read(const QString& path)
{
    QFile file(path);if(!file.open(QIODevice::ReadOnly))return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

bool Write(const QString& path,const QJsonObject& data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());QFile file(path);
    return file.open(QIODevice::WriteOnly)&&file.write(QJsonDocument(data).toJson())>0;
}

QJsonArray DisplayedNotices(const V2MainWindow& window)
{
    QJsonArray notices;
    if (const auto* dock = window.findChild<QWidget*>("diagnosticDock")) {
        for (const auto* list : dock->findChildren<QListWidget*>()) {
            for (int i = 0; i < list->count(); ++i) notices.append(list->item(i)->text());
        }
    }
    return notices;
}

struct Replay {
    V2MainWindow& w;
    QString root;
    QJsonObject aliases;
    QJsonArray trace;
    int index=0;
    std::vector<EntityId> markedEntities;

    QJsonObject InputRuntime() const
    {
        const auto widget=[](QWidget* value) {
            return value ? QJsonObject{{"name",value->objectName()},
                {"type",value->metaObject()->className()},{"visible",value->isVisible()}}
                : QJsonObject{};
        };
        const auto action=[&](const char* id) {
            const auto* value=w.ActionFor(id);
            return value ? QJsonObject{{"enabled",value->isEnabled()},{"visible",value->isVisible()},
                {"shortcut",value->shortcut().toString()}} : QJsonObject{};
        };
        auto* focus=QApplication::focusWidget();
        return {{"windowActive",w.isActiveWindow()},
            {"applicationState",int(QApplication::applicationState())},
            {"activeWindowIsSelf",QApplication::activeWindow()==&w},
            {"activeWindow",widget(QApplication::activeWindow())},
            {"activeModal",widget(QApplication::activeModalWidget())},
            {"activePopup",widget(QApplication::activePopupWidget())},
            {"focus",widget(focus)},{"focusWindowIsSelf",focus&&focus->window()==&w},
            {"canUndo",w.Session().GetDocument().CanUndo()},
            {"canRedo",w.Session().GetDocument().CanRedo()},
            {"undoAction",action("edit.undo")},{"redoAction",action("edit.redo")},
            {"calculationActive",V2GeometryJob::Active()},
            {"placedPoints",double(w.Session().PlacedPointCount())},
            {"pendingCommand",w.PendingCommandLabel()},
            {"toolPicking",w.Viewport().ToolPickActive()},
            {"pointPickPending",w.Viewport().PickPending()},
            {"referencePickPending",w.Viewport().ReferencePickPending()}};
    }

    QWidget* Field(const QJsonObject& step) const
    {
        QWidget* parent=&w;
        if(step.contains("within"))parent=w.findChild<QWidget*>(step["within"].toString());
        if(!parent)return nullptr;
        std::vector<QWidget*> matches;
        for(auto* field:parent->findChildren<QWidget*>()){
            if(!field->isVisible())continue;
            if(step.contains("widget")&&field->objectName()!=step["widget"].toString())continue;
            if(step.contains("fieldLabel")){
                bool labelled=false;
                for(auto* form:parent->findChildren<QFormLayout*>())
                    if(auto* label=dynamic_cast<QLabel*>(form->labelForField(field)))
                        labelled=labelled||label->text()==step["fieldLabel"].toString();
                if(!labelled)continue;
            }
            if(!step.contains("widget")&&!step.contains("fieldLabel"))continue;
            matches.push_back(field);
        }
        return matches.size()==1?matches.front():nullptr;
    }

    QString Resolve(QString value) const
    {
        if(value.startsWith('$'))return aliases[value.mid(1)].toString();
        return value;
    }

    QString Path(const QJsonObject& step) const
    {
        const auto name=step["path"].toString();
        return QFileInfo(name).isAbsolute()?name:QDir(root).absoluteFilePath(name);
    }

    bool Visibility(const QJsonObject& step)
    {
        auto* tree=w.EntityTree();if(!tree)return false;
        const auto id=Resolve(step["id"].toString());
        const auto key=step.contains("key")?step["key"].toString():
            (step["group"].toBool()?"group:":"entity:")+id;
        auto* row=tree->FindKey(key);if(!row)return false;
        for(auto* p=row->parent();p;p=p->parent())p->setExpanded(true);
        QApplication::processEvents();tree->scrollToItem(row);QApplication::processEvents();
        const auto wanted=step["value"].toBool()?Qt::Checked:Qt::Unchecked;
        if(row->checkState(0)==wanted)return true;
        QStyleOptionViewItem option;option.initFrom(tree);option.rect=tree->visualItemRect(row);
        option.features|=QStyleOptionViewItem::HasCheckIndicator;option.checkState=row->checkState(0);
        const auto hit=tree->style()->subElementRect(QStyle::SE_ItemViewItemCheckIndicator,&option,tree).center();
        if(!Mouse(*tree->viewport(),hit))return false;
        row=tree->FindKey(key);
        return row&&row->checkState(0)==wanted;
    }

    bool Ray(const QJsonObject& step) const
    {
        const auto vector=[](const QJsonArray& a){return geometry::Vector3{a[0].toDouble(),a[1].toDouble(),a[2].toDouble()};};
        const auto origin=vector(step["origin"].toArray()),direction=vector(step["direction"].toArray());
        const auto parsed=EntityId::Parse(Resolve(step["id"].toString()).toStdString());if(!parsed)return false;
        for(const auto& shape:w.Viewport().ShapeViews())if(shape.entityId==*parsed){
            const bool hit=std::any_of(shape.mesh.triangles.begin(),shape.mesh.triangles.end(),[&](const auto& t){
                return modeling::RayHitsTriangle(origin,direction,t);});
            return hit==step["hit"].toBool();
        }
        return false;
    }

    bool Point(const QJsonObject& step)
    {
        const auto id=EntityId::Parse(Resolve(step["id"].toString()).toStdString());if(!id)return false;
        const double parameter=step["parameter"].toDouble();
        if(!std::isfinite(parameter)||parameter<0||parameter>1)return false;
        std::optional<geometry::Vector3> position;
        if(step.contains("native_edge"))position=NativeEdgePoint(w,*id,step["native_edge"].toInt(-1),parameter);
        else {
            int at=step["segment"].toInt();
            for(const auto& curve:w.Session().Scene().curves)if(curve.entityId==*id&&at--==0){
                position=curve.segment.Evaluate(parameter);break;
            }
        }
        if(!position)return false;
        const auto p=w.Viewport().Mapping().Project(*position);if(!p)return false;
        const QPointF pixel(p->x,p->y);
        const auto modifiers=step["add"].toBool()?Qt::ControlModifier:Qt::NoModifier;
        QMouseEvent move(QEvent::MouseMove,pixel,QPointF(w.Viewport().mapToGlobal(pixel.toPoint())),
            Qt::NoButton,Qt::NoButton,modifiers);
        QApplication::sendEvent(&w.Viewport(),&move);QApplication::processEvents();
        const bool sent=step["vertex"].toBool()
            ? ChooseCurvePoint(w.Viewport(),pixel,modifiers) : Mouse(w.Viewport(),pixel,modifiers);
        QString picked;for(const auto& selected:w.Viewport().Selection().entityIds)picked+=QString::fromStdString(selected.ToString())+' ';
        Note(QStringLiteral("replay point %1 at %2,%3 add=%4 selected=%5")
            .arg(Resolve(step["id"].toString())).arg(pixel.x()).arg(pixel.y()).arg(step["add"].toBool()).arg(picked).toUtf8().constData());
        return sent;
    }

    bool Face(const QJsonObject& step)
    {
        // Read the displayed geometry solely to locate a human-visible click.
        // Do not inject a SelectionRef, native face or approximation input.
        const auto id=EntityId::Parse(Resolve(step["id"].toString()).toStdString());if(!id)return false;
        const auto faceIndex=step["face"].toInt(-1);if(faceIndex<0)return false;
        std::vector<geometry::Vector3> centers;
        for(const auto& shape:w.Viewport().ShapeViews())if(shape.entityId==*id)
            for(const auto& triangle:shape.mesh.triangles)if(triangle.faceIndex==std::size_t(faceIndex))
                centers.push_back((triangle.points[0]+triangle.points[1]+triangle.points[2])*(1./3));
        if(centers.empty())return false;
        geometry::Vector3 middle;for(const auto& center:centers)middle=middle+center;
        middle=middle*(1./centers.size());
        const auto center=*std::min_element(centers.begin(),centers.end(),[&](const auto& a,const auto& b){
            return geometry::Distance(a,middle)<geometry::Distance(b,middle);});
        const auto projected=w.Viewport().Mapping().Project(center);if(!projected)return false;
        const QPointF at(projected->x,projected->y);
        if(w.Viewport().ViewButtonAt(at))return false;
        QMouseEvent move(QEvent::MouseMove,at,QPointF(w.Viewport().mapToGlobal(at.toPoint())),Qt::NoButton,Qt::NoButton,Qt::NoModifier);
        QApplication::sendEvent(&w.Viewport(),&move);QApplication::processEvents();
        if(step["hoverOnly"].toBool())return true;
        return Mouse(w.Viewport(),at,step["add"].toBool()?Qt::ControlModifier:Qt::NoModifier);
    }

    bool Select(const QJsonObject& step)
    {
        const auto parsed=EntityId::Parse(Resolve(step["id"].toString()).toStdString());
        auto* tree=w.EntityTree();if(!parsed||!tree)return false;
        // Platform mouse dispatch focuses the item view before its press. Our
        // direct Qt events must do this before scrolling, otherwise focus can
        // reveal the previous current row after we have located the new row.
        tree->setFocus(Qt::MouseFocusReason);QApplication::processEvents();
        const auto findRow=[&]{auto* row=w.ItemOfEntity(*parsed);
            return row?row:tree->FindKey("group:"+Resolve(step["id"].toString()));};
        auto* row=findRow();bool group=false;
        if(row)group=V2EntityTree::KeyOf(row).startsWith("group:");
        if(!row)return false;
        for(auto* p=row->parent();p;p=p->parent())p->setExpanded(true);
        QApplication::processEvents();
        tree->doItemsLayout();
        tree->scrollToItem(row,QAbstractItemView::PositionAtCenter);QApplication::processEvents();
        row=findRow();if(!row)return false;
        // Long labels can make the logical row wider than the viewport. A
        // person clicks its visible portion, rather than the offscreen centre.
        const auto point=tree->visualItemRect(row).intersected(tree->viewport()->rect()).center();
        if(tree->itemAt(point)!=row)return false;
        std::cout<<"UI tree "<<Resolve(step["id"].toString()).toStdString()<<" row="<<row->text(0).toStdString()
            <<" pixel="<<point.x()<<","<<point.y()<<" viewport="<<tree->viewport()->width()<<","<<tree->viewport()->height()<<std::endl;
        const bool roleInput=w.Viewport().PickPending()||w.Viewport().ReferencePickPending();
        if (step["context"].toBool()) {
            bool opened=false;
            QTimer closePopup;
            closePopup.setInterval(1);
            QObject::connect(&closePopup,&QTimer::timeout,&w,[&] {
                if (auto* popup=qobject_cast<QMenu*>(QApplication::activePopupWidget())) {
                    closePopup.stop();
                    opened=true;
                    QKeyEvent escape(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);
                    QApplication::sendEvent(popup,&escape);
                    if (popup->isVisible()) {
                        opened=false;
                        popup->close();
                    }
                }
            });
            closePopup.start();
            const QPoint global=tree->viewport()->mapToGlobal(point);
            QContextMenuEvent context(QContextMenuEvent::Mouse,point,global);
            QApplication::sendEvent(tree->viewport(),&context);
            QApplication::processEvents();
            if (!opened || QApplication::activePopupWidget()) return false;
        } else if(!Mouse(*tree->viewport(),point,step["add"].toBool()?Qt::ControlModifier:Qt::NoModifier)) {
            return false;
        }
        if (step.contains("minimumSelection"))
            return w.Viewport().Selection().entityIds.size() >= std::size_t(step["minimumSelection"].toInt());
        if(roleInput) {
            const bool pending=w.Viewport().PickPending()||w.Viewport().ReferencePickPending();
            return step["expect_rejected"].toBool()?pending:!pending;
        }
        if(step.contains("rename")){
            tree->setFocus();if(!Key(*tree,"F2"))return false;
            auto* editor=tree->findChild<QLineEdit*>();
            return editor&&Text(*editor,step["rename"].toString());
        }
        if(group)return tree->FindKey("group:"+Resolve(step["id"].toString()))->isSelected();
        const auto& selected=w.Viewport().Selection().entityIds;
        return std::find(selected.begin(),selected.end(),*parsed)!=selected.end();
    }

    bool ViewportGesture(const QJsonObject& step)
    {
        auto& viewport=w.Viewport();
        const auto count=std::clamp(step["moves"].toInt(1),1,120);
        const auto kind=step["kind"].toString();
        const auto revision=w.Session().GetDocument().Revision();
        const auto selection=viewport.Selection().entityIds;
        const auto orientation=viewport.Orientation();
        const auto width=viewport.VisibleWidthMm();
        const QPointF center(viewport.width()*step["x"].toDouble(.5),
                             viewport.height()*step["y"].toDouble(.5));
        const auto mouse=[&](QEvent::Type type,QPointF at,Qt::MouseButton button,
                             Qt::MouseButtons pressed,Qt::KeyboardModifiers modifiers) {
            QMouseEvent event(type,at,QPointF(viewport.mapToGlobal(at.toPoint())),button,pressed,modifiers);
            QApplication::sendEvent(&viewport,&event);
            QApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        };
        const auto hover=[&](QPointF at) {
            QElapsedTimer timer;timer.start();
            mouse(QEvent::MouseMove,at,Qt::NoButton,Qt::NoButton,Qt::NoModifier);
            std::cout<<"replay resume hover ms="<<timer.nsecsElapsed()/1e6<<std::endl;
        };
        if (kind=="navigator") {
            const auto layout=viewport.ViewGadgets();
            const auto button=std::find_if(layout.gadgets.begin(),layout.gadgets.end(),[](const auto& gadget){
                return gadget.kind==view::ViewGadgetKind::Orbit && gadget.direction==view::ViewGadgetDirection::Right;
            });
            if (button==layout.gadgets.end() || !Mouse(viewport,{button->CenterXPx(),button->CenterYPx()})) return false;
        } else if (kind=="wheel") {
            QWheelEvent event(center,QPointF(viewport.mapToGlobal(center.toPoint())),{},QPoint(0,120),
                Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);
            QApplication::sendEvent(&viewport,&event);
            QApplication::processEvents();
        } else if (kind=="orbit" || kind=="pan" || kind=="box" || kind=="hover") {
            const auto modifiers=kind=="orbit"?Qt::ShiftModifier:Qt::NoModifier;
            const auto button=kind=="box"?Qt::LeftButton:kind=="hover"?Qt::NoButton:Qt::MiddleButton;
            const auto shift=[&](QEvent::Type type) {
                if (kind!="orbit") return;
                QKeyEvent event(type,Qt::Key_Shift,type==QEvent::KeyPress?Qt::ShiftModifier:Qt::NoModifier);
                QElapsedTimer timer;timer.start();
                QApplication::sendEvent(&viewport,&event);
                std::cout<<"replay orbit modifier ms="<<timer.nsecsElapsed()/1e6<<std::endl;
            };
            shift(QEvent::KeyPress);
            if (button!=Qt::NoButton) mouse(QEvent::MouseButtonPress,center,button,button,modifiers);
            QPointF end=center;
            for (int i=1;i<=count;++i) {
                end=center+QPointF(i*step["dx"].toDouble(3),i*step["dy"].toDouble(1));
                mouse(QEvent::MouseMove,end,Qt::NoButton,button,modifiers);
            }
            const bool interrupted=step["focusInterrupt"].toBool();
            if (interrupted) {
                auto* tree=w.EntityTree();
                if (!tree || !tree->isVisible()) return false;
                tree->setFocus();
                QApplication::processEvents();
                if (!tree->hasFocus()) return false;
                viewport.setFocus();
                QApplication::processEvents();
            } else if (button!=Qt::NoButton) {
                mouse(QEvent::MouseButtonRelease,end,button,Qt::NoButton,modifiers);
            }
            shift(QEvent::KeyRelease);
            const auto stopped=viewport.Mapping().matrix;
            if (kind!="box") hover(end+QPointF(1,1));
            if (interrupted && stopped!=viewport.Mapping().matrix) return false;
        } else return false;
        if (kind=="navigator" || kind=="wheel") hover(center);
        if (kind=="wheel" && viewport.VisibleWidthMm()==width) return false;
        if ((kind=="orbit" || kind=="navigator") &&
            geometry::Distance(view::ForwardOf(orientation),view::ForwardOf(viewport.Orientation()))<1e-9) return false;
        return revision==w.Session().GetDocument().Revision() &&
            (kind=="box" || selection==viewport.Selection().entityIds);
    }

    bool FileDialog(const QJsonObject& step)
    {
        const auto command=step["command"].toString();
        const bool exportConfirm=command=="export.confirm";
        const bool inspectionImage=command=="thicken.inspection_image";
        if (!exportConfirm && !inspectionImage && command!="file.open" && command!="file.save_as" && command!="file.save") return false;
        const bool cancel=step["cancel"].toBool();
        const auto stepDialog = step["stepDialog"].toString();
        if (!stepDialog.isEmpty() && (!exportConfirm ||
            (stepDialog != "reference" && stepDialog != "normal" && stepDialog != "blocked"))) return false;
        bool handled=false;
        bool opened=false;
        QTimer watch;
        watch.setInterval(5);
        QObject::connect(&watch,&QTimer::timeout,&w,[&] {
            auto* dialog=qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
            if (!dialog) return;
            opened=true;
            watch.stop();
            if (!stepDialog.isEmpty()) {
                const auto* name = dialog->findChild<QLineEdit*>("fileNameEdit");
                const bool reference = stepDialog == "reference";
                if (stepDialog == "blocked" || !name ||
                    dialog->windowTitle().contains(QStringLiteral("工作不可")) != reference ||
                    dialog->selectedNameFilter().contains(QStringLiteral("参考専用")) != reference ||
                    name->text().contains(QStringLiteral("参考専用_工作不可.step")) != reference) {
                    dialog->reject();
                    return;
                }
            }
            if (!cancel) {
                auto* name=dialog->findChild<QLineEdit*>("fileNameEdit");
                auto* buttons=dialog->findChild<QDialogButtonBox*>();
                auto* accept=buttons ? buttons->button(command=="file.open"
                    ? QDialogButtonBox::Open : QDialogButtonBox::Save) : nullptr;
                handled=name && accept && Text(*name,Path(step),false)
                    && Mouse(*accept,accept->rect().center()) && !dialog->isVisible();
                if (handled) return;
            }
            QKeyEvent escape(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);
            QApplication::sendEvent(dialog,&escape);
            if (cancel) handled=!dialog->isVisible();
        });
        watch.start();
        if (!exportConfirm && !inspectionImage) return MenuCommand(w,command) && handled;
        auto* button=w.findChild<QPushButton*>(inspectionImage ? "thickenSaveInspectionImage" : "outputConfirm");
        if (!button || !button->isVisible() || !Mouse(*button,button->rect().center())) return false;
        if (stepDialog == "blocked") {
            const auto* status = w.findChild<QLabel*>("outputStatus");
            return !opened && status && status->isVisible() && !button->isEnabled() &&
                status->text().contains(QStringLiteral("保存しません"));
        }
        return handled;
    }

    bool OutputOrbit(const QJsonObject& step)
    {
        auto* target=w.findChild<QWidget*>("outputPreview3d");
        if (!target || !target->isVisible()) return false;
        const QPointF start=target->rect().center();
        const QPointF finish=start+QPointF(step["dx"].toDouble(),step["dy"].toDouble());
        const auto send=[&](QEvent::Type type,QPointF point,Qt::MouseButton button,Qt::MouseButtons buttons){
            QMouseEvent event(type,point,QPointF(target->mapToGlobal(point.toPoint())),button,buttons,Qt::NoModifier);
            QApplication::sendEvent(target,&event);
        };
        const auto revision=w.Session().GetDocument().Revision();
        send(QEvent::MouseButtonPress,start,Qt::LeftButton,Qt::LeftButton);
        for (int i=1;i<=8;++i) {
            send(QEvent::MouseMove,start+(finish-start)*(i/8.),Qt::NoButton,Qt::LeftButton);
            QApplication::processEvents();
        }
        send(QEvent::MouseButtonRelease,finish,Qt::LeftButton,Qt::NoButton);
        return revision==w.Session().GetDocument().Revision();
    }

    bool Combo(const QJsonObject& step)
    {
        QComboBox* field=nullptr;
        if(step.contains("widget")||step.contains("fieldLabel"))field=dynamic_cast<QComboBox*>(Field(step));
        else for(auto* item:w.findChildren<QComboBox*>())
            if(item->isVisible()&&item->findText(step["text"].toString())>=0){field=item;break;}
        if(!field)return false;Reveal(*field);if(!field->isVisible()||!field->isEnabled())return false;
        const int wanted=step.contains("index")?step["index"].toInt(-1):field->findText(step["text"].toString());
        if(wanted<0||wanted>=field->count())return false;
        field->setFocus();
        const QPointer<QComboBox> alive(field);
        for(int guard=0;alive&&field->currentIndex()!=wanted&&guard<=field->count();++guard)
            if(!Key(*field,field->currentIndex()<wanted?"Down":"Up"))return false;
        // Let the real keyboard preview settle before inspecting the panel.
        // Do not select by index or trigger the modeling command from the test.
        if (alive) {
            QPointer<QTimer> delay = field->findChild<QTimer*>("extrudeTargetDelay");
            if (delay && delay->isActive()) {
                QEventLoop wait;
                QObject::connect(delay, &QTimer::timeout, &wait, &QEventLoop::quit);
                QTimer::singleShot(2000, &wait, &QEventLoop::quit);
                wait.exec(QEventLoop::ExcludeUserInputEvents);
                if (!delay || delay->isActive()) return false;
            }
        }
        QApplication::processEvents();return alive&&field->currentIndex()==wanted;
    }

    bool Click(const QJsonObject& step)
    {
        auto* field=Field(step);
        auto* parent=step.contains("within")?w.findChild<QWidget*>(step["within"].toString()):static_cast<QWidget*>(&w);
        if(!field&&parent&&step.contains("text"))for(auto* b:parent->findChildren<QAbstractButton*>())
            if(b->isVisible()&&b->text()==step["text"].toString()){field=b;break;}
        if(!field)return false;
        Reveal(*field);
        if(step.contains("dialogText")){
            const auto value=step["dialogText"].toString();
            QTimer::singleShot(0,&w,[value]{
                if(auto* dialog=QApplication::activeModalWidget())
                    if(auto* input=dialog->findChild<QLineEdit*>())Text(*input,value);
            });
        }
        return Mouse(*field,field->rect().center());
    }

    bool TreeRow(const QJsonObject& step)
    {
        auto* tree=dynamic_cast<QTreeWidget*>(Field(step));
        const int column=step["column"].toInt(0);
        if(!tree||column<0||column>=tree->columnCount())return false;
        const auto find=[&]() -> QTreeWidgetItem* {
            for(int i=0;i<tree->topLevelItemCount();++i)
                if(tree->topLevelItem(i)->text(0)==step["text"].toString())return tree->topLevelItem(i);
            return nullptr;
        };
        auto* row=find();if(!row||!(row->flags()&Qt::ItemIsEnabled))return false;
        Reveal(*tree);tree->scrollToItem(row);QApplication::processEvents();
        const QPoint at(tree->header()->sectionViewportPosition(column)+tree->header()->sectionSize(column)/2,
            tree->visualItemRect(row).center().y());
        if(!tree->viewport()->rect().contains(at)||tree->itemAt(at)!=row||!Mouse(*tree->viewport(),at))return false;
        if(!step.contains("value"))return true;
        // Enter can rebuild all rows and destroy the delegate editor. Never
        // send a subsequent key to that editor or read an obsolete item.
        if(step.contains("editKey")) {
            if(step["editKey"].toString()!="F2"||!Key(*tree,"F2"))return false;
        }else {
            QMouseEvent doubleClick(QEvent::MouseButtonDblClick,at,QPointF(tree->viewport()->mapToGlobal(at)),
                Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
            QMouseEvent release(QEvent::MouseButtonRelease,at,QPointF(tree->viewport()->mapToGlobal(at)),
                Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
            QApplication::sendEvent(tree->viewport(),&doubleClick);QApplication::sendEvent(tree->viewport(),&release);
        }
        QApplication::processEvents();
        auto* editor=tree->findChild<QLineEdit*>();
        if(!editor||!editor->isVisible()||!Text(*editor,step["value"].toString(),false))return false;
        if(!Key(*editor,"Return"))return false;
        const auto* refreshed=find();
        return refreshed&&refreshed->text(column)==step["value"].toString();
    }

    bool Act(const QJsonObject& step)
    {
        if(step["cancelCalculation"].toBool()) {
            auto action=step;action.remove("cancelCalculation");
            const auto revision=w.Session().GetDocument().Revision();
            const int minimum=std::clamp(step["minimumCalculationMs"].toInt(0),0,30000);
            bool attempted=false,clicked=false;qint64 pid=0;QString phase;
            QElapsedTimer live;QTimer timer;timer.setInterval(1);
            QObject::connect(&timer,&QTimer::timeout,&w,[&]{
                if(attempted)return;
                auto* dialog=w.findChild<QDialog*>("geometryJobDialog");
                if(!dialog||!dialog->isVisible())return;
                const auto process=dialog->property("calculationPid").toLongLong();if(process<=0)return;
                if(!live.isValid())live.start();
                if(live.elapsed()<minimum)return;
                auto* button=dialog->findChild<QPushButton*>("geometryJobCancel");
                if(!button||!button->isVisible()||!button->isEnabled())return;
                attempted=true;timer.stop();pid=process;phase=dialog->property("calculationPhase").toString();
                if(step.contains("calculationSnapshot"))
                    dialog->grab().save(QDir(root).filePath(step["calculationSnapshot"].toString()));
                clicked=Mouse(*button,button->rect().center());
            });
            timer.start();const bool acted=Act(action);timer.stop();
            const bool unchanged=w.Session().GetDocument().Revision()==revision;
            Note(QStringLiteral("replay visible calculation cancel: clicked=%1 pid=%2 live_ms=%3 phase=%4 unchanged=%5 active=%6")
                .arg(clicked).arg(pid).arg(live.isValid()?live.elapsed():-1).arg(phase)
                .arg(unchanged).arg(V2GeometryJob::Active()).toUtf8().constData());
            return acted&&clicked&&pid>0&&unchanged&&!V2GeometryJob::Active();
        }
        const auto op=step["op"].toString();
        if(op=="tool")return Tool(w,step);
        if(op=="select")return Select(step);
        if(op=="combo")return Combo(step);
        if(op=="click")return Click(step);
        if(op=="tree_row")return TreeRow(step);
        if(op=="visibility")return Visibility(step);
        if(op=="ray")return Ray(step);
        if(op=="point")return Point(step);
        if(op=="face")return Face(step);
        if(op=="viewport_gesture")return ViewportGesture(step);
        if(op=="output_orbit")return OutputOrbit(step);
        if(op=="file_dialog")return FileDialog(step);
        if(op=="instruction_position") {
            auto* sheet=dynamic_cast<V2InstructionSheetView*>(w.findChild<QWidget*>("instructionPaperCanvas"));
            if(!sheet || !sheet->isVisible() || !step["xMm"].isDouble() || !step["yMm"].isDouble()) return false;
            return Mouse(*sheet,sheet->ToScreen({step["xMm"].toDouble(),step["yMm"].toDouble()}));
        }
        if(op=="instruction_text") {
            auto* input=dynamic_cast<QPlainTextEdit*>(Field({{"widget","instructionText"}}));
            if(!input || !input->isVisible() || !input->isEnabled() || input->isReadOnly()) return false;
            input->setFocus();
            input->selectAll();
            QInputMethodEvent ime;
            ime.setCommitString(step["value"].toString());
            QApplication::sendEvent(input,&ime);
            return input->toPlainText()==step["value"].toString();
        }
        if(op=="viewport_click"){
            auto& view=w.Viewport();
            return Mouse(view,{view.width()*step["x"].toDouble(),view.height()*step["y"].toDouble()});
        }
        if(op=="navigator_home") {
            QApplication::processEvents();
            auto& viewport=w.Viewport();const auto revision=w.Session().GetDocument().Revision();
            const auto layout=viewport.ViewGadgets();
            for(std::size_t i=0;i<layout.gadgets.size();++i) {
                const auto& gadget=layout.gadgets[i];
                if(gadget.kind==view::ViewGadgetKind::Home) {
                    const QPointF at(gadget.CenterXPx(),gadget.CenterYPx());
                    const auto hit=viewport.ViewButtonAt(at);
                    return hit==i&&Mouse(viewport,at)
                        &&w.Session().GetDocument().Revision()==revision;
                }
            }
            return false;
        }
        if(op=="number")return Number(Field(step),step["value"].toDouble());
        if(op=="text"){
            auto* field=dynamic_cast<QLineEdit*>(Field(step));
            return field&&Text(*field,step["value"].toString(),step["commit"].toBool(true));
        }
        if(op=="tab"){
            auto* tabs=dynamic_cast<QTabWidget*>(Field(step));
            const int wanted=step["index"].toInt(-1);
            return tabs&&wanted>=0&&wanted<tabs->count()&&tabs->isVisible()
                &&Mouse(*tabs->tabBar(),tabs->tabBar()->tabRect(wanted).center())&&tabs->currentIndex()==wanted;
        }
        if(op=="check_row"){
            auto* list=dynamic_cast<QListWidget*>(Field(step));
            if(!list || !list->isVisible())return false;
            const int row=step["row"].toInt(-1);
            for(int i=0;i<list->count();++i)
                std::cout<<"UI option "<<i<<" "<<list->item(i)->text().toStdString()<<std::endl;
            if(row<0)return !list->count() ? !step["required"].toBool() : true;
            auto* item=list->item(row);
            if(!item || !(item->flags()&Qt::ItemIsUserCheckable))return false;
            const bool wanted=step["value"].toBool();
            if((item->checkState()==Qt::Checked)==wanted)return true;
            list->scrollToItem(item);QApplication::processEvents();
            const auto pos=list->visualItemRect(item);
            if(!Mouse(*list->viewport(),QPoint(pos.left()+7,pos.center().y())))return false;
            return list->item(row) && (list->item(row)->checkState()==Qt::Checked)==wanted;
        }
        if(op=="check"){
            auto* button=dynamic_cast<QAbstractButton*>(Field(step));
            if(!button||!button->isCheckable()||!button->isVisible())return false;
            const bool wanted=step["value"].toBool();
            const auto center = button->rect().center();
            const auto hit = dynamic_cast<QCheckBox*>(button) ? QPoint(7,center.y()) : center;
            if(button->isChecked()!=wanted&&!Mouse(*button,hit))return false;
            return button->isChecked()==wanted;
        }
        if(op=="key"){
            auto& target=step["tree"].toBool() && w.EntityTree()
                ? static_cast<QWidget&>(*w.EntityTree()) : static_cast<QWidget&>(w.Viewport());
            target.setFocus();
            return Key(target,step["key"].toString());
        }
        if(op=="remember"){
            const auto snapshot=w.Session().GetDocument().Snapshot();
            if(step["group"].toBool()){
                if(snapshot.groups.empty())return false;
                aliases[step["as"].toString()]=QString::fromStdString(snapshot.groups.back().id.ToString());return true;
            }
            const auto kind=step["kind"].toInt(-1);
            int offset=step["offset"].toInt();
            for(auto it=snapshot.entities.rbegin();it!=snapshot.entities.rend();++it)
                if(kind<0||int(it->kind)==kind){
                    if(offset-->0)continue;
                    if(step["new"].toBool()&&std::find(markedEntities.begin(),markedEntities.end(),it->id)!=markedEntities.end())return false;
                    aliases[step["as"].toString()]=QString::fromStdString(it->id.ToString());return true;
                }
            return false;
        }
        if(op=="mark"){
            markedEntities.clear();
            for(const auto& e:w.Session().GetDocument().Snapshot().entities)markedEntities.push_back(e.id);
            return true;
        }
        if(op=="snapshot"){
            QDir().mkpath(QFileInfo(Path(step)).absolutePath());QApplication::processEvents();
            auto* target=step.contains("widget")?Field(step):static_cast<QWidget*>(&w);
            return target&&target->grab().save(Path(step));
        }
        if(op=="fit"){
            w.Viewport().SetViewDirection(ViewDirection::Isometric);w.Viewport().FitToDocument();
            QApplication::processEvents();return true;
        }
        if(op=="save"){
            const auto output=Path(step);
            if(QFileInfo(output).absoluteFilePath()==QFileInfo(w.DocumentPath()).absoluteFilePath())return false;
            QDir().mkpath(QFileInfo(output).absolutePath());w.SetPathChooser([output](bool){return output;});
            w.RunCommand("file.save_as");w.SetPathChooser([](bool){return QString();});
            return w.DocumentPath()==output&&QFileInfo::exists(output);
        }
        if(op=="count")return CountOfKind(w,static_cast<domain::EntityKind>(step["kind"].toInt()))==step["value"].toInt();
        if(op=="inspect")return Inspect(Path(step));
        if(op=="tree_rows")return TreeRows(Path(step));
        if(op=="dome_sections") {
            const auto sections=InspectDomeSections(w,step["ids"].toArray(),
                step["sections"].toArray(),step["offsets"].toArray(),step["wires"].toArray());
            return !sections.isEmpty()&&Write(Path(step),sections);
        }
        if(op=="mesh_points") {
            QJsonArray shapes;
            for(const auto& shape:w.Viewport().ShapeViews()) {
                QJsonArray coordinates;
                for(const auto& triangle:shape.mesh.triangles)for(const auto& point:triangle.points)
                    for(double value:{point.x,point.y,point.z})coordinates.append(value);
                shapes.append(QJsonObject{{"id",QString::fromStdString(shape.entityId.ToString())},{"coordinates",coordinates}});
            }
            return Write(Path(step),{{"shapes",shapes}});
        }
        return false;
    }

    bool TreeRows(const QString& path)
    {
        auto* tree=w.EntityTree();
        if(!tree)return false;
        QJsonArray rows;
        for(QTreeWidgetItemIterator it(tree);const auto* row=*it;++it) {
            QJsonArray columns;
            for(int column=0;column<tree->columnCount();++column)columns.append(row->text(column));
            rows.append(QJsonObject{{"key",V2EntityTree::KeyOf(row)},
                {"parent",V2EntityTree::KeyOf(row->parent())},{"columns",columns},
                {"check",int(row->checkState(0))},{"flags",int(row->flags())},
                {"expanded",row->isExpanded()},{"selected",row->isSelected()},{"hidden",row->isHidden()}});
        }
        return Write(path,{{"rows",rows}});
    }

    bool Inspect(const QString& path)
    {
        QJsonArray shapes;
        for(const auto& view:w.Viewport().ShapeViews()) {
            QCryptographicHash hash(QCryptographicHash::Sha256);
            for(const auto& triangle:view.mesh.triangles)for(const auto& point:triangle.points)
                for(double value:{point.x,point.y,point.z})hash.addData(QByteArray::number(value,'g',17)+',');
            shapes.append(QJsonObject{{"id",QString::fromStdString(view.entityId.ToString())},
                {"surface",view.surface},{"triangles",int(view.mesh.triangles.size())},
                {"meshSha256",QString::fromLatin1(hash.result().toHex())}});
        }
        QJsonArray entities;
        for(const auto& e:w.Session().GetDocument().Snapshot().entities)
            entities.append(QJsonObject{{"id",QString::fromStdString(e.id.ToString())},{"name",QString::fromStdString(e.displayName)},
                {"kind",int(e.kind)},{"visibility",int(e.visibility)}});
        QJsonArray fields;
        for(auto* widget:w.findChildren<QWidget*>())if(widget->isVisible()&&!widget->objectName().isEmpty()){
            QJsonObject row{{"widget",widget->objectName()},{"type",widget->metaObject()->className()},{"enabled",widget->isEnabled()}};
            if(auto* line=dynamic_cast<QLineEdit*>(widget))row["value"]=line->text();
            if(auto* label=dynamic_cast<QLabel*>(widget))row["text"]=label->text();
            if(auto* log=dynamic_cast<QPlainTextEdit*>(widget))row["text"]=log->toPlainText();
            if(auto* log=dynamic_cast<QTextEdit*>(widget))row["text"]=log->toPlainText();
            if(auto* box=dynamic_cast<QComboBox*>(widget)){
                QJsonArray options;for(int i=0;i<box->count();++i)options.append(box->itemText(i));
                row["options"]=options;row["index"]=box->currentIndex();
            }
            if(auto* button=dynamic_cast<QAbstractButton*>(widget))row["text"]=button->text();
            fields.append(row);
        }
        QJsonArray groups;
        for(const auto& group:w.Session().GetDocument().Snapshot().groups)
            groups.append(QJsonObject{{"id",QString::fromStdString(group.id.ToString())},{"name",QString::fromStdString(group.displayName)}});
        QJsonArray selection;
        for (const auto& id : w.Viewport().Selection().entityIds)
            selection.append(QString::fromStdString(id.ToString()));
        return Write(path,{{"entities",entities},{"shapes",shapes},{"groups",groups},{"fields",fields},{"notices",DisplayedNotices(w)},
            {"revision",double(w.Session().GetDocument().Revision())},{"selection",selection},
            {"inputRuntime",InputRuntime()},
            {"aliases",aliases},{"status",w.StatusText()}});
    }

    bool Run(const QJsonObject& phase)
    {
        if(phase["name"].toString().isEmpty()||!phase["steps"].isArray()||phase["steps"].toArray().isEmpty())return false;
        // RunOneCase installs automatic answers for older isolated tests. A
        // human-operation replay must use the product's real settings instead.
        w.SetPathChooser({});w.SetExtrudeChooser({});w.SetWorkPlaneChooser({});
        w.SetAssemblyChooser({});w.SetGuideChoiceChooser({});
        // Exercise the real Qt file chooser. The optional event replay cannot
        // send its widget events into a Windows-native file picker.
        const bool nativeDialogsDisabled=QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs,true);
        const auto restoreDialogs=qScopeGuard([&]{QApplication::setAttribute(Qt::AA_DontUseNativeDialogs,nativeDialogsDisabled);});
        const auto width=std::clamp(phase["width"].toInt(1600),540,2600);
        const auto height=std::clamp(phase["height"].toInt(1000),420,1800);
        w.resize(width,height);QApplication::processEvents();
        const auto input=phase["input"].toString();
        if(!input.isEmpty()&&!w.OpenDocumentFile(QFileInfo(input).isAbsolute()?input:QDir(root).absoluteFilePath(input))){
            Inspect(QDir(root).filePath("replay-failure.json"));
            w.grab().save(QDir(root).filePath("replay-failure.png"));return false;
        }
        for(const auto& value:phase["steps"].toArray()){
            QElapsedTimer elapsed;elapsed.start();
            const auto step=value.toObject();const auto before=InputRuntime();const bool ok=Act(step);
            trace.append(QJsonObject{{"step",index},{"input",step},{"ok",ok},{"status",w.StatusText()},
                {"inputRuntimeBefore",before},{"inputRuntimeAfter",InputRuntime()},
                {"elapsed_ms",elapsed.nsecsElapsed()/1000000.0}});
            Write(QDir(root).filePath("replay-trace.json"),{{"steps",trace},{"aliases",aliases}});
            if(!ok){Inspect(QDir(root).filePath("replay-failure.json"));w.grab().save(QDir(root).filePath("replay-failure.png"));
                std::cerr<<"UI replay failed at "<<index<<" "<<QJsonDocument(step).toJson(QJsonDocument::Compact).constData()<<std::endl;return false;}
            ++index;
        }
        return Write(QDir(root).filePath("aliases.json"),aliases);
    }
};

bool Smoke(V2MainWindow& w)
{
    Replay replay{w,QString(),{}, {},0};
    const QJsonObject tool{{"op","tool"},{"command","draw.line"}};
    if(!replay.Act(tool)||!replay.Act({{"op","tab"},{"widget","drawingInputModes"},{"index",1}}))return false;
    if(!replay.Act({{"op","combo"},{"widget","drawingCoordinateKind"},{"index",0}}))return false;
    // Consecutive edits must leave Qt's committed value equal to the text and
    // must not run the tool's Enter action while configuring its fields.
    for(double value:{.025,-.125,1.0})
        if(!replay.Act({{"op","number"},{"widget","drawingCoordinateP1_0"},{"value",value}})
            ||CountOfKind(w,domain::EntityKind::Wire)!=0)return false;
    for(const auto& field:std::vector<std::pair<QString,double>>{{"drawingCoordinateP1_0",1},{"drawingCoordinateP1_1",2},
        {"drawingCoordinateP2_0",5},{"drawingCoordinateP2_1",7}})
        if(!replay.Act({{"op","number"},{"widget",field.first},{"value",field.second}}))return false;
    if(!replay.Act({{"op","click"},{"widget","drawingCreateCoordinates"}})||CountOfKind(w,domain::EntityKind::Wire)!=1)return false;
    const QString longName(160,QChar('W'));
    if(!replay.Act({{"op","remember"},{"kind",2},{"as","longLabel"}})
        ||!replay.Act({{"op","select"},{"id","$longLabel"},{"rename",longName}})
        ||!replay.Act({{"op","select"},{"id","$longLabel"}}))return false;
    if(!replay.Act(tool))return false;
    w.resize(1600,1000);QApplication::processEvents();
    for(const auto& field:std::vector<std::pair<QString,double>>{{"drawingCoordinateP1_0",-40},{"drawingCoordinateP1_1",30},
        {"drawingCoordinateP2_0",-10},{"drawingCoordinateP2_1",40}})
        if(!replay.Act({{"op","number"},{"widget",field.first},{"value",field.second}}))return false;
    if(!replay.Act({{"op","click"},{"widget","drawingCreateCoordinates"}})
        ||!Explain("second coordinate line created",CountOfKind(w,domain::EntityKind::Wire)==2)
        ||!replay.Act({{"op","remember"},{"kind",2},{"as","secondLine"}})
        ||!replay.Act({{"op","click"},{"within","modeBar"},{"text",QStringLiteral("選択")}})
        ||!replay.Act({{"op","fit"}})
        ||!replay.Act({{"op","point"},{"id","$longLabel"},{"parameter",.5}})
        ||!replay.Act({{"op","point"},{"id","$secondLine"},{"parameter",.5},{"add",true}}))return false;
    Note(QStringLiteral("replay Ctrl-click: %1 entities, %2 ordered elements")
        .arg(w.Viewport().Selection().entityIds.size()).arg(w.Viewport().Selection().ordered.size()).toUtf8().constData());
    if(w.Viewport().Selection().entityIds.size()!=2){
        replay.Inspect("replay-smoke-selection.json");w.grab().save("replay-smoke-selection.png");
        Note(QJsonDocument(replay.aliases).toJson(QJsonDocument::Compact).constData());
    }
    if(!Explain("replay Ctrl-click adds a second visible wire",w.Viewport().Selection().entityIds.size()==2))return false;
    if(replay.Act({{"op","point"},{"id","$secondLine"},{"native_edge",-1},{"parameter",.5}})
        ||replay.Act({{"op","point"},{"id","$secondLine"},{"parameter",1.5}}))return false;
    // Unknown operations and hidden UI must fail; they cannot silently become API calls.
    if(replay.Act({{"op","create_shape"}})||replay.Act({{"op","click"},{"widget","does-not-exist"}})
        ||replay.Act({{"op","number"},{"widget","drawingCoordinateP3_0"},{"value",4}}))return false;
    if(!Explain("cancellation cannot pass without a live visible calculation",!replay.Act(
        {{"op","count"},{"kind",2},{"value",2},{"cancelCalculation",true}})))return false;
    // Give another owned window focus through the real window API. Hide/show
    // can receive queued native activation; a distinct window makes the
    // inactive-main-window precondition explicit before dispatching keys.
    QWidget other;other.setWindowTitle(QStringLiteral("入力試験"));other.resize(160,80);other.show();
    const auto deactivate=[&] {
        const bool ready=ActivateForInput(other)&&QApplication::activeWindow()==&other&&!w.isActiveWindow();
        Note(QJsonDocument(replay.InputRuntime()).toJson(QJsonDocument::Compact).constData());
        return ready;
    };
    if(!Explain("replay fixture focuses another owned window",deactivate())
        ||!replay.Act({{"op","key"},{"key","Ctrl+Z"}})
        ||!Explain("real Ctrl+Z removes the last wire after window reactivation",
            CountOfKind(w,domain::EntityKind::Wire)==1))return false;
    if(!deactivate()||!replay.Act({{"op","key"},{"key","Ctrl+Y"}})
        ||!Explain("real Ctrl+Y restores the same wire after window reactivation",
            CountOfKind(w,domain::EntityKind::Wire)==2))return false;
    return replay.Act({{"op","navigator_home"}})&&replay.Act({{"op","mark"}})
        &&!replay.Act({{"op","remember"},{"kind",2},{"as","not-created"},{"new",true}});
}

bool PreciseDrawingCoordinates(V2MainWindow& w)
{
    Replay replay{w,QString(),{},{},0};
    constexpr geometry::Vector3 center{-1.123456789,8.765432109,0};
    constexpr double radius=1.234567891;
    if(!replay.Act({{"op","tool"},{"command","draw.line"}})
        ||!replay.Act({{"op","tab"},{"widget","drawingInputModes"},{"index",1}})
        ||!replay.Act({{"op","combo"},{"widget","drawingCoordinateKind"},{"index",2}})
        ||!replay.Act({{"op","number"},{"widget","drawingCoordinateP1_0"},{"value",center.x}})
        ||!replay.Act({{"op","number"},{"widget","drawingCoordinateP1_1"},{"value",center.y}})
        ||!replay.Act({{"op","number"},{"widget","drawingCoordinateRadius"},{"value",radius}})
        ||CountOfKind(w,domain::EntityKind::Wire)!=0
        ||!replay.Act({{"op","click"},{"widget","drawingCreateCoordinates"}}))return false;
    const auto& curves=w.Session().Scene().curves;
    if(!Explain("coordinate input creates one analytic wire",curves.size()==1))return false;
    const auto& segment=curves.front().segment;
    const auto first=segment.Evaluate(0.0);
    const auto opposite=segment.Evaluate(0.5);
    return Explain("the stored circle keeps the entered center and radius",
        geometry::Distance((first+opposite)*0.5,center)<1e-9
        &&std::abs(geometry::Distance(first,opposite)*0.5-radius)<1e-9);
}

bool PreciseWorkPlaneCoordinates(V2MainWindow& w)
{
    w.SetWorkPlaneChooser({});
    Replay replay{w,QString(),{},{},0};
    const geometry::Vector3 normal{0.587654321,-0.812345679,0.123456789};
    const double originZ=4.432109876;
    const auto originalCount=CountOfKind(w,domain::EntityKind::WorkPlane);
    const auto number=[&](const char* widget,double value) {
        return replay.Act({{"op","number"},{"widget",QString::fromLatin1(widget)},{"value",value}});
    };
    if(!replay.Act({{"op","tool"},{"command","workplane.create"}})
        ||!replay.Act({{"op","combo"},{"widget","workPlaneMethod"},{"index",1}})
        ||!number("workPlaneOrigin_2",originZ)
        ||!number("workPlaneNormal_0",normal.x)
        ||!number("workPlaneNormal_1",normal.y)
        ||!number("workPlaneNormal_2",normal.z)
        ||CountOfKind(w,domain::EntityKind::WorkPlane)!=originalCount
        ||!replay.Act({{"op","click"},{"widget","panelConfirm"}}))return false;
    const auto* entity=w.Session().GetDocument().FindEntity(w.ActiveWorkPlaneId());
    const auto* feature=entity?w.Session().GetDocument().FindFeature(entity->createdBy):nullptr;
    const auto* plane=feature?std::get_if<domain::CreateWorkPlaneDefinition>(&feature->definition):nullptr;
    return Explain("the stored tilted workplane keeps the entered origin and direction",
        plane&&std::abs(plane->origin.z-originZ)<1e-9
        &&geometry::Distance(plane->normal,geometry::Normalized(normal))<1e-9);
}

bool PendingContourStatus(V2MainWindow& w)
{
    w.RunCommand("file.new");
    w.resize(1600,1000);
    QApplication::processEvents();
    Replay replay{w,QString(),{},{},0};
    const QPointF corners[]={{1,1},{6,1},{6,5},{1,5},{1,1}};
    const auto number=[&](const char* widget,double value) {
        return replay.Act({{"op","number"},{"widget",QString::fromLatin1(widget)},{"value",value}});
    };
    for(int i=0;i<4;++i) {
        if(!replay.Act({{"op","tool"},{"command","draw.line"}})
            ||!replay.Act({{"op","tab"},{"widget","drawingInputModes"},{"index",1}})
            ||!replay.Act({{"op","combo"},{"widget","drawingCoordinateKind"},{"index",0}})
            ||!number("drawingCoordinateP1_0",corners[i].x())
            ||!number("drawingCoordinateP1_1",corners[i].y())
            ||!number("drawingCoordinateP2_0",corners[i+1].x())
            ||!number("drawingCoordinateP2_1",corners[i+1].y())
            ||!replay.Act({{"op","click"},{"widget","drawingCreateCoordinates"}})
            ||!replay.Act({{"op","remember"},{"kind",2},{"as",QString::number(i)}}))return false;
    }
    const auto select=[&](const char* id) {
        return replay.Act({{"op","select"},{"id",QString::fromLatin1(id)},{"minimumSelection",0}});
    };
    const auto revision=w.Session().GetDocument().Revision();
    if(!replay.Act({{"op","tool"},{"command","selection.activate"}})
        ||!replay.Act({{"op","fit"}})
        ||!replay.Act({{"op","tool"},{"command","view.align_workplane"}})
        ||!replay.Act({{"op","tool"},{"command","surface.from_lines"}}))return false;
    const auto original=DisplayedNotices(w);
    const auto viewportHeight=w.Viewport().height();
    if(!select("$0")||!select("$1")
        ||!Explain("two edges do not yet form a closed contour",!w.LoopFacesTool().Plan())
        ||!Explain("selecting both edges leaves the diagnostic history alone",DisplayedNotices(w)==original)
        ||!Explain("selecting both edges preserves the viewport height",w.Viewport().height()==viewportHeight)
        ||!Explain("the tool reports the incomplete contour",w.StatusText().contains(QStringLiteral("閉じた輪"))))return false;
    if(!replay.Act({{"op","key"},{"key","Return"}}))return false;
    const auto confirmedDiagnostic=DisplayedNotices(w);
    if(!Explain("an attempted confirmation still reports the incomplete loop and creates nothing",
        confirmedDiagnostic.size()==original.size()+1
        &&confirmedDiagnostic.last().toString().startsWith(QStringLiteral("UI-R011 "))
        &&w.Session().GetDocument().Revision()==revision))return false;
    if(!replay.Act({{"op","point"},{"id","$2"},{"parameter",.5}})||!select("$3")
        ||!Explain("completing the loop through both selection routes adds no transient notices",
            w.LoopFacesTool().Plan()&&w.LoopFacesTool().Plan()->faces.size()==1
            &&DisplayedNotices(w)==confirmedDiagnostic))return false;
    return replay.Act({{"op","key"},{"key","Return"}})
        &&CountOfKind(w,domain::EntityKind::GuideSurface)==1;
}

bool NestedMenuInput(V2MainWindow& w)
{
    w.RunCommand("file.new");
    const auto wire=DrawRectangleAtByHand(w,.3,.3,.6,.6);if(wire.IsNil())return false;
    Replay replay{w,QDir::currentPath(),{},{},0};
    if(!replay.Act({{"op","click"},{"within","modeBar"},{"text",QStringLiteral("選択")}})
        ||!replay.Act({{"op","select"},{"id",QString::fromStdString(wire.ToString())}})
        ||!replay.Act({{"op","key"},{"key","Ctrl+G"}})
        ||w.Session().GetDocument().Snapshot().groups.size()!=1
        ||!replay.Act({{"op","remember"},{"group",true},{"as","nestedMenuGroup"}})
        ||!replay.Act({{"op","select"},{"id","$nestedMenuGroup"},{"group",true}})
        ||!Explain("real Edit/Group submenu dissolves selected group",
            MenuCommand(w,"group.dissolve")
            &&w.Session().GetDocument().Snapshot().groups.empty()))return false;
    if(!Explain("submenu action keeps its wire and is one undo step",
        CountOfKind(w,domain::EntityKind::Wire)==1
        &&replay.Act({{"op","key"},{"key","Ctrl+Z"}})
        &&w.Session().GetDocument().Snapshot().groups.size()==1
        &&replay.Act({{"op","key"},{"key","Ctrl+Y"}})
        &&w.Session().GetDocument().Snapshot().groups.empty()
        &&CountOfKind(w,domain::EntityKind::Wire)==1))return false;
    QMenu hidden(&w);
    return Explain("closed popup never receives a synthetic menu click",
        !Mouse(hidden,QPointF(0,0)));
}

bool RealSettings(V2MainWindow& w)
{
    // Each isolated case has its own working directory. Keep event traces and
    // failure captures there so a failed step remains inspectable.
    const auto artifactRoot=QDir::current().filePath("real-settings");
    if(!QDir().mkpath(artifactRoot))return false;
    w.RunCommand("file.new");const int planes=CountOfKind(w,domain::EntityKind::WorkPlane);
    Replay plane{w,artifactRoot+"/plane",{},{},0};
    if(!QDir().mkpath(plane.root))return false;
    const QJsonArray planeSteps{
        QJsonObject{{"op","tool"},{"command","workplane.create"}},
        QJsonObject{{"op","count"},{"kind",1},{"value",planes}},
        QJsonObject{{"op","combo"},{"widget","workPlaneMethod"},{"text",QStringLiteral("平面から離す")}},
        QJsonObject{{"op","combo"},{"widget","workPlaneReference"},{"text","top_XY"}},
        QJsonObject{{"op","number"},{"widget","workPlaneDistance"},{"value",17.5}},
        QJsonObject{{"op","count"},{"kind",1},{"value",planes}},
        QJsonObject{{"op","click"},{"widget","panelConfirm"},{"text",QStringLiteral("平面を作る")}},
        QJsonObject{{"op","count"},{"kind",1},{"value",planes+1}},
        QJsonObject{{"op","click"},{"within","modeBar"},{"text",QStringLiteral("選択")}}};
    if(!Explain("opening workplane settings does not auto-confirm a test answer",
        plane.Run({{"name","real workplane settings"},{"steps",planeSteps}})))return false;
    const auto wire=DrawRectangleAtByHand(w,.3,.3,.6,.6);if(wire.IsNil())return false;
    Replay extrude{w,artifactRoot+"/extrude",{},{},0};
    if(!QDir().mkpath(extrude.root))return false;
    const QJsonArray extrudeSteps{
        QJsonObject{{"op","select"},{"id",QString::fromStdString(wire.ToString())}},
        QJsonObject{{"op","tool"},{"command","part.extrude"}},
        QJsonObject{{"op","count"},{"kind",4},{"value",0}},
        QJsonObject{{"op","number"},{"widget","extrudeDistance"},{"value",3}},
        QJsonObject{{"op","combo"},{"widget","extrudeDirection"},{"text",QStringLiteral("Z方向")}},
        QJsonObject{{"op","count"},{"kind",4},{"value",0}},
        QJsonObject{{"op","key"},{"key","Return"}},
        QJsonObject{{"op","count"},{"kind",4},{"value",1}}};
    if(!Explain("extrusion is created only after visible settings and confirmation",
        extrude.Run({{"name","real extrusion settings"},{"steps",extrudeSteps}})))return false;
    const auto& shapes=w.Viewport().ShapeViews();
    if(!Explain("entered plane offset and extrusion distance determine the actual shape",
        shapes.size()==1&&shapes.front().mesh.closed
        &&std::abs(shapes.front().mesh.minimum.z-17.5)<1e-6
        &&std::abs(shapes.front().mesh.maximum.z-20.5)<1e-6))return false;
    // Re-extrude the same visible profile as a second independent part, then
    // exercise the actual Cancel button while the Boolean child process lives.
    const QJsonArray secondSteps{
        QJsonObject{{"op","select"},{"id",QString::fromStdString(wire.ToString())}},
        QJsonObject{{"op","tool"},{"command","part.extrude"}},
        QJsonObject{{"op","number"},{"widget","extrudeDistance"},{"value",3}},
        QJsonObject{{"op","key"},{"key","Return"}},
        QJsonObject{{"op","count"},{"kind",4},{"value",2}}};
    if(!extrude.Run({{"name","second ordinary extrusion"},{"steps",secondSteps}}))return false;
    std::vector<EntityId> parts;for(const auto& e:w.Session().GetDocument().Snapshot().entities)
        if(e.kind==domain::EntityKind::Part)parts.push_back(e.id);
    if(parts.size()!=2)return false;
    const QJsonArray cancelSteps{
        QJsonObject{{"op","select"},{"id",QString::fromStdString(parts[0].ToString())}},
        QJsonObject{{"op","select"},{"id",QString::fromStdString(parts[1].ToString())},{"add",true}},
        QJsonObject{{"op","tool"},{"command","part.boolean_add"},{"cancelCalculation",true}},
        QJsonObject{{"op","count"},{"kind",4},{"value",2}}};
    return Explain("replay clicks a real running job's Cancel without changing parts",
        extrude.Run({{"name","cancel live Boolean"},{"steps",cancelSteps}}));
}

bool PointNormalSettings(V2MainWindow& w)
{
    w.RunCommand("file.new");
    const auto root=QDir::current().filePath("real-point-normal-settings");
    if(!QDir().mkpath(root))return false;
    Replay replay{w,root,{},{},0};
    const int planes=CountOfKind(w,domain::EntityKind::WorkPlane);
    const auto revision=w.Session().GetDocument().Revision();
    if(!replay.Run({{"name","invalid normal through actual field"},{"steps",QJsonArray{
        QJsonObject{{"op","tool"},{"command","workplane.create"}},
        QJsonObject{{"op","combo"},{"widget","workPlaneMethod"},{"index",1}},
        QJsonObject{{"op","number"},{"widget","workPlaneNormal_2"},{"value",0}}}}}))return false;
    // A disabled confirm or a diagnostic on confirm both refuse invalid input.
    (void)replay.Act({{"op","click"},{"widget","panelConfirm"}});
    if(!Explain("zero normal cannot create a plane or change the document",
        w.Session().GetDocument().Revision()==revision
        &&CountOfKind(w,domain::EntityKind::WorkPlane)==planes))return false;
    QJsonArray valid;
    for(const auto& row:std::array<std::pair<const char*,std::array<double,3>>,3>{{
        {"workPlaneOrigin_",{2,-27,4}}, {"workPlaneNormal_",{0,-1,0}}, {"workPlaneUAxis_",{1,0,0}}}})
        for(int i=0;i<3;++i)valid.append(QJsonObject{{"op","number"},
            {"widget",QString::fromLatin1(row.first)+QString::number(i)},{"value",row.second[i]}});
    valid.append(QJsonObject{{"op","click"},{"widget","panelConfirm"}});
    valid.append(QJsonObject{{"op","tool"},{"command","view.align_workplane"}});
    if(!replay.Run({{"name","create and align entered point normal plane"},{"steps",valid}}))return false;
    const auto id=w.ActiveWorkPlaneId();
    const auto correct=[&] {
        const auto* entity=w.Session().GetDocument().FindEntity(id);
        const auto* feature=entity?w.Session().GetDocument().FindFeature(entity->createdBy):nullptr;
        const auto* plane=feature?std::get_if<domain::CreateWorkPlaneDefinition>(&feature->definition):nullptr;
        const auto p=w.Viewport().Mapping().Project({2,-27,4});
        const auto x=w.Viewport().Mapping().Project({3,-27,4});
        const auto z=w.Viewport().Mapping().Project({2,-27,5});
        return plane && (plane->origin-geometry::Vector3{2,-27,4}).Length()<1e-9
            && (plane->normal-geometry::Vector3{0,-1,0}).Length()<1e-9
            && (plane->uDirection-geometry::Vector3{1,0,0}).Length()<1e-9
            && p&&x&&z && x->x>p->x && z->y<p->y
            && std::abs(x->y-p->y)<1e-6 && std::abs(z->x-p->x)<1e-6;
    };
    if(!Explain("entered plane values and upright screen axes agree",correct()))return false;
    if(!replay.Run({{"name","save real numeric plane"},{"steps",QJsonArray{
        QJsonObject{{"op","save"},{"path","point-normal.kcd2"}}}}}))return false;
    w.RunCommand("file.new");
    const bool reopened=replay.Run({{"name","reopen and align saved plane"},{"input","point-normal.kcd2"},
        {"steps",QJsonArray{QJsonObject{{"op","select"},{"id",QString::fromStdString(id.ToString())}},
            QJsonObject{{"op","tool"},{"command","view.align_selection"}}}}});
    return Explain("saved plane preserves entered geometry and visible alignment",reopened&&correct());
}

bool FoldOwnerFocus(V2MainWindow& w)
{
    if(!MakeCurvedGuideSurface(w))return false;
    w.RunCommand("fabrication.create");w.RunCommand("fabrication.create");
    const auto models=app::SelectAllOfKind(w.Session().GetDocument().Snapshot(),domain::EntityKind::FabricationModel);
    if(models.entityIds.size()!=1||w.Viewport().FoldPreviewRailCount()<2)return false;
    const auto model=models.entityIds.front();
    const std::array<geometry::Vector3,4> corners{{{250,0,30},{260,0,30},{260,10,30},{250,10,30}}};
    std::vector<geometry::CurveSegment> curves;
    for(std::size_t i=0;i<corners.size();++i){
        const auto line=geometry::CurveSegment::MakeLine(corners[i],corners[(i+1)%corners.size()]);
        if(!line.HasValue())return false;curves.push_back(line.Value());
    }
    const auto made=w.Session().AddWire(curves,false,"separate focus target");
    if(!made.committed||made.createdEntityIds.size()!=1)return false;
    if(!w.SaveAndReopen(QStringLiteral("fold-owner-fixture.kcd2")))return false;
    const auto target=QString::fromStdString(made.createdEntityIds.front().ToString());
    const auto owner=QString::fromStdString(model.ToString());
    const auto root=QDir::current().filePath("fold-owner");if(!QDir().mkpath(root))return false;
    Replay replay{w,root,{},{},0};
    const QJsonArray startSteps{
        QJsonObject{{"op","click"},{"within","modeBar"},{"text",QStringLiteral("選択")}},
        QJsonObject{{"op","select"},{"id",owner}},
        QJsonObject{{"op","fit"}},QJsonObject{{"op","select"},{"id",target}},
        QJsonObject{{"op","tool"},{"command","view.fit_selection"}}};
    if(!replay.Run({{"name","focus an unrelated object"},{"steps",startSteps}}))return false;
    if(!Explain("selection zoom excludes unrelated manufacturing models",w.Viewport().VisibleWidthMm()<40))return false;
    if(!replay.Act({{"op","fit"}}))return false;
    std::optional<QPointF> bandPoint;
    for(int y=100;y<w.Viewport().height()&&!bandPoint;y+=16)
        for(int x=8;x<w.Viewport().width()&&!bandPoint;x+=16)
            if(!w.Viewport().FoldBandsAt(QPointF(x,y)).empty())bandPoint=QPointF(x,y);
    if(!Explain("visible manufacturing pose is pickable",bandPoint.has_value()))return false;
    if(!replay.Act({{"op","visibility"},{"id",owner},{"value",false}})
        ||!Explain("hidden manufacturing pose cannot intercept picking",w.Viewport().FoldBandsAt(*bandPoint).empty())
        ||!replay.Act({{"op","visibility"},{"id",owner},{"value",true}})
        ||!Explain("showing the model restores picking",!w.Viewport().FoldBandsAt(*bandPoint).empty())
        ||!replay.Act({{"op","select"},{"id",target}})
        ||!replay.Act({{"op","tool"},{"command","view.isolate"}})
        ||!Explain("isolating another object hides manufacturing picking",w.Viewport().FoldBandsAt(*bandPoint).empty())
        ||!replay.Act({{"op","tool"},{"command","view.restore_isolation"}})
        ||!Explain("leaving isolation restores manufacturing picking",!w.Viewport().FoldBandsAt(*bandPoint).empty())
        ||!replay.Act({{"op","select"},{"id",owner}})
        ||!replay.Act({{"op","tool"},{"command","view.fit_selection"}})
        ||!Explain("the manufacturing model itself fits its current pose",w.Viewport().VisibleWidthMm()>40&&w.Viewport().VisibleWidthMm()<200))return false;
    w.RunCommand("group.create");
    const auto& groups=w.Session().GetDocument().Snapshot().groups;
    if(groups.empty())return false;
    const auto parent=QString::fromStdString(groups.back().id.ToString());
    if(!replay.Act({{"op","fit"}}))return false;
    bandPoint.reset();
    for(int y=100;y<w.Viewport().height()&&!bandPoint;y+=16)
        for(int x=8;x<w.Viewport().width()&&!bandPoint;x+=16)
            if(!w.Viewport().FoldBandsAt(QPointF(x,y)).empty())bandPoint=QPointF(x,y);
    if(!bandPoint||!replay.Act({{"op","visibility"},{"id",parent},{"group",true},{"value",false}})
        ||!Explain("a hidden parent hides its manufacturing pose",w.Viewport().FoldBandsAt(*bandPoint).empty())
        ||!replay.Act({{"op","visibility"},{"id",parent},{"group",true},{"value",true}})
        ||!Explain("showing the parent restores manufacturing picking",!w.Viewport().FoldBandsAt(*bandPoint).empty()))return false;
    for(const int percent:{0,50,100}){
        if(!replay.Act({{"op","select"},{"id",owner}}))return false;
        w.RunCommand("fabrication.set_assembly");
        if(!replay.Act({{"op","click"},{"within","bendWidget"},{"text",QString::number(percent)}})
            ||!replay.Act({{"op","click"},{"text",QStringLiteral("曲げを適用")}})
            ||!replay.Act({{"op","tool"},{"command","view.fit_selection"}})
            ||!Explain("each bend state focuses on its owner",w.Viewport().VisibleWidthMm()>40&&w.Viewport().VisibleWidthMm()<200)
            ||!replay.Act({{"op","select"},{"id",target}})
            ||!replay.Act({{"op","tool"},{"command","view.fit_selection"}})
            ||!Explain("each bend state excludes unrelated rails",w.Viewport().VisibleWidthMm()<40))return false;
    }
    if(!w.SaveAndReopen(QStringLiteral("fold-owner.kcd2")))return false;
    return replay.Act({{"op","select"},{"id",target}})
        &&replay.Act({{"op","tool"},{"command","view.fit_selection"}})
        &&Explain("reloaded selection zoom excludes the other model",w.Viewport().VisibleWidthMm()<40);
}

bool ParameterKeyboardEditing(V2MainWindow& w)
{
    w.RunCommand("file.new");if(!DrawRectangleByHand(w))return false;
    base::EntityId wire;std::string originalName;
    for(const auto& entity:w.Session().GetDocument().Snapshot().entities)if(entity.kind==domain::EntityKind::Wire){wire=entity.id;originalName=entity.displayName;break;}
    if(wire.IsNil())return false;
    Replay replay{w,QString(),{}, {},0};
    if(!replay.Act({{"op","select"},{"id",QString::fromStdString(wire.ToString())}})
        ||!replay.Act({{"op","tool"},{"command","view.number_settings"}}))return false;
    const QJsonObject row{{"op","tree_row"},{"widget","parameterValues"},{"text",QStringLiteral("縮尺の分母(1/◯)")},{"column",1}};
    if(!replay.Act(row))return false;
    auto* table=w.findChild<QTreeWidget*>("parameterValues");if(!table)return false;
    QKeyEvent shortcut(QEvent::ShortcutOverride,Qt::Key_F2,Qt::NoModifier);shortcut.setAccepted(false);
    QApplication::sendEvent(table,&shortcut);
    if(!Explain("parameter table owns F2 instead of the entity rename shortcut",shortcut.isAccepted()))return false;
    auto f2=row;f2["editKey"]="F2";f2["value"]="80";
    if(!replay.Act(f2))return false;
    const auto* entity=w.Session().GetDocument().FindEntity(wire);
    if(!Explain("F2 changes the parameter without renaming the selected wire",entity&&entity->displayName==originalName
        &&app::ParameterValueOf(w.ParameterDock().Values(),app::ParameterId::ScaleDenominator)==80))return false;
    auto doubleClick=row;doubleClick["value"]="87";
    if(!replay.Act(doubleClick))return false;
    if(!replay.Act({{"op","select"},{"id",QString::fromStdString(wire.ToString())},{"rename","ordinary rename"}}))return false;
    entity=w.Session().GetDocument().FindEntity(wire);
    return Explain("double click parameter editing and ordinary entity F2 rename remain available",entity&&entity->displayName=="ordinary rename"
        &&app::ParameterValueOf(w.ParameterDock().Values(),app::ParameterId::ScaleDenominator)==87);
}

constexpr std::size_t kMaximumPhases=128;
std::array<QJsonObject,kMaximumPhases> phases;
std::array<std::string,kMaximumPhases> names;
QString replayRoot;
template<std::size_t I> bool Phase(V2MainWindow& w)
{
    Replay replay{w,replayRoot,Read(QDir(replayRoot).filePath("aliases.json")),{},0};return replay.Run(phases[I]);
}
template<std::size_t... I> constexpr auto Runners(std::index_sequence<I...>)
{
    return std::array<bool(*)(V2MainWindow&),sizeof...(I)>{&Phase<I>...};
}
}

std::vector<SelfTestCase> UiReplayCases()
{
    std::vector<SelfTestCase> cases{{"HP-REPLAY visible coordinate entry and rejected hidden operations",Smoke},
        {"HP-REPLAY precise direct drawing coordinates and radius",PreciseDrawingCoordinates},
        {"HP-REPLAY precise numerical tilted workplane",PreciseWorkPlaneCoordinates},
        {"HP-REPLAY incomplete contour selection keeps the viewport and diagnostic history",PendingContourStatus},
        {"HP-REPLAY nested menu input preserves contents and history",NestedMenuInput},
        {"HP-REPLAY real workplane and extrusion settings require confirmation",RealSettings},
        {"HP-REPLAY point normal workplane through visible numeric fields",PointNormalSettings},
        {"HP-REPLAY manufacturing ownership controls visibility picking and focus",FoldOwnerFocus},
        {"HP-REPLAY parameter F2 edits values and preserves entity names",ParameterKeyboardEditing}};
    const auto script=qEnvironmentVariable("KACHACAD_UI_REPLAY");if(script.isEmpty())return cases;
    const auto document=Read(script);replayRoot=QFileInfo(script).absolutePath();
    if(!document["phases"].isArray()||document["phases"].toArray().isEmpty()){
        cases.push_back({"UI-REPLAY missing or empty phases",[](V2MainWindow&){return false;}});return cases;
    }
    constexpr auto runners=Runners(std::make_index_sequence<kMaximumPhases>{});
    std::size_t index=0;
    for(const auto& value:document["phases"].toArray()){
        if(index==kMaximumPhases){cases.push_back({"UI-REPLAY too many phases",[](V2MainWindow&){return false;}});break;}
        phases[index]=value.toObject();
        names[index]=QString("UI-REPLAY-%1 %2").arg(index,2,10,QChar('0')).arg(phases[index]["name"].toString()).toStdString();
        cases.push_back({names[index].c_str(),runners[index]});++index;
    }
    if(index==0)cases.push_back({"UI-REPLAY invalid script",[](V2MainWindow&){return false;}});
    return cases;
}
}
