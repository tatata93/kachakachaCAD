#include "kachakacha/kernel/OcctThickenSource.h"
#ifdef KACHACAD_V2_WITH_OCCT
#include <BRepAdaptor_Curve2d.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepBndLib.hxx>
#include <Bnd_Box.hxx>
#include <BRepTools.hxx>
#include <BRep_Tool.hxx>
#include <Geom_BSplineSurface.hxx>
#include <NCollection_Array1.hxx>
#include <Precision.hxx>
#include <Standard_Failure.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace kachakacha::v2::kernel::detail {
namespace {
using Intervals = std::vector<std::pair<double,double>>;
struct Domain { double u0,u1,v0,v1; };

struct Tangents {
    gp_Pnt point;
    gp_Vec du;
    gp_Vec dv;
};

Tangents At(const BRepAdaptor_Surface& surface, const gp_Pnt2d& uv)
{
    Tangents value;
    surface.D1(uv.X(), uv.Y(), value.point, value.du, value.dv);
    return value;
}

const gp_Vec& Along(const Tangents& sample, bool alongU)
{
    return alongU ? sample.du : sample.dv;
}

std::vector<double> QuadraticZeros(double a, double b, double c)
{
    const double scale = std::max({std::abs(a), std::abs(b), std::abs(c)});
    if (scale == 0.) return {};
    a /= scale;
    b /= scale;
    c /= scale;
    if (std::abs(a) < 1e-12) {
        if (std::abs(b) < 1e-12) return {};
        return {-c / b};
    }
    const double disc = b*b - 4*a*c;
    if (disc <= 0.) return {};
    const double q = -.5 * (b + std::copysign(std::sqrt(disc), b));
    return {q / a, c / q};
}

std::optional<gp_Pnt> FoldInSpan(const BRepAdaptor_Surface& surface, const TopoDS_Face& face,
    bool alongU, double cross, double first, double last)
{
    const double width = last - first;
    if (!(width > Precision::PConfusion())) return {};
    const auto parameters = [&](double fraction) {
        const double coordinate = first + width*fraction;
        return alongU ? gp_Pnt2d(coordinate, cross) : gp_Pnt2d(cross, coordinate);
    };
    // For a non-rational cubic span the tangent is a quadratic in
    // q = 4*(fraction - .5). Interior samples avoid derivatives across knots.
    const auto before = Along(At(surface, parameters(.25)), alongU);
    const auto center = Along(At(surface, parameters(.5)), alongU);
    const auto after = Along(At(surface, parameters(.75)), alongU);
    const std::array samples{before, center, after};
    const auto strongest = *std::max_element(samples.begin(), samples.end(), [](const auto& a, const auto& b) {
        return a.SquareMagnitude() < b.SquareMagnitude();
    });
    if (strongest.SquareMagnitude() < 1e-24) return {};
    const auto quadratic = (before + after)*.5 - center;
    const auto linear = (after - before)*.5;
    for (const double root : QuadraticZeros(quadratic.Dot(strongest), linear.Dot(strongest), center.Dot(strongest))) {
        const double fraction = .5 + root*.25;
        if (!(fraction > .001 && fraction < .999)) continue;
        const auto uv = parameters(fraction);
        const auto a = parameters(fraction - .0005);
        const auto b = parameters(fraction + .0005);
        if (BRepClass_FaceClassifier(face, uv, 1e-9).State() != TopAbs_IN
            || BRepClass_FaceClassifier(face, a, 1e-9).State() != TopAbs_IN
            || BRepClass_FaceClassifier(face, b, 1e-9).State() != TopAbs_IN) continue;
        const auto at = At(surface, uv);
        if (Along(at, alongU).SquareMagnitude() > strongest.SquareMagnitude()*1e-16) continue;
        const auto left = At(surface, a), right = At(surface, b);
        const auto normalA = left.du.Crossed(left.dv), normalB = right.du.Crossed(right.dv);
        const double lengths = normalA.Magnitude()*normalB.Magnitude();
        if (lengths > 1e-24 && normalA.Dot(normalB) < -.95*lengths) return at.point;
    }
    return {};
}

std::optional<gp_Pnt> SourceFoldAlong(const BRepAdaptor_Surface& surface, const TopoDS_Face& face,
    const NCollection_Array1<double>& u, const NCollection_Array1<double>& v, bool alongU)
{
    const auto& primary = alongU ? u : v;
    const auto& secondary = alongU ? v : u;
    for (int col = 1; col < secondary.Upper(); ++col) {
        for (const double fraction : {1./6, .5, 5./6}) {
            const double cross = secondary(col) + (secondary(col+1)-secondary(col))*fraction;
            for (int row = 1; row < primary.Upper(); ++row) {
                const auto fold = FoldInSpan(surface, face, alongU, cross, primary(row), primary(row+1));
                if (fold) return fold;
            }
        }
    }
    return {};
}

bool CoversOnce(Intervals spans, double first, double last)
{
    const double epsilon = std::max(1e-12, (last-first)*1e-12);
    std::sort(spans.begin(),spans.end());
    double end=first;
    for(const auto& [a,b]:spans) {
        if(std::abs(a-end)>epsilon || !(b>a))return false;
        end=b;
    }
    return !spans.empty() && std::abs(end-last)<=epsilon;
}

bool CompleteRectangle(const TopoDS_Face& face, const Domain& d, bool allowDegenerateEdges = false)
{
    int wires=0;for(TopExp_Explorer e(face,TopAbs_WIRE);e.More();e.Next())++wires;
    if(wires!=1)return false;
    std::array<Intervals,4> sides;
    const double eu=std::max(1e-12,(d.u1-d.u0)*1e-12);
    const double ev=std::max(1e-12,(d.v1-d.v0)*1e-12);
    for(TopExp_Explorer e(face,TopAbs_EDGE);e.More();e.Next()) {
        const auto edge=TopoDS::Edge(e.Current());
        if(BRep_Tool::Degenerated(edge)&&!allowDegenerateEdges)return false;
        BRepAdaptor_Curve2d curve(edge,face);
        // A bounding box, equal area or sampled points cannot prove a trim.
        // An affine pcurve stays on its complete side, including between nodes.
        if(curve.GetType()!=GeomAbs_Line)return false;
        const auto a=curve.Value(curve.FirstParameter()),b=curve.Value(curve.LastParameter());
        const bool vertical=std::abs(a.X()-b.X())<=eu;
        const bool horizontal=std::abs(a.Y()-b.Y())<=ev;
        int side=-1;
        if(vertical && std::abs(a.X()-d.u0)<=eu)side=0;
        else if(vertical && std::abs(a.X()-d.u1)<=eu)side=1;
        else if(horizontal && std::abs(a.Y()-d.v0)<=ev)side=2;
        else if(horizontal && std::abs(a.Y()-d.v1)<=ev)side=3;
        if(side<0)return false;
        const double x=side<2?a.Y():a.X(),y=side<2?b.Y():b.X();
        sides[side].emplace_back(std::min(x,y),std::max(x,y));
    }
    return CoversOnce(sides[0],d.v0,d.v1) && CoversOnce(sides[1],d.v0,d.v1)
        && CoversOnce(sides[2],d.u0,d.u1) && CoversOnce(sides[3],d.u0,d.u1);
}

}

