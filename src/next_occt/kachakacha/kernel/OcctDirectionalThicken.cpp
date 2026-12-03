#include "kachakacha/kernel/OcctCorrectedThicken.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctSolidExport.h"
#include "kachakacha/kernel/OcctThickenSource.h"

#include <BRepAdaptor_Surface.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepLib.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepTools.hxx>
#include <Geom_BezierSurface.hxx>
#include <Geom_BSplineSurface.hxx>
#include <GeomConvert_BSplineSurfaceToBezierSurface.hxx>
#include <Precision.hxx>
#include <Standard_Failure.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Solid.hxx>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace kachakacha::v2::kernel::detail {
namespace {
struct ParameterBounds {
    double u0, u1, v0, v1;
};

struct NormalCoefficient {
    gp_Vec direction;
    double unitError;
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

bool AppendNormalCoefficients(const Geom_BezierSurface& patch, std::vector<NormalCoefficient>& normals)
{
    const int m = patch.UDegree();
    const int n = patch.VDegree();
    const auto& poles = patch.Poles();
    const auto uWeights = ProductWeights(m - 1, m);
    const auto vWeights = ProductWeights(n, n - 1);
    std::vector<gp_Vec> crossCoefficients(4 * m * n, gp_Vec(0, 0, 0));
    double squaredDerivativeScale = 0;
    // Multiply the two derivative polynomials in the Bernstein basis.
    // Their cross product at each parameter is a convex combination of
    // the resulting vectors, so a cone containing these vectors covers
    // the whole patch, including regions between sample points.
    for (int i = 0; i < m; ++i) for (int j = 0; j <= n; ++j) {
        const gp_Vec du(poles(i + 1, j + 1), poles(i + 2, j + 1));
        for (int k = 0; k <= m; ++k) for (int l = 0; l < n; ++l) {
            const gp_Vec dv(poles(k + 1, l + 1), poles(k + 1, l + 2));
            squaredDerivativeScale = std::max(squaredDerivativeScale, du.SquareMagnitude() * dv.SquareMagnitude());
            const double uWeight = uWeights[i * (m + 1) + k];
            const double vWeight = vWeights[j * n + l];
            crossCoefficients[(i + k) * 2 * n + j + l] += du.Crossed(dv) * (uWeight * vWeight);
        }
    }
    const double roundoff = std::sqrt(squaredDerivativeScale) * std::numeric_limits<double>::epsilon() * 256 * (m + 1) * (n + 1);
    for (const auto& coefficient : crossCoefficients) {
        const double magnitude = coefficient.Magnitude();
        if (!(magnitude > roundoff) || !std::isfinite(magnitude)) return false;
        normals.push_back({coefficient / magnitude, 2 * roundoff / (magnitude - roundoff)});
    }
    return true;
}

std::optional<gp_Vec> FitDirection(const std::vector<NormalCoefficient>& normals)
{
    if (normals.empty()) return {};
    gp_Vec center(0, 0, 0);
    for (const auto& normal : normals) center += normal.direction;
    center /= static_cast<double>(normals.size());
    // Find a near-minimum-length point of the convex hull of the unit
    // normals. Its direction gives a candidate common sweep direction.
    // The final dot test, not convergence of the fit, certifies the cone.
    for (int iteration = 0; iteration < 512; ++iteration) {
        const auto it = std::min_element(normals.begin(), normals.end(), [&](const auto& a, const auto& b) {
            return center.Dot(a.direction) < center.Dot(b.direction);
        });
        const auto toward = it->direction - center;
        const double descent = -center.Dot(toward);
        if (descent <= 1e-12) break;
        center += toward * std::clamp(descent / toward.SquareMagnitude(), 0.0, 1.0);
    }
    if (center.SquareMagnitude() <= Precision::SquareConfusion()) return {};
    const auto axis = center.Normalized();
    // A translation of length t differs from the ideal normal displacement
    // by t*sqrt(2-2*cos(angle)). Use the same error limit as the other
    // correction, everywhere on the bounded support.
    constexpr auto limit = 1 - kCorrectedOffsetErrorFraction * kCorrectedOffsetErrorFraction / 2;
    for (const auto& normal : normals)
        if (!(axis.Dot(normal.direction) - normal.unitError > limit)) return {};
    return axis;
}

std::optional<gp_Vec> DirectionOf(const BRepAdaptor_Surface& surface, const ParameterBounds& bounds)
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
    std::vector<NormalCoefficient> normals;
    for (int u = 1; u <= uCount; ++u)
        for (int v = 1; v <= vCount; ++v)
            if (!AppendNormalCoefficients(*patches.Patch(u, v), normals)) return {};
    return FitDirection(normals);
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
    double thickness, fabrication::ThicknessPlacement placement, const geometry::GeometryTolerance& tolerance)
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
        const auto axis = DirectionOf(surface, bounds);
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
        return result;
    } catch (const Standard_Failure&) {
        return {};
    }
}
}
#endif
