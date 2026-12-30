#include "V2ToolSelection.h"
#include "V2NumericSpinBox.h"
#include "V2RoleInput.h"
#include "V2DimensionTool.h"
#include "V2MainWindow.h"
#include "V2Viewport.h"
#include "V2PanelFrame.h"
#include "V2OperationPanelHost.h"
#include "kachakacha/document/Commands.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QCloseEvent>
#include <QEvent>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QWidget>
#include <QSignalBlocker>
using namespace kachakacha::v2;
void V2DimensionTool::BuildUi()
{
    auto* layout=new QVBoxLayout(this);
    layout->addWidget(MakePanelSectionTitle(this,QStringLiteral("寸法の対象")));
    saved_=new QComboBox(this);saved_->setObjectName(QStringLiteral("savedDimension"));layout->addWidget(saved_);
    automatic_=new QCheckBox(QStringLiteral("図形から自動判定（D）"),this);
    automatic_->setObjectName(QStringLiteral("dimensionAutomatic"));
    automatic_->setChecked(true);layout->addWidget(automatic_);
    connect(automatic_,&QCheckBox::toggled,this,[this](bool on){ToggleAutomatic(on);});
    kind_=new QComboBox(this);kind_->setObjectName(QStringLiteral("dimensionKind"));
    kind_->addItems({QStringLiteral("直線の長さ"),QStringLiteral("水平（作業面U）"),QStringLiteral("垂直（作業面V）"),
        QStringLiteral("半径 R"),QStringLiteral("直径 Ø"),QStringLiteral("2直線の角度"),QStringLiteral("2点間（端点を選択）"),QStringLiteral("2点間の水平（U）"),QStringLiteral("2点間の垂直（V）"),
        QStringLiteral("選択間の距離を変更"),QStringLiteral("2線分の角度を変更"),QStringLiteral("3点の角度を変更")});
    layout->addWidget(kind_);
    auto* root=layout;
    BuildEditPanel(root);
    normalPanel_=new QWidget(this);root->addWidget(normalPanel_);
    layout=new QVBoxLayout(normalPanel_);layout->setContentsMargins(0,0,0,0);
    auto button=[&](const QString& text,auto action){auto* b=new QPushButton(text,this);layout->addWidget(b);connect(b,&QPushButton::clicked,this,action);};
    BuildInputRoles(layout);
    button(QStringLiteral("左ペインの選択を取り込む"),[this]{automatic_->setChecked(false);TakeSelection();});
    button(QStringLiteral("対象を選び直す"),[this]{
        if(automatic_->isChecked()){Reset();return;}
        dimension_.segments.clear();dimension_.targets.clear();dimension_.anchors.clear();placing_=false;
        window_.viewport_->SetDimensionPreview({});status_->setText(QStringLiteral("新しい対象を選んでください。確定するまで保存済みの寸法は変わりません。"));
    });
    layout->addWidget(MakePanelSectionTitle(this,QStringLiteral("寸法値")));
    driving_=new QCheckBox(QStringLiteral("寸法値で形状を変更する（外すと参照寸法）"),this);
    driving_->setObjectName(QStringLiteral("dimensionDriving"));driving_->setChecked(true);layout->addWidget(driving_);
    value_=new V2NumericSpinBox(this);value_->setObjectName(QStringLiteral("dimensionValue"));value_->setDecimals(6);
    value_->setRange(0.000001,1000000);value_->setKeyboardTracking(false);value_->setValue(10);layout->addWidget(value_);
    name_=new QLineEdit(this);name_->setPlaceholderText(QStringLiteral("寸法の名前（任意）"));layout->addWidget(name_);
    button(QStringLiteral("3Dビューで配置位置を指定"),[this]{placing_=true;RefreshPreview();});
    button(QStringLiteral("選択した保存寸法を削除"),[this]{
        if(dimension_.id.IsNil()){status_->setText(QStringLiteral("削除する保存済み寸法を一覧か3Dの文字から選んでください。"));return;}
        const auto result=window_.session_->GetDocument().Run(document::RemoveReferenceDimensionCommand(dimension_.id));
        if(result.committed){window_.AdoptCurrentDocument();Reset();RefreshList();}
    });
    status_=new QLabel(this);status_->setWordWrap(true);layout->addWidget(status_);layout->addStretch();
    auto* cancel=new QPushButton(QStringLiteral("取消 Esc"),this);
    auto* confirm=new QPushButton(QStringLiteral("確定 Enter"),this);MarkCancelConfirm(cancel,confirm);
    layout=root;
    auto* footer=new QHBoxLayout;footer->addWidget(cancel);footer->addWidget(confirm);layout->addLayout(footer);
    connect(cancel,&QPushButton::clicked,this,[this]{Reset();});
    connect(confirm,&QPushButton::clicked,this,[this]{if(field_)ApplyInput();else Commit();});
    connect(kind_,&QComboBox::currentIndexChanged,this,[this]{
        if(loading_)return;
        CloseInput();automatic_->setChecked(false);
        SwitchPage();
        if(Direct()){Reset();ImportEdit();return;}
        if(dimension_.id.IsNil()){Reset();return;}
        UpdateKind();
        const auto current=document::EvaluateDimension(window_.session_->GetDocument().Snapshot(),dimension_);
        if(current.HasValue()) {
            const QSignalBlocker block(value_);
            value_->setValue(current.Value().value*(dimension_.unit=="rad" ? 180/3.141592653589793 : 1));
            placing_=true;RefreshPreview();
        }else{
            dimension_.segments.clear();dimension_.targets.clear();dimension_.anchors.clear();placing_=false;
            window_.viewport_->SetDimensionPreview({});status_->setText(QString::fromStdString(current.FirstSummaryJa()));
        }
    });
    connect(kind_,&QComboBox::activated,this,[this]{automatic_->setChecked(false);});
    connect(driving_,&QCheckBox::toggled,this,[this](bool on){CloseInput();value_->setEnabled(on);RefreshPreview();});
    connect(value_,&QDoubleSpinBox::valueChanged,this,[this]{RefreshPreview();});
    connect(saved_,&QComboBox::currentIndexChanged,this,[this](int index){
        if(index<=0){Reset();return;}
        if(const auto id=base::DimensionId::Parse(saved_->currentData().toString().toStdString())) {
            automatic_->setChecked(false);Load(*id);
        }
    });
}
bool V2DimensionTool::eventFilter(QObject* object,QEvent* event)
{
    if(!isVisible()||V2ToolSelection::Active(*window_.viewport_))return false;
    if(event->type()==QEvent::KeyPress) {
        auto* widget=qobject_cast<QWidget*>(object);if(!widget||widget->window()!=window())return false;
        const auto key=static_cast<QKeyEvent*>(event)->key();
        if(key==Qt::Key_Escape){
            if(automatic_->isChecked()&&picked_.empty()&&!field_&&!placing_&&dimension_.segments.empty())
                window_.operationHost_->SetShelves({});
            else Reset();
            window_.viewport_->setFocus();window_.RefreshStatusLine();return true;
        }
        if(field_ && (key==Qt::Key_Return||key==Qt::Key_Enter)){ApplyInput();return true;}
        if(key==Qt::Key_Return||key==Qt::Key_Enter){(Direct()?requested_:value_)->interpretText();Commit();return true;}
    }
    if(object!=window_.viewport_)return false;
    if(event->type()==QEvent::ContextMenu && automatic_->isChecked())return true;
    if(event->type()!=QEvent::MouseButtonPress && event->type()!=QEvent::MouseMove && event->type()!=QEvent::MouseButtonDblClick)return false;
    auto* mouse=static_cast<QMouseEvent*>(event);
    if(mouse->modifiers()&Qt::ControlModifier)return false;
    if(automatic_->isChecked() && mouse->button()==Qt::RightButton && event->type()==QEvent::MouseButtonPress){
        Reset();window_.operationHost_->SetShelves({});window_.viewport_->setFocus();window_.RefreshStatusLine();return true;
    }
    if(event->type()!=QEvent::MouseMove && mouse->button()!=Qt::LeftButton)return false;
    if(event->type()==QEvent::MouseButtonDblClick) {
        if(const auto id=window_.viewport_->DimensionAt(mouse->position())){EditLabel(*id,mouse->position());return true;}
        return false;
    }
    if(event->type()==QEvent::MouseButtonPress
        && window_.viewport_->PressViewNavigator(mouse->position(),view::AxisArrowModifier::None)!=V2Viewport::ViewPress::None)return true;
    if(field_)return event->type()==QEvent::MouseButtonPress;
    if(automatic_->isChecked()){
        const bool handled=CanvasEvent(mouse);
        if(event->type()==QEvent::MouseButtonPress)window_.RefreshStatusLine();
        return handled;
    }
    if(Direct()) {
        if(event->type()!=QEvent::MouseButtonPress)return false;
        window_.viewport_->RefreshPickCycleAt(mouse->position());
        const auto hit=window_.viewport_->CurrentCandidate();
        if(hit) {
            app::SelectionRef ref;
            ref.entityId=hit->entityId;ref.segmentId=hit->segmentId;ref.kind=hit->kind;
            ref.curveParameter=hit->curveParameter;
            if(kind_->currentIndex()!=10 && ref.segmentId) {
                double best=7.;
                for(const auto& c:window_.Session().Scene().curves)if(c.segmentId==*ref.segmentId && c.entityId==ref.entityId) {
                    for(double t:{0.,1.})if(auto p=window_.viewport_->Mapping().Project(c.segment.Evaluate(t))) {
                        const double d=geometry::ScreenDistance(*p,{mouse->position().x(),mouse->position().y()});
                        if(d<best){ref.kind=app::SelectionElementKind::Vertex;ref.curveParameter=t;best=d;}
                    }
                }
            }
            PickEdit(ref);
        }
        return true;
    }
    if(placing_ && !dimension_.anchors.empty()) {
        const auto map=window_.viewport_->Mapping();const auto ray=map.RayThrough({mouse->position().x(),mouse->position().y()});
        if(ray)dimension_.labelPosition=map.UnprojectOntoPlane({mouse->position().x(),mouse->position().y()},dimension_.anchors.front(),ray->direction);
        RefreshPreview();
        if(event->type()==QEvent::MouseButtonPress){value_->interpretText();Commit();return true;}
    } else if(event->type()==QEvent::MouseButtonPress) {
        if(const auto id=window_.viewport_->DimensionAt(mouse->position())){Load(*id);return true;}
        window_.viewport_->RefreshPickCycleAt(mouse->position());
        if(const auto picked=window_.viewport_->CurrentCandidate()) {
            app::SelectionRef ref;ref.entityId=picked->entityId;ref.segmentId=picked->segmentId;
            ref.curveParameter=picked->curveParameter;AddTarget(ref);
        }
        return true;
    }
    return false;
}
void V2DimensionTool::closeEvent(QCloseEvent* event)
{
    CloseInput();
    window_.viewport_->SetDimensionPreview({});QWidget::closeEvent(event);
}

