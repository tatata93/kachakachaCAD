#include "kachakacha/kernel/OcctMassProperties.h"
#ifdef KACHACAD_V2_WITH_OCCT
#include <TopoDS_Wire.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <Geom2dAdaptor_Curve.hxx>
#include <Adaptor3d_CurveOnSurface.hxx>
#include <Geom_BezierCurve.hxx>
#include <GeomAdaptor_Curve.hxx>
#include <GeomLib_CheckCurveOnSurface.hxx>
#include <BRepGProp.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <TopAbs_Orientation.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <GProp_GProps.hxx>
#include <ShapeUpgrade_ShapeDivideContinuity.hxx>
#include <Standard_Failure.hxx>
#include <TopoDS_Shape.hxx>
#include <cmath>
#include <algorithm>
#include <sstream>
#include <iomanip>
#include <BRepAdaptor_Curve2d.hxx>
#include <Geom2d_BSplineCurve.hxx>
#include <Geom2d_BezierCurve.hxx>
#include <Geom2d_Line.hxx>
#include <Geom2d_TrimmedCurve.hxx>
#include <Geom2dAPI_InterCurveCurve.hxx>
#include <gp_Pnt2d.hxx>
#include <BRepTools.hxx>
#include <BRep_Tool.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Edge.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepCheck_Shell.hxx>
#include <BRepLib_CheckCurveOnSurface.hxx>
#include <TopExp.hxx>
#include <TopoDS_Iterator.hxx>
#include <TopoDS_Shell.hxx>
#include <numeric>
#include "kachakacha/kernel/OcctSolidTopology.h"
#include <gp_Vec.hxx>
#include <gp_Pln.hxx>
#include <gp_Vec2d.hxx>
#include <NCollection_Array1.hxx>
#include <array>
#include <vector>
#include <optional>
#include <string>
#include <utility>

