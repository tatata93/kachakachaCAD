#include "kachakacha/app/SelectionEdit.h"
#include "kachakacha/document/Dimension.h"
#include "kachakacha/geometry/ControlPointEdit.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <numeric>

namespace kachakacha::v2::app {
namespace {
using namespace geometry;
using document::DocumentSnapshot;
using Out=base::Result<SelectionMotion>;
constexpr double rad=std::numbers::pi/180.;
base::Diagnostic Error(std::string message)
{
    return base::MakeError("DIM-013",std::move(message),"基準と移動対象、接続と既存の寸法を確認してください。");
}
struct Element {
    Vector3 a,b;
    bool line=false;
    Vector3 Span() const {return b-a;}
};
std::optional<Element> Resolve(const DocumentSnapshot& doc,const SelectionRef& ref)
{
    const auto entity=std::find_if(doc.entities.begin(),doc.entities.end(),[&](const auto& e){return e.id==ref.entityId;});
    if(entity==doc.entities.end() || entity->editPolicy==domain::EditPolicy::Derived)return {};
    for(const auto& feature:doc.features)if(feature.enabled && feature.id==entity->createdBy) {
        if(const auto* p=std::get_if<domain::CreatePointDefinition>(&feature.definition))
            return Element{p->positionMm,p->positionMm};
        const auto* wire=std::get_if<domain::CreateWireDefinition>(&feature.definition);
        if(!wire || (!ref.segmentId && wire->segments.size()!=1))return {};
        for(std::size_t i=0;i<wire->segments.size() && i<wire->segmentIds.size();++i) {
            if(ref.segmentId && *ref.segmentId!=wire->segmentIds[i])continue;
            const auto& segment=wire->segments[i];
            if(segment.Kind()==CurveKind::Circle)return {};
            if(ref.kind==SelectionElementKind::Vertex) {
                if(!ref.curveParameter || (*ref.curveParameter!=0 && *ref.curveParameter!=1))return {};
                const auto p=segment.Evaluate(*ref.curveParameter);
                return Element{p,p};
            }
            if(segment.Kind()!=CurveKind::Line)return {};
            return Element{segment.StartPoint(),segment.EndPoint(),true};
        }
    }
    return {};
}

// On finite segments the minimum is either an endpoint projection or
// the common perpendicular lying strictly inside both parameter intervals.
std::pair<Vector3,Vector3> Nearest(const Element& a,const Element& b)
{
    std::pair<Vector3,Vector3> result{a.a,b.a};
    const auto offer=[&](Vector3 p,Vector3 q){
        if(Distance(p,q)<Distance(result.first,result.second))result={p,q};
    };
    const auto foot=[](Vector3 p,const Element& e) {
        const auto v=e.Span();
        return !e.line ? e.a : e.a+v*std::clamp(Dot(p-e.a,v)/Dot(v,v),0.,1.);
    };
    for(auto p:{a.a,a.b})offer(p,foot(p,b));
    for(auto q:{b.a,b.b})offer(foot(q,a),q);
    const auto u=a.Span(),v=b.Span(),n=Cross(u,v);
    if(Dot(n,n)>1.e-24*Dot(u,u)*Dot(v,v)) {
        const double t=Dot(Cross(b.a-a.a,v),n)/Dot(n,n);
        const double s=Dot(Cross(b.a-a.a,u),n)/Dot(n,n);
        if(t>=0 && t<=1 && s>=0 && s<=1)offer(a.a+u*t,b.a+v*s);
    }
    return result;
}

Vector3 Perpendicular(Vector3 unit,const SelectionEdit& edit)
{
    if(edit.direction.Length()>0)return Normalized(edit.direction-unit*Dot(unit,edit.direction));
    for(auto n:{edit.planeNormal,Vector3{0,0,1},Vector3{1,0,0},Vector3{0,1,0}}) {
        const auto v=Cross(n,unit);
        if(v.Length()>1.e-10)return Normalized(v);
    }
    return {};
}

Out DistancePlan(const Element& a,const Element& b,const SelectionEdit& edit,std::optional<double> requested,double eps)
{
    auto [p,q]=Nearest(a,b);
    SelectionMotion plan;
    plan.current=Distance(p,q);
    plan.first=p;plan.last=q;
    const double target=requested.value_or(plan.current);
    auto dir=Normalized(q-p);
    double amount=target-plan.current;
    if(plan.current<=eps) {
        const auto normal=Cross(Normalized(a.Span()),Normalized(b.Span()));
        if(normal.Length()>1.e-9)dir=Normalized(normal);
        else if(a.line || b.line)dir=Perpendicular(Normalized(a.line?a.Span():b.Span()),edit);
        else dir=edit.direction.Length()>0 ? Normalized(edit.direction) : Vector3{1,0,0};
        if(edit.opposite)dir=-dir;
        if(dir.Length()<.5)return Out::Failure(Error("選んだ軸は線と平行です。別の軸を選んでください。"));
        // Resolve even a microscopic initial gap using the actual bounded segments.
        if(target>eps && requested) {
            double lo=0,hi=target+2*eps;
            for(int i=0;i<60;++i) {
                const auto mid=std::midpoint(lo,hi);
                auto [x,y]=Nearest(a,{b.a+dir*mid,b.b+dir*mid,b.line});
                if(Distance(x,y)<target)lo=mid;else hi=mid;
            }
            amount=hi;
        } else if(requested && target==0 && plan.current>0)dir=Normalized(q-p);
    }
    plan.axis=dir;plan.destination=q+dir*amount;
    plan.anchors={p,plan.destination};
    return Out::Success(plan);
}
Out AnglePlan(const std::vector<Element>& elements,const SelectionEdit& edit,std::optional<double> requested,double eps)
{
    const auto& a=elements.front();
    const auto& b=elements.back();
    const bool lines=edit.kind==SelectionEditKind::LineAngle;
    if(lines && (!a.line || !b.line))return Out::Failure(Error("角度の基準と移動対象に直線を1本ずつ選んでください。"));
    if(!lines && (a.line || elements[1].line || b.line))return Out::Failure(Error("基準点、頂点、動かす点を順に選んでください。"));
    bool end=edit.pivotEnd;
    if(lines) {
        if(Distance(b.a,a.a)<=eps || Distance(b.a,a.b)<=eps)end=false;
        else if(Distance(b.b,a.a)<=eps || Distance(b.b,a.b)<=eps)end=true;
    }
    SelectionMotion plan;
    plan.pivot=lines ? (end?b.b:b.a) : elements[1].a;
    plan.last=lines && !end ? b.b : b.a;
    // Follow the saved angle dimension convention: both lines run from start to end.
    const auto first=lines?a.Span():a.a-plan.pivot;
    const auto second=lines?b.Span():b.a-plan.pivot;
    if(first.Length()<=eps || second.Length()<=eps)return Out::Failure(Error("頂点と方向を決める点を離してください。"));
    const auto u=Normalized(first),v=Normalized(second);
    const auto cross=Cross(u,v);
    plan.current=std::atan2(cross.Length(),Dot(u,v))/rad;
    const double angle=requested.value_or(plan.current)*rad;
    auto lateral=cross.Length()>1.e-10 ? Normalized(Cross(cross,u)) : Perpendicular(u,edit);
    if(lateral.Length()<.5)return Out::Failure(Error("基準線と平行な軸では回転面が決まりません。別の軸を選んでください。"));
    if(edit.opposite)lateral=-lateral;
    plan.axis=Cross(u,lateral);
    const double length=second.Length()*(lines && end?-1.:1.);
    plan.first=plan.pivot+u*length;
    plan.destination=plan.pivot+(u*std::cos(angle)+lateral*std::sin(angle))*length;
    plan.anchors={plan.first,plan.pivot,plan.destination};
    return Out::Success(plan);
}
struct Move {Vector3 from,to;};
std::optional<Vector3> Moved(Vector3 p,const std::vector<Move>& moves,double eps)
{
    for(const auto& move:moves)if(Distance(p,move.from)<=eps)return move.to;
    return {};
}

std::optional<base::Diagnostic> MoveConnected(DocumentSnapshot& doc,const std::vector<Move>& moves,double eps)
{
    for(auto& feature:doc.features) {
        auto* wire=std::get_if<domain::CreateWireDefinition>(&feature.definition);
        if(!wire || !feature.enabled)continue;
        for(auto& curve:wire->segments) {
            if(curve.Kind()==CurveKind::Circle)continue;
            const auto a=Moved(curve.StartPoint(),moves,eps),b=Moved(curve.EndPoint(),moves,eps);
            if(!a && !b)continue;
            const auto start=a.value_or(curve.StartPoint()),end=b.value_or(curve.EndPoint());
            if(Distance(start,end)<=eps)return Error("接続する線分が長さゼロになるため移動できません。");
            if(curve.Kind()==CurveKind::Line) {
                const auto line=CurveSegment::MakeLine(start,end);
                if(!line.HasValue())return Error("移動後の直線を作れません。");
                curve=line.Value();
            } else {
                const auto controls=EditableControlPointsOf(curve);
                if(controls.size()<2)return Error("隣の曲線の接続を維持できません。");
                const auto last=curve.Kind()==CurveKind::CircularArc ? 1u : controls.size()-1;
                for(auto i:{std::size_t{0},std::size_t{last}}) {
                    if(i==0?!a:!b)continue;
                    const auto changed=WithControlPointMoved(curve,i,i==0?start:end);
                    if(!changed.HasValue())return Error("隣の曲線の端点を移せません。");
                    curve=changed.Value();
                }
                if(Distance(curve.StartPoint(),start)>eps || Distance(curve.EndPoint(),end)>eps)
                    return Error("隣の曲線の接続を維持できません。");
            }
        }
    }
    return {};
}
}
Out PlanSelectionEdit(const document::DocumentSnapshot& doc,const SelectionEdit& edit,std::optional<double> requested)
{
    const bool angle=edit.kind!=SelectionEditKind::Distance;
    if(requested && (!std::isfinite(*requested) || *requested<0 || (angle && *requested>180.)))
        return Out::Failure(Error("距離は0以上、角度は0〜180度で入力してください。"));
    if(edit.refs.size()!=(edit.kind==SelectionEditKind::ThreePointAngle?3u:2u))
        return Out::Failure(Error("必要な対象を選んでください。"));
    std::vector<Element> elements;
    for(const auto& ref:edit.refs) {
        auto element=Resolve(doc,ref);
        if(!element)return Out::Failure(Error("作図した線分、端点、点を選んでください。複数の線分がある場合は辺を選びます。"));
        elements.push_back(*element);
    }
    const auto eps=doc.settings.tolerance.modelLinearMm;
    return angle ? AnglePlan(elements,edit,requested,eps) : DistancePlan(elements[0],elements[1],edit,requested,eps);
}

std::string SetSelectionValue::Label() const
{
    return edit_.kind==SelectionEditKind::Distance?"選択間の距離を変更":"選択間の角度を変更";
}

std::vector<base::Diagnostic> SetSelectionValue::Apply(document::DocumentSnapshot& doc) const
{
    const auto planned=PlanSelectionEdit(doc,edit_,value_);
    if(!planned.HasValue())return planned.Diagnostics();
    const auto& plan=planned.Value();
    const auto delta=plan.destination-plan.last;
    const auto eps=doc.settings.tolerance.modelLinearMm;
    if(!delta.IsFinite() || delta.Length()<1.e-12)return {Error("変更する値を入力してください。")};
    const auto& ref=edit_.refs.back();
    const auto moving=*Resolve(doc,ref);
    auto candidate=doc;
    const auto entity=std::find_if(candidate.entities.begin(),candidate.entities.end(),[&](const auto& e){return e.id==ref.entityId;});
    if(entity->kind==domain::EntityKind::Point) {
        for(auto& feature:candidate.features)if(feature.id==entity->createdBy) {
            auto& p=std::get<domain::CreatePointDefinition>(feature.definition);
            p.positionMm=plan.destination;
            p.xExpression={"",p.positionMm.x,geometry::QuantityKind::Length};
            p.yExpression={"",p.positionMm.y,geometry::QuantityKind::Length};
            p.zExpression={"",p.positionMm.z,geometry::QuantityKind::Length};
        }
    } else {
        std::vector<Move> moves{{plan.last,plan.destination}};
        if(moving.line && edit_.kind==SelectionEditKind::Distance)
            moves={{moving.a,moving.a+delta},{moving.b,moving.b+delta}};
        if(auto error=MoveConnected(candidate,moves,eps))return {*error};
    }
    for(std::size_t i=0;i+1<edit_.refs.size();++i) {
        const auto fixed=*Resolve(doc,edit_.refs[i]);
        const auto next=Resolve(candidate,edit_.refs[i]);
        if(!next || fixed.a!=next->a || fixed.b!=next->b)
            return {Error("共有する端点を動かすと基準も動きます。移動する端点を選び直してください。")};
    }
    const auto measured=PlanSelectionEdit(candidate,edit_);
    if(!measured.HasValue() || std::abs(measured.Value().current-value_)>
        (edit_.kind==SelectionEditKind::Distance ? eps : 1.e-6))
        return {Error("変更後の実測値が指定値と一致しません。")};
    for(auto& dim:candidate.referenceDimensions)if(!dim.segments.empty()) {
        const auto current=document::EvaluateDimension(candidate,dim);
        if(!current.HasValue())return current.Diagnostics();
        dim.anchors=current.Value().anchors;
        if(!dim.driving)dim.recordedValue=current.Value().value;
    }
    auto conflicts=document::ValidateDrivingDimensions(candidate);
    if(!conflicts.empty())return conflicts;
    doc=std::move(candidate);
    return {};
}
} // namespace kachakacha::v2::app
