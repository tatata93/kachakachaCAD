// 押し出しをカーネルで実際に行う層の試験(AT-EXT-001〜007)。
//
// core が出した予測と、OCCT が作った実物を突き合わせる。
// 合わなければ BuildExtrude が KER-E002 で断る。ここではその両方を確かめる。
#include "kachakacha/base/TestHarness.h"
#include "kachakacha/geometry/CurveSampling.h"
#include "kachakacha/geometry/WireChain.h"
#include "kachakacha/kernel/OcctExtrude.h"
#include "kachakacha/modeling/SubshapeKey.h"
#include "kachakacha/base/Ids.h"
#include <set>
#include <map>
#include "kachakacha/geometry/WireEdit.h"
#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctShapeCache.h"
#include <TopExp_Explorer.hxx>
#endif
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctSolidExport.h"
#include "kachakacha/kernel/OcctSurfaceExtrude.h"
#include "kachakacha/kernel/OcctThicken.h"
#include "kachakacha/kernel/OcctContactStop.h"
#include "kachakacha/kernel/OcctTessellate.h"
#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctShapeCache.h"
#include <BRepAdaptor_Surface.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <gp_Pln.hxx>
#include <gp_Cylinder.hxx>
#include <Geom_BezierSurface.hxx>
#include <Geom_BezierCurve.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Geom_CylindricalSurface.hxx>
#include <Geom_SurfaceOfLinearExtrusion.hxx>
#include <GeomConvert.hxx>
#include <IntCurvesFace_ShapeIntersector.hxx>
#include <NCollection_Array1.hxx>
#include <NCollection_Array2.hxx>
#include <NCollection_IndexedMap.hxx>
#include <TopExp.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <TColgp_Array2OfPnt.hxx>
#include <TopoDS_Wire.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS.hxx>
#include <gp_Lin.hxx>
#include <BRepTools.hxx>
#endif

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

using kachakacha::v2::fabrication::AnalyticSurfaceInfo;
using kachakacha::v2::fabrication::AnalyticSurfaceKind;
using kachakacha::v2::geometry::CurveSegment;
using kachakacha::v2::geometry::GeometryTolerance;
using kachakacha::v2::geometry::Vector3;
using kachakacha::v2::geometry::kPi;
using kachakacha::v2::kernel::BuildExtrude;
using kachakacha::v2::kernel::ClearShapeCache;
using kachakacha::v2::kernel::ExtrudeBuildResult;
using kachakacha::v2::modeling::AnalyzeExtrudeRequest;
using kachakacha::v2::modeling::ExtrudeBooleanMode;
using kachakacha::v2::modeling::ExtrudeDirectionMode;
using kachakacha::v2::modeling::ExtrudeExtentMode;
using kachakacha::v2::modeling::ExtrudeProfile;
using kachakacha::v2::modeling::ExtrudeRequest;
using kachakacha::v2::modeling::ExtrudeTargetKind;
using kachakacha::v2::modeling::KernelShapeHandle;
using kachakacha::v2::modeling::StandardPlane;
using kachakacha::v2::modeling::StandardPlaneKind;
using kachakacha::v2::modeling::WorkPlaneFrame;
using kachakacha::v2::test::Require;
using kachakacha::v2::test::RequireEqual;
using kachakacha::v2::test::RequireNear;

namespace {

[[maybe_unused]] [[nodiscard]] GeometryTolerance Tolerance()
{
    GeometryTolerance tolerance;
    tolerance.modelLinearMm = 1.0e-6;
    tolerance.interactiveJoinMm = 0.01;
    return tolerance;
}

[[maybe_unused]] [[nodiscard]] CurveSegment Line(Vector3 a, Vector3 b)
{
    const auto made = CurveSegment::MakeLine(a, b);
    Require(made.HasValue(), "直線が作れること");
    return made.Value();
}

[[maybe_unused]] [[nodiscard]] ExtrudeProfile Rectangle(double x0, double y0, double x1,
    double y1, double z = 0.0)
{
    ExtrudeProfile profile;
    profile.closed = true;
    profile.segments = {
        Line({x0, y0, z}, {x1, y0, z}),
        Line({x1, y0, z}, {x1, y1, z}),
        Line({x1, y1, z}, {x0, y1, z}),
        Line({x0, y1, z}, {x0, y0, z}),
    };
    return profile;
}

[[maybe_unused]] [[nodiscard]] ExtrudeProfile Circle(Vector3 center, double radius)
{
    ExtrudeProfile profile;
    profile.closed = true;
    const auto made =
        CurveSegment::MakeCircle(center, {0.0, 0.0, 1.0}, {1.0, 0.0, 0.0}, radius);
    Require(made.HasValue(), "円が作れること");
    profile.segments = {made.Value()};
    return profile;
}

[[maybe_unused]] [[nodiscard]] std::string FirstCode(
    const std::vector<kachakacha::v2::base::Diagnostic>& diagnostics)
{
    return diagnostics.empty() ? std::string("(なし)") : diagnostics.front().code;
}

[[maybe_unused]] [[nodiscard]] ExtrudeRequest BasicRequest()
{
    ExtrudeRequest request;
    request.profiles = {Rectangle(0, 0, 40, 20)};
    request.directionMode = ExtrudeDirectionMode::WorldZ;
    request.extent = ExtrudeExtentMode::Distance;
    request.distanceMm = 30.0;
    request.outputs.part = true;
    return request;
}

[[maybe_unused]] [[nodiscard]] kachakacha::v2::base::Result<ExtrudeBuildResult> Build(
    const ExtrudeRequest& request, KernelShapeHandle target = {})
{
    const GeometryTolerance tolerance = Tolerance();
    auto analysis = AnalyzeExtrudeRequest(request, tolerance);
    Require(analysis.HasValue(), "入力検査が通ること");
    return BuildExtrude(request, analysis.Value(), tolerance, target);
}

} // namespace

#ifndef KACHACAD_V2_WITH_OCCT

KACHA_V2_TEST(kernel_extrude_absent, カーネルが無い版は押し出さずに断る)
{
    const auto built = Build(BasicRequest());
    Require(!built.HasValue(), "作れたことにしない");
    RequireEqual(FirstCode(built.Diagnostics()), "KER-E005", "カーネル不在の診断コード");
}

#else

// =====================================================================
//  AT-EXT-001 基本押し出し
// =====================================================================

KACHA_V2_TEST(kernel_extrude, 体積が予測どおりになる)
{
    ClearShapeCache();
    const auto built = Build(BasicRequest());
    Require(built.HasValue(), "作れること");
    RequireNear(built.Value().totalVolumeMm3, 24000.0, 1.0e-6, "体積");
}

KACHA_V2_TEST(kernel_extrude, 面が6枚になる)
{
    const auto built = Build(BasicRequest());
    Require(built.HasValue(), "作れること");
    RequireEqual(std::to_string(built.Value().totalFaceCount), "6", "面の数");
}

KACHA_V2_TEST(kernel_extrude, 部品が1つできる)
{
    const auto built = Build(BasicRequest());
    Require(built.HasValue(), "作れること");
    RequireEqual(std::to_string(built.Value().parts.size()), "1", "部品の数");
    Require(built.Value().parts.front().handle.Valid(), "番号が有効");
}

KACHA_V2_TEST(kernel_extrude, 面に意味的なキーが付く)
{
    const auto built = Build(BasicRequest());
    Require(built.HasValue(), "作れること");
    const auto& keys = built.Value().parts.front().faceKeys;
    RequireEqual(std::to_string(keys.size()), "6", "キーの数");
    std::size_t caps = 0;
    std::size_t sides = 0;
    for (const std::string& key : keys) {
        if (key.rfind("extrude/cap/", 0) == 0) {
            ++caps;
        } else if (key.rfind("extrude/side/", 0) == 0) {
            ++sides;
        }
    }
    RequireEqual(std::to_string(caps), "2", "蓋の数");
    RequireEqual(std::to_string(sides), "4", "側面の数");
}

KACHA_V2_TEST(kernel_extrude, 中央から両側でも体積が同じ)
{
    ExtrudeRequest request = BasicRequest();
    request.extent = ExtrudeExtentMode::SymmetricDistance;
    const auto built = Build(request);
    Require(built.HasValue(), "作れること");
    RequireNear(built.Value().totalVolumeMm3, 24000.0, 1.0e-6, "体積");
}

KACHA_V2_TEST(kernel_extrude, 正負を別々に指定しても体積が合う)
{
    ExtrudeRequest request = BasicRequest();
    request.extent = ExtrudeExtentMode::TwoDistances;
    request.distanceMm = 20.0;
    request.secondDistanceMm = 10.0;
    const auto built = Build(request);
    Require(built.HasValue(), "作れること");
    RequireNear(built.Value().totalVolumeMm3, 800.0 * 30.0, 1.0e-6, "体積");
}

KACHA_V2_TEST(kernel_extrude, 斜めに押しても体積が合う)
{
    ExtrudeRequest request = BasicRequest();
    request.directionMode = ExtrudeDirectionMode::CustomXYZ;
    request.customDirection = {0.0, 1.0, 1.0};
    const auto built = Build(request);
    Require(built.HasValue(), "作れること");
    RequireNear(built.Value().totalVolumeMm3, 800.0 * 30.0 / std::sqrt(2.0), 1.0e-6,
        "体積");
}

// =====================================================================
//  AT-EXT-004 穴付き輪郭。円が多角形へ化けていないことを体積で見る
// =====================================================================

KACHA_V2_TEST(kernel_extrude, 円柱の体積が厳密に合う)
{
    ExtrudeRequest request;
    request.profiles = {Circle({0, 0, 0}, 10.0)};
    request.directionMode = ExtrudeDirectionMode::WorldZ;
    request.extent = ExtrudeExtentMode::Distance;
    request.distanceMm = 25.0;
    request.outputs.part = true;
    const auto built = Build(request);
    Require(built.HasValue(), "作れること");
    RequireNear(built.Value().totalVolumeMm3, kPi * 100.0 * 25.0, 1.0e-6, "体積");
    RequireEqual(std::to_string(built.Value().totalFaceCount), "3", "面の数");
}

KACHA_V2_TEST(kernel_extrude, 貫通穴の分だけ体積が減る)
{
    ExtrudeRequest request;
    request.profiles = {Rectangle(0, 0, 40, 20), Circle({20, 10, 0}, 5.0)};
    request.directionMode = ExtrudeDirectionMode::WorldZ;
    request.extent = ExtrudeExtentMode::Distance;
    request.distanceMm = 30.0;
    request.outputs.part = true;
    const auto built = Build(request);
    Require(built.HasValue(), "作れること");
    RequireNear(built.Value().totalVolumeMm3, (800.0 - kPi * 25.0) * 30.0, 1.0e-6,
        "体積");
    RequireEqual(std::to_string(built.Value().totalFaceCount), "7", "面の数");
}

