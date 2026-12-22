#include "V2GeneratedCurves.h"
#include "kachakacha/geometry/CurveFit.h"
#include <algorithm>
#include <cmath>
#include <optional>

namespace {
using namespace kachakacha::v2::geometry;
constexpr double eps=1e-9;
constexpr double kPi=3.14159265358979323846;
// Reconstruct the parent cubic only if re-splitting it reproduces *both*
// complete Bernstein polygons. A smooth tangent alone is insufficient.
std::optional<CurveSegment> RejoinBezier(const CurveSegment& a, const CurveSegment& b)
{
    const auto& p = a.ControlPoints();
    const auto& q = b.ControlPoints();
    const double left = Distance(p[3],p[2]), right = Distance(q[1],q[0]);
    if (std::min(left,right) < eps) return {};
    const double t = left/(left+right);
    if (t < 1.e-6 || t > 1.-1.e-6) return {};
    const auto first = p[0]+(p[1]-p[0])*(1./t);
    const auto second = q[3]+(q[2]-q[3])*(1./(1.-t));
    const auto lerp = [t](Vector3 x,Vector3 y) { return x*(1.-t)+y*t; };
    const auto middle = lerp(first,second);
    const auto l = lerp(p[1],middle), r = lerp(middle,q[2]);
    if (Distance(l,p[2])>eps || Distance(r,q[1])>eps || Distance(lerp(l,r),p[3])>eps) return {};
    const auto made = CurveSegment::MakeCubicBezier({p[0],first,second,q[3]});
    if (made.HasValue()) return made.Value();
    return {};
}
std::optional<CurveSegment> Join(const CurveSegment& a,const CurveSegment& b) {
    if(Distance(a.EndPoint(),b.StartPoint())>eps)return {};
    if (a.Kind()==CurveKind::CubicBezier && b.Kind()==CurveKind::CubicBezier)
        return RejoinBezier(a,b);
    if(a.Kind()==CurveKind::Line&&b.Kind()==CurveKind::Line) {
        const auto u=a.EndPoint()-a.StartPoint(),v=b.EndPoint()-b.StartPoint();
        if(Dot(u,v)<=0||Cross(u,v).Length()>eps*std::min(u.Length(),v.Length()))return {};
        const auto made=CurveSegment::MakeLine(a.StartPoint(),b.EndPoint());
        if(made.HasValue())return made.Value();
    }
    if(a.Kind()==CurveKind::CircularArc&&b.Kind()==CurveKind::CircularArc
        &&Distance(a.Center(),b.Center())<eps&&std::abs(a.Radius()-b.Radius())<eps
        &&Distance(a.Normal(),b.Normal())<eps&&Distance(a.ReferenceDirection(),b.ReferenceDirection())<eps
        &&a.SweepAngleRad()*b.SweepAngleRad()>0) {
        const double sweep=a.SweepAngleRad()+b.SweepAngleRad();
        if(std::abs(sweep)>2*kPi+eps)return {};
        const auto made=std::abs(std::abs(sweep)-2*kPi)<1e-12
            ?CurveSegment::MakeCircle(a.Center(),a.Normal()*(sweep>0?1:-1),Normalized(a.StartPoint()-a.Center()),a.Radius())
            :CurveSegment::MakeCircularArc(a.Center(),a.Normal(),a.ReferenceDirection(),a.Radius(),a.StartAngleRad(),sweep);
        if(made.HasValue())return made.Value();
    }
    return {};
}
// Bernstein control-point comparison bounds the whole span, not just samples.
std::optional<CurveSegment> Spline(const std::vector<CurveSegment>& curves,std::size_t first,std::size_t end) {
    const auto& p=curves[first].ControlPoints();
    std::vector<Vector3> q{p[0]*6-p[1]*7+p[2]*2,p[1]*2-p[2],p[2]*2-p[1]};
    for(std::size_t i=first;i<end;++i){const auto& c=curves[i].ControlPoints();q.push_back(c[3]*6+c[1]*2-c[2]*7);}
    const auto spans=UniformBSplineBezierSpans(q);
    if(spans.size()!=end-first)return {};
    for(std::size_t i=0;i<spans.size();++i)for(std::size_t j=0;j<4;++j)
        if(Distance(spans[i][j],curves[first+i].ControlPoints()[j])>eps)return {};
    const auto made=CurveSegment::MakeCubicBSpline(std::move(q));
    return made.HasValue()?std::optional<CurveSegment>{made.Value()}:std::nullopt;
}
}
std::vector<kachakacha::v2::geometry::CurveSegment> V2CompactGeneratedCurves(const std::vector<CurveSegment>& curves) {
    std::vector<CurveSegment> result;
    for(std::size_t i=0;i<curves.size();) {
        if(curves[i].Kind()==CurveKind::CubicBezier) {
            std::size_t end=i+1;
            while(end<curves.size()&&curves[end].Kind()==CurveKind::CubicBezier&&end-i<128)++end;
            std::size_t low=1,high=end-i;
            while(low<high){const auto count=(low+high+1)/2;if(Spline(curves,i,i+count))low=count;else high=count-1;}
            if(low>1)if(const auto spline=Spline(curves,i,i+low)){result.push_back(*spline);i+=low;continue;}
        }
        if(!result.empty())if(const auto joined=Join(result.back(),curves[i])){result.back()=*joined;++i;continue;}
        result.push_back(curves[i++]);
    }
    return result;
}

