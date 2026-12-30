#include "V2DimensionTool.h"
#include "V2MainWindow.h"
#include "V2NumericSpinBox.h"
#include "V2OperationPanelHost.h"
#include "V2ToolSelection.h"
#include "V2Viewport.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPointF>
#include <QPushButton>
#include <QString>
#include <QVBoxLayout>
#include <QWidget>
#include <algorithm>
#include <cmath>

using namespace kachakacha::v2;

QString V2DimensionTool::GuideText() const
{
    if(field_)return QStringLiteral("数値を入力して Enter で確定、Esc で取消");
    if(!automatic_->isChecked())return Direct()?motion_->text().section('\n',0,0):status_->text();
    if(Direct()?editReady_:placing_){
        if(picked_.size()==1 && canProject_)return QStringLiteral("空白に寸法を配置、または2本目を選択");
        return QStringLiteral("空白をクリックして寸法を配置");
    }
    if(!picked_.empty())return QStringLiteral("もう一方の端点・点・直線を選択");
    return QStringLiteral("図形を選択、または寸法値をダブルクリック　Esc で終了");
}

bool V2DimensionTool::EditAt(V2MainWindow& window,QMouseEvent* mouse)
{
    if(!window.viewport_ || !window.operationHost_ || !window.session_ || V2ToolSelection::Active(*window.viewport_)
        || window.operationHost_->HasTemporaryPage() || window.ToolWantsConfirmKeys()
        || window.Session().CurrentTool()!=modeling::DrawingTool::Select)return false;
    if(mouse->button()!=Qt::LeftButton || mouse->modifiers()!=Qt::NoModifier)return false;
    const auto id=window.viewport_->DimensionAt(mouse->position());
    if(!id)return false;
    const auto pos=mouse->position();
    Open(window)->EditLabel(*id,pos);
    return true;
}

void V2DimensionTool::EditLabel(base::DimensionId id,const QPointF& pos)
{
    Reset();
    Load(id);
    if(dimension_.id!=id || !dimension_.driving) {
        status_->setText(QStringLiteral("参照寸法です。形状を決める寸法を編集してください。"));
        placing_=false;
        return;
    }
    BeginInput(pos);
}

void V2DimensionTool::CloseInput()
{
    field_=nullptr;
    if(!editor_)return;
    editor_->hide();
    editor_->deleteLater();
    editor_=nullptr;
}

void V2DimensionTool::hideEvent(QHideEvent* event)
{
    CloseInput();
    QWidget::hideEvent(event);
}

void V2DimensionTool::BeginInput(const QPointF& pos)
{
    CloseInput();
    auto* view=window_.viewport_;
    auto* number=Direct()?requested_:value_;
    if(!Direct() && !driving_->isChecked()){Commit();return;}
    auto* frame=new QFrame(view);
    editor_=frame;
    frame->setObjectName(QStringLiteral("dimensionPopup"));
    frame->setFrameStyle(QFrame::StyledPanel | QFrame::Raised);
    frame->setAutoFillBackground(true);
    auto* panel=new QVBoxLayout(frame);
    panel->setContentsMargins(7,5,7,6);panel->setSpacing(4);
    QString captionText=kind_->currentText();
    if(kind_->currentIndex()==7 && picked_.size()==2 && !canProject_)
        captionText=QStringLiteral("直線に垂直な距離");
    auto* caption=new QLabel(captionText,frame);
    caption->setObjectName(QStringLiteral("dimensionCaption"));
    panel->addWidget(caption);
    auto* row=new QHBoxLayout;
    panel->addLayout(row);
    field_=new QLineEdit(number->cleanText(),frame);
    field_->setObjectName(QStringLiteral("dimensionInlineValue"));
    field_->setAccessibleName(QStringLiteral("寸法値"));
    field_->setMinimumWidth(100);
    row->addWidget(field_,1);
    row->addWidget(new QLabel(number->suffix().trimmed(),frame));
    auto button=[&](const QString& label,const QString& tip) {
        auto* b=new QPushButton(label,frame);
        b->setFixedWidth(std::max(26,b->sizeHint().height()+3));
        b->setToolTip(tip);b->setAccessibleName(tip);row->addWidget(b);return b;
    };
    connect(button(QStringLiteral("✓"),QStringLiteral("確定 Enter")),&QPushButton::clicked,this,[this]{ApplyInput();});
    connect(button(QStringLiteral("×"),QStringLiteral("取消 Esc")),&QPushButton::clicked,this,[this,view]{Reset();view->setFocus();});
    frame->adjustSize();
    const int x=std::clamp(qRound(pos.x())-20,0,std::max(0,view->width()-frame->width()));
    const int below=qRound(pos.y())+10;
    const int y=below+frame->height()<=view->height()?below:std::max(0,qRound(pos.y())-frame->height()-24);
    frame->move(x,y);frame->show();frame->raise();
    field_->setFocus(Qt::OtherFocusReason);field_->selectAll();
    window_.RefreshStatusLine();
}

void V2DimensionTool::ApplyInput()
{
    if(!editor_ || !field_)return;
    auto* number=Direct()?requested_:value_;
    auto text=NormalizeV2NumericText(field_->text());
    const auto unit=number->suffix().trimmed();
    if(!unit.isEmpty() && text.endsWith(unit))text.chop(unit.size());
    bool ok=false;
    const double input=text.trimmed().toDouble(&ok);
    if(ok && std::isfinite(input) && input>=number->minimum() && input<=number->maximum()) {
        number->setValue(input);
        if(Commit()){window_.viewport_->setFocus();return;}
    } else {
        const auto message=QStringLiteral("%1 ～ %2 %3 の数値を入力してください。")
            .arg(number->minimum()).arg(number->maximum()).arg(unit);
        (Direct()?motion_:status_)->setText(message);
    }
    if(!field_)return;
    auto* title=editor_->findChild<QLabel*>(QStringLiteral("dimensionCaption"));
    title->setText(QStringLiteral("確定できません。右欄を確認"));
    field_->setFocus();field_->selectAll();
}