KACHA_V2_TEST(kernel_extrude, multiple_joint_holes_keep_unique_side_origins_and_end_wires)
{
    using namespace kachakacha::v2;
    base::DeterministicIdGenerator ids(1104);
    for(const bool reversed:{false,true})for(const auto extent:{ExtrudeExtentMode::Distance,ExtrudeExtentMode::SymmetricDistance,ExtrudeExtentMode::TwoDistances}) {
        auto request=BasicRequest();request.extent=extent;request.secondDistanceMm=5;
        request.outputs.endProfileWire=true;
        request.profiles={Rectangle(0,0,40,20),Circle({10,10,0},2),Circle({30,10,0},3)};
        std::set<std::string> wanted;
        std::map<std::string,Vector3> probes;
        if(reversed)for(auto& profile:request.profiles) {
            std::reverse(profile.segments.begin(),profile.segments.end());
            for(auto& segment:profile.segments)segment=geometry::ReverseCurve(segment).Value();
        }
        for(auto& profile:request.profiles)for(std::size_t i=0;i<profile.segments.size();++i) {
            const auto id=ids.NextTyped<base::IdKind::Segment>();profile.segmentIds.push_back(id);
            wanted.insert(modeling::MakeExtrudeSide(id).ToString());
            probes.emplace(modeling::MakeExtrudeSide(id).ToString(),profile.segments[i].Evaluate(.5)+Vector3{0,0,1});
        }
        const auto built=Build(request);Require(built.HasValue(),built.FirstSummaryJa());
        const auto& keys=built.Value().parts.front().faceKeys;std::set<std::string> seen;
        for(const auto& key:keys)if(key.starts_with("extrude/side/")) {
            Require(wanted.contains(key),"every hole/outer wall refers to its actual nonnil source segment");
            Require(seen.insert(key).second,"distinct source walls have distinct keys");
        }
        Require(seen==wanted,"all six source edge keys survive extrusion");
        TopoDS_Shape native;Require(kernel::LookupShape(built.Value().parts.front().handle,native),"native walls available");
        std::size_t faceIndex=0;
        for(TopExp_Explorer e(native,TopAbs_FACE);e.More();e.Next(),++faceIndex) {
            const auto probe=probes.find(keys[faceIndex]);if(probe==probes.end())continue;
            const auto face=kernel::StoreShape(e.Current());const auto gap=kernel::DistanceToShapeSurface(face,probe->second);
            Require(gap.HasValue()&&gap.Value()<1e-6,"the side key identifies the actual wall of that source edge");kernel::ReleaseShape(face);
        }
        Require(built.Value().endProfileWires.size()==3,"end wires include the outer boundary and both holes");
        const auto again=Build(request);Require(again.HasValue(),again.FirstSummaryJa());
        Require(again.Value().parts.front().faceKeys==keys,"rebuild keeps exact semantic keys");
        kernel::ReleaseShape(built.Value().parts.front().handle);kernel::ReleaseShape(again.Value().parts.front().handle);
    }
}

KACHA_V2_TEST(kernel_extrude, 角丸の断面でも体積が合う)
{
    const double radius = 5.0;
    const double width = 40.0;
    const double height = 25.0;
    const auto arc = [&](Vector3 center, double startAngle) {
        const auto made = CurveSegment::MakeCircularArc(center, {0, 0, 1}, {1, 0, 0},
            radius, startAngle, kPi / 2.0);
        Require(made.HasValue(), "角の円弧が作れること");
        return made.Value();
    };
    ExtrudeProfile profile;
    profile.closed = true;
    profile.segments = {
        Line({radius, 0, 0}, {width - radius, 0, 0}),
        arc({width - radius, radius, 0}, -kPi / 2.0),
        Line({width, radius, 0}, {width, height - radius, 0}),
        arc({width - radius, height - radius, 0}, 0.0),
        Line({width - radius, height, 0}, {radius, height, 0}),
        arc({radius, height - radius, 0}, kPi / 2.0),
        Line({0, height - radius, 0}, {0, radius, 0}),
        arc({radius, radius, 0}, kPi),
    };
    ExtrudeRequest request;
    request.profiles = {profile};
    request.directionMode = ExtrudeDirectionMode::WorldZ;
    request.extent = ExtrudeExtentMode::Distance;
    request.distanceMm = 12.0;
    request.outputs.part = true;
    const auto built = Build(request);
    Require(built.HasValue(), "作れること");
    const double area = width * height - (4.0 - kPi) * radius * radius;
    RequireNear(built.Value().totalVolumeMm3, area * 12.0, 1.0e-6, "体積");
}

// =====================================================================
//  AT-EXT-005 複数外周
// =====================================================================

KACHA_V2_TEST(kernel_extrude, 離れた2つの外周から2部品ができる)
{
    ExtrudeRequest request;
    request.profiles = {Rectangle(0, 0, 10, 10), Rectangle(50, 0, 60, 10)};
    request.directionMode = ExtrudeDirectionMode::WorldZ;
    request.extent = ExtrudeExtentMode::Distance;
    request.distanceMm = 4.0;
    request.outputs.part = true;
    const auto built = Build(request);
    Require(built.HasValue(), "作れること");
    RequireEqual(std::to_string(built.Value().parts.size()), "2", "部品の数");
    RequireNear(built.Value().totalVolumeMm3, 2.0 * 100.0 * 4.0, 1.0e-6, "体積");
    for (const auto& part : built.Value().parts) {
        RequireNear(part.volumeMm3, 400.0, 1.0e-6, "1つあたりの体積");
    }
}

// =====================================================================
//  AT-EXT-006 終端方式
// =====================================================================

KACHA_V2_TEST(kernel_extrude, 平面まで押せる)
{
    ExtrudeRequest request = BasicRequest();
    request.extent = ExtrudeExtentMode::ToTarget;
    request.targetKind = ExtrudeTargetKind::Plane;
    WorkPlaneFrame target = StandardPlane(StandardPlaneKind::XY);
    target.origin = {0, 0, 45.0};
    request.targetPlane = target;
    const auto built = Build(request);
    Require(built.HasValue(), "作れること");
    RequireNear(built.Value().totalVolumeMm3, 800.0 * 45.0, 1.0e-4, "体積");
}

KACHA_V2_TEST(kernel_extrude, 傾いた平面まで押すと楔になる)
{
    ExtrudeRequest request = BasicRequest();
    request.extent = ExtrudeExtentMode::ToTarget;
    request.targetKind = ExtrudeTargetKind::Plane;
    WorkPlaneFrame target;
    const double scale = 1.0 / std::sqrt(1.25);
    target.origin = {0, 0, 50.0};
    target.normal = Vector3{-0.5, 0.0, 1.0} * scale;
    target.uAxis = {0, 1, 0};
    target.vAxis = kachakacha::v2::geometry::Cross(target.normal, target.uAxis);
    request.targetPlane = target;
    const auto built = Build(request);
    Require(built.HasValue(), "作れること");
    // 高さは x=0 で 50、x=40 で 70。平均 60。
    RequireNear(built.Value().totalVolumeMm3, 800.0 * 60.0, 1.0e-3, "体積");
}

KACHA_V2_TEST(kernel_extrude, 円筒まで押すと厳密に切れる)
{
    ExtrudeRequest request;
    request.profiles = {Rectangle(-5, -5, 5, 5)};
    request.directionMode = ExtrudeDirectionMode::WorldZ;
    request.extent = ExtrudeExtentMode::ToTarget;
    request.targetKind = ExtrudeTargetKind::AnalyticSurface;
    AnalyticSurfaceInfo cylinder;
    cylinder.kind = AnalyticSurfaceKind::Cylinder;
    cylinder.origin = {0, 0, 0};
    cylinder.axis = {1, 0, 0};
    cylinder.reference = {0, 1, 0};
    cylinder.radiusMm = 50.0;
    request.targetSurface = cylinder;
    request.outputs.part = true;
    const auto built = Build(request);
    Require(built.HasValue(), "作れること");
    // 高さ h(y) = sqrt(2500 - y^2)。x 方向 10mm、y は -5..5 で積分する。
    // ∫ sqrt(2500-y^2) dy = [y/2*sqrt(2500-y^2) + 1250*asin(y/50)]
    const auto integral = [](double y) {
        return 0.5 * y * std::sqrt(2500.0 - y * y) + 1250.0 * std::asin(y / 50.0);
    };
    const double expected = 10.0 * (integral(5.0) - integral(-5.0));
    RequireNear(built.Value().totalVolumeMm3, expected, 1.0e-3, "体積");
    // 曲面のまま切れていれば、上面は平面ではない。
    Require(built.Value().totalFaceCount == 6, "面は6枚");
}

KACHA_V2_TEST(kernel_extrude, 球まで押せる)
{
    ExtrudeRequest request;
    request.profiles = {Rectangle(-3, -3, 3, 3)};
    request.directionMode = ExtrudeDirectionMode::WorldZ;
    request.extent = ExtrudeExtentMode::ToTarget;
    request.targetKind = ExtrudeTargetKind::AnalyticSurface;
    AnalyticSurfaceInfo sphere;
    sphere.kind = AnalyticSurfaceKind::Sphere;
    sphere.origin = {0, 0, 0};
    sphere.radiusMm = 40.0;
    request.targetSurface = sphere;
    request.outputs.part = true;
    const auto built = Build(request);
    Require(built.HasValue(), "作れること");
    Require(built.Value().totalVolumeMm3 > 36.0 * 39.0, "体積は下限より大きい");
    Require(built.Value().totalVolumeMm3 < 36.0 * 40.0, "体積は上限より小さい");
}

KACHA_V2_TEST(kernel_extrude, トーラスまでは厳密に切れないので断る)
{
    ExtrudeRequest request;
    request.profiles = {Rectangle(-3, -3, 3, 3)};
    request.directionMode = ExtrudeDirectionMode::WorldZ;
    request.extent = ExtrudeExtentMode::ToTarget;
    request.targetKind = ExtrudeTargetKind::AnalyticSurface;
    AnalyticSurfaceInfo torus;
    torus.kind = AnalyticSurfaceKind::Torus;
    torus.origin = {0, 0, 100};
    torus.axis = {0, 0, 1};
    torus.reference = {1, 0, 0};
    torus.radiusMm = 50.0;
    torus.secondaryRadiusMm = 10.0;
    request.targetSurface = torus;
    request.outputs.part = true;
    // core は到達判定でトーラスを扱えないので、ここで断る。
    const auto analysis = AnalyzeExtrudeRequest(request, Tolerance());
    Require(!analysis.HasValue(), "作れたことにしない");
    RequireEqual(FirstCode(analysis.Diagnostics()), "EXT-003", "届かないと言う");
}

// =====================================================================
//  AT-EXT-007 足す / 引く
// =====================================================================

namespace {

[[nodiscard]] KernelShapeHandle MakeBlock(double x0, double y0, double x1, double y1,
    double height)
{
    ExtrudeRequest request;
    request.profiles = {Rectangle(x0, y0, x1, y1)};
    request.directionMode = ExtrudeDirectionMode::WorldZ;
    request.extent = ExtrudeExtentMode::Distance;
    request.distanceMm = height;
    request.outputs.part = true;
    const auto built = Build(request);
    Require(built.HasValue(), "元の部品が作れること");
    return built.Value().parts.front().handle;
}

} // namespace

