#include "kachakacha/kernel/OcctContactStop.h"
#include "kachakacha/kernel/OcctContactStopDetail.h"
#include "kachakacha/kernel/OcctCorrectedThicken.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctSolidExport.h"

#include <algorithm>
#include <iomanip>
#include <cmath>
#include <numbers>
#include <numeric>
#include <span>
#include <sstream>
#include <variant>

#ifdef KACHACAD_V2_WITH_OCCT
#include <BOPAlgo_Splitter.hxx>
#include <Adaptor3d_Curve.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_GTransform.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepBuilderAPI_MakeSolid.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepFill.hxx>
#include <BRepGProp.hxx>
#include <BRepLib.hxx>
#include <BRepOffsetAPI_ThruSections.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <ShapeUpgrade_UnifySameDomain.hxx>
#include <BRepTools.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <BRep_Tool.hxx>
#include <BRep_Builder.hxx>
#include <Bnd_Box.hxx>
#include <GProp_GProps.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_BezierSurface.hxx>
#include <NCollection_Array2.hxx>
#include <NCollection_IndexedMap.hxx>
#include <NCollection_List.hxx>
#include <Precision.hxx>
#include <Standard_Failure.hxx>
#include <TopAbs.hxx>
#include <TopAbs_Orientation.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>
#include <TopLoc_Location.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <gp_Ax3.hxx>
#include <gp_GTrsf.hxx>
#include <gp_Cylinder.hxx>
#include <gp_Lin.hxx>
#include <gp_Mat.hxx>
#include <gp_Sphere.hxx>
#include <gp_Trsf.hxx>
#endif