namespace kachakacha::v2::kernel::detail {
namespace {
bool Accurate(double error,const GProp_GProps& p) {
    return std::isfinite(error)&&error>=0&&error<=1e-8&&std::isfinite(p.Mass());
}
TopoDS_Shape DividedCopy(const TopoDS_Shape& shape) {
    BRepBuilderAPI_Copy copy(shape,true,false);
    ShapeUpgrade_ShapeDivideContinuity split(copy.Shape());
    split.SetSurfaceCriterion(GeomAbs_C3);split.SetBoundaryCriterion(GeomAbs_C3);
    split.SetPCurveCriterion(GeomAbs_C3);split.SetTolerance(1e-7);split.Perform();
    return split.Result();
}
struct VolumeMeasurement {
    GProp_GProps properties;
    double error=0;
};

std::optional<VolumeMeasurement> MeasureDividedCopy(const TopoDS_Shape& shape,bool centroid) {
    const auto divided=DividedCopy(shape);
    if(divided.IsNull()||!BRepCheck_Analyzer(divided).IsValid())return std::nullopt;
    VolumeMeasurement measurement;
    measurement.error=BRepGProp::VolumePropertiesGK(divided,measurement.properties,1e-10,false,true,centroid,false);
    return measurement;
}

struct Quadrature {
    std::vector<double> nodes,weights;
    explicit Quadrature(int n) :nodes(n),weights(n) {
        const double pi=std::acos(-1.0);
        for(int i=0;i<(n+1)/2;++i) {
            double x=std::cos(pi*(i+.75)/(n+.5)),derivative=0;
            for(int iteration=0;iteration<32;++iteration) {
                double p=1,previous=0;
                for(int k=1;k<=n;++k){const double old=p;p=((2*k-1)*x*p-(k-1)*previous)/k;previous=old;}
                derivative=n*(x*p-previous)/(x*x-1);
                const double step=p/derivative;x-=step;if(std::abs(step)<1e-15)break;
            }
            nodes[i]=-x;nodes[n-1-i]=x;
            weights[i]=weights[n-1-i]=2/((1-x*x)*derivative*derivative);
        }
    }
};
using Integral=std::array<double,4>;
Integral PointFlux(BRepAdaptor_Surface& surface,const gp_Pnt& origin,double u,double v,bool centroid) {
    gp_Pnt p;gp_Vec du,dv;surface.D1(u,v,p,du,dv);
    const gp_Vec r(origin,p);const double flux=r.Dot(du.Crossed(dv));
    return {flux/3,centroid?r.X()*flux/4:0,centroid?r.Y()*flux/4:0,centroid?r.Z()*flux/4:0};
}
Integral Flux(BRepAdaptor_Surface& surface,const gp_Pnt& origin,double u0,double u1,
    double v0,double v1,const Quadrature& rule,bool centroid) {
    Integral sum{};const double hu=(u1-u0)*.5,hv=(v1-v0)*.5;
    for(std::size_t i=0;i<rule.nodes.size();++i)for(std::size_t j=0;j<rule.nodes.size();++j) {
        const auto value=PointFlux(surface,origin,(u0+u1)*.5+hu*rule.nodes[i],(v0+v1)*.5+hv*rule.nodes[j],centroid);
        const double weight=hu*hv*rule.weights[i]*rule.weights[j];
        for(int k=0;k<(centroid?4:1);++k)sum[k]+=value[k]*weight;
    }
    return sum;
}
Integral Integrate(BRepAdaptor_Surface& surface,const gp_Pnt& origin,double u0,double u1,
    double v0,double v1,bool centroid,int depth,Integral& error) {
    static const Quadrature coarse(8),fine(12);
    const auto a=Flux(surface,origin,u0,u1,v0,v1,coarse,centroid);
    const auto b=Flux(surface,origin,u0,u1,v0,v1,fine,centroid);
    double difference=0;
    for(int k=0;k<(centroid?4:1);++k)difference=std::max(difference,std::abs(a[k]-b[k])/std::max(1.0,std::abs(b[k])));
    if(difference<1e-10||depth==8){
        for(int k=0;k<(centroid?4:1);++k)error[k]+=std::abs(a[k]-b[k]);
        return b;
    }
    Integral sum{};const double um=(u0+u1)*.5,vm=(v0+v1)*.5;
    for(int u=0;u<2;++u)for(int v=0;v<2;++v){
        const auto cell=Integrate(surface,origin,u?um:u0,u?u1:um,v?vm:v0,v?v1:vm,centroid,depth+1,error);
        for(int k=0;k<4;++k)sum[k]+=cell[k];
    }
    return sum;
}
bool RectangularEdge(const BRepAdaptor_Curve2d& curve,double u0,double u1,double v0,double v1) {
    const double tu=std::max(1e-12,(u1-u0)*1e-10),tv=std::max(1e-12,(v1-v0)*1e-10);
    const auto first=curve.Value(curve.FirstParameter()),last=curve.Value(curve.LastParameter());
    const bool vertical=std::abs(first.X()-last.X())<=tu&&
        (std::abs(first.X()-u0)<=tu||std::abs(first.X()-u1)<=tu);
    const bool horizontal=std::abs(first.Y()-last.Y())<=tv&&
        (std::abs(first.Y()-v0)<=tv||std::abs(first.Y()-v1)<=tv);
    if(!vertical&&!horizontal)return false;
    if(curve.GetType()==GeomAbs_Line)return true;
    // STEP may encode a straight UV trim as a rational spline. Prove that its
    // whole control hull lies on a rectangle edge; endpoint sampling is not enough.
    const auto contained=[&](const auto& spline) {
        for(int i=1;i<=spline->NbPoles();++i) {
            if(!(spline->Weight(i)>0))return false;
            const auto p=spline->Pole(i);
            if(vertical&&(std::abs(p.X()-first.X())>tu||p.Y()<v0-tv||p.Y()>v1+tv))return false;
            if(horizontal&&(std::abs(p.Y()-first.Y())>tv||p.X()<u0-tu||p.X()>u1+tu))return false;
        }
        return true;
    };
    if(curve.GetType()==GeomAbs_BSplineCurve) {
        return contained(curve.BSpline());
    }
    if(curve.GetType()==GeomAbs_BezierCurve) {
        return contained(curve.Bezier());
    }
    return false;
}
bool Rectangle(const TopoDS_Face& face,double u0,double u1,double v0,double v1) {
    int wires=0;for(TopExp_Explorer e(face,TopAbs_WIRE);e.More();e.Next())++wires;
    if(wires!=1)return false;
    for(TopExp_Explorer e(face,TopAbs_EDGE);e.More();e.Next()) {
        const auto edge=TopoDS::Edge(e.Current());if(BRep_Tool::Degenerated(edge))continue;
        if(!RectangularEdge(BRepAdaptor_Curve2d(edge,face),u0,u1,v0,v1))return false;
    }
    return true;
}
struct Estimate {Integral value{},error{};};
template<class Function>
Estimate LineRule(const Function& function,double first,double last,const Quadrature& rule,bool centroid) {
    Estimate result;const double half=(last-first)*.5;
    for(std::size_t i=0;i<rule.nodes.size();++i) {
        const auto sample=function((first+last)*.5+half*rule.nodes[i]);
        const double weight=half*rule.weights[i];
        for(int k=0;k<(centroid?4:1);++k) {
            result.value[k]+=sample.value[k]*weight;
            result.error[k]+=sample.error[k]*std::abs(weight);
        }
    }
    return result;
}
template<class Function>
Estimate LineIntegral(const Function& function,double first,double last,bool centroid,int depthLimit,int depth=0) {
    static const Quadrature coarse(8),fine(12);
    const auto a=LineRule(function,first,last,coarse,centroid);
    auto b=LineRule(function,first,last,fine,centroid);double difference=0;
    for(int k=0;k<(centroid?4:1);++k)
        difference=std::max(difference,std::abs(a.value[k]-b.value[k])/std::max(1.,std::abs(b.value[k])));
    if(difference<1e-10||depth==depthLimit) {
        for(int k=0;k<(centroid?4:1);++k)b.error[k]+=std::abs(a.value[k]-b.value[k]);
        return b;
    }
    const double mid=(first+last)*.5;
    auto left=LineIntegral(function,first,mid,centroid,depthLimit,depth+1);
    const auto right=LineIntegral(function,mid,last,centroid,depthLimit,depth+1);
    for(int k=0;k<4;++k){left.value[k]+=right.value[k];left.error[k]+=right.error[k];}
    return left;
}
void AddTrimCrossings(const occ::handle<Geom2d_Curve>& trimmed,
    const occ::handle<Geom2d_Curve>& line, double first, double last, std::vector<double>& cuts)
{
    Geom2dAPI_InterCurveCurve crossing(trimmed, line, 1e-12);
    if (!crossing.Intersector().IsDone()) throw Standard_Failure("Trim integration span intersection failed");
    for (int i = 1; i <= crossing.NbPoints(); ++i) {
        const double t = crossing.Intersector().Point(i).ParamOnFirst();
        if (t > first && t < last) cuts.push_back(t);
    }
}


// On the certified STEP analysis copy, adjacent trim pcurves can end at
// distinct UV positions for the same topological vertex. Integrals use a
// short connector and its ruled cap, bounded by that vertex's tolerance.
struct TrimGap {
    gp_Pnt2d start;
    gp_Pnt2d finish;
    gp_Pnt vertex;
    double tolerance;