// Keep both parameters in lockstep. Test all original stations, not just
// the last accepted one: successive approximate joins must not accumulate.
std::pair<V2RailPoints,V2RailPoints> V2PairedRailPoints(const V2RailPoints& a, const V2RailPoints& b)
{
    if (a.size()<3 || a.size()!=b.size()) return {a,b};
    const auto linear = [&](std::size_t first, std::size_t last) {
        const auto da=a[last]-a[first], db=b[last]-b[first];
        if (std::min(da.LengthSquared(),db.LengthSquared()) < eps*eps) return false;
        double previous = 0;
        for (auto i=first+1; i<last; ++i) {
            const double t=Dot(a[i]-a[first],da)/da.LengthSquared();
            const double s=Dot(b[i]-b[first],db)/db.LengthSquared();
            if (t<=previous || t>=1 || s<=0 || s>=1 || std::abs(s-t)>1.e-10 ||
                Distance(a[i],a[first]+da*t)>eps || Distance(b[i],b[first]+db*t)>eps) return false;
            previous=t;
        }
        return true;
    };
    V2RailPoints bottom{a.front()}, top{b.front()};
    std::size_t keep=0;
    for (std::size_t i=1;i+1<a.size();++i) if (!linear(keep,i+1)) {
        bottom.push_back(a[i]); top.push_back(b[i]); keep=i;
    }
    bottom.push_back(a.back()); top.push_back(b.back());
    return {std::move(bottom),std::move(top)};
}

// Material boundaries contain triangle crossing stations. Only remove
// artificial divisions of a straight edge. Monotone projection and testing
// every input vertex bound both directed distances over the complete run.
V2RailPoints V2MaterialStations(const V2RailPoints& p, double modelTolerance)
{
    if (p.size()<3 || !(modelTolerance>0)) return p;
    const double limit = modelTolerance*.25;
    auto linear = [&](std::size_t first,std::size_t last) {
        const auto d=p[last]-p[first];
        const double squared=d.LengthSquared();
        if (squared<=modelTolerance*modelTolerance) return false;
        double previous=0;
        for (auto i=first+1; i<last; ++i) {
            const double t=Dot(p[i]-p[first],d)/squared;
            const auto a=p[i]-p[i-1], b=p[i+1]-p[i];
            if (t<=previous || t>=1 || Cross(a,b).Length()>1.e-5*a.Length()*b.Length() ||
                Distance(p[i],p[first]+d*t)>limit) return false;
            previous=t;
        }
        return true;
    };
    V2RailPoints out{p.front()};
    std::size_t keep=0;
    for (std::size_t i=1;i+1<p.size();++i)
        if (!linear(keep,i+1)) { out.push_back(p[i]); keep=i; }
    out.push_back(p.back());
    if (Distance(p.front(),p.back())<=modelTolerance && out.size()<4) return p;
    return out;
}
