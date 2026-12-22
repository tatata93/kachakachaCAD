#include <QObject>
#include <QString>
#include <QStringList>
#include <QWidget>
#include "V2StockPanel.h"
#include "V2MainWindow.h"
#include "V2Viewport.h"
#include "kachakacha/document/Commands.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctSolidExport.h"
#include <QComboBox>
#include <QLabel>
#include <QPushButton>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QScopeGuard>
#include <QVariant>
#include <algorithm>

using namespace kachakacha::v2;
V2StockPanel::V2StockPanel(QWidget* parent,QComboBox* operation):QWidget(parent),mode_(operation),thickness_(!operation)
{
    setObjectName("stockPanel");
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);
    if(thickness_){
        mode_=new QComboBox(this);mode_->setObjectName("thickenOperation");
        mode_->addItems({QStringLiteral("足す"),QStringLiteral("引く"),QStringLiteral("新規")});
        mode_->setCurrentIndex(2);layout->addWidget(mode_);
    }
    auto* inputs=new QWidget(this);auto* row=new QHBoxLayout(inputs);row->setContentsMargins(0,0,0,0);
    auto* choose=new QPushButton(QStringLiteral("加工する立体を選ぶ・追加"),inputs);
    choose->setObjectName(thickness_?"thickenStock":"extrudeStock");
    auto* clear=new QPushButton(QStringLiteral("全解除"),inputs);
    row->addWidget(choose);row->addWidget(clear);
    layout->addWidget(inputs);names_=new QLabel(this);names_->setWordWrap(true);layout->addWidget(names_);
    auto visible=[this,inputs]{ inputs->setVisible(Enabled());names_->setVisible(Enabled()); };
    visible();
    connect(mode_,&QComboBox::currentIndexChanged,this,[this,visible]{
        visible();Refresh();if(thickness_ && changed_)changed_();
    });
    connect(clear,&QPushButton::clicked,this,[this]{stocks.clear();Refresh();if(changed_)changed_();});
    connect(choose,&QPushButton::clicked,this,[this]{
        if(!window_)return;
        auto& viewport=window_->Viewport();viewport.CancelReferencePick();
        names_->setText(QStringLiteral("3Dまたは左一覧から立体を選択。再選択で解除します。"));
        viewport.BeginElementPick([this](const app::PickCandidate& p){
            const auto* e=window_->Session().GetDocument().FindEntity(p.entityId);
            return e && e->kind==domain::EntityKind::Part;
        },[this](std::optional<app::PickCandidate> pick){
            if(pick && Enabled()){
                const auto it=std::find(stocks.begin(),stocks.end(),pick->entityId);
                if(it==stocks.end())stocks.push_back(pick->entityId);else stocks.erase(it);
            }
            Refresh();if(pick && changed_)changed_();
        });
    });
}
V2StockPanel& V2StockPanel::Of(QWidget& shelf){
    // The shared right pane reparents the entire dock page after construction.
    auto* panel=shelf.property("stockController").value<QObject*>();
    if(!panel) {
        panel=shelf.findChild<QWidget*>("stockPanel");
        shelf.setProperty("stockController",QVariant::fromValue(panel));
    }
    return *static_cast<V2StockPanel*>(panel);
}
void V2StockPanel::Bind(V2MainWindow& w,std::function<void()> changed){
    window_=&w;changed_=std::move(changed);Refresh();
}
void V2StockPanel::Reset(){
    stocks.clear();
    if(thickness_){auto callback=std::move(changed_);changed_={};mode_->setCurrentIndex(2);changed_=std::move(callback);}
    Refresh();
}
bool V2StockPanel::Enabled()const{return mode_->currentIndex()==0 || mode_->currentIndex()==1;}
bool V2StockPanel::Subtract()const{return mode_->currentIndex()==1;}
void V2StockPanel::Refresh(){
    if(!window_)return;
    QStringList labels;
    for(auto id:stocks)if(const auto* e=window_->Session().GetDocument().FindEntity(id))
        labels<<QString::fromStdString(e->displayName);
    names_->setText(labels.isEmpty()?QStringLiteral("加工する立体を指定してください。"):
        QStringLiteral("%1　%2（結果を独立して保存）").arg(Subtract()?QStringLiteral("引く"):QStringLiteral("足す"),labels.join(QStringLiteral("・"))));
}
std::string V2StockPanel::Key()const{
    std::string key=Subtract()?"cut":"join";
    for(auto id:stocks)key+=":"+id.ToString();
    return key;
}
V2StockPanel::Result V2StockPanel::Apply(const std::vector<ShapeId>& tools,
    const std::function<ShapeId(Id)>& lookup,double tolerance)const
{
    const auto fail=[](const char* why){return Result::Failure(base::MakeError(kernel::kBooleanTargetMissing,why,{}));};
    if(stocks.empty())return fail("加工する立体を選んでください。");
    if(tools.empty())return fail("押し出し・厚みの立体がありません。");
    kernel::ExtrudeBuildResult outputs;
    auto cleanup=qScopeGuard([&]{for(auto& p:outputs.parts)kernel::ReleaseShape(p.handle);});
    for(auto id:stocks){
        const auto baseShape=lookup(id);
        if(!baseShape.Valid())return fail("加工先を選び直してください。");
        const auto op=Subtract()?kernel::BooleanOperation::Difference:kernel::BooleanOperation::Union;
        const auto made=kernel::BuildBooleans(op,baseShape,tools,tolerance);
        if(!made.HasValue())return Result::Failure(made.Diagnostics());
        const auto& part=made.Value();
        outputs.parts.push_back({part.handle,part.volumeMm3,0,{}});
        const auto check=kernel::CheckSolidForExport(part.handle,tolerance);
        if(!check.HasValue() || !check.Value().Ok())return fail("加工後に閉じた立体ができません。切断位置を確認してください。");
        outputs.totalVolumeMm3+=part.volumeMm3;
    }
    cleanup.dismiss();
    return Result::Success(std::move(outputs));
}
bool V2StockPanel::HideInputs(document::Document& doc)const{
    return !Enabled() || (!stocks.empty() && doc.Run(document::SetVisibilityCommand(stocks,domain::Visibility::Hidden)).committed);
}
