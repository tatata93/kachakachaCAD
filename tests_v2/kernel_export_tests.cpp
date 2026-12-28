// 部品の書き出し(AT-EXP-010 / 011)。
//
// STEP と STL を同じ形から出し、体積と外接箱が一致することを見る。
// 出せない形は断り、0バイトのファイルを残さない。
#include "kachakacha/base/TestHarness.h"
#include "kachakacha/io/AtomicFile.h"
#include "kachakacha/kernel/OcctBoolean.h"
#include "kachakacha/kernel/OcctExtrude.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctSolidExport.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctTessellate.h"
#include "kachakacha/kernel/OcctMeshCache.h"
#include "kachakacha/kernel/OcctBoundaryDistance.h"
#include "kachakacha/kernel/OcctTrimmedExtents.h"
#include "kachakacha/kernel/OcctShapeTransfer.h"
#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctStepRoundTrip.h"
#include <BRep_Builder.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepPrimAPI_MakeSphere.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_NurbsConvert.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepLib.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Geom_BezierSurface.hxx>
#include <Geom_OffsetSurface.hxx>
#include <Geom_BezierCurve.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_Circle.hxx>
#include <gp_Circ.hxx>
#include <Geom2d_Line.hxx>
#include <Geom2d_BSplineCurve.hxx>
#include <Geom2d_TrimmedCurve.hxx>
#include <GC_MakeSegment2d.hxx>
#include <Geom2d_Curve.hxx>
#include <NCollection_Array1.hxx>
#include <NCollection_Array2.hxx>
#include <gp_Pnt2d.hxx>
#include <gp_Vec2d.hxx>
#include <gp_Dir2d.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopLoc_Location.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepTools.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>
#include <TopoDS_Vertex.hxx>
#include <TopoDS.hxx>
#include <BRep_Tool.hxx>
#include <gp_Ax2.hxx>
#include <gp_Pnt.hxx>
#include <gp_Pln.hxx>
#include <gp_Trsf.hxx>
#include <STEPControl_Reader.hxx>
#include <STEPControl_Writer.hxx>
#include <IFSelect_ReturnStatus.hxx>
#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <sstream>
#include <vector>

using kachakacha::v2::geometry::CurveSegment;
using kachakacha::v2::geometry::GeometryTolerance;
using kachakacha::v2::geometry::Vector3;
using kachakacha::v2::geometry::kPi;
using kachakacha::v2::kernel::BuildBinaryStl;
using kachakacha::v2::kernel::BuildExtrude;
using kachakacha::v2::kernel::BuildStepText;
using kachakacha::v2::kernel::CheckSolidForExport;
using kachakacha::v2::kernel::ClearShapeCache;
using kachakacha::v2::kernel::MeasureMesh;
using kachakacha::v2::modeling::AnalyzeExtrudeRequest;
using kachakacha::v2::modeling::ExtrudeDirectionMode;
using kachakacha::v2::modeling::ExtrudeExtentMode;
using kachakacha::v2::modeling::ExtrudeProfile;
using kachakacha::v2::modeling::ExtrudeRequest;
using kachakacha::v2::modeling::KernelShapeHandle;
using kachakacha::v2::test::Require;
using kachakacha::v2::test::RequireEqual;
using kachakacha::v2::test::RequireNear;

namespace {

[[maybe_unused]] [[nodiscard]] GeometryTolerance Tolerance()
{
    GeometryTolerance tolerance;
    tolerance.modelLinearMm = 1.0e-6;
    return tolerance;
}

[[maybe_unused]] [[nodiscard]] CurveSegment Line(Vector3 a, Vector3 b)
{
    const auto made = CurveSegment::MakeLine(a, b);
    Require(made.HasValue(), "直線が作れること");
    return made.Value();
}

[[maybe_unused]] [[nodiscard]] ExtrudeProfile Rectangle(double x0, double y0, double x1,
    double y1)
{
    ExtrudeProfile profile;
    profile.closed = true;
    profile.segments = {
        Line({x0, y0, 0}, {x1, y0, 0}),
        Line({x1, y0, 0}, {x1, y1, 0}),
        Line({x1, y1, 0}, {x0, y1, 0}),
        Line({x0, y1, 0}, {x0, y0, 0}),
    };
    return profile;
}

[[maybe_unused]] [[nodiscard]] std::string FirstCode(
    const std::vector<kachakacha::v2::base::Diagnostic>& diagnostics)
{
    return diagnostics.empty() ? std::string("(なし)") : diagnostics.front().code;
}

[[maybe_unused]] [[nodiscard]] KernelShapeHandle MakeBox(double width, double depth,
    double height)
{
    ExtrudeRequest request;
    request.profiles = {Rectangle(0, 0, width, depth)};
    request.directionMode = ExtrudeDirectionMode::WorldZ;
    request.extent = ExtrudeExtentMode::Distance;
    request.distanceMm = height;
    request.outputs.part = true;
    auto analysis = AnalyzeExtrudeRequest(request, Tolerance());
    Require(analysis.HasValue(), "入力検査が通ること");
    auto built = BuildExtrude(request, analysis.Value(), Tolerance());
    Require(built.HasValue(), "箱が作れること");
    return built.Value().parts.front().handle;
}

[[maybe_unused]] [[nodiscard]] KernelShapeHandle MakeCylinder(double radius,
    double height)
{
    ExtrudeProfile profile;
    profile.closed = true;
    const auto circle =
        CurveSegment::MakeCircle({0, 0, 0}, {0, 0, 1}, {1, 0, 0}, radius);
    Require(circle.HasValue(), "円が作れること");
    profile.segments = {circle.Value()};
    ExtrudeRequest request;
    request.profiles = {profile};
    request.directionMode = ExtrudeDirectionMode::WorldZ;
    request.extent = ExtrudeExtentMode::Distance;
    request.distanceMm = height;
    request.outputs.part = true;
    auto analysis = AnalyzeExtrudeRequest(request, Tolerance());
    Require(analysis.HasValue(), "入力検査が通ること");
    auto built = BuildExtrude(request, analysis.Value(), Tolerance());
    Require(built.HasValue(), "円柱が作れること");
    return built.Value().parts.front().handle;
}

} // namespace

#ifndef KACHACAD_V2_WITH_OCCT

KACHA_V2_TEST(kernel_export_absent, カーネルが無い版は書き出さずに断る)
{
    const auto step = BuildStepText(KernelShapeHandle{1}, 1.0e-6);
    Require(!step.HasValue(), "書き出せたことにしない");
    RequireEqual(FirstCode(step.Diagnostics()), "EXP-014", "診断コード");
}

#else

KACHA_V2_TEST(kernel_export, stl_matches_side_vertices_on_short_polygon_edges)
{
    using namespace kachakacha::v2::kernel;
    // Several short edges on a tilted strip. The cap triangulator may skip
    // their end nodes even though the prism sides still use both vertices.
    constexpr std::array distances{0.1, 0.3, 0.6, 1.0, 2.5};
    for (int orientation = 0; orientation != 4; ++orientation) {
        const gp_Dir normal(0.33 + 0.1 * orientation, -0.72, 0.6);
        const gp_Ax2 plane(gp_Pnt(2, 1, 3), normal);
        const auto point = [&](double x, double y) {
            return plane.Location().Translated(gp_Vec(plane.XDirection()) * x + gp_Vec(plane.YDirection()) * y);
        };
        std::vector<gp_Pnt> points{point(-18, 0), point(18, 0)};
        for (int j = 0; j <= 120; ++j) {
            const double x = 18. - j * .3;
            const auto height = [](double t) { return 2. + .002 * t * t; };
            points.push_back(point(x, height(x)));
            if (j >= 40 && j < 80) {
                const double next = x - (1.15 + .03 * (j - 40)) * 1.e-6;
                points.push_back(point(next, height(next)));
            }
        }
        BRepBuilderAPI_MakeWire wire;
        for (std::size_t i = 0; i < points.size(); ++i)
            wire.Add(BRepBuilderAPI_MakeEdge(points[i], points[(i + 1) % points.size()]).Edge());
        const BRepBuilderAPI_MakeFace face(wire.Wire(), true);
        for (double distance : distances) {
            const auto shift = gp_Vec(normal) * (orientation % 2 ? -distance : distance);
            const auto handle = StoreShape(BRepPrimAPI_MakePrism(face.Face(), shift).Shape());
            const auto original = CaptureOutputShape(handle);
            const auto solid = CheckSolidForExport(handle, 1.e-6);
            Require(original.HasValue() && solid.HasValue() && solid.Value().Ok(), "valid short-edge prism");
            const auto stl = BuildBinaryStl(handle, .02);
            Require(stl.HasValue(), "short-edge caps must close against the original side faces");
            const auto& bytes = stl.Value();
            Require(bytes.size() == 84 + 50 * (4 * points.size() - 4), "keep every original corner");
            // Each binary STL node must be the original corner rounded once
            // to float. Integrate the same triangles at both precisions to
            // separate serialization error from a lost piece of the cap.
            std::map<std::array<float, 3>, Vector3> corners;
            for (const auto& point : points) {
                for (const auto& p : {point, point.Translated(shift)})
                    corners.emplace(std::array{float(p.X()), float(p.Y()), float(p.Z())},
                        Vector3{p.X(), p.Y(), p.Z()});
            }
            Require(corners.size() == 2 * points.size(), "fixture corners are distinct in STL");
            double volume = 0., unrounded = 0.;
            for (std::size_t offset = 84; offset < bytes.size(); offset += 50) {
                float p[9];
                std::memcpy(p, bytes.data() + offset + 12, sizeof(p));
                const auto& a = corners.at({p[0], p[1], p[2]});
                const auto& b = corners.at({p[3], p[4], p[5]});
                const auto& c = corners.at({p[6], p[7], p[8]});
                unrounded += Dot(a, Cross(b, c)) / 6.;
                volume += Dot(Vector3{p[0], p[1], p[2]},
                    Cross(Vector3{p[3], p[4], p[5]}, Vector3{p[6], p[7], p[8]})) / 6.;
            }
            RequireNear(unrounded, solid.Value().volumeMm3, 1.e-8, "prism volume before float rounding");
            RequireNear(volume, unrounded, 1.e-4, "binary STL volume after float rounding");
            const auto after = CaptureOutputShape(handle);
            Require(after.HasValue() && after.Value() == original.Value(), "unchanged source BRep");
            ReleaseShape(handle);
        }
    }
}

namespace {
double BinaryStlVolume(const std::string& data)
{
    Require(data.size() > 84 && (data.size() - 84) % 50 == 0, "binary STL has whole triangles");
    double signedVolume = 0.0;
    for (std::size_t offset = 84; offset < data.size(); offset += 50) {
        float p[9];
        std::memcpy(p, data.data() + offset + 12, sizeof(p));
        signedVolume += Dot(Vector3{p[0], p[1], p[2]},
            Cross(Vector3{p[3], p[4], p[5]}, Vector3{p[6], p[7], p[8]})) / 6.0;
    }
    return signedVolume;
}
} // namespace

