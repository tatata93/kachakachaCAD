#include "kachakacha/kernel/OcctRuledCut.h"
#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctSolidTopology.h"
#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepBndLib.hxx>
#include <Bnd_Box.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepGProp.hxx>
#include <BRepLib_CheckCurveOnSurface.hxx>
#include <BRep_Tool.hxx>
#include <GProp_GProps.hxx>
#include <Geom_BSplineSurface.hxx>
#include <ShapeAnalysis_ShapeTolerance.hxx>
#include <ShapeFix_ShapeTolerance.hxx>
#include <ShapeUpgrade_ShapeDivideContinuity.hxx>
#include <Standard_Failure.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Vertex.hxx>
#include <TopoDS_Shape.hxx>
#include <NCollection_List.hxx>
#include <gp_Trsf.hxx>
#include <algorithm>
#include <cmath>
#include <exception>
#include <TopLoc_Location.hxx>
#include <gp_Pnt.hxx>

namespace kachakacha::v2::kernel::detail {
namespace {
// The intersection of two nearly coincident band ends can be shorter than
// OCCT's working resolution. Use one power-of-two change of units on private
// copies. Never search a range of tolerances for a passing answer.
constexpr double units = 32.0;
constexpr double precision = 1.e-7;

enum class Panel { Other, Composite, Folded };

Panel Classify(const TopoDS_Shape& solid)
{
    if (solid.ShapeType() != TopAbs_SOLID) return Panel::Other;
    int patches = 0;
    bool dense = false, ruled = false;
    for (TopExp_Explorer i(solid, TopAbs_FACE); i.More(); i.Next()) {
        BRepAdaptor_Surface s(TopoDS::Face(i.Current()));
        if (s.GetType() == GeomAbs_Plane) {
            ++patches;
        } else {
            if ((s.GetType() != GeomAbs_BSplineSurface && s.GetType() != GeomAbs_BezierSurface)
                || s.UDegree() != 1 || s.VDegree() != 1 || s.IsURational() || s.IsVRational()
                || std::min(s.NbUPoles(), s.NbVPoles()) != 2) return Panel::Other;
            const int count = std::max(s.NbUPoles(), s.NbVPoles());
            dense |= count > 64;
            ruled |= s.GetType() == GeomAbs_BezierSurface;
            if (count > 1024) return Panel::Other;
            patches += count - 1;
        }
        if (patches > 1024) return Panel::Other;
    }
    return dense ? Panel::Composite : (ruled ? Panel::Folded : Panel::Other);
}

bool Compatible(Panel a, Panel b)
{
    return (a == Panel::Composite && b == Panel::Folded)
        || (a == Panel::Folded && b == Panel::Composite);
}

double ClosedVolume(const TopoDS_Shape& shape)
{
    GProp_GProps g;
    const double err = BRepGProp::VolumeProperties(shape, g, 1.e-8, true);
    if (!(err >= 0 && err <= 1.e-8 && std::isfinite(g.Mass()))) return 0;
    return g.Mass();
}

bool TightCopy(const TopoDS_Shape& shape)
{
    // Knot subdivision may assign pessimistic tolerances. Prove each edge
    // and both endpoints fit a tighter bound before reducing any metadata.
    constexpr double limit = precision / 10;
    for (TopExp_Explorer f(shape, TopAbs_FACE); f.More(); f.Next()) {
        const auto face = TopoDS::Face(f.Current());
        for (TopExp_Explorer e(face, TopAbs_EDGE); e.More(); e.Next()) {
            const auto edge = TopoDS::Edge(e.Current());
            if (BRep_Tool::Degenerated(edge) || !BRep_Tool::SameRange(edge)
                || !BRep_Tool::SameParameter(edge)) return false;
            BRepAdaptor_Curve c(edge);
            const auto a = TopExp::FirstVertex(edge), b = TopExp::LastVertex(edge);
            if (a.IsNull() || b.IsNull()
                || !(c.Value(c.FirstParameter()).Distance(BRep_Tool::Pnt(a)) <= limit)
                || !(c.Value(c.LastParameter()).Distance(BRep_Tool::Pnt(b)) <= limit)) return false;
            BRepLib_CheckCurveOnSurface check(edge, face);
            check.Perform();
            if (!check.IsDone() || !(check.MaxDistance() <= limit)) return false;
        }
    }
    ShapeFix_ShapeTolerance().LimitTolerance(shape, 0, precision);
    ShapeAnalysis_ShapeTolerance tol;
    return tol.Tolerance(shape, 1) <= precision && BRepCheck_Analyzer(shape, true, false, true).IsValid();
}

TopoDS_Shape Prepare(const TopoDS_Shape& solid, Panel type, const gp_Trsf& scale,
    double originalVolume, double epsilon)
{
    auto shape = BRepBuilderAPI_Copy(solid, true, false).Shape();
    if (type == Panel::Composite) {
        ShapeUpgrade_ShapeDivideContinuity split(shape);
        split.SetSurfaceCriterion(GeomAbs_C1);
        split.SetPCurveCriterion(GeomAbs_C1);
        split.SetBoundaryCriterion(GeomAbs_C1);
        split.SetTolerance(precision);
        if (!split.Perform()) return {};
        shape = split.Result();
    }
    if (shape.IsNull() || UnwrapSingleSolid(shape).ShapeType() != TopAbs_SOLID
        || !(std::abs(ClosedVolume(shape) - originalVolume) <= epsilon)) return {};
    const auto large = BRepBuilderAPI_Transform(shape, scale, true).Shape();
    return TightCopy(large) ? large : TopoDS_Shape{};
}

template<class Operation>
TopoDS_Shape Apply(Operation&& op, const TopoDS_Shape& stock, const TopoDS_Shape& tool, const gp_Trsf& restore,
    bool parallel, const TopoDS_Shape& opposite = {})
{
    NCollection_List<TopoDS_Shape> args, tools;
    args.Append(stock);
    tools.Append(tool);
    if (!opposite.IsNull()) tools.Append(opposite);
    op.SetArguments(args);
    op.SetTools(tools);
    op.SetNonDestructive(true);
    if (parallel) op.SetRunParallel(true);
    op.Build();
    if (!op.IsDone() || op.HasErrors() || op.HasWarnings() || op.Shape().IsNull()) return {};
    auto shape = BRepBuilderAPI_Transform(op.Shape(), restore, true).Shape();
    if (UnwrapSingleSolid(shape).ShapeType() != TopAbs_SOLID) return {};
    return shape;
}

double CommonVolume(const TopoDS_Shape& stock, const TopoDS_Shape& tool, const gp_Trsf& restore,
    bool parallel, const BOPAlgo_PaveFiller* intersections = nullptr)
{
    const auto common = intersections
        ? Apply(BRepAlgoAPI_Common(*intersections), stock, tool, restore, parallel)
        : Apply(BRepAlgoAPI_Common(), stock, tool, restore, parallel);
    if (common.IsNull() || !BRepCheck_Analyzer(common, true, false, true).IsValid()) return 0;
    return ClosedVolume(common);
}

// Exact degree elevation keeps the parameter domain, trim curves and face
// count. It avoids an ill-conditioned plane / degree-one intersection when
// OCCT checks a short shared edge after returning to millimetres.
TopoDS_Shape ElevatePatches(const TopoDS_Shape& shape)
{
    auto copy = BRepBuilderAPI_Copy(shape, true, false).Shape();
    for (TopExp_Explorer i(copy, TopAbs_FACE); i.More(); i.Next()) {
        TopLoc_Location loc;
        const auto surface = BRep_Tool::Surface(TopoDS::Face(i.Current()), loc);
        const auto patch = occ::handle<Geom_BSplineSurface>::DownCast(surface);
        if (!patch.IsNull() && patch->NbUPoles() == 2 && patch->NbVPoles() == 2)
            patch->IncreaseDegree(2, 1);
    }
    return copy;
}
} // namespace

bool IsRuledCutPair(const TopoDS_Shape& stock, const TopoDS_Shape& tool)
{
    try {
        if (stock.IsNull() || tool.IsNull()) return false;
        const auto a = Classify(UnwrapSingleSolid(stock));
        if (a == Panel::Other) return false;
        if (!Compatible(a, Classify(UnwrapSingleSolid(tool)))) return false;
        Bnd_Box x, y;
        BRepBndLib::Add(stock, x, false);
        BRepBndLib::Add(tool, y, false);
        return !x.IsOut(y);
    } catch (const Standard_Failure&) {
        return false;
    } catch (const std::exception&) {
        return false;
    }
}

TopoDS_Shape RetryRuledCut(const TopoDS_Shape& stock, const TopoDS_Shape& tool,
    double stockVolume, double toolVolume, double volumeTolerance, double toleranceMm,
    const TopoDS_Shape& opposite, double oppositeVolume, bool parallel)
{
    try {
        const auto left = UnwrapSingleSolid(stock), right = UnwrapSingleSolid(tool);
        const auto a = Classify(left), b = Classify(right);
        if (!Compatible(a, b)) return {};
        gp_Trsf scale;
        scale.SetScale(gp_Pnt(0, 0, 0), units);
        const auto first = Prepare(left, a, scale, stockVolume, volumeTolerance);
        if (first.IsNull()) return {};
        const auto second = Prepare(right, b, scale, toolVolume, volumeTolerance);
        if (second.IsNull()) return {};
        // Intersections with the two original tools are additive only if
        // their bounding boxes are separated even at the model tolerance.
        TopoDS_Shape third;
        if (!opposite.IsNull()) {
            const auto last = UnwrapSingleSolid(opposite);
            if (Classify(last) != b) return {};
            Bnd_Box x, y;
            BRepBndLib::Add(right, x, false);
            BRepBndLib::Add(last, y, false);
            x.Enlarge(std::max(precision, toleranceMm));
            y.Enlarge(std::max(precision, toleranceMm));
            if (!x.IsOut(y)) return {};
            third = Prepare(last, b, scale, oppositeVolume, volumeTolerance);
            if (third.IsNull()) return {};
        }
        TopoDS_Shape cut;
        double removed = 0;
        {
            BRepAlgoAPI_Cut operation;
            cut = Apply(operation, first, second, scale.Inverted(), parallel, third);
            if (cut.IsNull()) return {};
            // Reuse only the intersections of this exact pair while the cut owns them.
            // With two tools, each common volume needs its own two-input intersection.
            if (third.IsNull())
                removed = CommonVolume(first, second, scale.Inverted(), parallel, operation.DSFiller());
        }
        if (!third.IsNull()) removed = CommonVolume(first, second, scale.Inverted(), parallel);
        if (!(removed > volumeTolerance && removed <= toolVolume + volumeTolerance)) return {};
        if (!third.IsNull()) {
            const double extra = CommonVolume(first, third, scale.Inverted(), parallel);
            if (!(extra > volumeTolerance && extra <= oppositeVolume + volumeTolerance)) return {};
            removed += extra;
        }
        if (!(removed < stockVolume)) return {};
        const auto result = ElevatePatches(cut);
        ShapeAnalysis_ShapeTolerance tol;
        if (!(tol.Tolerance(result, 1) <= toleranceMm)
            || !BRepCheck_Analyzer(result, true, false, true).IsValid()) return {};
        const double remaining = ClosedVolume(result);
        if (!(remaining > volumeTolerance
            && std::abs(stockVolume - remaining - removed) <= volumeTolerance)) return {};
        return result;
    } catch (const Standard_Failure&) {
        return {};
    } catch (const std::exception&) {
        return {};
    }
}
} // namespace kachakacha::v2::kernel::detail
#endif
