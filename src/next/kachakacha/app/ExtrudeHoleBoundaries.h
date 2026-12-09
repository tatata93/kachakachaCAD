#pragma once
#include "kachakacha/app/ProfileRegion.h"
#include "kachakacha/modeling/ExtrudeInput.h"
#include "kachakacha/geometry/CurveRange.h"
#include "kachakacha/geometry/WireEdit.h"
#include <algorithm>
#include <cmath>

namespace kachakacha::v2::app::detail {
// A planar face walk can partition one opening into adjacent cells, or visit a
// bridge twice. Shared, opposite edges are internal to that opening, not walls.
inline std::vector<ProfileBoundary> ExtrudeHoleBoundaries(const ProfileRegion& region,
    const geometry::GeometryTolerance& tolerance) {
    struct Edge { geometry::CurveSegment curve; base::EntityId entity; base::SegmentId id; bool removed=false,used=false; };
    const double eps=tolerance.modelLinearMm;
    // Match the existing ToWire endpoint tolerance, without moving a curve.
    const double join=std::max(eps,1e-6)*100;
    std::vector<ProfileBoundary> unique;
    // Compare defining data, not a finite set of samples: a spline can pass
    // through the same samples while having a different intervening boundary.
    const auto sameCurve=[&](const geometry::CurveSegment& a,
                             const geometry::CurveSegment& b,bool reversed) {
        if(a.Kind()!=b.Kind())return false;
        const auto close=[&](const auto& x,const auto& y){return geometry::Distance(x,y)<=eps;};
        if(a.Kind()==geometry::CurveKind::Line
            ||a.Kind()==geometry::CurveKind::CubicBezier
            ||a.Kind()==geometry::CurveKind::CubicBSpline) {
            const auto& x=a.ControlPoints();const auto& y=b.ControlPoints();
            if(x.size()!=y.size())return false;
            for(std::size_t i=0;i<x.size();++i)
                if(!close(x[i],y[reversed?y.size()-1-i:i]))return false;
            return true;
        }
        // Equal circular centre, radius, sweep and initial position/tangent
        // determine the entire parametrised arc (including a complete circle).
        if(!close(a.Center(),b.Center())||std::abs(a.Radius()-b.Radius())>eps
            ||std::abs(std::abs(a.SweepAngleRad())-std::abs(b.SweepAngleRad()))>1e-12)
            return false;
        return close(a.StartPoint(),b.Evaluate(reversed?1:0))
            &&close(a.FirstDerivative(0),b.FirstDerivative(reversed?1:0)*(reversed?-1.:1.));
    };
    const auto covered=[&](const ProfileBoundary& a,const ProfileBoundary& b) {
        if(a.segments.size()!=b.segments.size())return false;
        std::vector<bool> used(b.segments.size(),false);
        for(const auto& curve:a.segments) {
            std::size_t match=b.segments.size();
            for(std::size_t i=0;i<b.segments.size();++i)if(!used[i]
                &&(sameCurve(curve,b.segments[i],false)||sameCurve(curve,b.segments[i],true))) {
                match=i;break;
            }
            if(match==b.segments.size())return false;
            used[match]=true;
        }
        return true;
    };
    for(const auto& hole:region.holes)if(std::none_of(unique.begin(),unique.end(),[&](const auto& prior){
        return covered(hole,prior)&&covered(prior,hole);})) {
        auto normalized=hole;
        if(modeling::SignedAreaOnPlane(hole.segments,region.frame,std::max(eps*10,1e-5)).signedAreaMm2<0) {
            std::reverse(normalized.segments.begin(),normalized.segments.end());
            std::reverse(normalized.entityIds.begin(),normalized.entityIds.end());
            std::reverse(normalized.segmentIds.begin(),normalized.segmentIds.end());
            for(auto& curve:normalized.segments){const auto r=geometry::ReverseCurve(curve);if(!r.HasValue())return region.holes;curve=r.Value();}
        }
        unique.push_back(std::move(normalized));
    }
    bool changed=unique.size()!=region.holes.size();
    std::vector<Edge> original;
    for(const auto& hole:unique)for(std::size_t i=0;i<hole.segments.size();++i)
        original.push_back({hole.segments[i],i<hole.entityIds.size()?hole.entityIds[i]:base::EntityId{},
            i<hole.segmentIds.size()?hole.segmentIds[i]:base::SegmentId{}});
    std::vector<Edge> edges;
    for(const auto& edge:original) {
        std::vector<double> cuts{0,1};
        for(const auto& other:original)for(const auto p:{other.curve.StartPoint(),other.curve.EndPoint()}) {
            const auto hit=edge.curve.ClosestPoint(p);
            // An endpoint already within the existing wire join tolerance is
            // the same junction, not a new split. Splitting there creates a
            // tiny extra edge and two apparent continuations, making the walk
            // fall back to intersecting, duplicate hole wires.
            if(hit.distance<=eps&&hit.parameter>1e-10&&hit.parameter<1-1e-10
                &&geometry::Distance(hit.point,edge.curve.StartPoint())>join
                &&geometry::Distance(hit.point,edge.curve.EndPoint())>join)
                cuts.push_back(hit.parameter);
        }
        std::sort(cuts.begin(),cuts.end());
        cuts.erase(std::unique(cuts.begin(),cuts.end(),[](double a,double b){return std::abs(a-b)<1e-10;}),cuts.end());
        for(std::size_t i=1;i<cuts.size();++i){
            const auto pieces=geometry::ExtractCurveRange(edge.curve,cuts[i-1],cuts[i]);
            if(!pieces.HasValue())return region.holes;
            for(const auto& piece:pieces.Value())edges.push_back({piece,edge.entity,edge.id});
        }
    }
    for(std::size_t i=0;i<edges.size();++i)if(!edges[i].removed)
        for(std::size_t j=i+1;j<edges.size();++j)if(!edges[j].removed) {
            const bool reverse=sameCurve(edges[i].curve,edges[j].curve,true);
            if(reverse){edges[i].removed=edges[j].removed=true;changed=true;break;}
        }
    if(!changed)return region.holes;
    std::vector<ProfileBoundary> joined;
    for(std::size_t i=0;i<edges.size();++i)if(!edges[i].removed&&!edges[i].used) {
        ProfileBoundary boundary;
        const auto start=edges[i].curve.StartPoint();
        std::size_t at=i;
        for(std::size_t guard=0;guard<=edges.size();++guard) {
            auto& edge=edges[at];
            edge.used=true;boundary.segments.push_back(edge.curve);
            boundary.entityIds.push_back(edge.entity);boundary.segmentIds.push_back(edge.id);
            const auto end=edge.curve.EndPoint();
            if(geometry::Distance(start,end)<=join)break;
            auto next=edges.size();
            for(std::size_t j=0;j<edges.size();++j)if(!edges[j].removed&&!edges[j].used
                &&geometry::Distance(end,edges[j].curve.StartPoint())<=join) {
                if(next!=edges.size())return region.holes;
                next=j;
            }
            if(next==edges.size())return region.holes;
            at=next;
        }
        if(boundary.segments.empty()||geometry::Distance(start,boundary.segments.back().EndPoint())>join)
            return region.holes;
        joined.push_back(std::move(boundary));
    }
    const auto area=[&](const auto& boundaries) {
        double result=0;
        for(const auto& boundary:boundaries)result+=std::abs(modeling::SignedAreaOnPlane(
            boundary.segments,region.frame,std::max(eps*10,1e-5)).signedAreaMm2);
        return result;
    };
    const double before=area(unique),after=area(joined);
    // Refuse ambiguous cancellation (including coincident reversed full loops).
    if(joined.empty()||std::abs(before-after)>std::max(1e-9,before*1e-9))return region.holes;
    return joined;
}
}