KACHA_V2_TEST(kernel_export, thin_parabolic_intersections_keep_both_caps_and_volume)
{
    using namespace kachakacha::v2::kernel;
    // The swept profile is y = 4 h t (1-t), x = L t. Its analytical
    // integral is independent of OCCT and of the tessellation settings.
    constexpr double length = 8.;
    for (double height : {.008, .013, .017, .025, .04}) {
        for (double depth : {-.12, -.055, .075, .18}) {
            const double expected = length * height * (2. / 3.) * std::abs(depth);
            NCollection_Array1<gp_Pnt> poles(1, 3);
            poles(1) = gp_Pnt(-4, 0, 0);
            poles(2) = gp_Pnt(0, 2. * height, 0);
            poles(3) = gp_Pnt(4, 0, 0);
            BRepBuilderAPI_MakeWire wire(BRepBuilderAPI_MakeEdge(new Geom_BezierCurve(poles)).Edge(),
                BRepBuilderAPI_MakeEdge(poles(3), poles(1)).Edge());
            const auto face = BRepBuilderAPI_MakeFace(wire.Wire(), true).Face();
            const auto handle = StoreShape(BRepPrimAPI_MakePrism(face, gp_Vec(0, 0, depth)).Shape());
            const auto source = CaptureOutputShape(handle);
            const auto mesh = BuildShapeMesh(handle, .01);
            Require(mesh.HasValue() && mesh.Value().faceCount == 4, "two curved/flat sides and two end caps");
            std::array<bool, 4> seen{};
            double measured = 0.;
            for (const auto& item : mesh.Value().triangles) {
                seen.at(item.faceIndex) = true;
                const auto& p = item.points;
                measured += Dot(p[0], Cross(p[1], p[2])) / 6.;
            }
            Require(std::all_of(seen.begin(), seen.end(), [](bool x) { return x; }), "each face has triangles");
            RequireNear(measured, expected, .001 * expected, "display retains the parabolic cross section");
            const auto stl = BuildBinaryStl(handle, .01);
            Require(stl.HasValue(), "the float coordinates form a closed part");
            const auto written = BinaryStlVolume(stl.Value());
            RequireNear(written, expected, .001 * expected, "binary STL retains the same material");
            const auto after = CaptureOutputShape(handle);
            Require(source.HasValue() && after.HasValue() && source.Value() == after.Value(), "native BRep unchanged");
            ReleaseShape(handle);
        }
    }
}

KACHA_V2_TEST(kernel_export, stl_keeps_planar_tip_between_tangent_curves)
{
    using namespace kachakacha::v2::kernel;
    const auto edgeFromTip = [](double shoulder, double end, double tangentLength) {
        NCollection_Array1<gp_Pnt> poles(1, 4);
        poles.SetValue(1, gp_Pnt(17, 13, 5));
        poles.SetValue(2, gp_Pnt(17 + tangentLength, 13, 5));
        poles.SetValue(3, gp_Pnt(18.3, 13 + shoulder, 5));
        poles.SetValue(4, gp_Pnt(19, 13 + end, 5));
        return BRepBuilderAPI_MakeEdge(new Geom_BezierCurve(poles)).Edge();
    };
    // The two exact curves only meet at the tip. At 0.02 mm the ordinary
    // mesher's independent chords cross, leaving open planar caps.
    const auto bottom = edgeFromTip(0.0, 0.5, 0.66);
    const auto top = edgeFromTip(0.05, 0.55, 0.72);
    const auto end = BRepBuilderAPI_MakeEdge(BRep_Tool::Pnt(TopExp::LastVertex(bottom)),
        BRep_Tool::Pnt(TopExp::LastVertex(top))).Edge();
    BRepBuilderAPI_MakeWire wire(bottom, end, TopoDS::Edge(top.Reversed()));
    Require(wire.IsDone(), "tangent tip wire is valid");
    const BRepBuilderAPI_MakeFace face(wire.Wire(), true);
    const auto handle = StoreShape(BRepPrimAPI_MakePrism(face.Face(), gp_Vec(0, 0, 0.3)).Shape());
    const auto source = CaptureOutputShape(handle);
    const auto exact = CheckSolidForExport(handle, 1e-6);
    Require(source.HasValue() && exact.HasValue() && exact.Value().Ok(), "fixture is a closed native solid");
    const auto stl = BuildBinaryStl(handle, 0.02);
    Require(stl.HasValue(), "both caps pass the float STL closure and winding check");

    const auto signedVolume = BinaryStlVolume(stl.Value());
    RequireNear(signedVolume, exact.Value().volumeMm3, 2e-5, "both caps retain the exact solid's volume");
    const auto after = CaptureOutputShape(handle);
    Require(after.HasValue() && after.Value() == source.Value(), "meshing leaves the native shape unchanged");
    ReleaseShape(handle);
}

KACHA_V2_TEST(kernel_export, stl_resamples_curved_diagonals_over_a_planar_cap)
{
    using namespace kachakacha::v2::kernel;
    constexpr double sag = 0.008;
    NCollection_Array2<gp_Pnt> poles(1, 3, 1, 3);
    for (int u = 1; u <= 3; ++u) for (int v = 1; v <= 3; ++v) {
        poles(u, v) = gp_Pnt(12. + .5 * (u - 1), 7. + .5 * (v - 1), 4. + (u == 2 && v == 2 ? 4. * sag : 0.));
    }
    NCollection_Array1<double> knots(1, 2);
    knots(1) = 0.;
    knots(2) = 1.;
    NCollection_Array1<int> multiplicities(1, 2);
    multiplicities.Init(3);
    const occ::handle<Geom_BSplineSurface> support =
        new Geom_BSplineSurface(poles, knots, knots, multiplicities, multiplicities, 2, 2);
    const std::array corners{gp_Pnt2d(0, 0), gp_Pnt2d(1, 0), gp_Pnt2d(1, 1), gp_Pnt2d(0, 1)};
    BRepBuilderAPI_MakeWire wire;
    for (std::size_t side = 0; side < corners.size(); ++side) {
        const auto a = corners[side], b = corners[(side + 1) % corners.size()];
        const auto station = [&](int index) {
            return gp_Pnt2d(std::lerp(a.X(), b.X(), index / 4.), std::lerp(a.Y(), b.Y(), index / 4.));
        };
        for (int edge = 0; edge < 4; ++edge) {
            const auto parametric = GC_MakeSegment2d(station(edge), station(edge + 1)).Value();
            wire.Add(BRepBuilderAPI_MakeEdge(parametric, support).Edge());
        }
    }
    const auto border = wire.Wire();
    BRepLib::BuildCurves3d(border);
    const auto cap = BRepBuilderAPI_MakeFace(support, border, true).Face();
    const auto base = BRepBuilderAPI_MakeFace(gp_Pln(gp_Pnt(0, 0, 4), gp_Dir(0, 0, 1)), BRepTools::OuterWire(cap)).Face();
    BRep_Builder builder;
    TopoDS_Shell shell;
    builder.MakeShell(shell);
    builder.Add(shell, cap);
    builder.Add(shell, base.Reversed());
    TopoDS_Solid solid;
    builder.MakeSolid(solid);
    builder.Add(solid, shell);
    BRepLib::OrientClosedSolid(solid);
    const auto handle = StoreShape(solid);
    const auto input = CaptureOutputShape(handle);
    const auto check = CheckSolidForExport(handle, 1.e-6);
    Require(input.HasValue() && check.HasValue() && check.Value().Ok(), "the shallow cap bounds a valid exact solid");
    RequireNear(check.Value().volumeMm3, 4. * sag / 9., 1.e-9, "the exact cap volume is preserved");
    for (const double deflection : {.02, .008}) {
        const auto stl = BuildBinaryStl(handle, deflection);
        Require(stl.HasValue(), "interior diagonals on the upper and lower faces no longer share a four-triangle edge");
    }
    const auto after = CaptureOutputShape(handle);
    Require(after.HasValue() && after.Value() == input.Value(), "STL retry leaves the native boundary unchanged");
    ReleaseShape(handle);
}

KACHA_V2_TEST(kernel_export, stl_distinguishes_coordinate_rounding_from_bad_joints)
{
    using namespace kachakacha::v2;
    for (int axis = 0; axis < 3; ++axis) for (double position : {-67108864., 67108864.}) {
        for (double thickness : {.1, .3, .6, 1.}) {
            std::array<double,3> origin{}, size{4., 5., 6.};
            origin[axis] = position;
            size[axis] = thickness;
            const auto plate = kernel::StoreShape(BRepPrimAPI_MakeBox(
                gp_Pnt(origin[0], origin[1], origin[2]), size[0], size[1], size[2]).Shape());
            const auto before = kernel::CaptureOutputShape(plate);
            const auto check = kernel::CheckSolidForExport(plate, 1.e-6);
            Require(before.HasValue() && check.HasValue() && check.Value().Ok(), "valid thin plate");
            const auto rejected = kernel::OutputStl({plate}, .03);
            Require(!rejected.HasValue() && FirstCode(rejected.Diagnostics()) == "EXP-P001",
                    "coincident STL vertices still prevent writing");
            const auto& details = rejected.Diagnostics().front().detailsJa;
            Require(details.find("mm 離れた2頂点") != std::string::npos &&
                    details.find("基準点を面へ配置") != std::string::npos &&
                    details.find("接合方向") == std::string::npos, "explain precision and explicit placement");
            geometry::OutputPlacement placement;
            placement.keepPosition = false;
            placement.source.origin = {origin[0], origin[1], origin[2]};
            const auto local = kernel::PlaceOutputShape(plate, placement);
            Require(local.HasValue() && kernel::BuildBinaryStl(local.Value(), .03).HasValue(),
                    "explicit output placement restores the separation");
            const auto batch = kernel::BuildBinaryStlForSelection({local.Value(), plate}, .03);
            Require(!batch.HasValue() && FirstCode(batch.Diagnostics()) == "EXP-P001" &&
                    batch.Diagnostics().front().summaryJa.find("対象 2") != std::string::npos &&
                    batch.Diagnostics().front().detailsJa == details, "identify the affected part in a batch");
            const auto after = kernel::CaptureOutputShape(plate);
            Require(after.HasValue() && before.Value() == after.Value(), "native plate remains in place");
            kernel::ReleaseShape(local.Value());
            kernel::ReleaseShape(plate);
        }
    }
}

