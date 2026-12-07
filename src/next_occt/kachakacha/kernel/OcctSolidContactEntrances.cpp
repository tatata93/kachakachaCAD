#include "kachakacha/kernel/OcctContactStopDetail.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRep_Builder.hxx>
#include <TopAbs.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Shape.hxx>
#include <gp_Pln.hxx>

#include <cmath>
#include <numeric>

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

} // namespace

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
