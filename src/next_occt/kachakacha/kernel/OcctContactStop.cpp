#include "kachakacha/kernel/OcctContactStop.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctSolidExport.h"

#include <cmath>
#include <variant>

#ifdef KACHACAD_V2_WITH_OCCT
#include <BOPAlgo_Splitter.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_GTransform.hxx>
#include <BRepBuilderAPI_MakeSolid.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepFill.hxx>
#include <BRepGProp.hxx>
#include <BRepLib.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepTools.hxx>
#include <BRep_Tool.hxx>
#include <BRep_Builder.hxx>
#include <Bnd_Box.hxx>
#include <GProp_GProps.hxx>
#include <NCollection_IndexedMap.hxx>
#include <NCollection_List.hxx>
#include <Standard_Failure.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <gp_GTrsf.hxx>
#include <gp_Cylinder.hxx>
#include <gp_Mat.hxx>
#endif

namespace kachakacha::v2::kernel {
namespace {
base::Diagnostic Failure(const char* detail)
{
    return base::MakeError("KER-E006", "接触で止めた閉じた立体を作れません。", detail);
}

#ifdef KACHACAD_V2_WITH_OCCT
struct ShapeGuard {
    modeling::KernelShapeHandle handle;
    ~ShapeGuard() { if (handle.Valid()) ReleaseShape(handle); }
};

template<class Operation>
bool Perform(Operation& operation, const TopoDS_Shape& a, const TopoDS_Shape& b)
{
    NCollection_List<TopoDS_Shape> arguments, tools;
    arguments.Append(a);
    tools.Append(b);
    operation.SetArguments(arguments);
    operation.SetTools(tools);
    operation.SetNonDestructive(true);
    operation.Build();
    return operation.IsDone() && !operation.HasErrors();
}

double Area(const TopoDS_Shape& shape)
{
    GProp_GProps properties;
    BRepGProp::SurfaceProperties(shape, properties, true);
    return properties.Mass();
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

enum class Contact { None, Hit, Failed };

Contact InsidePatch(const TopoDS_Shape& solid, const TopoDS_Face& face,
    double areaLimit, TopoDS_Shape& inside)
{
    BRepAlgoAPI_Common intersection;
    if (!Perform(intersection, solid, face)) return Contact::Failed;
    if (Area(intersection.Shape()) <= areaLimit) return Contact::None;
    // Coincident joins at the beginning, along the sides or at the nominal
    // end are already in contact. They must not shadow their own sweep.
    BRepAlgoAPI_Cut interior;
    if (!Perform(interior, intersection.Shape(), FacesOf(solid))) return Contact::Failed;
    inside = interior.Shape();
    return Area(inside) > areaLimit ? Contact::Hit : Contact::None;
}

std::optional<TopoDS_Solid> OnlySolid(const TopoDS_Shape& shape)
{
    TopExp_Explorer solids(shape, TopAbs_SOLID);
    if (!solids.More()) return {};
    const auto solid = TopoDS::Solid(solids.Current());
    solids.Next();
    return solids.More() ? std::nullopt : std::optional(solid);
}

bool IsTransverse(const TopoDS_Face& face, const gp_Vec& travel)
{
    const BRepAdaptor_Surface surface(face);
    return surface.GetType() != GeomAbs_Plane
        || std::abs(gp_Vec(surface.Plane().Axis().Direction()).Dot(travel)) > travel.Magnitude() * 1e-10;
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

bool RemoveShadow(TopoDS_Shape& result, const TopoDS_Shape& patch, const SweepDirection& sweep, double tolerance)
{
    for (TopExp_Explorer faces(patch, TopAbs_FACE); faces.More(); faces.Next()) {
        auto shadow = StartShadow(TopoDS::Face(faces.Current()), sweep, tolerance);
        if (!shadow || !BRepLib::OrientClosedSolid(*shadow) || !BRepCheck_Analyzer(*shadow).IsValid()) return false;
        BRepAlgoAPI_Cut cut;
        if (!Perform(cut, result, *shadow)) return false;
        const auto remaining = OnlySolid(cut.Shape());
        if (!remaining) return false;
        result = *remaining;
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
    const std::vector<TopoDS_Face>& separators, double areaLimit)
{
    BOPAlgo_Splitter split;
    split.SetNonDestructive(true);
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
        if (Area(connection.Shape()) <= areaLimit) continue;
        if (!kept.IsNull()) return false;
        kept = solids.Current();
    }
    if (count < 2 || kept.IsNull()) return false;
    for (const auto& separator : separators) {
        TopoDS_Shape remaining;
        if (InsidePatch(kept, separator, areaLimit, remaining) != Contact::None) return false;
    }
    result = kept;
    return true;
}

bool OverlapsSolid(const TopoDS_Shape& result, const TopoDS_Shape& obstacle, double tolerance)
{
    if (!TopExp_Explorer(obstacle, TopAbs_SOLID).More()) return false;
    BRepAlgoAPI_Common common;
    if (!Perform(common, result, obstacle)) return true;
    GProp_GProps volume;
    BRepGProp::VolumeProperties(common.Shape(), volume, true);
    return std::abs(volume.Mass()) > tolerance * tolerance * tolerance;
}

struct StoppedShape {
    TopoDS_Shape shape;
    bool changed = false;
};

base::Result<StoppedShape> TrimAtContacts(const TopoDS_Shape& nominal, const TopoDS_Shape& source,
    const SweepDirection& sweep, const std::vector<ContactStopTarget>& targets, double tolerance)
{
    using Result = base::Result<StoppedShape>;
    StoppedShape result{nominal};
    Bnd_Box range;
    BRepBndLib::Add(nominal, range, false);
    const auto* travel = std::get_if<gp_Vec>(&sweep);
    const bool makesShadow = !std::holds_alternative<std::monostate>(sweep);
    std::vector<TopoDS_Shape> solidTargets;
    std::vector<TopoDS_Face> separators;
    for (const auto& target : targets) {
        TopoDS_Shape obstacle;
        if (!LookupShape(target.shape, obstacle))
            return Result::Failure(Failure("停止面の形状を読み取れません。"));
        Bnd_Box bounds;
        BRepBndLib::Add(obstacle, bounds, false);
        if (range.IsOut(bounds)) continue;
        NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> faces;
        TopExp::MapShapes(obstacle, TopAbs_FACE, faces);
        if (target.face && *target.face >= static_cast<std::size_t>(faces.Extent()))
            return Result::Failure(Failure("選んだフェイスが見つかりません。"));
        if (!target.face) solidTargets.push_back(obstacle);
        for (int i = 1; i <= faces.Extent(); ++i) {
            if (target.face && *target.face != static_cast<std::size_t>(i - 1)) continue;
            const auto face = TopoDS::Face(faces(i));
            if (travel && !IsTransverse(face, *travel)) continue;
            Bnd_Box faceBounds;
            BRepBndLib::Add(face, faceBounds, false);
            if (range.IsOut(faceBounds)) continue;
            TopoDS_Shape patch;
            const auto contact = InsidePatch(result.shape, face, tolerance * tolerance, patch);
            if (contact == Contact::None) continue;
            if (contact == Contact::Failed)
                return Result::Failure(Failure("停止面と生成範囲の交差を計算できません。"));
            if (!makesShadow) {
                separators.push_back(face);
                continue;
            }
            auto cutResult = result.shape;
            const bool singleFaceStop = travel && targets.size() == 1 && (target.face || faces.Extent() == 1);
            bool stopped = singleFaceStop && TryPlanarShadow(cutResult, face, *travel, tolerance);
            if (!stopped) stopped = RemoveShadow(cutResult, patch, sweep, tolerance);
            if (!stopped && !travel) {
                cutResult = result.shape;
                stopped = KeepSourceSide(cutResult, source, {face}, tolerance * tolerance);
            }
            if (!stopped) return Result::Failure(Failure(travel
                ? "接触後に閉じた部品が残りません。距離、方向、停止面を確認してください。"
                : "曲面の法線方向では、停止面が材料を分ける位置で接触停止できます。停止面の範囲を確認してください。"));
            result = {cutResult, true};
        }
    }
    if (!separators.empty()) {
        if (!KeepSourceSide(result.shape, source, separators, tolerance * tolerance))
            return Result::Failure(Failure("この曲面では、停止面で材料全体を分けられる位置を指定してください。"));
        result.changed = true;
    }
    for (const auto& obstacle : solidTargets) {
        if (OverlapsSolid(result.shape, obstacle, tolerance))
            return Result::Failure(Failure("生成の開始側で既存部品と重なるか、停止後の干渉を解消できません。"));
    }
    return Result::Success(std::move(result));
}

base::Result<double> StoppedVolume(modeling::KernelShapeHandle handle, double tolerance, bool changed)
{
    if (!changed) return ShapeVolume(handle);
    const auto check = CheckSolidForExport(handle, tolerance);
    if (!check.HasValue() || !check.Value().Ok())
        return base::Result<double>::Failure(Failure("停止後の閉鎖性・体積・自己交差の検査に失敗しました。"));
    return base::Result<double>::Success(check.Value().volumeMm3);
}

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
    if (surface.GetType() == GeomAbs_Plane) return gp_Vec(surface.Plane().Axis().Direction()) * signedLength;
    return RadialThicknessTravel(face, surface, signedLength, tolerance);
}

base::Result<StoppedShape> StopOneThickness(modeling::KernelShapeHandle sourceHandle,
    const TopoDS_Shape& source, double thickness, fabrication::ThicknessPlacement placement,
    const std::vector<ContactStopTarget>& targets, const geometry::GeometryTolerance& tolerance, bool correct)
{
    using Result = base::Result<StoppedShape>;
    const auto nominal = ThickenSurface(sourceHandle, thickness, placement, tolerance, correct);
    if (!nominal.HasValue()) return Result::Failure(nominal.Diagnostics());
    const ShapeGuard owned{nominal.Value().handle};
    TopoDS_Shape shape;
    if (!LookupShape(owned.handle, shape))
        return Result::Failure(Failure("厚みの下見を読み取れません。"));
    return TrimAtContacts(shape, source, ThicknessTravel(source, thickness, placement, tolerance.modelLinearMm), targets,
        tolerance.modelLinearMm);
}
#endif
} // namespace

base::Result<ExtrudeBuildResult> StopExtrusionAtContacts(const ExtrudeBuildResult& nominal,
    const geometry::Vector3& direction, double travelMm, const std::vector<ContactStopTarget>& targets,
    const geometry::GeometryTolerance& tolerance)
{
    using Result = base::Result<ExtrudeBuildResult>;
#ifdef KACHACAD_V2_WITH_OCCT
    ExtrudeBuildResult result;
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
            const auto stopped = TrimAtContacts(shape, {}, travel, targets, tolerance.modelLinearMm);
            if (!stopped.HasValue()) return refuse(stopped.Diagnostics());
            const auto handle = StoreShape(stopped.Value().shape);
            const auto volume = StoppedVolume(handle, tolerance.modelLinearMm, stopped.Value().changed);
            if (!volume.HasValue()) {
                ReleaseShape(handle);
                return refuse(volume.Diagnostics());
            }
            NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> faces;
            TopExp::MapShapes(stopped.Value().shape, TopAbs_FACE, faces);
            result.parts.push_back({handle, volume.Value(), static_cast<std::size_t>(faces.Extent()), {}});
            result.totalVolumeMm3 += volume.Value();
            result.totalFaceCount += result.parts.back().faceCount;
        }
        return Result::Success(std::move(result));
    } catch (const Standard_Failure&) {
        return refuse(Failure("形状の演算中にエラーが起きました。"));
    }
#else
    return Result::Failure(Failure("このビルドでは立体計算を使用できません。"));
#endif
}

