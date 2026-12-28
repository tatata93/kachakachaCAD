#include "kachakacha/kernel/OcctStlPlanarTips.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/geometry/CurveSampling.h"
#include "kachakacha/kernel/OcctMeshPlanarFaces.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepMesh_Context.hxx>
#include <BRepMesh_EdgeDiscret.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BRepMesh_Triangulator.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <IMeshData_Edge.hxx>
#include <IMeshData_Face.hxx>
#include <IMeshData_Model.hxx>
#include <NCollection_IndexedDataMap.hxx>
#include <NCollection_IndexedMap.hxx>
#include <NCollection_List.hxx>
#include <Poly_PolygonOnTriangulation.hxx>
#include <Poly_Triangulation.hxx>
#include <Precision.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Wire.hxx>
#include <gp_Pnt.hxx>
#include <gp_Vec.hxx>
#include <gp_XYZ.hxx>
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace kachakacha::v2::kernel::detail {
namespace {
using StlPoint = std::array<float, 3>;
using ShapeSet = NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher>;
using EdgeFaces = NCollection_IndexedDataMap<TopoDS_Shape, NCollection_List<TopoDS_Shape>, TopTools_ShapeMapHasher>;

StlPoint Rounded(const gp_Pnt& point)
{
    return {static_cast<float>(point.X()), static_cast<float>(point.Y()), static_cast<float>(point.Z())};
}

struct TipCurve {
    BRepAdaptor_Curve curve;
    double tip;
    double end;
    gp_Vec tangent;
};

std::optional<TipCurve> FromTip(const TopoDS_Edge& edge)
{
    if (BRep_Tool::Degenerated(edge) || !BRep_Tool::SameParameter(edge)) return {};
    BRepAdaptor_Curve curve(edge);
    auto tip = curve.FirstParameter(), end = curve.LastParameter();
    if (edge.Orientation() == TopAbs_REVERSED) std::swap(tip, end);
    gp_Pnt position;
    gp_Vec tangent;
    curve.D1(tip, position, tangent);
    if (tangent.SquareMagnitude() <= Precision::SquareConfusion()) return {};
    if (tip > end) tangent.Reverse();
    return TipCurve{curve, tip, end, tangent.Normalized()};
}

bool IsSimplePlane(const TopoDS_Face& face)
{
    if (BRepAdaptor_Surface(face).GetType() != GeomAbs_Plane) return false;
    TopExp_Explorer wire(face, TopAbs_WIRE);
    if (!wire.More()) return false;
    wire.Next();
    return !wire.More();
}

// The cap mesher can omit one endpoint of a short segment while the
// neighbouring prism sides keep both. The threshold only identifies
// candidates for re-triangulation. It never joins or moves any vertex.
bool ShortPolygon(const std::vector<TopoDS_Edge>& edges, double deflection)
{
    bool shortEdge = false;
    for (const auto& edge : edges) {
        if (BRep_Tool::Degenerated(edge) || BRepAdaptor_Curve(edge).GetType() != GeomAbs_Line)
            return false;
        const auto a = TopExp::FirstVertex(edge), b = TopExp::LastVertex(edge);
        if (a.IsNull() || b.IsNull()) return false;
        if (BRep_Tool::Pnt(a).Distance(BRep_Tool::Pnt(b)) < deflection) shortEdge = true;
    }
    return shortEdge;
}

class AlignedTipContext : public BRepMesh_Context {
public:
    explicit AlignedTipContext(double deflection) : deflection_(deflection) {}

    bool DiscretizeEdges() override
    {
        if (!BRepMesh_Context::DiscretizeEdges()) return false;
        const auto& model = GetModel();
        ShapeSet edgeIds;
        for (int i = 0; i < model->EdgesNb(); ++i) edgeIds.Add(model->GetEdge(i)->GetEdge());
        for (int index = 0; index < model->FacesNb(); ++index) {
            const auto& face = model->GetFace(index)->GetFace();
            if (IsSimplePlane(face)) AlignFace(face, edgeIds);
        }
        return !alignedFaces_.IsEmpty();
    }

    const ShapeSet& AlignedFaces() const { return alignedFaces_; }

    bool NeedsCap(const TopoDS_Face& face) const
    {
        if (!polygonSizes_.Contains(face)) return true;
        TopLoc_Location location;
        const auto mesh = BRep_Tool::Triangulation(face, location);
        return mesh.IsNull() || mesh->NbNodes() < polygonSizes_.FindFromKey(face);
    }

private:
    void AlignFace(const TopoDS_Face& face, const ShapeSet& edgeIds)
    {
        const auto wire = TopoDS::Wire(TopExp_Explorer(face, TopAbs_WIRE).Current());
        std::vector<TopoDS_Edge> edges;
        for (BRepTools_WireExplorer edge(wire, face); edge.More(); edge.Next())
            edges.push_back(edge.Current());

        if (ShortPolygon(edges, deflection_)) {
            alignedFaces_.Add(face);
            polygonSizes_.Add(face, static_cast<int>(edges.size()));
            return;
        }

        for (std::size_t i = 0; i < edges.size(); ++i) {
            const auto first = TopoDS::Edge(edges[i].Reversed());
            const auto& second = edges[(i + 1) % edges.size()];
            const auto corner = TopExp::FirstVertex(first, true);
            if (first.IsSame(second) || corner.IsNull() || !corner.IsSame(TopExp::FirstVertex(second, true)))
                continue;
            const auto a = FromTip(first), b = FromTip(second);
            if (!a || !b || a->tangent.Dot(b->tangent) < 1.0 - 1e-6) continue;
            const int aId = edgeIds.FindIndex(first), bId = edgeIds.FindIndex(second);
            if (aId <= 0 || bId <= 0) continue;
            const auto& disA = GetModel()->GetEdge(aId - 1);
            const auto& disB = GetModel()->GetEdge(bId - 1);
            if (Align(*a, *b, disA, disB, BRep_Tool::Pnt(corner))) alignedFaces_.Add(face);
        }
    }

    bool Align(const TipCurve& a, const TipCurve& b, const IMeshData::IEdgeHandle& disA,
        const IMeshData::IEdgeHandle& disB, const gp_Pnt& origin) const
    {
        const gp_Vec axis = (a.tangent + b.tangent).Normalized();
        const auto project = [&](const gp_Pnt& p) { return gp_Vec(origin, p).Dot(axis); };
        // Limit the retry to the cusp. Leave the portions already away from it
        // on the mesher's own deflection-controlled samples.
        const double span = std::min(120.0 * deflection_,
            std::min(project(a.curve.Value(a.end)), project(b.curve.Value(b.end))) / 8.0);
        // Very close stations can make both wings round to one STL vertex.
        // Leave the shared tip as their first sample.
        const double first = 5.0 * deflection_;
        if (span <= 2.0 * first) return false;

        std::vector<double> stations{first, span};
        for (double distance = 2.0 * first; distance < span; distance *= 2.0)
            stations.push_back(distance);

        const std::array data{disA, disB};
        const std::array curves{&a, &b};
        std::array<std::map<double, gp_Pnt>, 2> replacements;
        std::array<double, 2> endOfTip{};
        for (std::size_t side = 0; side < data.size(); ++side) {
            if (!data[side]->GetSameParam()) return false;
            const auto& curve = *curves[side];
            const auto& polygon = data[side]->GetCurve();
            const int count = polygon->ParametersNb();
            if (count < 2) return false;
            // Use the first passage out from the shared vertex. A distant
            // portion of a folded curve may project back into this interval.
            double previous = 0.0;
            for (int step = 1; step < count; ++step) {
                const int i = curve.tip < curve.end ? step : count - step - 1;
                const double position = project(polygon->GetPoint(i));
                if (position <= previous) return false;
                if (position >= span) {
                    endOfTip[side] = (polygon->GetParameter(i) - curve.tip) / (curve.end - curve.tip);
                    break;
                }
                previous = position;
            }
            if (endOfTip[side] <= 0.0) return false;

            for (int i = 0; i < count; ++i) {
                const auto& point = polygon->GetPoint(i);
                const double s = project(point);
                const double fraction = (polygon->GetParameter(i) - curve.tip) / (curve.end - curve.tip);
                if (i == 0 || i + 1 == count || fraction >= endOfTip[side])
                    replacements[side].emplace(polygon->GetParameter(i), point);
                else if (s > first)
                    stations.push_back(s);
            }
        }
        std::sort(stations.begin(), stations.end());
        for (std::size_t side = 0; side < data.size(); ++side) {
            const auto& curve = *curves[side];
            double previous = 0.0;
            double lastStation = 0.0;
            for (const double distance : stations) {
                if (distance - lastStation < 0.15 * deflection_) continue;
                // Intersect both boundary curves with the same planes normal
                // to the common tangent. Independent chords can cross here.
                double low = previous, high = endOfTip[side];
                for (int i = 0; i < 48; ++i) {
                    const double fraction = (low + high) / 2.0;
                    const double u = std::lerp(curve.tip, curve.end, fraction);
                    if (project(curve.curve.Value(u)) < distance) low = fraction;
                    else high = fraction;
                }
                const double fraction = (low + high) / 2.0;
                const double u = std::lerp(curve.tip, curve.end, fraction);
                const auto point = curve.curve.Value(u);
                if (std::abs(project(point) - distance) > Precision::Confusion() || fraction <= previous)
                    return false;
                replacements[side].emplace(u, point);
                previous = fraction;
                lastStation = distance;
            }
        }

        for (std::size_t side = 0; side < data.size(); ++side) {
            const auto& edge = data[side];
            edge->Clear(false);
            for (const auto& [parameter, point] : replacements[side])
                edge->GetCurve()->AddPoint(point, parameter);
            BRepMesh_EdgeDiscret::Tessellate2d(edge, true);
        }
        return true;
    }

    double deflection_;
    ShapeSet alignedFaces_;
    NCollection_IndexedDataMap<TopoDS_Shape, int, TopTools_ShapeMapHasher> polygonSizes_;
};

std::vector<gp_Pnt> AdjacentEdgeSamples(const TopoDS_Edge& edge, const TopoDS_Face& cap,
    const EdgeFaces& faces)
{
    const auto& incident = faces.FindFromKey(edge);
    if (incident.Extent() != 2 || BRep_Tool::Degenerated(edge)) return {};
    const auto adjacent = TopoDS::Face(incident.First().IsSame(cap) ? incident.Last() : incident.First());
    if (adjacent.IsSame(cap)) return {};
    TopLoc_Location location;
    const auto mesh = BRep_Tool::Triangulation(adjacent, location);
    if (mesh.IsNull()) return {};
    const auto polygon = BRep_Tool::PolygonOnTriangulation(edge, mesh, location);
    if (polygon.IsNull()) return {};
    std::vector<gp_Pnt> samples;
    for (int i = 1; i <= polygon->NbNodes(); ++i) {
        const auto point = mesh->Node(polygon->Node(i)).Transformed(location.Transformation());
        if (samples.empty() || Rounded(point) != Rounded(samples.back())) samples.push_back(point);
    }
    if (samples.size() < 2) return {};
    const auto start = BRep_Tool::Pnt(TopExp::FirstVertex(edge, true));
    if (start.Distance(samples.back()) < start.Distance(samples.front()))
        std::reverse(samples.begin(), samples.end());
    return samples;
}

occ::handle<Poly_Triangulation> TriangulateCap(const TopoDS_Face& face,
    const EdgeFaces& faces, double deflection)
{
    const auto plane = BRepAdaptor_Surface(face).Plane();
    const auto normal = plane.Axis().Direction();
    const auto wire = TopoDS::Wire(TopExp_Explorer(face, TopAbs_WIRE).Current());
    std::vector<gp_Pnt> outline;
    for (BRepTools_WireExplorer explorer(wire, face); explorer.More(); explorer.Next()) {
        const auto shared = AdjacentEdgeSamples(explorer.Current(), face, faces);
        if (shared.empty()) return {};
        if (!outline.empty()) {
            if (Rounded(outline.back()) != Rounded(shared.front())) return {};
            outline.pop_back();
        }
        outline.insert(outline.end(), shared.begin(), shared.end());
    }
    if (outline.size() < 4 || Rounded(outline.front()) != Rounded(outline.back())) return {};
    outline.pop_back();

    NCollection_DynamicArray<gp_XYZ> points;
    NCollection_Sequence<int> loop;
    std::set<StlPoint> distinct;
    const auto origin = outline.front().XYZ();
    const auto xAxis = plane.Position().XDirection().XYZ();
    const auto yAxis = plane.Position().YDirection().XYZ();
    std::vector<geometry::Point2> flattened;
    flattened.reserve(outline.size());
    double twiceArea = 0.0;
    for (std::size_t i = 0; i < outline.size(); ++i) {
        const auto& point = outline[i];
        const auto rounded = Rounded(point);
        if (plane.Distance(point) > Precision::Confusion() * 10 || !distinct.insert(rounded).second) return {};
        const auto packed = gp_XYZ(rounded[0], rounded[1], rounded[2]) - origin;
        flattened.push_back({packed.Dot(xAxis), packed.Dot(yAxis)});
        const auto current = point.XYZ() - origin;
        const auto next = outline[(i + 1) % outline.size()].XYZ() - origin;
        twiceArea += current.Crossed(next).Dot(normal.XYZ());
        points.Append(current);
        loop.Append(static_cast<int>(i));
    }
    if (twiceArea <= 0 || geometry::HasSelfIntersection(flattened, 0.0)) return {};

    NCollection_List<NCollection_Sequence<int>> wires;
    wires.Append(loop);
    NCollection_List<Poly_Triangle> triangles;
    BRepMesh_Triangulator triangulator(points, wires, normal);
    if (!triangulator.Perform(triangles) || triangles.Extent() != loop.Length() - 2) return {};

    NCollection_Array1<gp_Pnt> nodes(1, loop.Length());
    const auto local = face.Location().Transformation().Inverted();
    for (int i = 1; i <= loop.Length(); ++i) nodes.SetValue(i, outline[i - 1].Transformed(local));

    double actualArea = 0.0;
    for (const auto& triangle : triangles) {
        int a, b, c;
        triangle.Get(a, b, c);
        const auto u = points(b - 1) - points(a - 1);
        const auto v = points(c - 1) - points(a - 1);
        const double signedArea = u.Crossed(v).Dot(normal.XYZ());
        if (signedArea <= 0) return {};
        actualArea += signedArea;
    }
    // The shared outline and triangles must cover the same oriented planar
    // area. The STL writer still tests actual float edge use after this retry.
    if (std::abs(actualArea - twiceArea) > 1e-9 * twiceArea) return {};
    auto mesh = BRepMesh_Triangulator::ToPolyTriangulation(nodes, triangles);
    mesh->Deflection(deflection);
    return mesh;
}

} // namespace

TopoDS_Shape TessellateStlPlanarTips(const TopoDS_Shape& source, double deflection)
{
    try {
        // Leave normal exports on the existing mesher. This is a bounded
        // retry of an already validated B-Rep, on an independent mesh copy.
        const double refined = std::min(deflection, 0.001);
        if (refined < Precision::Confusion()) return {};
        auto copy = MeshReadyShape(source);
        if (copy.IsSame(source)) copy = BRepBuilderAPI_Copy(source, true, false).Shape();

        BRepMesh_IncrementalMesh mesher;
        mesher.SetShape(copy);
        auto& parameters = mesher.ChangeParameters();
        parameters.Deflection = refined;
        parameters.ForceFaceDeflection = true;
        parameters.Angle = 0.12;
        parameters.InParallel = true;
        const occ::handle<AlignedTipContext> context = new AlignedTipContext(refined);
        mesher.Perform(context);

        const auto& caps = context->AlignedFaces();
        if (caps.IsEmpty()) return {};
        EdgeFaces edgeFaces;
        TopExp::MapShapesAndAncestors(copy, TopAbs_EDGE, TopAbs_FACE, edgeFaces);
        std::vector<std::pair<TopoDS_Face, occ::handle<Poly_Triangulation>>> replacements;
        for (int i = 1; i <= caps.Extent(); ++i) {
            const auto cap = TopoDS::Face(caps(i).Oriented(TopAbs_FORWARD));
            if (!context->NeedsCap(cap)) continue;
            auto triangles = TriangulateCap(cap, edgeFaces, refined);
            if (!triangles.IsNull()) replacements.emplace_back(cap, triangles);
        }
        if (replacements.empty()) return {};
        BRep_Builder builder;
        for (const auto& [face, triangles] : replacements) builder.UpdateFace(face, triangles);
        return copy;
    } catch (const Standard_Failure&) {
        return {};
    }
}
} // namespace kachakacha::v2::kernel::detail
#endif
