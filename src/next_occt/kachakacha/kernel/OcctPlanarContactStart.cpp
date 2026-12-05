#include "kachakacha/kernel/OcctContactStopDetail.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctShapeCache.h"

#include <BOPAlgo_PaveFiller.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepBndLib.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepGProp.hxx>
#include <BRep_Builder.hxx>
#include <Bnd_Box.hxx>
#include <GProp_GProps.hxx>
#include <NCollection_IndexedMap.hxx>
#include <Standard_Failure.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Shape.hxx>
#include <TopTools_ShapeMapHasher.hxx>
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
} // namespace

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
