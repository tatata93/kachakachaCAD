#include "kachakacha/kernel/OcctCorrectedThicken.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctSolidExport.h"
#include "kachakacha/kernel/OcctThickenSource.h"

#include <BRepAdaptor_Surface.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepLib.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepTools.hxx>
#include <BRep_Tool.hxx>
#include <BRep_Builder.hxx>
#include <Bnd_Box2d.hxx>
#include <BndLib_Add2dCurve.hxx>
#include <Geom_BezierSurface.hxx>
#include <Geom_BSplineSurface.hxx>
#include <GeomConvert_BSplineSurfaceToBezierSurface.hxx>
#include <Precision.hxx>
#include <Standard_Failure.hxx>
#include <TColStd_Array1OfReal.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Solid.hxx>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>
#include <utility>
#include <vector>

namespace kachakacha::v2::kernel::detail {
namespace {
struct ParameterBounds {
    double u0, u1, v0, v1;
};

struct NormalCoefficient {
    gp_Vec vector;
    double uncertainty;
};

struct ShapeGuard {
    modeling::KernelShapeHandle handle;
    ~ShapeGuard() { if (handle.Valid()) ReleaseShape(handle); }
};

std::vector<double> ProductWeights(int leftDegree, int rightDegree)
{
    const auto row = [](int degree) {
        std::vector<double> values(degree + 1, 1.);
        for (int i = 1; i <= degree; ++i) values[i] = values[i - 1] * (degree - i + 1) / i;
        return values;
    };
    const auto left = row(leftDegree);
    const auto right = row(rightDegree);
    const auto product = row(leftDegree + rightDegree);
    std::vector<double> weights;
    for (int i = 0; i <= leftDegree; ++i)
        for (int j = 0; j <= rightDegree; ++j)
            weights.push_back(left[i] * right[j] / product[i + j]);
    return weights;
}

std::vector<NormalCoefficient> NormalCoefficients(const Geom_BezierSurface& patch)
{
    const int m = patch.UDegree();
    const int n = patch.VDegree();
    const auto& poles = patch.Poles();
    const auto uWeights = ProductWeights(m - 1, m);
    const auto vWeights = ProductWeights(n, n - 1);
    std::vector<gp_Vec> crossCoefficients(4 * m * n, gp_Vec(0, 0, 0));
    std::vector<double> coefficientScale(crossCoefficients.size());
    // Multiply the two derivative polynomials in the Bernstein basis.
    // Their cross product at each parameter is a convex combination of
    // the resulting vectors, so a cone containing these vectors covers
    // the whole patch, including regions between sample points.
    for (int i = 0; i < m; ++i) for (int j = 0; j <= n; ++j) {
        const gp_Vec du(poles(i + 1, j + 1), poles(i + 2, j + 1));
        const auto uLength = du.Magnitude();
        for (int k = 0; k <= m; ++k) for (int l = 0; l < n; ++l) {
            const gp_Vec dv(poles(k + 1, l + 1), poles(k + 1, l + 2));
            const double uWeight = uWeights[i * (m + 1) + k];
            const double vWeight = vWeights[j * n + l];
            const auto index = (i + k) * 2 * n + j + l;
            const auto weight = uWeight * vWeight;
            crossCoefficients[index] += du.Crossed(dv) * weight;
            coefficientScale[index] += uLength * dv.Magnitude() * weight;
        }
    }
    const double roundoff = std::numeric_limits<double>::epsilon() * 256 * (m + 1) * (n + 1);
    std::vector<NormalCoefficient> normals;
    normals.reserve(crossCoefficients.size());
    for (std::size_t i = 0; i < crossCoefficients.size(); ++i)
        normals.push_back({crossCoefficients[i], coefficientScale[i] * roundoff});
    return normals;
}

// A translation of length t differs from the ideal displacement by
// t*sqrt(2-2*cos(angle)). Each coefficient must fit the correction cone.
constexpr auto kDirectionCosine = 1 - kCorrectedOffsetErrorFraction * kCorrectedOffsetErrorFraction / 2;

bool InsideDirectionCone(const NormalCoefficient& normal, const gp_Vec& axis)
{
    const double length = normal.vector.Magnitude();
    return std::isfinite(length) && length > normal.uncertainty
        && axis.Dot(normal.vector) / length - 2 * normal.uncertainty / (length - normal.uncertainty) > kDirectionCosine;
}

std::optional<gp_Vec> FitDirection(const std::vector<NormalCoefficient>& coefficients)
{
    if (coefficients.empty()) return {};
    std::vector<gp_Vec> normals;
    normals.reserve(coefficients.size());
    gp_Vec center(0, 0, 0);
    for (const auto& coefficient : coefficients) {
        const double length = coefficient.vector.Magnitude();
        if (!std::isfinite(length) || !(length > coefficient.uncertainty)) return {};
        normals.push_back(coefficient.vector / length);
        center += normals.back();
    }
    center /= static_cast<double>(normals.size());
    // Find a near-minimum-length point of the convex hull of the unit
    // normals. Its direction gives a candidate common sweep direction.
    // The final dot test, not convergence of the fit, certifies the cone.
    for (int iteration = 0; iteration < 512; ++iteration) {
        const auto it = std::min_element(normals.begin(), normals.end(), [&](const auto& a, const auto& b) {
            return center.Dot(a) < center.Dot(b);
        });
        const auto toward = *it - center;
        const double descent = -center.Dot(toward);
        if (descent <= 1e-12) break;
        center += toward * std::clamp(descent / toward.SquareMagnitude(), 0.0, 1.0);
    }
    if (center.SquareMagnitude() <= Precision::SquareConfusion()) return {};
    const auto axis = center.Normalized();
    for (const auto& coefficient : coefficients)
        if (!InsideDirectionCone(coefficient, axis)) return {};
    return axis;
}

NormalCoefficient BisectCoefficient(const NormalCoefficient& a, const NormalCoefficient& b)
{
    const auto error = std::numeric_limits<double>::epsilon() * (a.vector.Magnitude() + b.vector.Magnitude());
    return {(a.vector + b.vector) * .5, std::midpoint(a.uncertainty, b.uncertainty) + error};
}

struct NormalPatch {
    int uCount, vCount;
    std::vector<NormalCoefficient> coefficients;

