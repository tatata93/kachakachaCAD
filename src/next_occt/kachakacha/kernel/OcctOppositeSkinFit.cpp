#include "kachakacha/kernel/OcctOppositeSkinFit.h"
#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctCorrectedThicken.h"
#include <BSplCLib.hxx>
#include <NCollection_Array1.hxx>
#include <math_Gauss.hxx>
#include <math_Matrix.hxx>
#include <math_Vector.hxx>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace kachakacha::v2::kernel::detail {
namespace {
struct BasisTerm { int index; double value; double derivative; };
struct Pole { gp_XYZ point; double weight; gp_XYZ prior; };
struct Coefficient { int pole; double value, du, dv; };

struct Sample {
    std::vector<Coefficient> coefficients;
    gp_XYZ reference, target, du, dv;
    double area;
};

struct Observation {
    gp_XYZ error, du, dv;
    double distance, determinant;
};

struct SplineEdge {
    bool fixedU;
    bool upper;

    bool ContainsPole(int u, int v, int uCount, int vCount) const
    {
        return fixedU ? u == (upper ? uCount : 1) : v == (upper ? vCount : 1);
    }
};

constexpr std::array<SplineEdge, 4> splineEdges{{{true, false}, {true, true}, {false, false}, {false, true}}};

struct OffsetSeam {
    SplineEdge edge;
    gp_XYZ anchor, normal;
    double materialSide;
};

bool BoundsFit(const OffsetSeam& seam, const Geom_BSplineSurface& source,
    const math_Vector& motion, double tolerance)
{
    const int uCount = source.NbUPoles();
    const int vCount = source.NbVPoles();
    for (int u = 1; u <= uCount; ++u) for (int v = 1; v <= vCount; ++v) {
        if (seam.edge.ContainsPole(u, v, uCount, vCount)) continue;
        const int i = 3 * ((u - 1) * vCount + v - 1);
        const auto point = source.Pole(u, v).XYZ() + gp_XYZ(motion(i + 1), motion(i + 2), motion(i + 3));
        if (seam.materialSide * (point - seam.anchor).Dot(seam.normal) < -tolerance) return false;
    }
    return true;
}

std::optional<OffsetSeam> SupportingPlane(const Geom_BSplineSurface& source, SplineEdge edge,
    double linearTolerance)
{
    const int uCount = source.NbUPoles();
    const int vCount = source.NbVPoles();
    std::vector<gp_XYZ> boundary;
    for (int u = 1; u <= uCount; ++u) for (int v = 1; v <= vCount; ++v)
        if (edge.ContainsPole(u, v, uCount, vCount)) boundary.push_back(source.Pole(u, v).XYZ());

    const auto anchor = boundary.front();
    gp_XYZ longest;
    for (const auto& point : boundary) {
        const auto arm = point - anchor;
        if (arm.SquareModulus() > longest.SquareModulus()) longest = arm;
    }
    const double span = longest.Modulus();
    if (span <= linearTolerance) return {};
    gp_XYZ normal;
    for (const auto& point : boundary) {
        const auto perpendicular = longest.Crossed(point - anchor);
        if (perpendicular.SquareModulus() > normal.SquareModulus()) normal = perpendicular;
    }
    if (normal.Modulus() <= span * linearTolerance) return {};
    normal.Normalize();
    for (const auto& point : boundary)
        if (std::abs((point - anchor).Dot(normal)) > linearTolerance) return {};

    double minimum = 0, maximum = 0;
    for (int u = 1; u <= uCount; ++u) for (int v = 1; v <= vCount; ++v) {
        const double distance = (source.Pole(u, v).XYZ() - anchor).Dot(normal);
        minimum = std::min(minimum, distance);
        maximum = std::max(maximum, distance);
    }
    if (maximum > linearTolerance && minimum >= -linearTolerance) return OffsetSeam{edge, anchor, normal, 1};
    if (minimum < -linearTolerance && maximum <= linearTolerance) return OffsetSeam{edge, anchor, normal, -1};
    return {};
}

std::optional<OffsetSeam> TangentSeam(const Geom_BSplineSurface& source, SplineEdge edge,
    std::span<const OppositeSkinSample> stations, double linearTolerance, double angularTolerance)
{
    const auto seam = SupportingPlane(source, edge, linearTolerance);
    if (!seam) return {};
    const double parameter = edge.fixedU ? source.UKnot(edge.upper ? source.NbUKnots() : 1)
        : source.VKnot(edge.upper ? source.NbVKnots() : 1);
    const double parameterTolerance = 1e-12 * std::max(1., std::abs(parameter));
    std::size_t tangentSamples = 0;
    for (const auto& station : stations) {
        const double value = edge.fixedU ? station.u : station.v;
        if (std::abs(value - parameter) > parameterTolerance) continue;
        if (std::abs(station.normal.XYZ().Dot(seam->normal)) > angularTolerance) return {};
        ++tangentSamples;
    }
    if (tangentSamples < static_cast<std::size_t>(edge.fixedU ? source.NbVPoles() : source.NbUPoles())) return {};
    return seam;
}

gp_XYZ PreserveSeams(gp_XYZ shift, std::span<const OffsetSeam> seams, int u, int v, int uCount, int vCount)
{
    // The same pole can be on two seams. Remove the normal components in
    // an orthonormal basis so the correction stays in both planes.
    std::array<gp_XYZ, 3> constrained;
    std::size_t count = 0;
    for (const auto& seam : seams) {
        if (!seam.edge.ContainsPole(u, v, uCount, vCount)) continue;
        auto axis = seam.normal;
        for (std::size_t i = 0; i < count; ++i) axis -= constrained[i] * axis.Dot(constrained[i]);
        const auto length = axis.Modulus();
        if (length <= 1e-10) continue;
        constrained[count++] = axis / length;
        if (count == constrained.size()) break;
    }
    for (std::size_t i = 0; i < count; ++i) shift -= constrained[i] * shift.Dot(constrained[i]);
    return shift;
}

bool RepairSeamEnd(const Geom_BSplineSurface& source, Geom_BSplineSurface& opposite,
                   const OffsetSeam& seam, bool atEnd, double tolerance)
{
    const bool fixedU = seam.edge.fixedU;
    const auto movingKnots = fixedU ? source.VKnots() : source.UKnots();
    const auto movingMultiplicity = fixedU ? source.VMultiplicities() : source.UMultiplicities();
    const auto degree = fixedU ? source.VDegree() : source.UDegree();
    if ((atEnd ? movingMultiplicity.Last() : movingMultiplicity.First()) != degree+1) return false;
    const double fixed = fixedU ? source.UKnot(seam.edge.upper ? source.NbUKnots() : 1)
                                : source.VKnot(seam.edge.upper ? source.NbVKnots() : 1);
    const int fixedCount = fixedU ? source.NbUPoles() : source.NbVPoles();
    const int fixedPole = seam.edge.upper ? fixedCount : 1;
    const int count = fixedU ? source.NbVPoles() : source.NbUPoles();
    const auto pole = [&](const Geom_BSplineSurface& skin, int index) -> const gp_Pnt& {
        return fixedU ? skin.Pole(fixedPole,index) : skin.Pole(index,fixedPole);
    };
    const int corner = atEnd ? count : 1;
    const int otherCorner = atEnd ? 1 : count;
    const double varying = atEnd ? movingKnots.Last() : movingKnots.First();
    const double u = fixedU ? fixed : varying;
    const double v = fixedU ? varying : fixed;
    const gp_Pnt start = source.Value(u,v);
    const gp_Pnt end = opposite.Value(u,v);
    if (start.Distance(pole(source,corner))>tolerance || end.Distance(pole(opposite,corner))>tolerance)
        return false;

    auto towardSeam = seam.normal.Crossed(gp_Vec(start,end).XYZ());
    const auto length = towardSeam.Modulus();
    if (length <= tolerance) return false;
    towardSeam /= length;
    // At a clamped spline end the first distinct pole gives the limiting
    // tangent even when coincident poles make the first derivative zero.
    const int step = atEnd ? -1 : 1;
    gp_Vec tangent;
    for (int i=corner+step; i!=otherCorner+step; i+=step) {
        tangent = gp_Vec(start,pole(source,i));
        if (tangent.Magnitude()>tolerance) break;
    }
    const double projection = tangent.XYZ().Dot(towardSeam);
    if (std::abs(projection)<=tolerance) return false;
    if (projection<0.) towardSeam *= -1.;
    const auto side = [&](const gp_Pnt& p) { return (p.XYZ()-start.XYZ()).Dot(towardSeam); };
    // Use the end connector as a divider only when the source seam is
    // confined to one side and the far end of the fitted seam is on it too.
    if (side(pole(opposite,otherCorner))<=tolerance) return false;
    for (int i=1; i<=count; ++i) {
        if (source.Weight(fixedU ? fixedPole : i, fixedU ? i : fixedPole)<=0.
            || side(pole(source,i))<-tolerance) return false;
    }

    bool adjusted = false;
    for (int i=2; i<count; ++i) {
        const auto& p = pole(opposite,i);
        const auto distance = side(p);
        if (distance>=-tolerance) continue;
        // Leave clearance for the edge and sewing tolerances while keeping
        // both end vertices and the planar mating line in place.
        const gp_Pnt clipped(p.XYZ()+towardSeam*(8*tolerance-distance));
        opposite.SetPole(fixedU ? fixedPole : i, fixedU ? i : fixedPole, clipped);
        adjusted = true;
    }
    return adjusted;
}

bool SkinFitsSeamPlane(const Geom_BSplineSurface& skin, const OffsetSeam& seam, double tolerance)
{
    const int uCount = skin.NbUPoles();
    const int vCount = skin.NbVPoles();
    for (int u=1; u<=uCount; ++u) for (int v=1; v<=vCount; ++v) {
        const double distance = (skin.Pole(u,v).XYZ()-seam.anchor).Dot(seam.normal);
        if (seam.edge.ContainsPole(u,v,uCount,vCount) && std::abs(distance)>tolerance) return false;
        if (seam.materialSide*distance<-tolerance) return false;
    }
    return true;
}

bool HasClampedPositiveBasis(const Geom_BSplineSurface& surface)
{
    if (surface.IsUPeriodic() || surface.IsVPeriodic()) return false;
    const auto u = surface.UMultiplicities();
    const auto v = surface.VMultiplicities();
    if (u.First() != surface.UDegree() + 1 || u.Last() != u.First()
        || v.First() != surface.VDegree() + 1 || v.Last() != v.First()) return false;
    for (int i = 1; i <= surface.NbUPoles(); ++i) for (int j = 1; j <= surface.NbVPoles(); ++j)
        if (!std::isfinite(surface.Weight(i, j)) || surface.Weight(i, j) <= 0.) return false;
    return true;
}

std::vector<BasisTerm> Basis(const NCollection_Array1<double>& knots,int degree,double t,int poles)
{
    const int order=degree+1;
    math_Matrix values(1,2,1,order,0.);
    int first=0;
    if(BSplCLib::EvalBsplineBasis(1,order,knots,t,first,values))
        throw std::runtime_error("B-spline basis evaluation failed");
    if(first<1||first+order-1>poles)throw std::runtime_error("B-spline basis out of range");
    std::vector<BasisTerm> basis;
    basis.reserve(order);
    for(int index=0;index<order;++index)
        basis.push_back({first+index-1,values(1,index+1),values(2,index+1)});
    return basis;
}

std::vector<Coefficient> Coefficients(const std::vector<BasisTerm>& u,const std::vector<BasisTerm>& v,
    const std::vector<Pole>& poles,int vCount)
{
    std::vector<Coefficient> terms;
    double total=0,du=0,dv=0;
    for(const auto& a:u)for(const auto& b:v) {
        const int index=a.index*vCount+b.index;
        const double w=poles[index].weight;
        const auto c=Coefficient{index,w*a.value*b.value,w*a.derivative*b.value,w*a.value*b.derivative};
        terms.push_back(c);
        total+=c.value;du+=c.du;dv+=c.dv;
    }
    if(!std::isfinite(total)||total<=0)throw std::runtime_error("Nonpositive rational denominator");
    for(auto& c:terms) {
        c.value/=total;
        c.du=(c.du-c.value*du)/total;
        c.dv=(c.dv-c.value*dv)/total;
    }
    return terms;
}

Observation Observe(const Sample& s,const math_Vector& motion)
{
    gp_XYZ error=s.target.Reversed(),du=s.du,dv=s.dv;
    for(const auto& c:s.coefficients) {
        const int i=3*c.pole+1;
        const gp_XYZ shift(motion(i),motion(i+1),motion(i+2));
        error+=shift*c.value;
        du+=shift*c.du;
        dv+=shift*c.dv;
    }
    return {error,du,dv,error.Modulus(),du.Crossed(dv).Dot(s.reference)/s.area};
}

struct Quality {
    double objective, maxDistance, minDeterminant, rms;
};

constexpr double minDeterminant=.035;

Quality Evaluate(const std::vector<Sample>& samples,const math_Vector& motion,const math_Matrix& regularization,
    double clearance,double positionWeight,double orientationWeight)
{
    Quality value{0,0,std::numeric_limits<double>::infinity(),0};
    for(const auto& sample:samples) {
        const auto r=Observe(sample,motion);
        const double position=std::max(0.,r.distance-clearance);
        const double orientation=std::max(0.,minDeterminant-r.determinant);
        value.objective+=positionWeight*position*position+orientationWeight*orientation*orientation;
        value.rms+=r.distance*r.distance;
        value.maxDistance=std::max(value.maxDistance,r.distance);
        value.minDeterminant=std::min(value.minDeterminant,r.determinant);
    }
    value.objective=(value.objective+value.rms)/samples.size();
    value.rms=std::sqrt(value.rms/samples.size());
    for(int a=1;a<=motion.Upper();++a)for(int b=1;b<=motion.Upper();++b)
        value.objective+=motion(a)*regularization(a,b)*motion(b);
    return value;
}

void AddPenalty(math_Matrix& system,math_Vector& gradient,const Sample& sample,double residual,double weight,
    const gp_XYZ& byPosition,const gp_XYZ& byDu,const gp_XYZ& byDv)
{
    std::vector<std::pair<int,double>> terms;
    terms.reserve(sample.coefficients.size()*3);
    for(const auto& c:sample.coefficients) {
        const auto row=c.value*byPosition+c.du*byDu+c.dv*byDv;
        for(int axis=1;axis<=3;++axis)terms.emplace_back(3*c.pole+axis,row.Coord(axis));
    }
    for(const auto& [index,component]:terms) {
        gradient(index)+=weight*residual*component;
        for(const auto& [other,value]:terms)
            system(index,other)+=weight*component*value;
    }
}

void CurveRegularization(math_Matrix& regular,int start,int stride)
{
    constexpr int values[]{1,-2,1};
    for(int a=0;a<3;++a)for(int b=0;b<3;++b)
        for(int axis=1;axis<=3;++axis)
            regular(3*(start+a*stride)+axis,3*(start+b*stride)+axis)+=.001*values[a]*values[b];
}

std::optional<math_Vector> Fit(const std::vector<Pole>& poles,const std::vector<Sample>& samples,int uCount,int vCount,double thickness)
{
    const int size=static_cast<int>(3*poles.size());
    math_Matrix regular(1,size,1,size,0.);
    for(int i=1;i<=size;++i)regular(i,i)=1e-6;
    for(int u=0;u<uCount;++u)for(int v=0;v<vCount;++v) {
        const int index=u*vCount+v;
        if(u+2<uCount)CurveRegularization(regular,index,vCount);
        if(v+2<vCount)CurveRegularization(regular,index,1);
    }
    math_Matrix normal=regular;
    math_Vector target(1,size,0.);
    const double scale=1./samples.size();
    for(const auto& sample:samples)
        for(const auto& a:sample.coefficients)for(int axis=1;axis<=3;++axis) {
            const int index=3*a.pole+axis;
            target(index)+=scale*a.value*sample.target.Coord(axis);
            for(const auto& b:sample.coefficients)normal(index,3*b.pole+axis)+=scale*a.value*b.value;
        }

    const double clearance = thickness * (kCorrectedOffsetErrorFraction - .03);
    math_Vector displacement(1,size);
    for(int i=0;i<static_cast<int>(poles.size());++i)
        for(int axis=1;axis<=3;++axis)displacement(3*i+axis)=poles[i].prior.Coord(axis);
    math_Vector best=displacement;
    // Prefer an admissible fit, then the one with the lowest RMS position error.
    std::pair<double,double> bestRank{std::numeric_limits<double>::infinity(),0.};
    // Increase the penalties independently so a localized position error
    // does not get washed out by the residuals elsewhere on the surface.
    constexpr std::array weights{std::pair(.5,.5),std::pair(5.,5.),std::pair(30.,30.),
        std::pair(300.,30.),std::pair(3000.,80.),std::pair(30000.,180.),std::pair(300000.,360.)};
    for(const auto& [positionWeight,orientationWeight]:weights) {
        for (int iteration = 0; iteration < 40; ++iteration) {
            // Linearize only the violated constraints. The squared position
            // objective and regularization already have an exact Hessian.
            math_Matrix system=normal;
            math_Vector gradient(1,size,0.);
            for(int a=1;a<=size;++a) {
                gradient(a)=-target(a);
                for(int b=1;b<=size;++b)gradient(a)+=normal(a,b)*displacement(b);
            }
            for(const auto& sample:samples) {
                const auto r=Observe(sample,displacement);
                if(r.distance>clearance)
                    AddPenalty(system,gradient,sample,r.distance-clearance,positionWeight*scale,
                        r.error/r.distance,{},{});
                if(r.determinant<minDeterminant)
                    AddPenalty(system,gradient,sample,r.determinant-minDeterminant,orientationWeight*scale,
                        {},r.dv.Crossed(sample.reference)/sample.area,sample.reference.Crossed(r.du)/sample.area);
            }
            const math_Gauss equations(system);
            if(!equations.IsDone())throw std::runtime_error("Singular offset fit");
            equations.Solve(gradient);
            const auto prior=Evaluate(samples,displacement,regular,clearance,positionWeight,orientationWeight);
            bool advanced=false;
            for(int attempt=0;attempt<18;++attempt) {
                const double step=std::ldexp(1.,-attempt);
                math_Vector candidate=displacement;
                for(int i=1;i<=size;++i)candidate(i)-=step*gradient(i);
                if(Evaluate(samples,candidate,regular,clearance,positionWeight,orientationWeight).objective<prior.objective) {
                    displacement=candidate;advanced=true;break;
                }
            }
            if(!advanced)break;
        }
        const auto q=Evaluate(samples,displacement,regular,clearance,positionWeight,orientationWeight);
        const auto rank=std::pair{std::max(0.,q.maxDistance-thickness*kCorrectedOffsetErrorFraction)+thickness*std::max(0.,-q.minDeterminant),q.rms};
        if(rank<bestRank){best=displacement;bestRank=rank;}
    }
    if (bestRank.first > 0. || !std::isfinite(bestRank.second)) return {};
    return best;
}
}

