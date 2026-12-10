#include "kachakacha/kernel/OcctStlPlanarTips.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctMeshPlanarFaces.h"
#include "kachakacha/kernel/OcctTessellate.h"

#include <BRepAdaptor_Surface.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRep_Tool.hxx>
#include <Poly_Triangulation.hxx>
#include <Precision.hxx>
#include <Standard_Failure.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <gp_Pln.hxx>
#include <gp_Pnt2d.hxx>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace kachakacha::v2::kernel::detail {
namespace {

using geometry::Vector3;
using modeling::MeshTriangle;
using StlVertex = std::array<float, 3>;
using StlEdge = std::array<StlVertex, 2>;
using Insertions = std::array<std::optional<Vector3>, 3>;

struct EdgeUse {
    std::size_t triangle;
    std::size_t side;
    std::size_t face;
    bool forward;
};

StlVertex Rounded(const Vector3& point)
{
    return {static_cast<float>(point.x), static_cast<float>(point.y), static_cast<float>(point.z)};
}

std::map<StlEdge, std::vector<EdgeUse>> FindSharedMeshEdges(const modeling::ShapeMesh& mesh,
    const std::vector<std::size_t>& internalFaces)
{
    // Use the same coordinates as the STL writer. An interior diagonal has
    // opposite uses on a single face, independent of the face orientation.
    std::map<StlEdge, std::vector<EdgeUse>> edges;
    for (std::size_t index = 0; index < mesh.triangles.size(); ++index) {
        const auto& triangle = mesh.triangles[index];
        if (std::binary_search(internalFaces.begin(), internalFaces.end(), triangle.faceIndex)) continue;
        const auto& points = triangle.points;
        if (std::any_of(points.begin(), points.end(), [](const auto& point) { return !point.IsFinite(); })) return {};
        for (std::size_t side = 0; side < 3; ++side) {
            const auto a = Rounded(points[side]);
            const auto b = Rounded(points[(side + 1) % 3]);
            if (a == b) continue;
            edges[{std::min(a, b), std::max(a, b)}].push_back({index, side, triangle.faceIndex, a < b});
        }
    }
    return edges;
}

std::optional<gp_Pnt2d> MeshUv(const TopoDS_Face& face, const Vector3& point)
{
    TopLoc_Location location;
    const auto triangles = BRep_Tool::Triangulation(face, location);
    if (triangles.IsNull() || !triangles->HasUVNodes()) return {};
    const auto key = Rounded(point);
    std::optional<gp_Pnt2d> result;
    for (int index = 1; index <= triangles->NbNodes(); ++index) {
        const auto node = triangles->Node(index).Transformed(location.Transformation());
        if (Rounded({node.X(), node.Y(), node.Z()}) != key) continue;
        const auto uv = triangles->UVNode(index);
        if (result && result->Distance(uv) > Precision::PConfusion()) return {};
        result = uv;
    }
    return result;
}

std::optional<Vector3> CurvedMidpoint(const TopoDS_Face& curved, const std::array<gp_Pln, 2>& planes,
    const Vector3& first, const Vector3& last, double deflection)
{
    const auto from = MeshUv(curved, first);
    const auto to = MeshUv(curved, last);
    if (!from || !to) return {};
    const auto support = BRep_Tool::Surface(curved);
    std::array<double, 2> sides{};
    std::optional<Vector3> candidate;
    for (const double fraction : {.25, .5, .75}) {
        const gp_Pnt2d uv(std::lerp(from->X(), to->X(), fraction), std::lerp(from->Y(), to->Y(), fraction));
        if (BRepClass_FaceClassifier(curved, uv, Precision::PConfusion()).State() != TopAbs_IN) return {};
        const auto point = support->Value(uv.X(), uv.Y());
        const Vector3 onCurve{point.X(), point.Y(), point.Z()};
        if (Distance(onCurve, first * (1. - fraction) + last * fraction) > deflection) return {};
        for (std::size_t index = 0; index < planes.size(); ++index) {
            const auto& plane = planes[index];
            const auto height = gp_Vec(plane.Location(), point).Dot(gp_Vec(plane.Axis().Direction()));
            if (std::abs(height) <= Precision::Confusion() || height * sides[index] < 0.) return {};
            sides[index] = height;
        }
        if (fraction == .5) candidate = onCurve;
    }
    return candidate;
}

bool HasOppositeUses(const std::vector<EdgeUse>& uses)
{
    return uses.size() == 2 && uses[0].forward != uses[1].forward;
}

bool AssignCurvedMidpoint(const std::vector<EdgeUse>& uses, const std::vector<TopoDS_Face>& faces,
    const modeling::ShapeMesh& mesh, double deflection, std::vector<Insertions>& insertions)
{
    if (uses.size() != 4) return false;
    std::vector<EdgeUse> curved, planar;
    for (const auto& use : uses) {
        if (use.face >= faces.size()) return false;
        const auto type = BRepAdaptor_Surface(faces[use.face]).GetType();
        if (type == GeomAbs_Plane) planar.push_back(use);
        if (type == GeomAbs_BSplineSurface || type == GeomAbs_SurfaceOfExtrusion) curved.push_back(use);
    }
    // Two planar uses can be a same-face diagonal or a seam between adjoining
    // faces. Only the interior edge of the curved face is subdivided.
    if (!HasOppositeUses(planar) || !HasOppositeUses(curved) || curved[0].face != curved[1].face) return false;
    const auto& edge = curved.front();
    const auto& triangle = mesh.triangles[edge.triangle];
    const std::array planes{BRepAdaptor_Surface(faces[planar[0].face]).Plane(),
                            BRepAdaptor_Surface(faces[planar[1].face]).Plane()};
    const auto midpoint = CurvedMidpoint(faces[edge.face], planes,
        triangle.points[edge.side], triangle.points[(edge.side + 1) % 3], deflection);
    if (!midpoint) return false;
    for (const auto& use : curved) insertions[use.triangle][use.side] = *midpoint;
    return true;
}

bool InsertMidpoint(std::vector<MeshTriangle>& patch, const Vector3& a, const Vector3& b, const Vector3& midpoint)
{
    for (auto& triangle : patch) {
        for (std::size_t i = 0; i < 3; ++i) {
            if (triangle.points[i] != a || triangle.points[(i + 1) % 3] != b) continue;
            const auto c = triangle.points[(i + 2) % 3];
            const auto normal = Cross(b - a, c - a);
            if (Dot(Cross(midpoint - a, c - a), normal) <= 0. || Dot(Cross(b - midpoint, c - midpoint), normal) <= 0.)
                return false;
            auto remainder = triangle;
            triangle.points = {a, midpoint, c};
            remainder.points = {midpoint, b, c};
            patch.push_back(std::move(remainder));
            return true;
        }
    }
    return false;
}

bool Subdivide(const MeshTriangle& triangle, const Insertions& insertions, std::vector<MeshTriangle>& result)
{
    if (std::none_of(insertions.begin(), insertions.end(), [](const auto& point) { return point.has_value(); })) {
        result.push_back(triangle);
        return true;
    }
    std::vector<MeshTriangle> patch{triangle};
    patch.reserve(4);
    for (std::size_t side = 0; side < 3; ++side) {
        if (insertions[side] && !InsertMidpoint(patch, triangle.points[side], triangle.points[(side + 1) % 3], *insertions[side]))
            return false;
    }
    result.insert(result.end(), patch.begin(), patch.end());
    return true;
}

} // namespace