KACHA_V2_TEST(kernel_export, stl_refuses_edge_touching_solids_but_keeps_independent_parts)
{
    using namespace kachakacha::v2::kernel;
    const TopoDS_Shape a=BRepPrimAPI_MakeBox(gp_Pnt(0,0,0),10,10,10).Shape();
    const TopoDS_Shape b=BRepPrimAPI_MakeBox(gp_Pnt(10,10,0),10,10,10).Shape();
    TopoDS_Compound compound;BRep_Builder builder;
    builder.MakeCompound(compound);builder.Add(compound,a);builder.Add(compound,b);
    const auto joined=StoreShape(compound),first=StoreShape(a),second=StoreShape(b);
    const auto pinched = OutputStl({joined},.03);
    Require(!pinched.HasValue() && FirstCode(pinched.Diagnostics()) == "EXP-P001" &&
            pinched.Diagnostics().front().detailsJa.find("接合方向") != std::string::npos,
            "an edge-only material contact retains the joint diagnostic");
    Require(!BuildBinaryStl(joined,.03).HasValue(), "the other STL entry point applies the same check");
    const auto independent = OutputStl({first,second},.03);
    Require(independent.HasValue(), "explicit independent parts remain separately validated");
    RequireEqual(FirstCode(independent.Diagnostics()), "EXP-STL-CONTACT", "edge contact is reported in the output file");
    const auto cached = BuildBinaryStlForSelection({first,second},.03);
    Require(cached.HasValue() && cached.Value().content == independent.Value(), "cache preserves the original STL");
    RequireEqual(FirstCode(cached.Diagnostics()), "EXP-STL-CONTACT", "cached geometry preserves the contact warning");
    Require(OutputStl({first},.03).HasValue(), "a closed ordinary box exports");
    ReleaseShape(joined);ReleaseShape(first);ReleaseShape(second);
}

KACHA_V2_TEST(kernel_export, stl_reports_face_and_vertex_contacts_without_merging_parts)
{
    using namespace kachakacha::v2::kernel;
    const auto first = StoreShape(BRepPrimAPI_MakeBox(10,10,10).Shape());
    for (const auto& origin : {gp_Pnt(10,0,0), gp_Pnt(10,10,10)}) {
        const auto second = StoreShape(BRepPrimAPI_MakeBox(origin,10,10,10).Shape());
        const auto result = OutputStl({first,second},.03);
        Require(result.HasValue(), "the two parts remain available in their original positions");
        RequireEqual(FirstCode(result.Diagnostics()), "EXP-STL-CONTACT", "contact at a shared vertex or face is reported");
        ReleaseShape(second);
    }
    const auto separated = StoreShape(BRepPrimAPI_MakeBox(gp_Pnt(10.01,0,0),10,10,10).Shape());
    const auto result = OutputStl({first,separated},.03);
    Require(result.HasValue() && result.Diagnostics().empty(), "parts with a gap export without a warning");
    ReleaseShape(separated);ReleaseShape(first);
}

KACHA_V2_TEST(kernel_export, stl_omits_internal_splitter_from_closed_material)
{
    using namespace kachakacha::v2::kernel;
    const auto box = BRepPrimAPI_MakeBox(10.0, 10.0, 10.0).Shape();
    auto marked = BRepBuilderAPI_Copy(box, true, false).Shape();
    const auto core = BRepPrimAPI_MakeSphere(gp_Pnt(5., 5., 5.), 2.).Shape();
    const auto splitter = TopExp_Explorer(core, TopAbs_SHELL).Current();
    BRep_Builder builder;
    marked.Free(true);
    builder.Add(marked, splitter.Oriented(TopAbs_INTERNAL));

    const auto plainHandle = StoreShape(box), markedHandle = StoreShape(marked);
    const auto source = CaptureOutputShape(markedHandle);
    const auto checked = CheckSolidForExport(markedHandle, 1e-6);
    Require(source.HasValue() && checked.HasValue() && checked.Value().Ok(), "splitter fixture is a valid solid");
    const auto plainStl = BuildBinaryStl(plainHandle, 0.02);
    const auto markedStl = BuildBinaryStl(markedHandle, 0.02);
    Require(plainStl.HasValue() && markedStl.HasValue() && markedStl.Value() == plainStl.Value(),
        "the internal face adds no triangles to the material boundary");
    const auto after = CaptureOutputShape(markedHandle);
    Require(after.HasValue() && after.Value() == source.Value(), "STL preserves the native splitter face");
    ReleaseShape(markedHandle);
    ReleaseShape(plainHandle);
}

// =====================================================================
//  AT-EXP-010 STEP と STL が同じ形になる
// =====================================================================

KACHA_V2_TEST(kernel_export, 箱のSTEPが書き出せる)
{
    ClearShapeCache();
    const KernelShapeHandle box = MakeBox(40, 20, 30);
    const auto step = BuildStepText(box, 1.0e-6);
    Require(step.HasValue(), "書き出せること");
    Require(step.Value().rfind("ISO-10303-21", 0) == 0, "STEP の見出しで始まる");
    Require(step.Value().find("END-ISO-10303-21") != std::string::npos,
        "STEP の終わりがある");
    Require(step.Value().size() > 1000, "中身がある");
}

KACHA_V2_TEST(kernel_export, 箱のSTLが書き出せる)
{
    const KernelShapeHandle box = MakeBox(40, 20, 30);
    const auto stl = BuildBinaryStl(box, 0.05);
    Require(stl.HasValue(), "書き出せること");
    Require(stl.Value().size() >= 84, "見出しと個数がある");
    // 二進STL: 80バイトの見出し + 4バイトの個数 + 50バイト x 三角形。
    const unsigned char* bytes =
        reinterpret_cast<const unsigned char*>(stl.Value().data());
    const std::size_t count = static_cast<std::size_t>(bytes[80])
        | (static_cast<std::size_t>(bytes[81]) << 8)
        | (static_cast<std::size_t>(bytes[82]) << 16)
        | (static_cast<std::size_t>(bytes[83]) << 24);
    RequireEqual(std::to_string(stl.Value().size()), std::to_string(84 + count * 50),
        "長さが個数と合う");
    RequireEqual(std::to_string(count), "12", "箱は12枚の三角形");
}

KACHA_V2_TEST(kernel_export, 箱の三角形の体積が厳密に合う)
{
    const KernelShapeHandle box = MakeBox(40, 20, 30);
    const auto measure = MeasureMesh(box, 0.05);
    Require(measure.HasValue(), "測れること");
    RequireNear(measure.Value().volumeMm3, 24000.0, 1.0e-6, "体積");
    RequireNear(measure.Value().boundingDiagonalMm,
        std::sqrt(40.0 * 40.0 + 20.0 * 20.0 + 30.0 * 30.0), 1.0e-6, "外接箱の対角");
}

KACHA_V2_TEST(kernel_export, 円柱の三角形の体積が出力精度内で合う)
{
    ClearShapeCache();
    const KernelShapeHandle cylinder = MakeCylinder(10.0, 25.0);
    const auto check = CheckSolidForExport(cylinder, 1.0e-6);
    Require(check.HasValue(), "検査が通ること");
    const double exact = kPi * 100.0 * 25.0;
    RequireNear(check.Value().volumeMm3, exact, 1.0e-6, "B-Rep の体積は厳密");

    const auto measure = MeasureMesh(cylinder, 0.01);
    Require(measure.HasValue(), "測れること");
    // 三角形は内側に寄るので、厳密値より少し小さい。出力精度内であること。
    Require(measure.Value().volumeMm3 <= exact, "三角形は内側");
    Require(measure.Value().volumeMm3 >= exact * 0.999, "0.1%以内");
}

KACHA_V2_TEST(kernel_export, 精度を上げると三角形の体積が厳密値へ近づく)
{
    const KernelShapeHandle cylinder = MakeCylinder(10.0, 25.0);
    const double exact = kPi * 100.0 * 25.0;
    const auto coarse = MeasureMesh(cylinder, 0.2);
    const auto fine = MeasureMesh(cylinder, 0.005);
    Require(coarse.HasValue() && fine.HasValue(), "両方測れること");
    const double coarseError = std::abs(coarse.Value().volumeMm3 - exact);
    const double fineError = std::abs(fine.Value().volumeMm3 - exact);
    Require(fineError < coarseError, "細かくすると近づく");
    Require(fine.Value().triangleCount > coarse.Value().triangleCount,
        "細かくすると三角形が増える");
}

KACHA_V2_TEST(kernel_export, STEPとSTLの外接箱が一致する)
{
    const KernelShapeHandle box = MakeBox(40, 20, 30);
    const auto check = CheckSolidForExport(box, 1.0e-6);
    const auto measure = MeasureMesh(box, 0.01);
    Require(check.HasValue() && measure.HasValue(), "両方測れること");
    RequireNear(measure.Value().boundingDiagonalMm, check.Value().boundingDiagonalMm,
        1.0e-6, "外接箱の対角");
}

KACHA_V2_TEST(kernel_export, 穴つきの部品でも体積が一致する)
{
    ClearShapeCache();
    ExtrudeProfile hole;
    hole.closed = true;
    const auto circle = CurveSegment::MakeCircle({20, 10, 0}, {0, 0, 1}, {1, 0, 0}, 5.0);
    Require(circle.HasValue(), "円が作れること");
    hole.segments = {circle.Value()};
    ExtrudeRequest request;
    request.profiles = {Rectangle(0, 0, 40, 20), hole};
    request.directionMode = ExtrudeDirectionMode::WorldZ;
    request.extent = ExtrudeExtentMode::Distance;
    request.distanceMm = 30.0;
    request.outputs.part = true;
    auto analysis = AnalyzeExtrudeRequest(request, Tolerance());
    Require(analysis.HasValue(), "入力検査が通ること");
    auto built = BuildExtrude(request, analysis.Value(), Tolerance());
    Require(built.HasValue(), "作れること");
    const KernelShapeHandle handle = built.Value().parts.front().handle;

    const double exact = (800.0 - kPi * 25.0) * 30.0;
    const auto measure = MeasureMesh(handle, 0.005);
    Require(measure.HasValue(), "測れること");
    Require(std::abs(measure.Value().volumeMm3 - exact) / exact < 1.0e-3,
        "三角形の体積が0.1%以内");
    Require(BuildStepText(handle, 1.0e-6).HasValue(), "STEP も出せる");
}

// =====================================================================
//  AT-EXP-011 出せない形
// =====================================================================

