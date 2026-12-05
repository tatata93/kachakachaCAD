#include "kachakacha/kernel/OcctSurfaceEdit.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctLoftSurface.h"
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctActiveSupport.h"

#include <BRepAdaptor_Surface.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Curve2d.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_NurbsConvert.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepLib_CheckCurveOnSurface.hxx>
#include <BRepTools.hxx>
#include <BRep_Tool.hxx>
#include <BRep_Builder.hxx>
#include <Geom2d_Curve.hxx>
#include <GeomConvert.hxx>
#include <GeomConvert_ApproxSurface.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Geom_Surface.hxx>
#include <Precision.hxx>
#include <ShapeFix_ShapeTolerance.hxx>
#include <Standard_Failure.hxx>
#include <TopExp_Explorer.hxx>
#include <TopExp.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Wire.hxx>
#include <NCollection_Map.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <gp_Pnt.hxx>
#include <gp_Vec.hxx>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <exception>
#include <limits>
#include <numeric>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace kachakacha::v2::kernel {
namespace {
using Spline = occ::handle<Geom_BSplineSurface>;
using Out = base::Result<SurfaceEditResult>;

[[nodiscard]] Out Failed(const std::string& summary, const std::string& detail = {})
{
    return Out::Failure(base::MakeError(kEditRefitFailed, summary, detail));
}

[[nodiscard]] std::string Mm(double value)
{
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.6f", value);
    return buffer;
}

[[nodiscard]] int Poles(const Spline& surface)
{
    return surface->NbUPoles() * surface->NbVPoles();
}

[[nodiscard]] Spline Copy(const Spline& surface)
{
    return Spline::DownCast(surface->Copy());
}

using UvBounds = std::array<double,4>;

// A clamped end span is a Bernstein polynomial. At distance s beyond its
// interval the sum of absolute basis values is (1+2s)^degree. Knot refinement
// is a positive partition, so the same expression bounds the B-spline basis.
// Only numerical endpoint overshoot is accepted, never a genuine extension.
[[nodiscard]] double ExtrapolationFactor(const Spline& surface, const UvBounds& active)
{
    constexpr double infinity=std::numeric_limits<double>::infinity();
    double a,b,c,d;surface->Bounds(a,b,c,d);
    double factor=1;
    for(bool u:{true,false}){
        const double lo=u?a:c,hi=u?b:d,x=active[u?0:2],y=active[u?1:3];
        if(!std::isfinite(x)||!std::isfinite(y)||!(x<y))return infinity;
        const double below=std::max(0.,lo-x),above=std::max(0.,y-hi);
        if(below==0&&above==0)continue;
        const double allowance=64*std::numeric_limits<double>::epsilon()
            *std::max({1.,std::abs(lo),std::abs(hi),hi-lo});
        if(below>allowance||above>allowance)return infinity;
        const int count=u?surface->NbUKnots():surface->NbVKnots();
        const int degree=u?surface->UDegree():surface->VDegree();
        const auto knot=[&](int i){return u?surface->UKnot(i):surface->VKnot(i);};
        const auto multiplicity=[&](int i){return u?surface->UMultiplicity(i):surface->VMultiplicity(i);};
        if(count<2||knot(1)!=lo||knot(count)!=hi
            ||multiplicity(1)!=degree+1||multiplicity(count)!=degree+1)return infinity;
        const double first=knot(2)-lo,last=hi-knot(count-1);
        if(!(first>0&&last>0))return infinity;
        const double s=std::max(below/first,above/last);
        const double axis=std::nextafter(std::exp(degree*std::log1p(2*s)),infinity);
        factor=std::nextafter(factor*axis,infinity);
        if(!std::isfinite(factor))return infinity;
    }
    return factor;
}

// Segment inserts knots and removes unused spans without reparameterizing or
// approximating the active geometry. A crease elsewhere in the support must
// not prevent editing a smooth trimmed patch. Periodic/wrapped domains retain
// their existing handling; never infer a new seam or enlarge the active range.
[[nodiscard]] bool RestrictActiveSupport(const TopoDS_Face& face, Spline& surface,
    double& roundoff)
{
    roundoff = 0;
    if (surface->IsUPeriodic() || surface->IsVPeriodic()) return false;
    double a,b,c,d,u0,u1,v0,v1;
    surface->Bounds(a,b,c,d);
    BRepTools::UVBounds(face,u0,u1,v0,v1);
    for (double value : {a,b,c,d,u0,u1,v0,v1}) if (!std::isfinite(value)) return false;
    const UvBounds active{u0,u1,v0,v1};
    if(!std::isfinite(ExtrapolationFactor(surface,active)))return false;
    // Bound only the support operation. The original pcurves, including their
    // endpoint roundoff, are retained. An unchanged axis keeps its full basis.
    u0=std::max(a,u0);u1=std::min(b,u1);v0=std::max(c,v0);v1=std::min(d,v1);
    if(!(u0<u1&&v0<v1))return false;
    if (u0 == a && u1 == b && v0 == c && v1 == d) return false;
    auto restricted = Copy(surface);
    // No parameter snapping: the stored pcurve coordinates remain authoritative.
    restricted->Segment(u0,u1,v0,v1,0,0);
    double x0,x1,y0,y1;restricted->Bounds(x0,x1,y0,y1);
    // Knot insertion may return an existing knot a few ulps outside the requested
    // support box. Accept only a support that still contains the entire active
    // trim and stays inside the original support; the actual pcurves never move.
    if (x0 > u0 || x1 < u1 || y0 > v0 || y1 < v1
        || x0 < a || x1 > b || y0 < c || y1 > d) return false;
    double magnitude = 1;
    for (int i=1;i<=surface->NbUPoles();++i) for (int j=1;j<=surface->NbVPoles();++j) {
        const auto p=surface->Pole(i,j);
        magnitude=std::max({magnitude,std::abs(p.X()),std::abs(p.Y()),std::abs(p.Z())});
    }
    // Account for floating-point knot insertion just as the coefficient bound
    // accounts for degree elevation/refinement. This is not a new fit tolerance.
    roundoff=64*std::numeric_limits<double>::epsilon()*magnitude
        *(surface->NbUPoles()+surface->NbVPoles()+surface->NbUKnots()+surface->NbVKnots());
    roundoff*=ExtrapolationFactor(restricted,active);
    if (!std::isfinite(roundoff)) return false;
    surface=std::move(restricted);
    return true;
}

// Knot removal keeps the native parameterization, including narrow knot spans.
// The final coefficient bound below checks the complete surface, not sampled points.
[[nodiscard]] Spline ReduceKnots(const Spline& source, double tolerance)
{
    Spline reduced = Copy(source);
    const double stepTolerance = tolerance / (source->NbUKnots() + source->NbVKnots());
    for (bool alongU : {true, false}) {
        const int first = alongU ? reduced->FirstUKnotIndex() : reduced->FirstVKnotIndex();
        const int last = alongU ? reduced->LastUKnotIndex() : reduced->LastVKnotIndex();
        for (int index = last - 1; index > first; --index) {
            const int multiplicity = alongU ? reduced->UMultiplicity(index)
                                           : reduced->VMultiplicity(index);
            for (int target = 0; target < multiplicity; ++target) {
                if (alongU ? reduced->RemoveUKnot(index, target, stepTolerance)
                           : reduced->RemoveVKnot(index, target, stepTolerance)) {
                    break;
                }
            }
        }
    }
    return reduced;
}

struct Knot {
    double parameter;
    int multiplicity;
};

[[nodiscard]] std::vector<Knot> CommonKnots(const Spline& a, const Spline& b, bool u)
{
    std::vector<Knot> knots;
    for (const auto& surface : {a, b}) {
        const int count = u ? surface->NbUKnots() : surface->NbVKnots();
        for (int index = 1; index <= count; ++index) {
            knots.push_back({u ? surface->UKnot(index) : surface->VKnot(index),
                u ? surface->UMultiplicity(index) : surface->VMultiplicity(index)});
        }
    }
    std::sort(knots.begin(), knots.end(), [](const Knot& x, const Knot& y) {
        return x.parameter < y.parameter;
    });
    std::vector<Knot> common;
    for (const auto& knot : knots) {
        if (!common.empty() && common.back().parameter == knot.parameter) {
            common.back().multiplicity = std::max(common.back().multiplicity, knot.multiplicity);
        } else {
            common.push_back(knot);
        }
    }
    return common;
}

// Equal positive B-spline basis functions form a partition of unity. For polynomial
// surfaces max |Pa-Pb| therefore bounds the distance at EVERY parameter. For rational
// surfaces use homogeneous numerator/weight differences, with a positive denominator.
// This is conservative, unlike sparse closest-point samples that can miss a whole ridge.
[[nodiscard]] double DeviationBound(const Spline& source, const Spline& candidate,
    const UvBounds* active)
{
    constexpr double infinity = std::numeric_limits<double>::infinity();
    Spline a = Copy(source), b = Copy(candidate);
    const int degreeU = std::max(a->UDegree(), b->UDegree());
    const int degreeV = std::max(a->VDegree(), b->VDegree());
    a->IncreaseDegree(degreeU, degreeV);
    b->IncreaseDegree(degreeU, degreeV);
    const auto uKnots = CommonKnots(a, b, true);
    const auto vKnots = CommonKnots(a, b, false);
    // Bound temporary tensor refinement before allocating it.
    std::size_t uSize = 0, vSize = 0;
    for (const auto& knot : uKnots) uSize += static_cast<std::size_t>(knot.multiplicity);
    for (const auto& knot : vKnots) vSize += static_cast<std::size_t>(knot.multiplicity);
    if (uSize > 262144 || vSize > 262144 || uSize * vSize > 262144) return infinity;
    for (const auto& surface : {a, b}) {
        for (const auto& knot : uKnots) surface->InsertUKnot(knot.parameter, knot.multiplicity, 0, false);
        for (const auto& knot : vKnots) surface->InsertVKnot(knot.parameter, knot.multiplicity, 0, false);
    }
    if (a->NbUPoles() != b->NbUPoles() || a->NbVPoles() != b->NbVPoles()
        || a->NbUKnots() != b->NbUKnots() || a->NbVKnots() != b->NbVKnots()) return infinity;
    for (int i = 1; i <= a->NbUKnots(); ++i) {
        if (a->UKnot(i) != b->UKnot(i) || a->UMultiplicity(i) != b->UMultiplicity(i)) return infinity;
    }
    for (int j = 1; j <= a->NbVKnots(); ++j) {
        if (a->VKnot(j) != b->VKnot(j) || a->VMultiplicity(j) != b->VMultiplicity(j)) return infinity;
    }
    double scaleA = 0, scaleB = 0;
    for (int i = 1; i <= a->NbUPoles(); ++i) for (int j = 1; j <= a->NbVPoles(); ++j) {
        scaleA = std::max(scaleA, a->Weight(i, j));
        scaleB = std::max(scaleB, b->Weight(i, j));
    }
    if (!(scaleA > 0) || !(scaleB > 0)) return infinity;
    const gp_Pnt anchor = a->Pole(1, 1);
    double numerator = 0, weightDifference = 0, radius = 0, magnitude = 0, minWeight = 1, minCandidateWeight=1;
    for (int i = 1; i <= a->NbUPoles(); ++i) for (int j = 1; j <= a->NbVPoles(); ++j) {
        const double wa = a->Weight(i, j) / scaleA, wb = b->Weight(i, j) / scaleB;
        if (!std::isfinite(wa) || !std::isfinite(wb) || !(wa > 0) || !(wb > 0)) return infinity;
        const gp_Vec pa(anchor, a->Pole(i, j)), pb(anchor, b->Pole(i, j));
        numerator = std::max(numerator, (wa * pa - wb * pb).Magnitude());
        weightDifference = std::max(weightDifference, std::abs(wa - wb));
        radius = std::max(radius, pb.Magnitude());
        for (const auto& point : {a->Pole(i, j), b->Pole(i, j)}) {
            if (!std::isfinite(point.X()) || !std::isfinite(point.Y())
                || !std::isfinite(point.Z())) return infinity;
            magnitude = std::max({magnitude, std::abs(point.X()), std::abs(point.Y()),
                std::abs(point.Z())});
        }
        minWeight = std::min(minWeight, wa);
        minCandidateWeight=std::min(minCandidateWeight,wb);
    }
    const double factor=active?ExtrapolationFactor(a,*active):1;
    if(!std::isfinite(factor))return infinity;
    double bound=(numerator+radius*weightDifference)/minWeight;
    double amplification=1;
    if(factor>1){
        // Beyond a clamped endpoint basis values may be negative. Positive
        // normalized weights are <=1, hence each denominator is >=minW-(F-1).
        const double lowerA=minWeight-(factor-1),lowerB=minCandidateWeight-(factor-1);
        if(!(lowerA>0&&lowerB>0))return infinity;
        bound=factor*(numerator+factor*radius*weightDifference/lowerB)/lowerA;
        amplification=factor/std::min({1.,lowerA,lowerB});
    }
    // Numerical margin for the exact degree elevation / knot insertion above.
    return bound + amplification*64 * std::numeric_limits<double>::epsilon()
        * std::max(1.0, magnitude) * (uSize + vSize);
}

[[nodiscard]] int WireCount(const TopoDS_Face& face)
{
    int count = 0;
    for (TopExp_Explorer at(face, TopAbs_WIRE); at.More(); at.Next()) ++count;
    return count;
}

// A stored tolerance is not a measurement. Verify the new face's actual 3D
// curves, pcurves and endpoint positions before reducing inherited allowances.
// In particular, never turn a genuine gap into a successful bounded refit.
[[nodiscard]] bool TightenVerifiedBoundary(const TopoDS_Face& face,
    double maximumError, double modelTolerance)
{
    if (!std::isfinite(maximumError) || !(maximumError > 0)
        || !std::isfinite(modelTolerance) || !(modelTolerance > 0)) return false;
    double required = 0;
    NCollection_Map<TopoDS_Shape, TopTools_ShapeMapHasher> poleVertices;
    for (TopExp_Explorer at(face, TopAbs_EDGE); at.More(); at.Next()) {
        const auto edge = TopoDS::Edge(at.Current());
        // No 3D curve exists on a degenerate edge. Leave such topology to the
        // existing validity check, retaining its original allowance.
        if (BRep_Tool::Degenerated(edge)) {
            for (TopExp_Explorer v(edge, TopAbs_VERTEX); v.More(); v.Next()) poleVertices.Add(v.Current());
            continue;
        }
        if (!BRep_Tool::SameParameter(edge)) return false;
        BRepLib_CheckCurveOnSurface check(edge, face);
        check.Perform();
        if (!check.IsDone() || !std::isfinite(check.MaxDistance()) || check.MaxDistance() < 0) return false;
        required = std::max(required, check.MaxDistance());
        const BRepAdaptor_Curve curve(edge);
        const auto first = TopExp::FirstVertex(edge), last = TopExp::LastVertex(edge);
        if (first.IsNull() || last.IsNull()) return false;
        const double firstError = BRep_Tool::Pnt(first).Distance(curve.Value(curve.FirstParameter()));
        const double lastError = BRep_Tool::Pnt(last).Distance(curve.Value(curve.LastParameter()));
        if (!std::isfinite(firstError) || !std::isfinite(lastError)) return false;
        required = std::max({required, firstError, lastError});
        if (!std::isfinite(required) || required > maximumError) return false;
    }
    // Use the document's numerical allowance, not a new hard-coded precision.
    const double allowance = required + modelTolerance;
    if (!std::isfinite(allowance)) return false;
    for (TopExp_Explorer at(face, TopAbs_EDGE); at.More(); at.Next()) {
        const auto edge = TopoDS::Edge(at.Current());
        if (BRep_Tool::Degenerated(edge)) continue;
        ShapeFix_ShapeTolerance().LimitTolerance(edge, allowance, allowance, TopAbs_EDGE);
        for (TopExp_Explorer v(edge, TopAbs_VERTEX); v.More(); v.Next())
            if (!poleVertices.Contains(v.Current()))
                ShapeFix_ShapeTolerance().LimitTolerance(v.Current(), allowance, allowance, TopAbs_VERTEX);
    }
    return true;
}

[[nodiscard]] TopoDS_Face TrimLike(const TopoDS_Face& original, const Spline& surface,
    double edgeTolerance, double maximumError, double modelTolerance, bool retainTrims=false)
{
    TopoDS_Face made;
    if (!retainTrims && BRep_Tool::NaturalRestriction(original) && WireCount(original) == 1) {
        BRepBuilderAPI_MakeFace maker(surface, Precision::Confusion());
        if (maker.IsDone()) made = maker.Face();
    } else {
        // Updating boundary pcurves must never share the source's
        // topology or geometry, even when construction eventually fails.
        BRepBuilderAPI_Copy copy(original, true, false);
        if (!copy.IsDone()) return {};
        TopoDS_Face privateFace = TopoDS::Face(copy.Shape());
        privateFace.Orientation(TopAbs_FORWARD);
        ShapeFix_ShapeTolerance().LimitTolerance(privateFace, edgeTolerance);
        // The parameterization is unchanged. Keep the actual 2D trims instead of
        // reprojecting their 3D curves (which can pick a different branch on a fold).
        BRep_Builder builder;
        builder.MakeFace(made, surface, std::max(Precision::Confusion(), BRep_Tool::Tolerance(original)));
        for (TopExp_Explorer at(privateFace, TopAbs_WIRE); at.More(); at.Next()) {
            const TopoDS_Wire wire = TopoDS::Wire(at.Current());
            for (TopExp_Explorer edges(wire, TopAbs_EDGE); edges.More(); edges.Next()) {
                const TopoDS_Edge edge = TopoDS::Edge(edges.Current());
                double first = 0, last = 0;
                const auto curve = BRep_Tool::CurveOnSurface(edge, privateFace, first, last);
                if (curve.IsNull()) return {};
                if (BRep_Tool::IsClosed(edge, privateFace)) {
                    const auto forward = BRep_Tool::CurveOnSurface(
                        TopoDS::Edge(edge.Oriented(TopAbs_FORWARD)), privateFace, first, last);
                    const auto reversed = BRep_Tool::CurveOnSurface(
                        TopoDS::Edge(edge.Oriented(TopAbs_REVERSED)), privateFace, first, last);
                    if (forward.IsNull() || reversed.IsNull()) return {};
                    builder.UpdateEdge(edge, forward, reversed, made, edgeTolerance);
                } else {
                    builder.UpdateEdge(edge, curve, made, edgeTolerance);
                }
                builder.Range(edge, made, first, last);
            }
            builder.Add(made, wire);
        }
        builder.NaturalRestriction(made, BRep_Tool::NaturalRestriction(original));
        if (!TightenVerifiedBoundary(made, maximumError, modelTolerance)) return {};
    }
    if (!made.IsNull()) made.Orientation(original.Orientation());
    if (made.IsNull() || WireCount(made) != WireCount(original)
        || !BRepCheck_Analyzer(made).IsValid()) return {};
    return made;
}

struct FoldSpan {
    double first;
    double last;
};

struct FoldChart {
    FoldSpan affected;
    gp_Vec across;
    gp_Vec along;
};

[[nodiscard]] bool OnNaturalRectangle(const TopoDS_Face& face, const Spline& support)
{
    if (WireCount(face) != 1) return false;
    double u0,u1,v0,v1;
    support->Bounds(u0,u1,v0,v1);
    const auto snap = [&](const gp_Pnt2d& v) {
        const int x = std::abs(v.X()-u0) <= Precision::PConfusion() ? 0
            : std::abs(v.X()-u1) <= Precision::PConfusion() ? 1 : -1;
        const int y = std::abs(v.Y()-v0) <= Precision::PConfusion() ? 0
            : std::abs(v.Y()-v1) <= Precision::PConfusion() ? 1 : -1;
        // One bit per parameter axis. A complete side changes exactly one bit.
        return x >= 0 && y >= 0 ? 2*x+y : -1;
    };
    std::array<bool,4> sides{};
    for (TopExp_Explorer e(face,TopAbs_EDGE); e.More(); e.Next()) {
        const auto edge=TopoDS::Edge(e.Current());
        if (BRep_Tool::Degenerated(edge)) return false;
        const BRepAdaptor_Curve2d trim(edge,face);
        if (trim.GetType()!=GeomAbs_Line) return false;
        const int a=snap(trim.Value(trim.FirstParameter())),b=snap(trim.Value(trim.LastParameter()));
        if (a<0 || b<0 || ((a^b)!=1 && (a^b)!=2)) return false;
        const auto side=(a^b)==1 ? a/2 : 2+a%2;
        if (sides[side]) return false;
        sides[side]=true;
    }
    return std::all_of(sides.begin(),sides.end(),[](bool present){return present;});
}

[[nodiscard]] std::optional<FoldChart> MakeFoldChart(const Spline& surface, FoldSpan affected)
{
    double u0,u1,v0,v1;
    surface->Bounds(u0,u1,v0,v1);
    const double u=std::midpoint(u0,u1),v=std::midpoint(affected.first,affected.last);
    gp_Vec along(surface->Value(u,affected.first),surface->Value(u,affected.last));
    if (!(along.SquareMagnitude()>Precision::SquareConfusion())) return {};
    along.Normalize();
    gp_Vec across(surface->Value(u0,v),surface->Value(u1,v));
    across-=along*across.Dot(along);
    if (!(across.SquareMagnitude()>Precision::SquareConfusion())) return {};
    across.Normalize();
    return FoldChart{affected,across,along};
}

[[nodiscard]] bool HasLocalReversal(const Spline& surface, FoldSpan span, const FoldChart& chart)
{
    double u0,u1,v0,v1;
    surface->Bounds(u0,u1,v0,v1);
    const auto axis=chart.across.Crossed(chart.along);
    for (double a : {.125,.25,.375,.5,.625,.75,.875}) for (double b : {.125,.25,.375,.5,.625,.75,.875}) {
        gp_Pnt point;
        gp_Vec du,dv;
        surface->D1(std::lerp(u0,u1,a),std::lerp(span.first,span.last,b),point,du,dv);
        const auto normal=du.Crossed(dv);
        if (normal.Dot(axis)<-.5*normal.Magnitude()) return true;
    }
    return false;
}

struct DerivativeBounds {
    double mainMinimum=std::numeric_limits<double>::infinity();
    double crossMaximum=0;