    std::array<NormalPatch,2> Split(bool alongU) const
    {
        auto left = *this, right = *this;
        const int lineCount = alongU ? vCount : uCount;
        const int degree = (alongU ? uCount : vCount) - 1;
        std::vector<NormalCoefficient> row(degree + 1);
        for (int line = 0; line < lineCount; ++line) {
            const auto index = [&](int offset) { return alongU ? offset * vCount + line : line * vCount + offset; };
            for (int i = 0; i <= degree; ++i) row[i] = coefficients[index(i)];
            left.coefficients[index(0)] = row.front();
            right.coefficients[index(degree)] = row.back();
            // Subdivide the normal polynomial, rather than differentiating a
            // tiny copy of the surface and subtracting nearly equal positions.
            for (int step = 1; step <= degree; ++step) {
                for (int i = 0; i <= degree - step; ++i) row[i] = BisectCoefficient(row[i],row[i+1]);
                left.coefficients[index(step)] = row[0];
                right.coefficients[index(degree-step)] = row[degree-step];
            }
        }
        return {std::move(left),std::move(right)};
    }
};

struct TrimmedDirectionCheck {
    const TopoDS_Face& face;
    const gp_Vec axis;
    const double tolerance;
    TopoDS_Compound boundary;
    std::vector<Bnd_Box2d> parameterEdges;
    int visited = 0;

    bool PrepareBoundary()
    {
        BRep_Builder builder;
        builder.MakeCompound(boundary);
        for (TopExp_Explorer item(face,TopAbs_EDGE); item.More(); item.Next()) {
            builder.Add(boundary,item.Current());
            double first,last;
            const auto curve = BRep_Tool::CurveOnSurface(TopoDS::Edge(item.Current()),face,first,last);
            if (curve.IsNull() || !std::isfinite(first) || !std::isfinite(last) || !(last > first)) return false;
            // Use local curve bounds so a long diagonal trim does not obscure
            // off-face regions over the whole parameter rectangle.
            constexpr int divisions = 32;
            for (int i = 0; i < divisions; ++i) {
                Bnd_Box2d box;
                BndLib_Add2dCurve::AddOptimal(curve,std::lerp(first,last,i / double(divisions)),
                    std::lerp(first,last,(i+1) / double(divisions)),Precision::PConfusion(),box);
                if (box.IsVoid()) return false;
                parameterEdges.push_back(box);
            }
        }
        return !parameterEdges.empty();
    }

    bool OutsideTrim(const ParameterBounds& cell) const
    {
        Bnd_Box2d box;
        box.Update(cell.u0,cell.v0,cell.u1,cell.v1);
        const auto intersects = [&](const auto& edge) { return !box.IsOut(edge); };
        if (std::any_of(parameterEdges.begin(),parameterEdges.end(),intersects)) return false;
        const gp_Pnt2d middle(std::midpoint(cell.u0,cell.u1),std::midpoint(cell.v0,cell.v1));
        return BRepClass_FaceClassifier(face,middle,Precision::PConfusion()).State() == TopAbs_OUT;
    }

