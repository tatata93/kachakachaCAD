#include "V2WireOcclusion.h"
#include "V2CurveDisplayKey.h"
#include "V2Viewport.h"
#include "kachakacha/geometry/CurveRange.h"
#include "kachakacha/geometry/CurveSampling.h"
#include "V2WireDepth.h"
#include <QWidget>
#include <QPainterPath>
#include <QVariant>
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <memory>
#include <map>
#include <QElapsedTimer>
#include <cstdio>

namespace {
using namespace kachakacha::v2;
using Key = std::vector<std::uint64_t>;
void CountBuild(const V2Viewport& view,const char* name) {
    auto& owner=const_cast<V2Viewport&>(view);
    owner.setProperty(name,owner.property(name).toULongLong()+1);
}
struct WireProjection {
    V2WireIntervals intervals;
    QPainterPath path;
    bool pathBuilt=false;
};
}
class V2WireOcclusionCache final : public QWidget {
public:
    explicit V2WireOcclusionCache(V2Viewport& view) : QWidget(&view) { setObjectName("wireOcclusionCache");hide(); }
    std::vector<std::uint64_t> key;
    std::unique_ptr<V2WireDepth> raster;
    mutable std::vector<double> visibilityDepths;
    geometry::ScreenMapping mapping;
    int width=0,height=0;
    std::map<Key,WireProjection> curves;
    std::uint64_t documentRevision=0;
    std::uint64_t curveBuilds=0,pathBuilds=0;
    void Prepare(const V2Viewport& v) {
        std::vector<std::uint64_t> next{v.ShapeViewRevision(),std::uint64_t(v.width()),std::uint64_t(v.height()),
            std::uint64_t(v.DisplaySettingsNow().shapesVisible)};
        for(double x:v.Mapping().matrix)next.push_back(std::bit_cast<std::uint64_t>(x));
        next.push_back(std::bit_cast<std::uint64_t>(v.Mapping().widthPx));
        next.push_back(std::bit_cast<std::uint64_t>(v.Mapping().heightPx));
        for(const auto& s:v.ShapeViews())next.push_back(v.EntityShown(s.entityId));
        if(next==key&&raster)return;
        QElapsedTimer timer;timer.start();
        mapping=v.Mapping();width=v.width();height=v.height();
        raster=std::make_unique<V2WireDepth>(width,height);
        if(v.DisplaySettingsNow().shapesVisible) {
            std::vector<const modeling::ShapeMesh*> meshes;
            meshes.reserve(v.ShapeViews().size());
            for(const auto& shape:v.ShapeViews())
                if(v.EntityShown(shape.entityId))meshes.push_back(&shape.mesh);
            raster->DrawMeshes(meshes,mapping,view::ForwardOf(v.Orientation()));
        }
        key=std::move(next);
        curves.clear();
        visibilityDepths.clear();
        CountBuild(v,"wireOcclusionDepthBuilds");
        if(qEnvironmentVariableIsSet("KACHACAD_TRACE_RENDER"))std::fprintf(stderr,"wire depth ms %.3f\n",timer.nsecsElapsed()/1e6);
    }
    bool Visible(const geometry::Vector3& point) const {
        const auto screen=mapping.Project(point);
        if(!screen||screen->x<0||screen->y<0||screen->x>=width||screen->y>=height)return false;
        const auto& m=mapping.matrix;
        const double w=m[12]*point.x+m[13]*point.y+m[14]*point.z+m[15];
        const double z=(m[8]*point.x+m[9]*point.y+m[10]*point.z+m[11])/w;
        if(!std::isfinite(z))return false;
        const int x=int(screen->x),y=int(screen->y);
        const auto& depths=raster->Depths();
        const double depth=depths[std::size_t(y)*width+x];
        if(!std::isfinite(depth))return true;
        if(visibilityDepths.empty())visibilityDepths.assign(depths.size(),std::numeric_limits<double>::quiet_NaN());
        auto& limit=visibilityDepths[std::size_t(y)*width+x];
        if(std::isfinite(limit))return z<=limit;
        double low=depth,high=depth;
        for(int j=std::max(0,y-1);j<=std::min(height-1,y+1);++j)
            for(int i=std::max(0,x-1);i<=std::min(width-1,x+1);++i) {
                const double d=depths[std::size_t(j)*width+i];
                if(std::isfinite(d)){low=std::min(low,d);high=std::max(high,d);}
            }
        limit=depth+1e-7+(high-low);
        return z<=limit;
    }
};
namespace {
V2WireOcclusionCache& Cache(const V2Viewport& view) {
    if(auto* state=view.findChild<QWidget*>("wireOcclusionCache",Qt::FindDirectChildrenOnly))
        return *static_cast<V2WireOcclusionCache*>(state);
    return *new V2WireOcclusionCache(const_cast<V2Viewport&>(view));
}
V2WireIntervals ComputeIntervals(const geometry::CurveSegment& curve,const V2WireOcclusionCache& cache) {
    const auto& mapping=cache.mapping;
    const double scale=std::max({mapping.PixelsPerMillimeterAt(curve.Evaluate(0)),
        mapping.PixelsPerMillimeterAt(curve.Evaluate(.5)),mapping.PixelsPerMillimeterAt(curve.Evaluate(1)),1e-9});
    const auto samples=kachakacha::v2::geometry::SampleCurve(curve,.1/scale);
    std::vector<std::pair<double,double>> intervals;
    bool drawing=false;double start=0,last=0;
    const auto finish=[&]{if(drawing&&last>start)intervals.emplace_back(start,last);drawing=false;};
    auto b=samples.empty()?std::nullopt:mapping.Project(samples.front().position);
    for(std::size_t i=1;i<samples.size();++i) {
        const auto a=b;
        b=mapping.Project(samples[i].position);
        if(!a||!b){finish();continue;}
        const double dx=b->x-a->x,dy=b->y-a->y;
        double first=0,end=1;
        const auto clip=[&](double x,double delta,double limit) {
            if(std::abs(delta)<1e-12)return x>=0&&x<limit;
            const auto lo=-x/delta,hi=(limit-x)/delta;
            first=std::max(first,std::min(lo,hi));end=std::min(end,std::max(lo,hi));return first<=end;
        };
        if(!clip(a->x,dx,cache.width)||!clip(a->y,dy,cache.height)){finish();continue;}
        if(first>0)finish();
        const int steps=std::max(1,int(std::ceil(std::max(std::abs(dx),std::abs(dy))*(end-first)*2)));
        for(int j=0;j<=steps;++j) {
            const double fraction=first+(end-first)*j/steps;
            const double t=samples[i-1].parameter+(samples[i].parameter-samples[i-1].parameter)*fraction;
            const bool shown=cache.Visible(curve.Evaluate(t));
            if(shown&&!drawing){start=t;drawing=true;}
            if(!shown&&drawing){if(last>start)intervals.emplace_back(start,last);drawing=false;}
            last=t;
        }
        if(end<1)finish();
    }
    finish();
    return intervals;
}
WireProjection& Projection(const geometry::CurveSegment& curve,V2WireOcclusionCache& cache) {
    auto key=V2CurveDisplayKey(curve);
    if(const auto found=cache.curves.find(key);found!=cache.curves.end())return found->second;
    auto intervals=ComputeIntervals(curve,cache);
    ++cache.curveBuilds;
    return cache.curves.emplace(std::move(key),WireProjection{std::move(intervals),{},false}).first->second;
}
}
bool V2WireThroughEnabled(const V2Viewport& view) {
    const auto value=view.property("wireThrough");return !value.isValid()||value.toBool();
}
void V2SetWireThrough(V2Viewport& view,bool enabled) {view.setProperty("wireThrough",enabled);view.update();}
V2WireOcclusionFrame::V2WireOcclusionFrame(const V2Viewport& view,std::uint64_t documentRevision)
    :view_(view),cache_(Cache(view)) {
    cache_.Prepare(view);
    if(cache_.documentRevision!=documentRevision) {
        cache_.curves.clear();cache_.documentRevision=documentRevision;
    }
}
V2WireOcclusionFrame::~V2WireOcclusionFrame() {
    auto& owner=const_cast<V2Viewport&>(view_);
    owner.setProperty("wireOcclusionCurveBuilds",QVariant::fromValue(qulonglong(cache_.curveBuilds)));
    owner.setProperty("wireOcclusionPathBuilds",QVariant::fromValue(qulonglong(cache_.pathBuilds)));
}
V2WireIntervals V2VisibleWireIntervals(const V2Viewport& view,const geometry::CurveSegment& curve) {
    if(V2WireThroughEnabled(view)||!view.DisplaySettingsNow().shapesVisible)return {{0,1}};
    auto& cache=Cache(view);cache.Prepare(view);
    return Projection(curve,cache).intervals;
}
QPainterPath V2WireOcclusionFrame::Path(const geometry::CurveSegment& curve,
    const AppendCurve& appendCurve) {
    auto& entry=Projection(curve,cache_);
    if(!entry.pathBuilt) {
        for(const auto& interval:entry.intervals) {
            if(interval.first==0&&interval.second==1) {
                appendCurve(entry.path,curve);
                continue;
            }
            const auto pieces=geometry::ExtractCurveRange(curve,interval.first,interval.second);
            if(pieces.HasValue())
                for(const auto& piece:pieces.Value())appendCurve(entry.path,piece);
        }
        entry.pathBuilt=true;
        ++cache_.pathBuilds;
    }
    return entry.path;
}
