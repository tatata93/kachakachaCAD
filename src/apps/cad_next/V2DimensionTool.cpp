#include "V2ToolSelection.h"
#include "V2DimensionTool.h"
#include "V2MainWindow.h"
#include "V2Viewport.h"
#include "V2EntityTree.h"
#include "V2OperationPanelHost.h"
#include "kachakacha/document/Commands.h"
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QApplication>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QCheckBox>
#include <QLabel>
#include <QLineEdit>
#include <QSignalBlocker>
#include <QString>
#include <QWidget>
#include <algorithm>
using namespace kachakacha::v2;
V2DimensionTool* V2DimensionTool::Open(V2MainWindow& window)
{
    if(auto* existing=dynamic_cast<V2DimensionTool*>(window.operationHost_->TemporaryPage())){
        if(!existing->field_){existing->automatic_->setChecked(true);existing->Reset();}
        return existing;
    }
    const auto selection=window.viewport_->Selection();
    window.EndArmedTools();window.ClearPendingCommand();window.SelectTool(modeling::DrawingTool::Select);
    window.operationHost_->SetShelves({});window.viewport_->SetSelection(selection);
    auto* tool=new V2DimensionTool(window);
    window.operationHost_->ShowTemporaryPage(tool,QStringLiteral("寸法"));
    if(!selection.ordered.empty() && selection.ordered.size()<=2) {
        for(const auto& ref:selection.ordered)if(!tool->PickCanvas(ref))break;
    } else if(selection.ordered.empty() && selection.entityIds.size()<=2) {
        for(const auto id:selection.entityIds) {
            app::SelectionRef ref;ref.entityId=id;
            if(!tool->PickCanvas(ref))break;
        }
    }
    window.RefreshStatusLine();
    return tool;
}
V2DimensionTool::V2DimensionTool(V2MainWindow& window):QWidget(&window),window_(window),
    documentId_(window.Session().GetDocument().Snapshot().id)
{
    setObjectName(QStringLiteral("dimensionTool"));BuildUi();Reset();RefreshList();qApp->installEventFilter(this);
    connect(window_.EntityTree(),&QTreeWidget::itemClicked,this,[this](QTreeWidgetItem* item,int){
        if(!isVisible()||field_||!item||V2ToolSelection::Active(*window_.viewport_))return;
        if(!automatic_->isChecked()&&!Direct()&&activeInput_<0)return;
        const auto key=V2EntityTree::KeyOf(item);
        if(!key.startsWith("entity:"))return;
        const auto id=base::EntityId::Parse(key.mid(7).toStdString());if(!id)return;
        if(automatic_->isChecked()){app::SelectionRef ref;ref.entityId=*id;PickCanvas(ref);return;}
        if(Direct()){app::SelectionRef ref;ref.entityId=*id;PickEdit(ref);return;}
        if(kind_->currentIndex()>=6) {
            status_->setText(QStringLiteral("端点は3Dビューで指定してください。一覧の線全体から端点を推測しません。"));return;
        }
        const auto& curves=window_.Session().Scene().curves;
        if(std::count_if(curves.begin(),curves.end(),[&](const auto& c){return c.entityId==*id;})!=1) {
            status_->setText(QStringLiteral("複数の辺がある対象は3Dビューで必要な辺を選んでください。"));return;
        }
        for(const auto& c:curves)if(c.entityId==*id){app::SelectionRef ref;ref.entityId=*id;ref.segmentId=c.segmentId;AddTarget(ref);break;}
    });
}
void V2DimensionTool::Reset()
{
    CloseInput();picked_.clear();canProject_=false;
    if(automatic_->isChecked()) {
        const QSignalBlocker kindBlock(kind_), savedBlock(saved_), drivingBlock(driving_);
        kind_->setCurrentIndex(0);saved_->setCurrentIndex(0);
        driving_->setChecked(true);value_->setEnabled(true);name_->clear();
    }
    dimension_={};fresh_=true;placing_=false;activeInput_=-1;
    dimension_.dimensionU=window_.viewport_->WorkPlane().uAxis;
    dimension_.dimensionV=window_.viewport_->WorkPlane().vAxis;
    window_.viewport_->SetDimensionPreview({});
    SwitchPage();
    if(Direct()){ClearEdit();return;}
    UpdateKind();status_->setText(automatic_->isChecked()
        ?QStringLiteral("線・円・点を選び、空白をクリックして数値を入力。2本なら間隔か角度、2点なら距離です。")
        :QStringLiteral("作図線を選んでください。角度・2点間は2本選びます。"));
    if(isVisible())window_.RefreshStatusLine();
}
void V2DimensionTool::UpdateKind()
{
    static const char* kinds[]={"dim_length","dim_horizontal","dim_vertical","dim_radius","dim_diameter","dim_angle","dim_length","dim_horizontal","dim_vertical"};
    dimension_.kind=kinds[std::clamp(kind_->currentIndex(),0,8)];
    dimension_.unit=dimension_.kind=="dim_angle" ? "rad" : "mm";
    value_->setMaximum(dimension_.unit=="rad" ? 180.0 : 1000000.0);
    value_->setSuffix(dimension_.unit=="rad" ? QStringLiteral(" °") : QStringLiteral(" mm"));
    RefreshInputRoles();RefreshPreview();
}
bool V2DimensionTool::AddTarget(const app::SelectionRef& ref)
{
    if(Direct())return PickEdit(ref);
    if(!ref.segmentId){status_->setText(QStringLiteral("寸法を付ける作図線を選んでください。"));return false;}
    if(placing_ && activeInput_<0){dimension_.segments.clear();dimension_.targets.clear();placing_=false;}
    auto& refs=dimension_.segments;
    if(activeInput_<0 && std::any_of(refs.begin(),refs.end(),[&](const auto& r){return r.entityId==ref.entityId && r.segmentId==*ref.segmentId;}))return false;
    const double end=ref.curveParameter.value_or(0.0)<0.5 ? 0.0 : 1.0;
    if(activeInput_>=0) {
        if(refs.size()<=static_cast<std::size_t>(activeInput_))refs.resize(activeInput_+1);
        refs[activeInput_]={ref.entityId,*ref.segmentId,end,end};activeInput_=-1;
    } else refs.push_back({ref.entityId,*ref.segmentId,end,end});
    dimension_.targets.clear();for(const auto& item:refs)dimension_.targets.push_back(item.entityId);
    RefreshInputRoles();
    const int needed=(kind_->currentIndex()>=5) ? 2 : 1;
    if(static_cast<int>(refs.size())>needed){refs.erase(refs.begin());dimension_.targets.erase(dimension_.targets.begin());}
    if(static_cast<int>(refs.size())==needed) {
        const auto current=document::EvaluateDimension(window_.session_->GetDocument().Snapshot(),dimension_);
        if(!current.HasValue()){status_->setText(QString::fromStdString(current.FirstSummaryJa()));return false;}
        const QSignalBlocker blocker(value_);
        value_->setValue(current.Value().value*(dimension_.unit=="rad" ? 180/3.141592653589793 : 1));
        placing_=true;
    }
    RefreshPreview();return true;
}
void V2DimensionTool::TakeSelection()
{
    const auto selected=window_.viewport_->Selection();
    std::vector<app::SelectionRef> refs;
    const auto expand=[&](base::EntityId id){
        for(const auto& curve:window_.session_->Scene().curves)if(curve.entityId==id) {
            app::SelectionRef ref;ref.entityId=id;ref.segmentId=curve.segmentId;refs.push_back(ref);
        }
    };
    for(const auto& ref:selected.ordered) {if(ref.segmentId)refs.push_back(ref);else expand(ref.entityId);}
    if(selected.ordered.empty())for(const auto& id:selected.entityIds)expand(id);
    const std::size_t needed=kind_->currentIndex()>=5 ? 2 : 1;
    if(refs.size()>needed){status_->setText(QStringLiteral("この寸法には%1本を選んでください。選択が多いため取り込みませんでした。").arg(needed));return;}
    for(const auto& ref:refs)AddTarget(ref);
}