occ::handle<Geom_BSplineSurface> FitOppositeSkin(const occ::handle<Geom_BSplineSurface>& source,
    std::span<const OppositeSkinSample> stations, std::span<const gp_Vec> initialNormals,
    double orientation, double signedThickness, const geometry::GeometryTolerance& tolerance,
    const Geom_BSplineSurface* exactSupport)
{
    const int uCount = source->NbUPoles();
    const int vCount = source->NbVPoles();
    if (!CanFitOppositeSkin(*source) || stations.empty()
        || initialNormals.size() != static_cast<std::size_t>(uCount * vCount)) return {};

    std::vector<Pole> poles;
    poles.reserve(initialNormals.size());
    for (int u = 1; u <= uCount; ++u) for (int v = 1; v <= vCount; ++v) {
        const auto shift = initialNormals[(u - 1) * vCount + v - 1] * signedThickness;
        poles.push_back({source->Pole(u, v).XYZ(), source->Weight(u, v), shift.XYZ()});
    }

    const auto uKnots = source->UKnotSequence();
    const auto vKnots = source->VKnotSequence();
    std::vector<Sample> samples;
    std::vector<double> areas;
    samples.reserve(stations.size());
    areas.reserve(stations.size());
    for (const auto& station : stations) {
        const auto coefficients = Coefficients(
            Basis(uKnots, source->UDegree(), station.u, uCount),
            Basis(vKnots, source->VDegree(), station.v, vCount), poles, vCount);
        gp_Pnt point;
        gp_Vec du, dv;
        source->D1(station.u, station.v, point, du, dv);
        auto area = du.Crossed(dv).Magnitude();
        auto target = station.normal * signedThickness;
        if (exactSupport) {
            gp_Pnt exactPoint;
            gp_Vec exactDu, exactDv;
            exactSupport->D1(station.u, station.v, exactPoint, exactDu, exactDv);
            area = exactDu.Crossed(exactDv).Magnitude();
            target += gp_Vec(point, exactPoint);
        }
        if (!std::isfinite(area)) return {};
        samples.push_back({coefficients, (station.normal * orientation).XYZ(),
            target.XYZ(), du.XYZ(), dv.XYZ(), area});
        areas.push_back(area);
    }
    const auto center = areas.begin() + areas.size() / 2;
    std::nth_element(areas.begin(), center, areas.end());
    if (*center <= 0.) return {};
    for (auto& sample : samples) sample.area = std::max(sample.area, *center * 1e-4);

    const auto displacement = Fit(poles, samples, uCount, vCount, std::abs(signedThickness));
    if (!displacement) return {};
    // A normal offset stays on a planar seam when the source normals
    // run in that plane. Keep the fitted edge on that same plane.
    std::vector<OffsetSeam> seams;
    const double maxNormalProjection = std::sin(std::max(tolerance.modelAngularRad,
        tolerance.modelLinearMm / std::abs(signedThickness)));
    for (const auto edge : splineEdges) {
        const auto seam = TangentSeam(*source, edge, stations, tolerance.modelLinearMm, maxNormalProjection);
        // Pinning the border should close the seam by itself. If the interior
        // already extends across that plane, it is not a divider for this fit.
        if (seam && BoundsFit(*seam, *source, *displacement, tolerance.modelLinearMm))
            seams.push_back(*seam);
    }

    auto opposite = occ::handle<Geom_BSplineSurface>::DownCast(source->Copy());
    for (int u = 1; u <= uCount; ++u) for (int v = 1; v <= vCount; ++v) {
        const int i = (u - 1) * vCount + v - 1;
        const gp_XYZ shift((*displacement)(3 * i + 1), (*displacement)(3 * i + 2), (*displacement)(3 * i + 3));
        const auto point = poles[i].point + PreserveSeams(shift, seams, u, v, uCount, vCount);
        if (!std::isfinite(point.X()) || !std::isfinite(point.Y()) || !std::isfinite(point.Z())) return {};
        // Positive spline weights keep the skin within the hull of its
        // control points. A detected mating seam must bound that hull.
        for (const auto& seam : seams)
            if (seam.materialSide * (point - seam.anchor).Dot(seam.normal) < -tolerance.modelLinearMm) return {};
        opposite->SetPole(u, v, gp_Pnt(point));
    }
    return opposite;
}