void V2DimensionTool::BuildInputRoles(QVBoxLayout* layout)
{
    for(int i=0;i<2;++i) {
        auto* role=new V2RoleInput(this,QStringLiteral("対象 %1").arg(i==0?QStringLiteral("A"):QStringLiteral("B")));
        inputRoles_[i]=role;layout->addWidget(role);
        role->arm->setObjectName(QStringLiteral("dimensionPickRole%1").arg(i));
        role->clear->setObjectName(QStringLiteral("dimensionClearRole%1").arg(i));
        connect(role->arm,&QPushButton::clicked,this,[this,i]{
            automatic_->setChecked(false);
            activeInput_=i;placing_=false;RefreshInputRoles();
            status_->setText(QStringLiteral("対象%1の線・端点を選んでください。他の入力は保持します。").arg(i==0?QStringLiteral("A"):QStringLiteral("B")));
        });
        connect(role->clear,&QPushButton::clicked,this,[this,i]{
            automatic_->setChecked(false);
            if(i<static_cast<int>(dimension_.segments.size()))dimension_.segments[i]={};
            dimension_.targets.clear();for(const auto& ref:dimension_.segments)dimension_.targets.push_back(ref.entityId);
            dimension_.anchors.clear();activeInput_=i;placing_=false;
            window_.viewport_->SetDimensionPreview({});RefreshInputRoles();
        });
    }
}
void V2DimensionTool::RefreshInputRoles()
{
    for(int i=0;i<2;++i) {
        auto* role=inputRoles_[i];if(!role)continue;
        role->setVisible(i==0||kind_->currentIndex()>=5);role->arm->setChecked(activeInput_==i);
        QStringList names;
        if(i<static_cast<int>(dimension_.segments.size())) {
            const auto& ref=dimension_.segments[i];
            if(const auto* e=window_.Session().GetDocument().FindEntity(ref.entityId))
                names.push_back(QString::fromStdString(e->displayName));
        }
        role->SetItems(names);role->value->setText(names.empty()?QStringLiteral("未選択"):names.front());
    }
}
