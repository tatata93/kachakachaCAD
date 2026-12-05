#include "V2LoopFacesTool.h"
#include "V2MainWindow.h"
#include "kachakacha/app/SurfaceNetwork.h"
#include "kachakacha/app/LoopGraph.h"
#include "kachakacha/app/ProfileNetwork.h"
#include "kachakacha/app/PlanarBoundaryAlignment.h"
#include "kachakacha/geometry/WireEdit.h"
#include "kachakacha/geometry/WireChain.h"
#include "kachakacha/geometry/CurveIntersection.h"
#include "kachakacha/geometry/CurveSampling.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <utility>
#include <QString>

namespace {
using namespace kachakacha::v2;
bool WithinSamplingBudget(const geometry::CurveSegment& curve)
{
    return curve.Kind()!=geometry::CurveKind::CubicBSpline||curve.ControlPoints().size()<=4098;
}

bool SameCircularInterval(const geometry::CurveSegment& first, const geometry::CurveSegment& second, double epsilon)
{
    using K = geometry::CurveKind;
    using geometry::Distance;
    const auto circular = [](K kind) { return kind == K::Circle || kind == K::CircularArc; };
    if (!circular(first.Kind()) || !circular(second.Kind())) return false;
    const double radius = std::max(first.Radius(), second.Radius());
    const double originError = Distance(first.Center(), second.Center()) + std::abs(first.Radius() - second.Radius());
    const double angleError = std::abs(std::abs(first.SweepAngleRad()) - std::abs(second.SweepAngleRad()));
    if (originError + radius * angleError > epsilon) return false;
    const auto frame = [](const geometry::CurveSegment& arc, bool reverse) {
        const auto axisX = arc.ReferenceDirection();
        const auto axisY = geometry::Cross(arc.Normal(), axisX);
        const double angle = arc.StartAngleRad() + (reverse ? arc.SweepAngleRad() : 0.0);
        const double x = std::cos(angle), y = std::sin(angle);
        const double sign = (arc.SweepAngleRad() < 0) != reverse ? -1.0 : 1.0;
        return std::pair{axisX*x + axisY*y, (axisY*x - axisX*y)*sign};
    };
    const auto [a, da] = frame(first, false);
    for (const bool reverse : {false, true}) {
        const auto [b, db] = frame(second, reverse);
        const double axesError = std::hypot(Distance(a, b), Distance(da, db));
        // Bound the displacement at every parameter, including reversed arcs.
        if (originError + radius * (angleError + axesError) <= epsilon) return true;
    }
    return false;
}

// Seed every spline span: five global samples can miss an intervening bend.
// Two spline projections may have one shared endpoint and a slightly different
// terminal parameter. The whole span must remain inside the document join
// tolerance; nearby straight branches are never merged by this allowance.
bool SameInterval(const geometry::CurveSegment& a,const geometry::CurveSegment& b,double epsilon,double joinTolerance)
{
    if (SameCircularInterval(a, b, epsilon)) return true;
    const auto& ac=a.ControlPoints();const auto& bc=b.ControlPoints();
    if(a.Kind()==b.Kind()&&!ac.empty()&&ac.size()==bc.size()){
        bool same=true,reverse=true;
        for(std::size_t i=0;i<ac.size();++i){
            same=same&&geometry::Distance(ac[i],bc[i])<=epsilon;
            reverse=reverse&&geometry::Distance(ac[i],bc[bc.size()-1-i])<=epsilon;
        }
        if(same||reverse)return true; // Convex hull property, with the same basis.
    }
    const auto endpoints=[&](geometry::Vector3 p,geometry::Vector3 q,geometry::Vector3 r,geometry::Vector3 s){
        const auto first=geometry::Distance(p,q),last=geometry::Distance(r,s);
        const bool spline=a.Kind()==geometry::CurveKind::CubicBSpline&&b.Kind()==geometry::CurveKind::CubicBSpline;
        return first<=epsilon&&last<=epsilon
            ||(spline&&std::min(first,last)<=epsilon&&std::max(first,last)<=joinTolerance);
    };
    bool forward=endpoints(a.StartPoint(),b.StartPoint(),a.EndPoint(),b.EndPoint());
    bool backward=endpoints(a.StartPoint(),b.EndPoint(),a.EndPoint(),b.StartPoint());
    const auto check=[&](double t){
        forward=forward&&geometry::Distance(a.Evaluate(t),b.Evaluate(t))<=joinTolerance;
        backward=backward&&geometry::Distance(a.Evaluate(t),b.Evaluate(1-t))<=joinTolerance;
    };
    for(const double t:{0.,.25,.5,.75,1.})check(t);
    if(!forward&&!backward)return false;
    for(const auto* curve:{&a,&b}){
        if(!WithinSamplingBudget(*curve))return false;
        const auto samples=geometry::SampleCurve(*curve,joinTolerance*.125,16384);
        if(samples.size()>=16384)return false;
        for(const auto& p:samples)check(p.parameter);
    }
    return forward||backward;
}
double ChordDistance(geometry::Vector3 p,geometry::Vector3 a,geometry::Vector3 b)
{
    const auto d=b-a;const auto length=d.LengthSquared();
    return geometry::Distance(p,a+d*(length>0?std::clamp(geometry::Dot(p-a,d)/length,0.,1.):0.));
}

// Bounds() is sampled, so it cannot prove that a whole spline is exterior.
// Use the exact convex hull for polynomial curves and a containing sphere box
// for arcs/circles. Loose boxes only defer to the detailed intersection check.
std::pair<geometry::Vector3,geometry::Vector3> ContainingBox(const geometry::CurveSegment& curve)
{
    if(curve.Kind()==geometry::CurveKind::Circle||curve.Kind()==geometry::CurveKind::CircularArc){
        const auto center=curve.Center();const double r=curve.Radius();
        return {{center.x-r,center.y-r,center.z-r},{center.x+r,center.y+r,center.z+r}};
    }
    const double infinity=std::numeric_limits<double>::infinity();
    geometry::Vector3 minimum{infinity,infinity,infinity},maximum{-infinity,-infinity,-infinity};
    for(const auto p:curve.ControlPoints()){
        minimum={std::min(minimum.x,p.x),std::min(minimum.y,p.y),std::min(minimum.z,p.z)};
        maximum={std::max(maximum.x,p.x),std::max(maximum.y,p.y),std::max(maximum.z,p.z)};
    }
    return {minimum,maximum};
}
// A branch can be omitted only when its entire sampled chords are covered by
// retained intervals within the existing user join tolerance. Test both ends
// against the SAME reference chord, recursively splitting as needed; isolated
// point matches must not hide a divider or a still-open inner boundary.
bool CoveredChord(const geometry::CurveSegment& curve,double first,double last,
    const std::vector<std::vector<geometry::CurvePoint>>& retained,double tolerance,int depth=0)
{
    const auto a=curve.Evaluate(first),b=curve.Evaluate(last);
    for(const auto& polyline:retained)for(std::size_t i=1;i<polyline.size();++i)
        if(ChordDistance(a,polyline[i-1].position,polyline[i].position)<=tolerance*.75
            &&ChordDistance(b,polyline[i-1].position,polyline[i].position)<=tolerance*.75)return true;
    if(depth>=16)return false;
    const auto middle=(first+last)*.5;
    return CoveredChord(curve,first,middle,retained,tolerance,depth+1)
        &&CoveredChord(curve,middle,last,retained,tolerance,depth+1);
}

// A discarded input may overlap a boundary or lie wholly outside it. An open
// inner window must not disappear merely because another closed loop exists.
bool OmittedInputsAllowed(const std::vector<geometry::CurveSegment>& kept,
    const std::vector<geometry::CurveSegment>& omitted,const geometry::GeometryTolerance& tolerance,
    const std::vector<std::vector<geometry::CurveSegment>>& loops={},
    const std::vector<base::EntityId>& sourceIds={})
{
    if(omitted.empty())return true;
    const double epsilon=tolerance.modelLinearMm,joinTolerance=tolerance.interactiveJoinMm;
    std::vector<std::vector<geometry::CurvePoint>> retained;
    modeling::SnapScene closedScene;base::DeterministicIdGenerator ids{81291};
    for(std::size_t i=0;i<kept.size();++i){
        const auto& curve=kept[i];
        if(!WithinSamplingBudget(curve))return false;
        auto points=geometry::SampleCurve(curve,joinTolerance*.125,16384);
        if(points.size()>=16384)return false;
        retained.push_back(std::move(points));
        const auto owner=i<sourceIds.size()?sourceIds[i]:ids.NextTyped<base::IdKind::Entity>();
        closedScene.curves.push_back({owner,ids.NextTyped<base::IdKind::Segment>(),curve});
    }
    if(retained.empty())return false;
    std::vector<std::vector<geometry::Vector3>> boundaries;
    if(loops.empty()){
        for(const auto& boundary:app::DetectSpatialBoundaries(closedScene,tolerance))boundaries.push_back(boundary.sampled);
    }else{
        // Keep each candidate's closed outline. Flattening adjacent faces into
        // one graph creates degree-three vertices and loses their loops.
        for(const auto& loop:loops)if(geometry::SegmentsFormClosedLoop(loop,tolerance))
            boundaries.push_back(geometry::SampleChain(loop,joinTolerance*.125));
    }
    struct Outline {geometry::PlanarFrame frame;std::vector<geometry::Point2> polygon;};
    std::vector<Outline> outlines;
    for(auto boundary:boundaries){
        geometry::RemoveClosingDuplicate(boundary,epsilon);
        auto fit=geometry::FitPlane(boundary);if(!fit.valid)continue;
        geometry::Vector3 area{};for(std::size_t i=0;i<boundary.size();++i)
            area=area+geometry::Cross(boundary[i]-fit.origin,boundary[(i+1)%boundary.size()]-fit.origin);
        if(area.LengthSquared()<1e-20)continue;
        fit.normal=geometry::Normalized(area);const auto frame=geometry::MakeFrame(fit);
        auto polygon=geometry::ProjectToFrame(boundary,frame);
        if(geometry::HasSelfIntersection(polygon,epsilon))continue;
        outlines.push_back({frame,std::move(polygon)});
    }
    const auto exterior=[&](const auto& points){
        if(outlines.empty())return false;
        const auto allowed=[&](geometry::Vector3 point){
            bool covered=false;
            for(const auto& line:retained)for(std::size_t j=1;j<line.size();++j)
                covered=covered||ChordDistance(point,line[j-1].position,line[j].position)<=joinTolerance*.75;
            if(covered)return true;
            for(const auto& outline:outlines)
                if(geometry::ContainsPoint(outline.polygon,geometry::ProjectToFrame({point},outline.frame).front()))return false;
            return true;
        };
        for(const auto& point:points)if(!allowed(point.position))return false;
        // Partition EVERY sampled chord at polygon contacts. Endpoint or
        // quarter-point tests alone miss a long divider crossing a narrow
        // outline between samples. Collinear overlaps add both endpoints.
        for(std::size_t j=1;j<points.size();++j){
            const auto a=points[j-1].position,b=points[j].position;
            std::vector<double> cuts{0,1};
            for(const auto& outline:outlines){
                const auto flat=geometry::ProjectToFrame({a,b},outline.frame);
                const double dx=flat[1].u-flat[0].u,dy=flat[1].v-flat[0].v,d2=dx*dx+dy*dy;
                if(d2<=epsilon*epsilon)continue;
                for(std::size_t k=0;k<outline.polygon.size();++k){
                    const auto p=outline.polygon[k],q=outline.polygon[(k+1)%outline.polygon.size()];
                    const double ex=q.u-p.u,ey=q.v-p.v,px=p.u-flat[0].u,py=p.v-flat[0].v;
                    const double den=dx*ey-dy*ex;
                    if(std::abs(den)>std::numeric_limits<double>::epsilon()*std::sqrt(d2*(ex*ex+ey*ey))*16){
                        const double t=(px*ey-py*ex)/den,s=(px*dy-py*dx)/den;
                        if(t>=0&&t<=1&&s>=0&&s<=1)cuts.push_back(t);
                    }else if(std::abs(px*dy-py*dx)<=epsilon*std::sqrt(d2)){
                        cuts.push_back(std::clamp((px*dx+py*dy)/d2,0.,1.));
                        cuts.push_back(std::clamp(((q.u-flat[0].u)*dx+(q.v-flat[0].v)*dy)/d2,0.,1.));
                    }
                }
            }
            std::sort(cuts.begin(),cuts.end());
            for(std::size_t k=1;k<cuts.size();++k)
                if(!allowed(a+(b-a)*((cuts[k-1]+cuts[k])*.5)))return false;
        }
        return true;
    };
    for(const auto& curve:omitted){
        if(!WithinSamplingBudget(curve))return false;
        const auto points=geometry::SampleCurve(curve,joinTolerance*.125,16384);
        if(points.size()>=16384)return false;
        bool covered=true;for(std::size_t j=1;j<points.size();++j)
            covered=covered&&CoveredChord(curve,points[j-1].parameter,points[j].parameter,retained,joinTolerance);
        if(!covered&&!exterior(points)){
            return false;
        }
    }
    return true;
}

std::vector<std::vector<geometry::CurveSegment>> NetworkBoundaryLoops(const app::SurfaceNetworkPlan& network)
{
    std::vector<std::vector<geometry::CurveSegment>> loops;
    for(const auto& table:network.tables){
        std::vector<geometry::CurveSegment> outer;
        for(const auto& row:table.rows){
            if(row.role==modeling::ChainRole::HoleBoundary)loops.push_back(row.segments);
            else if(row.role==modeling::ChainRole::OuterBoundary||row.role==modeling::ChainRole::BoundarySide)
                outer.insert(outer.end(),row.segments.begin(),row.segments.end());
        }
        if(!outer.empty())loops.push_back(std::move(outer));
    }
    return loops;
}

bool NetworkBoundaryHasGap(const app::SurfaceNetworkPlan& network,double epsilon)
{
    for(const auto& loop:NetworkBoundaryLoops(network))
        for(std::size_t i=0;i<loop.size();++i)
            if(geometry::Distance(loop[i].EndPoint(),loop[(i+1)%loop.size()].StartPoint())>epsilon)return true;
    return false;
}

bool NetworkOmissionsAllowed(const app::SurfaceNetworkPlan& network,const geometry::GeometryTolerance& tolerance)
{
    const auto loops=NetworkBoundaryLoops(network);
    std::vector<geometry::CurveSegment> kept,discarded;
    for(const auto& loop:loops)kept.insert(kept.end(),loop.begin(),loop.end());
    for(const auto& selection:network.unusedSegments)
        discarded.insert(discarded.end(),selection.segments.begin(),selection.segments.end());
    return OmittedInputsAllowed(kept,discarded,tolerance,loops);
}

bool DiscardsEnclosingWire(const app::SurfaceNetworkPlan& network, const modeling::SnapScene& scene,
    const geometry::GeometryTolerance& tolerance)
{
    if (network.unusedSegments.empty()) return false;
    const auto boundaries = NetworkBoundaryLoops(network);
    auto exact = tolerance;
    exact.interactiveJoinMm = exact.modelLinearMm;
    std::set<base::EntityId> inspected;
    for (const auto& omitted : network.unusedSegments) {
        if (!inspected.insert(omitted.sourceWireId).second) continue;
        modeling::SnapScene source;
        for (const auto& curve : scene.curves)
            if (curve.entityId == omitted.sourceWireId) source.curves.push_back(curve);
        if (source.curves.size() < 2 || !std::all_of(source.curves.begin(), source.curves.end(), [](const auto& curve) {
                return WithinSamplingBudget(curve.segment);
            })) continue;
        const auto closed = app::DetectSpatialBoundaries(source, exact);
        if (closed.size() != 1 || closed.front().segments.size() != source.curves.size()) continue;
        auto outline = closed.front().sampled;
        geometry::RemoveClosingDuplicate(outline, exact.modelLinearMm);
        const auto fit = geometry::FitPlane(outline);
        if (!fit.valid || fit.maximumDeviationMm > exact.modelLinearMm) continue;
        const auto frame = geometry::MakeFrame(fit);
        const auto polygon = geometry::ProjectToFrame(outline, frame);
        if (geometry::HasSelfIntersection(polygon, exact.modelLinearMm)) continue;
        for (const auto& boundary : boundaries) {
            const auto points = geometry::SampleChain(boundary, tolerance.interactiveJoinMm * .125);
            double low = 0, high = 0;
            for (const auto point : points) {
                const double height = geometry::Dot(point - fit.origin, fit.normal);
                low = std::min(low, height);
                high = std::max(high, height);
            }
            const double deviation = std::max(high, -low);
            if (deviation > tolerance.interactiveJoinMm
                || !(deviation <= exact.modelLinearMm
                    || (low < -exact.modelLinearMm && high > exact.modelLinearMm))) continue;
            const auto projected = geometry::ProjectToFrame(points, frame);
            if (!projected.empty() && std::all_of(projected.begin(), projected.end(), [&](const auto point) {
                    return geometry::ContainsPoint(polygon, point);
                })) return true;
        }
    }
    return false;
}

app::LoopFacePlan NetworkDisplayPlan(const std::vector<modeling::GuideTable>& tables,
    const geometry::GeometryTolerance& tolerance,bool notch,std::size_t unused)
{
    app::LoopFacePlan plan;
    for (const auto& table : tables) {
        app::LoopFace face;
        face.method = table.method == modeling::GuideSurfaceMethod::PlanarBoundary ? app::LoopFaceMethod::Planar
            : table.method == modeling::GuideSurfaceMethod::FourEdgePatch ? app::LoopFaceMethod::FourEdge
            : app::LoopFaceMethod::BoundaryFill;
        face.sideCount = std::count_if(table.rows.begin(),table.rows.end(),[](const auto& row){return row.role!=modeling::ChainRole::SourceSurface;});
        for (const auto& row : table.rows)
            face.previewLines.push_back(geometry::SampleChain(row.segments, tolerance.interactiveJoinMm*0.5));
        plan.faces.push_back(std::move(face));
    }
    plan.summaryJa = "接続区画 " + std::to_string(plan.faces.size()) + "。元の線の区間を使い、線を変更しません";
    const bool refilled=std::any_of(tables.begin(),tables.end(),[](const auto& table){
        return table.method!=modeling::GuideSurfaceMethod::PlanarBoundary
            &&std::none_of(table.rows.begin(),table.rows.end(),[](const auto& row){return row.role==modeling::ChainRole::SourceSurface;});
    });
    if(refilled)plan.summaryJa+="。新しく張る曲面は近似";
    std::size_t holeCount=0;for(const auto& table:tables)for(const auto& row:table.rows)holeCount+=row.role==modeling::ChainRole::HoleBoundary;
    if(holeCount)plan.summaryJa+="。穴 "+std::to_string(holeCount)+"個";
    for(const auto& table:tables)for(const auto& row:table.rows)
        if(row.role==modeling::ChainRole::SourceSurface&&!row.sourceLabels.empty())
            plan.summaryJa+="。切り出しでは元の面「"+row.sourceLabels.front()+"」の形を保持";
    if(notch)plan.summaryJa+="。面の境界に接する輪郭を切り欠きとして保持";
    if (unused)
        plan.summaryJa += "。輪に使わない区間 " + std::to_string(unused) + "（元の線は保持）";
    return plan;
}

bool NetworkHasOpenings(const std::vector<modeling::GuideTable>& tables)
{
    return std::any_of(tables.begin(),tables.end(),[](const auto& table){
        return std::any_of(table.rows.begin(),table.rows.end(),
            [](const auto& row){return row.role==modeling::ChainRole::HoleBoundary;});
    });
}

// Work on exact original curve values. A duplicate and a dangling overlap tail
// must not turn an otherwise closed window into a branched chain. This does not
// join near endpoints, refit splines, edit source wires, or raise the cycle limit.
std::vector<kachakacha::v2::app::RoleWire> ClosedBoundaryInputs(
    const std::vector<kachakacha::v2::app::RoleWire>& source,const geometry::GeometryTolerance& tolerance,std::size_t& omitted)
{
    using namespace kachakacha::v2;
    const double epsilon=tolerance.modelLinearMm,joinTolerance=tolerance.interactiveJoinMm;
    struct Input {base::EntityId id;geometry::CurveSegment curve;};
    std::vector<Input> unique;
    for(const auto& wire:source)for(const auto& curve:wire.segments){
        const bool duplicate=std::any_of(unique.begin(),unique.end(),[&](const auto& prior){
            return SameInterval(curve,prior.curve,epsilon,joinTolerance);
        });
        if(duplicate)++omitted;else unique.push_back({wire.id,curve});
    }
    app::LoopGraph graph(epsilon);std::vector<app::LoopEdge> edges;
    for(std::size_t i=0;i<unique.size();++i){
        app::LoopEdge edge;edge.selection=i;edge.from=graph.NodeOf(unique[i].curve.StartPoint());
        edge.to=graph.NodeOf(unique[i].curve.EndPoint());edges.push_back(edge);
    }
    app::PruneDeadEnds(edges,graph.NodeCount());
    const bool branches=std::any_of(edges.begin(),edges.end(),[](const auto& edge){return !edge.alive;});
    if(branches){
        std::vector<geometry::CurveSegment> kept,discarded;
        std::vector<base::EntityId> owners;
        for(std::size_t i=0;i<unique.size();++i){
            (edges[i].alive?kept:discarded).push_back(unique[i].curve);
            if(edges[i].alive)owners.push_back(unique[i].id);
        }
        if(!OmittedInputsAllowed(kept,discarded,tolerance,{},owners))return {};
    }
    std::vector<app::RoleWire> result;
    for(const auto& wire:source){
        app::RoleWire kept;kept.id=wire.id;
        for(std::size_t i=0;i<unique.size();++i)if(unique[i].id==wire.id){
            if(edges[i].alive)kept.segments.push_back(unique[i].curve);else ++omitted;
        }
        if(!kept.segments.empty())result.push_back(std::move(kept));
    }
    // Do not discard an entire input (for example a still-open outer boundary
    // alongside a closed window). Leave it to the normal gap/intersection UI.
    return result.size()==source.size()?result:std::vector<app::RoleWire>{};
}

// A window touching the outer edge is a notch. Resolve its actual 3D contacts
// on temporary intervals, then exclude the independently closed window region.
// Degree-two runs are kept together: the bounded cycle solver sees junctions,
// not every sampling/spline interval. No source entity is split or moved.
app::SurfaceNetworkPlan IndependentPlanarHoles(const std::vector<app::RoleWire>& wires,
    const geometry::GeometryTolerance& tolerance);
// 接触網の出自、閉路基底、穴の所属を一貫して検証するため処理順をまとめる。
app::SurfaceNetworkPlan SelectedNotches(const std::vector<app::RoleWire>& source,
    const geometry::GeometryTolerance& tolerance, bool& missingOpeningBoundary)
{
    struct Run {std::vector<geometry::CurveSegment> curves;std::vector<base::EntityId> ids;};
    std::vector<modeling::SnapCurve> original;
    for(const auto& wire:source)for(const auto& curve:wire.segments){
        if(!WithinSamplingBudget(curve))return {};
        bool same=false;
        for(const auto& prior:original)same=same||SameInterval(curve,prior.segment,tolerance.modelLinearMm,tolerance.interactiveJoinMm);
        if(!same)original.push_back({wire.id,{},curve});
    }
    // The independent closed-loop path handles ordinary holes and nested islands.
    // This fallback is reserved for a real contact with another contour.
    if(original.size()>128)return {};
    auto exact=tolerance;exact.interactiveJoinMm=exact.modelLinearMm;
    bool contact=false;
    for(std::size_t i=0;i<original.size()&&!contact;++i)for(std::size_t j=i+1;j<original.size()&&!contact;++j)
        for(const auto& hit:geometry::IntersectCurves(original[i].segment,original[j].segment,exact))
            contact=contact||((hit.firstParameter>1e-6&&hit.firstParameter<1.-1e-6)
                ||(hit.secondParameter>1e-6&&hit.secondParameter<1.-1e-6));
    if(!contact)return {};
    const auto runs=[&](const std::vector<modeling::SnapCurve>& curves,bool requireCovered) {
        app::LoopGraph graph(tolerance.modelLinearMm);std::vector<app::LoopEdge> edges;
        for(std::size_t i=0;i<curves.size();++i)edges.push_back(app::MakeLoopEdge(i,{curves[i].segment},graph));
        app::PruneDeadEnds(edges,graph.NodeCount());
        std::vector<std::vector<std::size_t>> at(graph.NodeCount());
        std::vector<std::vector<geometry::CurvePoint>> retained;
        for(std::size_t i=0;i<edges.size();++i)if(edges[i].alive){
            at[edges[i].from].push_back(i);at[edges[i].to].push_back(i);
            auto samples=geometry::SampleCurve(curves[i].segment,tolerance.interactiveJoinMm*.125,16384);
            if(samples.size()>=16384)return std::vector<Run>{};
            retained.push_back(std::move(samples));
        }
        std::vector<bool> used(edges.size());std::vector<Run> result;
        const auto walk=[&](std::size_t start,std::size_t node){
            Run run;auto edge=start;
            while(!used[edge]){
                used[edge]=true;auto curve=curves[edge].segment;const bool forward=edges[edge].from==node;
                if(!forward){const auto reverse=geometry::ReverseCurve(curve);if(!reverse.HasValue())return;curve=reverse.Value();}
                run.curves.push_back(curve);if(std::find(run.ids.begin(),run.ids.end(),curves[edge].entityId)==run.ids.end())run.ids.push_back(curves[edge].entityId);
                node=forward?edges[edge].to:edges[edge].from;
                if(at[node].size()!=2)break;
                edge=at[node][0]==edge?at[node][1]:at[node][0];
            }
            if(!run.curves.empty())result.push_back(std::move(run));
        };
        for(std::size_t node=0;node<at.size();++node)if(at[node].size()!=2)
            for(const auto edge:at[node])if(!used[edge])walk(edge,node);
        for(std::size_t edge=0;edge<edges.size();++edge)if(edges[edge].alive&&!used[edge])walk(edge,edges[edge].from);
        if(requireCovered){
            if(result.size()>24)return std::vector<Run>{};
            app::LoopGraph compact(tolerance.modelLinearMm);std::vector<app::LoopEdge> compactEdges;
            for(std::size_t i=0;i<result.size();++i)compactEdges.push_back(app::MakeLoopEdge(i,result[i].curves,compact));
            auto cycles=app::FindLoopCycles(compactEdges);
            if(cycles.empty()||cycles.size()>=20000)return std::vector<Run>{};
            const auto outer=std::max_element(cycles.begin(),cycles.end(),[&](const auto& a,const auto& b){return app::EnclosedArea(compactEdges,a)<app::EnclosedArea(compactEdges,b);});
            const auto ring=app::CycleRing(compactEdges,*outer);auto plane=geometry::FitPlane(ring);
            geometry::Vector3 area{};for(std::size_t i=0;i<ring.size();++i)area=area+geometry::Cross(ring[i],ring[(i+1)%ring.size()]);
            if(!plane.valid||area.LengthSquared()<1e-20)return std::vector<Run>{};
            plane.normal=geometry::Normalized(area);const auto frame=geometry::MakeFrame(plane);
            const double infinity=std::numeric_limits<double>::infinity();
            geometry::Vector3 minimum{infinity,infinity,infinity},maximum{-infinity,-infinity,-infinity};
            for(std::size_t i=0;i<edges.size();++i)if(edges[i].alive){const auto box=ContainingBox(curves[i].segment);
                minimum={std::min(minimum.x,box.first.x),std::min(minimum.y,box.first.y),std::min(minimum.z,box.first.z)};
                maximum={std::max(maximum.x,box.second.x),std::max(maximum.y,box.second.y),std::max(maximum.z,box.second.z)};}
            std::vector<std::vector<geometry::Point2>> polygons;
            for(const auto& cycle:cycles)if(app::EnclosedArea(compactEdges,cycle)>tolerance.modelLinearMm*tolerance.modelLinearMm)
                polygons.push_back(geometry::ProjectToFrame(app::CycleRing(compactEdges,cycle),frame));
            for(std::size_t i=0;i<edges.size();++i)if(!edges[i].alive){
                const auto& curve=curves[i].segment;
                const auto box=ContainingBox(curve);const auto eps=tolerance.modelLinearMm;
                if(box.second.x<minimum.x-eps||box.first.x>maximum.x+eps||box.second.y<minimum.y-eps
                    ||box.first.y>maximum.y+eps||box.second.z<minimum.z-eps||box.first.z>maximum.z+eps)continue;
                const auto points=geometry::SampleCurve(curve,tolerance.interactiveJoinMm*.125,16384);
                if(points.size()>=16384)return std::vector<Run>{};
                bool covered=true;for(std::size_t j=1;j<points.size();++j)
                    covered=covered&&CoveredChord(curve,points[j-1].parameter,points[j].parameter,retained,tolerance.interactiveJoinMm);
                if(covered)continue;
                // Only exterior tails may be ignored. An open inner window or
                // divider is an error, even when a surrounding loop is closed.
                std::vector<geometry::Vector3> clipped;
                for(const auto& point:points)clipped.push_back(curve.Evaluate(std::clamp(point.parameter,1e-5,1.-1e-5)));
                const auto flat=geometry::ProjectToFrame(clipped,frame);
                for(const auto& polygon:polygons)
                    if(std::any_of(flat.begin(),flat.end(),[&](const auto& p){return geometry::ContainsPoint(polygon,p);})
                        ||geometry::LoopsIntersect(flat,polygon,tolerance.modelLinearMm))return std::vector<Run>{};
            }
        }
        return result;
    };
    std::vector<Run> windows;
    for(const auto& run:runs(original,false))if(geometry::SegmentsFormClosedLoop(run.curves,tolerance))windows.push_back(run);
    if(windows.empty())return {};
    const auto split=app::detail::SplitProfileNetwork(original,exact);
    std::vector<modeling::SnapCurve> unique;
    for(const auto& curve:split){
        bool duplicate=false;for(const auto& prior:unique)
            duplicate=duplicate||SameInterval(curve.segment,prior.segment,exact.modelLinearMm,exact.modelLinearMm);
        if(!duplicate)unique.push_back(curve);
    }
    const auto chains=runs(unique,true);
    if(chains.empty()||chains.size()>24)return {};
    app::LoopGraph graph(exact.modelLinearMm);std::vector<app::LoopEdge> edges;
    for(std::size_t i=0;i<chains.size();++i)edges.push_back(app::MakeLoopEdge(i,chains[i].curves,graph));
    auto cycles=app::FindLoopCycles(edges);
    if(cycles.empty()||cycles.size()>=20000)return {};
    std::stable_sort(cycles.begin(),cycles.end(),[&](const auto& a,const auto& b){return app::EnclosedArea(edges,a)<app::EnclosedArea(edges,b);});
    const auto enclosingRing=app::CycleRing(edges,cycles.back());auto plane=geometry::FitPlane(enclosingRing);
    geometry::Vector3 area{};for(std::size_t i=0;i<enclosingRing.size();++i)area=area+geometry::Cross(enclosingRing[i],enclosingRing[(i+1)%enclosingRing.size()]);
    if(!plane.valid||area.LengthSquared()<1e-20)return {};
    plane.normal=geometry::Normalized(area);const auto frame=geometry::MakeFrame(plane);
    const auto includes=[&](const auto& polygon,const geometry::Point2& p){
        if(geometry::ContainsPoint(polygon,p))return true;
        for(std::size_t j=0;j<polygon.size();++j){const auto a=polygon[j],b=polygon[(j+1)%polygon.size()];
            const double u=b.u-a.u,v=b.v-a.v,d=u*u+v*v;
            const double t=d>0?std::clamp(((p.u-a.u)*u+(p.v-a.v)*v)/d,0.,1.):0.;
            if(std::hypot(p.u-a.u-t*u,p.v-a.v-t*v)<=tolerance.interactiveJoinMm*.25)return true;}
        return false;
    };
    std::vector<std::vector<geometry::Point2>> windowPolygons;
    for(const auto& w:windows)windowPolygons.push_back(geometry::ProjectToFrame(geometry::SampleChain(w.curves,tolerance.interactiveJoinMm*.125),frame));
    std::vector<bool> isWindow(windows.size());
    bool hasIndependentLoop = false;
    for(std::size_t i=0;i<windows.size();++i){
        bool touches=false;
        for(const auto& own:windows[i].curves)for(const auto& other:original){
            if(std::any_of(windows[i].curves.begin(),windows[i].curves.end(),[&](const auto& c){return SameInterval(c,other.segment,exact.modelLinearMm,exact.modelLinearMm);}))continue;
            for(const auto& hit:geometry::IntersectCurves(own,other.segment,exact))
                touches=touches||(hit.firstParameter>1e-6&&hit.firstParameter<1.-1e-6)||(hit.secondParameter>1e-6&&hit.secondParameter<1.-1e-6);
        }
        // Independent holes and islands are classified together by the existing
        // containment tree below; only touching contours are subtracted here.
        if(!touches){hasIndependentLoop=true;continue;}
        app::ProfileRegion region;region.plane=plane;region.frame=frame;region.outer.planar=windowPolygons[i];
        for(const auto& p:windowPolygons[i])region.outer.sampled.push_back(frame.origin+frame.uDirection*p.u+frame.vDirection*p.v);
        const auto interior=geometry::ProjectToFrame({app::ProfileRegionInterior(region)},frame).front();
        const double size=std::abs(geometry::SignedArea(windowPolygons[i]));
        bool surroundsAnother=false;
        for(std::size_t j=0;j<windows.size();++j)if(i!=j&&size>std::abs(geometry::SignedArea(windowPolygons[j])))
            surroundsAnother=surroundsAnother||std::any_of(windowPolygons[j].begin(),windowPolygons[j].end(),[&](const auto& p){return includes(windowPolygons[i],p);});
        if(surroundsAnother)continue;
        for(const auto& cycle:cycles){const auto polygon=geometry::ProjectToFrame(app::CycleRing(edges,cycle),frame);
            if(std::abs(geometry::SignedArea(polygon))>size+tolerance.modelLinearMm&&includes(polygon,interior))isWindow[i]=true;}
    }
    const auto inExcludedOpening = [&](const std::vector<geometry::Vector3>& points) {
        if (points.empty()) return false;
        const auto flat = geometry::ProjectToFrame(points, frame);
        for (std::size_t i = 0; i < windows.size(); ++i)
            if (isWindow[i] && std::all_of(flat.begin(), flat.end(), [&](const auto& point) {
                return includes(windowPolygons[i], point);
            })) return true;
        return false;
    };
    std::vector<std::vector<bool>> basis(chains.size());
    std::vector<bool> materialEdges(chains.size());
    bool adjacentMaterial = false;
    app::SurfaceNetworkPlan result;bool removedWindow=false;
    for(const auto& cycle:cycles){
        modeling::GuideTableRow row;
        for(std::size_t j=0;j<cycle.edges.size();++j){
            const auto& run=chains[cycle.edges[j]];auto curves=run.curves;
            if(!cycle.forward[j]){std::reverse(curves.begin(),curves.end());for(auto& c:curves){
                const auto reversed=geometry::ReverseCurve(c);if(!reversed.HasValue())return {};c=reversed.Value();}}
            row.segments.insert(row.segments.end(),curves.begin(),curves.end());
            for(const auto id:run.ids)if(std::find(row.sourceWireIds.begin(),row.sourceWireIds.end(),id)==row.sourceWireIds.end()){
                row.sourceWireIds.push_back(id);row.sourceLabels.push_back("選択境界");}
        }
        for(std::size_t i=0;i<row.segments.size();++i)
            if(geometry::Distance(row.segments[i].EndPoint(),row.segments[(i+1)%row.segments.size()].StartPoint())>exact.modelLinearMm)return {};
        // Keep the original interval boundaries even on a straight run. The
        // adopted face stores a UUID and parameter range for each source
        // segment; a merged interval may span two sources and cannot be saved.
        const auto points=geometry::SampleChain(row.segments,tolerance.interactiveJoinMm*.125);
        const auto fit=geometry::FitPlane(points);if(!fit.valid)continue;
        modeling::GuideTable table;
        table.method=fit.maximumDeviationMm<=exact.modelLinearMm?modeling::GuideSurfaceMethod::PlanarBoundary:modeling::GuideSurfaceMethod::BoundaryFill;
        row.role=table.method==modeling::GuideSurfaceMethod::PlanarBoundary?modeling::ChainRole::OuterBoundary:modeling::ChainRole::BoundarySide;
        table.rows.push_back(row);
        const auto request=modeling::ToGuideSurfaceRequest(table,tolerance);
        if(!request.HasValue()||!modeling::AnalyzeGuideSurfaceRequest(request.Value(),tolerance).HasValue())continue;
        std::vector<bool> mask(chains.size());for(const auto at:cycle.edges)mask[at]=!mask[at];
        bool independent=false;
        for(std::size_t i=0;i<mask.size();++i)if(mask[i]){
            if(basis[i].empty()){basis[i]=mask;independent=true;break;}
            for(std::size_t j=i;j<mask.size();++j)mask[j]=mask[j]!=basis[i][j];
        }
        if(!independent)continue;
        if(inExcludedOpening(points)){removedWindow=true;continue;}
        for (const auto edge : cycle.edges) {
            adjacentMaterial = adjacentMaterial || materialEdges[edge];
            materialEdges[edge] = true;
        }
        result.tables.push_back(std::move(table));
    }
    // The contact solver already split adjacent material and removed the void.
    // Treating those adjacent boundaries as fresh input recreates the void as a face.
    if(removedWindow&&result.tables.size()>1&&(!adjacentMaterial||hasIndependentLoop)){
        base::DeterministicIdGenerator ids{81286};std::vector<app::RoleWire> loops;
        std::vector<std::pair<base::EntityId,std::vector<base::EntityId>>> sources;
        for(const auto& table:result.tables){
            app::RoleWire loop;loop.id=ids.NextTyped<base::IdKind::Entity>();std::vector<base::EntityId> input;
            for(const auto& row:table.rows){loop.segments.insert(loop.segments.end(),row.segments.begin(),row.segments.end());
                for(const auto id:row.sourceWireIds)if(std::find(input.begin(),input.end(),id)==input.end())input.push_back(id);}
            sources.push_back({loop.id,input});loops.push_back(std::move(loop));
        }
        auto grouped=IndependentPlanarHoles(loops,exact);
        if(grouped.tables.empty())grouped=app::PlanSurfaceNetwork(loops,exact);
        std::erase_if(grouped.tables, [&](const auto& table) {
            std::vector<geometry::Vector3> outline;
            for (const auto& row : table.rows) {
                if (row.role != modeling::ChainRole::OuterBoundary && row.role != modeling::ChainRole::BoundarySide) continue;
                const auto points = geometry::SampleChain(row.segments, tolerance.interactiveJoinMm * .125);
                outline.insert(outline.end(), points.begin(), points.end());
            }
            return inExcludedOpening(outline);
        });
        if(grouped.tables.empty())return {};
        for(auto& table:grouped.tables)for(auto& row:table.rows){
            std::vector<base::EntityId> restored;
            for(const auto key:row.sourceWireIds)for(const auto& entry:sources)if(entry.first==key)
                for(const auto id:entry.second)if(std::find(restored.begin(),restored.end(),id)==restored.end())restored.push_back(id);
            if(restored.empty())return {};
            row.sourceWireIds=std::move(restored);row.sourceLabels.assign(row.sourceWireIds.size(),"選択境界");
        }
        result=std::move(grouped);
    }
    if (!removedWindow || result.tables.empty()) return {};
    for (std::size_t i = 0; i < windows.size(); ++i) {
        if (!isWindow[i]) continue;
        const auto& ids = windows[i].ids;
        const bool retained = std::any_of(result.tables.begin(), result.tables.end(), [&](const auto& table) {
            return std::any_of(table.rows.begin(), table.rows.end(), [&](const auto& row) {
                return std::any_of(row.sourceWireIds.begin(), row.sourceWireIds.end(), [&](const auto& id) {
                    return std::find(ids.begin(), ids.end(), id) != ids.end();
                });
            });
        });
        // Removing a void from the cycle basis does not guarantee that the
        // remaining material boundaries actually include the selected opening.
        if (!retained) {
            missingOpeningBoundary = true;
            return {};
        }
    }
    return result;
}

app::SurfaceNetworkPlan IndependentPlanarHoles(const std::vector<app::RoleWire>& wires,
    const geometry::GeometryTolerance& tolerance)
{
    modeling::SnapScene scene; base::DeterministicIdGenerator ids{81927};
    for(const auto& wire:wires)for(const auto& curve:wire.segments)
        scene.curves.push_back({wire.id,ids.NextTyped<base::IdKind::Segment>(),curve});
    auto exact=tolerance;exact.interactiveJoinMm=exact.modelLinearMm;
    const auto boundaries=app::DetectSpatialBoundaries(scene,exact);
    if(boundaries.size()<2)return {};
    std::vector<geometry::Vector3> points;
    for(const auto& b:boundaries)points.insert(points.end(),b.sampled.begin(),b.sampled.end());
    const auto fit=geometry::FitPlane(points);
    if(!fit.valid||fit.maximumDeviationMm>exact.modelLinearMm)return {};
    // Nesting applies only to disjoint contours. A circle crossing an outer
    // edge is a notch; classifying it here can select the circle alone and
    // silently omit an outer outline made from separate wires.
    for(std::size_t a=0;a<boundaries.size();++a)for(std::size_t b=a+1;b<boundaries.size();++b)
        for(const auto& first:boundaries[a].segments)for(const auto& second:boundaries[b].segments)
            if(!geometry::IntersectCurves(first,second,exact).empty())return {};
    // All selected intervals must belong to a closed boundary. In particular,
    // never accept just the outer rectangle while an inner contour is open.
    for(const auto& c:scene.curves){
        bool used=false;for(const auto& b:boundaries)for(const auto& curve:b.segments)
            used=used||SameInterval(c.segment,curve,exact.modelLinearMm,exact.modelLinearMm);
        if(!used)return {};
    }
    app::SurfaceNetworkPlan result;
    for(const auto& region:app::DetectProfileRegions(scene,exact)){
        modeling::GuideTable table;table.method=modeling::GuideSurfaceMethod::PlanarBoundary;
        const auto append=[&](const auto& boundary,modeling::ChainRole role){
            modeling::GuideTableRow row;row.role=role;row.segments=boundary.segments;
            row.sourceWireIds=boundary.entityIds;row.sourceLabels.assign(row.sourceWireIds.size(),"選択境界");
            table.rows.push_back(std::move(row));
        };
        append(region.outer,modeling::ChainRole::OuterBoundary);
        for(const auto& hole:region.holes)append(hole,modeling::ChainRole::HoleBoundary);
        result.tables.push_back(std::move(table));
    }
    return result;
}

bool HasOpenInnerBoundary(const std::vector<app::RoleWire>& prepared,
    const std::vector<bool>& anchoredArcs, const geometry::GeometryTolerance& tolerance)
{
    modeling::SnapScene scene;
    base::DeterministicIdGenerator ids{81927};
    for (const auto& wire : prepared) for (const auto& curve : wire.segments)
        scene.curves.push_back({wire.id, ids.NextTyped<base::IdKind::Segment>(), curve});
    auto exact = tolerance;
    exact.interactiveJoinMm = exact.modelLinearMm;
    std::vector<geometry::CurveSegment> kept, omitted;
    std::vector<std::vector<geometry::CurveSegment>> loops;
    for (const auto& boundary : app::DetectSpatialBoundaries(scene, exact)) {
        loops.push_back(boundary.segments);
        kept.insert(kept.end(), boundary.segments.begin(), boundary.segments.end());
    }
    if (kept.empty()) return false;
    // Require an original coplanar arc inside the enclosing loop. This
    // projection alone is not evidence that an offset work layer is a hole.
    for (std::size_t i = 0; i < scene.curves.size(); ++i) {
        const auto& curve = scene.curves[i].segment;
        if (anchoredArcs[i] && std::none_of(kept.begin(), kept.end(), [&](const auto& boundary) {
                return SameInterval(curve, boundary, exact.modelLinearMm, exact.modelLinearMm);
            })) omitted.push_back(curve);
    }
    return !OmittedInputsAllowed(kept, omitted, tolerance, loops);
}

app::SurfaceNetworkPlan PlanarHoleWithAlignedBoundaries(const std::vector<app::RoleWire>& wires,
    const geometry::GeometryTolerance& tolerance, double& maximumMovement, bool& openInner)
{
    std::vector<const geometry::CurveSegment*> curves;
    for (const auto& wire : wires)
        for (const auto& curve : wire.segments) curves.push_back(&curve);
    for (const auto* reference : app::detail::PlanarBoundaryReferenceArcs(curves)) {
        auto alignment = app::detail::ProjectPlanarBoundaryEnds(curves, *reference, tolerance);
        if (!alignment) continue;
        if (alignment->maximumMovementMm <= tolerance.modelLinearMm && !alignment->repairsGap) continue;
        auto prepared = wires;
        std::size_t index = 0;
        for (auto& wire : prepared) for (auto& curve : wire.segments) {
            curve = alignment->curves[index++];
        }
        if (!alignment->closesAllEnds) {
            if (!openInner && alignment->maximumMovementMm > tolerance.modelLinearMm)
                openInner = HasOpenInnerBoundary(prepared, alignment->anchoredArcs, tolerance);
            continue;
        }
        auto plan = IndependentPlanarHoles(prepared, tolerance);
        if (plan.tables.size() != 1 || plan.tables.front().rows.size() < 2) continue;
        const auto canAlign = [&](const auto& row) {
            app::detail::PlanarAlignmentLoop loop;
            for (const auto& curve : row.segments) {
                const auto match = std::find_if(alignment->curves.begin(), alignment->curves.end(),
                    [&](const auto& aligned) {
                        return SameInterval(curve, aligned, tolerance.modelLinearMm, tolerance.modelLinearMm);
                    });
                if (match == alignment->curves.end()) return false;
                loop.Include(*alignment, std::distance(alignment->curves.begin(), match));
            }
            return loop.CanAlign(row.role == modeling::ChainRole::OuterBoundary,
                alignment->repairsGap, tolerance.modelLinearMm);
        };
        const auto& rows = plan.tables.front().rows;
        if (!std::all_of(rows.begin(), rows.end(), canAlign)) continue;
        maximumMovement = alignment->maximumMovementMm;
        return plan;
    }
    return {};
}

app::SurfaceNetworkPlan ContactComponentPlan(const std::vector<app::RoleWire>& wires,
    const geometry::GeometryTolerance& tolerance,std::vector<modeling::GuideTableSelection>& unused,
    bool& missingOpeningBoundary)
{
    // Resolve contacts within their own connected group, before combining it
    // with independent holes. Otherwise unrelated holes exhaust the contact
    // solver's bounded interval budget and the outer skin can be lost.
    auto plan=SelectedNotches(wires,tolerance,missingOpeningBoundary);
    if (missingOpeningBoundary) return {};
    if(plan.tables.empty())return app::PlanSurfaceNetwork(wires,tolerance);
    // Only proven exterior/overlapping remainders may be omitted. Keep them in
    // the final diagnostic list; an open inner boundary remains a refusal.
    if(!NetworkOmissionsAllowed(plan,tolerance))return {};
    unused.insert(unused.end(),plan.unusedSegments.begin(),plan.unusedSegments.end());
    plan.unusedSegments.clear();
    return plan;
}

// Resolve each disconnected outline before classifying nesting. The bounded
// cycle search counts junctions; an outer and an inner projected outline must
// not exhaust its budget merely because both contain independent spline spans.
app::SurfaceNetworkPlan IndependentSpatialLoops(const std::vector<app::RoleWire>& wires,
    const geometry::GeometryTolerance& tolerance, bool& missingOpeningBoundary)
{
    struct Input {base::EntityId id;geometry::CurveSegment curve;};
    std::vector<Input> inputs;for(const auto& wire:wires)for(const auto& curve:wire.segments){
        if(!WithinSamplingBudget(curve))return {};inputs.push_back({wire.id,curve});
    }
    const auto count=inputs.size();
    std::vector<std::pair<geometry::Vector3,geometry::Vector3>> boxes;
    boxes.reserve(count);
    for(const auto& input:inputs)boxes.push_back(ContainingBox(input.curve));
    std::vector<std::size_t> component(count);
    for(std::size_t i=0;i<count;++i)component[i]=i;
    const auto root=[&](std::size_t i){while(component[i]!=i)i=component[i];return i;};
    const double join=tolerance.interactiveJoinMm;
    if(count==0)return {};
    auto minimum=boxes.front().first,maximum=boxes.front().second;
    for(const auto& [lo,hi]:boxes){
        minimum={std::min(minimum.x,lo.x),std::min(minimum.y,lo.y),std::min(minimum.z,lo.z)};
        maximum={std::max(maximum.x,hi.x),std::max(maximum.y,hi.y),std::max(maximum.z,hi.z)};
    }
    const auto extent=maximum-minimum;
    const int axis=extent.x>=extent.y&&extent.x>=extent.z?0:extent.y>=extent.z?1:2;
    const auto coordinate=[axis](geometry::Vector3 p){return axis==0?p.x:axis==1?p.y:p.z;};
    std::vector<std::size_t> order(count);for(std::size_t i=0;i<count;++i)order[i]=i;
    std::stable_sort(order.begin(),order.end(),[&](auto a,auto b){return coordinate(boxes[a].first)<coordinate(boxes[b].first);});
    for(std::size_t ai=0;ai<count;++ai)for(std::size_t bi=ai+1;bi<count;++bi){
        const auto a=order[ai],b=order[bi];
        const auto& [amin,amax]=boxes[a];const auto& [bmin,bmax]=boxes[b];
        if(coordinate(bmin)>coordinate(amax)+join)break;
        if(amax.x+join<bmin.x||bmax.x+join<amin.x
            ||amax.y+join<bmin.y||bmax.y+join<amin.y
            ||amax.z+join<bmin.z||bmax.z+join<amin.z)continue;
        bool touches=false;
        const auto& first=inputs[a].curve;const auto& second=inputs[b].curve;
        for(const auto p:{first.StartPoint(),first.EndPoint()})
            touches=touches||second.ClosestPoint(p).distance<=join;
        for(const auto p:{second.StartPoint(),second.EndPoint()})
            touches=touches||first.ClosestPoint(p).distance<=join;
        if(!touches)touches=!geometry::IntersectCurves(first,second,tolerance).empty();
        if(touches)component[root(b)]=root(a);
    }
    std::vector<std::vector<app::RoleWire>> groups;
    std::vector<std::size_t> roots;
    for(std::size_t i=0;i<count;++i){
        const auto key=root(i);auto found=std::find(roots.begin(),roots.end(),key);
        if(found==roots.end()){roots.push_back(key);groups.push_back({});found=roots.end()-1;}
        auto& group=groups[std::distance(roots.begin(),found)];
        auto wire=std::find_if(group.begin(),group.end(),[&](const auto& item){return item.id==inputs[i].id;});
        if(wire==group.end()){group.push_back({inputs[i].id,{}});wire=group.end()-1;}
        wire->segments.push_back(inputs[i].curve);
    }
    if(groups.size()<2)return {};
    base::DeterministicIdGenerator ids{81289};
    std::vector<app::RoleWire> cycles;
    std::vector<std::pair<base::EntityId,std::vector<base::EntityId>>> sources;
    std::vector<modeling::GuideTableSelection> unused;
    for(const auto& group:groups){
        std::size_t intervals=0;for(const auto& wire:group)intervals+=wire.segments.size();
        if(intervals>128)return {}; // Bound the contact solver, not the number of independent holes.
        auto normalized=group;
        std::stable_sort(normalized.begin(),normalized.end(),[](const auto& a,const auto& b){return a.id.ToString()<b.id.ToString();});
        std::vector<geometry::CurveSegment> unique;
        for(auto& wire:normalized){
            std::vector<geometry::CurveSegment> kept;
            for(const auto& curve:wire.segments){
                if(std::any_of(unique.begin(),unique.end(),[&](const auto& prior){
                    return SameInterval(curve,prior,tolerance.modelLinearMm,join);})){
                    unused.push_back({wire.id,"重複する投影区間",{curve}});continue;
                }
                unique.push_back(curve);kept.push_back(curve);
            }
            wire.segments=std::move(kept);
        }
        std::size_t omitted=0;
        const auto closed=ClosedBoundaryInputs(normalized,tolerance,omitted);
        if(closed.empty())return {};
        for(const auto& wire:normalized)for(const auto& curve:wire.segments){
            const bool kept=std::any_of(closed.begin(),closed.end(),[&](const auto& keptWire){
                return keptWire.id==wire.id&&std::any_of(keptWire.segments.begin(),keptWire.segments.end(),[&](const auto& prior){
                    return SameInterval(curve,prior,tolerance.modelLinearMm,tolerance.modelLinearMm);});});
            if(!kept)unused.push_back({wire.id,"輪の外に延びた区間",{curve}});
        }
        auto planned=ContactComponentPlan(closed,tolerance,unused,missingOpeningBoundary);
        if(planned.tables.empty()||!planned.unusedSegments.empty())return {}; // Never fill over a still-open inner outline.
        for(const auto& table:planned.tables){
            app::RoleWire cycle;cycle.id=ids.NextTyped<base::IdKind::Entity>();
            std::vector<base::EntityId> input;
            for(const auto& row:table.rows){
                if(row.role==modeling::ChainRole::HoleBoundary)return {};
                cycle.segments.insert(cycle.segments.end(),row.segments.begin(),row.segments.end());
                for(const auto id:row.sourceWireIds)
                    if(std::find(input.begin(),input.end(),id)==input.end())input.push_back(id);
            }
            if(!geometry::SegmentsFormClosedLoop(cycle.segments,tolerance))return {};
            sources.push_back({cycle.id,std::move(input)});cycles.push_back(std::move(cycle));
        }
    }
    auto nested=IndependentPlanarHoles(cycles,tolerance);
    if(nested.tables.empty())nested=app::PlanSurfaceNetwork(cycles,tolerance);
    if(nested.tables.empty()||!nested.unusedSegments.empty())return {};
    for(auto& table:nested.tables)for(auto& row:table.rows){
        std::vector<base::EntityId> original;
        for(const auto key:row.sourceWireIds)for(const auto& entry:sources)if(entry.first==key)
            for(const auto id:entry.second)if(std::find(original.begin(),original.end(),id)==original.end())original.push_back(id);
        if(original.empty())return {};
        row.sourceWireIds=std::move(original);row.sourceLabels.assign(row.sourceWireIds.size(),"選択境界");
    }
    nested.unusedSegments=std::move(unused);
    return nested;
}
}