KACHA_V2_TEST(kernel_extrude, 重なる形を足すと体積が和より小さくなる)
{
    ClearShapeCache();
    const KernelShapeHandle block = MakeBlock(0, 0, 40, 20, 30.0);
    ExtrudeRequest request;
    request.profiles = {Rectangle(20, 0, 60, 20)};
    request.directionMode = ExtrudeDirectionMode::WorldZ;
    request.extent = ExtrudeExtentMode::Distance;
    request.distanceMm = 30.0;
    request.outputs.part = true;
    request.booleanMode = ExtrudeBooleanMode::AddToPart;
    request.hasSelectedPart = true;
    const auto built = Build(request, block);
    Require(built.HasValue(), "足せること");
    RequireEqual(std::to_string(built.Value().parts.size()), "1", "1つにまとまる");
    // 0..60 x 0..20 x 30。
    RequireNear(built.Value().totalVolumeMm3, 60.0 * 20.0 * 30.0, 1.0e-4, "体積");
}

KACHA_V2_TEST(kernel_extrude, 離れた形を足すのは断る)
{
    ClearShapeCache();
    const KernelShapeHandle block = MakeBlock(0, 0, 10, 10, 5.0);
    ExtrudeRequest request;
    request.profiles = {Rectangle(50, 0, 60, 10)};
    request.directionMode = ExtrudeDirectionMode::WorldZ;
    request.extent = ExtrudeExtentMode::Distance;
    request.distanceMm = 5.0;
    request.outputs.part = true;
    request.booleanMode = ExtrudeBooleanMode::AddToPart;
    request.hasSelectedPart = true;
    const auto built = Build(request, block);
    Require(!built.HasValue(), "作れたことにしない");
    RequireEqual(FirstCode(built.Diagnostics()), "EXT-005", "非連結の診断コード");
}

KACHA_V2_TEST(kernel_extrude, 穴を引ける)
{
    ClearShapeCache();
    const KernelShapeHandle block = MakeBlock(0, 0, 40, 20, 30.0);
    ExtrudeRequest request;
    request.profiles = {Circle({20, 10, -5}, 5.0)};
    request.directionMode = ExtrudeDirectionMode::WorldZ;
    request.extent = ExtrudeExtentMode::ThroughAll;
    request.outputs.part = true;
    request.booleanMode = ExtrudeBooleanMode::SubtractFromPart;
    request.hasSelectedPart = true;
    const auto built = Build(request, block);
    Require(built.HasValue(), "引けること");
    RequireNear(built.Value().totalVolumeMm3, 24000.0 - kPi * 25.0 * 30.0, 1.0e-4,
        "体積");
}

KACHA_V2_TEST(kernel_extrude, 引いて2つに分かれると個数を知らせる)
{
    ClearShapeCache();
    const KernelShapeHandle block = MakeBlock(0, 0, 40, 20, 10.0);
    ExtrudeRequest request;
    request.profiles = {Rectangle(15, -5, 25, 25)};
    request.directionMode = ExtrudeDirectionMode::WorldZ;
    request.extent = ExtrudeExtentMode::ThroughAll;
    request.outputs.part = true;
    request.booleanMode = ExtrudeBooleanMode::SubtractFromPart;
    request.hasSelectedPart = true;
    const auto built = Build(request, block);
    Require(built.HasValue(), "引けること");
    RequireEqual(std::to_string(built.Value().parts.size()), "2", "2つに分かれる");
    bool told = false;
    for (const auto& note : built.Diagnostics()) {
        if (note.code == "EXT-102") {
            told = true;
        }
    }
    Require(told, "個数を知らせる");
}

KACHA_V2_TEST(kernel_extrude, 引く相手が無ければ断る)
{
    ExtrudeRequest request = BasicRequest();
    request.booleanMode = ExtrudeBooleanMode::SubtractFromPart;
    request.hasSelectedPart = true;
    const auto built = Build(request, KernelShapeHandle{987654321});
    Require(!built.HasValue(), "作れたことにしない");
    RequireEqual(FirstCode(built.Diagnostics()), "KER-E004", "相手が無いときの診断コード");
}

// =====================================================================
//  ワイヤー出力
// =====================================================================

KACHA_V2_TEST(kernel_extrude, 押し出し先の輪郭ワイヤーが取れる)
{
    ExtrudeRequest request = BasicRequest();
    request.outputs.endProfileWire = true;
    const auto built = Build(request);
    Require(built.HasValue(), "作れること");
    RequireEqual(std::to_string(built.Value().endProfileWires.size()), "1", "1本");
    RequireEqual(std::to_string(built.Value().endProfileWires.front().size()), "4",
        "4本の線");
    for (const CurveSegment& segment : built.Value().endProfileWires.front()) {
        RequireNear(segment.StartPoint().z, 30.0, 1.0e-9, "押し出し先の高さ");
    }
}

KACHA_V2_TEST(kernel_extrude, 円の輪郭ワイヤーは円のまま出る)
{
    ExtrudeRequest request;
    request.profiles = {Circle({0, 0, 0}, 10.0)};
    request.directionMode = ExtrudeDirectionMode::WorldZ;
    request.extent = ExtrudeExtentMode::Distance;
    request.distanceMm = 25.0;
    request.outputs.endProfileWire = true;
    const auto built = Build(request);
    Require(built.HasValue(), "作れること");
    RequireEqual(std::to_string(built.Value().endProfileWires.front().size()), "1",
        "1本の線");
    Require(built.Value().endProfileWires.front().front().Kind()
            == kachakacha::v2::geometry::CurveKind::Circle,
        "円のまま");
}

KACHA_V2_TEST(kernel_extrude, 側面の境界ワイヤーが取れる)
{
    ExtrudeRequest request = BasicRequest();
    request.outputs.sideBoundaryWires = true;
    const auto built = Build(request);
    Require(built.HasValue(), "作れること");
    RequireEqual(std::to_string(built.Value().sideBoundaryWires.size()), "4",
        "側面は4枚");
}

KACHA_V2_TEST(kernel_extrude, ワイヤーと部品の点が許容差内で一致する)
{
    // AT-EXT-003 の核。同じ押し出しから出したワイヤーと部品の境界が、
    // 本当に同じ場所にあるかを数で見る。「だいたい同じに見える」では受け入れない。
    // ここがずれると、ワイヤーを型紙に、部品を立体に使ったときに寸法が食い違う。
    ExtrudeRequest request = BasicRequest();
    request.outputs.endProfileWire = true;
    request.outputs.sideBoundaryWires = true;
    request.outputs.part = true;
    const auto built = Build(request);
    Require(built.HasValue(), "作れること");
    Require(!built.Value().parts.empty(), "部品が出ること");
    const GeometryTolerance tolerance;
    const KernelShapeHandle part = built.Value().parts.front().handle;

    std::size_t checked = 0;
    const auto checkWire = [&](const std::vector<CurveSegment>& wire,
                               const char* what) {
        for (const CurveSegment& segment : wire) {
            // 両端と中間を見る。曲線は点列へ落として調べる(検査用の点列である)。
            for (const auto& sample :
                kachakacha::v2::geometry::SampleCurve(segment, tolerance.modelLinearMm)) {
                const auto distance =
                    kachakacha::v2::kernel::DistanceToShapeSurface(part, sample.position);
                Require(distance.HasValue(), std::string(what) + " の距離が測れること");
                Require(distance.Value() <= tolerance.modelLinearMm,
                    std::string(what) + " の点が部品の表面に載っていること: "
                        + std::to_string(distance.Value()) + " mm");
                ++checked;
            }
        }
    };
    for (const auto& wire : built.Value().endProfileWires) {
        checkWire(wire, "押し出し先の輪郭");
    }
    for (const auto& wire : built.Value().sideBoundaryWires) {
        checkWire(wire, "側面の境界");
    }
    Require(checked >= 16, "十分な数の点を見たこと: " + std::to_string(checked));
}

KACHA_V2_TEST(kernel_extrude, 曲がった輪郭でもワイヤーと部品が一致する)
{
    // 直線だけだと、たまたま合っているだけかもしれない。円でも見る。
    ExtrudeRequest request;
    request.profiles = {Circle({0, 0, 0}, 10.0)};
    request.directionMode = ExtrudeDirectionMode::WorldZ;
    request.extent = ExtrudeExtentMode::Distance;
    request.distanceMm = 25.0;
    request.outputs.endProfileWire = true;
    request.outputs.part = true;
    const auto built = Build(request);
    Require(built.HasValue(), "作れること");
    Require(!built.Value().parts.empty(), "部品が出ること");
    const GeometryTolerance tolerance;
    const KernelShapeHandle part = built.Value().parts.front().handle;
    std::size_t checked = 0;
    for (const auto& wire : built.Value().endProfileWires) {
        for (const CurveSegment& segment : wire) {
            for (const auto& sample :
                kachakacha::v2::geometry::SampleCurve(segment, tolerance.modelLinearMm)) {
                const auto distance =
                    kachakacha::v2::kernel::DistanceToShapeSurface(part, sample.position);
                Require(distance.HasValue(), "距離が測れること");
                Require(distance.Value() <= tolerance.modelLinearMm,
                    "円の点が部品の表面に載っていること: "
                        + std::to_string(distance.Value()) + " mm");
                ++checked;
            }
        }
    }
    Require(checked >= 8, "十分な数の点を見たこと: " + std::to_string(checked));
}

KACHA_V2_TEST(kernel_extrude, 表にない形の距離は測らずに断る)
{
    const auto refused = kachakacha::v2::kernel::DistanceToShapeSurface(
        KernelShapeHandle{}, Vector3{0, 0, 0});
    Require(!refused.HasValue(), "断ること");
}

// =====================================================================
//  予測との突き合わせ
// =====================================================================

KACHA_V2_TEST(kernel_extrude, 同じ入力からは毎回同じ体積になる)
{
    ClearShapeCache();
    const ExtrudeRequest request = BasicRequest();
    double reference = 0.0;
    for (int attempt = 0; attempt < 5; ++attempt) {
        const auto built = Build(request);
        Require(built.HasValue(), "作れること");
        if (attempt == 0) {
            reference = built.Value().totalVolumeMm3;
        } else {
            RequireNear(built.Value().totalVolumeMm3, reference, 1.0e-12, "毎回同じ");
        }
    }
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_extrude, とても小さい形でも作れる)
{
    ExtrudeRequest request;
    request.profiles = {Rectangle(0, 0, 0.5, 0.2)};
    request.directionMode = ExtrudeDirectionMode::WorldZ;
    request.extent = ExtrudeExtentMode::Distance;
    request.distanceMm = 0.1;
    request.outputs.part = true;
    const auto built = Build(request);
    Require(built.HasValue(), "作れること");
    RequireNear(built.Value().totalVolumeMm3, 0.5 * 0.2 * 0.1, 1.0e-12, "体積");
}

