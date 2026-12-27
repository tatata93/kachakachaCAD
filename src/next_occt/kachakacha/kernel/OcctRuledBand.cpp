#include "kachakacha/kernel/OcctFoldedBandThicken.h"
#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/fabrication/BandMaterialRegion.h"

#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeSolid.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepLib.hxx>
#include <BRepTools.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <BRep_Tool.hxx>
#include <Geom2dAdaptor_Curve.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Geom_BezierCurve.hxx>
#include <Geom_BezierSurface.hxx>
#include <GeomAbs_CurveType.hxx>
#include <NCollection_Array1.hxx>
#include <NCollection_Array2.hxx>
#include <Precision.hxx>
#include <TopAbs_Orientation.hxx>
#include <TopAbs_ShapeEnum.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>
#include <TopoDS_Wire.hxx>
#include <gp_Dir.hxx>
#include <gp_Pln.hxx>
#include <gp_Pnt.hxx>

#include <algorithm>
#include <cmath>

namespace kachakacha::v2::kernel::detail {
namespace {
using geometry::Point2;
using geometry::Vector3;
using Points = std::vector<Vector3>;
using Loops = std::vector<std::vector<Point2>>;
using Result = base::Result<TopoDS_Shape>;

Result Failed()
{
    return Result::Failure(base::MakeError(kThickenFailed,
        "折れ帯の表裏の境界を直線で結べませんでした。",
        "帯の折れ、外周、穴と厚みを確認してください。別の側面方式には切り替えません。"));
}

gp_Pnt Point(Vector3 p) { return {p.x, p.y, p.z}; }

Point2 Between(Point2 a, Point2 b, double t)
{
    return {a.u + t * (b.u - a.u), a.v + t * (b.v - a.v)};
}

// 端点だけで曲線を置き換えない。UV上の直線に限り、元の順序と切断境界を使う。
// 材料座標のuは帯幅、vは長手。面のパラメータとは逆になる。
bool ReadLoops(const TopoDS_Face& face, const Geom_BSplineSurface& surface, Loops& loops)
{
    double u0, u1, v0, v1;
    surface.Bounds(u0, u1, v0, v1);
    if (!(u0 < u1 && v0 < v1)) return false;
    const auto outer = BRepTools::OuterWire(face);
    if (outer.IsNull()) return false;
    loops.emplace_back();
    for (TopExp_Explorer it(face, TopAbs_WIRE); it.More(); it.Next()) {
        const auto wire = TopoDS::Wire(it.Current());
        auto& loop = wire.IsSame(outer) ? loops.front() : loops.emplace_back();
        for (BRepTools_WireExplorer edges(wire, face); edges.More(); edges.Next()) {
            const auto& edge = edges.Current();
            double first, last;
            const auto uv = BRep_Tool::CurveOnSurface(edge, face, first, last);
            if (uv.IsNull() || Geom2dAdaptor_Curve(uv, first, last).GetType() != GeomAbs_Line)
                return false;
            const auto p = uv->Value(edge.Orientation() == TopAbs_REVERSED ? last : first);
            loop.push_back({(p.Y() - v0) / (v1 - v0), (p.X() - u0) / (u1 - u0)});
        }
        if (loop.size() < 3 || loop.size() != static_cast<std::size_t>(wire.NbChildren()))
            return false;
    }
    return !loops.front().empty();
}

struct Trace {
    Vector3 start, control, end;
    bool curved;

    TopoDS_Edge Edge() const
    {
        if (!curved) return BRepBuilderAPI_MakeEdge(Point(start), Point(end)).Edge();
        NCollection_Array1<gp_Pnt> poles(1, 3);
        poles(1) = Point(start);
        poles(2) = Point(control);
        poles(3) = Point(end);
        const occ::handle<Geom_BezierCurve> curve = new Geom_BezierCurve(poles);
        return BRepBuilderAPI_MakeEdge(curve).Edge();
    }
};

struct Skin {
    const Points& left;
    const Points& right;
    const std::vector<double>& stations;
    double epsilon;

    // 双一次の区間上でUVが線形に変わると、3Dの境界は高々2次。
    // 中点から制御点が一意に決まる。表示用標本や三角形の対角線を経由しない。
    Trace Boundary(std::size_t k, Point2 a, Point2 b) const
    {
        const auto at = [&](Point2 p) {
            const double t = (p.v - stations[k]) / (stations[k + 1] - stations[k]);
            const auto here = left[k] * (1 - p.u) + right[k] * p.u;
            const auto next = left[k + 1] * (1 - p.u) + right[k + 1] * p.u;
            return here * (1 - t) + next * t;
        };
        const auto start = at(a), end = at(b), midpoint = at(Between(a, b, .5));
        const auto middle = (start + end) * .5;
        return {start, midpoint * 2 - middle, end, geometry::Distance(midpoint, middle) > epsilon};
    }