    bool WithinTrimTolerance(const Geom_BezierSurface& patch) const
    {
        const auto center = patch.Value(.5,.5);
        double radius = 0;
        for (const auto& pole : patch.Poles()) radius = std::max(radius,center.Distance(pole));
        if (!(radius < tolerance)) return false;
        // The polynomial patch is inside the ball containing its poles. A
        // real point on the trim then bounds the distance of the whole ball.
        const BRepExtrema_DistShapeShape distance(BRepBuilderAPI_MakeVertex(center).Vertex(),boundary);
        return distance.IsDone() && distance.NbSolution() > 0
            && center.Distance(distance.PointOnShape2(1)) + radius <= tolerance;
    }

    bool Check(const Handle(Geom_BezierSurface)& patch, const NormalPatch& normals,
        const ParameterBounds& cell, int depth)
    {
        if (++visited > 2048) return false;
        if (OutsideTrim(cell) || std::all_of(normals.coefficients.begin(),normals.coefficients.end(),
            [&](const auto& coefficient) { return InsideDirectionCone(coefficient,axis); })) return true;
        // The normal at a stationary trim can be ill-conditioned. Preserve
        // the exact trim, and require a cone everywhere beyond its positional
        // tolerance. The completed solid still receives all native checks.
        if (depth > 9 && WithinTrimTolerance(*patch)) return true;
        if (depth == 25) return false;

        const std::array u{cell.u0,std::midpoint(cell.u0,cell.u1),cell.u1};
        const std::array v{cell.v0,std::midpoint(cell.v0,cell.v1),cell.v1};
        const auto uHalves = normals.Split(true);
        for (int i = 0; i < 2; ++i) {
            const auto quarters = uHalves[i].Split(false);
            for (int j = 0; j < 2; ++j) {
                auto piece = Handle(Geom_BezierSurface)::DownCast(patch->Copy());
                piece->Segment(i*.5,(i+1)*.5,j*.5,(j+1)*.5);
                if (!Check(piece,quarters[j],{u[i],u[i+1],v[j],v[j+1]},depth+1)) return false;
            }
        }
        return true;
    }
};

std::optional<gp_Vec> DirectionOf(const TopoDS_Face& face, const BRepAdaptor_Surface& surface,
    const ParameterBounds& bounds, double tolerance)
{
    if (surface.GetType() != GeomAbs_BSplineSurface) return {};
    const auto spline = surface.BSpline();
    if (spline->IsURational() || spline->IsVRational() || spline->IsUPeriodic() || spline->IsVPeriodic())
        return {};
    GeomConvert_BSplineSurfaceToBezierSurface patches(spline, bounds.u0, bounds.u1, bounds.v0,
        bounds.v1, Precision::PConfusion());
    const int uCount = patches.NbUPatches();
    const int vCount = patches.NbVPatches();
    if (uCount <= 0 || vCount <= 0 || uCount > 512 / vCount) return {};
    std::vector<NormalPatch> normals;
    std::vector<NormalCoefficient> all;
    for (int u = 1; u <= uCount; ++u) for (int v = 1; v <= vCount; ++v) {
        const auto patch = patches.Patch(u,v);
        auto coefficients = NormalCoefficients(*patch);
        all.insert(all.end(),coefficients.begin(),coefficients.end());
        normals.push_back({2*patch->UDegree(),2*patch->VDegree(),std::move(coefficients)});
    }
    if (const auto direction = FitDirection(all)) return direction;

    gp_Pnt point;
    gp_Vec du,dv;
    surface.D1(std::midpoint(bounds.u0,bounds.u1),std::midpoint(bounds.v0,bounds.v1),point,du,dv);
    const auto direction = du.Crossed(dv);
    if (!(direction.SquareMagnitude() > Precision::SquareConfusion())) return {};
    TrimmedDirectionCheck check{face,direction.Normalized(),tolerance};
    if (!check.PrepareBoundary()) return {};
    TColStd_Array1OfReal uKnots(1,uCount+1), vKnots(1,vCount+1);
    patches.UKnots(uKnots);
    patches.VKnots(vKnots);
    for (int u = 1; u <= uCount; ++u) for (int v = 1; v <= vCount; ++v) {
        const ParameterBounds cell{uKnots(u),uKnots(u+1),vKnots(v),vKnots(v+1)};
        if (!check.Check(patches.Patch(u,v),normals[(u-1)*vCount+v-1],cell,0)) return {};
    }
    return check.axis;
}

bool MeasureCorrection(const TopoDS_Face& face, const BRepAdaptor_Surface& surface,
    const ParameterBounds& bounds, const gp_Vec& axis, double thickness, ThickenedSolid& result)
{
    int samples = 0;
    double squaredError = 0;
    result.normalThicknessMinMm = std::numeric_limits<double>::infinity();
    for (const int grid : {13, 29, 61}) {
        for (int i = 0; i < grid; ++i) for (int j = 0; j < grid; ++j) {
            const gp_Pnt2d uv(std::lerp(bounds.u0, bounds.u1, (i + .5) / grid),
                std::lerp(bounds.v0, bounds.v1, (j + .5) / grid));
            if (BRepClass_FaceClassifier(face, uv, Precision::PConfusion()).State() != TopAbs_IN) continue;
            gp_Pnt p;
            gp_Vec du, dv;
            surface.D1(uv.X(), uv.Y(), p, du, dv);
            const auto normal = du.Crossed(dv).Normalized();
            const auto depth = thickness * axis.Dot(normal);
            const auto error = thickness * (axis - normal).Magnitude();
            result.normalThicknessMinMm = std::min(result.normalThicknessMinMm, depth);
            result.normalThicknessMaxMm = std::max(result.normalThicknessMaxMm, depth);
            result.maxOffsetDeviationMm = std::max(result.maxOffsetDeviationMm, error);
            squaredError += error * error;
            ++samples;
        }
        if (samples > 0) break;
    }
    if (samples == 0) return false;
    result.rmsOffsetDeviationMm = std::sqrt(squaredError / samples);
    return result.normalThicknessMinMm > 0 && result.maxOffsetDeviationMm <= thickness * kCorrectedOffsetErrorFraction;
}
} // namespace

std::optional<ThickenedSolid> DirectionalCorrectedThicken(modeling::KernelShapeHandle source,
    double thickness, fabrication::ThicknessPlacement placement, const geometry::GeometryTolerance& tolerance,
    std::optional<geometry::Vector3>* correctionSweep)
{
    if (placement == fabrication::ThicknessPlacement::Centered || thickness <= tolerance.modelLinearMm) return {};
    try {
        TopoDS_Shape input;
        if (!LookupShape(source, input)) return {};
        TopExp_Explorer faces(input, TopAbs_FACE);
        if (!faces.More()) return {};
        const auto face = TopoDS::Face(faces.Current());
        faces.Next();
        if (faces.More()) return {};
        ParameterBounds bounds;
        BRepTools::UVBounds(face, bounds.u0, bounds.u1, bounds.v0, bounds.v1);
        if (!std::isfinite(bounds.u0 + bounds.u1 + bounds.v0 + bounds.v1) ||
            !(bounds.u1 > bounds.u0 && bounds.v1 > bounds.v0)) return {};
        const BRepAdaptor_Surface surface(face);
        const auto axis = DirectionOf(face,surface,bounds,tolerance.modelLinearMm);
        if (!axis) return {};
        ThickenedSolid result;
        result.corrected = true;
        result.thicknessMm = thickness;
        if (!MeasureCorrection(face, surface, bounds, *axis, thickness, result)) return {};

        const bool reverse = (face.Orientation() == TopAbs_REVERSED)
            != (placement == fabrication::ThicknessPlacement::Inside);
        const auto displacement = *axis * (reverse ? -thickness : thickness);
        BRepPrimAPI_MakePrism sweep(face, displacement, true, true);
        if (!sweep.IsDone() || sweep.Shape().ShapeType() != TopAbs_SOLID) return {};
        auto solid = TopoDS::Solid(sweep.Shape());
        if (!BRepLib::OrientClosedSolid(solid) ||
            !ThickeningContainsSourceBounds(face, solid, tolerance.modelLinearMm)) return {};
        ShapeGuard stored{StoreShape(solid)};
        const auto check = CheckSolidForExport(stored.handle, tolerance.modelLinearMm);
        if (!check.HasValue() || !check.Value().Ok()) return {};
        result.volumeMm3 = check.Value().volumeMm3;
        const auto edges = OutputEdges(stored.handle, tolerance.modelLinearMm);
        if (edges.HasValue()) result.edges = edges.Value();
        result.handle = stored.handle;
        stored.handle = {};
        if (correctionSweep)
            *correctionSweep = geometry::Vector3{displacement.X(),displacement.Y(),displacement.Z()};
        return result;
    } catch (const Standard_Failure&) {
        return {};
    }
}
}
#endif
