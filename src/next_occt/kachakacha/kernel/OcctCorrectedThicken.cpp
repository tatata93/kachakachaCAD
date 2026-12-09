#include "kachakacha/kernel/OcctCorrectedThicken.h"
#include "kachakacha/kernel/OcctThickenSource.h"
#include "kachakacha/kernel/OcctOppositeSkinFit.h"
#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctSolidExport.h"
#include "kachakacha/kernel/OcctMassProperties.h"
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Splitter.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_MakeSolid.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepAdaptor_Curve2d.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepClass_FaceExplorer.hxx>
#include <BRepFill.hxx>
#include <BRepGProp.hxx>
#include <BRepLib.hxx>
#include <BRepTools.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <BRep_Tool.hxx>
#include <Geom2d_Curve.hxx>
#include <GeomConvert.hxx>
#include <GeomConvert_ApproxSurface.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_BSplineSurface.hxx>
#include <GProp_GProps.hxx>
#include <NCollection_Array1.hxx>
#include <NCollection_Array2.hxx>
#include <NCollection_List.hxx>
#include <Precision.hxx>
#include <Standard_Failure.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <NCollection_IndexedMap.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>
#include <TopoDS_Wire.hxx>
#include <TopoDS_Vertex.hxx>
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <tuple>
#include <limits>
#include <set>
#include <span>
#include <sstream>
#include <exception>
#include <utility>
#include <vector>

