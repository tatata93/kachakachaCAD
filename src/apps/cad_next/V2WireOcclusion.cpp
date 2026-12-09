#include "V2WireOcclusion.h"
#include "V2Viewport.h"
#include "kachakacha/geometry/CurveSampling.h"
#include "kachakacha/view/SurfaceRaster.h"
#include <QWidget>
#include <QPainterPath>
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <memory>
#include <map>

namespace {
using namespace kachakacha::v2;
using Key = std::vector<std::uint64_t>;
Key CurveKey(const geometry::CurveSegment& curve) {
    Key key{std::uint64_t(curve.Kind())};
    key.reserve(13+3*curve.ControlPoints().size());
    const auto number=[&](double value){key.push_back(std::bit_cast<std::uint64_t>(value));};
    const auto point=[&](const auto& p){number(p.x);number(p.y);number(p.z);};
    point(curve.Center());point(curve.Normal());point(curve.ReferenceDirection());
    number(curve.Radius());number(curve.StartAngleRad());number(curve.SweepAngleRad());
    for(const auto& p:curve.ControlPoints())point(p);
    return key;
}
void CountBuild(const V2Viewport& view,const char* name) {
    auto& owner=const_cast<V2Viewport&>(view);
    owner.setProperty(name,owner.property(name).toULongLong()+1);
}
struct WireProjection {
    V2WireIntervals intervals;
    QPainterPath path;
    bool pathBuilt=false;
};
class Occlusion final : public QWidget {
public:
    explicit Occlusion(V2Viewport& view) : QWidget(&view) { setObjectName("wireOcclusionCache");hide(); }
    std::vector<std::uint64_t> key;
    std::unique_ptr<view::SurfaceRaster> raster;
    std::map<Key,WireProjection> curves;
    std::uint64_t documentRevision=0;
    void Prepare(const V2Viewport& v) {
        std::vector<std::uint64_t> next{v.ShapeViewRevision(),std::uint64_t(v.width()),std::uint64_t(v.height()),
            std::uint64_t(v.DisplaySettingsNow().shapesVisible)};
        for(double x:v.Mapping().matrix)next.push_back(std::bit_cast<std::uint64_t>(x));
        next.push_back(std::bit_cast<std::uint64_t>(v.Mapping().widthPx));
        next.push_back(std::bit_cast<std::uint64_t>(v.Mapping().heightPx));
        for(const auto& s:v.ShapeViews())next.push_back(v.EntityShown(s.entityId));
        if(next==key&&raster)return;
        raster=std::make_unique<view::SurfaceRaster>(v.width(),v.height());
        if(v.DisplaySettingsNow().shapesVisible)for(const auto& s:v.ShapeViews())if(v.EntityShown(s.entityId))
            for(const auto& t:s.mesh.triangles)
                raster->Draw(t,v.Mapping(),view::ForwardOf(v.Orientation()),s.mesh.closed,0);
        key=std::move(next);
        curves.clear();
        CountBuild(v,"wireOcclusionDepthBuilds");
    }
    bool Visible(const V2Viewport& v,const geometry::Vector3& point) const {
        const auto screen=v.Mapping().Project(point);
        if(!screen||screen->x<0||screen->y<0||screen->x>=v.width()||screen->y>=v.height())return false;
        const auto& m=v.Mapping().matrix;
        const double w=m[12]*point.x+m[13]*point.y+m[14]*point.z+m[15];
        const double z=(m[8]*point.x+m[9]*point.y+m[10]*point.z+m[11])/w;
        if(!std::isfinite(z))return false;
        const int x=int(screen->x),y=int(screen->y);
        const auto& depths=raster->Depths();
        const double depth=depths[std::size_t(y)*v.width()+x];
        if(!std::isfinite(depth))return true;
        double low=depth,high=depth;
        for(int j=std::max(0,y-1);j<=std::min(v.height()-1,y+1);++j)
            for(int i=std::max(0,x-1);i<=std::min(v.width()-1,x+1);++i) {
                const double d=depths[std::size_t(j)*v.width()+i];
                if(std::isfinite(d)){low=std::min(low,d);high=std::max(high,d);}
            }
        return z<=depth+1e-7+(high-low);
    }
};
Occlusion& Cache(const V2Viewport& view) {
    if(auto* state=view.findChild<QWidget*>("wireOcclusionCache",Qt::FindDirectChildrenOnly))
        return *static_cast<Occlusion*>(state);
    return *new Occlusion(const_cast<V2Viewport&>(view));
}
V2WireIntervals ComputeIntervals(const V2Viewport& v,const geometry::CurveSegment& curve,const Occlusion& cache) {
    if(V2WireThroughEnabled(v)||!v.DisplaySettingsNow().shapesVisible)return {{0,1}};
    const double scale=std::max({v.Mapping().PixelsPerMillimeterAt(curve.Evaluate(0)),
        v.Mapping().PixelsPerMillimeterAt(curve.Evaluate(.5)),v.Mapping().PixelsPerMillimeterAt(curve.Evaluate(1)),1e-9});
    const auto samples=kachakacha::v2::geometry::SampleCurve(curve,.1/scale);
    std::vector<std::pair<double,double>> intervals;
    bool drawing=false;double start=0,last=0;
    const auto finish=[&]{if(drawing&&last>start)intervals.emplace_back(start,last);drawing=false;};
    for(std::size_t i=1;i<samples.size();++i) {
        const auto a=v.Mapping().Project(samples[i-1].position),b=v.Mapping().Project(samples[i].position);
        if(!a||!b){finish();continue;}
        const double dx=b->x-a->x,dy=b->y-a->y;
        double first=0,end=1;
        const auto clip=[&](double x,double delta,double limit) {
            if(std::abs(delta)<1e-12)return x>=0&&x<limit;
            const auto lo=-x/delta,hi=(limit-x)/delta;
            first=std::max(first,std::min(lo,hi));end=std::min(end,std::max(lo,hi));return first<=end;
        };
        if(!clip(a->x,dx,v.width())||!clip(a->y,dy,v.height())){finish();continue;}
        if(first>0)finish();
        const int steps=std::max(1,int(std::ceil(std::max(std::abs(dx),std::abs(dy))*(end-first)*2)));
        for(int j=0;j<=steps;++j) {
            const double fraction=first+(end-first)*j/steps;
            const double t=samples[i-1].parameter+(samples[i].parameter-samples[i-1].parameter)*fraction;
            const bool shown=cache.Visible(v,curve.Evaluate(t));
            if(shown&&!drawing){start=t;drawing=true;}
            if(!shown&&drawing){if(last>start)intervals.emplace_back(start,last);drawing=false;}
            last=t;
        }
        if(end<1)finish();
    }
    finish();
    return intervals;
}
WireProjection& Projection(const V2Viewport& view,const geometry::CurveSegment& curve,Occlusion& cache) {
    auto key=CurveKey(curve);
    if(const auto found=cache.curves.find(key);found!=cache.curves.end())return found->second;
    auto intervals=ComputeIntervals(view,curve,cache);
    CountBuild(view,"wireOcclusionCurveBuilds");
    return cache.curves.emplace(std::move(key),WireProjection{std::move(intervals),{},false}).first->second;
}
}
bool V2WireThroughEnabled(const V2Viewport& view) {
    const auto value=view.property("wireThrough");return !value.isValid()||value.toBool();
}
void V2SetWireThrough(V2Viewport& view,bool enabled) {view.setProperty("wireThrough",enabled);view.update();}
void V2BeginWireOcclusionFrame(const V2Viewport& view,std::uint64_t documentRevision) {
    auto& cache=Cache(view);cache.Prepare(view);
    if(cache.documentRevision!=documentRevision) {
        cache.curves.clear();cache.documentRevision=documentRevision;
    }
}
V2WireIntervals V2VisibleWireIntervals(const V2Viewport& view,const geometry::CurveSegment& curve) {
    if(V2WireThroughEnabled(view)||!view.DisplaySettingsNow().shapesVisible)return {{0,1}};
    auto& cache=Cache(view);cache.Prepare(view);
    return Projection(view,curve,cache).intervals;
}
QPainterPath V2OccludedWirePath(const V2Viewport& view,const geometry::CurveSegment& curve,
    const std::function<QPainterPath(const V2WireIntervals&)>& buildPath) {
    auto& entry=Projection(view,curve,Cache(view));
    if(!entry.pathBuilt) {
        entry.path=buildPath(entry.intervals);entry.pathBuilt=true;
        CountBuild(view,"wireOcclusionPathBuilds");
    }
    return entry.path;
}