KACHA_V2_TEST(kernel_extrude, とても大きい形でも作れる)
{
    ExtrudeRequest request;
    request.profiles = {Rectangle(0, 0, 5000, 3000)};
    request.directionMode = ExtrudeDirectionMode::WorldZ;
    request.extent = ExtrudeExtentMode::Distance;
    request.distanceMm = 2000.0;
    request.outputs.part = true;
    const auto built = Build(request);
    Require(built.HasValue(), "作れること");
    RequireNear(built.Value().totalVolumeMm3 / 1.0e9, 5000.0 * 3000.0 * 2000.0 / 1.0e9,
        1.0e-6, "体積");
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_extrude, 原点から遠い場所でも作れる)
{
    ExtrudeRequest request;
    request.profiles = {Rectangle(100000, 100000, 100040, 100020)};
    request.directionMode = ExtrudeDirectionMode::WorldZ;
    request.extent = ExtrudeExtentMode::Distance;
    request.distanceMm = 30.0;
    request.outputs.part = true;
    const auto built = Build(request);
    Require(built.HasValue(), "作れること");
    RequireNear(built.Value().totalVolumeMm3, 24000.0, 1.0e-3, "体積");
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_extrude, 穴の回り順と平面の向きによらず窓が抜ける)
{
    for (int axis = 0; axis < 3; ++axis) for (bool reversed : {false, true}) {
        auto request = BasicRequest();
        request.profiles = {Rectangle(0, 0, 40, 20), Rectangle(5, 5, 15, 15)};
        for (auto& profile : request.profiles) {
            std::vector<CurveSegment> transformed;
            auto transform = [axis](Vector3 p) {
                if (axis == 1) return Vector3{p.x, 18.1, p.y};
                if (axis == 2) return Vector3{10, p.x, p.y};
                return p;
            };
            for (const auto& segment : profile.segments) {
                transformed.push_back(Line(transform(segment.StartPoint()), transform(segment.EndPoint())));
            }
            profile.segments = std::move(transformed);
        }
        if (reversed) {
            auto& segments = request.profiles[1].segments;
            std::vector<CurveSegment> back;
            for (auto it = segments.rbegin(); it != segments.rend(); ++it) {
                back.push_back(Line(it->EndPoint(), it->StartPoint()));
            }
            segments = std::move(back);
        }
        request.directionMode = ExtrudeDirectionMode::CustomXYZ;
        request.customDirection = axis == 0 ? Vector3{0,0,1}
            : axis == 1 ? Vector3{0,-1,0} : Vector3{1,0,0};
        const auto built = Build(request);
        Require(built.HasValue(), "穴を埋めず押し出せる");
        RequireNear(built.Value().totalVolumeMm3, 21000.0, 1.0e-4, "外周から穴を引いた体積");
        ClearShapeCache();
    }
}

KACHA_V2_TEST(kernel_extrude, OppositeDirectionsRetainOutwardSolids)
{
    for (const double sign : {-1.0, 1.0}) {
        auto request = BasicRequest();
        request.profiles = {Circle({0,0,0},4.3)};
        request.directionMode = ExtrudeDirectionMode::CustomXYZ;
        request.customDirection = {0,0,sign};
        request.distanceMm = 2.2;
        const auto built = Build(request);
        Require(built.HasValue(), "Wheel disc builds in both directions");
        const auto checked = kachakacha::v2::kernel::CheckSolidForExport(built.Value().parts.front().handle,1e-6);
        Require(checked.HasValue() && checked.Value().Ok(), "Signed outward closed solid passes independent export check");
        RequireNear(checked.Value().volumeMm3,kPi*4.3*4.3*2.2,1e-6,"Physical signed volume");
        ClearShapeCache();
    }
}
KACHA_V2_TEST(kernel_extrude, BezierDiscGetsACompletedGeometricExportCheck)
{
    auto request=BasicRequest();ExtrudeProfile profile;profile.closed=true;
    const double r=1.6,k=4.0/3*std::tan(kPi/8);
    for(int q=0;q<4;++q) {
        const double a=q*kPi/2,b=a+kPi/2;
        const Vector3 p{0,r*std::cos(a),23+r*std::sin(a)},t{0,r*std::cos(b),23+r*std::sin(b)};
        const Vector3 v{0,-r*std::sin(a),r*std::cos(a)},w{0,-r*std::sin(b),r*std::cos(b)};
        profile.segments.push_back(CurveSegment::MakeCubicBezier({p,p+v*k,t-w*k,t}).Value());
    }
    request.profiles={profile};request.directionMode=ExtrudeDirectionMode::CustomXYZ;
    request.customDirection={1,0,0};request.distanceMm=1;
    const auto built=Build(request);Require(built.HasValue(),"Bezier tank end disc builds");
    const auto checked=kachakacha::v2::kernel::CheckSolidForExport(built.Value().parts.front().handle,1e-6);
    Require(checked.HasValue()&&checked.Value().Ok(),"Exact NURBS analysis copy completes the aborted OCCT check");
    RequireNear(checked.Value().volumeMm3,built.Value().totalVolumeMm3,1e-8,"Analysis preserves source volume");
    ClearShapeCache();
}
KACHA_V2_TEST(kernel_extrude, TerminalFaceOffsetsPreserveExactVolume)
{
    for (double offset : {-2.0, 0.0, 3.0}) {
        ClearShapeCache();
        auto request = BasicRequest();
        request.customDirection = {0,0,1};
        request.targetKind = ExtrudeTargetKind::Plane;
        request.targetPlane.origin = {0,0,10};
        request.targetPlane.normal = {0,0,1};
        const auto made = kachakacha::v2::kernel::BuildExtrudeToFace(request, {}, {}, Tolerance(), offset);
        Require(made.HasValue(), "Positive and negative stop offsets build");
        RequireNear(made.Value().totalVolumeMm3, 800.0 * (10.0 + offset), 1e-5, "Exact cap position");
    }
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_extrude, TerminalFaceHoleBetweenSamplesIsRejected)
{
    ClearShapeCache();
    BRepBuilderAPI_MakeFace stop(gp_Pln(gp_Pnt(0,0,10), gp_Dir(0,0,1)), -1, 41, -1, 21);
    BRepBuilderAPI_MakePolygon hole;
    hole.Add(gp_Pnt(7.11,8.21,10)); hole.Add(gp_Pnt(7.11,8.23,10));
    hole.Add(gp_Pnt(7.13,8.23,10)); hole.Add(gp_Pnt(7.13,8.21,10)); hole.Close();
    stop.Add(hole.Wire());
    auto request = BasicRequest(); request.customDirection = {0,0,1};
    const auto made = kachakacha::v2::kernel::BuildExtrudeToFace(request, {},
        kachakacha::v2::kernel::StoreShape(stop.Shape()), Tolerance());
    Require(!made.HasValue(), "A tiny missing area must not become a filled cap");
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_extrude, TerminalFaceBehindSourceIsRejected)
{
    auto request = BasicRequest(); request.customDirection = {0,0,1};
    request.targetKind = ExtrudeTargetKind::Plane;
    request.targetPlane.origin = {0,0,10}; request.targetPlane.normal = {0,0,1};
    const auto made = kachakacha::v2::kernel::BuildExtrudeToFace(request, {}, {}, Tolerance(), -11);
    Require(!made.HasValue(), "A negative offset beyond the starting face cannot extrude forward");
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_extrude, ThickenStopPlaneDoesNotDependOnItsOrigin)
{
    using namespace kachakacha::v2::kernel;
    for (const Vector3 origin : {Vector3{0,0,10}, Vector3{-100,0,-90}}) {
        ClearShapeCache();
        BRepBuilderAPI_MakeFace source(gp_Pln(gp_Pnt(0,0,0),gp_Dir(0,0,1)),0,2,0,2);
        const auto handle=StoreShape(source.Shape());
        WorkPlaneFrame plane;plane.origin=origin;plane.normal={-1,0,1};
        const auto made=ThickenSurfaceToFace(handle,{},plane,-0.5,Tolerance());
        Require(made.HasValue(),"Equivalent tilted terminal planes reach the same side");
        RequireNear(made.Value().volumeMm3,42.0,1e-5,"Volume under z=x+9.5 for 2x2 base");
    }
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_extrude, ThickenFiniteStopWithOffsetAndReverse)
{
    using namespace kachakacha::v2::kernel;
    for(double sign:{-1.0,1.0}) for(double offset:{-0.125,0.0,0.25}) {
        ClearShapeCache();
        BRepBuilderAPI_MakeFace source(gp_Pln(gp_Pnt(0,0,0),gp_Dir(0,0,1)),0,2,0,2);
        BRepBuilderAPI_MakeFace stop(gp_Pln(gp_Pnt(0,0,sign*3),gp_Dir(0,0,1)),-1,3,-1,3);
        const auto made=ThickenSurfaceToFace(StoreShape(source.Shape()),StoreShape(stop.Shape()),{},offset,Tolerance());
        Require(made.HasValue(),"Finite planar surfaces support both directions and fractional offsets");
        RequireNear(made.Value().volumeMm3,4*(3+offset),1e-5,"Normal direction offset reaches exact cap");
        const auto checked=CheckSolidForExport(made.Value().handle,Tolerance().modelLinearMm);
        Require(checked.HasValue()&&checked.Value().Ok(),"Result is a valid closed manufacturing solid");
    }
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_extrude, FiniteTiltedStopDirectionUsesIntersection)
{
    using namespace kachakacha::v2::kernel;
    ClearShapeCache();
    BRepBuilderAPI_MakeFace source(gp_Pln(gp_Pnt(0,0,0),gp_Dir(0,0,1)),-0.5,0.5,-0.5,0.5);
    BRepBuilderAPI_MakePolygon boundary;
    boundary.Add(gp_Pnt(-100,-1,-90));boundary.Add(gp_Pnt(1,-1,11));
    boundary.Add(gp_Pnt(1,1,11));boundary.Add(gp_Pnt(-100,1,-90));boundary.Close();
    BRepBuilderAPI_MakeFace stop(boundary.Wire());
    const auto made=ThickenSurfaceToFace(StoreShape(source.Shape()),StoreShape(stop.Shape()),{},0,Tolerance());
    Require(made.HasValue(),"Off-center finite tilted face chooses positive intersection, not centroid direction");
    RequireNear(made.Value().volumeMm3,10,1e-5,"Finite tilted stop covers unit square at mean height 10");
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_extrude, CurvedStopExtremaBetweenSourceMeshSamples)
{
    using namespace kachakacha::v2::kernel;
    ClearShapeCache();
    BRepBuilderAPI_MakeFace source(gp_Pln(gp_Pnt(0,0,0),gp_Dir(0,0,1)),0,1,0,1);
    TColgp_Array2OfPnt poles(1,9,1,2);
    for(int i=1;i<=9;++i)for(int j=1;j<=2;++j)poles.SetValue(i,j,gp_Pnt((i-1)/8.0,j-1,1+(i==5?500:0)));
    Handle(Geom_BezierSurface) surface=new Geom_BezierSurface(poles);
    BRepBuilderAPI_MakeFace stop(surface,0,1,0,1,1e-8);
    ExtrudeRequest request;request.customDirection={0,0,1};
    const auto made=BuildExtrudeToFace(request,StoreShape(source.Shape()),StoreShape(stop.Shape()),Tolerance());
    Require(made.HasValue(),"A high stop between mesh ray samples builds the complete curved cap");
    RequireNear(made.Value().totalVolumeMm3,1+500.0/9.0,0.001,"Exact integral of degree-eight Bernstein cap, no artificial flat truncation");
    ClearShapeCache();
}