namespace kachakacha::v2::kernel::detail {
namespace {
using Surface = occ::handle<Geom_BSplineSurface>;
using Out = base::Result<ThickenedSolid>;
struct Domain { double u0,u1,v0,v1; };
Out Refused(const char* reason) {
    return Out::Failure(base::MakeError(kThickenFailed,"反対面を補正しても、安全な厚みを作れませんでした。",reason));
}
bool Rectangle(const TopoDS_Face& face,const Domain& d) {
    int wires=0;for(TopExp_Explorer e(face,TopAbs_WIRE);e.More();e.Next())++wires;
    if(wires!=1)return false;
    for(TopExp_Explorer e(face,TopAbs_EDGE);e.More();e.Next()) {
        const auto edge=TopoDS::Edge(e.Current());if(BRep_Tool::Degenerated(edge))return false;
        BRepAdaptor_Curve2d c(edge,face);if(c.GetType()!=GeomAbs_Line)return false;
        const auto a=c.Value(c.FirstParameter()),b=c.Value(c.LastParameter());
        const double tu=std::max(1e-12,(d.u1-d.u0)*1e-10),tv=std::max(1e-12,(d.v1-d.v0)*1e-10);
        const bool u=std::abs(a.X()-b.X())<tu&&(std::abs(a.X()-d.u0)<tu||std::abs(a.X()-d.u1)<tu);
        const bool v=std::abs(a.Y()-b.Y())<tv&&(std::abs(a.Y()-d.v0)<tv||std::abs(a.Y()-d.v1)<tv);
        if(!u&&!v)return false;
    }
    return true;
}
std::vector<double> Greville(const NCollection_Array1<double>& knots,int degree,int poles) {
    std::vector<double> values;
    for(int i=0;i<poles;++i) {
        double sum=0;for(int k=1;k<=degree;++k)sum+=knots(knots.Lower()+i+k);
        values.push_back(sum/degree);
    }
    return values;
}
gp_Vec TangentNormal(gp_Vec du,gp_Vec dv) {
    // Parameter speed is unrelated to the geometric angle. Scale before
    // squaring so valid small derivatives cannot underflow into degeneracy.
    for(auto* tangent:{&du,&dv}) {
        if(!std::isfinite(tangent->X())||!std::isfinite(tangent->Y())||!std::isfinite(tangent->Z()))return gp_Vec(0,0,0);
        const double scale=std::max({std::abs(tangent->X()),std::abs(tangent->Y()),std::abs(tangent->Z())});
        if(!std::isfinite(scale)||scale==0)return gp_Vec(0,0,0);
        *tangent/=scale;tangent->Normalize();
    }
    return du.Crossed(dv);
}
bool ReliableTangents(const gp_Vec& du,const gp_Vec& dv,const gp_Pnt& p,const Domain& d) {
    const double roundoff=64*std::numeric_limits<double>::epsilon()
        *std::max({1.0,std::abs(p.X()),std::abs(p.Y()),std::abs(p.Z())});
    const auto scale=[](const gp_Vec& t){return std::max({std::abs(t.X()),std::abs(t.Y()),std::abs(t.Z())});};
    return scale(du)*(d.u1-d.u0)>roundoff&&scale(dv)*(d.v1-d.v0)>roundoff;
}
gp_Vec Normal(const Surface& surface,const Domain& d,double u,double v,double sign,double sineTolerance2,gp_Pnt& p) {
    gp_Vec du,dv;surface->D1(u,v,p,du,dv);auto n=TangentNormal(du,dv);
    if(n.SquareMagnitude()>=1e-24&&ReliableTangents(du,dv,p,d)) {n.Normalize();return n*sign;}
    // A stationary parameter can still have a unique geometric normal. Require
    // agreement on every available side, rather than choosing one side of a fold.
    std::vector<gp_Vec> limits;limits.reserve(24);
    const std::array<double,5> steps{1e-4,1e-5,1e-6,1e-7,1e-8};
    // Curvature may require a smaller U step while a stationary V needs a
    // larger one to rise above roundoff (and vice versa).
    for(double relativeU:steps)for(double relativeV:steps) {
        const auto step=[](double value,double lo,double hi,double relative){
            double h=(hi-lo)*relative;
            if(value>lo&&value<hi)h=std::min(h,std::min(value-lo,hi-value));return h;
        };
        const double hu=step(u,d.u0,d.u1,relativeU),hv=step(v,d.v0,d.v1,relativeV);
        limits.clear();bool agrees=true;gp_Vec sum(0,0,0);std::set<std::pair<double,double>> visited;
        for(double a:{-1.0,-.5,0.0,.5,1.0}) {
            for(double b:{-1.0,-.5,0.0,.5,1.0}) {
                const double sampleU=u+a*hu,sampleV=v+b*hv;
                if((sampleU==u&&sampleV==v)||sampleU<d.u0||sampleU>d.u1||sampleV<d.v0||sampleV>d.v1)continue;
                if(!visited.emplace(sampleU,sampleV).second)continue;
                gp_Pnt sample;surface->D1(sampleU,sampleV,sample,du,dv);auto candidate=TangentNormal(du,dv);
                if(candidate.SquareMagnitude()<1e-24||!ReliableTangents(du,dv,sample,d))continue;
                candidate.Normalize();
                for(const auto& previous:limits){
                    const double dot=previous.Dot(candidate),cross=previous.Crossed(candidate).SquareMagnitude();
                    if(dot<=0||cross>sineTolerance2){agrees=false;break;}
                }
                if(!agrees)break;limits.push_back(candidate);sum+=candidate;
            }
            if(!agrees)break;
        }
        if(agrees&&limits.size()>=3){sum.Normalize();return sum*sign;}
    }
    std::ostringstream detail;detail.precision(17);
    detail<<"曲面の向きを決められません。位置=("<<p.X()<<", "<<p.Y()<<", "<<p.Z()
        <<") mm。面の折返し、尖り、つなぎ目を確認してください。";
    throw Standard_Failure(detail.str().c_str());
}
struct AxisSpan { double lo,hi;int first,last; };
std::vector<AxisSpan> NormalSpans(double value,double lo,double hi,const NCollection_Array1<double>& knots,
    const NCollection_Array1<int>& multiplicities,int degree) {
    int first=knots.Lower()+1,last=knots.Upper()-1;
    while(first<=last) {
        const int i=first+(last-first)/2;
        if(value<knots(i))last=i-1;
        else if(value>knots(i))first=i+1;
        else {
            if(multiplicities(i)>=degree)return {{std::max(lo,knots(i-1)),value,i-1,i},{value,std::min(hi,knots(i+1)),i,i+1}};
            break;
        }
    }
    return {{lo,hi,knots.Lower(),knots.Upper()}};
}
// A corner can have a cone of one-sided normals rather than one normal.
// Explicit correction checks every sampled direction; strict offset still
// requires the unchanged exact construction and never uses this fallback.
std::vector<gp_Vec> BoundaryDirections(const Surface& surface,const Domain& d,double u,double v,
    double sign,double sineTolerance2,gp_Pnt& p) {
    try {return {Normal(surface,d,u,v,sign,sineTolerance2,p)};}
    catch(const Standard_Failure&) {
        if(!((u==d.u0||u==d.u1)&&(v==d.v0||v==d.v1)))throw;
        std::vector<gp_Vec> limits;
        gp_Vec sum(0,0,0);std::set<std::pair<double,double>> visited;
        for(double stepU:{1e-4,1e-5,1e-6,1e-7,1e-8})for(double stepV:{1e-4,1e-5,1e-6,1e-7,1e-8})
        for(double a:{0.,.5,1.})for(double b:{0.,.5,1.}) {
            const double x=u+(u==d.u0?1:-1)*(d.u1-d.u0)*stepU*a;
            const double y=v+(v==d.v0?1:-1)*(d.v1-d.v0)*stepV*b;
            if((x==u&&y==v)||!visited.emplace(x,y).second)continue;
            gp_Pnt q;gp_Vec du,dv;surface->D1(x,y,q,du,dv);auto n=TangentNormal(du,dv);
            if(n.SquareMagnitude()<1e-24||!ReliableTangents(du,dv,q,d))continue;
            n.Normalize();n*=sign;sum+=n;limits.push_back(n);
        }
        if(sum.SquareMagnitude()<1e-24)throw Standard_Failure("境界の向きが折り返すため、反対面を補正できません。");
        for(const auto& n:limits)if(n.Dot(sum)<=0)throw Standard_Failure("境界の向きが折り返すため、反対面を補正できません。");
        if(limits.size()<3)throw;p=surface->Value(u,v);return limits;
    }
}
class NormalField {
    Surface surface_;Domain domain_;double sign_,sineTolerance2_;
    std::map<std::array<int,4>,Surface> patches_;
public:
    NormalField(Surface surface,Domain domain,double sign,double sineTolerance2)
        :surface_(std::move(surface)),domain_(domain),sign_(sign),sineTolerance2_(sineTolerance2){}
    std::vector<gp_Vec> Directions(double u,double v,gp_Pnt& p) {
        const auto& d=domain_;
        const auto us=NormalSpans(u,d.u0,d.u1,surface_->UKnots(),surface_->UMultiplicities(),surface_->UDegree());
        const auto vs=NormalSpans(v,d.v0,d.v1,surface_->VKnots(),surface_->VMultiplicities(),surface_->VDegree());
        if(us.size()==1&&vs.size()==1)return BoundaryDirections(surface_,d,u,v,sign_,sineTolerance2_,p);
        // Exact private spline segments give unambiguous one-sided derivatives.
        // Cache them per evaluation, without adding faces or refitting the source.
        std::vector<gp_Vec> normals;gp_Vec sum(0,0,0);
        for(const auto& a:us)for(const auto& b:vs) {
            const Domain patch{a.lo,a.hi,b.lo,b.hi};const std::array<int,4> key{a.first,a.last,b.first,b.last};
            auto& segment=patches_[key];
            if(segment.IsNull()){segment=Surface::DownCast(surface_->Copy());segment->Segment(a.lo,a.hi,b.lo,b.hi);}
            for(const auto& n:BoundaryDirections(segment,patch,u,v,sign_,sineTolerance2_,p)) {normals.push_back(n);sum+=n;}
        }
        if(sum.SquareMagnitude()<1e-24)throw Standard_Failure("曲面の折返しで向きを決められません。");
        for(const auto& n:normals)if(n.Dot(sum)<=0)throw Standard_Failure("曲面の折返しで向きを決められません。");
        p=surface_->Value(u,v);return normals;
    }
};
using Cell = std::tuple<long long,long long,long long>;
Cell CellOf(const gp_Pnt& p,double size) {
    return {static_cast<long long>(std::floor(p.X()/size)),static_cast<long long>(std::floor(p.Y()/size)),
        static_cast<long long>(std::floor(p.Z()/size))};
}
std::vector<gp_Vec> SmoothedNormals(const Surface& base,NormalField& field,double radius) {
    struct Node { gp_Pnt point;gp_Vec normal; };
    std::vector<Node> nodes;std::map<Cell,std::vector<std::size_t>> cells;
    const auto us=Greville(base->UKnotSequence(),base->UDegree(),base->NbUPoles());
    const auto vs=Greville(base->VKnotSequence(),base->VDegree(),base->NbVPoles());
    for(double u:us)for(double v:vs) {
        gp_Pnt p;gp_Vec n(0,0,0);for(const auto& side:field.Directions(u,v,p))n+=side;
        n.Normalize();cells[CellOf(p,radius*3)].push_back(nodes.size());nodes.push_back({p,n});
    }
    std::vector<gp_Vec> normals;
    for(const auto& node:nodes) {
        const auto [x,y,z]=CellOf(node.point,radius*3);gp_Vec sum(0,0,0);double weight=0;
        for(int i=-1;i<=1;++i)for(int j=-1;j<=1;++j)for(int k=-1;k<=1;++k) {
            const auto found=cells.find({x+i,y+j,z+k});if(found==cells.end())continue;
            for(const auto index:found->second) {
                const auto& other=nodes[index];const double distance=other.point.SquareDistance(node.point);
                if(distance>radius*radius*9)continue;
                const double w=std::exp(-distance/(radius*radius));sum+=other.normal*w;weight+=w;
            }
        }
        normals.push_back(sum/weight);
    }
    return normals;
}
Surface Opposite(const Surface& base,const std::vector<gp_Vec>& normals,double distance,double precision) {
    auto surface=Surface::DownCast(base->Copy());
    for(int i=1;i<=base->NbUPoles();++i)for(int j=1;j<=base->NbVPoles();++j)
        surface->SetPole(i,j,base->Pole(i,j).Translated(normals[(i-1)*base->NbVPoles()+j-1]*distance));
    // Only the new skin is simplified. Repeated removals are checked against
    // the ideal offset below; their individual tolerance is not a global bound.
    for(int i=surface->NbUKnots()-1;i>=2;--i)
        for(int m=surface->UMultiplicity(i)-1;m>=0;--m)if(!surface->RemoveUKnot(i,m,precision))break;
    for(int i=surface->NbVKnots()-1;i>=2;--i)
        for(int m=surface->VMultiplicity(i)-1;m>=0;--m)if(!surface->RemoveVKnot(i,m,precision))break;
    return surface;
}
TopoDS_Face Cap(const Surface& first,const Surface& last,const Domain& d,int side,double tolerance) {
    const bool u=side==1||side==3;const double parameter=u?(side==1?d.u1:d.u0):(side==0?d.v0:d.v1);
    auto a=occ::handle<Geom_BSplineCurve>::DownCast(u?first->UIso(parameter):first->VIso(parameter));
    auto b=occ::handle<Geom_BSplineCurve>::DownCast(u?last->UIso(parameter):last->VIso(parameter));
    const int degree=std::max(a->Degree(),b->Degree());a->IncreaseDegree(degree);b->IncreaseDegree(degree);
    const auto ak=a->Knots();const auto am=a->Multiplicities();const auto bk=b->Knots();const auto bm=b->Multiplicities();
    a->InsertKnots(bk,bm,1e-12,false);b->InsertKnots(ak,am,1e-12,false);
    if(a->NbPoles()!=b->NbPoles())throw Standard_Failure("Incompatible boundary knots");
    NCollection_Array2<gp_Pnt> poles(1,a->NbPoles(),1,2);NCollection_Array2<double> weights(1,a->NbPoles(),1,2);
    for(int i=1;i<=a->NbPoles();++i) {poles(i,1)=a->Pole(i);poles(i,2)=b->Pole(i);weights(i,1)=a->Weight(i);weights(i,2)=b->Weight(i);}
    NCollection_Array1<double> knots(1,2);knots(1)=0;knots(2)=1;NCollection_Array1<int> mults(1,2);mults.Init(2);
    const Surface surface=new Geom_BSplineSurface(poles,weights,a->Knots(),knots,a->Multiplicities(),mults,degree,1);
    return BRepBuilderAPI_MakeFace(surface,tolerance).Face();
}
std::optional<TopoDS_Face> TrimmedSkin(const TopoDS_Face& source,const Surface& opposite,
    double tolerance,std::vector<TopoDS_Face>& caps) {
    auto face=TopoDS::Face(source.Oriented(TopAbs_FORWARD));
    const auto outer=BRepTools::OuterWire(face);
    if(outer.IsNull())return std::nullopt;
    std::vector<TopoDS_Wire> wires{outer};
    for(TopExp_Explorer e(face,TopAbs_WIRE);e.More();e.Next())
        if(!e.Current().IsSame(outer))wires.push_back(TopoDS::Wire(e.Current()));
    NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> vertices;
    std::vector<TopoDS_Vertex> matching;
    const auto vertex=[&](const TopoDS_Vertex& original,const gp_Pnt2d& uv)->TopoDS_Vertex {
        if(original.IsNull())return {};
        const auto moved=opposite->Value(uv.X(),uv.Y());
        if(const int index=vertices.FindIndex(original)) {
            const auto& prior=matching[index-1];
            return BRep_Tool::Pnt(prior).Distance(moved)<=tolerance ? prior : TopoDS_Vertex{};
        }
        const auto placed=BRepBuilderAPI_MakeVertex(moved).Vertex();
        vertices.Add(original);
        matching.push_back(placed);
        return placed;
    };
    std::vector<TopoDS_Wire> offsetWires;
    for(const auto& wire:wires) {
        BRepBuilderAPI_MakeWire target;
        int count=0,expected=0;
        for(TopExp_Explorer e(wire,TopAbs_EDGE);e.More();e.Next())++expected;
        for(BRepTools_WireExplorer e(wire,face);e.More();e.Next()) {
            ++count;
            const auto edge=TopoDS::Edge(e.Current().Oriented(TopAbs_FORWARD));
            if(BRep_Tool::Degenerated(edge)||!BRep_Tool::SameRange(edge)||!BRep_Tool::SameParameter(edge))
                return std::nullopt;
            double first,last;
            const auto curve=BRep_Tool::CurveOnSurface(edge,face,first,last);
            if(curve.IsNull()||!(first<last))return std::nullopt;
            const auto a=vertex(TopExp::FirstVertex(edge),curve->Value(first));
            const auto b=vertex(TopExp::LastVertex(edge),curve->Value(last));
            if(a.IsNull()||b.IsNull())return std::nullopt;
            BRepBuilderAPI_MakeEdge offset(curve,opposite,a,b,first,last);
            if(!offset.IsDone())return std::nullopt;
            auto moved=offset.Edge();
            if(!BRepLib::BuildCurve3d(moved,tolerance*.25))return std::nullopt;
            const auto cap=BRepFill::Face(edge,moved);
            if(cap.IsNull()||!BRepCheck_Analyzer(cap).IsValid())return std::nullopt;
            caps.push_back(cap);
            moved.Orientation(e.Current().Orientation());
            target.Add(moved);
            if(!target.IsDone())return std::nullopt;
        }
        if(count!=expected||count==0)return std::nullopt;
        offsetWires.push_back(target.Wire());
    }
    BRepBuilderAPI_MakeFace made(opposite,offsetWires.front(),true);
    if(!made.IsDone())return std::nullopt;
    for(std::size_t i=1;i<offsetWires.size();++i)made.Add(offsetWires[i]);
    if(!made.IsDone()||!BRepCheck_Analyzer(made.Face()).IsValid())return std::nullopt;
    return made.Face();
}

bool AddTrimmedSkin(BRepBuilderAPI_Sewing& sewing, const TopoDS_Face& source, const Surface& opposite,
    double tolerance)
{
    std::vector<TopoDS_Face> walls;
    const auto cap = TrimmedSkin(source, opposite, tolerance, walls);
    if (!cap) return false;
    sewing.Add(*cap);
    for (const auto& wall : walls) sewing.Add(wall);
    return true;
}

template<class Operation>
bool DivideAtObstacle(Operation& op, const TopoDS_Shape& shape, const TopoDS_Solid& obstacle, double fuzzy = 0.)
{
    NCollection_List<TopoDS_Shape> arguments, tools;
    arguments.Append(shape);
    tools.Append(obstacle);
    op.SetArguments(arguments);
    op.SetTools(tools);
    op.SetNonDestructive(true);
    op.SetRunParallel(true);
    op.SetFuzzyValue(fuzzy);
    op.Build();
    return op.IsDone() && !op.HasErrors() && !op.HasWarnings() && !op.Shape().IsNull();
}

double FaceArea(const TopoDS_Shape& shape)
{
    GProp_GProps props;
    BRepGProp::SurfaceProperties(shape, props, 1e-9);
    return props.Mass();
}
// Sample the retained patch and every trim, including the edges of holes.
std::vector<OppositeSkinSample> SampleTrimmedFace(const TopoDS_Face& face, const Surface& base,
    const Domain& domain, NormalField& field, bool exactKnots = false)
{
    constexpr std::array standardFractions{1. / 6., .25, .5, .75, 5. / 6.};
    constexpr std::array exactFractions{1. / 6., .5, 5. / 6.};
    // The original basis can have many more spans than the basis being fitted.
    const auto fractions = exactKnots ? std::span<const double>(exactFractions) : standardFractions;
    const int uniformIntervals = exactKnots ? 16 : 48;
    const auto sampleRange = [&](const auto& knots, double lower, double upper) {
        std::set<double> values{lower, upper};
        for (int i = knots.Lower(); i <= knots.Upper(); ++i) values.insert(knots(i));
        for (int i = knots.Lower(); i < knots.Upper(); ++i)
            for (double t : fractions)
                values.insert(std::lerp(knots(i), knots(i + 1), t));
        for (int i = 1; i < uniformIntervals; ++i)
            values.insert(std::lerp(lower, upper, static_cast<double>(i) / uniformIntervals));
        return values;
    };
    const auto u = sampleRange(base->UKnots(), domain.u0, domain.u1);
    const auto v = sampleRange(base->VKnots(), domain.v0, domain.v1);
    std::set<std::pair<double, double>> uv;
    // Reuse the UV edge bounds while classifying against the original p-curves.
    BRepClass_FaceExplorer boundary(face);
    boundary.SetMaxTolerance(0.1);
    boundary.SetUseBndBox(true);
    for (double s : u) for (double t : v) {
        const auto state = BRepClass_FaceClassifier(boundary, gp_Pnt2d(s, t), 1e-9).State();
        if (state == TopAbs_IN || state == TopAbs_ON) uv.emplace(s, t);
    }
    for (TopExp_Explorer edges(face, TopAbs_EDGE); edges.More(); edges.Next()) {
        double first, last;
        const auto curve = BRep_Tool::CurveOnSurface(TopoDS::Edge(edges.Current()), face, first, last);
        if (curve.IsNull() || !std::isfinite(first) || !std::isfinite(last)) return {};
        for (int i = 0; i <= 32; ++i) {
            const auto point = curve->Value(std::lerp(first, last, i / 32.));
            uv.emplace(std::clamp(point.X(), domain.u0, domain.u1),
                std::clamp(point.Y(), domain.v0, domain.v1));
        }
    }
    std::vector<OppositeSkinSample> stations;
    for (const auto& [s, t] : uv) {
        gp_Pnt point;
        for (const auto& direction : field.Directions(s, t, point))
            stations.push_back({s, t, direction});
    }
    return stations;
}

bool Measure(const Surface& base,NormalField& field,const Surface& first,const Surface& last,const Domain& d,double sign,
    double firstOffset,double lastOffset,double thickness,double tolerance,double sineTolerance2,ThickenedSolid& result,
    const TopoDS_Face* trim = nullptr) {
    std::vector<double> us,vs;
    NormalField firstNormals(first,d,sign,sineTolerance2),lastNormals(last,d,sign,sineTolerance2);
    const auto locations=[](const auto& knots,double lo,double hi) {
        std::vector<double> values{lo,hi};for(int i=1;i<knots.Length();++i)
            for(double t:{1.0/6,.5,5.0/6})values.push_back(knots(i)+(knots(i+1)-knots(i))*t);
        for(int i=1;i<32;++i)values.push_back(lo+(hi-lo)*i/32);return values;
    };
    us=locations(base->UKnots(),d.u0,d.u1);vs=locations(base->VKnots(),d.v0,d.v1);
    std::optional<BRepClass_FaceExplorer> boundary;
    if (trim) {
        boundary.emplace(*trim);
        boundary->SetMaxTolerance(0.1);
        boundary->SetUseBndBox(true);
    }
    double sum=0;std::size_t count=0;result.normalThicknessMinMm=std::numeric_limits<double>::infinity();
    for(double u:us)for(double v:vs) {
        if (boundary) {
            const auto state = BRepClass_FaceClassifier(*boundary, gp_Pnt2d(u, v), 1e-9).State();
            if (state != TopAbs_IN && state != TopAbs_ON) continue;
        }
        gp_Pnt p;const auto directions=field.Directions(u,v,p);
        const auto a=first->Value(u,v),b=last->Value(u,v);
        for(const auto& n:directions) {
            const double normal=gp_Vec(a,b).Dot(n)*(lastOffset>firstOffset?1:-1);
            if(!std::isfinite(normal)||normal<=tolerance)return false;
            result.normalThicknessMinMm=std::min(result.normalThicknessMinMm,normal);
            result.normalThicknessMaxMm=std::max(result.normalThicknessMaxMm,normal);
        }
        for(const auto& [skin,offset]:{std::pair{first,firstOffset},std::pair{last,lastOffset}}) {
            if(offset==0)continue;
            for(const auto& n:directions) {
                const double error=p.Translated(n*offset).Distance(skin->Value(u,v));
                if(!std::isfinite(error)||error>thickness*kCorrectedOffsetErrorFraction)return false;
                result.maxOffsetDeviationMm=std::max(result.maxOffsetDeviationMm,error);sum+=error*error;++count;
            }
            // Zero derivatives at a spline corner can be a valid endpoint
            // parametrization. Check orientation in the interior; native
            // topology and self-intersection still validate the entire solid.
            const bool interior=u>d.u0+(d.u1-d.u0)*1e-9&&u<d.u1-(d.u1-d.u0)*1e-9
                &&v>d.v0+(d.v1-d.v0)*1e-9&&v<d.v1-(d.v1-d.v0)*1e-9;
            if(interior){gp_Pnt q;auto& skinNormals=skin==first?firstNormals:lastNormals;
                for(const auto& sn:skinNormals.Directions(u,v,q))
                for(const auto& n:directions)if(sn.Dot(n)<=0)return false;}
        }
    }
    if (count == 0) return false;
    result.rmsOffsetDeviationMm=std::sqrt(sum/count);return true;
}

Surface CompactFittingSupport(const Surface& source, const Domain& domain, double thickness)
{
    // This surface supplies fitting parameters for the opposite skin only.
    // Thickness and error are still measured against the original support.
    const double seedTolerance = thickness*.05;
    for (const int maxSpans : {6,10,16}) {
        GeomConvert_ApproxSurface fit(source,seedTolerance,GeomAbs_C1,GeomAbs_C1,4,5,maxSpans,1);
        if (!fit.IsDone() || !std::isfinite(fit.MaxError()) || fit.MaxError()>seedTolerance) continue;
        const auto compact = fit.Surface();
        if (compact.IsNull() || !CanFitOppositeSkin(*compact)) continue;
        double u0,u1,v0,v1;
        compact->Bounds(u0,u1,v0,v1);
        if (std::abs(u0-domain.u0)<=Precision::PConfusion() && std::abs(u1-domain.u1)<=Precision::PConfusion()
            && std::abs(v0-domain.v0)<=Precision::PConfusion() && std::abs(v1-domain.v1)<=Precision::PConfusion())
            return compact;
    }
    return {};
}
}
static Out BuildCorrectedThicken(modeling::KernelShapeHandle source, double thickness,
    fabrication::ThicknessPlacement placement, const geometry::GeometryTolerance& tolerance, bool fitTrimmed,
    CorrectedFitBoundary* fit = nullptr)
{
    try {
        if(!std::isfinite(thickness)||thickness<=tolerance.modelLinearMm)return Refused("厚みが許容値以下です。");
        TopoDS_Shape original;if(!LookupShape(source,original))return Refused("元の面がありません。");
        const auto copy=BRepBuilderAPI_Copy(original,true,false).Shape();TopExp_Explorer faces(copy,TopAbs_FACE);
        if(!faces.More())return Refused("元の面がありません。");
        auto face=TopoDS::Face(faces.Current());faces.Next();
        if(faces.More())return Refused("補正は1枚の連続した曲面に対応しています。面を分けて指定してください。");
        Domain d;BRepTools::UVBounds(face,d.u0,d.u1,d.v0,d.v1);
        if (!std::isfinite(d.u0 + d.u1 + d.v0 + d.v1) || d.u1 <= d.u0 || d.v1 <= d.v0)
            return Refused("曲面の有限な範囲を特定できません。");
        const bool rectangular = Rectangle(face, d);
        const auto originalSpline = Surface::DownCast(BRep_Tool::Surface(face));
        if ((!fitTrimmed && !rectangular) || (fitTrimmed &&
            (originalSpline.IsNull() || placement == fabrication::ThicknessPlacement::Centered)))
            return Refused("この面の外周と開口を保てる反対面を作れませんでした。");
        if (!fitTrimmed && rectangular && !originalSpline.IsNull()) {
            const auto canonical=CanonicalRectangularThickenFace(face,tolerance.modelLinearMm);
            if(!canonical)return Refused("元の面の輪郭を安全に再構成できません。穴や切欠きを埋めずに処理を中止しました。");
            face=TopoDS::Face(*canonical);
        }
        auto base = fitTrimmed ? Surface::DownCast(originalSpline->Copy())
            : GeomConvert::SurfaceToBSplineSurface(BRep_Tool::Surface(face));
        if(base->IsUPeriodic()||base->IsVPeriodic())return Refused("周期面の補正には対応していません。一定厚みを使ってください。");
        base->Segment(d.u0,d.u1,d.v0,d.v1);
        if(base->NbUPoles()>32768/base->NbVPoles())return Refused("補正面が複雑すぎます。面を分けてください。");
        auto fitSupport = base;
        if (fitTrimmed && !CanFitOppositeSkin(*base)) {
            fitSupport = CompactFittingSupport(base,d,thickness);
            if (fitSupport.IsNull()) return Refused("反対面補正を計算できる制御点数を超えています。");
        }
        const double sign=face.Orientation()==TopAbs_REVERSED?-1:1;
        // Limit angular uncertainty by the allowed positional error at this wall
        // thickness. Cross products avoid rounding cos(small angle) to one.
        const double sine=std::sin(std::max(tolerance.modelAngularRad,tolerance.modelLinearMm/thickness));
        const double sineTolerance2=sine*sine;
        NormalField field(base,d,sign,sineTolerance2);
        const auto normals=SmoothedNormals(fitSupport,field,thickness);
        const double a=placement==fabrication::ThicknessPlacement::Centered?-thickness*.5:0;
        const double b=placement==fabrication::ThicknessPlacement::Inside?-thickness:
            placement==fabrication::ThicknessPlacement::Centered?thickness*.5:thickness;
        const double precision=std::max(1e-9,thickness*.0002);
        const auto first=a==0?base:Opposite(base,normals,a,precision);
        const auto stations = fitTrimmed ? SampleTrimmedFace(face, fitSupport, d, field)
                                         : std::vector<OppositeSkinSample>{};
        const auto last = fitTrimmed ? FitOppositeSkin(fitSupport,stations,normals,sign,b,tolerance)
                                     : Opposite(base,normals,b,precision);
        bool intersects = false;
        const auto formWall = [&](const Surface& skin) -> Out {
            intersects = false;
            ThickenedSolid result;
            result.thicknessMm = thickness;
            result.corrected = true;
            if (!Measure(base,field,first,skin,d,sign,a,b,thickness,tolerance.modelLinearMm,sineTolerance2,
                         result,fitTrimmed ? &face : nullptr))
                return Refused("反対面の向き、厚み、位置ずれの検査に失敗しました。厚みを小さくするか面を分けてください。");
            const double sewing = std::max(1e-7,tolerance.modelLinearMm);
            BRepBuilderAPI_Sewing sew(sewing);
            // One-sided thickness keeps the exact input face in the shell.
            sew.Add(a==0 ? face : BRepBuilderAPI_MakeFace(first,sewing).Face());
            if (fitTrimmed) {
                if (!AddTrimmedSkin(sew, face, skin, sewing))
                    return Refused("反対面の外周と開口の縁を閉じられませんでした。");
            } else {
                sew.Add(BRepBuilderAPI_MakeFace(skin,sewing).Face());
                for (int side=0; side<4; ++side) sew.Add(Cap(first,skin,d,side,sewing));
            }
            sew.Perform();
            if (sew.SewedShape().ShapeType()!=TopAbs_SHELL) return Refused("厚みの側面を閉じられませんでした。");
            auto solid = BRepBuilderAPI_MakeSolid(TopoDS::Shell(sew.SewedShape())).Solid();
            GProp_GProps mass;
            VolumeProperties(solid,mass);
            if (mass.Mass()<0) solid.Reverse();
            result.handle = StoreShape(solid);
            const auto check = CheckSolidForExport(result.handle,tolerance.modelLinearMm);
            if (!check.HasValue() || !check.Value().Ok()
                || !ThickeningContainsSourceBounds(face,solid,tolerance.modelLinearMm)) {
                intersects = check.HasValue() && check.Value().closed && check.Value().positiveVolume
                             && !check.Value().selfIntersectionFree;
                ReleaseShape(result.handle);
                return Refused("補正した立体が閉鎖性・体積・自己交差の安全検査に通りませんでした。");
            }
            result.volumeMm3 = check.Value().volumeMm3;
            const auto edges = OutputEdges(result.handle,tolerance.modelLinearMm);
            if (edges.HasValue()) result.edges = edges.Value();
            if (fit && fitTrimmed && a == 0) *fit = {face, skin};
            return Out::Success(std::move(result));
        };
        auto result = last.IsNull() ? Refused("元の面に沿う安全な反対面を近似できませんでした。") : formWall(last);
        if (result.HasValue() || !fitTrimmed) return result;
        if (fitSupport == base) {
            // The tangent seam repair requires the same spline basis on both skins.
            if (!intersects) return result;
            const auto repaired = RepairOppositeSkinSeamEnds(base,last,stations,b,tolerance);
            if (!repaired.IsNull()) {
                result = formWall(repaired);
                if (result.HasValue()) return result;
            }
            if (rectangular) return result;

            // A nearby offset can give a different fit at a trimmed edge.
            // Apply only the scaled displacement to the original spline basis,
            // then validate the wall against the requested thickness as usual.
            constexpr double seedScale = 1.1;
            const auto seedNormals = SmoothedNormals(base, field, thickness * seedScale);
            const auto seed = FitOppositeSkin(base, stations, seedNormals, sign, b * seedScale, tolerance);
            if (seed.IsNull()) return result;
            for (int u = 1; u <= seed->NbUPoles(); ++u) for (int v = 1; v <= seed->NbVPoles(); ++v) {
                const auto& origin = base->Pole(u, v);
                const auto shift = gp_Vec(origin, seed->Pole(u, v)) / seedScale;
                seed->SetPole(u, v, origin.Translated(shift));
            }
            auto retry = formWall(seed);
            return retry.HasValue() ? std::move(retry) : std::move(result);
        }

        if (!rectangular || !HasPlanarSupportingEnd(*base, tolerance.modelLinearMm)) return result;
        // Compact knot stations can miss a narrow turn near an original end.
        // Fit to the exact support there and close the cap on its proven plane.
        const auto exactStations = SampleTrimmedFace(face, base, d, field, true);
        const auto exactFit = FitOppositeSkin(fitSupport, exactStations, normals, sign, b, tolerance, base.get());
        if (exactFit.IsNull()) return result;
        const auto closed = CloseOppositeSkinAtSupportingEnd(*base, *exactFit, tolerance.modelLinearMm);
        return closed.IsNull() ? std::move(result) : formWall(closed);
    } catch(const Standard_Failure& e) {return Out::Failure(base::MakeError(kThickenFailed,"厚みの反対面を補正できませんでした。",e.what()));}
      catch(const std::exception& e) {return Out::Failure(base::MakeError(kThickenFailed,"厚みの反対面を補正できませんでした。",e.what()));}
}

Out CorrectedThicken(modeling::KernelShapeHandle source, double thickness,
    fabrication::ThicknessPlacement placement, const geometry::GeometryTolerance& tolerance)
{
    return BuildCorrectedThicken(source, thickness, placement, tolerance, false);
}

std::optional<ThickenedSolid> FitTrimmedCorrectedThicken(modeling::KernelShapeHandle source, double thickness,
    fabrication::ThicknessPlacement placement, const geometry::GeometryTolerance& tolerance, CorrectedFitBoundary* fit)
{
    auto result = BuildCorrectedThicken(source, thickness, placement, tolerance, true, fit);
    if (!result.HasValue()) return {};
    return std::move(result.Value());
}

static std::optional<TopoDS_Solid> SewFittedStartWall(BRepBuilderAPI_Sewing& shell,
    const TopoDS_Face& retained, const Surface& opposite, double sewing)
{
    // Both skins share a UV bridge. Follow the trimmed boundary on each skin.
    shell.SetMaxTolerance(sewing);
    shell.Add(retained);
    if (!AddTrimmedSkin(shell, retained, opposite, sewing)) return {};
    shell.Perform();
    const auto& stitched = shell.SewedShape();
    if (stitched.IsNull() || stitched.ShapeType() != TopAbs_SHELL || shell.NbFreeEdges()
        || shell.NbMultipleEdges()) return {};
    auto solid = BRepBuilderAPI_MakeSolid(TopoDS::Shell(stitched)).Solid();
    GProp_GProps mass;
    VolumeProperties(solid, mass);
    if (mass.Mass() < 0.) solid.Reverse();
    return solid;
}

std::optional<TopoDS_Solid> BuildFittedStartWall(const CorrectedFitBoundary& fit,
    const TopoDS_Face& start, const TopoDS_Face& retained, double sewing)
{
    if (fit.source.IsNull() || fit.opposite.IsNull() || start.IsNull() || retained.IsNull()) return {};
    // The fit preserves the source parameters on a deep copy of the support.
    // Compare the Boolean result with the original face used in that cut.
    TopLoc_Location startLocation, remainingLocation;
    const auto startSupport = BRep_Tool::Surface(start, startLocation);
    if (BRep_Tool::Surface(retained, remainingLocation) != startSupport || remainingLocation != startLocation)
        return {};
    BRepBuilderAPI_Sewing shell(sewing);
    return SewFittedStartWall(shell, retained, fit.opposite, sewing);
}

std::optional<TopoDS_Solid> TrimOccupiedFittedStart(const CorrectedFitBoundary& fit,
    const TopoDS_Solid& obstacle, double tolerance)
try {
    if (fit.source.IsNull() || fit.opposite.IsNull()) return {};

    const double sourceArea = FaceArea(fit.source);
    if (!(sourceArea > 0.) || !std::isfinite(sourceArea)) return {};
    const double areaTolerance = tolerance * std::sqrt(sourceArea);
    TopLoc_Location sourceLocation;
    const auto sourceSupport = BRep_Tool::Surface(fit.source, sourceLocation);
    for (const double sewing : {std::max(1e-7, tolerance), 1e-5}) {
        if (sewing < tolerance) continue;
        BRepAlgoAPI_Splitter split;
        if (!DivideAtObstacle(split, fit.source, obstacle, sewing)) continue;

        TopoDS_Face retained;
        double area = 0., removed = 0.;
        for (TopExp_Explorer it(split.Shape(), TopAbs_FACE); it.More(); it.Next()) {
            const auto face = TopoDS::Face(it.Current());
            if (!BRepCheck_Analyzer(face).IsValid()) return {};
            TopLoc_Location faceLocation;
            if (BRep_Tool::Surface(face, faceLocation) != sourceSupport || faceLocation != sourceLocation) return {};
            const double patchArea = FaceArea(face);
            if (!(patchArea > 0.) || !std::isfinite(patchArea)) return {};
            BRepAlgoAPI_Common common;
            if (!DivideAtObstacle(common, face, obstacle)) return {};
            if (!TopExp_Explorer(common.Shape(), TopAbs_FACE).More()) {
                if (!retained.IsNull()) return {};
                retained = face;
            } else {
                const auto commonArea = FaceArea(common.Shape());
                if (!std::isfinite(commonArea) || std::abs(commonArea - patchArea) > tolerance * std::sqrt(patchArea))
                    return {};
                removed += patchArea;
            }
            area += patchArea;
        }
        if (retained.IsNull() || removed <= areaTolerance || std::abs(area - sourceArea) > areaTolerance) continue;

        BRepBuilderAPI_Sewing shell(sewing);
        const auto solid = SewFittedStartWall(shell, retained, fit.opposite, sewing);
        if (!solid) continue;

        // This fallback only applies when erasing the occupied start clears the
        // entire obstacle. Other intersections still need the regular stop path.
        BRepAlgoAPI_Common overlap;
        if (!DivideAtObstacle(overlap, *solid, obstacle) || TopExp_Explorer(overlap.Shape(), TopAbs_SOLID).More())
            continue;
        const auto handle = StoreShape(*solid);
        const auto check = CheckSolidForExport(handle, tolerance);
        ReleaseShape(handle);
        if (check.HasValue() && check.Value().Ok()) return solid;
    }
    return {};
} catch (const Standard_Failure&) {
    return {};
}
}
#else
namespace kachakacha::v2::kernel::detail {
base::Result<ThickenedSolid> CorrectedThicken(modeling::KernelShapeHandle,double,fabrication::ThicknessPlacement,const geometry::GeometryTolerance&) {
    return base::Result<ThickenedSolid>::Failure(base::MakeError(kThickenFailed,"幾何カーネルがありません。"));
}
std::optional<ThickenedSolid> FitTrimmedCorrectedThicken(modeling::KernelShapeHandle, double,
    fabrication::ThicknessPlacement, const geometry::GeometryTolerance&, CorrectedFitBoundary*)
{
    return {};
}
}
#endif