modeling::ShapeMesh RepairStlCurvedDiagonals(const TopoDS_Shape& shape, const modeling::ShapeMesh& mesh,
    double deflection, const std::vector<std::size_t>& internalFaces)
try {
    const auto edges = FindSharedMeshEdges(mesh, internalFaces);
    if (std::none_of(edges.begin(), edges.end(), [](const auto& entry) { return entry.second.size() == 4; })) return {};
    const double chosen = deflection > 0. ? deflection : DeflectionForSize(Distance(mesh.minimum, mesh.maximum));
    const auto tessellated = TessellatedCopy(shape, chosen);
    std::vector<TopoDS_Face> faces;
    for (TopExp_Explorer it(tessellated, TopAbs_FACE); it.More(); it.Next()) faces.push_back(TopoDS::Face(it.Current()));

    std::vector<Insertions> insertions(mesh.triangles.size());
    bool changed = false;
    for (const auto& [edge, uses] : edges) changed |= AssignCurvedMidpoint(uses, faces, mesh, chosen, insertions);
    if (!changed) return {};

    modeling::ShapeMesh result;
    result.triangles.reserve(mesh.triangles.size());
    for (std::size_t index = 0; index < mesh.triangles.size(); ++index) {
        if (!Subdivide(mesh.triangles[index], insertions[index], result.triangles)) return {};
    }
    return result;
} catch (const Standard_Failure&) {
    return {};
}

} // namespace kachakacha::v2::kernel::detail
#endif
