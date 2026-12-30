#include "V2DimensionTool.h"
#include "V2MainWindow.h"
#include "V2Viewport.h"
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPointF>
#include <QSignalBlocker>
#include <QString>
#include <algorithm>
#include <cmath>

using namespace kachakacha::v2;
using namespace kachakacha::v2::geometry;

namespace {
using Ref=app::SelectionRef;
bool IsEnd(const Ref& ref){return ref.kind==app::SelectionElementKind::Vertex;}

const CurveSegment* FindSegment(const std::vector<modeling::SnapCurve>& curves,Ref& ref)
{
    const modeling::SnapCurve* match=nullptr;
    for(const auto& c:curves)if(c.entityId==ref.entityId && (!ref.segmentId || c.segmentId==*ref.segmentId)) {
        if(match)return nullptr;
        match=&c;
    }
    if(!match)return nullptr;
    ref.segmentId=match->segmentId;
    return &match->segment;
}

Ref Clicked(V2Viewport& view,const app::PickCandidate& hit,const QPointF& pos,const std::vector<modeling::SnapCurve>& curves)
{
    Ref ref;
    ref.entityId=hit.entityId;ref.segmentId=hit.segmentId;
    ref.kind=hit.kind;ref.curveParameter=hit.curveParameter;
    const auto* curve=FindSegment(curves,ref);
    if(!curve)return ref;
    double best=7;
    ref.kind=app::SelectionElementKind::Edge;
    if(curve->Kind()==CurveKind::Circle)return ref;
    for(double t:{0.,1.})if(auto p=view.Mapping().Project(curve->Evaluate(t))){
        const double delta=std::hypot(p->x-pos.x(),p->y-pos.y());
        if(delta<best){best=delta;ref.kind=app::SelectionElementKind::Vertex;ref.curveParameter=t;}
    }
    return ref;
}

int ProjectionKind(Vector3 ab,Vector3 ap,Vector3 u,Vector3 v)
{
    const double x=Dot(ab,u),y=Dot(ab,v);
    // Outside the span in V selects the U component and vice versa.
    if(std::min(std::abs(x),std::abs(y))<1.e-7 || std::abs(Dot(ab,Cross(u,v)))>1.e-6)return 0;
    const double fx=Dot(ap,u)/x,fy=Dot(ap,v)/y;
    if(fx>0 && fx<1 && (fy<0 || fy>1))return 1;
    if(fy>0 && fy<1 && (fx<0 || fx>1))return 2;
    return 0;
}
}

void V2DimensionTool::ToggleAutomatic(bool on)
{
    CloseInput();picked_.clear();canProject_=false;
    if(on)Reset();
}

void V2DimensionTool::ChooseKind(int kind)
{
    const QSignalBlocker block(kind_);
    kind_->setCurrentIndex(kind);
    SwitchPage();
    if(Direct())ClearEdit();
    else UpdateKind();
}

bool V2DimensionTool::PickCanvas(Ref ref)
{
    auto& session=window_.Session();
    const auto* entity=session.GetDocument().FindEntity(ref.entityId);
    if(!entity)return false;
    const auto& curves=session.Scene().curves;
    const auto* curve=FindSegment(curves,ref);
    const bool point=entity->kind==domain::EntityKind::Point;
    if(entity->editPolicy==domain::EditPolicy::Derived || (!point && (!curve || entity->kind!=domain::EntityKind::Wire))){
        (Direct()?motion_:status_)->setText(QStringLiteral("作図線の辺か点を選んでください。"));
        return false;
    }
    if(point)ref.segmentId.reset();
    if(picked_.size()==2 && (IsEnd(ref)||point) && !field_) {
        for(const auto& prior:picked_)if(prior.segmentId&&!IsEnd(prior))return false;
        ChooseKind(11);
        for(const auto& prior:picked_)PickEdit(prior);
        PickEdit(ref);
        if(editReady_)picked_.push_back(ref);
        return editReady_;
    }
    if(picked_.size()>=2 || !dimension_.id.IsNil())return false;
    if(picked_.size()==1)return PickSecond(ref);
    if(point || IsEnd(ref)) {
        picked_.push_back(ref);
        status_->setText(QStringLiteral("もう一方の点・端点・直線を選んでください。"));
        return true;
    }
    if(!curve)return false;
    if(curve->Kind()!=CurveKind::Line && curve->Kind()!=CurveKind::Circle && curve->Kind()!=CurveKind::CircularArc) {
        status_->setText(QStringLiteral("長さは直線、半径・直径は円弧または円を選んでください。"));return false;
    }
    ChooseKind(curve->Kind()==CurveKind::Line?0:curve->Kind()==CurveKind::Circle?4:3);
    if(!AddTarget(ref))return false;
    picked_.push_back(ref);
    canProject_=kind_->currentIndex()==0;
    return true;
}