    bool Add(const gp_Pnt& from, const gp_Pnt& to, double multiplier,
        const gp_Vec& main, const gp_Vec& cross)
    {
        const gp_Vec d=gp_Vec(from,to)*multiplier;
        const double a=d.Dot(main),b=d.Dot(cross);
        const double magnitude=std::max({1.,std::abs(from.X()),std::abs(from.Y()),std::abs(from.Z()),
            std::abs(to.X()),std::abs(to.Y()),std::abs(to.Z())});
        const double rounding=64*std::numeric_limits<double>::epsilon()*magnitude*multiplier;
        if (!std::isfinite(a) || !std::isfinite(b) || !std::isfinite(rounding)) return false;
        mainMinimum=std::min(mainMinimum,a-rounding);
        crossMaximum=std::max(crossMaximum,std::abs(b)+rounding);
        return true;
    }
};

[[nodiscard]] bool ProjectedJacobianPositive(const Spline& surface, const FoldChart& chart)
{
    const auto u=surface->UKnotSequence(),v=surface->VKnotSequence();
    const int p=surface->UDegree(),q=surface->VDegree();
    DerivativeBounds du,dv;
    for (int j=1;j<=surface->NbVPoles();++j) {
        if (v(j+q+1)<=chart.affected.first || v(j)>=chart.affected.last) continue;
        for (int i=1;i<=surface->NbUPoles();++i) {
            const auto point=surface->Pole(i,j);
            // Polynomial B-spline derivatives are convex combinations of
            // scaled control-point differences on each open knot span.
            if (i<surface->NbUPoles()) {
                const double span=u(i+p+1)-u(i+1);
                if (!(span>0) || !du.Add(point,surface->Pole(i+1,j),p/span,chart.across,chart.along)) return false;
            }
            if (j<surface->NbVPoles() && v(j+1)<chart.affected.last) {
                const double span=v(j+q+1)-v(j+1);
                if (!(span>0) || !dv.Add(point,surface->Pole(i,j+1),q/span,chart.along,chart.across)) return false;
            }
        }
    }
    if (!(du.mainMinimum>0) || !(dv.mainMinimum>0)) return false;
    const double diagonal=du.mainMinimum*dv.mainMinimum,cross=du.crossMaximum*dv.crossMaximum;
    // Bound the determinant of the projection to the local tangent plane.
    return std::isfinite(diagonal) && std::isfinite(cross) && diagonal>cross*(1+1e-8);
}

[[nodiscard]] std::vector<double> FoldGrevilleSites(const Spline& source)
{
    const auto knots=source->VKnotSequence();
    const int q=source->VDegree();
    std::vector<double> sites;
    for (int j=1;j<=source->NbVPoles();++j) {
        double sum=0;
        for (int k=1;k<=q;++k) sum+=knots(j+k);
        sites.push_back(sum/q);
    }
    return sites;
}

struct FoldRepair {
    Spline support;
    FoldChart chart;
    bool exchanged;
};

[[nodiscard]] std::optional<FoldRepair> TryFoldSpan(const Spline& source, FoldSpan span,
    const std::vector<double>& sites, double allowed, bool exchanged)
{
    const int left=static_cast<int>(std::upper_bound(sites.begin(),sites.end(),span.first)-sites.begin());
    const int right=static_cast<int>(std::lower_bound(sites.begin(),sites.end(),span.last)-sites.begin())+1;
    if (left<2 || right>=source->NbVPoles() || left+1>=right || !(sites[left-1]<sites[right-1])) return {};
    const auto knots=source->VKnotSequence();
    const FoldSpan affected{knots(left+1),knots(right+source->VDegree())};
    const auto chart=MakeFoldChart(source,affected);
    if (!chart || !HasLocalReversal(source,span,*chart)) return {};
    auto repaired=Copy(source);
    // Clamped outer rows define the exact rectangle. Move only interior
    // poles between fixed sites on either side of the fold.
    for (int i=2;i<source->NbUPoles();++i) {
        const auto a=source->Pole(i,left),b=source->Pole(i,right);
        for (int j=left+1;j<right;++j) {
            const auto t=(sites[j-1]-sites[left-1])/(sites[right-1]-sites[left-1]);
            const auto point=a.Translated(gp_Vec(a,b)*t);
            const double shift=point.Distance(source->Pole(i,j));
            if (!std::isfinite(shift) || shift>allowed) return {};
            repaired->SetPole(i,j,point);
        }
    }
    if (!ProjectedJacobianPositive(repaired,*chart)) return {};
    return FoldRepair{std::move(repaired),*chart,exchanged};
}

[[nodiscard]] std::vector<FoldSpan> ShortFoldSpans(const Spline& surface, bool exchange)
{
    if ((exchange?surface->NbVPoles():surface->NbUPoles())<3
        || (exchange?surface->UDegree():surface->VDegree())<3) return {};
    const int count=exchange?surface->NbUKnots():surface->NbVKnots();
    const auto knot=[&](int k){return exchange?surface->UKnot(k):surface->VKnot(k);};
    std::vector<FoldSpan> spans;
    for (int k=2;k<count-1;++k) {
        const FoldSpan span{knot(k),knot(k+1)};
        const double previous=span.first-knot(k-1),next=knot(k+2)-span.last;
        // Longer model features retain the usual shape-preserving fit.
        if ((span.last-span.first)*32<std::min(previous,next)) spans.push_back(span);
    }
    return spans;
}

[[nodiscard]] std::optional<FoldRepair> RepairLocalFold(const TopoDS_Face& face, const Spline& original,
    double allowed)
{
    if (original->IsURational() || original->IsVRational() || original->IsUPeriodic() || original->IsVPeriodic()
        || original->UMultiplicity(1)!=original->UDegree()+1
        || original->UMultiplicity(original->NbUKnots())!=original->UDegree()+1
        || original->VMultiplicity(1)!=original->VDegree()+1
        || original->VMultiplicity(original->NbVKnots())!=original->VDegree()+1
        || !OnNaturalRectangle(face,original)) return {};
    for (const bool exchange : {false,true}) {
        const auto spans=ShortFoldSpans(original,exchange);
        if (spans.empty()) continue;
        auto axis=exchange?Copy(original):original;
        if (exchange) axis->ExchangeUV();
        const auto sites=FoldGrevilleSites(axis);
        for (const auto span:spans)
            if (auto repaired=TryFoldSpan(axis,span,sites,allowed,exchange)) return repaired;
    }
    return {};
}


struct LocalFoldRefit {
    TopoDS_Face face;
    int poles;
    double deviation;
};

[[nodiscard]] std::optional<LocalFoldRefit> TryRefitLocalFold(const TopoDS_Face& face,
    const Spline& original, const UvBounds& active, double allowed, double modelTolerance)
{
    try {
        auto repair=RepairLocalFold(face,original,allowed);
        if (!repair) return {};
        // Retain the actual 3D curves and their pcurves to numerical precision,
        // even when the caller allows a looser interior refit.
        const double edgeBudget=std::min(allowed,modelTolerance*2);
        double reductionTolerance=allowed*.25;
        for (int attempt=0;attempt<4;++attempt,reductionTolerance*=.25) {
            auto reduced=ReduceKnots(repair->support,reductionTolerance);
            if (Poles(reduced)>=Poles(original) || !ProjectedJacobianPositive(reduced,repair->chart)) continue;
            if (repair->exchanged) reduced->ExchangeUV();
            const double deviation=DeviationBound(original,reduced,&active);
            if (!std::isfinite(deviation) || deviation>allowed) continue;
            auto made=TrimLike(face,reduced,edgeBudget,edgeBudget,modelTolerance,true);
            if (!made.IsNull()) return LocalFoldRefit{std::move(made),Poles(reduced),deviation};
        }
        return {};
    } catch (const Standard_Failure&) {
        return {};
    }
}

[[nodiscard]] Out Refit(const modeling::KernelShapeHandle& source, double toleranceMm,
    const geometry::GeometryTolerance& tolerance)
{
    if (!std::isfinite(toleranceMm) || !(toleranceMm > 0)) {
        return Failed("許容は 0 より大きい有限の値にしてください。");
    }
    TopoDS_Shape native;
    if (!source.Valid() || !LookupShape(source, native)) {
        return Out::Failure(base::MakeError(kEditSourceMissing, "面の形が見つかりません。", {}));
    }
    TopoDS_Face face;
    for (TopExp_Explorer at(native, TopAbs_FACE); at.More(); at.Next()) {
        if (!face.IsNull()) return Failed("複数の面を含む形は、一度に整えられません。",
            "先頭の面だけを残す操作は行いません。元の形は変更していません。");
        face = TopoDS::Face(at.Current());
    }
    if (face.IsNull()) return Failed("選んだものに面がありません。");
    if (!BRepCheck_Analyzer(face).IsValid()) return Failed("元の面に不正な境界があります。",
        "整える前に境界を修正してください。元の形は変更していません。");
    switch (BRepAdaptor_Surface(face).GetType()) {
    case GeomAbs_Plane: case GeomAbs_Cylinder: case GeomAbs_Cone:
    case GeomAbs_Sphere: case GeomAbs_Torus:
        return Failed("平面・円筒・円錐・球などの面は、すでにいちばん簡単な形です。",
            "整え直す必要はありません(形を変えずに制御点を減らす余地がありません)。");
    default: break;
    }
    const auto type = BRepAdaptor_Surface(face).GetType();
    if (type != GeomAbs_BSplineSurface && type != GeomAbs_BezierSurface) {
        // Exact conic/swept conversions can change parameterization. Convert the
        // complete private face, including pcurves, rather than just its support.
        const int loops = WireCount(face);
        BRepBuilderAPI_Copy privateCopy(face, true, false);
        if (!privateCopy.IsDone()) return Failed("元の面を保護するコピーを作れませんでした。");
        BRepBuilderAPI_NurbsConvert conversion(privateCopy.Shape(), true);
        if (!conversion.IsDone()) return Failed("境界を保つ形式へ変換できませんでした。");
        TopExp_Explorer faces(conversion.Shape(), TopAbs_FACE);
        if (!faces.More()) return Failed("形式変換後の面がありません。");
        face = TopoDS::Face(faces.Current());
        faces.Next();
        if (faces.More() || WireCount(face) != loops || !BRepCheck_Analyzer(face).IsValid()) {
            return Failed("形式変換で元の境界を保てませんでした。");
        }
    }
    Spline original = Copy(GeomConvert::SurfaceToBSplineSurface(BRep_Tool::Surface(face)));
    const bool periodic=original->IsUPeriodic() || original->IsVPeriodic();
    if (periodic) {
        double u0, u1, v0, v1;
        original->Bounds(u0, u1, v0, v1);
        original->Segment(u0, u1, v0, v1);
    }
    const int before = Poles(original);
    if (before > 32768) return Failed("制御点が多く、一度に整えられません。", "面を分けて整えてください。");
    UvBounds active;BRepTools::UVBounds(face,active[0],active[1],active[2],active[3]);
    if(!periodic&&!std::isfinite(ExtrapolationFactor(original,active)))
        return Failed("元の曲面の範囲外まで切断境界が延びています。",
            "範囲外を切り捨てずに停止しました。元の形は変更していません。");
    const auto* boundedDomain=periodic?nullptr:&active;
    double restrictionRoundoff=0;
    const bool restricted=!periodic&&RestrictActiveSupport(face,original,restrictionRoundoff);
    if (restrictionRoundoff > toleranceMm) return Failed("有効な面の範囲を許容内で取り出せませんでした。");
    Spline best = ReduceKnots(original, toleranceMm * .25);
    double bound = DeviationBound(original, best,boundedDomain)+restrictionRoundoff;
    if (!std::isfinite(bound) || bound > toleranceMm) {
        best = Copy(original);
        bound = restrictionRoundoff;
    }
    // The native approximator knows the original continuity intervals. A result that
    // merely HasResult() is NOT sufficient; it must also pass our independent bound.
    try {
        GeomConvert_ApproxSurface approximation(original, toleranceMm * .5,
            GeomAbs_C2, GeomAbs_C2, 8, 8, 128, 1);
        if (approximation.IsDone() && !approximation.Surface().IsNull()
            && std::isfinite(approximation.MaxError()) && approximation.MaxError() <= toleranceMm
            && Poles(approximation.Surface()) < Poles(best)) {
            const double measured = DeviationBound(original, approximation.Surface(),boundedDomain)+restrictionRoundoff;
            if (std::isfinite(measured) && measured <= toleranceMm) {
                best = approximation.Surface();
                bound = measured;
            }
        }
    } catch (const Standard_Failure&) {
        // A certified native knot reduction can still be used if global refitting fails.
    }
    const auto unfold = !restricted && !periodic
        ? TryRefitLocalFold(face, original, active, toleranceMm, tolerance.modelLinearMm) : std::nullopt;
    const int after = unfold ? unfold->poles : Poles(best);
    if (unfold) bound=unfold->deviation;
    if (after >= before) return Failed("指定した許容内では制御点を減らせませんでした。",
        "元の形は変更していません。この面はそのまま使うか、許容を見直してください。");
    if (!std::isfinite(bound) || bound > toleranceMm) {
        return Failed("元の面からの偏差が許容内であることを確認できませんでした。");
    }
    const TopoDS_Face made = unfold ? unfold->face : TrimLike(face, best, std::max(Precision::Confusion(),
        bound + tolerance.modelLinearMm), toleranceMm, tolerance.modelLinearMm, restricted);
    if (made.IsNull()) return Failed("整えた面の境界や穴を保てませんでした。", "元の形は変更していません。");
    auto finished = detail::FinishSurfaceResult(made, tolerance);
    if (!finished.HasValue()) return Out::Failure(finished.Diagnostics());
    SurfaceEditResult result;
    result.surface = finished.Value();
    result.deviationMm = bound;
    result.polesBefore = before;
    result.polesAfter = after;
    result.noteJa = "制御点 " + std::to_string(before) + " → " + std::to_string(after)
        + "、元の面からの偏差の上限 " + Mm(bound) + " mm(許容 " + Mm(toleranceMm) + " mm)。";
    if (unfold) result.noteJa += " 局所的な面内の折返しを補正しました。";
    if (restricted) result.noteJa += " 使っている範囲だけに整理しました。";
    return Out::Success(std::move(result), finished.Diagnostics());
}
} // namespace