    Geom2dAdaptor_Curve Curve() const
    {
        NCollection_Array1<gp_Pnt2d> poles(1, 2);
        poles(1) = start;
        poles(2) = finish;
        return Geom2dAdaptor_Curve(new Geom2d_BezierCurve(poles));
    }
};

std::vector<TrimGap> TrimGaps(const TopoDS_Face& face, const BRepAdaptor_Surface& surface,
    double gapBudgetMm)
{
    std::vector<TrimGap> gaps;
    for (TopExp_Explorer wires(face, TopAbs_WIRE); wires.More(); wires.Next()) {
        const auto wire = TopoDS::Wire(wires.Current());
        std::vector<TopoDS_Edge> edges;
        int expected = 0;
        for (TopExp_Explorer e(wire, TopAbs_EDGE); e.More(); e.Next()) ++expected;
        for (BRepTools_WireExplorer e(wire, face); e.More(); e.Next()) edges.push_back(e.Current());
        if (expected == 0 || edges.size() != static_cast<std::size_t>(expected)) throw Standard_Failure("Incomplete ordered UV wire");
        for (std::size_t i = 0; i < edges.size(); ++i) {
            const auto& before = edges[i];
            const auto& after = edges[(i + 1) % edges.size()];
            const auto vertex = TopExp::LastVertex(before, true);
            if (vertex.IsNull() || !vertex.IsSame(TopExp::FirstVertex(after, true)))
                throw Standard_Failure("UV wire lacks topological closure");
            const BRepAdaptor_Curve2d a(before, face), b(after, face);
            const auto start = a.Value(before.Orientation() == TopAbs_REVERSED ? a.FirstParameter() : a.LastParameter());
            const auto finish = b.Value(after.Orientation() == TopAbs_REVERSED ? b.LastParameter() : b.FirstParameter());
            if (start.Distance(finish) < 1e-12) continue;
            const TrimGap gap{start, finish, BRep_Tool::Pnt(vertex),
                std::min(gapBudgetMm, BRep_Tool::Tolerance(vertex))};
            NCollection_Array1<gp_Pnt> poles(1, 2);
            poles(1) = gap.vertex;
            poles(2) = gap.vertex;
            const occ::handle<GeomAdaptor_Curve> center = new GeomAdaptor_Curve(new Geom_BezierCurve(poles));
            const occ::handle<Adaptor3d_CurveOnSurface> onSurface =
                new Adaptor3d_CurveOnSurface(gap.Curve().ShallowCopy(), surface.ShallowCopy());
            GeomLib_CheckCurveOnSurface distance(center);
            distance.Perform(onSurface);
            if (!distance.IsDone() || !std::isfinite(distance.MaxDistance()) || distance.MaxDistance() > gap.tolerance)
                throw Standard_Failure("UV gap probe exceeds its vertex budget");
            gaps.push_back(gap);
        }
    }
    return gaps;
}

// Green's theorem integrates the actual UV wires (including concave outlines
// and clockwise holes), not their bounding rectangle. The primitive is split
// at native U spans; nested quadrature errors are propagated to the final gate.
Estimate TrimmedFlux(TopoDS_Face face,BRepAdaptor_Surface& surface,const gp_Pnt& origin,
    bool centroid,int depthLimit,const std::vector<TrimGap>& gaps={}) {
    face.Orientation(TopAbs_FORWARD);
    double u0,u1,v0,v1;BRepTools::UVBounds(face,u0,u1,v0,v1);
    const int count=surface.NbUIntervals(GeomAbs_CN),vCount=surface.NbVIntervals(GeomAbs_CN);
    if(count<=0||vCount<=0||count>50000/vCount)throw Standard_Failure("Too many trim integration intervals");
    NCollection_Array1<double> us(1,count+1),vs(1,vCount+1);
    surface.UIntervals(us,GeomAbs_CN);surface.VIntervals(vs,GeomAbs_CN);
    const auto primitive=[&](double u,double v) {
        Estimate result;const double first=std::min(u0,u),last=std::max(u0,u);
        std::vector<double> cuts{first};
        for(int i=1;i<=count+1;++i)if(us(i)>first&&us(i)<last)cuts.push_back(us(i));
        cuts.push_back(last);
        for(std::size_t i=1;i<cuts.size();++i) {
            const auto part=LineIntegral([&](double x){return Estimate{PointFlux(surface,origin,x,v,centroid),{}};},cuts[i-1],cuts[i],centroid,depthLimit);
            for(int k=0;k<(centroid?4:1);++k){result.value[k]+=(u<u0?-1:1)*part.value[k];result.error[k]+=part.error[k];}
        }
        return result;
    };
    Estimate result;
    const auto integrateCurve=[&](const auto& curve, TopAbs_Orientation orientation) {
        if(curve.GetType()==GeomAbs_Line&&curve.Line().Direction().Y()==0.0)return;
        const int intervals=curve.NbIntervals(GeomAbs_CN);
        if(intervals<=0||intervals>50000)throw Standard_Failure("Too many trim boundary intervals");
        NCollection_Array1<double> ts(1,intervals+1);curve.Intervals(ts,GeomAbs_CN);
        std::vector<double> cuts;
        for(int i=1;i<=intervals+1;++i)cuts.push_back(ts(i));
        const occ::handle<Geom2d_Curve> bounded=new Geom2d_TrimmedCurve(curve.Curve(),ts(1),ts(intervals+1));
        const auto cross=[&](const NCollection_Array1<double>& knots,bool vertical) {
            for(int i=2;i<knots.Length();++i) {
                const occ::handle<Geom2d_Curve> line=new Geom2d_Line(
                    vertical?gp_Pnt2d(knots(i),0):gp_Pnt2d(0,knots(i)),vertical?gp_Dir2d(0,1):gp_Dir2d(1,0));
                AddTrimCrossings(bounded, line, ts(1), ts(intervals+1), cuts);
            }
        };
        // A small feature between quadrature nodes must not disappear simply
        // because both rules miss the same narrow surface knot interval.
        cross(us,true);cross(vs,false);
        std::sort(cuts.begin(),cuts.end());cuts.erase(std::unique(cuts.begin(),cuts.end()),cuts.end());
        if(cuts.size()>50000)throw Standard_Failure("Too many trim integration crossings");
        for(std::size_t i=1;i<cuts.size();++i) {
            const auto part=LineIntegral([&](double t){
                gp_Pnt2d p;gp_Vec2d derivative;curve.D1(t,p,derivative);
                if(derivative.Y()==0.0)return Estimate{};
                auto value=primitive(p.X(),p.Y());
                for(int k=0;k<(centroid?4:1);++k){value.value[k]*=derivative.Y();value.error[k]*=std::abs(derivative.Y());}
                return value;
            },cuts[i-1],cuts[i],centroid,depthLimit);
            for(int k=0;k<(centroid?4:1);++k) {
                result.value[k]+=(orientation==TopAbs_REVERSED?-1:1)*part.value[k];
                result.error[k]+=part.error[k];
            }
        }
    };
    for(TopExp_Explorer e(face,TopAbs_EDGE);e.More();e.Next()) {
        const auto edge=TopoDS::Edge(e.Current());
        if(edge.Orientation()==TopAbs_INTERNAL||edge.Orientation()==TopAbs_EXTERNAL)continue;
        integrateCurve(BRepAdaptor_Curve2d(edge,face),edge.Orientation());
    }
    for (const auto& gap : gaps) integrateCurve(gap.Curve(), TopAbs_FORWARD);
    return result;
}
class IntegratedProperties final:public GProp_GProps {
public:
    IntegratedProperties(const Integral& value,const gp_Pnt& origin,bool centroid) {
        dim=value[0];loc=origin;g=centroid&&std::abs(dim)>1e-20?
            gp_Pnt(value[1]/dim,value[2]/dim,value[3]/dim):gp_Pnt(0,0,0);
        inertia=gp_Mat(0,0,0,0,0,0,0,0,0);
    }
};
struct OffsetEstimate {
    Estimate flux;
    bool hasCurvedTrim=false;
};

OffsetEstimate MeasureOffsetVolume(const TopoDS_Shape& shape,const gp_Pnt& origin,
    bool centroid,int trimDepthLimit) {
    OffsetEstimate measured;
    auto& sum=measured.flux.value;
    auto& error=measured.flux.error;
    for(TopExp_Explorer e(shape,TopAbs_FACE);e.More();e.Next()) {
        const auto face=TopoDS::Face(e.Current());BRepAdaptor_Surface s(face,true);
        const double sign=face.Orientation()==TopAbs_REVERSED?-1:1;
        if(s.GetType()==GeomAbs_Plane) {
            GProp_GProps area;
            const double relative=BRepGProp::SurfaceProperties(face,area,1e-10);
            if (!Accurate(relative,area)) {
                // A thin planar cap can have an unstable area estimate. Use
                // its oriented trim curves with the same global error gate.
                measured.hasCurvedTrim = true;
                const auto trimmed = TrimmedFlux(face, s, origin, centroid, trimDepthLimit);
                for (int k=0; k<(centroid?4:1); ++k) {
                    sum[k] += sign*trimmed.value[k];
                    error[k] += trimmed.error[k];
                }
                continue;
            }
            const gp_Vec r(origin,area.CentreOfMass());
            const double flux=sign*area.Mass()*r.Dot(gp_Vec(s.Plane().Axis().Direction()));
            sum[0]+=flux/3;
            if(centroid){sum[1]+=r.X()*flux/4;sum[2]+=r.Y()*flux/4;sum[3]+=r.Z()*flux/4;}
            error[0]+=std::abs(flux/3)*relative;
            if(centroid){error[1]+=std::abs(r.X()*flux/4)*relative;error[2]+=std::abs(r.Y()*flux/4)*relative;error[3]+=std::abs(r.Z()*flux/4)*relative;}
            continue;
        }
        double u0,u1,v0,v1;BRepTools::UVBounds(face,u0,u1,v0,v1);
        if(!Rectangle(face,u0,u1,v0,v1)) {
            measured.hasCurvedTrim=true;
            const auto trimmed=TrimmedFlux(face,s,origin,centroid,trimDepthLimit);
            for(int k=0;k<(centroid?4:1);++k){sum[k]+=sign*trimmed.value[k];error[k]+=trimmed.error[k];}
            continue;
        }
        const int nu=s.NbUIntervals(GeomAbs_CN),nv=s.NbVIntervals(GeomAbs_CN);
        if(nu<=0||nv<=0||nu>50000/nv)throw Standard_Failure("Too many surface integration intervals");
        NCollection_Array1<double> us(1,nu+1),vs(1,nv+1);s.UIntervals(us,GeomAbs_CN);s.VIntervals(vs,GeomAbs_CN);
        for(int u=1;u<=nu;++u)for(int v=1;v<=nv;++v) {
            const auto value=Integrate(s,origin,us(u),us(u+1),vs(v),vs(v+1),centroid,0,error);
            for(int k=0;k<4;++k)sum[k]+=sign*value[k];
        }
    }
    return measured;
}

bool MeetsOffsetAccuracy(const Estimate& estimate,bool centroid) {
    for(int k=0;k<(centroid?4:1);++k) {
        const double value=estimate.value[k],error=estimate.error[k];
        if(!std::isfinite(value)||!std::isfinite(error)||error>std::max(1e-10,std::abs(value)*1e-8))
            return false;
    }
    return true;
}

// An independent integration of the same UV domain. Sweep each oriented trim
// from a common parameter point. The signed Jacobians cancel outside the face
// and inside holes, even if the reference point is outside the trim.
Estimate RadialTrimVolume(TopoDS_Face face, BRepAdaptor_Surface& surface, const gp_Pnt& origin, const std::vector<TrimGap>& gaps)
{
    face.Orientation(TopAbs_FORWARD);
    double u0, u1, v0, v1;
    BRepTools::UVBounds(face, u0, u1, v0, v1);
    const double uPole = std::midpoint(u0, u1), vPole = std::midpoint(v0, v1);
    const int nu = surface.NbUIntervals(GeomAbs_CN), nv = surface.NbVIntervals(GeomAbs_CN);
    if (nu <= 0 || nv <= 0 || nu > 50000 / nv) throw Standard_Failure("Trim interval limit");
    NCollection_Array1<double> us(1, nu + 1), vs(1, nv + 1);
    surface.UIntervals(us, GeomAbs_CN);
    surface.VIntervals(vs, GeomAbs_CN);
    Estimate total;
    const auto integrateCurve=[&](const auto& trim,double sign) {
        const int count = trim.NbIntervals(GeomAbs_CN);
        if (count <= 0 || count > 50000) throw Standard_Failure("Trim interval limit");
        NCollection_Array1<double> trimKnots(1, count + 1);
        trim.Intervals(trimKnots, GeomAbs_CN);
        std::vector<double> cuts;
        for (int i = 1; i <= count + 1; ++i) cuts.push_back(trimKnots(i));
        const occ::handle<Geom2d_Curve> bounded =
            new Geom2d_TrimmedCurve(trim.Curve(), trimKnots(1), trimKnots(count + 1));
        const auto intersect = [&](const gp_Pnt2d& point, const gp_Dir2d& direction) {
            const occ::handle<Geom2d_Curve> line = new Geom2d_Line(point, direction);
            AddTrimCrossings(bounded, line, trimKnots(1), trimKnots(count + 1), cuts);
        };
        for (int i = 2; i <= nu; ++i) intersect(gp_Pnt2d(us(i), 0), gp_Dir2d(0, 1));
        for (int i = 2; i <= nv; ++i) intersect(gp_Pnt2d(0, vs(i)), gp_Dir2d(1, 0));
        for (int i = 2; i <= nu; ++i) for (int j = 2; j <= nv; ++j) {
            const gp_Vec2d ray(gp_Pnt2d(uPole, vPole), gp_Pnt2d(us(i), vs(j)));
            if (ray.SquareMagnitude() > 1e-24) intersect(gp_Pnt2d(uPole, vPole), gp_Dir2d(ray));
        }
        std::sort(cuts.begin(), cuts.end());
        cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
        if (cuts.size() > 50000) throw Standard_Failure("Trim crossing limit");
        const auto flux = [&](double t) {
            gp_Pnt2d end;
            gp_Vec2d direction;
            trim.D1(t, end, direction);
            const double du = end.X() - uPole, dv = end.Y() - vPole;
            const double determinant = du * direction.Y() - dv * direction.X();
            Estimate result;
            if (determinant == 0.) return result;
            std::vector<double> radialCuts{0., 1.};
            const auto append = [&](const auto& knots, double pole, double delta) {
                if (delta == 0.) return;
                for (int i = 2; i < knots.Length(); ++i) {
                    const double p = (knots(i) - pole) / delta;
                    if (p > 0. && p < 1.) radialCuts.push_back(p);
                }
            };
            append(us, uPole, du);
            append(vs, vPole, dv);
            std::sort(radialCuts.begin(), radialCuts.end());
            radialCuts.erase(std::unique(radialCuts.begin(), radialCuts.end()), radialCuts.end());
            for (std::size_t i = 1; i < radialCuts.size(); ++i) {
                const auto integral = LineIntegral([&](double radius) {
                    const auto value = PointFlux(surface, origin, uPole + radius*du, vPole + radius*dv, false);
                    return Estimate{Integral{value[0] * radius * determinant}, {}};
                }, radialCuts[i - 1], radialCuts[i], false, 10);
                result.value[0] += integral.value[0];
                result.error[0] += integral.error[0];
            }
            return result;
        };
        for (std::size_t i = 1; i < cuts.size(); ++i) {
            const auto row = LineIntegral(flux, cuts[i - 1], cuts[i], false, 10);
            total.value[0] += sign * row.value[0];
            total.error[0] += row.error[0];
        }
    };
    for (TopExp_Explorer edges(face, TopAbs_EDGE); edges.More(); edges.Next()) {
        const auto edge = TopoDS::Edge(edges.Current());
        if (edge.Orientation() != TopAbs_FORWARD && edge.Orientation() != TopAbs_REVERSED) continue;
        integrateCurve(BRepAdaptor_Curve2d(edge,face),edge.Orientation()==TopAbs_REVERSED?-1.:1.);
    }
    for (const auto& gap : gaps) integrateCurve(gap.Curve(),1.);
    return total;
}

double TriangleVolume(const gp_Pnt& a, const gp_Pnt& b, const gp_Pnt& c, const gp_Pnt& origin)
{
    return gp_Vec(origin, a).Dot(gp_Vec(a, b).Crossed(gp_Vec(a, c))) / 6.;
}

// The two support surfaces may represent a shared edge by different trims
// within its stored tolerance. Close both contributions on the same 3D edge.
// Integrate the ruled strips analytically across their width, plus endpoint caps.
// Values hold the volume correction followed by the shared boundary area vector.
Estimate SharedEdgeCorrection(const TopoDS_Edge& edge, const TopoDS_Face& face, const BRepAdaptor_Surface& surface,
    const gp_Pnt& anchor)
{
    if (!BRep_Tool::SameRange(edge) || !BRep_Tool::SameParameter(edge))
        throw Standard_Failure("Shared edge parameters differ");
    BRepLib_CheckCurveOnSurface check(edge, face);
    check.Perform();
    if (!check.IsDone() || !std::isfinite(check.MaxDistance()) || check.MaxDistance() > BRep_Tool::Tolerance(edge))
        throw Standard_Failure("Shared edge exceeds its tolerance");
    const BRepAdaptor_Curve curve(edge);
    const BRepAdaptor_Curve2d trim(edge, face);
    const double first = curve.FirstParameter(), last = curve.LastParameter();
    if (!(first < last) || std::abs(trim.FirstParameter() - first) > 1e-12
        || std::abs(trim.LastParameter() - last) > 1e-12)
        throw Standard_Failure("Shared edge range does not agree with the trim");
    std::vector<double> cuts{first, last};
    const auto addKnots = [&](const auto& boundary) {
        const int count = boundary.NbIntervals(GeomAbs_CN);
        if (count <= 0 || count > 50000) throw Standard_Failure("Shared edge interval limit");
        NCollection_Array1<double> values(1, count + 1);
        boundary.Intervals(values, GeomAbs_CN);
        for (int i = 2; i <= count; ++i) cuts.push_back(values(i));
    };
    addKnots(curve);
    addKnots(trim);
    std::sort(cuts.begin(), cuts.end());
    cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());

