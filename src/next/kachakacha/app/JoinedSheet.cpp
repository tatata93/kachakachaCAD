#include "kachakacha/app/JoinedSheet.h"
#include "kachakacha/app/FabricationEvaluate.h"
#include "kachakacha/geometry/ArcBuilders.h"
#include "kachakacha/geometry/CurveSampling.h"
#include "kachakacha/geometry/WireEdit.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <sstream>

namespace kachakacha::v2::app {
namespace {
using namespace geometry;
using Path = std::vector<CurveSegment>;
using Loop = std::vector<Point2>;
constexpr double join = 1.e-6;
constexpr Vector3 z{0,0,1};
constexpr std::size_t none = std::numeric_limits<std::size_t>::max();
bool Near(Vector3 a, Vector3 b) { return Distance(a,b) <= join; }

struct Edge {
    CurveSegment curve;
    std::size_t neighbor = none;
    std::size_t mate = none;
    std::optional<CurveSegment> flat;
};
struct Face {
    const FabricationSource* input;
    std::vector<Edge> edges;
    Vector3 normal;
    std::size_t owner = none;
    bool reversed = false;
    Vector3 projectOrigin, along, offset, direction;

    Vector3 Project(Vector3 p) const {
        const auto v = p - projectOrigin;
        return offset + direction * Dot(v,along) + Cross(z,direction) * Dot(v,Cross(normal,along));
    }
};

bool Order(Path& loop)
{
    if (loop.empty()) return false;
    for (std::size_t i = 1; i < loop.size(); ++i) {
        const auto p = loop[i-1].EndPoint();
        auto next = std::find_if(loop.begin()+i,loop.end(),[&](const auto& c) {
            return Near(p,c.StartPoint()) || Near(p,c.EndPoint());
        });
        if (next == loop.end()) return false;
        std::iter_swap(loop.begin()+i,next);
        if (!Near(loop[i].StartPoint(),p)) {
            auto reversed = ReverseCurve(loop[i]);
            if (!reversed.HasValue()) return false;
            loop[i] = reversed.Value();
        }
    }
    return Near(loop.front().StartPoint(),loop.back().EndPoint());
}

bool Prepare(Face& face)
{
    if (!face.input->flatBoundary) return false;
    auto path = *face.input->flatBoundary;
    if (!Order(path)) return false;
    std::vector<Vector3> corners;
    for (const auto& c : path) {
        face.edges.push_back({c,none,none,{}});
        corners.push_back(c.StartPoint());
    }
    auto fit = FitPlane(corners);
    const auto samples = SampleChain(path,.001);
    if (!fit.valid) fit = FitPlane(samples);
    if (!fit.valid) return false;
    Vector3 area{};
    for (std::size_t i=0; i<samples.size(); ++i)
        area = area + Cross(samples[i]-fit.origin,samples[(i+1)%samples.size()]-fit.origin);
    if (area.Length() < join*join) return false;
    face.normal = Dot(fit.normal,area) < 0 ? -fit.normal : fit.normal;
    return true;
}

bool Connect(std::vector<Face>& faces)
{
    std::size_t links = 0;
    for (std::size_t i=0;i<faces.size();++i) for (std::size_t j=0;j<i;++j) {
        auto& left=faces[i].edges;
        auto& right=faces[j].edges;
        for (std::size_t s=0;s<left.size();++s) for (std::size_t t=0;t<right.size();++t) {
            auto& a=left[s]; auto& b=right[t];
            if (a.curve.Kind()!=CurveKind::Line || b.curve.Kind()!=CurveKind::Line) continue;
            const auto p=a.curve.StartPoint(), q=a.curve.EndPoint();
            const auto u=b.curve.StartPoint(), v=b.curve.EndPoint();
            if (!((Near(p,u)&&Near(q,v)) || (Near(p,v)&&Near(q,u)))) continue;
            if (a.neighbor!=none || b.neighbor!=none || Near(p,q)) return false;
            a.neighbor=j; a.mate=t; b.neighbor=i; b.mate=s; ++links;
        }
    }
    return links+1==faces.size();
}

// Pick a central face of the tree. Ties use the sorted source IDs.
std::size_t FindRoot(const std::vector<Face>& faces)
{
    std::size_t root=none, radius=none;
    for (std::size_t i=0;i<faces.size();++i) {
        std::vector<std::size_t> distance(faces.size(),none), queue{i};
        distance[i]=0;
        for (std::size_t j=0;j<queue.size();++j) {
            for (const auto& e:faces[queue[j]].edges) {
                if (e.neighbor==none || distance[e.neighbor]!=none) continue;
                distance[e.neighbor]=distance[queue[j]]+1;
                queue.push_back(e.neighbor);
            }
        }
        if (queue.size()!=faces.size()) return none;
        if (distance[queue.back()] < radius) {
            radius=distance[queue.back()]; root=i;
        }
    }
    return root;
}

struct Residual {
    double maximum=0., squares=0.;
    std::size_t count=0;
    void Add(double value) {
        maximum=std::max(maximum,value);
        squares+=value*value;
        ++count;
    }
};

Vector3 RotatePoint(Vector3 p, Vector3 axis, double angle)
{
    return p*std::cos(angle)+Cross(axis,p)*std::sin(angle)+axis*(Dot(axis,p)*(1.-std::cos(angle)));
}

struct Position {
    const JoinedSheet& sheet;
    const PlanarFrame& frame;
    double fraction;
    Vector3 operator()(Vector3 p,std::size_t owner) const {
        for (auto i=owner; i!=0; i=sheet.joints[i].parent) {
            const auto& j=sheet.joints[i];
            p=j.a+RotatePoint(p-j.a,Normalized(j.b-j.a),j.angle*fraction);
        }
        if (fraction==1.) return frame.origin+frame.uDirection*p.x+frame.vDirection*p.y+frame.normal*p.z;
        if (fraction==0.) return p;
        auto axis=Cross(z,frame.normal);
        const double angle=std::atan2(axis.Length(),Dot(z,frame.normal));
        axis=axis.Length()>1.e-12?Normalized(axis):Vector3{1,0,0};
        const auto u=RotatePoint({1,0,0},axis,angle);
        const double twist=std::atan2(Dot(Cross(u,frame.uDirection),frame.normal),Dot(u,frame.uDirection));
        return RotatePoint(RotatePoint(p,z,twist*fraction),axis,angle*fraction)+frame.origin*fraction;
    }
};

template<class Map>
std::optional<CurveSegment> MapCurve(const CurveSegment& c,Map map)
{
    const auto a=map(c.StartPoint()), b=map(c.EndPoint());
    const auto changed=[&] {
        if (c.Kind()==CurveKind::CircularArc)
            return ArcThroughThreePoints(a,map(c.Evaluate(.5)),b);
        if (c.Kind()==CurveKind::Circle) {
            const auto center=map(c.Center());
            return CurveSegment::MakeCircle(center,Cross(a-center,map(c.Evaluate(.25))-center),a-center,c.Radius());
        }
        if (c.Kind()==CurveKind::CubicBezier || c.Kind()==CurveKind::CubicBSpline) {
            auto poles=c.ControlPoints();
            for (auto& p:poles) p=map(p);
            return c.Kind()==CurveKind::CubicBezier?CurveSegment::MakeCubicBezier(poles):CurveSegment::MakeCubicBSpline(poles);
        }
        return CurveSegment::MakeLine(a,b);
    }();
    if (!changed.HasValue()) return {};
    return changed.Value();
}

bool PlaceChild(Face& child,const Face& parent,const Edge& edge,JoinedSheet& sheet)
{
    const auto& line=child.edges[edge.mate].curve;
    const bool same=Near(line.StartPoint(),edge.curve.StartPoint());
    child.reversed=(same!=parent.reversed);
    const auto axis=Normalized(line.EndPoint()-line.StartPoint());
    child.normal=Normalized(child.normal-axis*Dot(axis,child.normal));
    if (child.normal.Length()<.99) return false;
    if (child.reversed) child.normal=-child.normal;
    child.projectOrigin=line.StartPoint(); child.along=axis;
    const auto a=edge.flat->StartPoint(),b=edge.flat->EndPoint();
    child.offset=same?a:b; child.direction=Normalized(same?b-a:a-b);
    if (std::abs(Distance(a,b)-Distance(line.StartPoint(),line.EndPoint()))>join) return false;
    const auto crossing=child.reversed?-axis:axis;
    double angle=std::atan2(Dot(crossing,Cross(parent.normal,child.normal)),Dot(parent.normal,child.normal));
    if (std::abs(angle)<1.e-9) angle=0.;
    if (std::abs(angle)>=kPi-1.e-9) return false;
    child.owner=sheet.joints.size();
    sheet.joints.push_back({parent.owner,parent.reversed?a:b,parent.reversed?b:a,angle});
    return true;
}

bool Develop(std::vector<Face>& faces,std::size_t root,JoinedSheet& sheet,PlanarFrame& frame)
{
    auto& first=faces[root];
    first.owner=0;
    first.projectOrigin=first.edges.front().curve.StartPoint();
    const auto hinge=std::find_if(first.edges.begin(),first.edges.end(),[](const auto& e){return e.neighbor!=none;});
    if (hinge==first.edges.end()) return false;
    // Put the first fold across the short side of the sheet.
    first.along=Normalized(Cross(hinge->curve.EndPoint()-hinge->curve.StartPoint(),first.normal));
    if (first.along.Length()<.99) return false;
    first.direction={1,0,0};
    frame={first.projectOrigin,first.along,Cross(first.normal,first.along),first.normal};
    sheet.joints.emplace_back();
    std::vector<std::size_t> order{root};
    for (std::size_t i=0;i<order.size();++i) {
        auto& f=faces[order[i]];
        for (auto& e:f.edges) {
            e.flat=MapCurve(e.curve,[&](Vector3 p){return f.Project(p);});
            if (!e.flat) return false;
            if (e.neighbor==none || faces[e.neighbor].owner!=none) continue;
            if (!PlaceChild(faces[e.neighbor],f,e,sheet)) return false;
            order.push_back(e.neighbor);
        }
    }
    return order.size()==faces.size();
}

Loop Polygon(const Path& path)
{
    auto pts=SampleChain(path,.0005);
    RemoveClosingDuplicate(pts,join);
    Loop loop;
    for (const auto& v:pts) loop.push_back({v.x,v.y});
    return loop;
}

bool Valid(const Loop& loop)
{
    return loop.size()>=3 && std::abs(SignedArea(loop))>join*join && !HasSelfIntersection(loop,join);
}

bool RecordSpan(const Face& face,const CurveSegment& source,const CurveSegment& flat,
                const Position& pose,Residual& error)
{
    for (const auto& sample:SampleCurve(source,.0005)) {
        const auto p=pose(flat.Evaluate(sample.parameter),face.owner);
        if (!p.IsFinite()) return false;
        error.Add(Distance(p,sample.position));
    }
    return true;
}

bool CheckSupport(const Face& face,const Position& pose,Residual& error)
{
    const auto& source=*face.input;
    if (!source.evaluate) return !source.samples;
    if (source.materialRegionsUv.size()!=1 || source.materialRegionsUv.front().loops.empty()) return false;
    const auto& loops=source.materialRegionsUv.front().loops;
    if (loops.size()!=source.flatOpenings.size()+1) return false;
    for (int i=0;i<=16;++i) for (int j=0;j<=16;++j) {
        const Point2 uv{i/16.,j/16.};
        if (!ContainsPoint(loops.front(),uv) || std::any_of(loops.begin()+1,loops.end(),
            [&](const auto& loop){return ContainsPoint(loop,uv);})) continue;
        const auto p=source.evaluate(uv.u,uv.v);
        if (!p.IsFinite()) return false;
        error.Add(Distance(p,pose(face.Project(p),face.owner)));
    }
    return true;
}

bool AddOpenings(const Face& face,JoinedSheet& sheet, fabrication::PatternPanel& panel,
                 const Position& pose,Residual& error)
{
    Path border;
    for (const auto& e:face.edges) border.push_back(*e.flat);
    const auto region=Polygon(border);
    if (!Valid(region) || !CheckSupport(face,pose,error)) return false;
    for (auto input:face.input->flatOpenings) {
        if (!Order(input)) return false;
        Path path;
        for (const auto& c:input) {
            const auto projected=MapCurve(c,[&](Vector3 p){return face.Project(p);});
            if (!projected || !RecordSpan(face,c,*projected,pose,error)) return false;
            path.push_back(*projected);
        }
        auto hole=Polygon(path);
        if (!Valid(hole) || !ContainsPoint(region,hole.front()) || LoopsIntersect(region,hole,join)) return false;
        for (const auto& previous:panel.openings)
            if (LoopsIntersect(previous,hole,join) || ContainsPoint(previous,hole.front())
                || ContainsPoint(hole,previous.front())) return false;
        panel.openings.push_back(std::move(hole));
        sheet.owners.emplace_back(path.size(),face.owner);
        sheet.contours.push_back(std::move(path));
    }
    return true;
}

bool MakePerimeter(const std::vector<Face>& faces, JoinedSheet& sheet,
                   fabrication::PatternPanel& panel, Residual& error)
{
    Position pose{sheet,*panel.assemblyFrame,1.};
    sheet.contours.emplace_back(); sheet.owners.emplace_back();
    std::vector<std::pair<CurveSegment,std::size_t>> exterior;
    for (const auto& f:faces) {
        if (!AddOpenings(f,sheet,panel,pose,error)) return false;
        for (const auto& edge:f.edges) {
            if (!RecordSpan(f,edge.curve,*edge.flat,pose,error)) return false;
            if (edge.neighbor!=none) continue;
            if (!f.reversed) exterior.emplace_back(*edge.flat,f.owner);
            else {
                const auto reverse=ReverseCurve(*edge.flat);
                if (!reverse.HasValue()) return false;
                exterior.emplace_back(reverse.Value(),f.owner);
            }
        }
    }
    auto& outline=sheet.contours.front();
    while (!exterior.empty()) {
        auto chosen=exterior.begin();
        if (!outline.empty()) {
            const auto matches=[&](const auto& s){return Near(outline.back().EndPoint(),s.first.StartPoint());};
            chosen=std::find_if(exterior.begin(),exterior.end(),matches);
            if (chosen==exterior.end() || std::any_of(chosen+1,exterior.end(),matches)) return false;
        }
        outline.push_back(chosen->first);
        sheet.owners.front().push_back(chosen->second);
        exterior.erase(chosen);
    }
    if (outline.empty() || !Near(outline.front().StartPoint(),outline.back().EndPoint())) return false;
    panel.outline=Polygon(outline);
    if (!Valid(panel.outline)) return false;
    for (const auto& hole:panel.openings)
        if (!ContainsPoint(panel.outline,hole.front()) || LoopsIntersect(panel.outline,hole,join)) return false;
    for (const auto& j:sheet.joints) {
        if (j.angle==0.) continue;
        fabrication::PatternPanel::Fold fold;
        fold.foldId="fold-"+std::to_string(panel.folds.size()+1);
        fold.path={{j.a.x,j.a.y},{j.b.x,j.b.y}};
        fold.angleRad=j.angle;
        fold.sense=j.angle>0?fabrication::FoldSense::Valley:fabrication::FoldSense::Mountain;
        panel.folds.push_back(std::move(fold));
    }
    return true;
}
} // namespace

bool JoinPlanarFaces(const std::vector<FabricationSource>& sources,double allowance,
                     FabricationEvaluation& result,std::string& reason)
{
    reason="直線の辺を共有する面を2枚以上選んでください。";
    if (sources.size()<2) return false;
    std::vector<Face> faces;
    for (const auto& source:sources) {
        Face f{};
        f.input=&source;
        if (!Prepare(f)) {
            reason=source.name+" の閉じた外周を特定できません。個別の展開を試してください。";
            return false;
        }
        faces.push_back(std::move(f));
    }
    std::sort(faces.begin(),faces.end(),[](const auto& a,const auto& b){
        if (a.input->entityId==b.input->entityId) return a.input->faceIndex<b.input->faceIndex;
        return a.input->entityId.ToString()<b.input->entityId.ToString();
    });
    reason="共有直線でつながる一続きの面を選んでください。離れた面・閉じた環・辺の重複はまとめられません。";
    if (!Connect(faces)) return false;
    const auto root=FindRoot(faces);
    if (root==none) return false;
    JoinedSheet sheet;
    fabrication::PatternPanel panel;
    panel.panelId="折り曲げ板 1";
    reason="共有辺を保ったまま展開できません。折り返しや面のねじれを確認してください。";
    if (!Develop(faces,root,sheet,panel.assemblyFrame.emplace())) return false;
    Residual error;
    reason="展開で輪郭が重なるか、開口・面の境界が一致しません。面を分けてください。";
    if (!MakePerimeter(faces,sheet,panel,error)) return false;
    result.maximumDeviationMm=error.maximum;
    result.rmsDeviationMm=std::sqrt(error.squares/std::max<std::size_t>(1,error.count));
    if (!(error.maximum<=allowance)) {
        std::ostringstream info;
        info<<"許すずれを超えます。最大 "<<error.maximum<<" mm、許容 "<<allowance<<" mm。";
        reason=info.str();
        return false;
    }
    std::ostringstream summary;
    summary<<"共有辺で折る1枚板　"<<faces.size()<<"面 → 1部材　開口 "<<panel.openings.size()
           <<"　折り線 "<<panel.folds.size()<<"　標本最大 "<<error.maximum<<" mm / RMS "<<result.rmsDeviationMm<<" mm";
    result.summaryJa=summary.str();
    result.method=FabricationMethod::JoinedSheet;
    for (const auto& f:faces) result.panelOrigins.push_back({f.input->entityId,f.input->faceIndex});
    result.panels.push_back(std::move(panel));
    result.sheet=std::move(sheet);
    return true;
}

std::vector<Path> SheetPaths(const FabricationEvaluation& result,double fraction)
{
    if (!result.sheet || result.panels.size()!=1 || !result.panels.front().assemblyFrame) return {};
    const auto& sheet=*result.sheet;
    const Position pose{sheet,*result.panels.front().assemblyFrame,std::clamp(fraction,0.,1.)};
    auto paths=sheet.contours;
    if (fraction!=0.) {
        for (std::size_t i=0;i<paths.size();++i) for (std::size_t j=0;j<paths[i].size();++j) {
            const auto owner=sheet.owners[i][j];
            const auto placed=MapCurve(paths[i][j],[&](Vector3 p){return pose(p,owner);});
            if (!placed) return {};
            paths[i][j]=*placed;
        }
    }
    for (const auto& j:sheet.joints) {
        if (j.angle==0.) continue;
        const auto crease=CurveSegment::MakeLine(pose(j.a,j.parent),pose(j.b,j.parent));
        if (!crease.HasValue()) return {};
        paths.push_back({crease.Value()});
    }
    return paths;
}

} // namespace kachakacha::v2::app