std::optional<TopoDS_Face> detail::RestrictOffsetSupport(
    const TopoDS_Face& face, const geometry::GeometryTolerance& tolerance)
{
    try {
        if (BRepAdaptor_Surface(face).GetType()!=GeomAbs_BSplineSurface) return std::nullopt;
        // RestrictActiveSupport copies before editing; avoid an extra copy for
        // every smooth B-spline that already uses the existing offset path.
        auto support=GeomConvert::SurfaceToBSplineSurface(BRep_Tool::Surface(face));
        if (Poles(support)>32768 || support->Continuity()!=GeomAbs_C0) return std::nullopt;
        double roundoff=0;
        if (!RestrictActiveSupport(face,support,roundoff)
            || support->Continuity()<GeomAbs_C1 || roundoff>tolerance.modelLinearMm) return std::nullopt;
        auto made=TrimLike(face,support,tolerance.modelLinearMm,
            tolerance.modelLinearMm,tolerance.modelLinearMm,true);
        if (made.IsNull()) return std::nullopt;
        return made;
    } catch (const Standard_Failure&) {
        return std::nullopt; // Keep the existing refusal rather than changing geometry.
    }
}

base::Result<SurfaceEditResult> RefitSurface(const modeling::KernelShapeHandle& source,
    double toleranceMm, const geometry::GeometryTolerance& tolerance)
{
    try {
        return Refit(source, toleranceMm, tolerance);
    } catch (const Standard_Failure& failure) {
        return Failed("面を整えられませんでした。", failure.what());
    } catch (const std::exception& failure) {
        return Failed("面を整えられませんでした。", failure.what());
    } catch (...) {
        return Failed("面を整えられませんでした。");
    }
}
} // namespace kachakacha::v2::kernel
#endif