    const auto sample = [&](double t) {
        gp_Pnt2d uv;
        gp_Vec2d dUv;
        trim.D1(t, uv, dUv);
        gp_Pnt onTrim, onEdge;
        gp_Vec du, dv, edgeTangent;
        surface.D1(uv.X(), uv.Y(), onTrim, du, dv);
        curve.D1(t, onEdge, edgeTangent);
        const gp_Vec trimTangent = du*dUv.X() + dv*dUv.Y();
        const gp_Vec area = gp_Vec(anchor, onEdge).Crossed(edgeTangent) * .5;
        const double correction = -gp_Vec(anchor, onTrim)
            .Dot((trimTangent + edgeTangent).Crossed(gp_Vec(onTrim, onEdge))) / 6.;
        return Estimate{{correction, area.X(), area.Y(), area.Z()}, {}};
    };
    Estimate result;
    for (std::size_t i = 1; i < cuts.size(); ++i) {
        const auto row = LineIntegral(sample, cuts[i - 1], cuts[i], true, 10);
        for (int k = 0; k < 4; ++k) {
            result.value[k] += row.value[k];
            result.error[k] += row.error[k];
        }
    }
    const auto forward = TopoDS::Edge(edge.Oriented(TopAbs_FORWARD));
    const auto start = TopExp::FirstVertex(forward), end = TopExp::LastVertex(forward);
    if (start.IsNull() || end.IsNull()) throw Standard_Failure("Missing shared edge endpoints");
    const auto a = BRep_Tool::Pnt(start), b = BRep_Tool::Pnt(end);
    const auto p = curve.Value(first), q = curve.Value(last);
    const auto uv0 = trim.Value(first), uv1 = trim.Value(last);
    const auto t0 = surface.Value(uv0.X(), uv0.Y()), t1 = surface.Value(uv1.X(), uv1.Y());
    result.value[0] += TriangleVolume(p, t0, a, anchor) + TriangleVolume(t1, q, b, anchor);
    const auto caps = (gp_Vec(anchor,a).Crossed(gp_Vec(anchor,p)) +
        gp_Vec(anchor,q).Crossed(gp_Vec(anchor,b))) * .5;
    result.value[1] += caps.X();
    result.value[2] += caps.Y();
    result.value[3] += caps.Z();
    return result;
}

gp_Pnt TrimAnchor(const TopoDS_Face& face, const BRepAdaptor_Surface& surface)
{
    gp_XYZ sum;
    int count = 0;
    for (TopExp_Explorer vertices(face, TopAbs_VERTEX); vertices.More(); vertices.Next()) {
        sum += BRep_Tool::Pnt(TopoDS::Vertex(vertices.Current())).XYZ();
        ++count;
    }
    if (!count) throw Standard_Failure("Missing trim vertices");
    const gp_Pnt center(sum / count);
    if (surface.GetType() != GeomAbs_Plane) return center;
    const auto plane = surface.Plane();
    const gp_Vec normal(plane.Axis().Direction());
    return center.Translated(-normal * gp_Vec(plane.Location(), center).Dot(normal));
}

struct ClosedTrimFaceMeasurement {
    gp_Pnt anchor;
    double faceSign;
    Estimate sharedBoundary;
    double trimVolume;
    double trimError;
    double radialVolume;
    double radialError;
};

ClosedTrimFaceMeasurement MeasureClosedTrimFace(const TopoDS_Face& oriented,
    std::optional<double> gapBudgetMm)
{
    const double faceSign = oriented.Orientation() == TopAbs_REVERSED ? -1. : 1.;
    auto face = oriented;
    face.Orientation(TopAbs_FORWARD);
    BRepAdaptor_Surface surface(face, true);
    const auto anchor = TrimAnchor(face, surface);
    Estimate section;
    for (TopExp_Explorer edges(face, TopAbs_EDGE); edges.More(); edges.Next()) {
        const auto edge = TopoDS::Edge(edges.Current());
        if (BRep_Tool::Degenerated(edge) || (edge.Orientation() != TopAbs_FORWARD && edge.Orientation() != TopAbs_REVERSED)) continue;
        const double sign = edge.Orientation() == TopAbs_REVERSED ? -1. : 1.;
        const auto row = SharedEdgeCorrection(edge, face, surface, anchor);
        for (int k = 0; k < 4; ++k) {
            section.value[k] += sign * row.value[k];
            section.error[k] += row.error[k];
        }
    }
    const auto gaps = gapBudgetMm ? TrimGaps(face, surface, *gapBudgetMm) : std::vector<TrimGap>{};
    for (const auto& gap : gaps) {
        const auto curve = gap.Curve();
        const auto cap = LineIntegral([&](double t) {
            gp_Pnt2d uv;
            gp_Vec2d direction;
            curve.D1(t, uv, direction);
            gp_Pnt p;
            gp_Vec u,v;
            surface.D1(uv.X(), uv.Y(), p, u, v);
            if (p.Distance(gap.vertex) > gap.tolerance)
                throw Standard_Failure("UV vertex cap probe exceeds its tolerance");
            const auto tangent = u * direction.X() + v * direction.Y();
            const auto term = -gp_Vec(anchor, p).Dot(tangent.Crossed(gp_Vec(p, gap.vertex))) / 6.;
            return Estimate{Integral{term},{}};
        }, curve.FirstParameter(), curve.LastParameter(), false, 10);
        section.value[0] += cap.value[0];
        section.error[0] += cap.error[0];
    }
    const bool plane = surface.GetType() == GeomAbs_Plane;
    const auto boundaryIntegral = plane ? Estimate{} : TrimmedFlux(face, surface, anchor, false, 10, gaps);
    const auto radialIntegral = plane ? Estimate{} : RadialTrimVolume(face, surface, anchor, gaps);
    return {anchor, faceSign, section, boundaryIntegral.value[0], boundaryIntegral.error[0],
        radialIntegral.value[0], radialIntegral.error[0]};
}

void AddClosedTrimFace(const ClosedTrimFaceMeasurement& measured, const gp_Pnt& origin,
    Estimate& byTrim, Estimate& radial)
{
    const auto& section = measured.sharedBoundary;
    const gp_Vec shift(origin, measured.anchor);
    const double closureVolume = section.value[0] + shift.Dot(gp_Vec(section.value[1],section.value[2],section.value[3]))/3.;
    const double closureError = section.error[0] + (std::abs(shift.X())*section.error[1]
        + std::abs(shift.Y())*section.error[2] + std::abs(shift.Z())*section.error[3])/3.;
    byTrim.value[0] += measured.faceSign * (measured.trimVolume + closureVolume);
    byTrim.error[0] += measured.trimError + closureError;
    radial.value[0] += measured.faceSign * (measured.radialVolume + closureVolume);
    radial.error[0] += measured.radialError + closureError;
}

struct ClosedTrimMeasurements {
    std::string brep;
    std::vector<ClosedTrimFaceMeasurement> faces;
    std::string fallbackBrep;
    std::optional<GProp_GProps> fallback;
};

std::optional<GProp_GProps> ClosedPeriodicTrimVolume(const TopoDS_Shape& input, const gp_Pnt* reference,
    std::optional<double> gapBudgetMm = std::nullopt, ClosedTrimMeasurements** fallbackCache = nullptr)
{
    try {
        const auto shape = UnwrapSingleSolid(input);
        if (shape.ShapeType() != TopAbs_SOLID || shape.NbChildren() != 1) return std::nullopt;
        bool hasOffset = false, hasPeriodicTrim = false;
        for (TopExp_Explorer entries(shape, TopAbs_FACE); entries.More(); entries.Next()) {
            const auto face = TopoDS::Face(entries.Current());
            if (face.NbChildren() == 0 || (face.Orientation() != TopAbs_FORWARD && face.Orientation() != TopAbs_REVERSED))
                return std::nullopt;
            const BRepAdaptor_Surface surface(face, true);
            hasOffset = hasOffset || surface.GetType() == GeomAbs_OffsetSurface;
            if (surface.IsUClosed() || surface.IsVClosed()) {
                double u0, u1, v0, v1;
                BRepTools::UVBounds(face, u0, u1, v0, v1);
                if (!std::isfinite(u0 + u1 + v0 + v1)) return std::nullopt;
                hasPeriodicTrim = hasPeriodicTrim || !Rectangle(face, u0, u1, v0, v1);
            }
        }
        if (!hasOffset || !hasPeriodicTrim) return std::nullopt;
        const TopoDS_Iterator child(shape, true, true);
        if (!child.More() || child.Value().ShapeType() != TopAbs_SHELL
            || BRepCheck_Shell(TopoDS::Shell(child.Value())).Closed(false) != BRepCheck_NoError
            || !BRepCheck_Analyzer(shape).IsValid()) return std::nullopt;
        gp_Pnt origin;
        if (reference) origin = *reference;
        else for (TopExp_Explorer vertex(shape, TopAbs_VERTEX); vertex.More(); vertex.Next()) {
            origin = BRep_Tool::Pnt(TopoDS::Vertex(vertex.Current()));
            break;
        }
        // The Boolean and the subsequent solid check can measure the same solid
        // with different reference points. Both serialize and integrate a deep
        // copy so different ownership of shared geometry cannot change the key.
        // Reuse only the face-local terms and check accuracy at each reference.
        thread_local ClosedTrimMeasurements recent;
        const auto measurementShape = BRepBuilderAPI_Copy(shape, true, false).Shape();
        ClosedTrimMeasurements measured;
        if (!gapBudgetMm) {
            std::ostringstream stream;
            BRepTools::Write(measurementShape, stream, false, false, TopTools_FormatVersion_CURRENT);
            measured.brep = std::move(stream).str();
        }
        const bool hit = !recent.brep.empty() && recent.brep == measured.brep;
        if (!hit) {
            for (TopExp_Explorer entry(measurementShape, TopAbs_FACE); entry.More(); entry.Next()) {
                measured.faces.push_back(MeasureClosedTrimFace(TopoDS::Face(entry.Current()), gapBudgetMm));
            }
        }
        Estimate byTrim, radial;
        for (const auto& face : hit ? recent.faces : measured.faces)
            AddClosedTrimFace(face, origin, byTrim, radial);
        const double volume = byTrim.value[0];
        const double disagreement = std::abs(volume-radial.value[0]) + byTrim.error[0] + radial.error[0];
        if (!std::isfinite(volume) || !std::isfinite(disagreement)) return std::nullopt;
        // Finite face terms can be reused when this reference point needs a
        // fallback. The next query folds them at its own origin and checks
        // the new disagreement before accepting a volume.
        const bool remembered = !gapBudgetMm && !hit && !measured.brep.empty()
            && measured.brep.size() <= 512 * 1024 && measured.faces.size() <= 256;
        if (remembered) recent = std::move(measured);
        if (disagreement > std::max(1e-10, std::abs(volume)*1e-8)) {
            if (fallbackCache && (hit || remembered)) *fallbackCache = &recent;
            return std::nullopt;
        }
        return IntegratedProperties(Integral{volume}, origin, false);
    } catch (const Standard_Failure&) {
        return std::nullopt;
    }
}

// Offset surfaces hide the spline spans from OCCT's GK integration. Integrate
// the exact native surface per continuity interval, without replacing geometry
// by a mesh or an approximated surface. Planar trims retain their exact area
// and centroid; other trims integrate their native oriented UV wires.
std::optional<GProp_GProps> OffsetVolume(const TopoDS_Shape& shape, bool centroid, const gp_Pnt* reference,
    ClosedTrimMeasurements*& fallbackCache) {
    bool offset=false;
    for(TopExp_Explorer e(shape,TopAbs_FACE);e.More();e.Next()) {
        BRepAdaptor_Surface s(TopoDS::Face(e.Current()));
        offset=offset||s.GetType()==GeomAbs_OffsetSurface||s.NbUIntervals(GeomAbs_CN)>2||s.NbVIntervals(GeomAbs_CN)>2;
    }
    if(!offset)return std::nullopt;
    gp_Pnt origin;
    if(reference)origin=*reference;
    else for(TopExp_Explorer e(shape,TopAbs_VERTEX);e.More();e.Next()) {origin=BRep_Tool::Pnt(TopoDS::Vertex(e.Current()));break;}
    // Validate every domain before accumulating anything.
    for(TopExp_Explorer e(shape,TopAbs_FACE);e.More();e.Next()) {
        const auto face=TopoDS::Face(e.Current());
        double u0,u1,v0,v1;BRepTools::UVBounds(face,u0,u1,v0,v1);
        if(!std::isfinite(u0+u1+v0+v1))return std::nullopt;
        const BRepAdaptor_Surface surface(face,true);
        // Periodic trims require agreement along the shared 3D edges before
        // comparing the two integrals. Centroids use the general route.
        if(!Rectangle(face,u0,u1,v0,v1)&&(surface.IsUClosed()||surface.IsVClosed()))
            return centroid ? std::nullopt : ClosedPeriodicTrimVolume(shape, &origin, std::nullopt, &fallbackCache);
    }
    auto measured=MeasureOffsetVolume(shape,origin,centroid,8);
    if(measured.hasCurvedTrim&&!MeetsOffsetAccuracy(measured.flux,centroid)) {
        // On difficult trims the summed error may exhaust the volume budget
        // after the usual subdivisions. Refine the same exact UV integrals
        // before applying the unchanged solid-level accuracy requirement.
        measured=MeasureOffsetVolume(shape,origin,centroid,12);
    }
    if(!MeetsOffsetAccuracy(measured.flux,centroid))
        throw Standard_Failure("Offset volume integration did not reach relative accuracy 1e-8");
    return IntegratedProperties(measured.flux.value,origin,centroid);
}
}
bool MeasureClosedStepTrimVolume(const TopoDS_Shape& shape, GProp_GProps& properties, double gapBudgetMm)
{
    const auto measured = ClosedPeriodicTrimVolume(shape, nullptr, gapBudgetMm);
    if (!measured) return false;
    properties = *measured;
    return true;
}
void VolumeProperties(const TopoDS_Shape& shape,GProp_GProps& properties,bool centroid,const gp_Pnt* offsetReference) {
    ClosedTrimMeasurements* fallbackCache = nullptr;
    if (const auto offset = OffsetVolume(shape, centroid, offsetReference, fallbackCache)) {
        properties = *offset;
        return;
    }
    std::string fallbackBrep;
    if (fallbackCache) {
        // The periodic terms use the unwrapped solid. The fallback integrates
        // the original shape, so include its containers in the cache key.
        try {
            std::ostringstream stream;
            BRepTools::Write(BRepBuilderAPI_Copy(shape, true, false).Shape(), stream, false, false,
                TopTools_FormatVersion_CURRENT);
            if (stream) fallbackBrep = std::move(stream).str();
        } catch (const Standard_Failure&) {
            // A cache key cannot be made. Measure the original shape normally.
        }
        if (fallbackCache->fallback && !fallbackBrep.empty() && fallbackBrep == fallbackCache->fallbackBrep) {
            properties = *fallbackCache->fallback;
            return;
        }
    }
    // The integrations below depend only on the shape. Share a successful
    // result after the current reference point fails the periodic check.
    const auto acceptFallback = [&](const GProp_GProps& result) {
        properties = result;
        if (!fallbackBrep.empty() && fallbackBrep.size() <= 512 * 1024) {
            fallbackCache->fallbackBrep = std::move(fallbackBrep);
            fallbackCache->fallback = result;
        }
    };
    GProp_GProps measured;
    bool composite=false;
    for(TopExp_Explorer e(shape,TopAbs_FACE);e.More()&&!composite;e.Next()) {
        BRepAdaptor_Surface surface(TopoDS::Face(e.Current()));
        composite=surface.NbUIntervals(GeomAbs_C3)>1||surface.NbVIntervals(GeomAbs_C3)>1;
    }
    std::optional<VolumeMeasurement> dividedMeasurement;
    if(composite) {
        // Avoid first integrating blindly across known spline continuity breaks.
        dividedMeasurement=MeasureDividedCopy(shape,centroid);
        if(dividedMeasurement&&Accurate(dividedMeasurement->error,dividedMeasurement->properties)) {
            acceptFallback(dividedMeasurement->properties);
            return;
        }
    }
    // Trimmed freeform caps and their step walls can have vanishing flux
    // in the default integration frame. In particular, STEP re-import can
    // make adaptive refinement spend minutes on a nearly zero component.
    // An oblique reference plane gives the same closed volume by the
    // divergence theorem. Keep the same integrator and error limits.
    if(!composite && !centroid && shape.ShapeType()==TopAbs_SOLID) {
        bool freeform=false;
        for(TopExp_Explorer e(shape,TopAbs_FACE);e.More()&&!freeform;e.Next()) {
            const BRepAdaptor_Surface s(TopoDS::Face(e.Current()));
            freeform=(s.GetType()==GeomAbs_BSplineSurface || s.GetType()==GeomAbs_BezierSurface)
                && s.UDegree()>1 && s.VDegree()>1;
        }
        TopExp_Explorer vertex(shape,TopAbs_VERTEX);
        if(freeform && vertex.More()) {
            const auto originPoint=BRep_Tool::Pnt(TopoDS::Vertex(vertex.Current()));
            const gp_Pln frame(originPoint,gp_Dir(.374,.231,1.));
            GProp_GProps oblique;
            const double relative=BRepGProp::VolumePropertiesGK(shape,oblique,frame,1e-10,false,true,false,false);
            if(Accurate(relative,oblique)) { acceptFallback(oblique);return; }
        }
    }
    double error=BRepGProp::VolumePropertiesGK(shape,measured,1e-10,false,true,centroid,false);
    if(!Accurate(error,measured)) {
        GProp_GProps adaptive;
        const double adaptiveError=BRepGProp::VolumeProperties(shape,adaptive,1e-10);
        if(Accurate(adaptiveError,adaptive)&&std::isfinite(measured.Mass())
            &&std::abs(adaptive.Mass()-measured.Mass())<=std::max(1e-10,std::abs(adaptive.Mass())*1e-8)) {
            acceptFallback(adaptive);
            return;
        }
        // IsUseSpan only handles BSpline surfaces, not a revolution whose
        // meridian is a spline. Split an analysis copy at C3 breaks so those
        // integration intervals are respected too. Reuse the composite check
        // if it already measured or rejected the same analysis copy.
        if(!composite)dividedMeasurement=MeasureDividedCopy(shape,centroid);
        if(!dividedMeasurement) {
            std::ostringstream message;message<<std::setprecision(17)
                <<"Volume integration subdivision is invalid; source_valid="<<BRepCheck_Analyzer(shape).IsValid()
                <<" GK="<<measured.Mass()<<" error="<<error
                <<" adaptive="<<adaptive.Mass()<<" error="<<adaptiveError;
            throw Standard_Failure(message.str().c_str());
        }
        measured=dividedMeasurement->properties;
        error=dividedMeasurement->error;
    }
    if(!Accurate(error,measured))
        throw Standard_Failure("Volume integration did not reach relative accuracy 1e-8");
    acceptFallback(measured);
}
}
#endif
