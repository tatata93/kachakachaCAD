#include "V2DimensionTool.h"
#include "V2MainWindow.h"
#include "V2Viewport.h"
#include "V2NumericSpinBox.h"
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QString>
#include <QVBoxLayout>
#include <QWidget>
#include <algorithm>
#include <cmath>

using namespace kachakacha::v2;
namespace {
QString Coordinates(const geometry::Vector3& p)
{
    return QStringLiteral("(%1, %2, %3)").arg(p.x,0,'g',5).arg(p.y,0,'g',5).arg(p.z,0,'g',5);
}
}
bool V2DimensionTool::Direct() const {return kind_->currentIndex()>=9;}
void V2DimensionTool::SwitchPage()
{
    normalPanel_->setVisible(!Direct());
    editPanel_->setVisible(Direct());
    saved_->setVisible(!Direct());
}
void V2DimensionTool::BuildEditPanel(QVBoxLayout* root)
{
    editPanel_=new QWidget(this);root->addWidget(editPanel_);
    auto* layout=new QVBoxLayout(editPanel_);layout->setContentsMargins(0,0,0,0);
    auto* help=new QLabel(QStringLiteral("3Dまたは左一覧から順に選択。線分の欄で始点・終点を選べます。"),editPanel_);
    help->setWordWrap(true);layout->addWidget(help);
    for(int i=0;i<3;++i) {
        auto* row=new QHBoxLayout;layout->addLayout(row);
        pick_[i]=new QPushButton(editPanel_);pick_[i]->setCheckable(true);
        pick_[i]->setObjectName(QStringLiteral("editPick%1").arg(i));
        element_[i]=new QComboBox(editPanel_);element_[i]->setMinimumWidth(80);
        element_[i]->setObjectName(QStringLiteral("editElement%1").arg(i));
        element_[i]->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        row->addWidget(pick_[i]);row->addWidget(element_[i],1);
        connect(pick_[i],&QPushButton::clicked,this,[this,i]{
            next_=i;for(int n=0;n<3;++n)pick_[n]->setChecked(i==n);
        });
        connect(element_[i],&QComboBox::currentIndexChanged,this,[this]{ShowEdit(true);});
    }
    auto* row=new QHBoxLayout;layout->addLayout(row);
    auto* import=new QPushButton(QStringLiteral("選択順で取り込む"),editPanel_);row->addWidget(import);
    connect(import,&QPushButton::clicked,this,[this]{ClearEdit();ImportEdit();});
    auto* clear=new QPushButton(QStringLiteral("選び直す"),editPanel_);row->addWidget(clear);
    connect(clear,&QPushButton::clicked,this,[this]{if(automatic_->isChecked())Reset();else ClearEdit();});
    measured_=new QLabel(editPanel_);measured_->setObjectName(QStringLiteral("editCurrent"));
    measured_->setWordWrap(true);layout->addWidget(measured_);
    requested_=new V2NumericSpinBox(editPanel_);requested_->setDecimals(6);requested_->setKeyboardTracking(false);
    requested_->setObjectName(QStringLiteral("editValue"));layout->addWidget(requested_);
    pivot_=new QComboBox(editPanel_);pivot_->setObjectName(QStringLiteral("editPivot"));
    pivot_->addItems({QStringLiteral("支点　共有端点を優先、ほかは始点"),QStringLiteral("支点　共有端点を優先、ほかは終点")});
    layout->addWidget(pivot_);
    basis_=new QComboBox(editPanel_);basis_->setObjectName(QStringLiteral("editAxis"));
    basis_->addItems({QStringLiteral("向き　作業面から自動"),QStringLiteral("向き　X基準"),
        QStringLiteral("向き　Y基準"),QStringLiteral("向き　Z基準")});layout->addWidget(basis_);
    opposite_=new QCheckBox(editPanel_);opposite_->setObjectName(QStringLiteral("editOpposite"));layout->addWidget(opposite_);
    motion_=new QLabel(editPanel_);motion_->setWordWrap(true);motion_->setObjectName(QStringLiteral("editMotion"));layout->addWidget(motion_);
    layout->addStretch();
    connect(pivot_,&QComboBox::currentIndexChanged,this,[this]{ShowEdit(false);});
    connect(basis_,&QComboBox::currentIndexChanged,this,[this]{ShowEdit(false);});
    connect(opposite_,&QCheckBox::toggled,this,[this]{ShowEdit(false);});
    connect(requested_,&QDoubleSpinBox::valueChanged,this,[this]{ShowEdit(false);});
}