void V2LoopFacesTool::SetNetworkPlan(bool notch, std::size_t unused)
{
    plan_=NetworkDisplayPlan(networkTables_,ToleranceNow(),notch,unused);
    styles_.clear();
    for (const auto& table : networkTables_) styles_.push_back(table.fourEdgeStyle);
    methodOverride_.assign(plan_->faces.size(), std::nullopt);
    make_.assign(plan_->faces.size(), true);
    continuity_.assign(plan_->faces.size(), {});
    leaveGap_.clear();
}

bool V2LoopFacesTool::TryStoredNetworkPlan()
{
    if (!MatchStoredBoundaries()) return false;
    SetNetworkPlan(false,0);
    plan_->summaryJa += "。一致した既存の輪郭区間と開口を使用";
    return true;
}

bool V2LoopFacesTool::TryNetworkPlan()
{
    using namespace kachakacha::v2;
    const auto tolerance = ToleranceNow();
    bool compound = false;
    std::vector<app::RoleWire> wires;
    for (const auto& selection : selections_) {
        wires.push_back({selection.sourceWireId, selection.segments});
        compound = compound || selection.segments.size() > 1;
    }
    std::size_t omitted=0;
    const auto closed=ClosedBoundaryInputs(wires,tolerance,omitted);
    // Keep the intersection solver for networks whose only loops require an
    // internal crossing. Normalise complete cycles first when available.
    if(!closed.empty())wires=closed;
    auto network = IndependentPlanarHoles(wires,tolerance);
    double planarMovement = 0;
    bool openInner = false;
    if (network.tables.empty() && omitted == 0) {
        auto alignmentTolerance = tolerance;
        alignmentTolerance.interactiveJoinMm = std::min(tolerance.interactiveJoinMm,
            window_.Session().GetDocument().Snapshot().settings.tolerance.interactiveJoinMm);
        network = PlanarHoleWithAlignedBoundaries(wires, alignmentTolerance, planarMovement, openInner);
    }
    bool missingOpeningBoundary = false;
    const auto blockOpenInner = [&](bool incompleteOuter = false) {
        app::LoopFacePlan blocked;
        blocked.summaryJa = incompleteOuter
            ? "外周の輪が閉じていません。内側を塞がないため、外周の残りの区間かワイヤー全体を選んでください"
            : missingOpeningBoundary
            ? "開口の輪郭を面の境界につなげられません。開口を塞ぐため確定できません。分割線と開口の交点を確認してください"
            : "閉じた輪郭の内側に、輪に使えない選択線があります。穴を埋めないため面を作りません。内側の輪を閉じるか、不要な線の選択を解除してください";
        plan_=std::move(blocked);
        styles_.clear();methodOverride_.clear();make_.clear();continuity_.clear();leaveGap_.clear();
        return true;
    };
    bool independent=false;
    if(network.tables.empty()){
        network=IndependentSpatialLoops(wires,tolerance,missingOpeningBoundary);
        independent=!network.tables.empty();
    }
    bool notch=false;
    if (missingOpeningBoundary) return blockOpenInner();
    if(network.tables.empty()){network=SelectedNotches(wires,tolerance,missingOpeningBoundary);notch=!network.tables.empty();}
    // A closed projected outer rim with an open inner contour may survive
    // the generic planner as a single filled face after endpoint repair.
    if (missingOpeningBoundary || (network.tables.empty() && openInner)) return blockOpenInner();
    // A visible near gap is not itself a reason to suppress a candidate. The
    // selected-wire tolerance already bounds which endpoints may connect, and
    // PlanSurfaceNetwork validates the resulting regions before preview.
    if(network.tables.empty())network=app::PlanSurfaceNetwork(wires, tolerance);
    if(network.tables.empty()&&!closed.empty()){
        std::vector<app::RoleWire> selected;
        for(const auto& s:selections_)selected.push_back({s.sourceWireId,s.segments});
        network=SelectedNotches(selected,tolerance,missingOpeningBoundary);
        if (missingOpeningBoundary) return blockOpenInner();
        notch=!network.tables.empty();
    }
    if (network.tables.empty()) return false;
    if (DiscardsEnclosingWire(network, window_.Session().Scene(), tolerance)) return blockOpenInner(true);
    // A bounded join can detect a possible loop, but must not silently close
    // an actual gap. Examine only the adopted outlines, excluding overlap
    // tails, then retain the existing explicit gap-repair UI when needed.
    if(NetworkBoundaryHasGap(network,tolerance.modelLinearMm))return false;
    const bool ordinaryNetwork=compound||notch||NetworkHasOpenings(network.tables);
    // Independent groups have already checked their own tails and duplicates,
    // and reject every unexplained planner remainder. A tail outside an inner
    // loop must not be reclassified against the containing outer loop.
    if(!independent&&!NetworkOmissionsAllowed(network,tolerance)){
        // This is a handled refusal. Returning false would let PlanLoopFaces
        // accept the same outer loop again and silently fill the open window.
        return blockOpenInner();
    }
    if(network.tables.size()==1&&!ordinaryNetwork)return false;
    networkTables_ = std::move(network.tables);
    if(omitted&&!closed.empty())networkUnusedJa_=QStringLiteral("重複の余り %1区間（許容 %2 mm以内。元の線と曲線形式は保持）")
        .arg(static_cast<int>(omitted)).arg(tolerance.interactiveJoinMm,0,'f',3);
    if(!AttachNetworkSupports(notch)){
        missingOpeningBoundary=true;
        networkTables_.clear();
        return blockOpenInner();
    }
    if(!compound&&!notch&&!NetworkHasOpenings(networkTables_)){networkTables_.clear();return false;}
    for (const auto& selection : selections_) {
        const auto count = std::count_if(network.unusedSegments.begin(), network.unusedSegments.end(),
            [&](const auto& part) { return part.sourceWireId == selection.sourceWireId; });
        if (count == 0) continue;
        if (!networkUnusedJa_.isEmpty()) networkUnusedJa_ += QStringLiteral("、");
        networkUnusedJa_ += QString::fromStdString(selection.label) + QStringLiteral("（%1区間）").arg(static_cast<int>(count));
    }
    SetNetworkPlan(notch,network.unusedSegments.size()+(closed.empty()?0:omitted));
    if (planarMovement > 0)
        plan_->summaryJa += QStringLiteral("。共通平面へ補正（移動上限 %1 mm、元の線は保持）")
            .arg(planarMovement, 0, 'g', 4).toStdString();
    return true;
}