    bool AddPanel(BRepBuilderAPI_Sewing& sewing, std::size_t k, Vector3 normal,
        const Loops& loops) const
    {
        if (loops.empty()) return false;
        std::vector<TopoDS_Wire> wires;
        for (const auto& loop : loops) {
            if (loop.size() < 3) return false;
            BRepBuilderAPI_MakeWire wire;
            Vector3 area{};
            for (std::size_t j = 0; j < loop.size(); ++j) {
                const auto path = Boundary(k, loop[j], loop[(j + 1) % loop.size()]);
                wire.Add(path.Edge());
                if (!wire.IsDone()) return false;
                area = area + geometry::Cross(path.start - left[k], path.end - left[k]);
            }
            auto item = wire.Wire();
            if ((geometry::Dot(normal, area) > 0) != wires.empty()) item.Reverse();
            wires.push_back(item);
        }
        const gp_Pln plane(Point(left[k]), gp_Dir(normal.x, normal.y, normal.z));
        BRepBuilderAPI_MakeFace wall(plane, wires.front(), true);
        for (std::size_t i = 1; i < wires.size(); ++i) wall.Add(wires[i]);
        if (!wall.IsDone()) return false;
        sewing.Add(wall.Face());
        return true;
    }
};

bool AddWall(BRepBuilderAPI_Sewing& sewing, const Trace& low, const Trace& high)
{
    const int count = low.curved || high.curved ? 3 : 2;
    NCollection_Array2<gp_Pnt> poles(1, count, 1, 2);
    for (int row : {1, 2}) {
        const auto& path = row == 1 ? low : high;
        poles(1, row) = Point(path.start);
        if (count == 3) poles(2, row) = Point(path.control);
        poles(count, row) = Point(path.end);
    }
    const occ::handle<Geom_BezierSurface> surface = new Geom_BezierSurface(poles);
    BRepBuilderAPI_MakeFace wall(surface, Precision::Confusion());
    if (!wall.IsDone()) return false;
    sewing.Add(wall.Face());
    return true;
}

bool AddWalls(BRepBuilderAPI_Sewing& sewing, const Loops& loops, const Skin& low, const Skin& high)
{
    const auto& stations = low.stations;
    for (const auto& loop : loops) {
        for (std::size_t j = 0; j < loop.size(); ++j) {
            const Point2 start = loop[j], end = loop[(j + 1) % loop.size()];
            std::vector<double> breaks{0, 1};
            if (std::abs(end.v - start.v) > low.epsilon) {
                for (double v : stations) {
                    const double t = (v - start.v) / (end.v - start.v);
                    if (t > low.epsilon && t < 1 - low.epsilon) breaks.push_back(t);
                }
            }
            std::sort(breaks.begin(), breaks.end());
            for (std::size_t i = 1; i < breaks.size(); ++i) {
                const auto a = Between(start, end, breaks[i - 1]);
                const auto b = Between(start, end, breaks[i]);
                const auto it = std::upper_bound(stations.begin() + 1, stations.end() - 1, (a.v + b.v) * .5);
                const auto k = static_cast<std::size_t>(it - stations.begin() - 1);
                if (std::min(a.v, b.v) < stations[k] - low.epsilon
                    || std::max(a.v, b.v) > stations[k + 1] + low.epsilon
                    || !AddWall(sewing, low.Boundary(k, a, b), high.Boundary(k, a, b)))
                    return false;
            }
        }
    }
    return true;
}
} // namespace

Result RuledBandSolid(const TopoDS_Face& face, const Geom_BSplineSurface& surface,
    bool trimmed, const Points& normals, const Points& al, const Points& bl, const Points& ah,
    const Points& bh, const geometry::GeometryTolerance& tolerance)
{
    if (surface.IsUPeriodic() || surface.IsVPeriodic() || surface.NbUKnots() != surface.NbUPoles()
        || surface.NbVKnots() != 2 || al.size() < 2) return Failed();
    Loops loops;
    if (!trimmed) {
        loops = {{{0, 0}, {1, 0}, {1, 1}, {0, 1}}};
    } else if (!ReadLoops(face, surface, loops)) {
        return Result::Failure(base::MakeError(kThickenFailed,
            "この折れ帯の境界に対応していません。", "元の面のUV上で外周と穴が直線で囲まれた帯を指定してください。"));
    }

    std::vector<double> stations;
    const auto first = surface.UKnot(1);
    const auto length = surface.UKnot(surface.NbUKnots()) - first;
    if (!(length > 0)) return Failed();
    for (int i = 1; i <= surface.NbUKnots(); ++i)
        stations.push_back((surface.UKnot(i) - first) / length);
    const Skin low{al, bl, stations, tolerance.numericEpsilon};
    const Skin high{ah, bh, stations, tolerance.numericEpsilon};
    BRepBuilderAPI_Sewing sewing(std::max(Precision::Confusion(), tolerance.modelLinearMm));
    for (std::size_t k = 0; k + 1 < stations.size(); ++k) {
        const auto clipped = fabrication::ClipBandMaterial(loops, fabrication::BandSplitAxis::V,
            stations[k], stations[k + 1]);
        if (!clipped.HasValue()) return Result::Failure(clipped.Diagnostics());
        for (const auto& region : clipped.Value()) {
            if (!low.AddPanel(sewing, k, -normals[k], region.loops)
                || !high.AddPanel(sewing, k, normals[k], region.loops)) return Failed();
        }
    }
    if (!AddWalls(sewing, loops, low, high)) return Failed();
    sewing.Perform();
    const auto sewn = sewing.SewedShape();
    if (sewn.IsNull() || sewn.ShapeType() != TopAbs_SHELL || sewing.NbFreeEdges() != 0) return Failed();
    BRepBuilderAPI_MakeSolid builder(TopoDS::Shell(sewn));
    if (!builder.IsDone()) return Failed();
    auto solid = builder.Solid();
    if (!BRepLib::OrientClosedSolid(solid) || !BRepCheck_Analyzer(solid).IsValid()) return Failed();
    return Result::Success(solid);
}
} // namespace kachakacha::v2::kernel::detail
#endif