occ::handle<Geom_BSplineSurface> RepairOppositeSkinSeamEnds(
    const occ::handle<Geom_BSplineSurface>& source,
    const occ::handle<Geom_BSplineSurface>& fitted,
    std::span<const OppositeSkinSample> stations, double signedThickness,
    const geometry::GeometryTolerance& tolerance)
{
    const double linear = tolerance.modelLinearMm;
    const double angular = std::sin(std::max(tolerance.modelAngularRad, linear/std::abs(signedThickness)));
    std::vector<OffsetSeam> seams;
    for (const auto edge : splineEdges) {
        const auto seam = TangentSeam(*source,edge,stations,linear,angular);
        if (seam && SkinFitsSeamPlane(*fitted,*seam,linear)) seams.push_back(*seam);
    }
    if (seams.empty()) return {};
    auto repaired = occ::handle<Geom_BSplineSurface>::DownCast(fitted->Copy());
    bool adjusted = false;
    for (const auto& seam : seams) {
        adjusted |= RepairSeamEnd(*source,*repaired,seam,false,linear);
        adjusted |= RepairSeamEnd(*source,*repaired,seam,true,linear);
    }
    if (!adjusted) return {};
    for (const auto& seam : seams)
        if (!SkinFitsSeamPlane(*repaired,seam,linear)) return {};
    return repaired;
}