KACHA_V2_TEST(kernel_export, 開いた殻は断る)
{
    ClearShapeCache();
    // 形状ガイド(面1枚)は閉じていない。部品として出してはならない。
    using kachakacha::v2::modeling::AnalyzeGuideSurfaceRequest;
    using kachakacha::v2::modeling::ChainRole;
    using kachakacha::v2::modeling::GuideChain;
    using kachakacha::v2::modeling::GuideSurfaceMethod;
    using kachakacha::v2::modeling::GuideSurfaceRequest;

    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::PlanarBoundary;
    GuideChain chain;
    chain.role = ChainRole::OuterBoundary;
    chain.index = 1;
    chain.closed = true;
    chain.segments = {
        Line({0, 0, 0}, {40, 0, 0}),
        Line({40, 0, 0}, {40, 20, 0}),
        Line({40, 20, 0}, {0, 20, 0}),
        Line({0, 20, 0}, {0, 0, 0}),
    };
    request.chains.push_back(chain);
    auto analysis = AnalyzeGuideSurfaceRequest(request, Tolerance());
    Require(analysis.HasValue(), "入力検査が通ること");
    auto surface = kachakacha::v2::kernel::BuildGuideSurface(request, analysis.Value(),
        Tolerance());
    Require(surface.HasValue(), "面が作れること");

    const auto step = BuildStepText(surface.Value().handle, 1.0e-6);
    Require(!step.HasValue(), "書き出せたことにしない");
    RequireEqual(FirstCode(step.Diagnostics()), "EXP-010", "開いた殻の診断コード");

    const auto stl = BuildBinaryStl(surface.Value().handle, 0.05);
    Require(!stl.HasValue(), "STL も断る");
    RequireEqual(FirstCode(stl.Diagnostics()), "EXP-010", "同じ診断コード");
}

KACHA_V2_TEST(kernel_export, 表に無い番号は断る)
{
    const auto step = BuildStepText(KernelShapeHandle{123456789}, 1.0e-6);
    Require(!step.HasValue(), "書き出せたことにしない");
    RequireEqual(FirstCode(step.Diagnostics()), "EXP-013", "診断コード");
}

KACHA_V2_TEST(kernel_export, 検査の内訳が取れる)
{
    ClearShapeCache();
    const KernelShapeHandle box = MakeBox(40, 20, 30);
    const auto check = CheckSolidForExport(box, 1.0e-6);
    Require(check.HasValue(), "検査できること");
    Require(check.Value().closed, "閉じている");
    Require(check.Value().positiveVolume, "体積がある");
    Require(check.Value().selfIntersectionFree, "自己交差が無い");
    Require(check.Value().Ok(), "総合で合格");
}

KACHA_V2_TEST(kernel_export, とても小さい部品でも体積があると判定する)
{
    ClearShapeCache();
    const KernelShapeHandle small = MakeBox(0.5, 0.2, 0.1);
    const auto check = CheckSolidForExport(small, 1.0e-6);
    Require(check.HasValue(), "検査できること");
    Require(check.Value().positiveVolume, "体積がある");
    RequireNear(check.Value().volumeMm3, 0.01, 1.0e-9, "体積");
    Require(BuildStepText(small, 1.0e-6).HasValue(), "書き出せる");
}

// =====================================================================
//  0バイトのファイルを残さない
// =====================================================================

KACHA_V2_TEST(kernel_export, 断ったときにファイルを作らない)
{
    using kachakacha::v2::io::WriteFileAtomically;

    const std::filesystem::path directory =
        std::filesystem::temp_directory_path() / "kachakacha_v2_export_refuse";
    std::error_code code;
    std::filesystem::remove_all(directory, code);
    std::filesystem::create_directories(directory, code);
    const std::string path = (directory / "part.step").string();

    // 中身を作る段で断るので、ファイルを開くところまで行かない。
    const auto step = BuildStepText(KernelShapeHandle{999999}, 1.0e-6);
    Require(!step.HasValue(), "断ること");
    Require(!std::filesystem::exists(std::filesystem::path(path)),
        "ファイルが作られていない");

    // 通ったときだけ、原子的に置く。
    ClearShapeCache();
    const KernelShapeHandle box = MakeBox(10, 10, 10);
    const auto good = BuildStepText(box, 1.0e-6);
    Require(good.HasValue(), "書き出せること");
    Require(WriteFileAtomically(path, good.Value()).HasValue(), "置けること");
    Require(std::filesystem::file_size(std::filesystem::path(path)) > 0,
        "0バイトではない");
    std::filesystem::remove_all(directory, code);
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_export, 同じ部品からは毎回同じSTLが出る)
{
    ClearShapeCache();
    const KernelShapeHandle box = MakeBox(40, 20, 30);
    const auto first = BuildBinaryStl(box, 0.05);
    Require(first.HasValue(), "1回目");
    for (int attempt = 0; attempt < 3; ++attempt) {
        const auto again = BuildBinaryStl(box, 0.05);
        Require(again.HasValue(), "くり返し");
        Require(again.Value() == first.Value(), "1バイトも変わらない");
    }
    ClearShapeCache();
}


// ---- 選んだ部材だけを出す(AT-FAB-012) ----

KACHA_V2_TEST(kernel_export, 10部材のうち2つを選ぶと2つだけ出る)
{
    using kachakacha::v2::kernel::BuildStepForSelection;
    using kachakacha::v2::kernel::CountSolidComponents;
    ClearShapeCache();
    // 10個の箱を作る。大きさを変えて、どれが出たか見分けられるようにする。
    std::vector<KernelShapeHandle> all;
    for (int index = 0; index < 10; ++index) {
        all.push_back(MakeBox(10.0 + index, 10.0, 10.0));
    }
    RequireEqual(std::to_string(all.size()), "10", "10部材");

    // 2つだけ選ぶ。
    const std::vector<KernelShapeHandle> chosen{all[2], all[7]};
    const auto counted = CountSolidComponents(chosen);
    Require(counted.HasValue(), "数えられる");
    RequireEqual(std::to_string(counted.Value()), "2", "塊は2つだけ");

    const auto exported = BuildStepForSelection(chosen, Tolerance().modelLinearMm);
    Require(exported.HasValue(), "出せる");
    RequireEqual(std::to_string(exported.Value().componentCount), "2", "2つ");
    Require(!exported.Value().content.empty(), "中身がある");
    STEPControl_Reader reader;std::istringstream input(exported.Value().content);
    Require(reader.ReadStream("selected.step",input)==IFSelect_RetDone&&reader.TransferRoots(),"one STEP model rereads");
    std::size_t restored=0;for(TopExp_Explorer e(reader.OneShape(),TopAbs_SOLID);e.More();e.Next())++restored;
    Require(restored==2,"STEP reader restores both selected solids, not just the first document");
    // 体積は選んだ2つぶんだけ。選ばなかった8つが混ざっていない。
    const double expected = (10.0 + 2) * 10.0 * 10.0 + (10.0 + 7) * 10.0 * 10.0;
    RequireNear(exported.Value().totalVolumeMm3, expected, 1e-6,
        "選んだ2つぶんの体積だけ");
}

KACHA_V2_TEST(kernel_export, 選んだ部材だけをSTLへ出す)
{
    using kachakacha::v2::kernel::BuildBinaryStlForSelection;
    ClearShapeCache();
    std::vector<KernelShapeHandle> all;
    for (int index = 0; index < 5; ++index) {
        all.push_back(MakeBox(10.0 + index, 10.0, 10.0));
    }
    const std::vector<KernelShapeHandle> chosen{all[0], all[3]};
    const auto exported = BuildBinaryStlForSelection(chosen, 0.05);
    Require(exported.HasValue(), "出せる");
    RequireEqual(std::to_string(exported.Value().componentCount), "2", "2つ");
    Require(exported.Value().content.size() > 84, "中身がある");
    const double expected = 10.0 * 10.0 * 10.0 + 13.0 * 10.0 * 10.0;
    RequireNear(exported.Value().totalVolumeMm3, expected, 1e-6, "選んだ2つぶん");
}

KACHA_V2_TEST(kernel_export, stl_selection_measures_only_solids)
{
    using kachakacha::v2::kernel::BuildBinaryStlForSelection;
    using kachakacha::v2::kernel::OutputStl;
    using kachakacha::v2::kernel::StoreShape;
    ClearShapeCache();
    const gp_Ax2 axis(gp_Pnt(0.0, 0.0, 20.0), gp_Dir(0.0, 0.0, 1.0));
    BRepPrimAPI_MakeCylinder cylinder(axis, 6.0, 8.0);
    const auto face = StoreShape(cylinder.Face());
    const auto box = MakeBox(10.0, 10.0, 10.0);
    TopoDS_Shape source;
    Require(kachakacha::v2::kernel::LookupShape(box, source), "box has native geometry");
    source.Free(true);
    const auto preview = BuildBinaryStlForSelection({face}, 0.05);
    const auto faceMesh = OutputStl({face}, 0.05);
    Require(preview.HasValue() && faceMesh.HasValue(), "an open face can still be exported");
    RequireEqual(preview.Value().content, faceMesh.Value(), "the face mesh bytes are identical");
    Require(preview.Value().componentCount == 1, "the face is counted");
    RequireNear(preview.Value().totalVolumeMm3, 0.0, 1e-10, "an open face encloses no volume");

    const auto raw = OutputStl({face, box}, 0.05);
    const auto mixed = BuildBinaryStlForSelection({face, box}, 0.05);
    Require(mixed.HasValue() && raw.HasValue(), "the selected face and solid are both written");
    Require(mixed.Value().componentCount == 2, "both shapes are counted");
    RequireEqual(mixed.Value().content, raw.Value(), "the mesh bytes are identical");
    RequireNear(mixed.Value().totalVolumeMm3, 1000.0, 1e-8,
        "a previous raw export still provides the selected solid volume");
    Require(source.Free(), "selection does not attach the editable solid to temporary topology");
    const auto reverse = OutputStl({box, face}, 0.05);
    const auto fine = OutputStl({face, box}, 0.002);
    Require(reverse.HasValue() && reverse.Value() != raw.Value(), "selection order is preserved");
    Require(fine.HasValue() && fine.Value().size() > raw.Value().size(),
        "a change of meshing precision produces a different result");
}

KACHA_V2_TEST(kernel_export, 1つも選ばなければ出さずに断る)
{
    using kachakacha::v2::kernel::BuildStepForSelection;
    using kachakacha::v2::kernel::CountSolidComponents;
    const auto refusedCount = CountSolidComponents({});
    Require(!refusedCount.HasValue(), "断る");
    RequireEqual(FirstCode(refusedCount.Diagnostics()), "EXP-013", "書き出せない");
    const auto refused = BuildStepForSelection({}, Tolerance().modelLinearMm);
    Require(!refused.HasValue(), "断る");
    RequireEqual(FirstCode(refused.Diagnostics()), "EXP-013", "書き出せない");
}

KACHA_V2_TEST(kernel_export, 同じ部材を2度選んだら断る)
{
    using kachakacha::v2::kernel::BuildBinaryStlForSelection;
    using kachakacha::v2::kernel::BuildStepForSelection;
    ClearShapeCache();
    const KernelShapeHandle box = MakeBox(10.0, 10.0, 10.0);
    const auto refused = BuildStepForSelection({box, box}, Tolerance().modelLinearMm);
    Require(!refused.HasValue(), "断る");
    RequireEqual(FirstCode(refused.Diagnostics()), "EXP-013", "2度選んだ");
    const auto stl = BuildBinaryStlForSelection({box, box}, 0.05);
    Require(!stl.HasValue(), "STLも同じ部材の重複を拒否する");
    RequireEqual(FirstCode(stl.Diagnostics()), "EXP-013", "STLの重複選択");
}