bool V2DimensionTool::PickSecond(Ref second)
{
    auto first=picked_.front();
    const auto& curves=window_.Session().Scene().curves;
    const auto* a=FindSegment(curves,first);
    const auto* b=FindSegment(curves,second);
    const bool lineA=a && !IsEnd(first),lineB=b && !IsEnd(second);
    if((lineA && a->Kind()!=CurveKind::Line) || (lineB && b->Kind()!=CurveKind::Line)){
        status_->setText(QStringLiteral("円や円弧の寸法は空白をクリックして配置します。"));return false;
    }
    if(first.entityId==second.entityId && first.segmentId==second.segmentId){
        if(!a || !IsEnd(first) || !IsEnd(second) || first.curveParameter==second.curveParameter)return false;
    }
    const bool pair=lineA && lineB;
    const bool angle=pair && Cross(Normalized(a->EndPoint()-a->StartPoint()),
                                   Normalized(b->EndPoint()-b->StartPoint())).Length()>1.e-8;
    if(!a || !b){
        ChooseKind(9);PickEdit(first);PickEdit(second);
        if(!editReady_)return false;
        picked_.push_back(second);return true;
    }
    // Use the existing driving U dimension in a frame normal to the selected line.
    // The two segment parameters preserve the feet of the dimension in the file.
    if((lineA || lineB) && !angle){
        const auto& line=lineA?*a:*b;
        const auto along=Normalized(line.EndPoint()-line.StartPoint());
        const auto point=!lineA?a->Evaluate(first.curveParameter.value_or(0)):
            !lineB?b->Evaluate(second.curveParameter.value_or(0)):a->Evaluate(0.5);
        const auto delta=pair?b->StartPoint()-a->StartPoint():point-line.StartPoint();
        const auto normal=delta-along*Dot(delta,along);
        if(normal.Length()<=window_.Session().GetDocument().Snapshot().settings.tolerance.modelLinearMm){
            status_->setText(QStringLiteral("間隔がゼロです。選択間の距離を変更で方向を指定してください。"));return false;
        }
        dimension_.dimensionU=Normalized(normal);dimension_.dimensionV=along;
    }
    picked_.push_back(second);
    dimension_.segments.clear();dimension_.anchors.clear();dimension_.targets.clear();placing_=false;
    ChooseKind(angle?5:lineA||lineB?7:6);
    canProject_=!lineA&&!lineB;
    if(!AddTarget(first))return false;
    if(first.segmentId==second.segmentId && first.entityId==second.entityId)activeInput_=1;
    if(!AddTarget(second))return false;
    if((lineA || lineB) && !angle){
        const auto setFoot=[&](int index,const CurveSegment& line) {
            const auto span=line.EndPoint()-line.StartPoint();
            auto& segment=dimension_.segments[index];
            const auto point=dimension_.anchors[1-index];
            segment.startParameter=segment.endParameter=std::clamp(
                Dot(point-line.StartPoint(),span)/Dot(span,span),0.,1.);
        };
        if(lineA)setFoot(0,*a);
        if(lineB)setFoot(1,*b);
        RefreshPreview();
    }
    return true;
}

void V2DimensionTool::DetectProjection(const QPointF& pos)
{
    if(!canProject_ || dimension_.anchors.size()!=2)return;
    const auto& u=dimension_.dimensionU;
    const auto& v=dimension_.dimensionV;
    const auto a=dimension_.anchors.front();
    const auto map=window_.viewport_->Mapping();
    const auto p=map.UnprojectOntoPlane({pos.x(),pos.y()},a,Cross(u,v));
    if(!p)return;
    const int kind=ProjectionKind(dimension_.anchors.back()-a,*p-a,u,v)
        +(dimension_.segments.size()==2?6:0);
    if(kind==kind_->currentIndex())return;
    ChooseKind(kind);
    const auto measured=document::EvaluateDimension(window_.Session().GetDocument().Snapshot(),dimension_);
    if(measured.HasValue())value_->setValue(measured.Value().value);
}

void V2DimensionTool::PlaceAt(const QPointF& pos)
{
    auto& view=*window_.viewport_;
    const auto map=view.Mapping();
    const auto ray=map.RayThrough({pos.x(),pos.y()});
    if(!ray)return;
    if(Direct()) {
        const auto now=app::PlanSelectionEdit(window_.Session().GetDocument().Snapshot(),CurrentEdit());
        if(!now.HasValue())return;
        const auto& anchors=now.Value().anchors;
        const auto label=map.UnprojectOntoPlane({pos.x(),pos.y()},anchors.front(),ray->direction);
        view.SetDimensionPreview(V2Viewport::KeptDimensionView{anchors,
            QString::number(now.Value().current,'g',8)+requested_->suffix(),label,{},{}});
        return;
    }
    if(dimension_.anchors.empty())return;
    DetectProjection(pos);
    dimension_.labelPosition=map.UnprojectOntoPlane({pos.x(),pos.y()},dimension_.anchors.front(),ray->direction);
    RefreshPreview();
    if(picked_.size()==1 && canProject_)
        status_->setText(QStringLiteral("空白で寸法を配置。2本目を選ぶと平行線の間隔・交わる線の角度になります。"));
    else status_->setText(QStringLiteral("空白をクリックして寸法を配置し、値を入力して Enter。"));
}

bool V2DimensionTool::CanvasEvent(QMouseEvent* mouse)
{
    auto& view=*window_.viewport_;
    const auto pos=mouse->position();
    const bool ready=Direct()?editReady_:placing_;
    if(mouse->type()==QEvent::MouseMove){
        if(!ready || mouse->buttons()!=Qt::NoButton)return false;
        PlaceAt(pos);
        return true;
    }
    if(const auto id=view.DimensionAt(pos)){EditLabel(*id,pos);return true;}
    view.RefreshPickCycleAt(pos);
    if(auto hit=view.CurrentCandidate()){
        const auto* entity=window_.Session().GetDocument().FindEntity(hit->entityId);
        if(entity && (entity->kind==domain::EntityKind::Wire || entity->kind==domain::EntityKind::Point)){
            PickCanvas(Clicked(view,*hit,pos,window_.Session().Scene().curves));return true;
        }
    }
    if(ready){PlaceAt(pos);BeginInput(pos);}
    return true;
}
