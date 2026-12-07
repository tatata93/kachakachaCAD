#include "kachakacha/kernel/OcctContactStopDetail.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctSolidExport.h"

#include <BOPAlgo_PaveFiller.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepGProp.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepTools.hxx>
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
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <gp_Lin.hxx>
#include <gp_Pln.hxx>
#include <gp_Pnt2d.hxx>
#include <gp_Trsf.hxx>
#include <gp_Vec.hxx>

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>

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
    bool exteriorOnStart = false;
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
    const gp_Vec& travel, double tolerance, bool allowStandalone)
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
            else {
                ++use.exterior;
                use.exteriorOnStart |= onStart;
            }
        }
    }

    std::vector<ContactSegment> uprights;
    std::vector<ContactSegment> atStart;
    std::vector<ContactSegment> standalone;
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
                && IsStraightContactSegment(curve,a,b,tolerance)) {
                atStart.emplace_back(a,b);
                if (allowStandalone && !use.exteriorOnStart) standalone.emplace_back(a,b);
            }
        } else {
            if (curve.GetType() != GeomAbs_Line
                || !curve.Line().Direction().IsParallel(advance, Precision::Angular())) return {};
            const auto upright = start.Distance(a) <= start.Distance(b) ? ContactSegment{a,b} : ContactSegment{b,a};
            if (start.Distance(upright.first) > tolerance) return {};
            uprights.push_back(upright);
        }
    }
    if (uprights.empty()) {
        if (!standalone.empty()) return ContactRelief{std::move(standalone),0};
        return {};
    }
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