void V2DimensionTool::ClearEdit()
{
    editReady_=false;next_=0;
    const bool three=kind_->currentIndex()==11;
    for(int i=0;i<3;++i){
        const QSignalBlocker block(element_[i]);
        refs_[i]={};element_[i]->clear();element_[i]->addItem(QStringLiteral("未選択"));
        element_[i]->setVisible(i!=2 || three);pick_[i]->setVisible(i!=2 || three);
        pick_[i]->setChecked(i==0);
        pick_[i]->setText(i==0?QStringLiteral("基準"):i==1 && three?QStringLiteral("頂点"):QStringLiteral("移動"));
    }
    const bool distance=kind_->currentIndex()==9;
    const QSignalBlocker block(requested_);
    requested_->setRange(0.,distance?1000000.:180.);requested_->setSuffix(distance?QStringLiteral(" mm"):QStringLiteral(" °"));
    requested_->setValue(0);requested_->setEnabled(false);
    opposite_->setText(distance?QStringLiteral("反対側へ離す"):QStringLiteral("基準方向の反対側へ回す"));
    pivot_->setVisible(kind_->currentIndex()==10);
    opposite_->setChecked(false);pivot_->setCurrentIndex(0);basis_->setCurrentIndex(0);
    ShowEdit(false);
}

bool V2DimensionTool::PickEdit(app::SelectionRef ref)
{
    const auto* e=window_.Session().GetDocument().FindEntity(ref.entityId);
    if(!e || (e->kind!=domain::EntityKind::Point && e->kind!=domain::EntityKind::Wire)){
        motion_->setText(QStringLiteral("線分・端点・作図点を選んでください。"));return false;
    }
    const int count=kind_->currentIndex()==11?3:2;
    const int index=next_>=count?count-1:next_;
    auto* box=element_[index];const QSignalBlocker block(box);box->clear();
    const auto name=QString::fromStdString(e->displayName);
    int selected=-1,number=0;
    if(e->kind==domain::EntityKind::Point) {
        box->addItem(name);selected=0;
    } else {
        for(const auto& c:window_.Session().Scene().curves)if(c.entityId==ref.entityId){
            const auto label=name+QStringLiteral(" #%1 ").arg(++number);
            if(ref.segmentId && c.segmentId==*ref.segmentId) {
                selected=box->count();
                if(kind_->currentIndex()!=10 && ref.kind==app::SelectionElementKind::Vertex && ref.curveParameter)
                    selected+=*ref.curveParameter<.5?1:2;
            }
            box->addItem(label+QStringLiteral("線分"));box->addItem(label+QStringLiteral("始点"));box->addItem(label+QStringLiteral("終点"));
        }
        if(number==1 && selected<0)selected=0;
        if(selected<0)box->setPlaceholderText(QStringLiteral("辺と端点を選択"));
    }
    box->setCurrentIndex(selected);refs_[index]=ref;
    next_=0;while(next_<count && !refs_[next_].entityId.IsNil())++next_;
    for(int i=0;i<3;++i)pick_[i]->setChecked(i==next_);
    ShowEdit(true);return true;
}

void V2DimensionTool::ImportEdit()
{
    const auto& selected=window_.viewport_->Selection();
    auto refs=selected.ordered;
    if(refs.empty())for(auto id:selected.entityIds){app::SelectionRef r;r.entityId=id;refs.push_back(r);}
    if(refs.size()>(kind_->currentIndex()==11?3u:2u)){motion_->setText(QStringLiteral("選択が多すぎます。必要な対象だけ選んでください。"));return;}
    for(auto r:refs)PickEdit(r);
}