KACHA_V2_TEST(kernel_extrude, FiniteFacePreservesBothHolesForAllLoopWindings)
{
    using namespace kachakacha::v2::kernel;
    // Two independently drawn openings. The plane inferred for the outer loop
    // can flip even when neither circle has been edited.
    for (int winding = 0; winding < 8; ++winding) {
        for (const double height : {0.10, -0.60, 3.60}) {
            ClearShapeCache();
            const auto hole = [&](int bit, double x, double radius) {
                auto profile = Circle({x, 0, 0}, radius);
                if (winding & bit) {
                    profile.segments = {CurveSegment::MakeCircle({x, 0, 0},
                        {0, 0, -1}, {1, 0, 0}, radius).Value()};
                }
                return profile;
            };
            auto request = BasicRequest();
            request.profiles = {Rectangle(-6, -3, 6, 3), hole(2, -2, 1.32), hole(4, 2, 1.48)};
            if (winding & 1) request.profiles.front() = Rectangle(6, -3, -6, 3);
            request.directionMode = ExtrudeDirectionMode::CustomXYZ;
            request.customDirection = {height == 3.60 ? .25 : 0., 0., 1.};
            request.reversed = height < 0;
            request.extent = ExtrudeExtentMode::ToTarget;
            const auto stop = StoreShape(BRepBuilderAPI_MakeFace(
                gp_Pln(gp_Pnt(0, 0, height), gp_Dir(0, 0, 1)), -9, 9, -4, 4).Face());
            const auto made = BuildExtrudeToFace(request, {}, stop, Tolerance());
            Require(made.HasValue(), "winding " + std::to_string(winding) + ", height "
                + std::to_string(height) + ": " + made.FirstSummaryJa());
            Require(made.Value().parts.size() == 1, "Only one body, both holes open");
            const double area = 72.0 - kPi * (1.32 * 1.32 + 1.48 * 1.48);
            RequireNear(made.Value().totalVolumeMm3, area * std::abs(height), 1e-5,
                "Volume must exclude both holes even for oblique travel");
            const auto handle = made.Value().parts.front().handle;
            const auto valid = CheckSolidForExport(handle, 1e-6);
            Require(valid.HasValue() && valid.Value().Ok(), "Closed solid for export");
            TopoDS_Shape shape;
            Require(LookupShape(handle, shape), "Output handle retained");
            IntCurvesFace_ShapeIntersector hits;
            hits.Load(shape, 1e-7);
            for (double x : {-2., 0., 2.}) {
                hits.Perform(gp_Lin(gp_Pnt(x, 0, 0), gp_Dir(height == 3.60 ? .25 : 0., 0., 1.)), -8, 8);
                Require(hits.IsDone() && hits.NbPnt() == (x == 0 ? 2 : 0),
                    "The web remains between two clear bores");
            }
        }
    }
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_extrude, HeadlightReachesExtendedCentralPlane)
{
    using namespace kachakacha::v2::kernel;
    auto request=BasicRequest();request.profiles={Circle({30,0,0},2)};
    request.customDirection={0,0,1};request.extent=ExtrudeExtentMode::ToTarget;
    const auto stop=StoreShape(BRepBuilderAPI_MakeFace(gp_Pln(gp_Pnt(0,0,10),gp_Dir(-.1,0,1)),-2,2,-2,2).Face());
    Require(!BuildExtrudeToFace(request,{},stop,Tolerance()).HasValue(),"Finite central face does not cover lateral light");
    kachakacha::v2::modeling::ExtrudeEndCap cap;cap.extendTargetPlane=true;
    const auto made=BuildExtrudeEndCap(request,{},stop,Tolerance(),.25,cap);
    Require(made.HasValue(),made.FirstSummaryJa());
    RequireNear(made.Value().totalVolumeMm3,4*kPi*13.25,1e-5,"Light ends on z=10+.1x+.25, not at the central face centroid");
    const auto checked=CheckSolidForExport(made.Value().parts.front().handle,1e-6);
    Require(checked.HasValue()&&checked.Value().Ok(),"Light is a closed exportable solid");
    ClearShapeCache();
}
KACHA_V2_TEST(kernel_extrude, EndCapOrientationIndependentOfDistanceAndStop)
{
    using namespace kachakacha::v2::kernel;
    using namespace kachakacha::v2::modeling;
    for(auto extent:{ExtrudeExtentMode::Distance,ExtrudeExtentMode::SymmetricDistance,ExtrudeExtentMode::TwoDistances,ExtrudeExtentMode::ToTarget})
    for(double sign:{-1.0,1.0}) {
        auto request=BasicRequest();request.profiles={Rectangle(-2,-1,2,1)};
        request.customDirection={0,0,sign};request.distanceMm=10;request.secondDistanceMm=3;request.extent=extent;
        request.targetKind=ExtrudeTargetKind::Plane;request.targetPlane.origin={0,0,sign*10};request.targetPlane.normal={0,.2,1};
        ExtrudeEndCap cap;cap.mode=EndCapMode::Reference;cap.referenceNormal={-.3,0,1};
        const auto made=BuildExtrudeEndCap(request,{},{},Tolerance(),0,cap);Require(made.HasValue(),made.FirstSummaryJa());
        RequireNear(made.Value().totalVolumeMm3,extent==ExtrudeExtentMode::TwoDistances?104:80,1e-5,"Mean distance unchanged by cap tilt");
        const auto checked=CheckSolidForExport(made.Value().parts.front().handle,1e-6);
        Require(checked.HasValue()&&checked.Value().Ok(),"Tilted cap stays closed with positive volume");
        ClearShapeCache();
    }
}
KACHA_V2_TEST(kernel_extrude, EndCapSourceAndAngleAndInvalidInputs)
{
    using namespace kachakacha::v2::kernel;using namespace kachakacha::v2::modeling;
    auto request=BasicRequest();request.profiles={Rectangle(-2,-1,2,1)};request.customDirection={0,0,1};request.distanceMm=10;
    request.extent=ExtrudeExtentMode::ToTarget;request.targetKind=ExtrudeTargetKind::Plane;
    request.targetPlane.origin={0,0,10};request.targetPlane.normal={-.5,0,1};
    ExtrudeEndCap cap;cap.mode=EndCapMode::Source;
    auto made=BuildExtrudeEndCap(request,{},{},Tolerance(),0,cap);Require(made.HasValue(),made.FirstSummaryJa());
    auto mesh=BuildShapeMesh(made.Value().parts[0].handle);Require(mesh.HasValue(),"source cap mesh");
    RequireNear(mesh.Value().maximum.z,10,1e-5,"Source orientation remains horizontal even with tilted stop");
    request.extent=ExtrudeExtentMode::Distance;cap.mode=EndCapMode::Angle;cap.tiltRad=.2;
    made=BuildExtrudeEndCap(request,{},{},Tolerance(),0,cap);Require(made.HasValue(),made.FirstSummaryJa());
    mesh=BuildShapeMesh(made.Value().parts[0].handle);Require(mesh.HasValue()&&mesh.Value().maximum.z>10.1,"Angle changes actual cap geometry");
    cap.mode=EndCapMode::Reference;cap.referenceNormal={1,0,0};
    Require(!BuildExtrudeEndCap(request,{},{},Tolerance(),0,cap).HasValue(),"Parallel cap rejected");
    cap.referenceNormal={};Require(!BuildExtrudeEndCap(request,{},{},Tolerance(),0,cap).HasValue(),"Missing reference rejected");
    cap.referenceNormal={10,0,1};request.distanceMm=.1;
    Require(!BuildExtrudeEndCap(request,{},{},Tolerance(),0,cap).HasValue(),"Cap crossing source rejected");
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_extrude, RingCapAnchorMayLieInHole)
{
    using namespace kachakacha::v2::kernel;using namespace kachakacha::v2::modeling;
    auto request=BasicRequest();request.profiles={Rectangle(-2,-2,2,2),Rectangle(-1,-1,1,1)};
    request.customDirection={0,0,1};request.extent=ExtrudeExtentMode::ToTarget;
    BRepBuilderAPI_MakeFace stop(gp_Pln(gp_Pnt(0,0,10),gp_Dir(0,0,1)),-3,3,-3,3);
    BRepBuilderAPI_MakePolygon hole;hole.Add(gp_Pnt(-.5,-.5,10));hole.Add(gp_Pnt(-.5,.5,10));
    hole.Add(gp_Pnt(.5,.5,10));hole.Add(gp_Pnt(.5,-.5,10));hole.Close();stop.Add(hole.Wire());
    ExtrudeEndCap cap;cap.mode=EndCapMode::Reference;cap.referenceNormal={.1,0,1};
    const auto made=BuildExtrudeEndCap(request,{},StoreShape(stop.Face()),Tolerance(),0,cap);
    Require(made.HasValue(),made.FirstSummaryJa());RequireNear(made.Value().totalVolumeMm3,120,1e-5,"Material reaches stop although bounding-box center lies in hole");
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_extrude, IndependentEndCapUsesOffsetBeforeReachTest)
{
    using namespace kachakacha::v2::kernel;using namespace kachakacha::v2::modeling;
    auto request=BasicRequest();request.profiles={Rectangle(-2,-1,2,1)};request.customDirection={0,0,1};
    request.extent=ExtrudeExtentMode::ToTarget;request.targetKind=ExtrudeTargetKind::Plane;
    request.targetPlane.origin={0,0,-1};request.targetPlane.normal={0,0,1};
    ExtrudeEndCap cap;cap.mode=EndCapMode::Reference;cap.referenceNormal={.1,0,1};
    const auto made=BuildExtrudeEndCap(request,{},{},Tolerance(),3,cap);
    Require(made.HasValue(),made.FirstSummaryJa());RequireNear(made.Value().totalVolumeMm3,16,1e-5,"Offset brings stop forward before coverage test");
    ClearShapeCache();
}
KACHA_V2_TEST(kernel_extrude, NativeCapWiresMatchSolidAndPreserveClosedLoops)
{
    using namespace kachakacha::v2::kernel;
    for (bool ring : {false, true}) for (bool tilted : {false, true}) {
        auto request = BasicRequest();
        request.profiles = {Circle({0,0,0}, 2)};
        if (ring) request.profiles.push_back(Circle({0,0,0}, 1));
        request.customDirection = {0,0,1}; request.extent = ExtrudeExtentMode::ToTarget;
        request.targetKind = ExtrudeTargetKind::Plane;
        request.targetPlane.origin = {0,0,10}; request.targetPlane.normal = tilted ? Vector3{-.3,0,1} : Vector3{0,0,1};
        const auto made = BuildExtrudeToFace(request, {}, {}, Tolerance());
        Require(made.HasValue(), made.FirstSummaryJa());
        const auto& value = made.Value();
        Require(value.startProfileWires.size() == (ring ? 2 : 1), "Each source loop retained");
        Require(value.endProfileWires.size() == (ring ? 2 : 1), "Each cap loop retained including holes");
        for (const auto* loops : {&value.startProfileWires, &value.endProfileWires}) {
            for (const auto& loop : *loops) {
                Require(kachakacha::v2::geometry::SegmentsFormClosedLoop(loop, Tolerance()), "Native cap ordered and closed");
                for (const auto& curve : loop) for (int i=0;i<=32;++i) {
                    const auto p=curve.Evaluate(i/32.0);
                    const auto gap=DistanceToShapeSurface(value.parts.front().handle,p);
                    Require(gap.HasValue() && gap.Value() <= Tolerance().modelLinearMm*1.01, "Wire lies on final native body");
                    if (loops == &value.endProfileWires)
                        RequireNear(p.z,10+(tilted?.3*p.x:0),Tolerance().modelLinearMm,"End wire on selected plane, not extended prism");
                }
            }
        }
        if (!tilted) Require(value.endProfileWires.front().front().Kind()==kachakacha::v2::geometry::CurveKind::Circle,"Circular cap stays circle");
        for (const auto& run : value.sideBoundaryWires) for (const auto& c : run) {
            Require(std::min(c.StartPoint().z,c.EndPoint().z)<.001,"Side reaches start");
            Require(std::max(c.StartPoint().z,c.EndPoint().z)>9,"Side reaches actual stop");
        }
        ClearShapeCache();
    }
}