base::Result<ThickenedSolid> ThickenUntilContact(modeling::KernelShapeHandle sourceHandle, double thickness,
    fabrication::ThicknessPlacement placement, const std::vector<ContactStopTarget>& targets,
    const geometry::GeometryTolerance& tolerance, bool correctOpposite)
{
    using Result = base::Result<ThickenedSolid>;
#ifdef KACHACAD_V2_WITH_OCCT
    if (targets.empty()) return ThickenSurface(sourceHandle, thickness, placement, tolerance, correctOpposite);
    try {
        TopoDS_Shape source;
        if (!LookupShape(sourceHandle, source)) return Result::Failure(Failure("元の面を読み取れません。"));
        const bool centered = placement == fabrication::ThicknessPlacement::Centered;
        const auto first = StopOneThickness(sourceHandle, source, centered ? thickness / 2 : thickness,
            centered ? fabrication::ThicknessPlacement::Outside : placement, targets, tolerance, correctOpposite);
        if (!first.HasValue()) return Result::Failure(first.Diagnostics());
        auto shape = first.Value().shape;
        if (centered) {
            const auto second = StopOneThickness(sourceHandle, source, thickness / 2,
                fabrication::ThicknessPlacement::Inside, targets, tolerance, correctOpposite);
            if (!second.HasValue()) return Result::Failure(second.Diagnostics());
            BRepAlgoAPI_Fuse fuse;
            if (!Perform(fuse, shape, second.Value().shape) || !OnlySolid(fuse.Shape()))
                return Result::Failure(Failure("両側の厚みを閉じた部品へ結合できません。"));
            shape = *OnlySolid(fuse.Shape());
        }
        const auto handle = StoreShape(shape);
        const auto volume = StoppedVolume(handle, tolerance.modelLinearMm, centered || first.Value().changed);
        if (!volume.HasValue()) {
            ReleaseShape(handle);
            return Result::Failure(volume.Diagnostics());
        }
        ThickenedSolid result;
        result.handle = handle;
        result.volumeMm3 = volume.Value();
        result.thicknessMm = thickness;
        const auto wires = OutputBoundaryWires(handle, tolerance.modelLinearMm);
        if (wires.HasValue())
            for (const auto& wire : wires.Value()) result.edges.insert(result.edges.end(), wire.begin(), wire.end());
        return Result::Success(std::move(result));
    } catch (const Standard_Failure&) {
        return Result::Failure(Failure("形状の演算中にエラーが起きました。"));
    }
#else
    return Result::Failure(Failure("このビルドでは立体計算を使用できません。"));
#endif
}
} // namespace kachakacha::v2::kernel