namespace kachakacha::v2::kernel {
namespace {
base::Diagnostic Failure(const char* detail)
{
    return base::MakeError(kContactStopFailure, "接触で止めた閉じた立体を作れません。", detail);
}

#ifdef KACHACAD_V2_WITH_OCCT
using detail::AddContactOwner;
using detail::Area;
using detail::CutContactRelief;
using detail::FindContactRelief;
using detail::kContactJunctionReliefMm;
using detail::ContactBoundsInFrame;
using detail::ContactFailure;
using detail::ContactShapeSet;
using detail::CutAtSolidEntrances;
using detail::EntranceCheck;
using detail::NormalConeSlope;
using detail::SinglePatchPoles;
using detail::SolidContactSet;
using detail::FacesOf;
using detail::MaterialPieces;
using detail::OnlySolid;
using detail::OverlapsSolid;
using detail::Perform;
using detail::ShapeGuard;
using detail::StoppedShape;
using detail::StoppedVolume;
using detail::WithContactOwners;

using detail::Contact;
using detail::InsidePatch;

bool IsTransverse(const TopoDS_Face& face, const gp_Vec& travel)
{
    const BRepAdaptor_Surface surface(face);
    const double floor = travel.Magnitude() * 1e-10;
    if (surface.GetType() == GeomAbs_Plane)
        return std::abs(gp_Vec(surface.Plane().Axis().Direction()).Dot(travel)) > floor;
    if (surface.GetType() == GeomAbs_Cylinder)
        return gp_Vec(surface.Cylinder().Axis().Direction()).Crossed(travel).Magnitude() > floor;
    if (surface.GetType() == GeomAbs_SurfaceOfExtrusion)
        return gp_Vec(surface.Direction()).Crossed(travel).Magnitude() > floor;
    return true;
}

std::vector<gp_Pln> SweepEntrancePlanes(const TopoDS_Shape& stock, const gp_Vec* travel)
{
    std::vector<gp_Pln> starts;
    if (!travel) return starts;
    for (TopExp_Explorer face(stock, TopAbs_FACE); face.More(); face.Next()) {
        if (const auto plane = detail::IncomingPlane(TopoDS::Face(face.Current()), *travel)) starts.push_back(*plane);
    }
    return starts;
}

struct RadialSweep {
    gp_GTrsf map;
};

std::optional<TopoDS_Solid> CylindricalShadow(const TopoDS_Face& face, const RadialSweep& sweep, double tolerance)
{
    const BRepAdaptor_Surface surface(face);
    if (surface.GetType() != GeomAbs_Cylinder) return {};
    const auto cylinder = surface.Cylinder();
    if (!cylinder.Position().Direct()) return {};
    const auto center = cylinder.Location();
    const auto axis = gp_Vec(cylinder.Axis().Direction());
    const auto transformed = [&](const gp_Pnt& point) {
        auto xyz = point.XYZ();
        sweep.map.Transforms(xyz);
        return gp_Pnt(xyz);
    };
    if (transformed(center).Distance(center) > tolerance
        || transformed(center.Translated(axis)).Distance(center.Translated(axis)) > tolerance) return {};
    const double radius = cylinder.Radius();
    const auto radial = gp_Vec(cylinder.XAxis().Direction());
    const auto movedRadius = gp_Vec(center, transformed(center.Translated(radial * radius)));
    if (movedRadius.Dot(radial) <= 0 || movedRadius.Crossed(radial).Magnitude() > tolerance) return {};
    const double next = movedRadius.Magnitude();
    double u0, u1, v0, v1;
    BRepTools::UVBounds(face, u0, u1, v0, v1);
    const double angle = u1 - u0, height = v1 - v0;
    if (angle <= 0 || height <= 0 || std::abs(Area(face) - radius * angle * height) > tolerance * tolerance)
        return {};
    gp_Pnt corner;
    surface.D0(u0, v0, corner);
    const auto origin = center.Translated(axis * v0);
    const gp_Ax2 position(origin, cylinder.Axis().Direction(), gp_Dir(gp_Vec(origin,corner)));
    BRepPrimAPI_MakeCylinder outer(position, std::max(radius, next), height, angle);
    BRepPrimAPI_MakeCylinder inner(position, std::min(radius, next), height, angle);
    BRepAlgoAPI_Cut clip;
    if (!Perform(clip, outer.Shape(), inner.Shape())) return {};
    return OnlySolid(clip.Shape());
}

std::optional<TopoDS_Solid> RadialShadow(const TopoDS_Face& face, const RadialSweep& sweep, double tolerance)
{
    if (auto cylinder = CylindricalShadow(face, sweep, tolerance)) return cylinder;
    BRepBuilderAPI_GTransform moved(face, sweep.map, true);
    if (!moved.IsDone()) return {};
    BRepBuilderAPI_Sewing sewing(tolerance);
    sewing.Add(face);
    sewing.Add(moved.Shape());
    NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> edges;
    TopExp::MapShapes(face, TopAbs_EDGE, edges);
    for (int i = 1; i <= edges.Extent(); ++i) {
        const auto edge = TopoDS::Edge(edges(i));
        if (BRep_Tool::Degenerated(edge) || BRep_Tool::IsClosed(edge, face)) continue;
        const auto opposite = moved.ModifiedShape(edge);
        if (opposite.IsNull() || opposite.ShapeType() != TopAbs_EDGE) return {};
        sewing.Add(BRepFill::Face(edge, TopoDS::Edge(opposite)));
    }
    sewing.Perform();
    const auto shell = sewing.SewedShape();
    if (shell.IsNull() || shell.ShapeType() != TopAbs_SHELL) return {};
    BRepBuilderAPI_MakeSolid solid(TopoDS::Shell(shell));
    if (!solid.IsDone()) return {};
    return solid.Solid();
}

using SweepDirection = std::variant<std::monostate, gp_Vec, RadialSweep>;

std::optional<TopoDS_Solid> StartShadow(const TopoDS_Face& face, const SweepDirection& sweep, double tolerance)
{
    if (const auto* radial = std::get_if<RadialSweep>(&sweep)) return RadialShadow(face, *radial, tolerance);
    BRepPrimAPI_MakePrism swept(face, std::get<gp_Vec>(sweep), true);
    return swept.IsDone() ? OnlySolid(swept.Shape()) : std::nullopt;
}

std::optional<std::vector<TopoDS_Face>> ShadowProfiles(const TopoDS_Face& face,
    const SweepDirection& sweep, double tolerance)
{
    const auto* travel = std::get_if<gp_Vec>(&sweep);
    if (!travel) return std::vector{face};
    return detail::ShadowProfilesAlongDirection(face, *travel, tolerance);
}

bool ApplyShadow(TopoDS_Shape& result, TopoDS_Solid shadow)
{
    if (!BRepLib::OrientClosedSolid(shadow) || !BRepCheck_Analyzer(shadow).IsValid()) return false;
    BRepAlgoAPI_Cut cut;
    if (!Perform(cut, result, shadow)) return false;
    const auto remaining = MaterialPieces(cut.Shape());
    if (remaining.IsNull()) return false;
    result = remaining;
    return true;
}

bool CutShadow(TopoDS_Shape& result, const TopoDS_Face& face, const SweepDirection& sweep, double tolerance)
{
    const auto shadow = StartShadow(face, sweep, tolerance);
    return shadow && ApplyShadow(result, *shadow);
}

std::optional<TopoDS_Solid> PolygonalRadialShadow(const TopoDS_Face& face, const RadialSweep& sweep, double tolerance)
{
    TopExp_Explorer wires(face, TopAbs_WIRE);
    if (!wires.More()) return {};
    const auto outline = TopoDS::Wire(wires.Current());
    wires.Next();
    if (wires.More()) return {};
    BRepBuilderAPI_MakePolygon start, end;
    int visited = 0;
    for (BRepTools_WireExplorer edge(outline, face); edge.More(); edge.Next()) {
        const auto vertex = edge.CurrentVertex();
        if (vertex.IsNull() || BRepAdaptor_Curve(edge.Current()).GetType() != GeomAbs_Line) return {};
        const auto point = BRep_Tool::Pnt(vertex);
        start.Add(point);
        auto mapped = point.XYZ();
        sweep.map.Transforms(mapped);
        end.Add(gp_Pnt(mapped));
        ++visited;
    }
    if (visited < 3) return {};
    for (TopExp_Explorer edge(outline, TopAbs_EDGE); edge.More(); edge.Next()) --visited;
    if (visited != 0) return {};
    start.Close();
    end.Close();
    if (!start.IsDone() || !end.IsDone()) return {};
    BRepOffsetAPI_ThruSections ruled(true, true, tolerance);
    ruled.CheckCompatibility(false);
    ruled.AddWire(start.Wire());
    ruled.AddWire(end.Wire());
    ruled.Build();
    return ruled.IsDone() ? OnlySolid(ruled.Shape()) : std::nullopt;
}

bool TryPlanarRadialShadow(TopoDS_Shape& stock, const TopoDS_Shape& source, const TopoDS_Face& stop,
    const RadialSweep& sweep, double tolerance) try
{
    if (sweep.map.VectorialPart().Determinant() <= 1.) return false;
    TopExp_Explorer sourceFaces(source, TopAbs_FACE);
    if (!sourceFaces.More()) return false;
    const auto start = TopoDS::Face(sourceFaces.Current());
    const BRepAdaptor_Surface startSurface(start), stopSurface(stop);
    if (startSurface.GetType() != GeomAbs_Cylinder || stopSurface.GetType() != GeomAbs_Plane) return false;
    const auto cylinder = startSurface.Cylinder();
    const auto plane = stopSurface.Plane();
    const auto axis = gp_Vec(cylinder.Axis().Direction());
    const auto normal = gp_Vec(plane.Axis().Direction());
    double u0, u1, v0, v1;
    BRepTools::UVBounds(start, u0, u1, v0, v1);
    const auto axisDistance = [&](double v) {
        return gp_Vec(plane.Location(), cylinder.Location().Translated(axis * v)).Dot(normal);
    };
    const double first = axisDistance(v0), last = axisDistance(v1);
    const double radius = cylinder.Radius() + tolerance;
    if (std::min(first, last) <= radius && std::max(first, last) >= -radius) return false;

    // The complete bounded stop is ahead of the starting cylinder. Its corresponding
    // straight edges give a closed ruled sweep without using the stock intersection as a side.
    const auto shadow = PolygonalRadialShadow(stop, sweep, tolerance);
    return shadow && ApplyShadow(stock, *shadow);
} catch (const Standard_Failure&) {
    return false;
}

bool RemoveShadow(TopoDS_Shape& result, const TopoDS_Shape& patch, const SweepDirection& sweep, double tolerance)
{
    for (TopExp_Explorer faces(patch, TopAbs_FACE); faces.More(); faces.Next()) {
        const auto profiles = ShadowProfiles(TopoDS::Face(faces.Current()),sweep,tolerance);
        if (!profiles) return false;
        // The union of forward sweeps removes every point behind a hit.
        // This gives the nearest hit along each ray even if the order of
        // disjoint parameter bands is opposite to the order in depth.
        for (const auto& face : *profiles)
            if (!CutShadow(result,face,sweep,tolerance)) return false;
    }
    return true;
}

bool TryPlanarShadow(TopoDS_Shape& shape, const TopoDS_Face& face, const gp_Vec& travel, double tolerance)
{
    try {
        const BRepAdaptor_Surface surface(face);
        if (surface.GetType() != GeomAbs_Plane) return false;
        const auto plane = surface.Plane();
        auto forward = gp_Vec(plane.Axis().Direction());
        const double advance = travel.Dot(forward);
        if (advance < 0) forward.Reverse();

        Bnd_Box bounds;
        BRepBndLib::AddOptimal(shape, bounds, false, true);
        if (bounds.IsVoid() || bounds.IsOpen()) return false;
        double x0, y0, z0, x1, y1, z1;
        bounds.Get(x0, y0, z0, x1, y1, z1);
        const gp_Pnt furthest(forward.X() >= 0 ? x1 : x0,
            forward.Y() >= 0 ? y1 : y0, forward.Z() >= 0 ? z1 : z0);
        // Each starting point sweeps the full vector. Subtract its signed
        // advance from the stock's upper bound to bound the starting profile.
        // If it all starts behind the plane, a ray reaching the shadow has
        // crossed that plane inside the stock. The original trimmed face then
        // gives the same cut, including holes, without coincident stock edges
        // on the sides of a cutter made from the intersection patch.
        const double upper = gp_Vec(plane.Location(), furthest).Dot(forward);
        if (!(upper + tolerance < std::abs(advance))) return false;

        auto cut = shape;
        if (!RemoveShadow(cut, face, SweepDirection{travel}, tolerance)) return false;
        if (!OnlySolid(cut)) return false;
        const ShapeGuard guard{StoreShape(cut)};
        const auto check = CheckSolidForExport(guard.handle, tolerance);
        if (!check.HasValue() || !check.Value().Ok()) return false;
        shape = std::move(cut);
        return true;
    } catch (const Standard_Failure&) {
        return false;
    }
}

bool KeepSourceSide(TopoDS_Shape& result, const TopoDS_Shape& source,
    const std::vector<TopoDS_Face>& separators, double tolerance)
{
    BOPAlgo_Splitter split;
    split.SetNonDestructive(true);
    split.SetRunParallel(true);
    split.AddArgument(result);
    for (const auto& separator : separators) split.AddTool(separator);
    split.Perform();
    if (split.HasErrors()) return false;
    int count = 0;
    TopoDS_Shape kept;
    for (TopExp_Explorer solids(split.Shape(), TopAbs_SOLID); solids.More(); solids.Next()) {
        ++count;
        BRepAlgoAPI_Common connection;
        if (!Perform(connection, solids.Current(), source)) return false;
        if (Area(connection.Shape()) <= tolerance * tolerance) continue;
        if (!kept.IsNull()) return false;
        kept = solids.Current();
    }
    if (count < 2 || kept.IsNull()) return false;
    for (const auto& separator : separators) {
        TopoDS_Shape remaining;
        if (InsidePatch(kept, separator, tolerance, remaining, true) != Contact::None) return false;
    }
    result = kept;
    return true;
}

} // namespace

base::Diagnostic detail::WithContactOwners(base::Diagnostic diagnostic, const std::vector<base::EntityId>& owners)
{
    for (const auto owner : owners) AddContactOwner(diagnostic.entityIds, owner);
    return diagnostic;
}

base::Diagnostic detail::ContactFailure(const char* detail, const std::vector<base::EntityId>& owners)
{
    return WithContactOwners(Failure(detail), owners);
}

namespace {

bool HasInjectiveProjection(const Geom_BezierSurface& surface, const gp_Vec& direction, double tolerance)
{
    if (surface.IsURational() || surface.IsVRational()) return false;
    const auto origin = surface.Pole(1,1);
    const auto projected = [&](const gp_Pnt& point) {
        const auto delta = gp_Vec(origin,point);
        return delta-direction*delta.Dot(direction);
    };
    const auto u = projected(surface.Pole(surface.NbUPoles(),1));
    const auto v = projected(surface.Pole(1,surface.NbVPoles()));
    const double scale = u.Magnitude()+v.Magnitude();
    if (scale <= tolerance) return false;
    double error = 0;
    for (int i=1; i<=surface.NbUPoles(); ++i) for (int j=1; j<=surface.NbVPoles(); ++j) {
        const auto affine = u*(double(i-1)/surface.UDegree())+v*(double(j-1)/surface.VDegree());
        error = std::max(error,(projected(surface.Pole(i,j))-affine).Magnitude());
    }
    // The affine map has a lower singular-value bound |u×v|/(|u|+|v|).
    // The projected Bézier error's derivative is bounded by the differences
    // of its control points. A strictly smaller Lipschitz bound preserves
    // injectivity for every pair of points in the parameter rectangle.
    const double bound = 2*(surface.UDegree()+surface.VDegree())*(error+tolerance);
    return bound < .5*u.Crossed(v).Magnitude()/scale;
}

// A bounded, transverse face ahead of the entire start casts a finite
// shadow along travel. Removing the union leaves the nearest hit on every
// ray, independent of selection order. Tangential sides on solid tools have
// zero projected area. Other sweeps use the general splitter below.
std::optional<StoppedShape> TryCurvedShadow(const TopoDS_Shape& stock, double stockVolume,
    const gp_Vec& travel, const std::vector<ContactStopTarget>& targets, double tolerance)
{
    if(targets.empty())return {};
    try {
        const auto direction=travel.Normalized();
        gp_Trsf frame;
        frame.SetTransformation(gp_Ax3(gp_Pnt(0,0,0),gp_Dir(direction)));
        const auto bounds=[&](const TopoDS_Shape& s) {
            Bnd_Box box;
            BRepBndLib::AddOptimal(s.Moved(TopLoc_Location(frame)),box,false,true);
            return box;
        };
        const auto stockBox=bounds(stock);
        if(stockBox.IsVoid() || stockBox.IsOpen())return {};
        const double start=stockBox.CornerMax().Z()-travel.Magnitude();
        std::vector<std::pair<double,TopoDS_Face>> covers;
        bool hasCurve=false;
        for(const auto& target:targets) {
            TopoDS_Shape obstacle;
            if(!LookupShape(target.shape,obstacle))return {};
            NCollection_IndexedMap<TopoDS_Shape,TopTools_ShapeMapHasher> faces;
            TopExp::MapShapes(obstacle,TopAbs_FACE,faces);
            if(!faces.Extent() || (target.face && *target.face>=static_cast<std::size_t>(faces.Extent())))return {};
            for(int i=1;i<=faces.Extent();++i) {
                if(target.face && *target.face!=static_cast<std::size_t>(i-1))continue;
                auto face=TopoDS::Face(faces(i));
                const auto box=bounds(face);
                if(box.IsVoid() || box.IsOpen())return {};
                if(stockBox.IsOut(box))continue;
                if(start+tolerance>=box.CornerMin().Z())return {};
                const BRepAdaptor_Surface surface(face);
                if(surface.GetType()==GeomAbs_Plane) {
                    if(std::abs(direction.Dot(gp_Vec(surface.Plane().Axis().Direction())))<1.e-12)continue;
                } else if(surface.GetType()==GeomAbs_SurfaceOfExtrusion &&
                    surface.Direction().IsParallel(gp_Dir(direction),Precision::Angular())) {
                    continue;
                } else {
                    const auto bezier=Handle(Geom_BezierSurface)::DownCast(BRep_Tool::Surface(face));
                    if(bezier.IsNull() || !HasInjectiveProjection(*bezier,direction,tolerance))return {};
                    hasCurve=true;
                }
                face.Orientation(TopAbs_FORWARD);
                covers.emplace_back(box.CornerMin().Z(),face);
            }
        }
        if(!hasCurve)return {};
        std::stable_sort(covers.begin(),covers.end(),[](const auto& a,const auto& b){return a.first<b.first;});
        auto cut=stock;
        for(const auto& [depth,face]:covers)
            if(!CutShadow(cut,face,SweepDirection{travel},tolerance))return {};
        if (!OnlySolid(cut)) return {};
        const ShapeGuard owned{StoreShape(cut)};
        const auto checked=CheckSolidForExport(owned.handle,tolerance);
        if (!checked.HasValue() || !checked.Value().Ok()
            || !(stockVolume-checked.Value().volumeMm3 > std::max(tolerance*tolerance*tolerance,stockVolume*1e-8)))
            return {};
        return StoppedShape{cut,true,false,0,checked.Value().volumeMm3};
    } catch (const Standard_Failure&) {
        return {};
    }
}

std::optional<TopLoc_Location> ThicknessContactFrame(const TopoDS_Shape& source)
{
    try {
        TopExp_Explorer faces(source, TopAbs_FACE);
        if (!faces.More()) return {};
        const auto face = TopoDS::Face(faces.Current());
        double u0, u1, v0, v1;
        BRepTools::UVBounds(face, u0, u1, v0, v1);
        gp_Pnt point;
        gp_Vec du, dv;
        BRepAdaptor_Surface(face).D1(std::midpoint(u0,u1), std::midpoint(v0,v1), point, du, dv);
        const auto normal = du.Crossed(dv);
        if (normal.SquareMagnitude() <= 1e-24) return {};
        gp_Trsf frame;
        frame.SetTransformation(gp_Ax3(point, gp_Dir(normal)));
        return TopLoc_Location(frame);
    } catch (const Standard_Failure&) { return {}; }
}

std::optional<StoppedShape> TryFinitePlanarStops(const TopoDS_Shape& stock, const TopoDS_Shape& source,
    const std::vector<TopoDS_Face>& stops, double signedThickness, double tolerance,
    const ContactShapeSet* solidFaces = nullptr)
{
    if (signedThickness == 0) return {};
    TopExp_Explorer faces(source, TopAbs_FACE);
    if (!faces.More()) return {};
    const auto face = TopoDS::Face(faces.Current());
    faces.Next();
    if (faces.More()) return {};
    const BRepAdaptor_Surface surface(face);
    const auto poles = SinglePatchPoles(surface);
    if (!poles) return {};

    gp_Pnt point;
    gp_Vec du, dv;
    double u0, u1, v0, v1;
    BRepTools::UVBounds(face, u0, u1, v0, v1);
    surface.D1(std::midpoint(u0,u1), std::midpoint(v0,v1), point, du, dv);
    const auto cross = du.Crossed(dv);
    if (cross.SquareMagnitude() <= Precision::SquareConfusion()) return {};
    const auto axis = cross.Normalized();
    const auto cone = NormalConeSlope(*poles, axis);
    if (!cone) return {};
    const bool reverse = (face.Orientation() == TopAbs_REVERSED) != (signedThickness < 0);
    const auto direction = reverse ? axis.Reversed() : axis;
    const double thickness = std::abs(signedThickness);

    auto remaining = stock;
    double bound = 0;
    for (auto stop : stops) {
        const BRepAdaptor_Surface stopSurface(stop);
        if (stopSurface.GetType() != GeomAbs_Plane) return {};
        const auto plane = stopSurface.Plane();
        auto forward = gp_Vec(plane.Axis().Direction());
        if (solidFaces && solidFaces->Contains(stop)) {
            // Only entrance caps cast a shadow. All faces still undergo the
            // final contact check, including almost parallel solid sides.
            const auto normal = gp_Vec(plane.XAxis().Direction()).Crossed(gp_Vec(plane.YAxis().Direction()));
            const auto outward = stop.Orientation() == TopAbs_REVERSED ? normal.Reversed() : normal;
            if (outward.Dot(direction) >= -*cone) continue;
        }
        if (forward.Dot(direction) < 0) forward.Reverse();
        const double advance = forward.Dot(direction);
        if (!(advance > *cone)) return {};
        for (const auto& pole : *poles)
            if (gp_Vec(plane.Location(), pole).Dot(forward) > tolerance) return {};

        // The cap uses the trimmed stop itself. Only the edge of the region
        // behind that cap uses the representative direction. Projecting
        // back to the cap can amplify the normal deviation at grazing angles.
        const double edgeBound = thickness * *cone * (1 + 1/advance);
        if (edgeBound > kContactJunctionReliefMm) return {};
        TopoDS_Shape patch;
        const auto contact = InsidePatch(remaining, stop, tolerance, patch, true);
        if (contact == Contact::Failed) return {};
        if (contact == Contact::None) continue;
        stop.Orientation(TopAbs_FORWARD);
        const double reach = thickness + edgeBound + 2*tolerance/advance;
        if (!CutShadow(remaining, stop, SweepDirection{direction*reach}, tolerance)) return {};
        bound = std::max(bound, edgeBound);
    }

    // Slivers separated beyond the stop cannot contribute to thickness.
    // A valid result must have one rooted component and keep the full start.
    TopoDS_Shape rooted;
    for (TopExp_Explorer pieces(remaining, TopAbs_SOLID); pieces.More(); pieces.Next()) {
        BRepAlgoAPI_Common connection;
        if (!Perform(connection, pieces.Current(), source)) return {};
        if (Area(connection.Shape()) <= tolerance*tolerance) continue;
        if (!rooted.IsNull()) return {};
        rooted = pieces.Current();
    }
    if (rooted.IsNull()) return {};
    BRepAlgoAPI_Cut lostStart;
    if (!Perform(lostStart, source, rooted) || Area(lostStart.Shape()) > tolerance*tolerance) return {};
    for (const auto& stop : stops) {
        TopoDS_Shape patch;
        if (InsidePatch(rooted, stop, tolerance, patch, true) != Contact::None) return {};
    }
    return StoppedShape{rooted, true, false, bound};
}

enum class ContactHandling { Trim, RequireClear, TrimAndSeparate };

base::Result<StoppedShape> FinalizeContactStop(StoppedShape result,
    const std::vector<TopoDS_Shape>& solidTargets, double tolerance, bool touchedEntrance,
    ContactHandling handling = ContactHandling::Trim)
{
    using Result = base::Result<StoppedShape>;
    for (const auto& obstacle : solidTargets) {
        if (OverlapsSolid(result.shape, obstacle, tolerance))
            return Result::Failure(ContactFailure("生成の開始側で既存部品と重なるか、停止後の干渉を解消できません。", result.contactOwners));
    }
    // The opt-in paths return material components. Validate each component
    // before passing its handle to a preview or a committed part.
    const bool separate = handling == ContactHandling::TrimAndSeparate
        && TopExp_Explorer(result.shape, TopAbs_SOLID).More();
    if (!separate && !OnlySolid(result.shape))
        return Result::Failure(ContactFailure("接触停止後の材料が複数に分かれるため、一つの部品として確定できません。", result.contactOwners));
    if (touchedEntrance) {
        // A cap on the starting plane can leave interior imprint edges from
        // the Boolean operations. Their inflated vertex tolerances can overlap
        // a separate boundary edge. Remove only internal topology whose removal
        // does not break connectivity, on a copy that shares no topology.
        auto cleaned = BRepBuilderAPI_Copy(result.shape, false, false).Shape();
        BRepTools::RemoveInternals(cleaned);
        result.shape = std::move(cleaned);
    }
    return Result::Success(std::move(result));
}

struct SheetContactCheck {
    TopoDS_Face face;
    Contact result;
};
bool SheetTouchesNormalStock(const TopoDS_Shape& stock, const TopoDS_Shape& sheet, const Bnd_Box& range,
    const TopLoc_Location& frame, const Bnd_Box& localRange, double tolerance,
    std::vector<SheetContactCheck>& sheetChecks)
{
    for (TopExp_Explorer faces(sheet, TopAbs_FACE); faces.More(); faces.Next()) {
        const auto face = TopoDS::Face(faces.Current());
        Bnd_Box bounds;
        BRepBndLib::Add(face, bounds, false);
        if (range.IsOut(bounds) || localRange.IsOut(ContactBoundsInFrame(face, frame))) continue;
        TopoDS_Shape patch;
        const auto contact = InsidePatch(stock, face, tolerance, patch, true);
        if (contact == Contact::Failed) return true;
        sheetChecks.push_back({face, contact});
        if (contact == Contact::Hit) return true;
    }
    return false;
}

// One planar entrance and straight side walls establish the origin of every sweep ray.
TopoDS_Face LinearStockEntrance(const TopoDS_Shape& stock, const gp_Vec& travel)
{
    TopoDS_Face start;
    for (TopExp_Explorer faces(stock, TopAbs_FACE); faces.More(); faces.Next()) {
        const auto face = TopoDS::Face(faces.Current());
        const BRepAdaptor_Surface surface(face);
        if (surface.GetType() == GeomAbs_Plane) {
            const auto plane = surface.Plane();
            auto normal = gp_Vec(plane.XAxis().Direction()).Crossed(gp_Vec(plane.YAxis().Direction()));
            if (face.Orientation() == TopAbs_REVERSED) normal.Reverse();
            if (normal.Dot(travel) < 0) {
                if (!start.IsNull() || !detail::IncomingPlane(face, travel)) return {};
                start = face;
            }
        } else if (surface.GetType() == GeomAbs_Cylinder) {
            if (gp_Vec(surface.Cylinder().Axis().Direction()).Crossed(travel).SquareMagnitude() != 0) return {};
        } else if (surface.GetType() == GeomAbs_SurfaceOfExtrusion) {
            if (gp_Vec(surface.Direction()).Crossed(travel).SquareMagnitude() != 0) return {};
        } else {
            // The stock must have a unique plane entrance, with no curved entrance along the same ray.
            return {};
        }
    }
    return start;
}

bool FaceWhollyAheadOfStart(const TopoDS_Face& face, const TopoDS_Shape& stock,
    const gp_Vec& travel, double tolerance)
{
    const auto entrance = LinearStockEntrance(stock, travel);
    if (entrance.IsNull()) return false;
    const auto plane = detail::IncomingPlane(entrance, travel);
    const gp_Dir forward(travel);
    if (!plane || !plane->Axis().Direction().IsParallel(forward, Precision::Angular())) return false;
    gp_Trsf toStartFrame;
    toStartFrame.SetTransformation(gp_Ax3(plane->Location(), forward));
    Bnd_Box bounds;
    BRepBndLib::AddOptimal(face.Moved(TopLoc_Location(toStartFrame)), bounds, false, false);
    return !bounds.IsVoid() && !bounds.IsOpen() && bounds.CornerMin().Z() >= -tolerance;
}

bool AllFacesBelongToSolids(const TopoDS_Shape& obstacle)
{
    if (obstacle.ShapeType() == TopAbs_SOLID) return true;
    ContactShapeSet allFaces, solidFaces;
    TopExp::MapShapes(obstacle, TopAbs_FACE, allFaces);
    for (TopExp_Explorer solids(obstacle, TopAbs_SOLID); solids.More(); solids.Next()) {
        TopExp::MapShapes(solids.Current(), TopAbs_FACE, solidFaces);
    }
    return !solidFaces.IsEmpty() && allFaces.Extent() == solidFaces.Extent();
}

} // namespace

std::optional<detail::StoppedShape> detail::TryLinearSolidEntrances(const TopoDS_Shape& stock, const gp_Vec& travel,
    const std::vector<ContactStopTarget>& targets, double tolerance)
try {
    const auto start = LinearStockEntrance(stock, travel);
    if (start.IsNull()) return {};
    Bnd_Box range;
    BRepBndLib::Add(stock, range, false);
    SolidContactSet contacts;
    std::vector<TopoDS_Shape> solids;
    for (const auto& target : targets) {
        TopoDS_Shape obstacle;
        if (target.face || !LookupShape(target.shape, obstacle)) return {};
        Bnd_Box bounds;
        BRepBndLib::Add(obstacle, bounds, false);
        if (range.IsOut(bounds)) continue;
        if (!AllFacesBelongToSolids(obstacle)) return {};
        contacts.obstacles.Add(obstacle);
        solids.push_back(obstacle);
    }
    const auto stopped = CutAtSolidEntrances(stock, start, contacts, 0, tolerance, EntranceCheck::Certified, &travel);
    if (!stopped) return {};
    const auto checked = FinalizeContactStop({*stopped, true}, solids, tolerance, false);
    if (!checked.HasValue()) return {};
    return checked.Value();
} catch (const Standard_Failure&) {
    return {};
}

namespace {
std::optional<StoppedShape> TryWholeSolidEntrances(const TopoDS_Shape& stock, const TopoDS_Shape& source,
    const std::vector<ContactStopTarget>& targets, const Bnd_Box& range,
    const TopLoc_Location& frame, const Bnd_Box& localRange, double signedThickness, double tolerance,
    std::vector<SheetContactCheck>& sheetChecks)
try {
    if (std::any_of(targets.begin(), targets.end(), [](const auto& target) { return target.face.has_value(); }))
        return {};
    std::vector<TopoDS_Shape> solids, sheets;
    for (const auto& target : targets) {
        TopoDS_Shape obstacle;
        if (!LookupShape(target.shape, obstacle)) return {};
        Bnd_Box bounds;
        BRepBndLib::Add(obstacle, bounds, false);
        if (range.IsOut(bounds)) continue;
        if (!TopExp_Explorer(obstacle, TopAbs_SOLID).More()) {
            sheets.push_back(obstacle);
            continue;
        }
        if (!AllFacesBelongToSolids(obstacle)) return {};
        solids.push_back(obstacle);
    }
    // For large groups, avoid paying for an additional Boolean pass before the
    // existing per-face contact checks. The regular path has no such limit.
    if (solids.size() < 2 || solids.size() > 5) return {};
    for (const auto& sheet : sheets) {
        if (SheetTouchesNormalStock(stock, sheet, range, frame, localRange, tolerance, sheetChecks)) return {};
    }

    SolidContactSet contacts;
    for (const auto& obstacle : solids) {
        // Tangent solids can imprint a new edge without removing any material.
        if (OverlapsSolid(stock, obstacle, tolerance)) contacts.obstacles.Add(obstacle);
    }
    if (contacts.obstacles.Extent() < 2) return {};
    const auto clipped = CutAtSolidEntrances(stock, source, contacts, signedThickness, tolerance, EntranceCheck::Planar);
    if (!clipped) return {};
    const auto checked = FinalizeContactStop({*clipped, true}, solids, tolerance, false);
    if (!checked.HasValue()) return {};
    auto result = checked.Value();
    const ShapeGuard guard{StoreShape(result.shape)};
    const auto solid = CheckSolidForExport(guard.handle, tolerance);
    if (!solid.HasValue() || !solid.Value().Ok()) return {};
    result.verifiedVolumeMm3 = solid.Value().volumeMm3;
    return result;
} catch (const Standard_Failure&) {
    return {};
}

enum class GuidePartitions { Try, Skip };

std::optional<StoppedShape> TryPlanesBeforeUnreachedStops(const TopoDS_Shape& stock, const TopoDS_Shape& source,
    const std::vector<ContactStopTarget>& targets, double tolerance, double thickness,
    std::span<const SheetContactCheck> nominalSheetChecks);

base::Result<StoppedShape> TrimAtContacts(const TopoDS_Shape& nominal, const TopoDS_Shape& source,
    const SweepDirection& sweep, const std::vector<ContactStopTarget>& targets, double tolerance,
    double fallbackThickness = 0, ContactHandling handling = ContactHandling::Trim,
    std::span<const SheetContactCheck> knownSheetChecks = {}, const detail::GuideJunctionRepair& repair = {},
    GuidePartitions guidePartitions = GuidePartitions::Try,
    std::vector<ContactStopTarget>* fittedFallbackTargets = nullptr)
{
    using Result = base::Result<StoppedShape>;
    StoppedShape result{nominal};
    std::vector<ContactStopTarget> fittedHits;
    const ContactStopTarget* lastFittedHit = nullptr;
    bool touchedEntrance = false;
    Bnd_Box range;
    BRepBndLib::Add(nominal, range, false);
    const auto* travel = std::get_if<gp_Vec>(&sweep);
    if (travel && guidePartitions == GuidePartitions::Try) {
        if (auto stopped = detail::TryPartitionedGuideStops(nominal, source, range, *travel, targets, tolerance, repair))
            return Result::Success(std::move(*stopped));
    }
    const auto starts = SweepEntrancePlanes(nominal, travel);
    const bool makesShadow = !std::holds_alternative<std::monostate>(sweep);
    const auto frame = makesShadow ? std::nullopt : ThicknessContactFrame(source);
    const auto localRange = frame ? ContactBoundsInFrame(nominal, *frame) : Bnd_Box{};
    std::vector<SheetContactCheck> nominalSheetChecks(knownSheetChecks.begin(), knownSheetChecks.end());
    if (frame && fallbackThickness != 0) {
        if (auto clipped = TryWholeSolidEntrances(nominal, source, targets, range, *frame, localRange,
                fallbackThickness, tolerance, nominalSheetChecks))
            return Result::Success(std::move(*clipped));
    }
    std::vector<TopoDS_Shape> solidTargets;
    std::vector<TopoDS_Face> separators;
    SolidContactSet solidContacts;
    std::vector<base::EntityId> contactOwners;
    for (const auto& target : targets) {
        TopoDS_Shape obstacle;
        if (!LookupShape(target.shape, obstacle))
            return Result::Failure(ContactFailure("停止面の形状を読み取れません。", {target.owner}));
        Bnd_Box bounds;
        BRepBndLib::Add(obstacle, bounds, false);
        if (range.IsOut(bounds)) continue;
        NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> faces;
        TopExp::MapShapes(obstacle, TopAbs_FACE, faces);
        if (target.face && *target.face >= static_cast<std::size_t>(faces.Extent()))
            return Result::Failure(ContactFailure("選んだフェイスが見つかりません。", {target.owner}));
        const bool solidBoundary = TopExp_Explorer(obstacle, TopAbs_SOLID).More();
        const bool wholeSolid = !target.face && solidBoundary;
        if (wholeSolid) solidTargets.push_back(obstacle);
        const auto atEntrance = [&](int i) {
            return solidBoundary && travel && detail::OnOccupiedEntrance(TopoDS::Face(faces(i)), *travel, starts, tolerance);
        };
        std::vector<int> order(static_cast<std::size_t>(faces.Extent()));
        std::iota(order.begin(), order.end(), 1);
        if (wholeSolid) std::stable_partition(order.begin(), order.end(), atEntrance);
        for (const int i : order) {
            if (target.face && *target.face != static_cast<std::size_t>(i - 1)) continue;
            auto face = TopoDS::Face(faces(i));
            if (travel) face.Orientation(TopAbs_FORWARD);
            if (travel && !IsTransverse(face, *travel)) continue;
            Bnd_Box faceBounds;
            BRepBndLib::Add(face, faceBounds, false);
            if (range.IsOut(faceBounds)) continue;
            if (frame && localRange.IsOut(ContactBoundsInFrame(face, *frame))) continue;
            TopoDS_Shape patch;
            const bool occupiedEntrance = atEntrance(i);
            // Only whole sheets against the untouched stock use these classifications.
            const bool checkNominalSheet = frame && fallbackThickness != 0 && !solidBoundary && !target.face
                && handling != ContactHandling::RequireClear;
            const auto cached = std::find_if(nominalSheetChecks.begin(), nominalSheetChecks.end(),
                [&](const auto& entry) { return checkNominalSheet && entry.face.IsEqual(face); });
            const auto contact = cached != nominalSheetChecks.end() ? cached->result
                : InsidePatch(result.shape, face, tolerance, patch, !makesShadow, occupiedEntrance,
                    handling == ContactHandling::RequireClear);
            if (checkNominalSheet && cached == nominalSheetChecks.end())
                nominalSheetChecks.push_back({face, contact});
            if (contact == Contact::None) continue;
            if (contact == Contact::Failed)
                return Result::Failure(ContactFailure("停止面と生成範囲の交差を計算できません。", {target.owner}));
            if (handling == ContactHandling::RequireClear)
                return Result::Failure(ContactFailure("平面で止めた後も別の停止面に接触しています。", {target.owner}));
            AddContactOwner(contactOwners, target.owner);
            if (!makesShadow) {
                if (fittedFallbackTargets && lastFittedHit != &target) {
                    fittedHits.push_back(target);
                    lastFittedHit = &target;
                }
                separators.push_back(face);
                if (solidBoundary) {
                    solidContacts.obstacles.Add(obstacle);
                    solidContacts.allowedFaces.Add(face);
                    solidContacts.usesFaceFilter |= target.face.has_value();
                } else {
                    solidContacts.touchesSheet = true;
                }
                continue;
            }
            auto cutResult = result.shape;
            const bool singleFaceStop = travel && targets.size() == 1 && (target.face || faces.Extent() == 1);
            bool stopped = occupiedEntrance && RemoveShadow(cutResult, face, sweep, tolerance);
            if (!stopped) stopped = singleFaceStop && TryPlanarShadow(cutResult, face, *travel, tolerance);
            if (!stopped) stopped = RemoveShadow(cutResult, patch, sweep, tolerance);
            // Some trimmed offset faces cannot form a closed swept solid after
            // intersection with the stock. A whole face ahead of the source
            // casts the same shadow inside the stock and keeps its native cap.
            if (!stopped && travel && FaceWhollyAheadOfStart(face, nominal, *travel, tolerance)) {
                cutResult = result.shape;
                stopped = RemoveShadow(cutResult, face, sweep, tolerance);
            }
            if (!stopped && !wholeSolid) {
                if (const auto* radial = std::get_if<RadialSweep>(&sweep)) {
                    cutResult = result.shape;
                    stopped = TryPlanarRadialShadow(cutResult, source, face, *radial, tolerance);
                }
            }
            if (!stopped && !travel) {
                cutResult = result.shape;
                stopped = KeepSourceSide(cutResult, source, {face}, tolerance);
            }
            if (!stopped) return Result::Failure(ContactFailure(travel
                ? "接触後に閉じた部品が残りません。距離、方向、停止面を確認してください。"
                : "曲面の法線方向では、停止面が材料を分ける位置で接触停止できます。停止面の範囲を確認してください。", {target.owner}));
            result = {cutResult, true};
            touchedEntrance = touchedEntrance || occupiedEntrance;
        }
        if (travel && wholeSolid) {
            // On rays that begin inside an existing solid the stop is at the
            // start. Face shadows remove the rear material, and the actual
            // obstacle removes the part already in its volume. An intermediate
            // split can include an occupied piece, so check connectivity last.
            const auto cut = detail::RemoveOccupiedMaterial(result.shape, obstacle, tolerance);
            if (!cut)
                return Result::Failure(ContactFailure("既存部品と重なった範囲を切り分けられません。", {target.owner}));
            if (!cut->IsSame(result.shape)) {
                const auto remaining = MaterialPieces(*cut);
                if (remaining.IsNull())
                    return Result::Failure(ContactFailure("生成範囲の材料が既存部品に占められ、残る部分がありません。", {target.owner}));
                AddContactOwner(contactOwners, target.owner);
                result = {remaining, true};
            }
        }
    }
    if (!separators.empty()) {
        if (frame && fallbackThickness != 0 && solidContacts.touchesSheet && !solidContacts.obstacles.IsEmpty()) {
            if (auto clipped = TryPlanesBeforeUnreachedStops(nominal, source, targets, tolerance, fallbackThickness,
                    nominalSheetChecks))
                return Result::Success(std::move(*clipped));
            if (!solidContacts.usesFaceFilter) {
                if (auto clipped = TryFinitePlanarStops(nominal, source, separators, fallbackThickness, tolerance, &solidContacts.allowedFaces)) {
                    clipped->contactOwners = std::move(contactOwners);
                    return FinalizeContactStop(std::move(*clipped), solidTargets, tolerance, false);
                }
            }
        }
        if (KeepSourceSide(result.shape, source, separators, tolerance)) {
            result.changed = true;
        } else if (const auto finite = TryFinitePlanarStops(result.shape, source, separators, fallbackThickness, tolerance)) {
            result = *finite;
        } else {
            const auto clipped = CutAtSolidEntrances(result.shape, source, solidContacts, fallbackThickness,
                tolerance, EntranceCheck::Certified, nullptr, handling == ContactHandling::TrimAndSeparate);
            if (!clipped) {
                if (fittedFallbackTargets) *fittedFallbackTargets = std::move(fittedHits);
                return Result::Failure(ContactFailure("この曲面では、停止面で材料全体を分けられる位置を指定してください。", contactOwners));
            }
            result = {*clipped, true};
        }
    }
    result.contactOwners = std::move(contactOwners);
    return FinalizeContactStop(std::move(result), solidTargets, tolerance, touchedEntrance, handling);
}

std::optional<StoppedShape> TryPlanesBeforeUnreachedStops(const TopoDS_Shape& stock, const TopoDS_Shape& source,
    const std::vector<ContactStopTarget>& targets, double tolerance, double thickness,
    std::span<const SheetContactCheck> nominalSheetChecks) try
{
    std::vector<ContactStopTarget> planes, remaining;
    for (const auto& target : targets) {
        TopoDS_Shape obstacle;
        if (!LookupShape(target.shape, obstacle)) return {};
        auto* group = &remaining;
        if (!target.face && !TopExp_Explorer(obstacle, TopAbs_SOLID).More()) {
            TopExp_Explorer faces(obstacle, TopAbs_FACE);
            if (faces.More()) {
                for (; faces.More(); faces.Next())
                    if (BRepAdaptor_Surface(TopoDS::Face(faces.Current())).GetType() != GeomAbs_Plane) break;
                if (!faces.More()) group = &planes;
            }
        }
        group->push_back(target);
    }
    if (planes.empty() || remaining.empty()) return {};
    // The plane-only attempt uses the same untouched stock, faces and tolerance.
    // It needs only the contact classification for each face.
    const auto stopped = TrimAtContacts(stock, source, {}, planes, tolerance, thickness,
        ContactHandling::Trim, nominalSheetChecks);
    if (!stopped.HasValue() || !stopped.Value().changed) return {};
    // The candidate is usable only when the remaining stops leave this stock
    // intact. A positive interior contact already disqualifies it; when no
    // face is hit, still check whole-solid overlap in FinalizeContactStop.
    const auto residual = TrimAtContacts(stopped.Value().shape, source, {}, remaining, tolerance,
        0, ContactHandling::RequireClear);
    if (!residual.HasValue() || residual.Value().changed || !residual.Value().shape.IsSame(stopped.Value().shape)) return {};
    return stopped.Value();
} catch (const Standard_Failure&) {
    return {};
}

} // namespace

base::Result<detail::StoppedShape> detail::TrimDirectionalContact(const TopoDS_Shape& stock, const TopoDS_Face& source,
    const gp_Vec& travel, const std::vector<ContactStopTarget>& targets, double tolerance, double signedThickness)
{
    return TrimAtContacts(stock, source, travel, targets, tolerance, signedThickness, ContactHandling::TrimAndSeparate);
}

namespace {

SweepDirection RadialThicknessTravel(const TopoDS_Face& face, const BRepAdaptor_Surface& surface,
    double length, double tolerance)
{
    const bool cylinder = surface.GetType() == GeomAbs_Cylinder;
    if (!cylinder && surface.GetType() != GeomAbs_Sphere) return {};
    const auto frame = cylinder ? surface.Cylinder().Position() : surface.Sphere().Position();
    const double radius = cylinder ? surface.Cylinder().Radius() : surface.Sphere().Radius();
    double u0, u1, v0, v1;
    BRepTools::UVBounds(face, u0, u1, v0, v1);
    gp_Pnt point;
    gp_Vec du, dv;
    surface.D1((u0 + u1) / 2, (v0 + v1) / 2, point, du, dv);
    const auto axis = gp_Vec(frame.Direction());
    auto radial = gp_Vec(frame.Location(), point);
    if (cylinder) radial -= axis * radial.Dot(axis);
    const double sign = du.Crossed(dv).Dot(radial) < 0 ? -1.0 : 1.0;
    const double amount = length * sign;
    const double scale = 1 + (amount + std::copysign(tolerance, amount)) / radius;
    if (!std::isfinite(scale) || scale <= 0) return {};
    gp_Mat matrix;
    for (int i = 1; i <= 3; ++i) for (int j = 1; j <= 3; ++j)
        matrix.SetValue(i, j, (i == j ? scale : 0.0)
            + (cylinder ? (1 - scale) * axis.XYZ().Coord(i) * axis.XYZ().Coord(j) : 0.0));
    const auto center = frame.Location().XYZ();
    return RadialSweep{gp_GTrsf(matrix, center - matrix * center)};
}

SweepDirection ThicknessTravel(const TopoDS_Shape& source, double thickness,
    fabrication::ThicknessPlacement placement, double tolerance)
{
    TopExp_Explorer faces(source, TopAbs_FACE);
    if (!faces.More()) return {};
    const auto face = TopoDS::Face(faces.Current());
    faces.Next();
    const BRepAdaptor_Surface surface(face);
    if (faces.More()) return {};
    const bool reverse = (face.Orientation() == TopAbs_REVERSED)
        != (placement == fabrication::ThicknessPlacement::Inside);
    const double signedLength = reverse ? -thickness : thickness;
    if (surface.GetType() == GeomAbs_Plane) {
        const auto plane = surface.Plane();
        // A reflected plane can have an indirect basis. Its axis can point
        // opposite the parameter normal that the thickness operation uses.
        const auto normal = gp_Vec(plane.XAxis().Direction()).Crossed(gp_Vec(plane.YAxis().Direction()));
        return normal * signedLength;
    }
    return RadialThicknessTravel(face, surface, signedLength, tolerance);
}

std::string CorrectionBeforeContact(const ThickenedSolid& stock, fabrication::ThicknessPlacement placement)
{
    if (!stock.corrected) return {};
    std::ostringstream report;
    report << '\n' << (placement == fabrication::ThicknessPlacement::Inside ? "内側" : "外側")
        << "の反対面に近似補正を適用しました。接触停止前の法線厚み（標本） "
        << std::fixed << std::setprecision(3)
        << stock.normalThicknessMinMm << "〜" << stock.normalThicknessMaxMm << " mm、位置ずれ最大 "
        << stock.maxOffsetDeviationMm << " mm / RMS " << stock.rmsOffsetDeviationMm << " mm。";
    return report.str();
}

base::Result<StoppedShape> RepairPlanarContactJunction(base::Result<StoppedShape> stopped,
    const TopoDS_Shape& contactStock, const TopoDS_Shape& source, const gp_Vec& travel,
    const std::vector<ContactStopTarget>& targets, double linear, double fallbackThickness,
    GuidePartitions guidePartitions = GuidePartitions::Try)
{
    using Result = base::Result<StoppedShape>;
    if (source.ShapeType() != TopAbs_FACE || !stopped.HasValue() || !stopped.Value().changed) return stopped;
    const auto relief = FindContactRelief(stopped.Value().shape, source, travel, linear, guidePartitions == GuidePartitions::Try);
    if (!relief) return stopped;
    if (guidePartitions == GuidePartitions::Skip && !detail::HasFullHeightContactJunctions(*relief, travel.Magnitude(), linear))
        return stopped;
    // Open multiple zero-width junctions in the valid stock before trimming
    // it again. Cutting the non-manifold result can leave imprinted edges.
    const bool cutStock = relief->uprightCount > 1;
    const auto axes = std::span{relief->axes};
    const auto cut = CutContactRelief(cutStock ? contactStock : stopped.Value().shape,
        cutStock ? axes.first(relief->uprightCount) : axes,
        linear, cutStock ? std::numbers::pi / 2 : 0);
    if (!cut) return stopped;
    auto candidate = *cut;
    if (cutStock) {
        const auto retry = TrimAtContacts(candidate, source, travel, targets, linear, fallbackThickness,
            ContactHandling::Trim, {}, {}, guidePartitions);
        if (!retry.HasValue() || !retry.Value().changed) return stopped;
        // Merge Boolean subdivisions before checking the complete boundary.
        ShapeUpgrade_UnifySameDomain unify(retry.Value().shape, true, true, false);
        unify.Build();
        const auto solid = OnlySolid(unify.Shape());
        if (!solid) return stopped;
        const auto startRelief = CutContactRelief(*solid, axes.subspan(relief->uprightCount), linear, 0);
        if (!startRelief) return stopped;
        candidate = *startRelief;
    }
    const ShapeGuard guard{StoreShape(candidate)};
    const auto check = CheckSolidForExport(guard.handle, linear);
    if (!check.HasValue() || !check.Value().Ok()) return stopped;
    return Result::Success({candidate, true, true, 0, check.Value().volumeMm3, stopped.Value().contactOwners});
}

std::optional<base::Result<StoppedShape>> TrimAfterRemovingOccupiedStart(
    const TopoDS_Shape& stock, const TopoDS_Shape& source, const gp_Vec& travel,
    const std::vector<ContactStopTarget>& targets, double linear, double fallbackThickness)
{
    const auto start = detail::TrimOccupiedPlanarStart(stock, source, travel, targets, linear);
    if (!start) return {};
    const auto retry = TrimAtContacts(start->shape, source, travel, targets, linear, fallbackThickness);
    if (!retry.HasValue()) return {};
    auto trimmed = retry.Value();
    trimmed.changed = true;
    for (const auto owner : start->contactOwners) AddContactOwner(trimmed.contactOwners, owner);
    return RepairPlanarContactJunction(base::Result<StoppedShape>::Success(std::move(trimmed), retry.Diagnostics()),
        start->shape, source, travel, targets, linear, fallbackThickness);
}

std::optional<base::Result<StoppedShape>> TryVerifiedPlanarStart(
    const TopoDS_Shape& stock, const TopoDS_Shape& source, const gp_Vec& travel,
    const std::vector<ContactStopTarget>& targets, double linear, double fallbackThickness) try
{
    if (targets.size() != 1 || targets.front().face || source.ShapeType() != TopAbs_FACE) return {};
    auto candidate = TrimAfterRemovingOccupiedStart(stock, source, travel, targets, linear, fallbackThickness);
    if (!candidate) return {};
    if (candidate->Value().verifiedVolumeMm3) return candidate;
    const ShapeGuard guard{StoreShape(candidate->Value().shape)};
    const auto volume = StoppedVolume(guard.handle, linear, true);
    if (!volume.HasValue()) return {};
    auto verified = candidate->Value();
    verified.verifiedVolumeMm3 = volume.Value();
    return base::Result<StoppedShape>::Success(std::move(verified), candidate->Diagnostics());
} catch (const Standard_Failure&) {
    return {};
}

std::optional<std::vector<base::EntityId>> DisconnectedThicknessStart(
    const TopoDS_Shape& source, const gp_Vec& travel,
    const std::vector<ContactStopTarget>& targets, double tolerance)
{
    const double depth=std::min(travel.Magnitude(),5*detail::kContactJunctionReliefMm);
    if (depth<=64*tolerance) return {};
    const auto advance=travel.Normalized()*depth;
    return detail::FindDisconnectedPlanarStart(source,targets,tolerance,[&](const TopoDS_Face& probe) {
        const auto solid=BRepPrimAPI_MakePrism(probe,advance,true).Shape();
        const auto clipped=TrimAtContacts(solid,probe,advance,targets,tolerance,depth);
        return clipped.HasValue() && !clipped.Value().changed;
    });
}

struct CorrectedContactTargets {
    std::vector<ContactStopTarget> targets;
    bool hasSolid = false;
};

std::optional<CorrectedContactTargets> StopsAheadOfCorrectedSource(const TopoDS_Shape& stock, const TopoDS_Shape& source,
    const gp_Vec& sweep, const std::vector<ContactStopTarget>& targets, double tolerance) try
{
    Bnd_Box range;
    BRepBndLib::Add(stock,range,false);
    CorrectedContactTargets checked;
    bool hasPlane = false;
    gp_Trsf sweepFrame;
    sweepFrame.SetTransformation(gp_Ax3(gp_Pnt(),gp_Dir(sweep)));
    const TopLoc_Location sweepLocation(sweepFrame);
    std::optional<Bnd_Box> sourceSweepBounds;
    for (const auto& target : targets) {
        TopoDS_Shape shape;
        if (!LookupShape(target.shape,shape)) return {};
        Bnd_Box bounds;
        BRepBndLib::Add(shape,bounds,false);
        if (range.IsOut(bounds)) continue;
        if (!target.face && shape.ShapeType()==TopAbs_SOLID) {
            if (!sourceSweepBounds) sourceSweepBounds = ContactBoundsInFrame(source,sweepLocation);
            const auto obstacle = ContactBoundsInFrame(shape,sweepLocation);
            if (sourceSweepBounds->IsOpen() || obstacle.IsOpen() ||
                sourceSweepBounds->GetZMax()+tolerance>=obstacle.GetZMin()) return {};
            checked.targets.push_back(target);
            checked.hasSolid = true;
            continue;
        }
        if (shape.ShapeType()!=TopAbs_FACE || (target.face && *target.face!=0)) return {};

        const BRepAdaptor_Surface surface(TopoDS::Face(shape));
        if (surface.GetType()!=GeomAbs_Plane) return {};
        const auto plane=surface.Plane();
        const double advance=sweep.Dot(gp_Vec(plane.Axis().Direction()));
        if (std::abs(advance)<=tolerance) return {};
        gp_Trsf frame;
        frame.SetTransformation(plane.Position());
        const auto start=ContactBoundsInFrame(source,TopLoc_Location(frame));
        if (start.IsOpen() || (advance>0 ? start.GetZMax()>=-tolerance : start.GetZMin()<=tolerance)) return {};
        // With the whole start on the approach side, the finite plane's
        // forward sweep removes just the material behind a real crossing.
        checked.targets.push_back({target.shape,{},target.owner});
        hasPlane = true;
    }
    if (!hasPlane) return {};
    return checked;
} catch (const Standard_Failure&) {
    return {};
}

base::Result<StoppedShape> StopAtPartialCurvedStart(const detail::ThicknessStartCoverage& coverage,
    const detail::CorrectedFitBoundary& fit, const std::optional<geometry::Vector3>& correctionSweep,
    bool corrected, double thickness, fabrication::ThicknessPlacement placement,
    const std::vector<ContactStopTarget>& targets, const geometry::GeometryTolerance& tolerance,
    std::string& correctionReport, domain::ThickenSideMethod sideMethod)
{
    using Result = base::Result<StoppedShape>;
    const auto refused = [&] {
        return Result::Failure(ContactFailure(
            "指定フェイスと重なる開始範囲を除いた後、閉じた厚みを作れません。", coverage.owners));
    };
    const double linear = tolerance.modelLinearMm;
    const double signedThickness = corrected ? 0 :
        (placement == fabrication::ThicknessPlacement::Inside ? -thickness : thickness);
    BRep_Builder builder;
    TopoDS_Compound components;
    builder.MakeCompound(components);
    StoppedShape result;
    result.changed = true;
    result.contactOwners = coverage.owners;
    for (TopExp_Explorer faces(coverage.remaining, TopAbs_FACE); faces.More(); faces.Next()) {
        const auto face = TopoDS::Face(faces.Current());
        if (!BRepCheck_Analyzer(face).IsValid()) return refused();
        const auto travel = correctionSweep
            ? SweepDirection{gp_Vec(correctionSweep->x, correctionSweep->y, correctionSweep->z)}
            : ThicknessTravel(face, thickness, placement, linear);
        TopoDS_Shape material;
        if (correctionSweep) {
            BRepPrimAPI_MakePrism prism(face, std::get<gp_Vec>(travel), true, true);
            if (!prism.IsDone()) return refused();
            auto solid = OnlySolid(prism.Shape());
            if (!solid || !BRepLib::OrientClosedSolid(*solid)) return refused();
            material = *solid;
        } else if (corrected) {
            const auto wall = detail::BuildFittedStartWall(fit, coverage.start, face, linear);
            if (!wall) return refused();
            material = *wall;
        } else {
            const ShapeGuard input{StoreShape(face)};
            const auto built = ThickenSurface(input.handle, thickness, placement, tolerance, false, sideMethod);
            if (!built.HasValue()) return refused();
            const ShapeGuard stock{built.Value().handle};
            if (!LookupShape(stock.handle, material)) return refused();
        }
        auto fitted = fit.source.IsNull() ? std::nullopt :
            detail::TryFittedContactAfterPartialStart(material, face, fit, targets, linear, correctionReport);
        if (!fitted && !coverage.selectedEntrance) return refused();
        const auto clipped = fitted ? Result::Success(std::move(*fitted)) :
            TrimAtContacts(material, face, travel, targets, linear, signedThickness, ContactHandling::TrimAndSeparate);
        if (!clipped.HasValue()) return Result::Failure(clipped.Diagnostics());
        for (TopExp_Explorer prior(components, TopAbs_SOLID); prior.More(); prior.Next()) {
            for (TopExp_Explorer next(clipped.Value().shape, TopAbs_SOLID); next.More(); next.Next()) {
                if (OverlapsSolid(next.Current(), prior.Current(), linear)) return refused();
            }
        }
        for (const auto owner : clipped.Value().contactOwners) AddContactOwner(result.contactOwners, owner);
        builder.Add(components, clipped.Value().shape);
        result.relievedJunction |= clipped.Value().relievedJunction;
        result.edgeProjectionBoundMm = std::max(result.edgeProjectionBoundMm, clipped.Value().edgeProjectionBoundMm);
    }
    result.shape = MaterialPieces(components);
    return result.shape.IsNull() ? refused() : Result::Success(std::move(result));
}

base::Result<StoppedShape> StopOneThickness(modeling::KernelShapeHandle sourceHandle,
    const TopoDS_Shape& source, double thickness, fabrication::ThicknessPlacement placement,
    const std::vector<ContactStopTarget>& targets, const geometry::GeometryTolerance& tolerance, bool correct,
    bool oneSided, bool separate, std::string& correctionReport, domain::ThickenSideMethod sideMethod)
{
    using Result = base::Result<StoppedShape>;
    auto coverage = detail::FindThicknessStartCoverage(source, placement, targets, tolerance.modelLinearMm);
    if (coverage.fullyCovered) {
        if (!oneSided) {
            // For centered thickness, a proven empty half can leave material on the other side.
            StoppedShape empty;
            empty.changed = true;
            empty.contactOwners = std::move(coverage.owners);
            return Result::Success(std::move(empty));
        }
        auto diagnostic = Failure("元の面全体から厚みを増やす側が既存部品に占有され、残る部分がありません。");
        diagnostic.entityIds = std::move(coverage.owners);
        return Result::Failure(std::move(diagnostic));
    }
    std::optional<geometry::Vector3> correctionSweep;
    detail::CorrectedFitBoundary fit;
    const bool checkOccupiedFit = correct && (!coverage.remaining.IsNull()
        || (oneSided && (targets.size() == 1 ? !targets.front().face : separate)));
    const auto nominal = detail::ThickenSurfaceWithCorrectionSweep(
        sourceHandle,thickness,placement,tolerance,correct,correctionSweep,checkOccupiedFit ? &fit : nullptr, sideMethod);
    if (!nominal.HasValue()) return Result::Failure(nominal.Diagnostics());
    const ShapeGuard owned{nominal.Value().handle};
    correctionReport += CorrectionBeforeContact(nominal.Value(), placement);
    if (!coverage.remaining.IsNull() && (coverage.selectedEntrance || !fit.source.IsNull())) {
        std::string partialReport;
        auto partial = StopAtPartialCurvedStart(coverage, fit, correctionSweep, nominal.Value().corrected,
            thickness, placement, targets, tolerance, partialReport, sideMethod);
        if (partial.HasValue() || coverage.selectedEntrance) {
            correctionReport += partialReport;
            return partial;
        }
    }
    TopoDS_Shape shape;
    if (!LookupShape(owned.handle, shape))
        return Result::Failure(Failure("厚みの下見を読み取れません。"));
    const auto sweep = ThicknessTravel(source, thickness, placement, tolerance.modelLinearMm);
    const double fallbackThickness = nominal.Value().corrected ? 0 :
        (placement == fabrication::ThicknessPlacement::Inside ? -thickness : thickness);
    const double linear = tolerance.modelLinearMm;
    if (!fit.source.IsNull() && targets.size() == 1) {
        const auto& target = targets.front();
        TopoDS_Shape obstacle;
        if (LookupShape(target.shape, obstacle) && obstacle.ShapeType() == TopAbs_SOLID) {
            if (const auto retained = detail::TrimOccupiedFittedStart(fit, TopoDS::Solid(obstacle), linear)) {
                StoppedShape stopped{*retained, true};
                AddContactOwner(stopped.contactOwners, target.owner);
                return Result::Success(std::move(stopped));
            }
        }
    }
    const auto* travel = std::get_if<gp_Vec>(&sweep);
    if (travel && oneSided && !correct) {
        if (auto owners = separate ? std::nullopt : DisconnectedThicknessStart(source,*travel,targets,linear)) {
            auto diagnostic = ContactFailure("既存部品が厚みの開始面を分けています。残る材料が離れるため、一つの部品として確定できません。",
                *owners);
            diagnostic.code = kContactStopSeparatedStart;
            return Result::Failure(std::move(diagnostic));
        }
        if (auto early = TryVerifiedPlanarStart(shape, source, *travel, targets, linear, fallbackThickness))
            return std::move(*early);
    }
    std::optional<CorrectedContactTargets> correctedTargets;
    gp_Vec correctedTravel;
    if (oneSided && correctionSweep) {
        correctedTravel = gp_Vec(correctionSweep->x,correctionSweep->y,correctionSweep->z);
        correctedTargets = StopsAheadOfCorrectedSource(shape,source,correctedTravel,targets,linear);
        // A finite sheet and a whole solid can split off a valid piece while
        // leaving stock behind the first hit. Use the actual sweep for this pair.
        if (correctedTargets && correctedTargets->hasSolid)
            return TrimAtContacts(shape,source,correctedTravel,correctedTargets->targets,linear);
    }
    // The other half of a centered planar thickness can connect these pieces.
    const bool deferConnectivityCheck = travel && !oneSided;
    const bool splitResult = (separate || deferConnectivityCheck) && !correct && !std::holds_alternative<RadialSweep>(sweep);
    const auto handling = splitResult ? ContactHandling::TrimAndSeparate : ContactHandling::Trim;
    detail::GuideJunctionRepair repair;
    if (travel && oneSided && !correct) {
        repair = [&](StoppedShape junction) -> std::optional<StoppedShape> {
            auto verified = RepairPlanarContactJunction(Result::Success(std::move(junction)), shape, source,
                *travel, targets, linear, fallbackThickness, GuidePartitions::Skip);
            return verified.HasValue() && verified.Value().relievedJunction ? std::optional(verified.Value()) : std::nullopt;
        };
    }
    std::vector<ContactStopTarget> fittedTargets;
    auto* fittedFallback = separate && targets.size()>1 && !fit.source.IsNull() ? &fittedTargets : nullptr;
    auto stopped = TrimAtContacts(shape, source, sweep, targets, linear, fallbackThickness, handling, {}, repair,
                                   GuidePartitions::Try, fittedFallback);
    if (!stopped.HasValue() && correctedTargets) {
        auto retry = TrimAtContacts(shape,source,correctedTravel,correctedTargets->targets,linear);
        if (retry.HasValue() && retry.Value().changed) return retry;
    }
    if (!stopped.HasValue() && fittedTargets.size()>1)
        if (auto fitted = detail::TryFittedThicknessContact(shape, fit, fittedTargets, linear, correctionReport))
            return Result::Success(std::move(*fitted));
    if (!stopped.HasValue() && travel) {
        if (auto retry = TrimAfterRemovingOccupiedStart(shape, source, *travel, targets, linear, fallbackThickness))
            return std::move(*retry);
    }
    if (travel && (!stopped.HasValue() || (OnlySolid(stopped.Value().shape) && !stopped.Value().relievedJunction)))
        return RepairPlanarContactJunction(std::move(stopped), shape, source, *travel, targets, linear,
        fallbackThickness);
    return stopped;
}
#endif
} // namespace

#ifdef KACHACAD_V2_WITH_OCCT
bool detail::CutLinearShadow(TopoDS_Shape& stock, const TopoDS_Face& face, const gp_Vec& travel, double tolerance)
{
    return CutShadow(stock, face, SweepDirection{travel}, tolerance);
}

bool detail::AppendGuideShadowCutters(const TopoDS_Shape& stock, const TopoDS_Face& face,
    const gp_Vec& travel, double tolerance, NCollection_List<TopoDS_Shape>& cutters)
{
    TopoDS_Shape patch;
    const auto contact = InsidePatch(stock, face, tolerance, patch);
    if (contact == Contact::Failed) return false;
    if (contact == Contact::None) return true;
    for (TopExp_Explorer pieces(patch, TopAbs_FACE); pieces.More(); pieces.Next()) {
        const auto profiles = ShadowProfiles(TopoDS::Face(pieces.Current()), SweepDirection{travel}, tolerance);
        if (!profiles) return false;
        for (const auto& profile : *profiles) {
            auto shadow = StartShadow(profile, SweepDirection{travel}, tolerance);
            if (!shadow || !BRepLib::OrientClosedSolid(*shadow) || !BRepCheck_Analyzer(*shadow).IsValid())
                return false;
            cutters.Append(*shadow);
        }
    }
    return true;
}
#endif

base::Result<ExtrudeBuildResult> StopExtrusionAtContacts(const ExtrudeBuildResult& nominal,
    const geometry::Vector3& direction, double travelMm, const std::vector<ContactStopTarget>& targets,
    const geometry::GeometryTolerance& tolerance)
{
    using Result = base::Result<ExtrudeBuildResult>;
#ifdef KACHACAD_V2_WITH_OCCT
    ExtrudeBuildResult result;
    bool relieved = false;
    const auto refuse = [&](const auto& diagnostics) {
        for (const auto& part : result.parts) ReleaseShape(part.handle);
        return Result::Failure(diagnostics);
    };
    if (nominal.parts.empty() || !direction.IsFinite() || direction.Length() <= 1e-12
        || !std::isfinite(travelMm) || std::abs(travelMm) <= tolerance.modelLinearMm)
        return Result::Failure(Failure("押し出しの距離・方向・元形状を確認してください。"));
    const auto step = geometry::Normalized(direction, 1e-12) * travelMm;
    const gp_Vec travel(step.x, step.y, step.z);
    try {
        for (const auto& part : nominal.parts) {
            TopoDS_Shape shape;
            if (!LookupShape(part.handle, shape)) return refuse(Failure("押し出しの下見を読み取れません。"));
            const auto direct=TryCurvedShadow(shape,part.volumeMm3,travel,targets,tolerance.modelLinearMm);
            auto stopped = direct ? base::Result<StoppedShape>::Success(*direct)
                : TrimAtContacts(shape, {}, travel, targets, tolerance.modelLinearMm,
                    0, ContactHandling::TrimAndSeparate);
            if (!stopped.HasValue()) {
                if (const auto cut = detail::TryLinearSolidEntrances(shape, travel, targets, tolerance.modelLinearMm))
                    stopped = base::Result<StoppedShape>::Success(*cut);
            }
            if (!stopped.HasValue()) return refuse(stopped.Diagnostics());
            auto retained = stopped.Value();
            relieved |= detail::RelieveStandalonePlanarStart(retained,shape,travel,tolerance.modelLinearMm);
            const auto components = detail::ContactPieces(retained.shape,true);
            if (components.empty())
                return refuse(ContactFailure("接触停止後に立体が残りません。", retained.contactOwners));
            const auto verifiedVolume = components.size() == 1 ? retained.verifiedVolumeMm3 : std::nullopt;
            for (const auto& component : components) {
                ShapeGuard owned{StoreShape(component)};
                const auto volume = verifiedVolume ? base::Result<double>::Success(*verifiedVolume)
                    : StoppedVolume(owned.handle, tolerance.modelLinearMm, retained.changed);
                if (!volume.HasValue())
                    return refuse(WithContactOwners(volume.FirstDiagnostic(), retained.contactOwners));
                NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> faces;
                TopExp::MapShapes(component, TopAbs_FACE, faces);
                result.parts.push_back({owned.handle, volume.Value(), static_cast<std::size_t>(faces.Extent()), {}});
                owned.handle = {};
                result.totalVolumeMm3 += volume.Value();
                result.totalFaceCount += result.parts.back().faceCount;
            }
        }
        if (relieved) return Result::Success(std::move(result),
            {base::MakeInformation("KER-I006", "線で接していた箇所に、半径0.001 mmの逃げを設けました。")});
        return Result::Success(std::move(result));
    } catch (const Standard_Failure&) {
        return refuse(Failure("形状の演算中にエラーが起きました。"));
    }
#else
    return Result::Failure(Failure("このビルドでは立体計算を使用できません。"));
#endif
}

#ifdef KACHACAD_V2_WITH_OCCT
base::Result<detail::StoppedShape> detail::BuildStoppedThicknessShape(modeling::KernelShapeHandle sourceHandle,
    double thickness, fabrication::ThicknessPlacement placement, const std::vector<ContactStopTarget>& targets,
    const geometry::GeometryTolerance& tolerance, bool correctOpposite, bool separate, std::string& correctionReport, domain::ThickenSideMethod sideMethod)
{
    using Result = base::Result<StoppedShape>;
    TopoDS_Shape source;
    if (!LookupShape(sourceHandle, source)) return Result::Failure(Failure("元の面を読み取れません。"));
    const bool centered = placement == fabrication::ThicknessPlacement::Centered;
    auto first = StopOneThickness(sourceHandle, source, centered ? thickness / 2 : thickness,
        centered ? fabrication::ThicknessPlacement::Outside : placement, targets, tolerance, correctOpposite,
        !centered, separate && !centered, correctionReport, sideMethod);
    if (!first.HasValue() || !centered) return first;

    auto result = first.Value();
    const auto second = StopOneThickness(sourceHandle, source, thickness / 2,
        fabrication::ThicknessPlacement::Inside, targets, tolerance, correctOpposite, false, false, correctionReport, sideMethod);
    if (!second.HasValue()) return Result::Failure(second.Diagnostics());
    auto other = second.Value();
    if (result.shape.IsNull()) std::swap(result, other);
    for (const auto owner : other.contactOwners) AddContactOwner(result.contactOwners, owner);
    if (result.shape.IsNull())
        return Result::Failure(ContactFailure("元の面の両側が既存部品に占有され、厚みを付ける部分がありません。", result.contactOwners));
    result.changed = result.changed || other.changed;
    result.relievedJunction = result.relievedJunction || other.relievedJunction;
    result.edgeProjectionBoundMm = std::max(result.edgeProjectionBoundMm, other.edgeProjectionBoundMm);
    result.verifiedVolumeMm3.reset();
    if (!other.shape.IsNull()) {
        BRepAlgoAPI_Fuse fuse;
        if (!Perform(fuse, result.shape, other.shape) || !TopExp_Explorer(fuse.Shape(), TopAbs_SOLID).More())
            return Result::Failure(ContactFailure("両側の厚みを閉じた部品へ結合できません。", result.contactOwners));
        result.shape = MaterialPieces(fuse.Shape());
    }
    if (!separate && !OnlySolid(result.shape))
        return Result::Failure(ContactFailure("接触停止後の材料が複数に分かれるため、一つの部品として確定できません。", result.contactOwners));
    return Result::Success(std::move(result));
}
#endif
} // namespace kachakacha::v2::kernel