KACHA_V2_TEST(kernel_export, 表にない部材を選んだら断る)
{
    using kachakacha::v2::kernel::BuildStepForSelection;
    ClearShapeCache();
    const KernelShapeHandle box = MakeBox(10.0, 10.0, 10.0);
    const auto refused = BuildStepForSelection({box, KernelShapeHandle{}},
        Tolerance().modelLinearMm);
    Require(!refused.HasValue(), "断る");
}

KACHA_V2_TEST(kernel_export, 選んだ数を変えれば出る数も変わる)
{
    using kachakacha::v2::kernel::CountSolidComponents;
    ClearShapeCache();
    std::vector<KernelShapeHandle> all;
    for (int index = 0; index < 6; ++index) {
        all.push_back(MakeBox(10.0 + index, 10.0, 10.0));
    }
    for (std::size_t howMany = 1; howMany <= all.size(); ++howMany) {
        const std::vector<KernelShapeHandle> chosen(all.begin(),
            all.begin() + static_cast<std::ptrdiff_t>(howMany));
        const auto counted = CountSolidComponents(chosen);
        Require(counted.HasValue(), "数えられる");
        RequireEqual(std::to_string(counted.Value()), std::to_string(howMany),
            "選んだ数と同じ");
    }
}

KACHA_V2_TEST(kernel_export, internal_face_imprint_is_not_an_open_boundary)
{
    // The real six-part can union retains an INTERNAL face imprint. Only its
    // cached triangulation was removed; geometry and topology are unchanged.
    std::ifstream input(std::filesystem::path(KACHACAD_TEST_FIXTURE_DIR)/"can_internal_imprint.brep");
    Require(input.good(),"Regression fixture exists");
    TopoDS_Shape box;BRep_Builder builder;BRepTools::Read(box,input,builder);
    Require(!box.IsNull(),"Regression fixture reads");
    bool imprint=false;
    for(TopExp_Explorer f(box,TopAbs_FACE);f.More();f.Next())
        for(TopExp_Explorer e(f.Current(),TopAbs_EDGE);e.More();e.Next())
            imprint=imprint||e.Current().Orientation()==TopAbs_INTERNAL;
    Require(imprint,"Can union contains an internal curve on the outer face");
    Require(BRepCheck_Analyzer(box).IsValid(),"Internal face curve is valid BRep input");
    const auto handle=kachakacha::v2::kernel::StoreShape(box);
    const auto check=CheckSolidForExport(handle,1e-6);
    Require(check.HasValue()&&check.Value().Ok(),"Internal imprint does not open solid boundary");
    RequireNear(check.Value().volumeMm3,6282.177935961462,1e-7,"Internal curve does not change material volume");
    Require(BuildBinaryStl(handle,.01).HasValue(),"Internal imprint preserves closed STL output");
}

KACHA_V2_TEST(kernel_export, validated_cache_detects_native_mutation_and_selected_shape_changes)
{
    auto box=BRepPrimAPI_MakeBox(2,3,4).Shape();
    const auto handle=kachakacha::v2::kernel::StoreShape(box);
    const auto before=kachakacha::v2::kernel::CaptureOutputShape(handle);
    const auto first=kachakacha::v2::kernel::OutputStep({handle});
    const auto after=kachakacha::v2::kernel::CaptureOutputShape(handle);
    Require(before.HasValue()&&after.HasValue()&&before.Value()==after.Value(),"STEP preserves native input bytes");
    const auto repeated=kachakacha::v2::kernel::OutputStep({handle});
    Require(first.HasValue(),"first STEP: "+first.FirstSummaryJa());
    Require(repeated.HasValue(),"repeated STEP: "+repeated.FirstSummaryJa());
    Require(first.Value()==repeated.Value(),"same validated native shape is reusable");
    const auto stl = BuildBinaryStl(handle, .05);
    Require(stl.HasValue(), "valid box produces STL for the reuse check");
    const auto other=kachakacha::v2::kernel::StoreShape(BRepPrimAPI_MakeBox(5,3,4).Shape());
    const auto changed=kachakacha::v2::kernel::OutputStep({other});
    Require(changed.HasValue()&&changed.Value()!=first.Value(),"different geometry never reuses the old STEP");
    TopExp_Explorer vertices(box,TopAbs_VERTEX); Require(vertices.More(),"box has a vertex");
    const auto vertex=TopoDS::Vertex(vertices.Current());
    BRep_Builder builder;builder.UpdateVertex(vertex,gp_Pnt(100,100,100),1e-6);
    const auto check=CheckSolidForExport(handle,1e-6);
    Require(!check.HasValue()||!check.Value().Ok(),"mutating a shared native shape invalidates the validation cache");
    Require(!kachakacha::v2::kernel::OutputStep({handle}).HasValue(),"a cached good STEP never hides new invalid geometry");
    Require(!BuildBinaryStl(handle, .05).HasValue(), "a cached good STL never hides new invalid geometry");
    kachakacha::v2::kernel::ReleaseShape(handle);kachakacha::v2::kernel::ReleaseShape(other);
}

KACHA_V2_TEST(kernel_export, rigid_output_copy_preserves_geometry_and_ownership)
{
    using namespace kachakacha::v2;
    const auto source=kernel::StoreShape(BRepPrimAPI_MakeBox(2,3,4).Shape());
    const auto before=kernel::CaptureOutputShape(source);Require(before.HasValue(),"native box captured");
    geometry::OutputPlacement placement;placement.keepPosition=false;
    placement.source.origin={1,2,3};placement.destination={{30,20,10},{0,1,0},{1,0,0}};
    const auto moved=kernel::PlaceOutputShape(source,placement);Require(moved.HasValue(),"rigid copy placed");
    TopoDS_Shape shape;Require(kernel::LookupShape(moved.Value(),shape),"placed native shape exists");
    GProp_GProps facts;BRepGProp::VolumeProperties(shape,facts);
    RequireNear(facts.Mass(),24,1e-8,"rotation and translation preserve volume");
    const auto center=placement.Point({1,1.5,2});
    RequireNear(facts.CentreOfMass().Distance(gp_Pnt(center.x,center.y,center.z)),0,1e-8,"native centroid follows frame placement");
    Require(kernel::OutputStep({moved.Value()}).HasValue(),"placed native copy survives STEP readback");
    const auto repeated=kernel::PlaceOutputShape(source,placement);
    Require(repeated.HasValue()&&repeated.Value().value!=moved.Value().value,
        "cached validation still produces an independent native result");
    const auto repeatedBefore=kernel::CaptureOutputShape(repeated.Value());
    TopExp_Explorer vertices(shape,TopAbs_VERTEX);Require(vertices.More(),"copy has a vertex");
    BRep_Builder builder;builder.UpdateVertex(TopoDS::Vertex(vertices.Current()),gp_Pnt(100,100,100),1e-6);
    const auto after=kernel::CaptureOutputShape(source);
    Require(after.HasValue()&&before.Value()==after.Value(),"mutating output copy never changes source topology or geometry");
    const auto repeatedAfter=kernel::CaptureOutputShape(repeated.Value());
    Require(repeatedBefore.HasValue()&&repeatedAfter.HasValue()&&repeatedBefore.Value()==repeatedAfter.Value(),
        "a reused check does not share editable topology between two results");
    TopoDS_Shape nativeSource;
    Require(kernel::LookupShape(source,nativeSource),"source still exists");
    TopExp_Explorer sourceVertices(nativeSource,TopAbs_VERTEX);Require(sourceVertices.More(),"source has a vertex");
    builder.UpdateVertex(TopoDS::Vertex(sourceVertices.Current()),gp_Pnt(100,100,100),1e-6);
    Require(!kernel::PlaceOutputShape(source,placement).HasValue(),
        "mutating the native source cannot reuse the former validation");
    kernel::ReleaseShape(source);kernel::ReleaseShape(moved.Value());
    kernel::ReleaseShape(repeated.Value());
}

KACHA_V2_TEST(kernel_export, mesh_reuse_checks_geometry_quality_and_handle_lifetime)
{
    using namespace kachakacha::v2;
    kernel::ClearShapeCache();
    auto shape=BRepPrimAPI_MakeCylinder(4,9).Shape();
    const auto source=kernel::StoreShape(shape);
    const auto original=kernel::CaptureOutputShape(source);
    const auto first=kernel::BuildShapeMesh(source,.02);
    Require(first.HasValue(),"native mesh is built");
    BRepBuilderAPI_Copy copy(shape,true,false);
    const auto duplicate=kernel::StoreShape(copy.Shape());
    const auto repeated=kernel::BuildShapeMesh(duplicate,.02);
    Require(repeated.HasValue()&&kernel::detail::MeshCacheHits()==1,"equivalent private copy reuses exact mesh");
    Require(first.Value().triangles.size()==repeated.Value().triangles.size(),"same native face indexing and triangles");
    const auto fine=kernel::BuildShapeMesh(source,.002);
    Require(fine.HasValue()&&fine.Value().triangles.size()>first.Value().triangles.size(),"finer quality is remeshed");
    const auto iso=kernel::BuildShapeMesh(source,.02,2);
    Require(iso.HasValue()&&!iso.Value().isoLines.empty(),"isoparametric lines are a separate quality key");
    Require(kernel::detail::MeshCacheHits()==1,"quality changes never hit an old mesh");
    const auto after=kernel::CaptureOutputShape(source);
    Require(original.HasValue()&&after.HasValue()&&original.Value()==after.Value(),"meshing never mutates native geometry");
    TopExp_Explorer vertices(shape,TopAbs_VERTEX);Require(vertices.More(),"cylinder has a vertex");
    BRep_Builder builder;builder.UpdateVertex(TopoDS::Vertex(vertices.Current()),gp_Pnt(100,100,100),1e-6);
    (void)kernel::BuildShapeMesh(source,.02);
    Require(kernel::detail::MeshCacheHits()==1,"shared native mutation invalidates content key");
    kernel::ReleaseShape(duplicate);
    Require(!kernel::BuildShapeMesh(duplicate,.02).HasValue(),"released handle cannot retrieve a cached mesh");
    kernel::ClearShapeCache();
    Require(kernel::detail::MeshCacheHits()==0,"document cache reset also releases meshes");
}