bool IsCompleteRectangularFace(const TopoDS_Face& face, bool allowDegenerateEdges)
{
    Domain d;BRepTools::UVBounds(face,d.u0,d.u1,d.v0,d.v1);
    return std::isfinite(d.u0+d.u1+d.v0+d.v1)&&d.u1>d.u0&&d.v1>d.v0&&CompleteRectangle(face,d,allowDegenerateEdges);
}

std::optional<TopoDS_Shape> CanonicalRectangularThickenFace(const TopoDS_Shape& source,
    double tolerance)
{
    try {
        TopExp_Explorer faces(source,TopAbs_FACE);if(!faces.More())return std::nullopt;
        const auto face=TopoDS::Face(faces.Current());faces.Next();if(faces.More())return std::nullopt;
        const auto surface=occ::handle<Geom_BSplineSurface>::DownCast(BRep_Tool::Surface(face));
        if(surface.IsNull() || surface->IsUPeriodic() || surface->IsVPeriodic()
            || !BRepCheck_Analyzer(face).IsValid())return std::nullopt;
        Domain d;BRepTools::UVBounds(face,d.u0,d.u1,d.v0,d.v1);
        if(!std::isfinite(d.u0+d.u1+d.v0+d.v1) || !(d.u1>d.u0) || !(d.v1>d.v0)
            || !CompleteRectangle(face,d))return std::nullopt;
        auto copy=occ::handle<Geom_BSplineSurface>::DownCast(surface->Copy());
        copy->Segment(d.u0,d.u1,d.v0,d.v1);
        BRepBuilderAPI_MakeFace maker(copy,Precision::Confusion());if(!maker.IsDone())return std::nullopt;
        auto result=maker.Face();result.Orientation(face.Orientation());
        if(!BRepCheck_Analyzer(result).IsValid())return std::nullopt;
        for(TopExp_Explorer e(result,TopAbs_EDGE);e.More();e.Next())
            if(BRep_Tool::Tolerance(TopoDS::Edge(e.Current()))>tolerance)return std::nullopt;
        for(TopExp_Explorer e(result,TopAbs_VERTEX);e.More();e.Next())
            if(BRep_Tool::Tolerance(TopoDS::Vertex(e.Current()))>tolerance)return std::nullopt;
        return result;
    } catch(const Standard_Failure&) { return std::nullopt; }
}

