#include "kachakacha/kernel/OcctContactBandContours.h"
#include "kachakacha/kernel/OcctContactStopDetail.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctSolidExport.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepAlgoAPI_Splitter.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepLib_CheckCurveOnSurface.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepTools.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <ElSLib.hxx>
#include <Geom_BSplineSurface.hxx>
#include <IntCurvesFace_ShapeIntersector.hxx>
#include <Precision.hxx>
#include <ShapeFix_ShapeTolerance.hxx>
#include <Standard_Failure.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Vertex.hxx>
#include <gp_Lin.hxx>
#include <gp_Pln.hxx>
#include <gp_Trsf.hxx>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <optional>
#include <vector>

namespace kachakacha::v2::kernel::detail {
namespace {

using Shapes = NCollection_List<TopoDS_Shape>;

gp_Vec MidNormal(const TopoDS_Face& source)
{
    const BRepAdaptor_Surface surface(source);
    gp_Pnt p;
    gp_Vec u, v;
    surface.D1(std::midpoint(surface.FirstUParameter(), surface.LastUParameter()),
               std::midpoint(surface.FirstVParameter(), surface.LastVParameter()), p, u, v);
    auto normal = u.Crossed(v);
    if (normal.SquareMagnitude() <= Precision::SquareConfusion()) return {};
    normal.Normalize();
    return source.Orientation() == TopAbs_REVERSED ? normal.Reversed() : normal;
}

gp_Vec PlaneAxis(const TopoDS_Face& source, const gp_Pln& plane)
{
    const gp_Vec axis(plane.Axis().Direction());
    return axis.Dot(MidNormal(source)) < 0 ? axis.Reversed() : axis;
}

} // namespace

TopoDS_Shape TightenContactTolerances(TopoDS_Shape shape)
{
    NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> edges, vertices;
    TopExp::MapShapes(shape, TopAbs_EDGE, edges);
    TopExp::MapShapes(shape, TopAbs_VERTEX, vertices);
    std::vector<double> requiredEdge(edges.Extent(), 1.e-7), requiredVertex(vertices.Extent(), 1.e-7);
    for (TopExp_Explorer iteration(shape, TopAbs_FACE); iteration.More(); iteration.Next()) {
        const auto face = TopoDS::Face(iteration.Current());
        for (TopExp_Explorer child(face, TopAbs_EDGE); child.More(); child.Next()) {
            const auto edge = TopoDS::Edge(child.Current());
            auto& value = requiredEdge[edges.FindIndex(edge) - 1];
            if (BRep_Tool::Degenerated(edge) || !BRep_Tool::SameParameter(edge) || !BRep_Tool::SameRange(edge)) {
                value = std::max(value, BRep_Tool::Tolerance(edge));
                continue;
            }
            BRepLib_CheckCurveOnSurface check(edge, face);
            check.Perform();
            if (!check.IsDone() || !std::isfinite(check.MaxDistance()))
                value = std::max(value, BRep_Tool::Tolerance(edge));
            else
                value = std::max(value, 1.05 * check.MaxDistance() + 1.e-9);
        }
    }
    ShapeFix_ShapeTolerance setter;
    for (int i = 1; i <= edges.Extent(); ++i) {
        const auto edge = TopoDS::Edge(edges.FindKey(i).Oriented(TopAbs_FORWARD));
        const auto required = requiredEdge[i - 1];
        if (!BRep_Tool::Degenerated(edge)) {
            const BRepAdaptor_Curve curve(edge);
            TopoDS_Vertex a, b;
            TopExp::Vertices(edge, a, b);
            for (const auto& [vertex, parameter] :
                 {std::pair{a, curve.FirstParameter()}, std::pair{b, curve.LastParameter()}}) {
                if (vertex.IsNull()) continue;
                auto& vertexTolerance = requiredVertex[vertices.FindIndex(vertex) - 1];
                const double gap = curve.Value(parameter).Distance(BRep_Tool::Pnt(vertex));
                vertexTolerance = std::max(vertexTolerance, required + 1.05 * gap);
            }
        } else {
            for (TopExp_Explorer it(edge, TopAbs_VERTEX); it.More(); it.Next()) {
                const auto vertex = TopoDS::Vertex(it.Current());
                auto& vertexTolerance = requiredVertex[vertices.FindIndex(vertex) - 1];
                vertexTolerance = std::max(vertexTolerance, BRep_Tool::Tolerance(vertex));
            }
        }
        if (required < BRep_Tool::Tolerance(edge)) setter.SetTolerance(edge, required, TopAbs_EDGE);
    }
    for (int i = 1; i <= vertices.Extent(); ++i) {
        const auto vertex = TopoDS::Vertex(vertices.FindKey(i));
        if (requiredVertex[i - 1] < BRep_Tool::Tolerance(vertex))
            setter.SetTolerance(vertex, requiredVertex[i - 1], TopAbs_VERTEX);
    }
    return shape;
}

namespace {

enum class CapZone { Approach, Coincident, Behind, Uncertain };

std::optional<double> BoundPatchSlope(const TopoDS_Face& source, const TopoDS_Face& stop, const gp_Vec& axis,
                                      double depth, double broadSlope, double modelTolerance)
{
    const auto plane = BRepAdaptor_Surface(stop).Plane();
    gp_Trsf local;
    local.SetTransformation(plane.Position());
    Bnd_Box bounds;
    BRepBndLib::AddOptimal(stop.Moved(TopLoc_Location(local)), bounds, false, false);
    if (bounds.IsVoid() || bounds.IsOpen()) return {};
    const double padding = depth * broadSlope + modelTolerance;
    const double h = depth / 10.;
    const auto box = BRepPrimAPI_MakeBox(gp_Pnt(bounds.GetXMin() - padding, bounds.GetYMin() - padding, -h),
                                         gp_Pnt(bounds.GetXMax() + padding, bounds.GetYMax() + padding, h))
                         .Shape()
                         .Moved(TopLoc_Location(local.Inverted()));
    BRepAlgoAPI_Common intersection;
    if (!detail::Perform(intersection, source, box)) return {};
    std::optional<double> result;
    for (TopExp_Explorer it(intersection.Shape(), TopAbs_FACE); it.More(); it.Next()) {
        const auto face = TopoDS::Face(it.Current());
        auto slope = detail::ContactNormalConeSlope(face, axis);
        if (!slope) slope = detail::ContactNormalConeSlope(face, axis.Reversed());
        if (!slope) return {};
        result = std::max(result.value_or(0.), *slope);
    }
    return result;
}

CapZone LocateCap(const TopoDS_Face& cap, const TopoDS_Face& source, const gp_Vec& axis, double reach,
                  double modelTolerance)
{
    const BRepAdaptor_Surface surface(cap);
    IntCurvesFace_ShapeIntersector sourceHits;
    sourceHits.Load(source, 1.e-9);
    double u0, u1, v0, v1;
    BRepTools::UVBounds(cap, u0, u1, v0, v1);
    std::optional<CapZone> zone;
    for (int i = 0; i < 41; ++i)
        for (int j = 0; j < 41; ++j) {
            const double u = std::lerp(u0, u1, (i + .5) / 41.), v = std::lerp(v0, v1, (j + .5) / 41.);
            if (BRepClass_FaceClassifier(cap, gp_Pnt2d(u, v), 1.e-9).State() != TopAbs_IN) continue;
            sourceHits.Perform(gp_Lin(surface.Value(u, v), gp_Dir(axis)), -reach, reach);
            if (!sourceHits.IsDone() || sourceHits.NbPnt() != 1) return CapZone::Uncertain;
            const double h = sourceHits.WParameter(1);
            if (std::abs(h) <= 1.e-9 || std::abs(h + modelTolerance) <= 1.e-9) continue;
            const auto classified = h < -modelTolerance ? CapZone::Approach
                                    : h < 0             ? CapZone::Coincident
                                                        : CapZone::Behind;
            if (zone && classified != *zone) return CapZone::Uncertain;
            zone = classified;
        }
    return zone.value_or(CapZone::Uncertain);
}

TopoDS_Face FindNearStartPlane(const TopoDS_Face& source, const std::vector<ContactStopTarget>& targets, double depth,
                               double modelTolerance)
{
    const auto support = occ::handle<Geom_BSplineSurface>::DownCast(BRep_Tool::Surface(source));
    if (support.IsNull()) return {};
    const double localLimit = std::sqrt(depth * modelTolerance);
    TopoDS_Face selected;
    for (const auto& target : targets) {
        TopoDS_Shape sheet;
        if (target.face || !LookupShape(target.shape, sheet)) continue;
        TopExp_Explorer sheetFaces(sheet, TopAbs_FACE);
        if (!sheetFaces.More()) continue;
        const auto face = TopoDS::Face(sheetFaces.Current());
        sheetFaces.Next();
        if (sheetFaces.More()) continue;
        const BRepAdaptor_Surface contact(face);
        if (contact.GetType() != GeomAbs_Plane) continue;
        const auto plane = contact.Plane();
        const auto axis = gp_Vec(plane.Axis().Direction());
        double low = localLimit, high = -localLimit;
        for (int u = 1; u <= support->NbUPoles(); ++u)
            for (int v = 1; v <= support->NbVPoles(); ++v) {
                const double height = gp_Vec(plane.Location(), support->Pole(u, v)).Dot(axis);
                low = std::min(low, height);
                high = std::max(high, height);
            }
        if (low >= -modelTolerance || high <= modelTolerance || std::max(-low, high) > localLimit) continue;
        if (!selected.IsNull()) return {};
        selected = face;
    }
    return selected;
}

struct ContactBand {
    TopoDS_Shape cutter;
    gp_Vec planeDirection;
    double deviationMm;
};

std::optional<ContactBand> MakeBand(const TopoDS_Face& source, const TopoDS_Face& stop, double signedThickness,
                                    double modelTolerance)
{
    const double depth = std::abs(signedThickness);
    const bool outward = signedThickness > 0.;
    const auto plane = BRepAdaptor_Surface(stop).Plane();
    const auto axis = PlaneAxis(source, plane) * (outward ? 1. : -1.);
    const auto support = occ::handle<Geom_BSplineSurface>::DownCast(BRep_Tool::Surface(source));
    if (support.IsNull()) return {};
    double nearest = 1., farthest = -1.;
    for (int u = 1; u <= support->NbUPoles(); ++u)
        for (int v = 1; v <= support->NbVPoles(); ++v) {
            const auto height = gp_Vec(plane.Location(), support->Pole(u, v)).Dot(axis);
            nearest = std::min(nearest, height);
            farthest = std::max(farthest, height);
        }
    auto slope = detail::ContactNormalConeSlope(source, axis);
    if (!slope) slope = detail::ContactNormalConeSlope(source, axis.Reversed());
    if (slope && depth * *slope > kContactJunctionReliefMm) {
        const auto local = BoundPatchSlope(source, stop, axis, depth, *slope, modelTolerance);
        if (local) slope = local;
    }
    if (nearest >= -modelTolerance || farthest <= modelTolerance ||
        std::max(-nearest, farthest) > std::sqrt(depth * modelTolerance) || !slope)
        return {};

    const double reach = depth * (10. / 3.), setback = depth / 30.;
    BRepPrimAPI_MakePrism column(stop.Oriented(TopAbs_FORWARD), axis * reach, true);
    if (!column.IsDone()) return {};
    Shapes splitters, subjects;
    subjects.Append(column.Shape());
    const double drift = depth * *slope;
    if (drift > kContactJunctionReliefMm) return {};
    for (const auto height : {0., modelTolerance}) {
        const auto contours =
            ContactBandContours(source, stop, axis, height, kContactJunctionReliefMm + drift, modelTolerance);
        if (contours.IsNull()) return {};
        for (TopExp_Explorer it(contours, TopAbs_EDGE); it.More(); it.Next()) {
            const auto edge = TopoDS::Edge(it.Current());
            const BRepAdaptor_Curve path(edge);
            bool crosses = false;
            for (int i = 0; i <= 400; ++i) {
                const auto point = path.Value(std::lerp(path.FirstParameter(), path.LastParameter(), i / 400.));
                double u, v;
                ElSLib::Parameters(plane, point, u, v);
                crosses |= BRepClass_FaceClassifier(stop, gp_Pnt2d(u, v), 1.e-8).State() == TopAbs_IN;
            }
            if (!crosses) continue;
            gp_Trsf shift;
            shift.SetTranslation(axis * (-reach / 2.));
            BRepPrimAPI_MakePrism wall(edge.Moved(TopLoc_Location(shift)), axis * (2. * reach), true);
            if (!wall.IsDone()) return {};
            splitters.Append(wall.Shape());
        }
    }
    if (splitters.IsEmpty()) return {};
    BRepAlgoAPI_Splitter split;
    split.SetArguments(subjects);
    split.SetTools(splitters);
    split.SetNonDestructive(true);
    split.SetRunParallel(true);
    split.Build();
    if (!split.IsDone() || split.HasErrors()) return {};

    Shapes full, fromSource;
    for (TopExp_Explorer it(split.Shape(), TopAbs_FACE); it.More(); it.Next()) {
        const auto face = TopoDS::Face(it.Current());
        const BRepAdaptor_Surface surface(face);
        if (surface.GetType() != GeomAbs_Plane || !surface.Plane().Axis().Direction().IsParallel(gp_Dir(axis), 1.e-8) ||
            plane.Distance(surface.Plane().Location()) > 1.e-8)
            continue;
        const auto zone = LocateCap(face, source, axis, depth / 100., modelTolerance);
        if (zone == CapZone::Uncertain) return {};
        if (zone == CapZone::Behind) continue;
        const double retreat = zone == CapZone::Coincident ? setback : 0.;
        gp_Trsf shift;
        shift.SetTranslation(axis * (-retreat));
        BRepPrimAPI_MakePrism volume(face.Oriented(TopAbs_FORWARD).Moved(TopLoc_Location(shift)),
                                     axis * (reach + retreat), true);
        if (!volume.IsDone()) return {};
        (zone == CapZone::Coincident ? fromSource : full).Append(volume.Shape());
    }
    if (full.IsEmpty() || fromSource.IsEmpty()) return {};
    BRepAlgoAPI_Fuse fuse;
    fuse.SetArguments(full);
    fuse.SetTools(fromSource);
    fuse.SetNonDestructive(true);
    fuse.SetRunParallel(true);
    fuse.Build();
    if (!fuse.IsDone() || fuse.HasErrors() || fuse.Shape().IsNull()) return {};
    return ContactBand{fuse.Shape(), axis, drift};
}

TopoDS_Shape PreparedCutOperand(const TopoDS_Shape& original)
{
    // Internal imprints can have larger tolerances than the two exterior faces
    // sharing an edge. Work on a copy and measure the tolerances of the retained edges.
    auto copy = BRepBuilderAPI_Copy(original, true, false).Shape();
    BRepTools::RemoveInternals(copy);
    return TightenContactTolerances(std::move(copy));
}

TopoDS_Shape Cut(const TopoDS_Shape& stock, const Shapes& cutters, double fuzzy)
{
    if (stock.IsNull() || cutters.IsEmpty()) return {};
    Shapes arguments;
    arguments.Append(stock);
    BRepAlgoAPI_Cut cut;
    cut.SetArguments(arguments);
    cut.SetTools(cutters);
    cut.SetNonDestructive(true);
    cut.SetRunParallel(true);
    if (fuzzy > 0) cut.SetFuzzyValue(fuzzy);
    cut.Build();
    return cut.IsDone() && !cut.HasErrors() ? MaterialPieces(cut.Shape()) : TopoDS_Shape{};
}

struct BandTargets {
    std::vector<ContactStopTarget> guides;
    std::vector<ContactStopTarget> solids;
};

std::vector<ContactStopTarget> NearbyTargets(const TopoDS_Shape& stock, const std::vector<ContactStopTarget>& targets)
{
    Bnd_Box stockBounds;
    BRepBndLib::Add(stock, stockBounds, false);
    std::vector<ContactStopTarget> nearby;
    for (const auto& target : targets) {
        TopoDS_Shape shape;
        if (!LookupShape(target.shape, shape)) return {};
        Bnd_Box bounds;
        BRepBndLib::Add(shape, bounds, false);
        if (!stockBounds.IsOut(bounds)) nearby.push_back(target);
    }
    return nearby;
}

std::optional<BandTargets> LocalTargets(const TopoDS_Shape& stock, const TopoDS_Face& nearPlane,
                                        const std::vector<ContactStopTarget>& targets, double tolerance,
                                        std::span<const base::EntityId> reported)
{
    BandTargets local;
    for (const auto& target : targets) {
        TopoDS_Shape shape;
        if (!LookupShape(target.shape, shape)) return {};
        if (!reported.empty() && !target.owner.IsNil() && !shape.IsSame(nearPlane) &&
            std::find(reported.begin(), reported.end(), target.owner) == reported.end())
            continue;
        if (!target.face && TopExp_Explorer(shape, TopAbs_SOLID).More()) {
            if (!OnlySolid(shape)) return {};
            local.solids.push_back(target);
        } else {
            if (shape.IsSame(nearPlane)) {
                local.guides.push_back(target);
                continue;
            }
            BRepAlgoAPI_Common intersection;
            if (!Perform(intersection, stock, shape)) return {};
            if (Area(intersection.Shape()) > tolerance * tolerance) local.guides.push_back(target);
        }
    }
    if (local.guides.empty() || local.solids.empty()) return {};
    return local;
}

bool IsAxialColumn(const TopoDS_Shape& solid, const gp_Vec& axis)
{
    constexpr double parallel = 1.e-7;
    int caps = 0;
    for (TopExp_Explorer faces(solid, TopAbs_FACE); faces.More(); faces.Next()) {
        const BRepAdaptor_Surface surface(TopoDS::Face(faces.Current()));
        if (surface.GetType() == GeomAbs_Plane) {
            const auto normal = surface.Plane().Axis().Direction();
            if (normal.IsParallel(gp_Dir(axis), parallel))
                ++caps;
            else if (!normal.IsNormal(gp_Dir(axis), parallel))
                return false;
        } else if (surface.GetType() != GeomAbs_Cylinder ||
                   !surface.Cylinder().Axis().Direction().IsParallel(gp_Dir(axis), parallel)) {
            return false;
        }
    }
    return caps == 2;
}

std::optional<double> ValidateExport(const TopoDS_Shape& shape, const std::vector<ContactStopTarget>& targets,
                                     double tolerance, bool separate)
{
    const auto pieces = ContactPieces(shape, separate);
    if (pieces.empty()) return {};
    for (const auto& target : targets) {
        if (target.face) continue;
        TopoDS_Shape obstacle;
        if (!LookupShape(target.shape, obstacle) || OverlapsSolid(shape, obstacle, tolerance)) return {};
    }
    double volume = 0.;
    for (const auto& piece : pieces) {
        const ShapeGuard handle{StoreShape(piece)};
        const auto checked = CheckSolidForExport(handle.handle, tolerance);
        if (!checked.HasValue() || !checked.Value().Ok() || !OutputStl({handle.handle}, .02).HasValue()) return {};
        volume += checked.Value().volumeMm3;
    }
    return volume;
}

TopoDS_Shape PrepareDirectedCut(const TopoDS_Shape& stock, const TopoDS_Face& source, const gp_Vec& direction,
    const std::vector<ContactStopTarget>& targets, double tolerance, double signedThickness)
try {
    const auto trimmed = TrimDirectionalContact(stock, source, direction, targets, tolerance, signedThickness);
    if (!trimmed.HasValue()) return {};
    return PreparedCutOperand(trimmed.Value().shape);
} catch (const Standard_Failure&) {
    return {};
}

} // namespace

std::optional<StoppedShape> TryNearPlanarThicknessContact(modeling::KernelShapeHandle sourceId, double depth,
                                                          fabrication::ThicknessPlacement placement,
                                                          const std::vector<ContactStopTarget>& targets,
                                                          const geometry::GeometryTolerance& geometryTolerance,
                                                          bool separate, std::span<const base::EntityId> contactOwners)
try {
    TopoDS_Shape sourceShape;
    if (!LookupShape(sourceId, sourceShape) || sourceShape.ShapeType() != TopAbs_FACE) return {};
    const auto source = TopoDS::Face(sourceShape);
    if (BRepAdaptor_Surface(source).GetType() != GeomAbs_BSplineSurface) return {};
    const auto tolerance = geometryTolerance.modelLinearMm;
    const auto nearPlane = FindNearStartPlane(source, targets, depth, tolerance);
    if (nearPlane.IsNull()) return {};

    const auto nominal = ThickenSurface(sourceId, depth, placement, geometryTolerance, false);
    if (!nominal.HasValue()) return {};
    const ShapeGuard nominalHandle{nominal.Value().handle};
    TopoDS_Shape stock;
    if (!LookupShape(nominalHandle.handle, stock)) return {};
    const auto nearby = NearbyTargets(stock, targets);
    const auto local = LocalTargets(stock, nearPlane, nearby, tolerance, contactOwners);
    if (!local) return {};

    const bool outward = placement == fabrication::ThicknessPlacement::Outside;
    const double signedThickness = outward ? depth : -depth;
    const auto band = MakeBand(source, nearPlane, signedThickness, tolerance);
    if (!band) return {};
    const auto cutter = PreparedCutOperand(band->cutter);
    Shapes masks;
    for (TopExp_Explorer solids(cutter, TopAbs_SOLID); solids.More(); solids.Next()) masks.Append(solids.Current());
    if (masks.IsEmpty()) return {};

    Shapes columns, obstacles;
    SolidContactSet entrances;
    auto directionTargets = local->guides;
    for (const auto& target : local->solids) {
        TopoDS_Shape shape;
        if (!LookupShape(target.shape, shape)) return {};
        obstacles.Append(shape);
        const bool column = IsAxialColumn(shape, band->planeDirection);
        if (column)
            columns.Append(shape);
        else {
            entrances.obstacles.Add(shape);
            directionTargets.push_back(target);
        }
    }

    TopoDS_Shape retained;
    const double fuzzy = .75 * tolerance;
    double edgeDrift = band->deviationMm;
    if (outward) {
        std::string correction;
        const auto guides = BuildStoppedThicknessShape(sourceId, depth, placement, local->guides, geometryTolerance,
                                                       false, false, correction);
        if (!guides.HasValue()) return {};
        const auto staged = PreparedCutOperand(guides.Value().shape);
        const auto checked =
            entrances.obstacles.IsEmpty()
                ? std::optional(staged)
                : CutAtSolidEntrances(staged, source, entrances, signedThickness, tolerance, EntranceCheck::Certified);
        if (!checked) return {};
        retained = Cut(columns.IsEmpty() ? *checked : Cut(staged, obstacles, 0.), masks, fuzzy);
    } else {
        const auto direction = MidNormal(source) * signedThickness;
        if (direction.Magnitude() <= tolerance) return {};
        edgeDrift += (direction - band->planeDirection * depth).Magnitude();
        if (edgeDrift > kContactJunctionReliefMm) return {};
        const auto directed = PrepareDirectedCut(stock, source, direction, directionTargets, tolerance, signedThickness);
        if (!directed.IsNull()) {
            retained = Cut(directed, masks, fuzzy);
            if (!columns.IsEmpty()) retained = Cut(retained, columns, fuzzy);
        } else {
            // Stage the guide cuts before subtracting the solids when a single
            // Boolean cannot parameterize their shared vertices. The same
            // overlap and first-contact tests still apply to the result.
            const auto sheets = PrepareDirectedCut(stock, source, direction, local->guides, tolerance, signedThickness);
            if (sheets.IsNull()) return {};
            Shapes nonColumnObstacles;
            for (const auto& obstacle : entrances.obstacles) nonColumnObstacles.Append(obstacle);
            const auto beforeColumns = nonColumnObstacles.IsEmpty() ? sheets : Cut(sheets, nonColumnObstacles, 0.);
            retained = Cut(beforeColumns, masks, fuzzy);
            // Introduce the axial boundaries after applying the near-start
            // band. Sharing the same intersections with the curved stops can
            // leave short edges that defeat subsequent overlap checks.
            if (!columns.IsEmpty()) retained = Cut(retained, columns, 0.);
        }
    }
    if (retained.IsNull()) return {};
    const auto volume = ValidateExport(retained, NearbyTargets(retained, nearby), tolerance, separate);
    if (!volume) return {};
    // The ordinary solver's contact list helps stage the cut. Confirm the
    // resulting material against every nearby stop, including unused candidates.
    if (!NearPlanarContactMatches(source, nearPlane, retained, signedThickness, nearby, tolerance)) return {};
    StoppedShape result{retained, true, false, edgeDrift};
    if (OnlySolid(retained)) result.verifiedVolumeMm3 = *volume;
    for (const auto& target : local->guides) AddContactOwner(result.contactOwners, target.owner);
    for (const auto& target : local->solids) AddContactOwner(result.contactOwners, target.owner);
    return result;
} catch (const Standard_Failure&) {
    return {};
}

} // namespace kachakacha::v2::kernel::detail
#endif
