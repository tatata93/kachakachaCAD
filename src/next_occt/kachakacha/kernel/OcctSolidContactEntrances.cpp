#include "kachakacha/kernel/OcctContactStopDetail.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctShapeCache.h"
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepBndLib.hxx>
#include <BRep_Tool.hxx>
#include <BRep_Builder.hxx>
#include <Bnd_Box.hxx>
#include <GeomTools.hxx>
#include <NCollection_IndexedMap.hxx>
#include <Precision.hxx>
#include <TopAbs.hxx>
#include <TopAbs_Orientation.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Shape.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <gp_Cylinder.hxx>
#include <gp_Lin.hxx>
#include <gp_Pln.hxx>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <sstream>

namespace kachakacha::v2::kernel::detail {
namespace {
bool IsExitFace(const TopoDS_Face& face, const TopoDS_Face& start, bool reverse,
    EntranceCheck check, const gp_Vec* travel)
{
    if (face.Orientation() != TopAbs_FORWARD && face.Orientation() != TopAbs_REVERSED) return false;
    const BRepAdaptor_Surface surface(face);
    const bool flip = face.Orientation() == TopAbs_REVERSED;
    if (surface.GetType() == GeomAbs_Plane) {
        const auto plane = surface.Plane();
        const auto axis = gp_Vec(plane.XAxis().Direction()).Crossed(gp_Vec(plane.YAxis().Direction()));
        if (travel)
            return axis.Dot(flip ? travel->Reversed() : *travel) > travel->Magnitude() * 1e-10;
        const auto oriented = flip != reverse ? axis.Reversed() : axis;
        return NormalsFace(start, oriented) ||
            (check == EntranceCheck::Certified && detail::ContactNormalConeSlope(start, oriented).has_value());
    }
    if (check == EntranceCheck::Planar) return false;
    if (travel)
        return detail::ContactNormalConeSlope(face, flip ? travel->Reversed() : *travel).has_value();

    gp_Pnt point;
    gp_Vec du, dv;
    surface.D1(std::midpoint(surface.FirstUParameter(), surface.LastUParameter()),
        std::midpoint(surface.FirstVParameter(), surface.LastVParameter()), point, du, dv);
    const auto normal = du.Crossed(dv);
    if (normal.SquareMagnitude() <= Precision::SquareConfusion()) return false;
    const auto axis = normal.Normalized();
    const auto exitSlope = detail::ContactNormalConeSlope(face, axis);
    if (!exitSlope) return false;
    const auto startSlope = detail::ContactNormalConeSlope(start, flip != reverse ? axis.Reversed() : axis);
    // The two cones meet at acute angles if the sum of their half angles is below 90 degrees.
    return startSlope && std::nextafter(*exitSlope * *startSlope, 1.0) < 1.0;
}

TopoDS_Shape SourceComponents(const TopoDS_Shape& cut, const TopoDS_Face& start, double tolerance, bool separate)
{
    BRep_Builder builder;
    TopoDS_Compound rooted;
    builder.MakeCompound(rooted);
    std::size_t count = 0;
    for (TopExp_Explorer solids(cut, TopAbs_SOLID); solids.More(); solids.Next()) {
        BRepAlgoAPI_Common connection;
        if (!Perform(connection, solids.Current(), start)) return {};
        if (Area(connection.Shape()) <= tolerance * tolerance) continue;
        if (++count > 1 && !separate) return {};
        builder.Add(rooted, solids.Current());
    }
    return MaterialPieces(rooted);
}

std::string SurfaceDefinition(const TopoDS_Face& face)
{
    std::ostringstream definition;
    GeomTools::Write(BRep_Tool::Surface(face), definition);
    return definition.str();
}

bool OnSameCylinderSide(const gp_Cylinder& start, TopAbs_Orientation exterior, const TopoDS_Face& patch)
{
    const BRepAdaptor_Surface surface(patch);
    const auto orientation = patch.Orientation();
    if (surface.GetType() != GeomAbs_Cylinder || (orientation != TopAbs_FORWARD && orientation != TopAbs_REVERSED))
        return false;
    const auto stop = surface.Cylinder();
    const bool startPointsOut = start.Direct() == (exterior == TopAbs_FORWARD);
    const bool stopPointsOut = stop.Direct() == (orientation == TopAbs_FORWARD);
    return startPointsOut == stopPointsOut
        && std::abs(start.Radius() - stop.Radius()) <= Precision::Confusion()
        && start.Axis().Direction().IsParallel(stop.Axis().Direction(), Precision::Angular())
        && gp_Lin(start.Axis()).Distance(stop.Location()) <= Precision::Confusion();
}

} // namespace

// A cap pointing against the motion marks material that the sweep enters.
std::optional<gp_Pln> IncomingPlane(const TopoDS_Face& face, const gp_Vec& travel)
{
    const BRepAdaptor_Surface surface(face);
    if (surface.GetType() != GeomAbs_Plane) return {};
    const auto plane = surface.Plane();
    auto normal = gp_Vec(plane.XAxis().Direction()).Crossed(gp_Vec(plane.YAxis().Direction()));
    if (face.Orientation() == TopAbs_REVERSED) normal.Reverse();
    return normal.Dot(travel) < -travel.Magnitude() * 1e-10 ? std::optional(plane) : std::nullopt;
}

bool OnOccupiedEntrance(const TopoDS_Face& stop, const gp_Vec& travel,
    std::span<const gp_Pln> starts, double tolerance)
{
    const auto plane = IncomingPlane(stop, travel);
    return plane && std::any_of(starts.begin(), starts.end(), [&](const auto& start) {
        return start.Axis().Direction().IsParallel(plane->Axis().Direction(), 1e-10)
            && start.Distance(plane->Location()) <= tolerance;
    });
}

ThicknessStartCoverage FindThicknessStartCoverage(const TopoDS_Shape& source,
    fabrication::ThicknessPlacement placement, const std::vector<ContactStopTarget>& targets, double tolerance)
{
    TopExp_Explorer faces(source, TopAbs_FACE);
    if (!faces.More()) return {};
    const auto start = TopoDS::Face(faces.Current());
    faces.Next();
    if (faces.More() || (start.Orientation() != TopAbs_FORWARD && start.Orientation() != TopAbs_REVERSED))
        return {};
    const BRepAdaptor_Surface support(start);
    const auto startSurface = support.GetType();
    const auto exterior = placement == fabrication::ThicknessPlacement::Outside
        ? TopAbs::Reverse(start.Orientation()) : start.Orientation();
    const auto startPlane = startSurface == GeomAbs_Plane ? std::optional(support.Plane()) : std::nullopt;
    const auto startCylinder = startSurface == GeomAbs_Cylinder ? std::optional(support.Cylinder()) : std::nullopt;
    gp_Vec planarTravel;
    if (startPlane) {
        planarTravel = gp_Vec(startPlane->XAxis().Direction()).Crossed(gp_Vec(startPlane->YAxis().Direction()));
        if (exterior == TopAbs_FORWARD) planarTravel.Reverse();
    }
    Bnd_Box sourceBounds;
    BRepBndLib::Add(start, sourceBounds, false);
    std::string definition;
    TopoDS_Shape uncovered = start;
    std::optional<double> uncoveredArea;
    std::vector<base::EntityId> owners;
    bool curvedEntrance = false, selectedEntrance = false;
    for (const auto& target : targets) {
        TopoDS_Shape obstacle;
        if (!LookupShape(target.shape, obstacle) || !OnlySolid(obstacle)) continue;
        // An individually selected boundary can stop at the start as well.
        // Keep its orientation in the solid and examine only that face.
        if (target.face) {
            NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> faces;
            TopExp::MapShapes(obstacle, TopAbs_FACE, faces);
            if (*target.face >= static_cast<std::size_t>(faces.Extent())) continue;
            obstacle = faces(static_cast<int>(*target.face) + 1);
        }
        Bnd_Box bounds;
        BRepBndLib::Add(obstacle, bounds, false);
        if (sourceBounds.IsOut(bounds)) continue;
        for (TopExp_Explorer boundary(obstacle, TopAbs_FACE); boundary.More(); boundary.Next()) {
            const auto patch = TopoDS::Face(boundary.Current());
            if (startPlane) {
                if (patch.Orientation() != TopAbs_FORWARD && patch.Orientation() != TopAbs_REVERSED) continue;
                const std::span<const gp_Pln> planes(&startPlane.value(), 1);
                if (!OnOccupiedEntrance(patch, planarTravel, planes, Precision::Confusion())) continue;
            } else if (startCylinder) {
                if (!OnSameCylinderSide(*startCylinder, exterior, patch)) continue;
            } else if (patch.Orientation() != exterior || BRepAdaptor_Surface(patch).GetType() != startSurface) {
                continue;
            }
            if (start.IsSame(patch)) {
                owners.clear();
                AddContactOwner(owners, target.owner);
                return {true, {}, std::move(owners), {}, false};
            }
            if (!startPlane && !startCylinder) {
                if (definition.empty()) definition = SurfaceDefinition(start);
                if (definition != SurfaceDefinition(patch)) continue;
            }
            // Subtract trimmed patches on the coincident support. Several solids may
            // cover the source together, and any face left over still admits material.
            BRepAlgoAPI_Cut leftover;
            if (!Perform(leftover, uncovered, patch) || leftover.Shape().IsNull()) continue;
            if (!TopExp_Explorer(leftover.Shape(), TopAbs_FACE).More()) {
                AddContactOwner(owners, target.owner);
                return {true, {}, std::move(owners), {}, false};
            }
            if (!uncoveredArea) uncoveredArea = detail::Area(uncovered);
            const double remainingArea = detail::Area(leftover.Shape());
            if (remainingArea < *uncoveredArea) {
                if (!startPlane && *uncoveredArea - remainingArea > tolerance * std::sqrt(*uncoveredArea)) {
                    curvedEntrance = true;
                    selectedEntrance |= target.face.has_value();
                }
                uncovered = leftover.Shape();
                uncoveredArea = remainingArea;
                AddContactOwner(owners, target.owner);
            }
        }
    }
    if (curvedEntrance) return {false, std::move(uncovered), std::move(owners), start, selectedEntrance};
    return {};
}

std::optional<TopoDS_Shape> CutAtSolidEntrances(const TopoDS_Shape& stock, const TopoDS_Shape& source,
    const SolidContactSet& contacts, double signedThickness, double tolerance,
    EntranceCheck check, const gp_Vec* travel, bool separate)
{
    if ((!travel && signedThickness == 0) || contacts.touchesSheet || contacts.obstacles.IsEmpty()) return {};
    TopExp_Explorer starts(source, TopAbs_FACE);
    if (!starts.More()) return {};
    const auto start = TopoDS::Face(starts.Current());
    starts.Next();
    if (starts.More()) return {};
    const bool reverse = (start.Orientation() == TopAbs_REVERSED) != (signedThickness < 0);
    NCollection_List<TopoDS_Shape> arguments, obstacles;
    arguments.Append(stock);
    for (const auto& obstacle : contacts.obstacles) obstacles.Append(obstacle);
    BRepAlgoAPI_Cut cut;
    cut.SetArguments(arguments);
    cut.SetTools(obstacles);
    cut.SetNonDestructive(true);
    cut.SetRunParallel(true);
    cut.Build();
    if (!cut.IsDone() || cut.HasErrors()) return {};
    const auto solid = OnlySolid(cut.Shape());
    TopoDS_Shape retained;
    if (solid) retained = *solid;
    // A piece with no starting skin can be stranded behind a finite obstacle.
    // Every kept component must reach the starting skin and pass the exit-face test.
    if (!solid && !contacts.usesFaceFilter && check == EntranceCheck::Certified)
        retained = SourceComponents(cut.Shape(), start, tolerance, separate);
    if (retained.IsNull()) return {};

    ContactShapeSet stockFaces;
    for (TopExp_Explorer faces(stock, TopAbs_FACE); faces.More(); faces.Next()) {
        stockFaces.Add(faces.Current());
        for (const auto& piece : cut.Modified(faces.Current())) stockFaces.Add(piece);
    }
    ContactShapeSet allowedFaces;
    if (contacts.usesFaceFilter) {
        // Using an entire solid is equivalent to selecting only its cap
        // when no unselected boundary contributes and no part of the
        // starting skin was already occupied.
        BRepAlgoAPI_Cut lostStart;
        if (!Perform(lostStart, start, retained) || Area(lostStart.Shape()) > tolerance*tolerance) return {};
        for (const auto& face : contacts.allowedFaces) {
            allowedFaces.Add(face);
            for (const auto& piece : cut.Modified(face)) allowedFaces.Add(piece);
        }
    }
    // Ordinary subtraction can leave material behind a thin obstacle. A new
    // boundary must face along the sweep everywhere: crossing it can then
    // only exit the retained stock, so there is no later re-entry. Interfaces
    // between adjacent stop solids are absent from the final boundary.
    bool foundEntrance = false;
    for (TopExp_Explorer faces(retained, TopAbs_FACE); faces.More(); faces.Next()) {
        if (stockFaces.Contains(faces.Current())) continue;
        if (contacts.usesFaceFilter && !allowedFaces.Contains(faces.Current())) return {};
        if (!IsExitFace(TopoDS::Face(faces.Current()), start, reverse, check, travel)) return {};
        foundEntrance = true;
    }
    return foundEntrance ? std::optional(retained) : std::nullopt;
}

} // namespace kachakacha::v2::kernel::detail
#endif