KACHA_V2_TEST(kernel_export, local_vertex_tolerance_must_not_coarsen_the_offset_face)
{
    using namespace kachakacha::v2;
    NCollection_Array2<gp_Pnt> poles(1, 3, 1, 3);
    for (int i = 1; i <= 3; ++i) {
        for (int j = 1; j <= 3; ++j) {
            poles.SetValue(i, j, gp_Pnt(2. * i, 2. * j, (i == 2 ? 1. : 0.) + (j == 2 ? .6 : 0.)));
        }
    }
    occ::handle<Geom_BezierSurface> baseSurface = new Geom_BezierSurface(poles);
    occ::handle<Geom_OffsetSurface> surface = new Geom_OffsetSurface(baseSurface, .3);
    const auto face = BRepBuilderAPI_MakeFace(surface, 1.e-7).Face();
    const auto original = kernel::StoreShape(face);
    auto copy = BRepBuilderAPI_Copy(face, true, false).Shape();
    TopExp_Explorer vertices(copy, TopAbs_VERTEX);
    Require(vertices.More(), "offset patch has a corner");
    // A Boolean can enlarge one corner's tolerance while leaving the support unchanged.
    BRep_Builder().UpdateVertex(TopoDS::Vertex(vertices.Current()), .011);
    const auto cut = kernel::StoreShape(copy);
    const auto before = kernel::CaptureOutputShape(cut);
    for (double deflection : {.001, .0001}) {
        const auto reference = kernel::BuildShapeMesh(original, deflection);
        const auto actual = kernel::BuildShapeMesh(cut, deflection);
        Require(reference.HasValue() && actual.HasValue(), "both offset patches must tessellate");
        const auto& wanted = reference.Value().triangles;
        const auto& got = actual.Value().triangles;
        Require(!wanted.empty() && got.size() == wanted.size(), "same density despite the corner tolerance");
        double worst = 0.;
        for (std::size_t i = 0; i < wanted.size(); ++i) {
            for (std::size_t k = 0; k < 3; ++k) {
                worst = std::max(worst, geometry::Distance(wanted[i].points[k], got[i].points[k]));
            }
        }
        Require(worst <= 1.e-10, "same triangles on the unchanged support");
        const auto measured = kernel::MeasureMesh(cut, deflection);
        Require(measured.HasValue() && measured.Value().triangleCount == got.size(), "measure the export mesh");
    }
    const auto after = kernel::CaptureOutputShape(cut);
    Require(before.HasValue() && after.HasValue() && before.Value() == after.Value(), "source BRep is untouched");
    kernel::ReleaseShape(cut);
    kernel::ReleaseShape(original);
}

KACHA_V2_TEST(kernel_export, boundary_coincidence_is_only_a_finite_trim_upper_bound)
{
    using namespace kachakacha::v2;
    const auto cylinder=BRepPrimAPI_MakeCylinder(4,9).Shape();
    const kernel::detail::NativeBoundaryDistance probe(cylinder);
    for(double a:{.03,.3,1.4,2.8,4.9,6.2}) {
        const auto distance=probe.Coincident(gp_Pnt(4*std::cos(a),4*std::sin(a),9),1e-9);
        Require(distance&&*distance<=1e-9,"curved native trim is located");
    }
    Require(probe.Coincident(gp_Pnt(4*std::cos(.3),4*std::sin(.3),4.5),1e-9).has_value(),
        "coincident point is classified inside the finite face");
    Require(!probe.Coincident(gp_Pnt(4.01*std::cos(.3),4.01*std::sin(.3),9),1e-9),
        "displaced boundary cannot pass as coincidence");
    Require(!probe.Coincident(gp_Pnt(4,0,12),1e-9),"infinite continuation of seam is outside finite trim");
    modeling::GuideSurfaceRequest request;request.method=modeling::GuideSurfaceMethod::PlanarBoundary;
    modeling::GuideChain outer;outer.role=modeling::ChainRole::OuterBoundary;outer.index=1;outer.closed=true;
    outer.segments=Rectangle(0,0,10,10).segments;
    modeling::GuideChain hole;hole.role=modeling::ChainRole::HoleBoundary;hole.index=1;hole.closed=true;
    hole.segments={CurveSegment::MakeCircle({5,5,0},{0,0,1},{1,0,0},2).Value()};
    request.chains={outer,hole};
    const auto analysis=modeling::AnalyzeGuideSurfaceRequest(request,Tolerance());Require(analysis.HasValue(),"hole input accepted");
    const auto made=kernel::BuildGuideSurface(request,analysis.Value(),Tolerance());Require(made.HasValue(),"finite perforated face");
    TopoDS_Shape face;Require(kernel::LookupShape(made.Value().handle,face),"native trimmed face exists");
    const kernel::detail::NativeBoundaryDistance trimmed(face);
    Require(!trimmed.Coincident(gp_Pnt(5,5,0),1e-9),"infinite supporting surface does not fill the hole");
    Require(!trimmed.Coincident(gp_Pnt(6.9999,5,0),1e-9),"point just inside the hole is not material");
    Require(trimmed.Coincident(gp_Pnt(7.0001,5,0),1e-9).has_value(),"material just outside the hole is classified");
    Require(!trimmed.Coincident(gp_Pnt(11,5,0),1e-9),"supporting plane beyond outer trim is excluded");
    kernel::ReleaseShape(made.Value().handle);
    NCollection_Array2<gp_Pnt> poles(1,2,1,2);
    for(int i=1;i<=2;++i)for(int j=1;j<=2;++j)poles(i,j)=gp_Pnt((i-1)*1e6,(j-1)*1e6,0);
    NCollection_Array1<double> knots(1,2);knots(1)=0;knots(2)=1e-6;
    NCollection_Array1<int> mults(1,2);mults(1)=mults(2)=2;
    const occ::handle<Geom_Surface> scaled=new Geom_BSplineSurface(poles,knots,knots,mults,mults,1,1);
    const std::array<gp_Pnt2d,3> points{{{0,0},{1e-6,0},{0,1e-6}}};BRepBuilderAPI_MakeWire triangle;
    for(std::size_t i=0;i<3;++i) {
        const auto a=points[i],b=points[(i+1)%3];const gp_Vec2d d(a,b);
        const occ::handle<Geom2d_Curve> line=new Geom2d_Line(a,gp_Dir2d(d));
        triangle.Add(BRepBuilderAPI_MakeEdge(line,scaled,0,d.Magnitude()).Edge());
    }
    BRepBuilderAPI_MakeFace scaledFace(scaled,triangle.Wire(),true);
    Require(scaledFace.IsDone()&&BRepLib::BuildCurves3d(scaledFace.Face()),"tiny UV domain on large physical face");
    const kernel::detail::NativeBoundaryDistance scaledProbe(scaledFace.Face());
    Require(!scaledProbe.Coincident(gp_Pnt(5e5,5e5+.0001,0),1e-7),
        "UV ON tolerance cannot admit an outside point farther than physical precision");
}

KACHA_V2_TEST(kernel_export, trimmed_native_extents_keep_holes_and_interior_surface_extrema)
{
    namespace kernel=kachakacha::v2::kernel;
    // A radius-five sphere bored by a radius-three cylinder is an eight-high
    // napkin ring. Z extrema lie on the hole boundary; Y extrema lie inside
    // the curved face. Neither full UV rectangles nor edges alone are enough.
    const auto sphere=BRepPrimAPI_MakeSphere(gp_Pnt(20,-13,7),5).Shape();
    const auto bore=BRepPrimAPI_MakeCylinder(gp_Ax2(gp_Pnt(20,-13,1),gp_Dir(0,0,1)),3,12).Shape();
    BRepAlgoAPI_Cut cut(sphere,bore);Require(cut.IsDone(),"analytic holed sphere can be built");
    const auto handle=kernel::StoreShape(cut.Shape());
    const auto before=kernel::CaptureOutputShape(handle);Require(before.HasValue(),"analytic source captured");
    const double expected[6]={15,-18,3,25,-8,11};
    for(int component=0;component<6;++component) {
        const auto extent=kernel::detail::TrimmedCoordinateExtent(cut.Shape(),component);
        Require(extent.has_value(),"trimmed sphere extent exists");
        RequireNear(*extent,expected[component],1e-6,"trimmed spherical material matches analytic bounds");
    }
    Require(!kernel::detail::TrimmedCoordinateExtent(TopoDS_Shape{},0),"null native shape is rejected safely");
    Require(!kernel::detail::TrimmedCoordinateExtent(cut.Shape(),6),"invalid axis is rejected safely");
    const auto exported=kernel::OutputStep({handle});Require(exported.HasValue(),exported.FirstSummaryJa());
    RequireEqual(kernel::CaptureOutputShape(handle).Value(),before.Value(),"native bounds and STEP leave source bytes unchanged");
    kernel::ReleaseShape(handle);
}

KACHA_V2_TEST(kernel_export, step_curve_comparison_checks_all_spans_and_orientation)
{
    namespace kernel = kachakacha::v2::kernel;
    // Only the middle knot spans contain the bump, between the stations that
    // a uniform 24-sample comparison would evaluate.
    constexpr std::array knots{0., .501, .502, .503, .504, .505, 1.};
    constexpr std::array multiplicities{4, 1, 1, 1, 1, 1, 4};
    NCollection_Array1<double> nativeKnots(1, 7);
    NCollection_Array1<int> nativeMultiplicities(1, 7);
    std::vector<double> expandedKnots;
    for (std::size_t i = 0; i < knots.size(); ++i) {
        nativeKnots(static_cast<int>(i) + 1) = knots[i];
        nativeMultiplicities(static_cast<int>(i) + 1) = multiplicities[i];
        expandedKnots.insert(expandedKnots.end(), multiplicities[i], knots[i]);
    }
    const auto splineEdge = [&](double bump) {
        NCollection_Array1<gp_Pnt> poles(1, 9);
        for (int i = 0; i < 9; ++i) {
            const double x = 10. * (expandedKnots[i + 1] + expandedKnots[i + 2] + expandedKnots[i + 3]) / 3.;
            poles(i + 1) = gp_Pnt(x, i == 4 ? bump : 0., 0.);
        }
        const occ::handle<Geom_BSplineCurve> curve =
            new Geom_BSplineCurve(poles, nativeKnots, nativeMultiplicities, 3);
        return BRepBuilderAPI_MakeEdge(curve).Edge();
    };
    const auto line = BRepBuilderAPI_MakeEdge(gp_Pnt(0, 0, 0), gp_Pnt(10, 0, 0)).Edge();
    const auto displaced = BRepBuilderAPI_MakeEdge(gp_Pnt(0, .001, 0), gp_Pnt(10, .001, 0)).Edge();
    constexpr double tolerance = 1e-5;
    Require(!kernel::detail::StepEdgeDistanceBound(line, splineEdge(.001), tolerance),
        "a deviation between sparse samples must be rejected");
    Require(!kernel::detail::StepEdgeDistanceBound(line, displaced, tolerance),
        "a shifted edge must be rejected");
    const auto bound = kernel::detail::StepEdgeDistanceBound(line, splineEdge(1e-6), tolerance);
    Require(bound && *bound >= 2e-6 / 3. && *bound < tolerance,
        "the Bernstein bound covers the narrow deviation and fits the budget");
    const occ::handle<Geom_Circle> circle = new Geom_Circle(gp_Circ(gp_Ax2(), 3.));
    const auto forward = BRepBuilderAPI_MakeEdge(circle).Edge();
    const auto reversed = BRepBuilderAPI_MakeEdge(circle->Reversed()).Edge();
    const auto reversedBound = kernel::detail::StepEdgeDistanceBound(forward, reversed, tolerance);
    Require(reversedBound && *reversedBound < 1e-8, "the same closed curve can be reversed");
}

