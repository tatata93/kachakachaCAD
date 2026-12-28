#include "kachakacha/kernel/OcctStlPlanarTips.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctMeshPlanarFaces.h"
#include "kachakacha/kernel/OcctTessellate.h"

#include <BRepAdaptor_Surface.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepClass_FaceExplorer.hxx>
#include <BRep_Tool.hxx>
#include <ElSLib.hxx>
#include <Poly_Triangulation.hxx>
#include <Precision.hxx>
#include <Standard_Failure.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <gp_Pln.hxx>
#include <gp_Pnt2d.hxx>
#include <gp_Torus.hxx>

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

Vector3 StlPosition(const Vector3& point)
{
    const auto p = Rounded(point);
    return {p[0], p[1], p[2]};
}

struct Ring {
    Vector3 center, axis;
    double major, minor;

    explicit Ring(const gp_Torus& surface)
    {
        const auto origin = surface.Location();
        const auto direction = surface.Axis().Direction();
        center = {origin.X(), origin.Y(), origin.Z()};
        axis = {direction.X(), direction.Y(), direction.Z()};
        major = surface.MajorRadius();
        minor = surface.MinorRadius();
    }

    double Error(Vector3 point) const
    {
        const auto relative = point - center;
        const auto axial = Dot(axis, relative);
        const auto radial = (relative - axis * axial).Length() - major;
        return std::abs(std::sqrt(axial * axial + radial * radial) - minor);
    }

    Vector3 Project(Vector3 point) const
    {
        const auto d = point - center;
        const auto foot = center + Normalized(d - axis * Dot(axis, d)) * major;
        return foot + Normalized(point - foot) * minor;
    }
};

bool FitsSplit(const Ring& ring, Vector3 a, Vector3 b, Vector3 c, Vector3 p, double deflection)
{
    const auto normal = Cross(b - a, c - a);
    return Dot(Cross(p - a, c - a), normal) > 0. && Dot(Cross(b - p, c - p), normal) > 0.
        && ring.Error((c + p) * .5) <= deflection
        && ring.Error((a + c + p) * (1. / 3.)) <= deflection
        && ring.Error((b + c + p) * (1. / 3.)) <= deflection;
}

void RefineRing(const TopoDS_Face& face, const gp_Torus& torus, const modeling::ShapeMesh& mesh,
    std::size_t begin, std::size_t end, double deflection, std::map<std::size_t, Insertions>& insertions)
{
    const Ring ring(torus);
    if (!(ring.major > ring.minor && ring.minor > deflection)) return;
    // Measure after the binary writer's float conversion. Only a shared
    // diagonal may be changed; in particular, do not move either end ring.
    std::map<StlEdge, std::vector<EdgeUse>> candidates;
    for (auto index = begin; index < end; ++index) {
        const auto& t = mesh.triangles[index];
        std::array<Vector3, 3> p;
        for (std::size_t k = 0; k < 3; ++k) p[k] = StlPosition(t.points[k]);
        for (std::size_t side = 0; side < 3; ++side) {
            const auto j = (side + 1) % 3;
            if (ring.Error((p[side] + p[j]) * .5) <= deflection) continue;
            const auto a = Rounded(p[side]), b = Rounded(p[j]);
            candidates[{std::min(a, b), std::max(a, b)}].push_back({index, side, t.faceIndex, a < b});
        }
    }
    if (candidates.empty()) return;
    BRepClass_FaceExplorer boundary(face);
    boundary.SetUseBndBox(false);
    const BRepAdaptor_Surface surface(face);
    for (const auto& [edge, uses] : candidates) {
        if (!HasOppositeUses(uses)) continue;
        const auto& u = uses[0];
        const auto& v = uses[1];
        if (u.triangle == v.triangle || insertions.contains(u.triangle) || insertions.contains(v.triangle)) continue;
        const auto& first = mesh.triangles[u.triangle].points;
        const auto& second = mesh.triangles[v.triangle].points;
        if (first[u.side] != second[(v.side + 1) % 3] || first[(u.side + 1) % 3] != second[v.side]) continue;
        const auto a = StlPosition(first[u.side]), b = StlPosition(first[(u.side + 1) % 3]);
        if (ring.Error(a) > deflection || ring.Error(b) > deflection) continue;
        const auto onRing = ring.Project((a + b) * .5);
        const auto p = StlPosition(onRing);
        if (ring.Error(p) > deflection || ring.Error((p + a) * .5) > deflection
            || ring.Error((p + b) * .5) > deflection
            || !FitsSplit(ring, a, b, StlPosition(first[(u.side + 2) % 3]), p, deflection)
            || !FitsSplit(ring, b, a, StlPosition(second[(v.side + 2) % 3]), p, deflection)) continue;
        double s, t;
        ElSLib::Parameters(torus, gp_Pnt(onRing.x, onRing.y, onRing.z), s, t);
        constexpr double turn = 2. * geometry::kPi;
        s += turn * std::round(((surface.FirstUParameter() + surface.LastUParameter()) * .5 - s) / turn);
        t += turn * std::round(((surface.FirstVParameter() + surface.LastVParameter()) * .5 - t) / turn);
        if (BRepClass_FaceClassifier(boundary, gp_Pnt2d(s, t), Precision::PConfusion()).State() != TopAbs_IN) continue;
        insertions[u.triangle][u.side] = insertions[v.triangle][v.side] = p;
    }
}

} // namespace

modeling::ShapeMesh RefineStlTorusChords(const TopoDS_Shape& shape, const modeling::ShapeMesh& mesh,
    double deflection, const std::vector<std::size_t>& internalFaces)
try {
    if (!(deflection > 0.)) return {};
    std::map<std::size_t, Insertions> insertions;
    std::size_t index = 0;
    for (TopExp_Explorer it(shape, TopAbs_FACE); it.More(); it.Next(), ++index) {
        if (std::binary_search(internalFaces.begin(), internalFaces.end(), index)) continue;
        const auto face = TopoDS::Face(it.Current());
        const BRepAdaptor_Surface surface(face, false);
        if (surface.GetType() != GeomAbs_Torus) continue;
        // CollectTriangles emits consecutive triangles per face.
        const auto start = std::lower_bound(mesh.triangles.begin(), mesh.triangles.end(), index,
            [](const auto& triangle, auto id) { return triangle.faceIndex < id; });
        const auto finish = std::find_if(start, mesh.triangles.end(),
            [index](const auto& triangle) { return triangle.faceIndex != index; });
        RefineRing(face, surface.Torus(), mesh, start - mesh.triangles.begin(),
            finish - mesh.triangles.begin(), deflection, insertions);
    }
    if (insertions.empty()) return {};
    modeling::ShapeMesh result;
    result.triangles.reserve(mesh.triangles.size() + insertions.size());
    auto next = insertions.begin();
    for (std::size_t i = 0; i < mesh.triangles.size(); ++i) {
        if (next == insertions.end() || next->first != i) result.triangles.push_back(mesh.triangles[i]);
        else if (!Subdivide(mesh.triangles[i], (next++)->second, result.triangles)) return {};
    }
    return result;
} catch (const Standard_Failure&) {
    return {};
}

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