KACHA_V2_TEST(kernel_extrude, CurvedPrismRejectsFoldedSourceAndKeepsMonotoneSource)
{
    using namespace kachakacha::v2::kernel;
    for (bool folded : {false, true}) {
        NCollection_Array2<gp_Pnt> poles(1, 3, 1, 4);
        const double foldingY[] = {0., 4., -3., 1.};
        for (int u = 1; u <= 3; ++u)
            for (int v = 1; v <= 4; ++v)
                poles.SetValue(u, v, gp_Pnt(u == 2 ? 1. : 0.,
                    folded ? foldingY[v-1] : (v-1)/3., (u-1)*2.));
        const occ::handle<Geom_BezierSurface> support = new Geom_BezierSurface(poles);
        const auto source = StoreShape(BRepBuilderAPI_MakeFace(support, 1e-7).Face());
        const auto before = CaptureOutputShape(source);
        Require(before.HasValue(), "source captured");
        const auto cached = CachedShapeCount();
        const auto made = BuildSurfaceExtrude(source, {1,0,0}, 0., .3, Tolerance());
        if (folded) {
            Require(!made.HasValue(), "closed-looking prism with a folded section is refused");
            Require(CachedShapeCount() == cached, "failed prism releases all transient solids");
        } else {
            Require(made.HasValue(), made.FirstSummaryJa());
            RequireNear(made.Value().totalVolumeMm3, 1.2, 1e-8, "monotone curved prism is accepted");
            for (const auto& part : made.Value().parts) ReleaseShape(part.handle);
        }
        Require(before.Value() == CaptureOutputShape(source).Value(), "source cap is retained");
        ReleaseShape(source);
    }
}

KACHA_V2_TEST(kernel_extrude, ContactStopKeepsUncoveredMaterialAndUsesNearestTrimmedFace)
{
    using namespace kachakacha::v2::kernel;
    const auto sheet = [](double depth, double x1) {
        return StoreShape(BRepBuilderAPI_MakeFace(
            gp_Pln(gp_Pnt(0,0,depth),gp_Dir(0,0,1)),0,x1,0,10).Face());
    };
    const auto source = sheet(0, 10);
    const auto near = sheet(3, 5);
    const auto far = sheet(7, 10);
    const auto box = StoreShape(BRepPrimAPI_MakeBox(gp_Pnt(0,0,3),gp_Pnt(5,10,4)).Solid());
    const auto nominal = BuildSurfaceExtrude(source,{0,0,1},0,10,Tolerance());
    Require(nominal.HasValue(),nominal.FirstSummaryJa());
    const auto check = [&](const std::vector<ContactStopTarget>& targets, double expected, double rightEnd) {
        const auto clipped = StopExtrusionAtContacts(nominal.Value(),{0,0,1},10,targets,Tolerance());
        Require(clipped.HasValue(),clipped.HasValue() ? "" : clipped.FirstSummaryJa()+" "+clipped.Diagnostics().front().detailsJa);
        const auto part = clipped.Value().parts.front();
        RequireNear(part.volumeMm3,expected,1e-5,"Only the shadow of a bounded contact is removed");
        RequireNear(DistanceToShapeSurface(part.handle,{2,5,3}).Value(),0,1e-6,"Near cap conforms to the stop");
        RequireNear(DistanceToShapeSurface(part.handle,{8,5,rightEnd}).Value(),0,1e-6,"Uncovered region reaches its own limit");
        ReleaseShape(part.handle);
    };
    check({{far,{}},{near,0}},500,7);
    check({{near,0},{far,{}}},500,7);
    check({{box,{}},{source,{}}},650,10);
    RequireNear(nominal.Value().totalVolumeMm3,1000,1e-6,"Nominal geometry is retained");
    const auto thick = ThickenUntilContact(source,10,kachakacha::v2::fabrication::ThicknessPlacement::Outside,
        {{near,{}},{far,{}}},Tolerance(),false);
    Require(thick.HasValue(),thick.FirstSummaryJa());
    RequireNear(thick.Value().volumeMm3,500,1e-5,"Planar thickness follows the same bounded contact");
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_extrude, ContactStopCanTrimCurvedThicknessWithSeparatingFace)
{
    using namespace kachakacha::v2::kernel;
    using kachakacha::v2::fabrication::ThicknessPlacement;
    const auto cylinder = [](double radius, double first, double last, double bottom, double top) {
        return StoreShape(BRepBuilderAPI_MakeFace(gp_Cylinder(gp_Ax3(gp_Pnt(),gp_Dir(0,0,1)),radius),
            first,last,bottom,top).Face());
    };
    const auto source = cylinder(5,0,.6,0,10);
    const auto obstacle = cylinder(6,-.1,.7,-1,11);
    const auto trimmed = ThickenUntilContact(source,2,ThicknessPlacement::Outside,{{obstacle,{}}},Tolerance(),false);
    Require(trimmed.HasValue(),trimmed.HasValue() ? "" : "full: "+trimmed.FirstSummaryJa()+" "+trimmed.Diagnostics().front().detailsJa);
    RequireNear(trimmed.Value().volumeMm3,33,1e-5,"Curved normal thickness ends on the actual cylinder");
    const auto partial = cylinder(6,-.1,.3,-1,11);
    const auto stepped = ThickenUntilContact(source,2,ThicknessPlacement::Outside,{{partial,{}}},Tolerance(),false);
    Require(stepped.HasValue(),stepped.HasValue() ? "" : "partial: "+stepped.FirstSummaryJa()+" "+stepped.Diagnostics().front().detailsJa);
    RequireNear(stepped.Value().volumeMm3,52.5,1e-5,"Only the angular range covered by the cylinder stops");
    const auto seamSource = cylinder(5,5.8,6.5,0,10);
    const auto seamStop = cylinder(6,6.0,6.34,-1,11);
    const auto seam = ThickenUntilContact(seamSource,2,ThicknessPlacement::Outside,{{seamStop,{}}},Tolerance(),false);
    Require(seam.HasValue(),seam.HasValue() ? "" : seam.FirstSummaryJa()+" "+seam.Diagnostics().front().detailsJa);
    RequireNear(seam.Value().volumeMm3,61.9,1e-5,"The partial stop follows the periodic face across its seam");
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_extrude, ContactStopClipsTheStartsAlreadyInsideAWholeSolid)
{
    using namespace kachakacha::v2::kernel;
    using kachakacha::v2::fabrication::ThicknessPlacement;
    const auto source = StoreShape(BRepBuilderAPI_MakeFace(
        gp_Pln(gp_Pnt(),gp_Dir(0,0,1)),0,10,0,10).Face());
    const auto obstacle = StoreShape(BRepPrimAPI_MakeBox(
        gp_Pnt(-1,-1,-.5),gp_Pnt(4,11,.4)).Solid());
    const auto stopped = ThickenUntilContact(source,1,ThicknessPlacement::Outside,
        {{obstacle,{}}},Tolerance(),false);
    Require(stopped.HasValue(),stopped.FirstSummaryJa());
    RequireNear(stopped.Value().volumeMm3,60,1e-7,
        "Rays that start in a solid leave no material either inside or behind it");
    RequireNear(DistanceToShapeSurface(stopped.Value().handle,{7,5,1}).Value(),0,1e-7,
        "Uncovered rays keep the specified thickness");
    RequireNear(DistanceToShapeSurface(stopped.Value().handle,{2,5,.75}).Value(),2,1e-7,
        "No rear cap is left in the occupied footprint");
    const auto full = StoreShape(BRepPrimAPI_MakeBox(
        gp_Pnt(-1,-1,-.5),gp_Pnt(11,11,1.5)).Solid());
    Require(!ThickenUntilContact(source,1,ThicknessPlacement::Outside,{{full,{}}},Tolerance(),false).HasValue(),
        "A completely occupied sweep gives a refusal");
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_extrude, CurvedThicknessDistinguishesAStartingJoinFromAnInteriorStop)
{
    using namespace kachakacha::v2::kernel;
    using kachakacha::v2::fabrication::ThicknessPlacement;
    NCollection_Array2<gp_Pnt> poles(1,3,1,3);
    for (int u = 0; u < 3; ++u) for (int v = 0; v < 3; ++v)
        poles.SetValue(u+1,v+1,gp_Pnt(5*u,5*v,.02*((u==2)+(v==2))));
    const Handle(Geom_BezierSurface) surface = new Geom_BezierSurface(poles);
    const auto source = StoreShape(BRepBuilderAPI_MakeFace(surface,0,1,0,1,1e-7).Face());
    const auto joined = StoreShape(BRepBuilderAPI_MakeFace(surface,.1,.9,.1,.9,1e-7).Face());
    const auto stop = StoreShape(BRepBuilderAPI_MakeFace(
        gp_Pln(gp_Pnt(0,0,.20),gp_Dir(0,0,1)),-1,11,-1,11).Face());
    const auto nominal = ThickenSurface(source,.30,ThicknessPlacement::Outside,Tolerance());
    Require(nominal.HasValue(),nominal.FirstSummaryJa());
    const auto unchanged = ThickenUntilContact(source,.30,ThicknessPlacement::Outside,
        {{joined,{}}},Tolerance(),false);
    Require(unchanged.HasValue(),unchanged.FirstSummaryJa());
    RequireNear(unchanged.Value().volumeMm3,nominal.Value().volumeMm3,1e-7,
        "An exactly coincident, trimmed joining guide does not shorten curved thickness");
    const auto clipped = ThickenUntilContact(source,.30,ThicknessPlacement::Outside,
        {{joined,{}},{stop,{}}},Tolerance(),false);
    Require(clipped.HasValue(),clipped.FirstSummaryJa());
    RequireNear(DistanceToShapeSurface(clipped.Value().handle,{5,5,.20}).Value(),0,1e-7,
        "The terminating cap lies on the real stop");
    RequireNear(DistanceToShapeSurface(clipped.Value().handle,{5,5,.01}).Value(),0,1e-7,
        "The original curved surface is retained");
    Require(clipped.Value().volumeMm3 < unchanged.Value().volumeMm3, "Interior stop removes rear material");
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_extrude, ContactStopFollowsFiniteCompoundCurvedBSpline)
{
    using namespace kachakacha::v2::kernel;
    const auto source = StoreShape(BRepBuilderAPI_MakeFace(
        gp_Pln(gp_Pnt(),gp_Dir(0,0,1)),0,10,0,10).Face());
    const auto nominal = BuildSurfaceExtrude(source,{0,0,1},0,10,Tolerance());
    Require(nominal.HasValue(), nominal.FirstSummaryJa());

    // Linear plan coordinates and a non-separable cubic height give an
    // asymmetric surface with a curvature sign change and a mixed derivative.
    const double heights[4][4] = {
        {3.0,4.0,2.0,4.0}, {5.8,5.0,3.0,2.0}, {1.3,3.4,5.6,3.6}, {5.0,3.2,3.1,6.0}};
    NCollection_Array2<gp_Pnt> poles(1,4,1,4);
    for (int u=0; u<4; ++u) for (int v=0; v<4; ++v)
        poles.SetValue(u+1,v+1,gp_Pnt(1+5*u/3.,10*v/3.,heights[u][v]));
    const Handle(Geom_BezierSurface) bezier = new Geom_BezierSurface(poles);
    const auto spline = GeomConvert::SurfaceToBSplineSurface(bezier);
    const double u0=.07, u1=.93, v0=.04, v1=.96;
    const auto stop = StoreShape(BRepBuilderAPI_MakeFace(spline,u0,u1,v0,v1,1e-7).Face());
    const auto clipped = StopExtrusionAtContacts(nominal.Value(),{0,0,1},10,{{stop,{}}},Tolerance());
    Require(clipped.HasValue(),clipped.HasValue() ? "" : clipped.FirstSummaryJa()+" "+clipped.Diagnostics().front().detailsJa);
    Require(clipped.Value().parts.size() == 1, "A partial finite barrier leaves one connected part");
    double average = 0;
    for (double i : {-1.,1.}) for (double j : {-1.,1.}) {
        const double u = .5*(u0+u1+i*(u1-u0)/std::sqrt(3.));
        const double v = .5*(v0+v1+j*(v1-v0)/std::sqrt(3.));
        average += spline->Value(u,v).Z()/4.; // exact Gauss integral for a bicubic
    }
    const auto& part = clipped.Value().parts.front();
    const double area = 50*(u1-u0)*(v1-v0);
    // A linear model tolerance across the cut and its swept sides is a
    // volume error, so use the swept surface area to bound the comparison.
    const double volumeTolerance = (area + 2*(5*(u1-u0)+10*(v1-v0))*10)*Tolerance().modelLinearMm;
    RequireNear(part.volumeMm3,1000-area*(10-average),volumeTolerance,
        "Integrated volume respects the finite spline trim");
    for (double u : {.15,.37,.58,.81}) for (double v : {.2,.45,.68,.84}) {
        const auto point = spline->Value(u,v);
        RequireNear(DistanceToShapeSurface(part.handle,{point.X(),point.Y(),point.Z()}).Value(),0,1e-6,
            "The cap lies on the curved stop");
    }
    RequireNear(DistanceToShapeSurface(part.handle,{8,5,10}).Value(),0,1e-6,
        "Uncovered material reaches the nominal end");
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_extrude, ContactStopDoesNotExtendOverAHoleAndSupportsReversedTravel)
{
    using namespace kachakacha::v2::kernel;
    BRepBuilderAPI_MakeFace start(gp_Pln(gp_Pnt(0,0,0),gp_Dir(0,0,1)),0,10,0,10);
    BRepBuilderAPI_MakeFace stop(gp_Pln(gp_Pnt(0,0,-3),gp_Dir(0,0,1)),0,10,0,10);
    BRepBuilderAPI_MakePolygon hole;
    hole.Add(gp_Pnt(4,4,-3)); hole.Add(gp_Pnt(4,6,-3));
    hole.Add(gp_Pnt(6,6,-3)); hole.Add(gp_Pnt(6,4,-3)); hole.Close();
    stop.Add(hole.Wire());
    BRepBuilderAPI_MakePolygon small;
    small.Add(gp_Pnt(6.15,4.75,-3)); small.Add(gp_Pnt(6.15,5.25,-3));
    small.Add(gp_Pnt(6.65,5.25,-3)); small.Add(gp_Pnt(6.65,4.75,-3)); small.Close();
    stop.Add(small.Wire());
    const auto source = StoreShape(start.Face());
    const auto target = StoreShape(stop.Face());
    const auto nominal = BuildSurfaceExtrude(source,{0,0,1},0,-10,Tolerance());
    Require(nominal.HasValue(),nominal.FirstSummaryJa());
    const auto clipped = StopExtrusionAtContacts(nominal.Value(),{0,0,1},-10,{{target,{}}},Tolerance());
    Require(clipped.HasValue(),clipped.HasValue() ? "" : clipped.FirstSummaryJa()+" "+clipped.Diagnostics().front().detailsJa);
    RequireNear(clipped.Value().totalVolumeMm3,329.75,1e-5,"Reversed extrusion goes through both holes");
    const auto centered = ThickenUntilContact(source,10,kachakacha::v2::fabrication::ThicknessPlacement::Centered,
        {{target,{}}},Tolerance(),false);
    Require(centered.HasValue(),centered.FirstSummaryJa());
    RequireNear(centered.Value().volumeMm3,808.5,1e-5,"Thickness stops on the affected side of a centered part");
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_extrude, ContactStopPlaneCrossingTheStartKeepsMaterialBehindItsTrim)
{
    using namespace kachakacha::v2::kernel;
    const auto source = StoreShape(BRepBuilderAPI_MakeFace(
        gp_Pln(gp_Pnt(),gp_Dir(0,0,1)),0,10,0,10).Face());
    const auto nominal = BuildSurfaceExtrude(source,{0,0,1},0,10,Tolerance());
    Require(nominal.HasValue(),nominal.FirstSummaryJa());

    BRepBuilderAPI_MakePolygon wire;
    for (const auto& point : {gp_Pnt(0,0,3), gp_Pnt(10,0,-2), gp_Pnt(10,4,-2), gp_Pnt(0,4,3)})
        wire.Add(point);
    wire.Close();
    const auto stop = StoreShape(BRepBuilderAPI_MakeFace(wire.Wire()).Face());
    const auto clipped = StopExtrusionAtContacts(nominal.Value(),{0,0,1},10,{{stop,{}}},Tolerance());
    Require(clipped.HasValue(),clipped.HasValue() ? "" : clipped.FirstSummaryJa()+" "+clipped.Diagnostics().front().detailsJa);
    const auto& part = clipped.Value().parts.front();
    RequireNear(part.volumeMm3,796,1e-5,"Only the plane area reached after the start stops the sweep");
    RequireNear(DistanceToShapeSurface(part.handle,{2,2,2}).Value(),0,1e-6,"Slanted cap meets the trim");
    RequireNear(DistanceToShapeSurface(part.handle,{9,2,10}).Value(),0,1e-6,
        "Material which starts past the stop extends to the nominal end");
    RequireNear(DistanceToShapeSurface(part.handle,{2,7,10}).Value(),0,1e-6,
        "Material alongside the trimmed footprint extends to the nominal end");
    ClearShapeCache();
}