namespace {
void ShiftTrimSpeed(const TopoDS_Edge& edge, const TopoDS_Face& face, int i)
{
    double a, b;
    const auto uv = BRep_Tool::CurveOnSurface(edge, face, a, b);
    const double t = a + (b-a)*(.36937+i*.0003), width = (b-a)*.0009;
    NCollection_Array1<double> knots(1, 5);
    knots(1)=a; knots(2)=t-width; knots(3)=t; knots(4)=t+width; knots(5)=b;
    NCollection_Array1<gp_Pnt2d> poles(1, 5);
    NCollection_Array1<int> multiplicities(1, 5);
    for (int k = 1; k <= 5; ++k) {
        poles(k) = uv->Value(knots(k) + (k == 3 ? 1.e-4 : 0.));
        multiplicities(k) = (k == 1 || k == 5) ? 2 : 1;
    }
    const occ::handle<Geom2d_Curve> shifted = new Geom2d_BSplineCurve(poles, knots, multiplicities, 1);
    BRep_Builder builder;
    builder.UpdateEdge(edge, shifted, face, BRep_Tool::Tolerance(edge));
    builder.Range(edge, face, a, b);
}

TopoDS_Shape CylinderTrimExcursion(int i)
{
    // Offset the sector from the box, so each batch has disjoint solids.
    const auto cylinder = BRepPrimAPI_MakeCylinder(gp_Ax2(gp_Pnt(20.,0.,0.),gp_Dir(0.,0.,1.)),
        5.+i*.02, 6.+i*.03, 1.+i*.04).Shape();
    auto shape = BRepBuilderAPI_NurbsConvert(cylinder, true).Shape();
    for (TopExp_Explorer faces(shape, TopAbs_FACE); faces.More(); faces.Next()) {
        const auto face = TopoDS::Face(faces.Current());
        const auto surface = occ::down_cast<Geom_BSplineSurface>(BRep_Tool::Surface(face));
        if (surface.IsNull() || surface->UDegree()!=2) continue;
        int skip = i%2;
        for (TopExp_Explorer edges(face, TopAbs_EDGE); edges.More(); edges.Next()) {
            const auto edge = TopoDS::Edge(edges.Current());
            double a, b;
            const auto curve = occ::down_cast<Geom_BSplineCurve>(BRep_Tool::Curve(edge, a, b));
            if (curve.IsNull() || curve->Degree()!=1 || skip--!=0) continue;
            ShiftTrimSpeed(edge, face, i);
            return shape;
        }
    }
    return {};
}
} // namespace

KACHA_V2_TEST(kernel_export, step_realigns_only_a_valid_native_trim_on_an_export_copy)
{
    namespace kernel = kachakacha::v2::kernel;
    for (int i = 0; i < 24; ++i) {
        const double width = 2. + .01 * i;
        auto shape = BRepBuilderAPI_NurbsConvert(BRepPrimAPI_MakeBox(width, 3.1, 4.2).Shape(), true).Shape();
        TopExp_Explorer faces(shape, TopAbs_FACE);
        for (int n = 0; n < i % 6; ++n) faces.Next();
        const auto face = TopoDS::Face(faces.Current());
        TopExp_Explorer edges(face, TopAbs_EDGE);
        for (int n = 0; n < i / 6; ++n) edges.Next();
        const auto edge = TopoDS::Edge(edges.Current());
        // The input allows this narrow variation in parameter speed. STEP
        // recomputes tolerances, so its original transfer loses validity.
        BRep_Builder builder;
        builder.UpdateEdge(edge, .0006);
        for (TopExp_Explorer v(edge, TopAbs_VERTEX); v.More(); v.Next())
            builder.UpdateVertex(TopoDS::Vertex(v.Current()), .0006);
        ShiftTrimSpeed(edge, face, i);
        Require(BRepCheck_Analyzer(shape, true, true, true).IsValid(), "strict native check before export");
        const auto handle = kernel::StoreShape(shape);
        const auto before = kernel::CaptureOutputShape(handle);
        const auto exported = kernel::OutputStep({handle});
        Require(exported.HasValue() && exported.Diagnostics().empty(), "valid trim survives transfer");
        STEPControl_Reader reader;
        std::istringstream in(exported.Value());
        Require(reader.ReadStream("trim.step", in) == IFSelect_RetDone && reader.TransferRoots(),
            "read back the actual delivered bytes");
        const auto restored = reader.OneShape();
        Require(BRepCheck_Analyzer(restored, true, true, true).IsValid(), "strict STEP shape");
        GProp_GProps mass;
        BRepGProp::VolumeProperties(restored, mass);
        RequireNear(mass.Mass(), width * 3.1 * 4.2, 1.e-7, "original volume retained");
        const auto again = kernel::OutputStep({handle});
        Require(again.HasValue() && again.Diagnostics().empty() && again.Value() == exported.Value(),
            "cache contains only verified output");
        const auto after = kernel::CaptureOutputShape(handle);
        Require(before.HasValue() && after.HasValue() && before.Value() == after.Value(), "unchanged input");
        kernel::ReleaseShape(handle);
    }
}

KACHA_V2_TEST(kernel_export, step_rejects_a_local_parameter_excursion_after_readback)
{
    namespace kernel = kachakacha::v2::kernel;
    const auto verifyReference = [](const std::string& bytes, int count) {
        const std::string marker = "REFERENCE ONLY - DO NOT MANUFACTURE (EXP-W003)";
        const auto first = bytes.find(marker);
        Require(first < bytes.find("ENDSEC;") && first > bytes.find("FILE_DESCRIPTION((")
            && bytes.find(marker, first + 1) == std::string::npos, "one reference warning in the STEP header");
        STEPControl_Reader reader;
        std::istringstream input(bytes);
        Require(reader.ReadStream("reference.step", input) == IFSelect_RetDone && reader.TransferRoots(),
            "a standalone marked STEP can be opened");
        int actual = 0;
        for (TopExp_Explorer e(reader.OneShape(), TopAbs_SOLID); e.More(); e.Next()) ++actual;
        Require(actual == count, "the warning covers the entire selection without dropping a solid");
    };
    // Exercise each of the 24 face/edge occurrences. The 3D edge, endpoints,
    // volume and locus of the pcurve stay fixed, only its speed changes.
    for (int i = 0; i < 24; ++i) {
        const auto box = BRepPrimAPI_MakeBox(5.+i*.02, 6.+i*.03, 7.+i*.04).Shape();
        const auto shape = BRepBuilderAPI_NurbsConvert(box, true).Shape();
        const auto good = kernel::StoreShape(shape);
        const auto baseline = kernel::OutputStep({good});
        Require(baseline.HasValue() && baseline.Diagnostics().empty(), "undisturbed spline box exports cleanly");
        Require(baseline.Value().find("EXP-W003") == std::string::npos, "a normal STEP stays unmarked");
        auto changed = BRepBuilderAPI_Copy(shape, true, false).Shape();
        TopExp_Explorer faces(changed, TopAbs_FACE);
        for (int n = 0; n < i%6; ++n) faces.Next();
        const auto face = TopoDS::Face(faces.Current());
        TopExp_Explorer edges(face, TopAbs_EDGE);
        for (int n = 0; n < i/6; ++n) edges.Next();
        const auto edge = TopoDS::Edge(edges.Current());
        ShiftTrimSpeed(edge, face, i);
        Require(BRepCheck_Analyzer(changed).IsValid(), "ordinary check misses the narrow excursion");
        const auto bad = kernel::StoreShape(changed);
        const auto before = kernel::CaptureOutputShape(bad);
        Require(before.HasValue(), "retain native shape for comparison");
        Require(kernel::detail::ProbeStepForRebuild({bad}, 1.e-6), "existing feature choice is reproducible");
        const auto refused = kernel::OutputStep({bad});
        Require(!refused.HasValue() && refused.FirstCode()=="EXP-P003"
            && refused.FirstDiagnostic().detailsJa.find("許容差")!=std::string::npos,
            "rebuild cache cannot bypass strict STEP trim validation");
        const auto selection = kernel::OutputStep({good, bad});
        Require(!selection.HasValue() && selection.FirstCode()=="EXP-P003",
            "one bad component blocks the entire output");

        // A higher-order trim is reference-only. Repetition and selection must
        // preserve the warning, without masking an error on another solid.
        const auto sector = CylinderTrimExcursion(i);
        Require(!sector.IsNull() && BRepCheck_Analyzer(sector).IsValid(), "ordinary sector check passes");
        const auto reference = kernel::StoreShape(sector);
        const auto raised = kernel::OutputStep({reference});
        const auto repeated = kernel::BuildStepForSelection({reference}, 1.e-6);
        Require(raised.HasValue() && raised.FirstCode()=="EXP-W003"
            && raised.FirstDetailsJa().find("許容差")!=std::string::npos
            && repeated.HasValue() && repeated.FirstCode()=="EXP-W003"
            && repeated.FirstDetailsJa()==raised.FirstDetailsJa(), "repeated export retains trim warning");
        verifyReference(raised.Value(), 1);
        verifyReference(repeated.Value().content, 1);
        const auto combined = i%2 ? kernel::OutputStep({reference, good}) : kernel::OutputStep({good, reference});
        Require(combined.HasValue() && combined.FirstCode()=="EXP-W003", "one warning marks a mixed selection");
        verifyReference(combined.Value(), 2);
        const auto mixed = i%2 ? kernel::OutputStep({reference, bad}) : kernel::OutputStep({bad, reference});
        Require(!mixed.HasValue() && mixed.FirstCode()=="EXP-P003", "a warning cannot hide a rejected trim");
        kernel::ReleaseShape(reference);
        RequireEqual(kernel::CaptureOutputShape(bad).Value(), before.Value(), "source remains unchanged");
        const auto clean = kernel::OutputStep({good});
        Require(clean.HasValue() && clean.Diagnostics().empty() && clean.Value().find("EXP-W003")==std::string::npos,
            "a failed or reference export does not poison a valid one");
        kernel::ReleaseShape(bad);
        kernel::ReleaseShape(good);
    }
}