bool HasFullHeightContactJunctions(const ContactRelief& relief, double height, double tolerance)
{
    const auto uprights = std::span{relief.axes}.first(relief.uprightCount);
    return uprights.size() > 1 && std::all_of(uprights.begin(), uprights.end(), [&](const auto& segment) {
        return std::abs(segment.first.Distance(segment.second) - height) <= tolerance;
    });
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

bool RelieveStandalonePlanarStart(StoppedShape& stopped, const TopoDS_Shape& stock,
    const gp_Vec& travel, double tolerance)
try {
    if (!stopped.changed || stopped.relievedJunction || !OnlySolid(stopped.shape)) return false;
    TopoDS_Face entrance;
    const gp_Dir advance(travel);
    for (TopExp_Explorer faces(stock,TopAbs_FACE); faces.More(); faces.Next()) {
        const auto face = TopoDS::Face(faces.Current());
        const BRepAdaptor_Surface surface(face);
        if (surface.GetType() != GeomAbs_Plane) continue;
        const auto plane = surface.Plane();
        auto normal = gp_Vec(plane.XAxis().Direction()).Crossed(gp_Vec(plane.YAxis().Direction()));
        if (face.Orientation() == TopAbs_REVERSED) normal.Reverse();
        if (!gp_Dir(normal).IsOpposite(advance,Precision::Angular())) continue;
        if (!entrance.IsNull()) return false;
        entrance = face;
    }
    if (entrance.IsNull()) return false;
    const auto seams = FindContactRelief(stopped.shape, entrance, travel, tolerance, true);
    if (!seams || seams->uprightCount != 0) return false;
    const auto relieved = CutContactRelief(stopped.shape,seams->axes,tolerance,0.);
    if (!relieved) return false;
    const ShapeGuard guard{StoreShape(*relieved)};
    const auto check = CheckSolidForExport(guard.handle,tolerance);
    if (!check.HasValue() || !check.Value().Ok()) return false;
    stopped.shape = *relieved;
    stopped.relievedJunction = true;
    stopped.verifiedVolumeMm3 = check.Value().volumeMm3;
    return true;
} catch (const Standard_Failure&) {
    return false;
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

namespace {
struct OccupiedStart {
    NCollection_List<TopoDS_Shape> patches;
    std::vector<base::EntityId> owners;
};

std::optional<OccupiedStart> CollectOccupiedStart(const TopoDS_Face& start,
    const std::vector<ContactStopTarget>& targets, double tolerance)
{
    Bnd_Box startBounds;
    BRepBndLib::Add(start, startBounds, false);
    OccupiedStart result;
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
        for (TopExp_Explorer patch(interior.Shape(), TopAbs_FACE); patch.More(); patch.Next())
            result.patches.Append(patch.Current());
        AddContactOwner(result.owners, target.owner);
    }
    return result;
}

std::optional<TopoDS_Shape> RemovePlanarPatches(const TopoDS_Face& start,
    const NCollection_List<TopoDS_Shape>& patches)
{
    NCollection_List<TopoDS_Shape> arguments;
    arguments.Append(start);
    BRepAlgoAPI_Cut cut;
    cut.SetArguments(arguments);
    cut.SetTools(patches);
    cut.SetNonDestructive(true);
    cut.SetRunParallel(true);
    cut.Build();
    if (!cut.IsDone() || cut.HasErrors() || !BRepCheck_Analyzer(cut.Shape()).IsValid()) return {};
    return cut.Shape();
}

struct PlanarPartition {
    std::vector<TopoDS_Face> faces;
    std::vector<std::size_t> groups;
    std::size_t batchedFaceCount = 0;
};

std::optional<PlanarPartition> SeparatedStartFaces(
    const TopoDS_Shape& first, const TopoDS_Shape& second, double tolerance)
{
    PlanarPartition result;
    auto& [faces,groups,batchedFaceCount]=result;
    for (TopExp_Explorer f(first,TopAbs_FACE); f.More(); f.Next()) faces.push_back(TopoDS::Face(f.Current()));
    batchedFaceCount=faces.size();
    for (TopExp_Explorer f(second,TopAbs_FACE); f.More(); f.Next()) faces.push_back(TopoDS::Face(f.Current()));
    if (faces.size()>32 || batchedFaceCount==0 || faces.size()==batchedFaceCount) return {};
    groups.resize(faces.size());
    std::iota(groups.begin(),groups.end(),0);
    const double clearance=std::max(2*kContactJunctionReliefMm,64*tolerance);
    std::vector<Bnd_Box> bounds(faces.size());
    for (std::size_t i=0; i<faces.size(); ++i)
        BRepBndLib::Add(faces[i],bounds[i],false);
    // Treat the union of both Boolean results as potentially connected.
    // Close or uncertain face pairs must not support an early rejection.
    for (std::size_t i=1; i<faces.size(); ++i) {
        auto expanded=bounds[i];
        // Keep the shape tolerances already included by Add.
        expanded.Enlarge(expanded.GetGap()+clearance);
        const bool bounded=!expanded.IsVoid() && !expanded.IsOpen();
        for (std::size_t j=0; j<i; ++j) {
            if (groups[i]==groups[j]) continue;
            if (bounded && !bounds[j].IsVoid() && !bounds[j].IsOpen() && expanded.IsOut(bounds[j])) continue;
            const BRepExtrema_DistShapeShape distance(faces[i],faces[j]);
            if (distance.IsDone() && distance.Value()>clearance) continue;
            const auto old=groups[i];
            std::replace(groups.begin(),groups.end(),old,groups[j]);
        }
    }
    return result;
}

bool ContainsPlanarProbe(const TopoDS_Face& probe,const TopoDS_Shape& region,double tolerance)
{
    BRepAlgoAPI_Cut outside;
    return Perform(outside,probe,region) && Area(outside.Shape())<=tolerance*tolerance;
}

bool HasSurvivingProbe(const TopoDS_Face& face, const TopoDS_Shape& other,
    double tolerance, const std::function<bool(const TopoDS_Face&)>& keepsProbe)
{
    const auto plane=BRepAdaptor_Surface(face).Plane();
    double u0,u1,v0,v1;
    BRepTools::UVBounds(face,u0,u1,v0,v1);
    const double half=std::min(.02,std::min(u1-u0,v1-v0)/20.);
    if (half<=8*tolerance) return false;
    constexpr unsigned samples=9;
    unsigned inspected=0;
    for (unsigned at=0; at<samples*samples && inspected<3; ++at) {
        const auto u=std::lerp(u0,u1,(at%samples+.5)/samples);
        const auto v=std::lerp(v0,v1,(at/samples+.5)/samples);
        if (BRepClass_FaceClassifier(face,gp_Pnt2d(u,v),tolerance).State()!=TopAbs_IN) continue;
        const auto probe=BRepBuilderAPI_MakeFace(plane,u-half,u+half,v-half,v+half).Face();
        if (!ContainsPlanarProbe(probe,face,tolerance) || !ContainsPlanarProbe(probe,other,tolerance)) continue;
        ++inspected;
        if (keepsProbe(probe)) return true;
    }
    return false;
}
} // namespace

std::optional<std::vector<base::EntityId>> FindDisconnectedPlanarStart(
    const TopoDS_Shape& source, const std::vector<ContactStopTarget>& targets, double tolerance,
    const std::function<bool(const TopoDS_Face&)>& keepsProbe) try
{
    // Use the ordinary, cheaper path for small sets.
    if (source.ShapeType()!=TopAbs_FACE || targets.size()<8) return {};
    const auto start=TopoDS::Face(source);
    if (BRepAdaptor_Surface(start).GetType()!=GeomAbs_Plane) return {};
    const auto occupied=CollectOccupiedStart(start,targets,tolerance);
    if (!occupied || occupied->owners.size()<4) return {};
    const auto batched=RemovePlanarPatches(start,occupied->patches);
    if (!batched) return {};
    TopoDS_Shape sequential=start;
    for (const auto& patch : occupied->patches) {
        BRepAlgoAPI_Cut cut;
        if (!Perform(cut,sequential,patch)) return {};
        sequential=cut.Shape();
    }
    if (!BRepCheck_Analyzer(sequential).IsValid()) return {};
    const auto partitions=SeparatedStartFaces(*batched,sequential,tolerance);
    if (!partitions) return {};
    const auto& [faces,groups,batchedFaceCount]=*partitions;
    if (std::all_of(groups.begin(),groups.end(),[&](auto group) { return group==groups.front(); })) return {};
    // Material stays above the remaining start regions under first-contact
    // semantics. Confirm that two separated regions both retain material.
    std::optional<std::size_t> surviving;
    for (std::size_t i=0; i<batchedFaceCount; ++i) {
        if (surviving && groups[i]==*surviving) continue;
        if (!HasSurvivingProbe(faces[i],sequential,tolerance,keepsProbe)) continue;
        if (surviving) return occupied->owners;
        surviving=groups[i];
    }
    return {};
} catch (const Standard_Failure&) {
    return {};
}

std::optional<StoppedShape> TrimOccupiedPlanarStart(const TopoDS_Shape& stock, const TopoDS_Shape& source,
    const gp_Vec& travel, const std::vector<ContactStopTarget>& targets, double tolerance) try
{
    TopExp_Explorer faces(source, TopAbs_FACE);
    if (!faces.More()) return {};
    const auto start = TopoDS::Face(faces.Current());
    faces.Next();
    if (faces.More() || BRepAdaptor_Surface(start).GetType() != GeomAbs_Plane || travel.Magnitude() <= tolerance) return {};

    auto occupied=CollectOccupiedStart(start,targets,tolerance);
    if (!occupied || occupied->patches.IsEmpty()) return {};
    // Extend the columns beyond both stock caps to keep the cutter caps clear of the stock boundary.
    const auto extension = travel.Normalized() * std::max(16. * tolerance, .001);
    gp_Trsf upstream;
    upstream.SetTranslation(-extension);
    StoppedShape result{stock,true};
    for (const auto& patch : occupied->patches) {
        const auto face=TopoDS::Face(patch.Moved(TopLoc_Location(upstream)));
        if (!CutLinearShadow(result.shape,face,travel+2.*extension,tolerance)) return {};
    }
    result.contactOwners=std::move(occupied->owners);
    if (!OnlySolid(result.shape) || !BRepCheck_Analyzer(result.shape).IsValid()) return {};
    return result;
} catch (const Standard_Failure&) {
    return {};
}

bool HasPlanarInteriorDisk(const TopoDS_Shape& solid, const TopoDS_Face& face, double tolerance)
try {
    const BRepAdaptor_Surface support(face);
    if (support.GetType() != GeomAbs_Plane) return false;

    const double margin = 4 * std::max(tolerance, Precision::Confusion());
    double u0, u1, v0, v1;
    BRepTools::UVBounds(face, u0, u1, v0, v1);
    if (!(std::isfinite(u0) && std::isfinite(u1) && std::isfinite(v0) && std::isfinite(v1))
        || std::min(u1 - u0, v1 - v0) <= 2 * margin) return false;

    const auto boundary = FacesOf(solid);
    BRepClass3d_SolidClassifier material(solid);
    Bnd_Box bounds;
    BRepBndLib::Add(solid, bounds, false);
    TopoDS_Compound trim;
    BRep_Builder builder;
    builder.MakeCompound(trim);
    for (TopExp_Explorer edges(face, TopAbs_EDGE); edges.More(); edges.Next())
        builder.Add(trim, edges.Current());

    constexpr std::array fractions{.5, .25, .75, .1, .9};
    for (const double v : fractions) for (const double u : fractions) {
        const gp_Pnt2d uv(std::lerp(u0, u1, u), std::lerp(v0, v1, v));
        const auto point = support.Value(uv.X(), uv.Y());
        if (bounds.IsOut(point)
            || BRepClass_FaceClassifier(face, uv, Precision::PConfusion()).State() != TopAbs_IN) continue;
        material.Perform(point, tolerance);
        if (material.State() != TopAbs_IN) continue;
        const auto vertex = BRepBuilderAPI_MakeVertex(point).Vertex();
        const BRepExtrema_DistShapeShape toTrim(vertex, trim);
        if (!toTrim.IsDone() || toTrim.Value() <= margin) continue;
        const BRepExtrema_DistShapeShape toBoundary(vertex, boundary);
        if (toBoundary.IsDone() && toBoundary.Value() > margin) return true;
    }
    return false;
} catch (const Standard_Failure&) {
    return false;
}

} // namespace kachakacha::v2::kernel::detail
#endif