app::SelectionEdit V2DimensionTool::CurrentEdit() const
{
    app::SelectionEdit edit;
    edit.kind=kind_->currentIndex()==9?app::SelectionEditKind::Distance:
        kind_->currentIndex()==10?app::SelectionEditKind::LineAngle:app::SelectionEditKind::ThreePointAngle;
    edit.planeNormal=window_.viewport_->WorkPlane().normal;
    if(basis_->currentIndex()==1)edit.direction.x=1;
    if(basis_->currentIndex()==2)edit.direction.y=1;
    if(basis_->currentIndex()==3)edit.direction.z=1;
    edit.pivotEnd=pivot_->currentIndex()==1;edit.opposite=opposite_->isChecked();
    for(int i=0;i<(kind_->currentIndex()==11?3:2);++i) {
        auto ref=refs_[i];const int choice=element_[i]->currentIndex();
        if(ref.entityId.IsNil() || choice<0)break;
        int n=0;
        for(const auto& c:window_.Session().Scene().curves)if(c.entityId==ref.entityId && n++==choice/3){
            ref.segmentId=c.segmentId;
            ref.kind=choice%3==0 ? app::SelectionElementKind::Edge : app::SelectionElementKind::Vertex;
            ref.curveParameter=choice%3==2?1.:0.;break;
        }
        edit.refs.push_back(ref);
    }
    return edit;
}
void V2DimensionTool::ShowEdit(bool initialize)
{
    if(!Direct() || loading_)return;
    editReady_=false;window_.viewport_->SetDimensionPreview({});
    const auto edit=CurrentEdit();
    const auto& doc=window_.Session().GetDocument().Snapshot();
    const auto now=app::PlanSelectionEdit(doc,edit);
    requested_->setEnabled(now.HasValue());
    const bool distance=kind_->currentIndex()==9;
    const bool ambiguous=now.HasValue() && (distance?now.Value().current<=doc.settings.tolerance.modelLinearMm:
        std::abs(std::sin(now.Value().current*std::acos(-1.)/180.))<=1.e-10);
    basis_->setVisible(ambiguous || basis_->currentIndex()!=0);opposite_->setVisible(now.HasValue() && (!distance || ambiguous));
    if(!now.HasValue()) {
        measured_->setText(QStringLiteral("現在値　—"));motion_->setText(QString::fromStdString(now.FirstSummaryJa()));return;
    }
    const auto unit=requested_->suffix();
    measured_->setText(QStringLiteral("現在 %1%2　変更後").arg(now.Value().current,0,'g',9).arg(unit));
    if(initialize){const QSignalBlocker block(requested_);requested_->setValue(now.Value().current);}
    const auto after=app::PlanSelectionEdit(doc,edit,requested_->value());
    if(!after.HasValue()){motion_->setText(QString::fromStdString(after.FirstSummaryJa()));return;}
    const auto& p=after.Value();
    const auto label=QString::number(requested_->value(),'g',9)+unit;
    window_.viewport_->SetDimensionPreview(V2Viewport::KeptDimensionView{p.anchors,label,{},{},{}});
    motion_->setText((distance?QStringLiteral("移動量 %1 mm").arg(Coordinates(p.destination-p.last)):
        QStringLiteral("支点 %1 mm\n回転軸 %2\n移動先 %3 mm").arg(Coordinates(p.pivot),Coordinates(p.axis),Coordinates(p.destination)))
        +QStringLiteral("\n確定で形状を変更します。拘束は追加しません。"));
    editReady_=true;
}
bool V2DimensionTool::CommitEdit()
{
    if(!editReady_){ShowEdit(false);return false;}
    const auto result=window_.session_->GetDocument().Run(app::SetSelectionValue(CurrentEdit(),requested_->value()));
    if(!result.committed) {
        if(!result.diagnostics.empty())motion_->setText(QString::fromStdString(result.diagnostics.front().summaryJa));
        return false;
    }
    window_.AdoptCurrentDocument();window_.RebuildKernelShapes();RefreshList();Reset();
    window_.SetStatus(QStringLiteral("選択間の値を変更しました。"));return true;
}
