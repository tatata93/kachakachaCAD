#include "kachakacha/kernel/OcctFittedContactPaths.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeSolid.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepFill.hxx>
#include <BRepLib.hxx>
#include <BRepTools.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <Geom2dAPI_Interpolate.hxx>
#include <Geom2d_BSplineCurve.hxx>
#include <NCollection_HArray1.hxx>
#include <NCollection_IndexedMap.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Vertex.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <gp_Vec.hxx>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <map>

namespace kachakacha::v2::kernel::detail {
namespace {
struct MappedVertex {
    TopoDS_Vertex vertex;
    gp_Pnt2d parameter;
};

class ShadowBoundary {
public:
    explicit ShadowBoundary(const FittedContactPaths& paths) : paths_(paths), extended_(paths.bounds)
    {
        for (const int axis : {0,2}) {
            const double margin = .04 * (extended_[axis+1] - extended_[axis]);
            extended_[axis] -= margin;
            extended_[axis+1] += margin;
        }
    }

    std::optional<gp_Pnt2d> Seed(const TopoDS_Vertex& vertex) const
    {
        const auto index = vertex.IsNull() ? 0 : originals_.FindIndex(vertex);
        return index ? std::optional(mapped_[index-1].parameter) : std::nullopt;
    }

    TopoDS_Vertex Vertex(const TopoDS_Vertex& original, const gp_Pnt2d& uv, double tolerance);
    std::optional<gp_Pnt2d> Project(const gp_Pnt& point, std::optional<gp_Pnt2d> seed) const;
    std::optional<double> LineError(const gp_Pnt& point, const gp_Pnt2d& uv) const;

private:
    const FittedContactPaths& paths_;
    std::array<double,4> extended_;
    NCollection_IndexedMap<TopoDS_Shape,TopTools_ShapeMapHasher> originals_;
    std::vector<MappedVertex> mapped_;
};

TopoDS_Vertex ShadowBoundary::Vertex(const TopoDS_Vertex& original, const gp_Pnt2d& uv, double tolerance)
{
    if (original.IsNull()) return {};
    const auto point = paths_.beyond->Value(uv.X(), uv.Y());
    if (const auto index = originals_.FindIndex(original)) {
        const auto& vertex = mapped_[index-1].vertex;
        const double gap = point.Distance(BRep_Tool::Pnt(vertex));
        if (gap > 5*tolerance) return {};
        if (gap >= BRep_Tool::Tolerance(vertex)) BRep_Builder{}.UpdateVertex(vertex, gap+1e-9);
        return vertex;
    }
    const auto vertex = BRepBuilderAPI_MakeVertex(point).Vertex();
    originals_.Add(original);
    mapped_.push_back({vertex,uv});
    return vertex;
}

std::optional<gp_Pnt2d> ShadowBoundary::Project(const gp_Pnt& point, std::optional<gp_Pnt2d> seed) const
{
    const auto inside = [](const auto& value) { return value && value->depth >= 0. && value->depth <= 1.+1e-6; };
    auto location = paths_.Invert(point, paths_.bounds, seed);
    if (!inside(location) && seed) location = paths_.Invert(point, paths_.bounds);
    // Near a free edge two inverse roots can coincide in space. Prefer the
    // trimmed material's parameter range before exploring the extension.
    if (!inside(location)) location = paths_.Invert(point, extended_, seed);
    if (!location) return {};
    return gp_Pnt2d(location->u, location->v);
}

std::optional<double> ShadowBoundary::LineError(const gp_Pnt& point, const gp_Pnt2d& uv) const
{
    const auto first = paths_.start->Value(uv.X(), uv.Y());
    const gp_Vec line(first, paths_.opposite->Value(uv.X(), uv.Y()));
    if (line.SquareMagnitude() < 1e-12) return {};
    const auto depth = gp_Vec(first, point).Dot(line) / line.SquareMagnitude();
    return point.Distance(first.Translated(line*depth));
}

using Samples = std::map<double, gp_Pnt2d>;

occ::handle<Geom2d_BSplineCurve> Interpolate(const Samples& points)
{
    auto values = new NCollection_HArray1<gp_Pnt2d>(1, static_cast<int>(points.size()));
    auto parameters = new NCollection_HArray1<double>(1, static_cast<int>(points.size()));
    int index = 0;
    for (const auto& [t,uv] : points) {
        values->SetValue(++index, uv);
        parameters->SetValue(index, t);
    }
    Geom2dAPI_Interpolate path(values, parameters, false, 1e-12);
    path.Perform();
    return path.IsDone() ? path.Curve() : occ::handle<Geom2d_BSplineCurve>{};
}

occ::handle<Geom2d_BSplineCurve> FitShadowEdge(const TopoDS_Edge& edge, const ShadowBoundary& boundary,
                                             double allowedError, double& maximum)
{
    const BRepAdaptor_Curve curve(edge);
    Samples points;
    auto seed = boundary.Seed(TopExp::FirstVertex(edge));
    const auto end = boundary.Seed(TopExp::LastVertex(edge));
    constexpr int stations = 81;
    for (int i = 0; i < stations; ++i) {
        const auto t = std::lerp(curve.FirstParameter(), curve.LastParameter(), i/(stations-1.));
        seed = boundary.Project(curve.Value(t), i+1 == stations && end ? end : seed);
        if (!seed) return {};
        points.emplace(t, *seed);
    }
    for (int pass = 0; pass < 10; ++pass) {
        const auto fitted = Interpolate(points);
        if (fitted.IsNull()) return {};
        Samples refinements;
        double error = 0.;
        for (auto right = std::next(points.begin()); right != points.end(); ++right) {
            const auto left = std::prev(right);
            for (const double fraction : {.25, .5, .75}) {
                const auto t = std::lerp(left->first, right->first, fraction);
                const auto deviation = boundary.LineError(curve.Value(t), fitted->Value(t));
                if (!deviation) return {};
                error = std::max(error, *deviation);
                if (*deviation > allowedError)
                    refinements.emplace(t, gp_Pnt2d(std::lerp(left->second.X(),right->second.X(),fraction),
                                                   std::lerp(left->second.Y(),right->second.Y(),fraction)));
            }
        }
        if (refinements.empty()) {
            maximum = std::max(error, maximum);
            return fitted;
        }
        if (points.size() + refinements.size() > 2500) return {};
        for (const auto& [t,guess] : refinements) {
            const auto location = boundary.Project(curve.Value(t), guess);
            if (!location) return {};
            points.emplace(t, *location);
        }
    }
    return {};
}

struct ShadowEdge {
    TopoDS_Edge edge;
    TopoDS_Face wall;
};

std::optional<ShadowEdge> ProjectEdge(const TopoDS_Edge& input, const FittedContactPaths& paths,
    ShadowBoundary& boundary, double tolerance, double& maximum)
{
    const auto edge = TopoDS::Edge(input.Oriented(TopAbs_FORWARD));
    const auto curve = FitShadowEdge(edge, boundary, std::min(3e-7, .3*tolerance), maximum);
    if (curve.IsNull()) return {};
    const auto first = curve->FirstParameter(), last = curve->LastParameter();
    const auto a = boundary.Vertex(TopExp::FirstVertex(edge), curve->Value(first), tolerance);
    const auto b = boundary.Vertex(TopExp::LastVertex(edge), curve->Value(last), tolerance);
    if (a.IsNull() || b.IsNull()) return {};
    BRepBuilderAPI_MakeEdge projected(curve,paths.beyond,a,b,first,last);
    if (!projected.IsDone() || !BRepLib::BuildCurve3d(projected.Edge(),1e-7)) return {};
    const auto wall = BRepFill::Face(edge, projected.Edge());
    if (wall.IsNull() || !BRepCheck_Analyzer(wall).IsValid()) return {};
    return ShadowEdge{TopoDS::Edge(projected.Edge().Oriented(input.Orientation())),wall};
}

std::optional<TopoDS_Wire> ProjectWire(const TopoDS_Wire& wire, const TopoDS_Face& face,
    const FittedContactPaths& paths, ShadowBoundary& boundary, BRepBuilderAPI_Sewing& sewing,
    double tolerance, double& maximum)
{
    BRepBuilderAPI_MakeWire cap;
    int count = 0, expected = 0;
    for (TopExp_Explorer it(wire,TopAbs_EDGE); it.More(); it.Next()) ++expected;
    for (BRepTools_WireExplorer it(wire,face); it.More(); it.Next()) {
        const auto mapped = ProjectEdge(it.Current(), paths, boundary, tolerance, maximum);
        if (!mapped) return {};
        sewing.Add(mapped->wall);
        cap.Add(mapped->edge);
        if (!cap.IsDone()) return {};
        ++count;
    }
    if (count == 0 || count != expected) return {};
    return cap.Wire();
}
} // namespace

std::optional<TopoDS_Solid> FittedContactShadow(const TopoDS_Face& patch, const FittedContactPaths& paths,
                                               double tolerance, double& projectionError)
{
    BRepBuilderAPI_Sewing sewing(tolerance);
    sewing.Add(patch);
    ShadowBoundary boundary(paths);
    double maximum = 0.;
    std::vector<TopoDS_Wire> loops;
    const auto outer = BRepTools::OuterWire(patch);
    for (TopExp_Explorer it(patch,TopAbs_WIRE); it.More(); it.Next()) {
        const auto wire = TopoDS::Wire(it.Current());
        const auto projected = ProjectWire(wire,patch,paths,boundary,sewing,tolerance,maximum);
        if (!projected) return {};
        if (wire.IsSame(outer)) loops.insert(loops.begin(),*projected);
        else loops.push_back(*projected);
    }
    if (loops.empty()) return {};
    BRepBuilderAPI_MakeFace cap(paths.beyond,loops.front(),true);
    for (std::size_t i=1;i<loops.size();++i) cap.Add(loops[i]);
    if (!cap.IsDone() || !BRepCheck_Analyzer(cap.Face()).IsValid()) return {};
    sewing.Add(cap.Face());
    sewing.Perform();
    if (sewing.NbFreeEdges() || sewing.NbMultipleEdges()) return {};
    TopExp_Explorer shells(sewing.SewedShape(),TopAbs_SHELL);
    if (!shells.More()) return {};
    const auto shell = TopoDS::Shell(shells.Current());
    shells.Next();
    if (shells.More()) return {};
    auto solid = BRepBuilderAPI_MakeSolid(shell).Solid();
    if (!BRepLib::OrientClosedSolid(solid) || !BRepCheck_Analyzer(solid).IsValid()) return {};
    projectionError = std::max(projectionError, maximum);
    return solid;
}
} // namespace kachakacha::v2::kernel::detail
#endif