KACHA_V2_TEST(kernel_export, step_boundary_verification_requires_every_original_edge)
{
    namespace detail = kachakacha::v2::kernel::detail;
    const auto box = BRepPrimAPI_MakeBox(2., 3., 4.).Shape();
    const auto edges = detail::CollectStepSourceEdges(box);
    STEPControl_Writer writer;
    writer.SetTolerance(0.004);
    Require(writer.Transfer(box, STEPControl_AsIs) == IFSelect_RetDone, "native box transfers");
    auto indexed = detail::IndexWrittenStepEdges(writer, edges);
    Require(indexed.size() == 12, "all original edges are indexed");
    std::ostringstream output;
    Require(writer.WriteStream(output) == IFSelect_RetDone, "STEP text is written");
    STEPControl_Reader reader;
    std::istringstream input(output.str());
    Require(reader.ReadStream("bounds.step", input) == IFSelect_RetDone && reader.TransferRoots() == 1,
        "a standard reader restores the STEP solid");
    const auto restored = reader.OneShape();
    Require(detail::VerifyStepBoundaryEdges(reader, restored, indexed), "the 12 original edges match");

    auto& changed = indexed.begin()->second;
    const auto original = changed.locatedEdge;
    gp_Trsf shift;
    shift.SetTranslation(gp_Vec(.01, 0., 0.));
    changed.locatedEdge.Move(TopLoc_Location(shift));
    Require(!detail::VerifyStepBoundaryEdges(reader, restored, indexed), "a shifted boundary cannot pass");
    changed.locatedEdge = original;
    indexed.erase(indexed.begin());
    Require(!detail::VerifyStepBoundaryEdges(reader, restored, indexed), "a missing boundary cannot pass");
}

KACHA_V2_TEST(kernel_export, step_offset_seam_diagnosis_uses_only_the_trimmed_face)
{
    namespace detail = kachakacha::v2::kernel::detail;
    NCollection_Array2<gp_Pnt> poles(1, 3, 1, 2);
    for (int u=1; u<=3; ++u) {
        for (int v=1; v<=2; ++v) poles(u, v) = gp_Pnt(u-1., v-1., u==3 ? 1. : 0.);
    }
    NCollection_Array1<double> uKnots(1, 3), vKnots(1, 2);
    NCollection_Array1<int> uMultiplicities(1, 3), vMultiplicities(1, 2);
    uKnots(1)=0.; uKnots(2)=1.; uKnots(3)=2.;
    vKnots(1)=0.; vKnots(2)=1.;
    uMultiplicities(1)=2; uMultiplicities(2)=1; uMultiplicities(3)=2;
    vMultiplicities(1)=2; vMultiplicities(2)=2;
    const occ::handle<Geom_Surface> basis = new Geom_BSplineSurface(poles, uKnots, vKnots,
        uMultiplicities, vMultiplicities, 1, 1);
    const occ::handle<Geom_Surface> legacy = new Geom_OffsetSurface(basis, .3, true);
    const auto crossing = BRepBuilderAPI_MakeFace(legacy, .1, 1.9, .1, .9, 1e-6).Face();
    const auto away = BRepBuilderAPI_MakeFace(legacy, .1, .9, .1, .9, 1e-6).Face();
    const auto gap = detail::MeasureNativeOffsetSeamGap(crossing);
    Require(gap && std::abs(*gap - .3 * std::sqrt(2. - std::sqrt(2.))) < 1e-6,
        "the active crease gap equals the difference of the two displaced normals");
    Require(!detail::MeasureNativeOffsetSeamGap(away), "a crease outside the trim is irrelevant");
}

KACHA_V2_TEST(kernel_export, legacy_offset_refusal_preserves_original)
{
    using namespace kachakacha::v2;
    std::ifstream input(std::filesystem::path(KACHACAD_TEST_FIXTURE_DIR)/"offset-panel-c0.brep");
    Require(input.good(),"C0 offset regression fixture exists");
    TopoDS_Shape shape;BRep_Builder builder;BRepTools::Read(shape,input,builder);
    Require(!shape.IsNull()&&BRepCheck_Analyzer(shape).IsValid(),"original C0 panel is valid");
    const auto handle=kernel::StoreShape(shape);
    const auto before=kernel::CaptureOutputShape(handle);Require(before.HasValue(),"source captured");
    const auto step=kernel::OutputStep({handle});
    Require(!step.HasValue()&&step.FirstCode()=="EXP-P003","old offset remains a precise refusal until rebuilt");
    const auto after=kernel::CaptureOutputShape(handle);
    Require(after.HasValue()&&before.Value()==after.Value(),"export copy preserves original surface, trims and IDs");
    kernel::ReleaseShape(handle);
}

KACHA_V2_TEST(kernel_export, binary_ipc_preserves_native_geometry_and_rejects_corruption_before_restore)
{
    using namespace kachakacha::v2;
    auto source=BRepPrimAPI_MakeBox(10,20,30).Shape();
    gp_Trsf place;place.SetTranslation(gp_Vec(1234.56789,-987.654321,.123456789));source.Move(place);
    source.Reverse();const auto handle=kernel::StoreShape(source);
    const auto text=kernel::CaptureOutputShape(handle),bytes=kernel::CaptureTransferShape(handle);
    Require(text.HasValue()&&bytes.HasValue(),"native text and disposable binary capture");
    const auto restored=kernel::RestoreTransferShape(bytes.Value());Require(restored.HasValue(),"complete binary restore");
    const auto exact=kernel::CaptureOutputShape(restored.Value());
    Require(exact.HasValue()&&exact.Value()==text.Value(),"position orientation tolerances curves and topology retain exact native text");
    kernel::ReleaseShape(restored.Value());const auto count=kernel::CachedShapeCount();
    Require(!kernel::RestoreTransferShape(bytes.Value()+"extra").HasValue(),"extra bytes refused");
    for(std::size_t n:{0u,1u,16u,40u})Require(!kernel::RestoreTransferShape(bytes.Value().substr(0,n)).HasValue(),"truncated header refused");
    for(std::size_t i=0;i<bytes.Value().size();++i) {
        auto corrupt=bytes.Value();corrupt[i]^=1;
        Require(!kernel::RestoreTransferShape(corrupt).HasValue(),"every single-byte corruption rejected before native reader");
    }
    Require(kernel::CachedShapeCount()==count,"failed restore never leaks a native handle");
    Require(kernel::CaptureOutputShape(handle).Value()==text.Value(),"source native geometry unchanged");
    kernel::ReleaseShape(handle);
    Require(!kernel::CaptureTransferShape(handle).HasValue(),"released handles are not restored from a stale cache");
    std::ifstream input(std::filesystem::path(KACHACAD_TEST_FIXTURE_DIR)/"offset-panel-c0.brep");
    TopoDS_Shape curved;BRep_Builder builder;BRepTools::Read(curved,input,builder);
    Require(!curved.IsNull(),"complex C0 trimmed native solid fixture");
    const auto complex=kernel::StoreShape(curved);const auto original=kernel::CaptureOutputShape(complex);
    const auto binary=kernel::CaptureTransferShape(complex);Require(binary.HasValue(),"offset carrier binary capture");
    const auto recovered=kernel::RestoreTransferShape(binary.Value());Require(recovered.HasValue(),"offset carrier exact restore");
    Require(original.HasValue()&&kernel::CaptureOutputShape(recovered.Value()).Value()==original.Value(),
        "complex curved skins and all native trims survive without STEP healing or approximation");
    kernel::ReleaseShape(complex);kernel::ReleaseShape(recovered.Value());
}

KACHA_V2_TEST(kernel_export, extracted_faces_keep_offset_edge_supports_during_transfer)
{
    using namespace kachakacha::v2;
    std::ifstream input(std::filesystem::path(KACHACAD_TEST_FIXTURE_DIR)/"offset-panel-c0.brep");
    TopoDS_Shape solid;
    BRep_Builder builder;
    BRepTools::Read(solid,input,builder);
    Require(!solid.IsNull(),"C0 offset panel fixture");
    unsigned checked=0;
    for (TopExp_Explorer faces(solid,TopAbs_FACE);faces.More();faces.Next()) {
        // An extracted face retains edge representations on adjacent faces.
        const auto face=kernel::StoreShape(faces.Current());
        const auto before=kernel::CaptureOutputShape(face);
        const auto encoded=kernel::CaptureTransferShape(face);
        Require(before.HasValue()&&encoded.HasValue(),"exact native face captured");
        const auto restored=kernel::RestoreTransferShape(encoded.Value());
        Require(restored.HasValue(),"the face and the adjacent offset supports on its edges can be read");
        const auto after=kernel::CaptureOutputShape(restored.Value());
        Require(after.HasValue()&&after.Value()==before.Value(),"trim geometry and placement are identical");
        kernel::ReleaseShape(restored.Value());kernel::ReleaseShape(face);
        ++checked;
    }
    Require(checked>1,"multiple faces of the original panel checked");
}

KACHA_V2_TEST(kernel_export, nested_single_volume_and_mixed_component_validation)
{
    namespace kernel = kachakacha::v2::kernel;
    const auto box = BRepPrimAPI_MakeBox(6, 7, 8).Shape();
    BRep_Builder builder;
    TopoDS_Compound inner, wrapped;
    builder.MakeCompound(inner);
    builder.Add(inner, box.Reversed());
    inner.Reverse();
    builder.MakeCompound(wrapped);
    builder.Add(wrapped, inner);
    gp_Trsf translation;
    translation.SetTranslation(gp_Vec(103, -71, 12));
    const TopLoc_Location location(translation);
    wrapped.Move(location);

    const auto wrappedHandle = kernel::StoreShape(wrapped);
    const auto original = kernel::CaptureOutputShape(wrappedHandle);
    const auto found = kernel::BooleanSolidComponents(wrappedHandle);
    Require(found.HasValue() && found.Value().size() == 1, "one oriented solid in nested containers");
    TopoDS_Shape component;
    Require(kernel::LookupShape(found.Value().front(), component), "component remains live");
    Require(component.IsEqual(box.Moved(location)),
        "component includes both reversals and inherited placement");
    const auto check = CheckSolidForExport(wrappedHandle, 1e-6);
    Require(check.HasValue() && check.Value().Ok(), "the nested solid passes full export checks");
    RequireNear(check.Value().volumeMm3, 336.0, 1e-8, "the wrapped volume matches the solid volume");
    RequireEqual(kernel::CaptureOutputShape(wrappedHandle).Value(), original.Value(),
        "component extraction and validation retain the original native form");

    TopoDS_Compound mixed;
    builder.MakeCompound(mixed);
    builder.Add(mixed, box);
    builder.Add(mixed, BRepPrimAPI_MakeBox(gp_Pnt(20, 0, 0), 2, 2, 2).Shape().Reversed());
    const auto mixedHandle = kernel::StoreShape(mixed);
    const auto negative = CheckSolidForExport(mixedHandle, 1e-6);
    Require(negative.HasValue() && negative.Value().closed && negative.Value().volumeMm3 > 0
        && !negative.Value().positiveVolume, "a positive aggregate must not hide a reversed component");
    kernel::ReleaseShape(mixedHandle);
    kernel::ReleaseShape(found.Value().front());
    kernel::ReleaseShape(wrappedHandle);
}

#endif // KACHACAD_V2_WITH_OCCT

KACHA_V2_TEST_MAIN("kernel_export_tests")