void RequireContactSpan(KernelShapeHandle handle, double x, double y, double low, double high)
{
    TopoDS_Shape shape;
    Require(kachakacha::v2::kernel::LookupShape(handle,shape), "The stopped result has native geometry");
    IntCurvesFace_ShapeIntersector rays;
    rays.Load(shape,1e-8);
    rays.Perform(gp_Lin(gp_Pnt(x,y,0),gp_Dir(0,0,1)),std::min(-1.,low-1),std::max(11.,high+1));
    Require(rays.IsDone() && rays.NbPnt()==2, "No separate material remains beyond the first hit");
    RequireNear(rays.WParameter(1),low,1e-6,"lower material endpoint");
    RequireNear(rays.WParameter(2),high,1e-6,"upper material endpoint");
}

KACHA_V2_TEST(kernel_extrude, ContactStopOnOffsetRoofKeepsTheFirstInnerSurface)
{
    using namespace kachakacha::v2::kernel;
    using kachakacha::v2::fabrication::ThicknessPlacement;
    // A shallow slice near the edge of a thickened arch clips an offset cap.
    NCollection_Array2<gp_Pnt> poles(1,4,1,2);
    for(int u=1;u<=4;++u)for(int v=1;v<=2;++v)
        poles.SetValue(u,v,gp_Pnt(u<=2?-20.:20.,v==1?18.5:225.,u==1||u==4?28.5:40.5));
    const Handle(Geom_BezierSurface) arch = new Geom_BezierSurface(poles);
    const auto spline = GeomConvert::SurfaceToBSplineSurface(arch);
    const auto guide = StoreShape(BRepBuilderAPI_MakeFace(spline,0,1,0,1,1e-7).Face());
    const auto roof = ThickenSurface(guide,.30,ThicknessPlacement::Inside,Tolerance());
    Require(roof.HasValue(),roof.FirstSummaryJa());
    TopoDS_Shape obstacle;
    Require(LookupShape(roof.Value().handle,obstacle),"offset roof solid");
    const auto source = StoreShape(BRepBuilderAPI_MakeFace(gp_Pln(gp_Pnt(0,0,28.5),gp_Dir(0,0,1)),
        -19.7,19.7,223.7,224.).Face());
    const auto nominal = BuildSurfaceExtrude(source,{0,0,1},0,10.,Tolerance());
    Require(nominal.HasValue(),nominal.FirstSummaryJa());

    NCollection_IndexedMap<TopoDS_Shape,TopTools_ShapeMapHasher> faces;
    TopExp::MapShapes(obstacle,TopAbs_FACE,faces);
    std::optional<std::size_t> inner;
    for(int i=1;i<=faces.Extent();++i)
        if(BRepAdaptor_Surface(TopoDS::Face(faces(i))).GetType()==GeomAbs_OffsetSurface)
            inner=static_cast<std::size_t>(i-1);
    Require(inner.has_value(),"native offset inner face");
    IntCurvesFace_ShapeIntersector roofRays;
    roofRays.Load(obstacle,1e-8);
    for(const auto index:{std::optional<std::size_t>{},inner}) {
        const auto part=StopExtrusionAtContacts(nominal.Value(),{0,0,1},10.,{{roof.Value().handle,index}},Tolerance());
        Require(part.HasValue(),part.FirstSummaryJa());
        Require(part.Value().parts.size()==1,"one closed component from the stock");
        const auto handle=part.Value().parts.front().handle;
        const auto closed=CheckSolidForExport(handle,Tolerance().modelLinearMm);
        Require(closed.HasValue()&&closed.Value().Ok(),"the stopped cap makes a closed solid");
        for(double x:{-19.69,-18.,-10.,0.,10.,18.,19.69})for(double y:{223.71,223.85,223.99}) {
            roofRays.Perform(gp_Lin(gp_Pnt(x,y,0),gp_Dir(0,0,1)),28.50001,38.5);
            Require(roofRays.IsDone()&&roofRays.NbPnt()>0,"the ray intersects the actual roof");
            RequireContactSpan(handle,x,y,28.5,roofRays.WParameter(1));
        }
    }
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_extrude, ContactStopCylinderUsesFirstHitAcrossSeamAndHole)
{
    using namespace kachakacha::v2::kernel;
    const gp_Cylinder cylinder(gp_Ax3(gp_Pnt(5,0,5),gp_Dir(0,1,0),gp_Dir(1,0,0)),2);
    const Handle(Geom_CylindricalSurface) surface = new Geom_CylindricalSurface(cylinder);
    const auto trimmedHole = BRepBuilderAPI_MakeFace(surface,1.2,1.9,4,6,1e-7).Face();
    for (double travel : {10.,-10.}) {
        const bool positive=travel>0;
        const auto source=StoreShape(BRepBuilderAPI_MakeFace(
            gp_Pln(gp_Pnt(0,0,positive?0:10),gp_Dir(0,0,1)),0,10,0,10).Face());
        const auto stock=BuildSurfaceExtrude(source,{0,0,1},0,travel,Tolerance());
        Require(stock.HasValue(),stock.FirstSummaryJa());
        for (double seam : {0.,.7}) {
            BRepBuilderAPI_MakeFace obstacle(surface,seam,seam+2*kPi,0,10,1e-7);
            if (seam!=0) obstacle.Add(TopoDS::Wire(BRepTools::OuterWire(trimmedHole).Reversed()));
            auto face=obstacle.Face();
            if (seam!=0) face.Reverse();
            Require(BRepCheck_Analyzer(face).IsValid(),"the periodic stop has a valid trimmed face");
            IntCurvesFace_ShapeIntersector targetRays;
            targetRays.Load(face,1e-8);
            targetRays.Perform(gp_Lin(gp_Pnt(5,2,0),gp_Dir(0,0,1)),0,10);
            Require(targetRays.NbPnt()==2,"both untrimmed intersections are present on the input face");
            targetRays.Perform(gp_Lin(gp_Pnt(5,5,0),gp_Dir(0,0,1)),0,10);
            Require(targetRays.NbPnt()==(seam!=0?1:2),"the input hole removes only the front intersection");
            const auto stop=StoreShape(face);
            const auto clipped=StopExtrusionAtContacts(stock.Value(),{0,0,1},travel,{{stop,0}},Tolerance());
            Require(clipped.HasValue(),clipped.HasValue()?"":clipped.FirstSummaryJa()+" "+clipped.Diagnostics().front().detailsJa);
            const auto part=clipped.Value().parts.front();
            RequireContactSpan(part.handle,5,2,positive?0:7,positive?3:10);
            RequireContactSpan(part.handle,5,5,positive?0:7,positive?(seam!=0?7:3):10);
            RequireContactSpan(part.handle,1,5,0,10);
            if (seam==0)
                RequireNear(part.volumeMm3,1000-10*(20+2*kPi),1e-6,"whole cylinder shadow includes only first contact");
        }
        const auto tangent=StoreShape(BRepBuilderAPI_MakeFace(
            gp_Cylinder(gp_Ax3(gp_Pnt(5,5,0),gp_Dir(0,0,1)),2),0,2*kPi,2,8).Face());
        const auto pastLimit=StoreShape(BRepBuilderAPI_MakeFace(
            gp_Cylinder(gp_Ax3(gp_Pnt(5,0,positive?20:-10),gp_Dir(0,1,0)),2),0,2*kPi,0,10).Face());
        const auto unchanged=StopExtrusionAtContacts(stock.Value(),{0,0,1},travel,{{tangent,{}},{pastLimit,{}}},Tolerance());
        Require(unchanged.HasValue(),unchanged.FirstSummaryJa());
        RequireNear(unchanged.Value().totalVolumeMm3,1000,1e-6,"tangency along travel and contacts beyond the limit leave the stock");
    }
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_extrude, ContactStopOnOneFoldedProjectionLeavesNoRearMaterialAfterThreeHits)
{
    using namespace kachakacha::v2::kernel;
    NCollection_Array1<gp_Pnt> poles(1,4);
    poles.SetValue(1,gp_Pnt(.68,0,2));
    poles.SetValue(2,gp_Pnt(12.56,0,4));
    poles.SetValue(3,gp_Pnt(-2.56,0,6));
    poles.SetValue(4,gp_Pnt(9.32,0,8));
    const Handle(Geom_BezierCurve) curve = new Geom_BezierCurve(poles);
    const Handle(Geom_SurfaceOfLinearExtrusion) sheet = new Geom_SurfaceOfLinearExtrusion(curve,gp_Dir(0,1,0));
    const auto target=StoreShape(BRepBuilderAPI_MakeFace(sheet,0,1,0,10,1e-7).Face());
    const double turn=(3-std::sqrt(1.08))/6;
    const auto integral=[](double u) {return 54*u*(1.32+u*(-1.02+u*(-4+u*4.5)));};
    const double expected=10*(13.6+integral(turn)+integral(1)-integral(1.5-2*turn));
    for (double travel : {10.,-10.}) {
        const bool positive=travel>0;
        const auto source=StoreShape(BRepBuilderAPI_MakeFace(
            gp_Pln(gp_Pnt(0,0,positive?0:10),gp_Dir(0,0,1)),0,10,0,10).Face());
        const auto stock=BuildSurfaceExtrude(source,{0,0,1},0,travel,Tolerance());
        Require(stock.HasValue(),stock.FirstSummaryJa());
        const auto clipped=StopExtrusionAtContacts(stock.Value(),{0,0,1},travel,{{target,{}}},Tolerance());
        Require(clipped.HasValue(),clipped.HasValue()?"":clipped.FirstSummaryJa()+" "+clipped.Diagnostics().front().detailsJa);
        RequireNear(clipped.Value().totalVolumeMm3,expected,1e-5,"swept volume ends at the nearest of the three roots");
        RequireContactSpan(clipped.Value().parts.front().handle,5,5,positive?0:6.8,positive?3.2:10);
        RequireContactSpan(clipped.Value().parts.front().handle,.25,5,0,10);
        using kachakacha::v2::fabrication::ThicknessPlacement;
        const auto thick=ThickenUntilContact(source,10,positive?ThicknessPlacement::Outside:ThicknessPlacement::Inside,
            {{target,{}}},Tolerance(),false);
        Require(thick.HasValue(),thick.FirstSummaryJa());
        RequireContactSpan(thick.Value().handle,5,5,positive?0:6.8,positive?3.2:10);
    }
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_extrude, ContactStopWithNonconvexPartAndTwoTargetsIsOrderIndependent)
{
    using namespace kachakacha::v2::kernel;
    BRepBuilderAPI_MakePolygon outline;
    for (const auto& p : {gp_Pnt(1,2,3),gp_Pnt(8,2,3),gp_Pnt(8,2,4),gp_Pnt(2,2,4),
         gp_Pnt(2,2,7),gp_Pnt(8,2,7),gp_Pnt(8,2,8),gp_Pnt(1,2,8)}) outline.Add(p);
    outline.Close();
    const auto obstacle=StoreShape(BRepPrimAPI_MakePrism(
        BRepBuilderAPI_MakeFace(outline.Wire()).Face(),gp_Vec(0,6,0)).Shape());
    for (double travel : {10.,-10.}) {
        const bool positive=travel>0;
        const auto source=StoreShape(BRepBuilderAPI_MakeFace(
            gp_Pln(gp_Pnt(0,0,positive?0:10),gp_Dir(0,0,1)),0,10,0,10).Face());
        const auto stock=BuildSurfaceExtrude(source,{0,0,1},0,travel,Tolerance());
        Require(stock.HasValue(),stock.FirstSummaryJa());
        const auto plane=StoreShape(BRepBuilderAPI_MakeFace(
            gp_Pln(gp_Pnt(0,0,positive?2:9),gp_Dir(0,0,1)),3,4,2,8).Face());
        std::vector<ContactStopTarget> stops{{obstacle,{}},{plane,{}}};
        for (int i=0; i<2; ++i) {
            const auto stopped=StopExtrusionAtContacts(stock.Value(),{0,0,1},travel,stops,Tolerance());
            Require(stopped.HasValue(),stopped.HasValue()?"":stopped.FirstSummaryJa()+" "+stopped.Diagnostics().front().detailsJa);
            const auto handle=stopped.Value().parts.front().handle;
            RequireContactSpan(handle,5,5,positive?0:8,positive?3:10);
            RequireContactSpan(handle,3.5,5,positive?0:9,positive?2:10);
            RequireContactSpan(handle,.5,5,0,10);
            std::reverse(stops.begin(),stops.end());
        }
    }
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_extrude, ContactStopPreservesTwoCompoundCurvedCaps)
{
    using namespace kachakacha::v2::kernel;
    const double heights[4][4]={{.3,.8,.5,1.2},{1.2,2.1,1.1,.7},{.9,1.3,2.4,1.6},{1.7,1.3,1.1,1.9}};
    const auto patch=[&](double dz) {
        NCollection_Array2<gp_Pnt> controls(1,4,1,4);
        for(int u=0;u<4;++u) for(int v=0;v<4;++v)
            controls.SetValue(u+1,v+1,gp_Pnt(10*u/3.,10*v/3.,heights[u][v]+dz));
        return Handle(Geom_BezierSurface)(new Geom_BezierSurface(controls));
    };
    const auto stockSurface=patch(0);
    const auto source=StoreShape(BRepBuilderAPI_MakeFace(stockSurface,0,1,0,1,1e-7).Face());
    const auto target=StoreShape(BRepBuilderAPI_MakeFace(patch(3),.1,.9,.1,.9,1e-7).Face());
    const auto stock=BuildSurfaceExtrude(source,{0,0,1},0,10,Tolerance());
    Require(stock.HasValue(),stock.FirstSummaryJa());
    const auto clipped=StopExtrusionAtContacts(stock.Value(),{0,0,1},10,{{target,{}}},Tolerance());
    Require(clipped.HasValue(),clipped.HasValue()?"":clipped.FirstSummaryJa()+" "+clipped.Diagnostics().front().detailsJa);
    RequireNear(clipped.Value().totalVolumeMm3,552,1e-4,"only the 8 by 8 mm footprint stops 3 mm from the original surface");
    const auto part=clipped.Value().parts.front().handle;
    for (double x : {.5,2.5,5.,7.5,9.5}) for (double y : {.5,4.5,7.5,9.5}) {
        const double start=stockSurface->Value(x/10,y/10).Z();
        RequireContactSpan(part,x,y,start,start+(x>1&&x<9&&y>1&&y<9?3:10));
    }
    ClearShapeCache();
}

#endif // KACHACAD_V2_WITH_OCCT

KACHA_V2_TEST_MAIN("kernel_extrude_tests")
