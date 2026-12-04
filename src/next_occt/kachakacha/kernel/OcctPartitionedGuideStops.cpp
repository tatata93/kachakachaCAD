#include "kachakacha/kernel/OcctContactStopDetail.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctSolidExport.h"

#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepGProp.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <Bnd_Box.hxx>
#include <GProp_GProps.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Standard_Failure.hxx>
#include <TopExp_Explorer.hxx>
#include <TopLoc_Location.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Solid.hxx>
#include <gp_Ax3.hxx>
#include <gp_Pnt.hxx>
#include <gp_Trsf.hxx>
#include <gp_Vec.hxx>

#include <algorithm>
#include <cmath>
#include <utility>

namespace kachakacha::v2::kernel::detail {

double Area(const TopoDS_Shape& shape)
{
    GProp_GProps properties;
    BRepGProp::SurfaceProperties(shape, properties, true);
    return properties.Mass();
}

std::optional<TopoDS_Solid> OnlySolid(const TopoDS_Shape& shape)
{
    TopExp_Explorer solids(shape, TopAbs_SOLID);
    if (!solids.More()) return {};
    const auto solid = TopoDS::Solid(solids.Current());
    solids.Next();
    return solids.More() ? std::nullopt : std::optional(solid);
}

void AddContactOwner(std::vector<base::EntityId>& owners, base::EntityId owner)
{
    if (!owner.IsNil() && std::find(owners.begin(), owners.end(), owner) == owners.end()) owners.push_back(owner);
}

Bnd_Box ContactBoundsInFrame(const TopoDS_Shape& shape, const TopLoc_Location& frame)
{
    Bnd_Box bounds;
    try {
        // Use native geometry and its tolerances. A mesh at a shallow angle
        // can miss a bulge, while world-axis boxes can overlap an opposite cap.
        BRepBndLib::AddOptimal(shape.Moved(frame), bounds, false, true);
    } catch (const Standard_Failure&) { bounds.SetWhole(); }
    if (bounds.IsVoid()) bounds.SetWhole();
    return bounds;
}

std::optional<StoppedShape> TryPartitionedGuideStops(const TopoDS_Shape& stock, const TopoDS_Shape& source,
    const Bnd_Box& stockRange, const gp_Vec& travel, const std::vector<ContactStopTarget>& targets,
    double tolerance) try
{
    if (targets.empty() || source.IsNull() || source.ShapeType() != TopAbs_FACE ||
        BRepAdaptor_Surface(TopoDS::Face(source)).GetType() != GeomAbs_Plane) return {};

    struct Guide {
        TopoDS_Face face;
        base::EntityId owner;
    };
    std::vector<Guide> guides;
    guides.reserve(targets.size());
    for (const auto& target : targets) {
        TopoDS_Shape shape;
        if (!LookupShape(target.shape, shape)) return {};
        Bnd_Box targetRange;
        BRepBndLib::Add(shape, targetRange, false);
        // Auto detection lists every visible shape. A disjoint shape cannot
        // intersect the stock, regardless of its surface type.
        if (stockRange.IsOut(targetRange)) continue;
        // A 3D pick carries face index zero for the same standalone face
        // that the tree supplies as a whole entity.
        if (target.face.value_or(0) != 0 || shape.ShapeType() != TopAbs_FACE) return {};
        auto guide = TopoDS::Face(shape);
        const BRepAdaptor_Surface surface(guide);
        if (surface.GetType() != GeomAbs_BSplineSurface) return {};
        const auto spline = surface.BSpline();
        if (spline->NbUKnots() <= 2 && spline->NbVKnots() <= 2) return {};
        guide.Orientation(TopAbs_FORWARD);
        guides.push_back({std::move(guide), target.owner});
    }

    if (guides.empty()) return {};
    gp_Trsf frame;
    frame.SetTransformation(gp_Ax3(gp_Pnt(0,0,0), gp_Dir(travel)));
    const auto localStock = BRepBuilderAPI_Transform(stock, frame, true, false).Shape();
    Bnd_Box bounds;
    BRepBndLib::AddOptimal(localStock, bounds, false, false);
    if (bounds.IsVoid() || bounds.IsOpen()) return {};
    double x0, y0, z0, x1, y1, z1;
    bounds.Get(x0, y0, z0, x1, y1, z1);
    for (const auto& guide : guides) {
        const auto reach = ContactBoundsInFrame(guide.face, TopLoc_Location(frame));
        if (reach.IsOpen() || reach.IsOut(bounds) ||
            reach.GetZMin() > z0 + tolerance || reach.GetZMax() < z1 - tolerance) return {};
    }

    const auto cutSections = [&](int sectionCount, double offset = 0.) -> std::optional<StoppedShape> {
        const auto inverse = frame.Inverted();
        std::vector<TopoDS_Shape> sections;
        sections.reserve(static_cast<std::size_t>(sectionCount));
        const double margin = std::max(z1-z0, 4*tolerance);
        const auto level = [&](int index) {
            if (index == 0) return z0;
            if (index == sectionCount) return z1;
            return std::lerp(z0, z1, (index + offset) / sectionCount);
        };
        for (int i = 0; i < sectionCount; ++i) {
            const auto slab = BRepPrimAPI_MakeBox(gp_Pnt(x0-margin, y0-margin, level(i)),
                gp_Pnt(x1+margin, y1+margin, level(i + 1))).Shape();
            sections.push_back(BRepBuilderAPI_Transform(slab, inverse, true, false).Shape());
        }

        StoppedShape result;
        NCollection_List<TopoDS_Shape> cutters;
        for (const auto& guide : guides) {
            const auto previousCount = cutters.Size();
            for (const auto& slab : sections) {
                BRepAlgoAPI_Common clipped;
                if (!Perform(clipped, guide.face, slab)) return {};
                for (TopExp_Explorer faces(clipped.Shape(), TopAbs_FACE); faces.More(); faces.Next()) {
                    if (!AppendGuideShadowCutters(stock, TopoDS::Face(faces.Current()), travel, tolerance, cutters))
                        return {};
                }
            }
            if (cutters.Size() != previousCount) AddContactOwner(result.contactOwners, guide.owner);
        }
        if (cutters.IsEmpty()) return {};

        // All intersection patches come from the untouched stock. Cutting them
        // together avoids losing a narrow contact when another guide alters the
        // stock boundary first.
        NCollection_List<TopoDS_Shape> object;
        object.Append(stock);
        BRepAlgoAPI_Cut cut;
        cut.SetArguments(object);
        cut.SetTools(cutters);
        cut.SetNonDestructive(true);
        cut.SetRunParallel(true);
        cut.Build();
        if (!cut.IsDone() || cut.HasErrors()) return {};
        const auto solid = OnlySolid(cut.Shape());
        if (!solid) return {};
        const ShapeGuard handle{StoreShape(*solid)};
        const auto checked = CheckSolidForExport(handle.handle, tolerance);
        if (!checked.HasValue() || !checked.Value().Ok()) return {};
        GProp_GProps nominalVolume;
        BRepGProp::VolumeProperties(stock, nominalVolume);
        if (nominalVolume.Mass() - checked.Value().volumeMm3 <= tolerance*tolerance*tolerance) return {};
        BRepAlgoAPI_Cut lostStart;
        if (!Perform(lostStart, source, *solid) || Area(lostStart.Shape()) > tolerance*tolerance) return {};

        result.shape = *solid;
        result.changed = true;
        result.verifiedVolumeMm3 = checked.Value().volumeMm3;
        return result;
    };
    if (auto result = cutSections(4)) return result;
    // A narrower interval can avoid imprints at a coincident guide boundary.
    if (auto result = cutSections(8)) return result;
    // The quarter and eighth divisions share cut positions. Try an offset
    // partition to keep the clipping faces away from the same junctions.
    return cutSections(3, .25);
} catch (const Standard_Failure&) {
    return {};
}

} // namespace kachakacha::v2::kernel::detail
#endif