void V2DimensionTool::RefreshPreview()
{
    if(Direct()){ShowEdit(false);return;}
    if(loading_ || !status_)return;
    RefreshInputRoles();
    const auto current=document::EvaluateDimension(window_.session_->GetDocument().Snapshot(),dimension_);
    if(!current.HasValue()){window_.viewport_->SetDimensionPreview({});return;}
    dimension_.anchors=current.Value().anchors;
    const double shown=driving_->isChecked() ? value_->value() : current.Value().value*(dimension_.unit=="rad" ? 180/3.141592653589793 : 1);
    if(!driving_->isChecked()){const QSignalBlocker block(value_);value_->setValue(shown);}
    const QString prefix=dimension_.kind=="dim_radius" ? QStringLiteral("R ") : dimension_.kind=="dim_diameter" ? QStringLiteral("Ø ") : QString();
    const QString text=QStringLiteral("%1%2%3").arg((driving_->isChecked() ? QString() : QStringLiteral("参照 "))+prefix)
        .arg(shown,0,'f',3).arg(dimension_.unit=="rad" ? QStringLiteral("°") : QStringLiteral(" mm"));
    window_.viewport_->SetDimensionPreview(V2Viewport::KeptDimensionView{dimension_.anchors,text,dimension_.labelPosition,dimension_.id,
        dimension_.kind=="dim_horizontal" ? std::optional<geometry::Vector3>{dimension_.dimensionU}
        : dimension_.kind=="dim_vertical" ? std::optional<geometry::Vector3>{dimension_.dimensionV} : std::nullopt});
    status_->setText(automatic_->isChecked()
        ?QStringLiteral("空白に寸法を置き、数値を入力して Enter。Esc で今回の入力を取り消します。")
        :QStringLiteral("値と配置位置を指定し、Enterで確定。空白のクリックでも配置・確定できます。Escは今回の入力だけ取消。"));
}
bool V2DimensionTool::Commit()
{
    if(window_.session_->GetDocument().Snapshot().id!=documentId_){status_->setText(QStringLiteral("文書が変わりました。寸法ツールを開き直してください。"));return false;}
    if(Direct())return CommitEdit();
    dimension_.driving=driving_->isChecked();dimension_.label=name_->text().toStdString();
    dimension_.recordedValue=value_->value()*(dimension_.unit=="rad" ? 3.141592653589793/180 : 1);
    if(!dimension_.labelPosition && dimension_.anchors.size()>=2) {
        const auto middle=(dimension_.anchors.front()+dimension_.anchors.back())*0.5;
        const auto mapping=window_.viewport_->Mapping();
        if(const auto screen=mapping.Project(middle)) {
            const auto ray=mapping.RayThrough(*screen);
            const double offset=24+20*(window_.session_->GetDocument().Snapshot().referenceDimensions.size()%5);
            if(ray)dimension_.labelPosition=mapping.UnprojectOntoPlane({screen->x+8,screen->y-offset},middle,ray->direction);
        }
    }
    if(dimension_.id.IsNil())dimension_.id=window_.ids_->NextTyped<base::IdKind::Dimension>();
    const auto result=window_.session_->GetDocument().Run(document::SetDimensionCommand(dimension_));
    if(!result.committed) {
        QString error;for(const auto& d:result.diagnostics)error+=QString::fromStdString(d.summaryJa+" "+d.detailsJa)+QStringLiteral("\n");
        status_->setText(error);return false;
    }
    window_.AdoptCurrentDocument();window_.RebuildKernelShapes();
    Reset();RefreshList();window_.SetStatus(QStringLiteral("寸法を設定しました。続けて次の線を選べます。"));return true;
}
void V2DimensionTool::RefreshList()
{
    const QSignalBlocker block(saved_);saved_->clear();saved_->addItem(QStringLiteral("新しい寸法"));
    for(const auto& dim:window_.session_->GetDocument().Snapshot().referenceDimensions)if(!dim.segments.empty())
        saved_->addItem(dim.label.empty() ? QString::fromUtf8("寸法%1").arg(saved_->count()+1) : QString::fromStdString(dim.label),QString::fromStdString(dim.id.ToString()));
}
void V2DimensionTool::Load(base::DimensionId id)
{
    for(const auto& dim:window_.session_->GetDocument().Snapshot().referenceDimensions)if(dim.id==id && !dim.segments.empty()) {
        CloseInput();picked_.clear();canProject_=false;activeInput_=-1;
        loading_=true;dimension_=dim;fresh_=false;
        const int kind=dim.kind=="dim_horizontal" ? (dim.segments.size()==2 ? 7 : 1) : dim.kind=="dim_vertical" ? (dim.segments.size()==2 ? 8 : 2) : dim.kind=="dim_radius" ? 3
            : dim.kind=="dim_diameter" ? 4 : dim.kind=="dim_angle" ? 5 : dim.segments.size()==2 ? 6 : 0;
        kind_->setCurrentIndex(kind);driving_->setChecked(dim.driving);name_->setText(QString::fromStdString(dim.label));
        SwitchPage();UpdateKind();
        const auto evaluated=document::EvaluateDimension(window_.session_->GetDocument().Snapshot(),dim);
        value_->setValue((evaluated.HasValue() ? evaluated.Value().value : dim.recordedValue)*(dim.unit=="rad" ? 180/3.141592653589793 : 1));
        loading_=false;placing_=true;RefreshPreview();return;
    }
}
