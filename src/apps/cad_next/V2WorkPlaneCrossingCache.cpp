#include "V2WorkPlaneCrossingCache.h"
#include "V2CurveDisplayKey.h"
#include "V2Viewport.h"
#include "kachakacha/geometry/CurveIntersection.h"
#include <QWidget>
#include <bit>
#include <map>

namespace {
using namespace kachakacha::v2;
class Crossings final:public QWidget {
public:
    explicit Crossings(V2Viewport& view):QWidget(&view){setObjectName("workPlaneCrossingsCache");hide();}
    std::vector<std::uint64_t> key;
    modeling::SnapWorkPlane plane;
    geometry::GeometryTolerance tolerance;
    std::map<std::vector<std::uint64_t>,std::vector<geometry::Vector3>> points;
};
Crossings& Cache(const V2Viewport& view) {
    if(auto* found=view.findChild<QWidget*>("workPlaneCrossingsCache",Qt::FindDirectChildrenOnly))
        return *static_cast<Crossings*>(found);
    return *new Crossings(const_cast<V2Viewport&>(view));
}
}
void V2BeginPlaneCrossings(const V2Viewport& view,std::uint64_t revision,
    const kachakacha::v2::modeling::SnapWorkPlane& plane,
    const kachakacha::v2::geometry::GeometryTolerance& tolerance) {
    std::vector<std::uint64_t> key{revision};
    for(double x:{plane.origin.x,plane.origin.y,plane.origin.z,plane.normal.x,plane.normal.y,plane.normal.z,
        tolerance.numericEpsilon,tolerance.modelLinearMm,tolerance.modelAngularRad,
        tolerance.interactiveJoinMm,tolerance.displayPickPx,tolerance.edgePickPx,
        tolerance.snapPickPx,tolerance.candidateMenuPx})key.push_back(std::bit_cast<std::uint64_t>(x));
    auto& cache=Cache(view);
    if(cache.key==key)return;
    cache.key=std::move(key);cache.plane=plane;cache.tolerance=tolerance;cache.points.clear();
}
const std::vector<kachakacha::v2::geometry::Vector3>& V2CachedPlaneCrossings(
    const V2Viewport& view,const kachakacha::v2::geometry::CurveSegment& curve) {
    auto& cache=Cache(view);auto key=V2CurveDisplayKey(curve);
    if(const auto found=cache.points.find(key);found!=cache.points.end())return found->second;
    std::vector<kachakacha::v2::geometry::Vector3> points;
    for(const auto& root:kachakacha::v2::geometry::IntersectCurveWithPlane(curve,
        cache.plane.origin,cache.plane.normal,cache.tolerance))points.push_back(root.position);
    auto& owner=const_cast<V2Viewport&>(view);
    owner.setProperty("planeCrossingBuilds",owner.property("planeCrossingBuilds").toULongLong()+1);
    return cache.points.emplace(std::move(key),std::move(points)).first->second;
}
