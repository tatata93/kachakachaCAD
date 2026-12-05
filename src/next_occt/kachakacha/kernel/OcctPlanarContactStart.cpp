#include "kachakacha/kernel/OcctContactStopDetail.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctShapeCache.h"

#include <BOPAlgo_PaveFiller.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepBndLib.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepGProp.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRep_Tool.hxx>
#include <BRep_Builder.hxx>
#include <Bnd_Box.hxx>
#include <Geom_BSplineCurve.hxx>
#include <GProp_GProps.hxx>
#include <NCollection_IndexedMap.hxx>
#include <Precision.hxx>
#include <Standard_Failure.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Shape.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <gp_Lin.hxx>
#include <gp_Pln.hxx>
#include <gp_Trsf.hxx>
#include <gp_Vec.hxx>

#include <algorithm>
#include <cmath>

namespace kachakacha::v2::kernel::detail {
namespace {
bool HasOverlapVolume(const TopoDS_Shape& intersection, double tolerance)
{
    GProp_GProps volume;
    BRepGProp::VolumeProperties(intersection, volume, true);
    return std::abs(volume.Mass()) > tolerance * tolerance * tolerance;
}

struct ContactEdgeUse {
    int exterior = 0;
    bool internalOnStart = false;
};

bool IsStraightContactSegment(const BRepAdaptor_Curve& curve, const gp_Pnt& a, const gp_Pnt& b, double tolerance)
{
    if (curve.GetType() == GeomAbs_Line) return true;
    if (curve.GetType() != GeomAbs_BSplineCurve || a.Distance(b) <= tolerance) return false;
    // Intersections can store exact straight traces as a B-spline. Bound
    // the trimmed curve by its control points before using a straight cut.
    const auto spline = curve.BSpline();
    spline->Segment(curve.FirstParameter(), curve.LastParameter());
    const gp_Vec chord(a,b);
    const auto direction = chord.Normalized();
    const gp_Lin line(a,gp_Dir(direction));
    for (int i = 1; i <= spline->NbPoles(); ++i) {
        const auto& pole = spline->Pole(i);
        const auto along = gp_Vec(a,pole).Dot(direction);
        if (line.Distance(pole) > tolerance || along < -tolerance || along > chord.Magnitude()+tolerance) return false;
    }
    return true;
}
} // namespace

std::optional<ContactRelief> FindContactRelief(const TopoDS_Shape& shape, const TopoDS_Shape& source,
    const gp_Vec& travel, double tolerance)
{
    if (travel.Magnitude() < 100 * kContactJunctionReliefMm) return {};
    const BRepAdaptor_Surface sourceSurface(TopoDS::Face(source));
    const auto start = sourceSurface.Plane();
    const gp_Dir advance(travel);
    NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> edges;
    TopExp::MapShapes(shape, TopAbs_EDGE, edges);
    std::vector<ContactEdgeUse> counts(static_cast<std::size_t>(edges.Extent() + 1));
    for (TopExp_Explorer f(shape, TopAbs_FACE); f.More(); f.Next()) {
        const BRepAdaptor_Surface surface(TopoDS::Face(f.Current()));
        const bool onStart = surface.GetType() == GeomAbs_Plane
            && surface.Plane().Axis().Direction().IsParallel(start.Axis().Direction(), Precision::Angular())
            && start.Distance(surface.Plane().Location()) <= tolerance;
        for (TopExp_Explorer e(f.Current(), TopAbs_EDGE); e.More(); e.Next()) {
            auto& use = counts[static_cast<std::size_t>(edges.FindIndex(e.Current()))];
            if (e.Current().Orientation() == TopAbs_INTERNAL) use.internalOnStart |= onStart;
            else ++use.exterior;
        }
    }

    std::vector<ContactSegment> uprights;
    std::vector<ContactSegment> atStart;
    for (int i = 1; i <= edges.Extent(); ++i) {
        const auto& use = counts[static_cast<std::size_t>(i)];
        const auto edge = TopoDS::Edge(edges(i));
        if (BRep_Tool::Degenerated(edge)) continue;
        const bool onStart = use.exterior == 2 && use.internalOnStart;
        if (!onStart && (use.exterior == 0 || use.exterior == 2)) continue;
        if (!onStart && use.exterior != 4) return {};
        const BRepAdaptor_Curve curve(edge);
        const auto a = curve.Value(curve.FirstParameter());
        const auto b = curve.Value(curve.LastParameter());
        if (onStart) {
            if (start.Distance(a) <= tolerance && start.Distance(b) <= tolerance
                && IsStraightContactSegment(curve,a,b,tolerance)) atStart.emplace_back(a,b);
        } else {
            if (curve.GetType() != GeomAbs_Line
                || !curve.Line().Direction().IsParallel(advance, Precision::Angular())) return {};
            const auto upright = start.Distance(a) <= start.Distance(b) ? ContactSegment{a,b} : ContactSegment{b,a};
            if (start.Distance(upright.first) > tolerance) return {};
            uprights.push_back(upright);
        }
    }
    if (uprights.empty()) return {};
    auto axes = uprights;
    std::vector<bool> used(atStart.size());
    for (const auto& upright : uprights) {
        const auto& foot = upright.first;
        bool connected = false;
        for (std::size_t i = 0; i < atStart.size(); ++i) {
            const auto& [a,b] = atStart[i];
            if (foot.Distance(a) > tolerance && foot.Distance(b) > tolerance) continue;
            if (connected || used[i]) return {};
            axes.push_back(atStart[i]);
            connected = used[i] = true;
        }
    }
    return ContactRelief{std::move(axes), uprights.size()};
}

std::optional<TopoDS_Shape> CutContactRelief(const TopoDS_Shape& shape, std::span<const ContactSegment> axes,
    double tolerance, double seamAngle)
{
    // Two regions joined only at an edge do not bound a printable body.
    // Clear each detected junction, including its endpoints, with a bounded cut.
    constexpr double endMargin = 10 * kContactJunctionReliefMm;
    auto relieved = shape;
    for (const auto& [a,b] : axes) {
        const gp_Vec axis(a,b);
        if (axis.Magnitude() <= tolerance) return {};
        const gp_Dir direction(axis);
        gp_Ax2 frame(a.Translated(-endMargin * gp_Vec(direction)),direction);
        frame.Rotate(frame.Axis(),seamAngle);
        BRepPrimAPI_MakeCylinder cutter(frame,kContactJunctionReliefMm,axis.Magnitude()+2*endMargin);
        BRepAlgoAPI_Cut cut;
        if (!Perform(cut, relieved, cutter.Shape())) return {};
        const auto solid = OnlySolid(cut.Shape());
        if (!solid) return {};
        relieved = *solid;
    }
    return relieved;
}

bool OverlapsSolid(const TopoDS_Shape& stock, const TopoDS_Shape& obstacle, double tolerance)
{
    if (!TopExp_Explorer(obstacle, TopAbs_SOLID).More()) return false;
    BRepAlgoAPI_Common common;
    if (!Perform(common, stock, obstacle)) return true;
    return HasOverlapVolume(common.Shape(), tolerance);
}

std::optional<TopoDS_Shape> RemoveOccupiedMaterial(const TopoDS_Shape& stock,
    const TopoDS_Shape& obstacle, double tolerance)
{
    // Both operations use the same untouched inputs. Share the intersection
    // data while retaining the volume test that leaves a tangent joint alone.
    NCollection_List<TopoDS_Shape> arguments;
    arguments.Append(stock);
    arguments.Append(obstacle);
    BOPAlgo_PaveFiller intersections;
    intersections.SetArguments(arguments);
    intersections.SetNonDestructive(true);
    intersections.SetRunParallel(true);
    intersections.Perform();
    if (!intersections.HasErrors()) {
        BRepAlgoAPI_Common common(intersections);
        if (Perform(common, stock, obstacle)) {
            if (!HasOverlapVolume(common.Shape(), tolerance)) return stock;
            BRepAlgoAPI_Cut cut(intersections);
            if (Perform(cut, stock, obstacle)) return cut.Shape();
        }
    }
    // A failed shared calculation can still use independent Boolean passes.
    if (!OverlapsSolid(stock, obstacle, tolerance)) return stock;
    BRepAlgoAPI_Cut cut;
    if (!Perform(cut, stock, obstacle)) return {};
    return cut.Shape();
}

TopoDS_Shape FacesOf(const TopoDS_Shape& shape)
{
    BRep_Builder builder;
    TopoDS_Compound faces;
    builder.MakeCompound(faces);
    NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> mapped;
    TopExp::MapShapes(shape, TopAbs_FACE, mapped);
    for (int i = 1; i <= mapped.Extent(); ++i) builder.Add(faces, mapped(i));
    return faces;
}

std::optional<StoppedShape> TrimOccupiedPlanarStart(const TopoDS_Shape& stock, const TopoDS_Shape& source,
    const gp_Vec& travel, const std::vector<ContactStopTarget>& targets, double tolerance) try
{
    TopExp_Explorer faces(source, TopAbs_FACE);
    if (!faces.More()) return {};
    const auto start = TopoDS::Face(faces.Current());
    faces.Next();
    if (faces.More() || BRepAdaptor_Surface(start).GetType() != GeomAbs_Plane || travel.Magnitude() <= tolerance) return {};

    Bnd_Box startBounds;
    BRepBndLib::Add(start, startBounds, false);
    // Extend the columns beyond both stock caps to keep the cutter caps clear of the stock boundary.
    const auto extension = travel.Normalized() * std::max(16. * tolerance, .001);
    gp_Trsf upstream;
    upstream.SetTranslation(-extension);
    StoppedShape result{stock};
    for (const auto& target : targets) {
        if (target.face) continue;
        TopoDS_Shape obstacle;
        if (!LookupShape(target.shape, obstacle)) return {};
        const auto solid = OnlySolid(obstacle);
        if (!solid) continue;
        Bnd_Box bounds;
        BRepBndLib::Add(*solid, bounds, false);
        if (startBounds.IsOut(bounds)) continue;

        BRepAlgoAPI_Common common;
        if (!Perform(common, start, *solid)) return {};
        if (Area(common.Shape()) <= tolerance * tolerance) continue;
        // A boundary touching the starting plane is handled by the regular contact path.
        BRepAlgoAPI_Cut interior;
        if (!Perform(interior, common.Shape(), FacesOf(*solid))) return {};
        if (Area(interior.Shape()) <= tolerance * tolerance) continue;
        for (TopExp_Explorer patch(interior.Shape(), TopAbs_FACE); patch.More(); patch.Next()) {
            const auto face = TopoDS::Face(patch.Current().Moved(TopLoc_Location(upstream)));
            if (!CutLinearShadow(result.shape, face, travel + 2. * extension, tolerance)) return {};
        }
        result.changed = true;
        AddContactOwner(result.contactOwners, target.owner);
    }
    if (!result.changed || !OnlySolid(result.shape) || !BRepCheck_Analyzer(result.shape).IsValid()) return {};
    return result;
} catch (const Standard_Failure&) {
    return {};
}

} // namespace kachakacha::v2::kernel::detail
#endif
