#include "kachakacha/kernel/OcctRuledCut.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctMassProperties.h"
#include "kachakacha/kernel/OcctSolidTopology.h"

#include <BOPAlgo_Operation.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepLib_CheckCurveOnSurface.hxx>
#include <BRep_Tool.hxx>
#include <GProp_GProps.hxx>
#include <GeomAbs_CurveType.hxx>
#include <GeomAbs_SurfaceType.hxx>
#include <NCollection_IndexedMap.hxx>
#include <NCollection_List.hxx>
#include <ShapeAnalysis_ShapeTolerance.hxx>
#include <Standard_Failure.hxx>
#include <TopAbs_ShapeEnum.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Vertex.hxx>
#include <gp_Ax2.hxx>
#include <gp_Ax3.hxx>
#include <gp_Dir.hxx>
#include <gp_Pnt.hxx>
#include <gp_Trsf.hxx>
#include <gp_Vec.hxx>
#include <algorithm>
#include <cmath>
#include <exception>
#include <optional>

namespace kachakacha::v2::kernel::detail {
namespace {
using Shape = TopoDS_Shape;

// Limit the retry to a simple uncut offset panel. An apparent shared edge
// alone is insufficient, in particular for slotted or already trimmed tools.
bool OffsetPanel(const Shape& panel)
{
    if (panel.ShapeType() != TopAbs_SOLID) return false;
    int faces = 0, offsets = 0;
    for (TopExp_Explorer it(panel, TopAbs_FACE); it.More(); it.Next()) {
        if (++faces > 6) return false;
        TopExp_Explorer wires(it.Current(), TopAbs_WIRE);
        if (!wires.More()) return false;
        wires.Next();
        if (wires.More()) return false;
        if (BRepAdaptor_Surface(TopoDS::Face(it.Current())).GetType() == GeomAbs_OffsetSurface)
            ++offsets;
    }
    return faces == 6 && offsets == 1;
}

bool Straight(const BRepAdaptor_Curve& curve)
{
    return curve.GetType() == GeomAbs_Line || (curve.GetType() == GeomAbs_BSplineCurve
        && curve.Degree() == 1 && curve.NbPoles() == 2);
}

// This only selects a local frame. The Boolean uses both full original
// surfaces, never a reconstruction from the sampled points.
bool Matching(const BRepAdaptor_Curve& x, const BRepAdaptor_Curve& y, double epsilon)
{
    const double a = x.FirstParameter(), b = x.LastParameter();
    const double l = y.FirstParameter(), r = y.LastParameter();
    const bool reverse = x.Value(a).Distance(y.Value(l)) > epsilon;
    for (const double t : {0., .25, .5, .75, 1.}) {
        const double u = reverse ? 1. - t : t;
        if (!(x.Value(a + t * (b - a)).Distance(y.Value(l + u * (r - l))) <= epsilon)) return false;
    }
    return Straight(x) == Straight(y);
}

std::optional<gp_Trsf> SeamFrame(const Shape& stock, const Shape& tool, double epsilon)
{
    if (!OffsetPanel(stock) || !OffsetPanel(tool)) return {};
    NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> left, right;
    TopExp::MapShapes(stock, TopAbs_EDGE, left);
    TopExp::MapShapes(tool, TopAbs_EDGE, right);
    if (left.Extent() != 12 || right.Extent() != 12) return {};
    TopoDS_Edge line, seam;
    for (const auto& i : left) {
        const auto& edge = TopoDS::Edge(i);
        const BRepAdaptor_Curve x(edge);
        for (const auto& j : right) {
            if (!Matching(x, BRepAdaptor_Curve(TopoDS::Edge(j)), epsilon)) continue;
            auto& found = Straight(x) ? line : seam;
            if (!found.IsNull()) return {};
            found = edge;
        }
    }
    if (line.IsNull() || seam.IsNull()) return {};
    const BRepAdaptor_Curve x(seam), z(line);
    auto p = z.Value(z.FirstParameter()), q = z.Value(z.LastParameter());
    if (std::min(p.Distance(x.Value(x.FirstParameter())), p.Distance(x.Value(x.LastParameter()))) > epsilon)
        std::swap(p, q);
    const bool last = p.Distance(x.Value(x.LastParameter())) <= epsilon;
    gp_Vec tangent;
    gp_Pnt origin;
    x.D1(last ? x.LastParameter() : x.FirstParameter(), origin, tangent);
    if (last) tangent.Reverse();
    if (!(p.Distance(origin) <= epsilon && p.Distance(q) > epsilon && tangent.Magnitude() > 0)) return {};
    const gp_Dir thickness(gp_Vec(p, q));
    if (std::abs(thickness.Dot(gp_Dir(tangent))) > 1.e-6) return {};
    gp_Trsf frame;
    frame.SetTransformation(gp_Ax3(origin, thickness, gp_Dir(tangent)));
    // Orient mirrored panels consistently, including the handedness.
    double farthestY = 0.;
    for (TopExp_Explorer v(stock, TopAbs_VERTEX); v.More(); v.Next()) {
        const auto y = BRep_Tool::Pnt(TopoDS::Vertex(v.Current())).Transformed(frame).Y();
        if (std::abs(y) > std::abs(farthestY)) farthestY = y;
    }
    if (!(std::abs(farthestY) > epsilon)) return {};
    if (farthestY > 0) {
        gp_Trsf reflect;
        reflect.SetMirror(gp_Ax2(gp_Pnt(), gp_Dir(0, 1, 0)));
        frame.PreMultiply(reflect);
    }
    return frame;
}

template<class Operation>
Shape Intersect(Operation& op, const Shape& first, const Shape& second, const gp_Trsf& restore)
{
    NCollection_List<Shape> args, tools;
    args.Append(first);
    tools.Append(second);
    op.SetArguments(args);
    op.SetTools(tools);
    op.SetNonDestructive(true);
    op.SetRunParallel(false);
    op.Build();
    if (!op.IsDone() || op.HasErrors() || op.HasWarnings() || op.Shape().IsNull()) return {};
    return BRepBuilderAPI_Transform(op.Shape(), restore, true).Shape();
}

bool Verified(const Shape& result, double tolerance)
{
    if (result.IsNull() || UnwrapSingleSolid(result).ShapeType() != TopAbs_SOLID
        || !(ShapeAnalysis_ShapeTolerance().Tolerance(result, 1) <= tolerance)
        || !BRepCheck_Analyzer(result, true, false, true).IsValid()) return false;
    for (TopExp_Explorer f(result, TopAbs_FACE); f.More(); f.Next()) {
        const auto face = TopoDS::Face(f.Current());
        for (TopExp_Explorer e(face, TopAbs_EDGE); e.More(); e.Next()) {
            const auto edge = TopoDS::Edge(e.Current());
            if (BRep_Tool::Degenerated(edge) || !BRep_Tool::SameRange(edge)
                || !BRep_Tool::SameParameter(edge)) return false;
            BRepLib_CheckCurveOnSurface check(edge, face);
            check.Perform();
            if (!check.IsDone() || !(check.MaxDistance() <= tolerance)) return false;
        }
    }
    return true;
}

Shape TryFrame(const Shape& stock, const Shape& tool, const gp_Trsf& frame, double units, bool toolFirst,
    const gp_Pnt& reference, double before, double available, double volumeTolerance, double tolerance)
{
    gp_Trsf local = frame, scale;
    scale.SetScale(gp_Pnt(), units);
    local.PreMultiply(scale);
    const auto a = BRepBuilderAPI_Transform(stock, local, true).Shape();
    const auto b = BRepBuilderAPI_Transform(tool, local, true).Shape();
    // Tool-first intersection avoids losing a thin cell at tangency.
    // CUT21 preserves the user's subtraction order (stock minus tool).
    BRepAlgoAPI_Cut cut;
    if (toolFirst) cut.SetOperation(BOPAlgo_CUT21);
    const auto& first = toolFirst ? b : a;
    const auto& second = toolFirst ? a : b;
    const auto remainder = Intersect(cut, first, second, local.Inverted());
    if (!Verified(remainder, tolerance) || !cut.DSFiller()) return {};
    BRepAlgoAPI_Common common(*cut.DSFiller());
    const auto chip = Intersect(common, first, second, local.Inverted());
    if (!Verified(chip, tolerance)) return {};
    GProp_GProps kept, removed;
    VolumeProperties(remainder, kept, false, &reference);
    VolumeProperties(chip, removed, false, &reference);
    if (!(kept.Mass() > volumeTolerance && removed.Mass() > volumeTolerance
        && removed.Mass() <= available + volumeTolerance
        && std::abs(before - kept.Mass() - removed.Mass()) <= volumeTolerance)) return {};
    return UnwrapSingleSolid(remainder);
}
} // namespace

TopoDS_Shape RetrySeamCut(const Shape& stock, const Shape& tool, double before, double available,
    double volumeTolerance, double toleranceMm)
{
    try {
        const auto frame = SeamFrame(stock, tool, std::min(toleranceMm, 1.e-6));
        if (!frame) return {};
        TopExp_Explorer vertex(stock, TopAbs_VERTEX);
        if (!vertex.More()) return {};
        const auto reference = BRep_Tool::Pnt(TopoDS::Vertex(vertex.Current()));
        // Two fixed binary unit systems. Both restore the original dimensions
        // and pass the same bounds in mm. Never adjust any tolerance metadata.
        const double epsilon = std::min(volumeTolerance, before * 1.e-7);
        for (const double units : {1024., 32.}) {
            const auto result = TryFrame(stock, tool, *frame, units, true, reference, before, available,
                epsilon, toleranceMm);
            if (!result.IsNull()) return result;
        }
        // Stock-first with the thickness along X and the joint along Y.
        // A cyclic permutation avoids a coordinate singularity on rotated inputs.
        gp_Trsf cycle;
        cycle.SetTransformation(gp_Ax3(gp_Pnt(), gp_Dir(0, 1, 0), gp_Dir(0, 0, 1)));
        cycle.Multiply(*frame);
        return TryFrame(stock, tool, cycle, 32., false, reference, before, available, epsilon, toleranceMm);
    } catch (const Standard_Failure&) {
        return {};
    } catch (const std::exception&) {
        return {};
    }
}
} // namespace kachakacha::v2::kernel::detail
#endif