bool ThickeningContainsSourceBounds(const TopoDS_Shape& source, const TopoDS_Shape& wall,
    double tolerance)
{
    try {
        Bnd_Box a,b;
        BRepBndLib::AddOptimal(source,a,false,false);
        BRepBndLib::AddOptimal(wall,b,false,false);
        if(a.IsVoid() || b.IsVoid() || a.IsOpen() || b.IsOpen())return false;
        double ax,ay,az,aX,aY,aZ,bx,by,bz,bX,bY,bZ;
        a.Get(ax,ay,az,aX,aY,aZ);b.Get(bx,by,bz,bX,bY,bZ);
        return ax>=bx-tolerance && ay>=by-tolerance && az>=bz-tolerance
            && aX<=bX+tolerance && aY<=bY+tolerance && aZ<=bZ+tolerance;
    } catch(const Standard_Failure&) { return false; }
}

std::optional<gp_Pnt> FindSourceSurfaceFold(const TopoDS_Shape& source)
{
    try {
        for (TopExp_Explorer e(source, TopAbs_FACE); e.More(); e.Next()) {
            const auto face = TopoDS::Face(e.Current());
            const BRepAdaptor_Surface surface(face, true);
            if (surface.GetType() != GeomAbs_BSplineSurface && surface.GetType() != GeomAbs_BezierSurface) continue;
            const bool cubicU = surface.UDegree() == 3 && !surface.IsURational();
            const bool cubicV = surface.VDegree() == 3 && !surface.IsVRational();
            if (!cubicU && !cubicV) continue;
            const int nu = surface.NbUIntervals(GeomAbs_CN), nv = surface.NbVIntervals(GeomAbs_CN);
            if (nu <= 0 || nv <= 0 || nu > 20000 / nv) continue;
            NCollection_Array1<double> u(1, nu+1), v(1, nv+1);
            surface.UIntervals(u, GeomAbs_CN);
            surface.VIntervals(v, GeomAbs_CN);
            if (cubicU) if (const auto fold = SourceFoldAlong(surface, face, u, v, true)) return fold;
            if (cubicV) if (const auto fold = SourceFoldAlong(surface, face, u, v, false)) return fold;
        }
    } catch (const Standard_Failure&) {
        // Failure to diagnose a source geometry keeps the original kernel error.
    }
    return {};
}
}
#endif