bool HasPlanarSupportingEnd(const Geom_BSplineSurface& source, double tolerance)
{
    return HasClampedPositiveBasis(source) && std::ranges::any_of(splineEdges, [&](const auto edge) {
        return SupportingPlane(source, edge, tolerance).has_value();
    });
}

occ::handle<Geom_BSplineSurface> CloseOppositeSkinAtSupportingEnd(const Geom_BSplineSurface& source,
    const Geom_BSplineSurface& fitted, double tolerance)
{
    if (!HasClampedPositiveBasis(source) || !HasClampedPositiveBasis(fitted)) return {};
    const int uCount = fitted.NbUPoles();
    const int vCount = fitted.NbVPoles();
    std::optional<OffsetSeam> end;
    for (const auto edge : splineEdges) {
        const auto plane = SupportingPlane(source, edge, tolerance);
        if (!plane) continue;
        const auto inward = plane->normal * plane->materialSide;
        bool crosses = false;
        for (int u = 1; u <= uCount; ++u) for (int v = 1; v <= vCount; ++v)
            crosses |= (fitted.Pole(u, v).XYZ() - plane->anchor).Dot(inward) < -tolerance;
        if (!crosses) continue;
        if (end) return {};
        end = plane;
    }
    if (!end) return {};

    // A clamped positive-weight spline stays in the hull of its poles.
    // The source and opposite edge can therefore meet a planar cap from
    // the same side. Keep the interior poles clear of the sewing tolerance.
    auto closed = occ::handle<Geom_BSplineSurface>::DownCast(fitted.Copy());
    const auto inward = end->normal * end->materialSide;
    for (int u = 1; u <= uCount; ++u) for (int v = 1; v <= vCount; ++v) {
        const auto point = fitted.Pole(u, v).XYZ();
        const double distance = (point - end->anchor).Dot(inward);
        const bool atEnd = end->edge.ContainsPole(u, v, uCount, vCount);
        const double correction = atEnd ? -distance : std::max(0., 8 * tolerance - distance);
        if (correction != 0.) closed->SetPole(u, v, gp_Pnt(point + inward * correction));
    }
    return closed;
}

bool CanFitOppositeSkin(const Geom_BSplineSurface& surface)
{
    // The dense system has three unknowns per pole. Bound the cost of the
    // interactive fallback before allocating or sampling a large surface.
    constexpr int maximumFitPoles = 120;
    return !surface.IsUPeriodic() && !surface.IsVPeriodic()
        && surface.NbUPoles() <= maximumFitPoles / surface.NbVPoles();
}
}
#endif
