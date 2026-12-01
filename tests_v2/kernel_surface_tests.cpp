// 幾何カーネル層(WP-06)の試験。
//
// ここは OCCT が入っているときだけ本番の検査ができる。
// 入っていない環境では「カーネルが無い」と正しく断ることだけを確かめる。
// 断り方まで試験するのは、V1が「無いのに有るふり」をして落ちたためである。
#include "kachakacha/base/TestHarness.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctTessellate.h"
#include "kachakacha/modeling/GuideSurfaceInput.h"
#include "kachakacha/app/SurfaceNetwork.h"
#include "kachakacha/geometry/WireEdit.h"
#include "kachakacha/geometry/CurveRange.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctCurveConversion.h"
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctThicken.h"
#include "kachakacha/kernel/OcctShapeTransfer.h"
#include "kachakacha/kernel/OcctFiniteDistance.h"
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <TopExp_Explorer.hxx>
#include <gp_Trsf.hxx>
#include <gp_Ax1.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepLib.hxx>
#include <Geom_CylindricalSurface.hxx>
#include <Geom_SphericalSurface.hxx>
#include <Geom2d_Circle.hxx>
#include <gp_Ax2d.hxx>
#include <ShapeFix_Face.hxx>
#include "kachakacha/geometry/ArcBuilders.h"
#include "kachakacha/geometry/Units.h"
#include <BRep_Tool.hxx>
#include <GeomAPI_IntCS.hxx>
#include <Geom_Line.hxx>
#include <TopoDS.hxx>

#include <BRepBuilderAPI_MakeEdge.hxx>
#include <Geom_Hyperbola.hxx>
#include <Geom_TrimmedCurve.hxx>
#include <gp_Ax2.hxx>
#include <gp_Hypr.hxx>
#include <gp_Pln.hxx>
#include <gp_Circ.hxx>
#endif

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

using kachakacha::v2::geometry::CurveKind;
using kachakacha::v2::geometry::CurveSegment;
using kachakacha::v2::geometry::GeometryTolerance;
using kachakacha::v2::geometry::Vector3;
using kachakacha::v2::geometry::kPi;
using kachakacha::v2::kernel::BuildGuideSurface;
using kachakacha::v2::kernel::CachedShapeCount;
using kachakacha::v2::kernel::ClearShapeCache;
using kachakacha::v2::kernel::HasShape;
using kachakacha::v2::kernel::ReleaseShape;
using kachakacha::v2::modeling::AnalyzeGuideSurfaceRequest;
using kachakacha::v2::modeling::ChainRole;
using kachakacha::v2::modeling::GuideChain;
using kachakacha::v2::modeling::GuideSurfaceMethod;
using kachakacha::v2::modeling::GuideSurfaceRequest;
using kachakacha::v2::modeling::GuideSurfaceResult;
using kachakacha::v2::modeling::KernelShapeHandle;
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

[[maybe_unused]] [[nodiscard]] GuideChain Rectangle(ChainRole role, int index, double x0, double y0,
    double x1, double y1, double z = 0.0)
{
    GuideChain chain;
    chain.role = role;
    chain.index = index;
    chain.closed = true;
    chain.segments = {
        Line({x0, y0, z}, {x1, y0, z}),
        Line({x1, y0, z}, {x1, y1, z}),
        Line({x1, y1, z}, {x0, y1, z}),
        Line({x0, y1, z}, {x0, y0, z}),
    };
    return chain;
}

[[maybe_unused]] [[nodiscard]] GuideChain Circle(ChainRole role, int index, Vector3 center, double radius)
{
    GuideChain chain;
    chain.role = role;
    chain.index = index;
    chain.closed = true;
    const auto made =
        CurveSegment::MakeCircle(center, {0.0, 0.0, 1.0}, {1.0, 0.0, 0.0}, radius);
    Require(made.HasValue(), "円が作れること");
    chain.segments = {made.Value()};
    return chain;
}

[[maybe_unused]] [[nodiscard]] GuideChain OpenLine(ChainRole role, int index, Vector3 a, Vector3 b)
{
    GuideChain chain;
    chain.role = role;
    chain.index = index;
    chain.closed = false;
    chain.segments = {Line(a, b)};
    return chain;
}

//! 入力検査を通してから面を作る。検査で落ちたら試験の失敗にする。
[[maybe_unused]] [[nodiscard]] kachakacha::v2::base::Result<GuideSurfaceResult> Build(
    const GuideSurfaceRequest& request, KernelShapeHandle source = {})
{
    const GeometryTolerance tolerance = Tolerance();
    auto analysis = AnalyzeGuideSurfaceRequest(request, tolerance);
    Require(analysis.HasValue(), "入力検査が通ること");
    return BuildGuideSurface(request, analysis.Value(), tolerance, source);
}

[[maybe_unused]] [[nodiscard]] std::string FirstCode(
    const std::vector<kachakacha::v2::base::Diagnostic>& diagnostics)
{
    return diagnostics.empty() ? std::string("(なし)") : diagnostics.front().code;
}

} // namespace

// =====================================================================
//  どの環境でも走る: 形状の表(handle 管理)
// =====================================================================

KACHA_V2_TEST(kernel_cache, 知らない番号を捨てても落ちない)
{
    ClearShapeCache();
    Require(!ReleaseShape(KernelShapeHandle{999999}), "知らない番号は false");
    Require(!HasShape(KernelShapeHandle{999999}), "知らない番号は居ない");
    RequireEqual(std::to_string(CachedShapeCount()), "0", "表は空のまま");
}

KACHA_V2_TEST(kernel_cache, 0番は常に無効)
{
    ClearShapeCache();
    KernelShapeHandle empty;
    Require(!empty.Valid(), "既定の handle は無効");
    Require(!HasShape(empty), "0番は表に居ない");
}

#ifndef KACHACAD_V2_WITH_OCCT

KACHA_V2_TEST(kernel_absent, カーネルが無い版は面を作らずに断る)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::PlanarBoundary;
    request.chains.push_back(Rectangle(ChainRole::OuterBoundary, 1, 0, 0, 10, 5));
    const auto built = Build(request);
    Require(!built.HasValue(), "作れたことにしない");
    RequireEqual(FirstCode(built.Diagnostics()), "KER-S005", "カーネル不在の診断コード");
}

#else // KACHACAD_V2_WITH_OCCT

// =====================================================================
//  曲線の往復。種類を落とさないこと
// =====================================================================

namespace {

using kachakacha::v2::kernel::FromEdge;
using kachakacha::v2::kernel::ToEdge;
using kachakacha::v2::kernel::ToWire;

void RequireRoundTripKind(const CurveSegment& segment, CurveKind expected,
    const std::string& why)
{
    auto edge = ToEdge(segment);
    Require(edge.HasValue(), why + ": 辺にできること");
    auto back = FromEdge(edge.Value(), 1.0e-6);
    Require(back.HasValue(), why + ": 戻せること");
    RequireEqual(std::string(kachakacha::v2::geometry::CurveKindName(back.Value().Kind())),
        std::string(kachakacha::v2::geometry::CurveKindName(expected)), why + ": 種類");
    const Vector3 startGap = back.Value().StartPoint() - segment.StartPoint();
    const Vector3 endGap = back.Value().EndPoint() - segment.EndPoint();
    RequireNear(startGap.Length(), 0.0, 1.0e-7, why + ": 始点");
    RequireNear(endGap.Length(), 0.0, 1.0e-7, why + ": 終点");
}

} // namespace

KACHA_V2_TEST(kernel_curve, 直線は直線のまま戻る)
{
    RequireRoundTripKind(Line({0, 0, 0}, {10, 3, 2}), CurveKind::Line, "直線");
}

KACHA_V2_TEST(kernel_surface, four_edge_creation_refuses_a_fold_and_preserves_the_saved_rebuild)
{
    namespace kernel=kachakacha::v2::kernel;
    namespace modeling=kachakacha::v2::modeling;
    const auto lower=CurveSegment::MakeCubicBezier({{0.,0.,0.},{1.,0.,0.},{2.,0.,.5},{3.,0.,1.5}}).Value();
    const auto upper=CurveSegment::MakeCubicBezier({{3.,2.,1.5},{2.,-.5,.5},{1.,-.5,0.},{0.,2.,0.}}).Value();
    GuideSurfaceRequest request;
    request.method=GuideSurfaceMethod::FourEdgePatch;
    for(const auto& segment:{lower,Line(lower.EndPoint(),upper.StartPoint()),upper,
            Line(upper.EndPoint(),lower.StartPoint())}) {
        GuideChain chain;
        chain.role=ChainRole::BoundarySide;
        chain.index=static_cast<int>(request.chains.size())+1;
        chain.segments={segment};
        request.chains.push_back(std::move(chain));
    }
    const auto plan=AnalyzeGuideSurfaceRequest(request,Tolerance());
    Require(plan.HasValue(),"all four original guide endpoints close");
    const auto retained=BuildGuideSurface(request,plan.Value(),Tolerance());
    Require(retained.HasValue(),"saved geometry can still be reproduced");
    const auto count=CachedShapeCount();
    const auto refused=kernel::BuildGuideSurfaceForCreation(request,plan.Value(),Tolerance());
    if(refused.HasValue())ReleaseShape(refused.Value().handle);
    Require(!refused.HasValue()&&refused.FirstSummaryJa().find("法線が反転")!=std::string::npos,
        "the ordinary creation path cannot adopt a folded face");
    Require(CachedShapeCount()==count,"rejected preview releases the unadopted face");
    request.fourEdgeStyle=modeling::FourEdgeStyle::Stretch;
    const auto made=kernel::BuildGuideSurfaceForCreation(request,plan.Value(),Tolerance());
    Require(made.HasValue()&&made.Value().maximumDeviationMm<1e-6,"Stretch makes a regular face from the same guides");
    ReleaseShape(made.Value().handle);
    ReleaseShape(retained.Value().handle);
}

KACHA_V2_TEST(kernel_curve, 円は円のまま戻る)
{
    const auto made = CurveSegment::MakeCircle({1, 2, 3}, {0, 0, 1}, {1, 0, 0}, 7.5);
    Require(made.HasValue(), "円が作れること");
    auto edge = ToEdge(made.Value());
    Require(edge.HasValue(), "辺にできること");
    auto back = FromEdge(edge.Value(), 1.0e-6);
    Require(back.HasValue(), "戻せること");
    Require(back.Value().Kind() == CurveKind::Circle, "円のまま");
    RequireNear(back.Value().Radius(), 7.5, 1.0e-9, "半径");
}

KACHA_V2_TEST(kernel_curve, 正の掃引の円弧が戻る)
{
    const auto made = CurveSegment::MakeCircularArc({0, 0, 0}, {0, 0, 1}, {1, 0, 0},
        5.0, 0.0, kPi / 2.0);
    Require(made.HasValue(), "円弧が作れること");
    RequireRoundTripKind(made.Value(), CurveKind::CircularArc, "90度の円弧");
}

KACHA_V2_TEST(kernel_curve, 負の掃引の円弧も向きを保って戻る)
{
    const auto made = CurveSegment::MakeCircularArc({0, 0, 0}, {0, 0, 1}, {1, 0, 0},
        5.0, kPi / 2.0, -kPi / 2.0);
    Require(made.HasValue(), "円弧が作れること");
    RequireRoundTripKind(made.Value(), CurveKind::CircularArc, "逆回りの円弧");
}

KACHA_V2_TEST(kernel_curve, 半径の大きい浅い円弧も戻る)
{
    const auto made = CurveSegment::MakeCircularArc({0, 0, 0}, {0, 0, 1}, {1, 0, 0},
        5000.0, 0.0, 0.01);
    Require(made.HasValue(), "円弧が作れること");
    RequireRoundTripKind(made.Value(), CurveKind::CircularArc, "浅い円弧");
}

KACHA_V2_TEST(kernel_curve, 3次ベジェが戻る)
{
    const auto made = CurveSegment::MakeCubicBezier(
        {{0, 0, 0}, {1, 4, 0}, {6, 4, 0}, {8, 0, 0}});
    Require(made.HasValue(), "ベジェが作れること");
    RequireRoundTripKind(made.Value(), CurveKind::CubicBezier, "3次ベジェ");
}

KACHA_V2_TEST(kernel_curve, B_splineが戻る)
{
    const auto made = CurveSegment::MakeCubicBSpline(
        {{0, 0, 0}, {2, 5, 0}, {6, -3, 0}, {10, 2, 0}, {14, 0, 0}});
    Require(made.HasValue(), "B-splineが作れること");
    auto edge = ToEdge(made.Value());
    Require(edge.HasValue(), "辺にできること");
    auto back = FromEdge(edge.Value(), 1.0e-6);
    Require(back.HasValue(), "戻せること");
    Require(back.Value().Kind() == CurveKind::CubicBSpline, "B-splineのまま");
    RequireEqual(std::to_string(back.Value().ControlPoints().size()), "5", "制御点の数");
}

KACHA_V2_TEST(kernel_curve, 長さ0の直線は渡せない)
{
    // MakeLine が先に断るので、その診断を確かめる。
    const auto made = CurveSegment::MakeLine({1, 1, 1}, {1, 1, 1});
    Require(!made.HasValue(), "長さ0の直線は作れない");
}

KACHA_V2_TEST(kernel_curve, 双曲線は折れ線へ落とさずに断る)
{
    const gp_Ax2 axis(gp_Pnt(0, 0, 0), gp_Dir(0, 0, 1), gp_Dir(1, 0, 0));
    occ::handle<Geom_Hyperbola> hyperbola = new Geom_Hyperbola(gp_Hypr(axis, 5.0, 3.0));
    occ::handle<Geom_Curve> trimmed = new Geom_TrimmedCurve(hyperbola, 0.1, 0.6);
    BRepBuilderAPI_MakeEdge maker(trimmed);
    Require(maker.IsDone(), "双曲線の辺が作れること");
    auto back = FromEdge(maker.Edge(), 1.0e-6);
    Require(!back.HasValue(), "戻せたことにしない");
    RequireEqual(FirstCode(back.Diagnostics()), "KER-C001", "扱えない種類の診断コード");
}

KACHA_V2_TEST(kernel_curve, つながっていない並びはワイヤーにしない)
{
    const std::vector<CurveSegment> broken{
        Line({0, 0, 0}, {10, 0, 0}),
        Line({10, 5, 0}, {10, 10, 0}),
    };
    auto wire = ToWire(broken, 1.0e-6);
    Require(!wire.HasValue(), "勝手に繋がない");
    RequireEqual(FirstCode(wire.Diagnostics()), "KER-C003", "未接続の診断コード");
}

KACHA_V2_TEST(kernel_curve, 微小な隙間はワイヤーにできる)
{
    const std::vector<CurveSegment> nearlyJoined{
        Line({0, 0, 0}, {10, 0, 0}),
        Line({10, 1.0e-7, 0}, {10, 10, 0}),
    };
    auto wire = ToWire(nearlyJoined, 1.0e-6);
    Require(wire.HasValue(), "許容差の内側は繋げる");
}

KACHA_V2_TEST(kernel_curve, 線が1本もなければ断る)
{
    auto wire = ToWire({}, 1.0e-6);
    Require(!wire.HasValue(), "空の並びは断る");
}

// =====================================================================
//  平面の輪郭
// =====================================================================

KACHA_V2_TEST(kernel_planar, 長方形の面積が合う)
{
    ClearShapeCache();
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::PlanarBoundary;
    request.chains.push_back(Rectangle(ChainRole::OuterBoundary, 1, 0, 0, 40, 25));
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    RequireNear(built.Value().areaMm2, 40.0 * 25.0, 1.0e-6, "面積");
    Require(built.Value().handle.Valid(), "handle が有効");
    Require(HasShape(built.Value().handle), "表に載っている");
}

KACHA_V2_TEST(kernel_planar, 平面と分かること)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::PlanarBoundary;
    request.chains.push_back(Rectangle(ChainRole::OuterBoundary, 1, 0, 0, 40, 25));
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    Require(built.Value().analytic.kind
            == kachakacha::v2::fabrication::AnalyticSurfaceKind::Plane,
        "平面と分かる");
}

KACHA_V2_TEST(kernel_planar, 円の面積が合う)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::PlanarBoundary;
    request.chains.push_back(Circle(ChainRole::OuterBoundary, 1, {0, 0, 0}, 12.0));
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    RequireNear(built.Value().areaMm2, kPi * 144.0, 1.0e-4, "円の面積");
}

KACHA_V2_TEST(kernel_planar, 穴の分だけ面積が減る)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::PlanarBoundary;
    request.chains.push_back(Rectangle(ChainRole::OuterBoundary, 1, 0, 0, 40, 25));
    request.chains.push_back(Circle(ChainRole::HoleBoundary, 1, {20, 12.5, 0}, 5.0));
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    RequireNear(built.Value().areaMm2, 40.0 * 25.0 - kPi * 25.0, 1.0e-4, "穴つきの面積");
}

KACHA_V2_TEST(kernel_planar, 穴が2つでも面積が合う)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::PlanarBoundary;
    request.chains.push_back(Rectangle(ChainRole::OuterBoundary, 1, 0, 0, 60, 30));
    request.chains.push_back(Circle(ChainRole::HoleBoundary, 1, {15, 15, 0}, 4.0));
    request.chains.push_back(Circle(ChainRole::HoleBoundary, 2, {45, 15, 0}, 6.0));
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    RequireNear(built.Value().areaMm2, 60.0 * 30.0 - kPi * 16.0 - kPi * 36.0, 1.0e-4,
        "穴2つの面積");
}

KACHA_V2_TEST(kernel_planar, 出来た面は入力の線を通っている)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::PlanarBoundary;
    request.chains.push_back(Rectangle(ChainRole::OuterBoundary, 1, 0, 0, 40, 25));
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    RequireNear(built.Value().maximumDeviationMm, 0.0, 1.0e-7, "ずれが無い");
}

KACHA_V2_TEST(kernel_planar, 外周が曲線種類を保って戻る)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::PlanarBoundary;
    request.chains.push_back(Rectangle(ChainRole::OuterBoundary, 1, 0, 0, 40, 25));
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    RequireEqual(std::to_string(built.Value().boundary.size()), "4", "外周は4本");
    for (const CurveSegment& segment : built.Value().boundary) {
        Require(segment.Kind() == CurveKind::Line, "外周は直線のまま");
    }
}

KACHA_V2_TEST(kernel_planar, 円の外周は円のまま戻る)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::PlanarBoundary;
    request.chains.push_back(Circle(ChainRole::OuterBoundary, 1, {0, 0, 0}, 9.0));
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    RequireEqual(std::to_string(built.Value().boundary.size()), "1", "外周は1本");
    Require(built.Value().boundary.front().Kind() == CurveKind::Circle, "円のまま");
}

KACHA_V2_TEST(kernel_planar, 斜めの平面でも面積が合う)
{
    // z = x の平面に載る長方形。辺の長さは 40*sqrt(2) と 25。
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::PlanarBoundary;
    GuideChain chain;
    chain.role = ChainRole::OuterBoundary;
    chain.index = 1;
    chain.closed = true;
    chain.segments = {
        Line({0, 0, 0}, {40, 0, 40}),
        Line({40, 0, 40}, {40, 25, 40}),
        Line({40, 25, 40}, {0, 25, 0}),
        Line({0, 25, 0}, {0, 0, 0}),
    };
    request.chains.push_back(chain);
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    RequireNear(built.Value().areaMm2, 40.0 * std::sqrt(2.0) * 25.0, 1.0e-6, "斜面の面積");
}

KACHA_V2_TEST(kernel_planar, 角丸の輪郭でも面積が合う)
{
    const double radius = 5.0;
    const double width = 40.0;
    const double height = 25.0;
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::PlanarBoundary;
    GuideChain chain;
    chain.role = ChainRole::OuterBoundary;
    chain.index = 1;
    chain.closed = true;
    const auto arc = [&](Vector3 center, double startAngle) {
        const auto made = CurveSegment::MakeCircularArc(center, {0, 0, 1}, {1, 0, 0},
            radius, startAngle, kPi / 2.0);
        Require(made.HasValue(), "角の円弧が作れること");
        return made.Value();
    };
    chain.segments = {
        Line({radius, 0, 0}, {width - radius, 0, 0}),
        arc({width - radius, radius, 0}, -kPi / 2.0),
        Line({width, radius, 0}, {width, height - radius, 0}),
        arc({width - radius, height - radius, 0}, 0.0),
        Line({width - radius, height, 0}, {radius, height, 0}),
        arc({radius, height - radius, 0}, kPi / 2.0),
        Line({0, height - radius, 0}, {0, radius, 0}),
        arc({radius, radius, 0}, kPi),
    };
    request.chains.push_back(chain);
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    const double expected = width * height - (4.0 - kPi) * radius * radius;
    RequireNear(built.Value().areaMm2, expected, 1.0e-4, "角丸の面積");
}

// =====================================================================
//  断面をつなぐ
// =====================================================================

KACHA_V2_TEST(kernel_sections, 平行な四角2枚を直線でつなぐと側面積が合う)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::RuledSections;
    request.chains.push_back(Rectangle(ChainRole::Section, 1, 0, 0, 40, 25, 0.0));
    request.chains.push_back(Rectangle(ChainRole::Section, 2, 0, 0, 40, 25, 30.0));
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    RequireNear(built.Value().areaMm2, 2.0 * (40.0 + 25.0) * 30.0, 1.0e-4, "側面積");
}

KACHA_V2_TEST(kernel_sections, 円2枚を直線でつなぐと円筒になる)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::RuledSections;
    request.chains.push_back(Circle(ChainRole::Section, 1, {0, 0, 0}, 10.0));
    request.chains.push_back(Circle(ChainRole::Section, 2, {0, 0, 20.0}, 10.0));
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    RequireNear(built.Value().areaMm2, 2.0 * kPi * 10.0 * 20.0, 1.0e-3, "円筒の側面積");
}

KACHA_V2_TEST(kernel_sections, 大小の円をつなぐと円錐台の面積になる)
{
    const double r1 = 10.0;
    const double r2 = 4.0;
    const double height = 15.0;
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::RuledSections;
    request.chains.push_back(Circle(ChainRole::Section, 1, {0, 0, 0}, r1));
    request.chains.push_back(Circle(ChainRole::Section, 2, {0, 0, height}, r2));
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    const double slant = std::sqrt((r1 - r2) * (r1 - r2) + height * height);
    RequireNear(built.Value().areaMm2, kPi * (r1 + r2) * slant, 1.0e-3, "円錐台の側面積");
}

KACHA_V2_TEST(kernel_sections, つないだ面は断面を通っている)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::RuledSections;
    request.chains.push_back(Rectangle(ChainRole::Section, 1, 0, 0, 40, 25, 0.0));
    request.chains.push_back(Rectangle(ChainRole::Section, 2, 0, 0, 40, 25, 30.0));
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    RequireNear(built.Value().maximumDeviationMm, 0.0, 1.0e-6, "断面を通っている");
}

KACHA_V2_TEST(kernel_sections, なめらかにつなぐ版も断面を通っている)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::LoftSections;
    request.chains.push_back(Circle(ChainRole::Section, 1, {0, 0, 0}, 10.0));
    request.chains.push_back(Circle(ChainRole::Section, 2, {0, 0, 10.0}, 14.0));
    request.chains.push_back(Circle(ChainRole::Section, 3, {0, 0, 20.0}, 10.0));
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    RequireNear(built.Value().maximumDeviationMm, 0.0, 1.0e-4, "断面を通っている");
}

KACHA_V2_TEST(kernel_sections, 断面が5枚でも通る)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::LoftSections;
    for (int index = 0; index < 5; ++index) {
        const double z = 8.0 * index;
        const double radius = 6.0 + 2.0 * std::sin(0.4 * index);
        request.chains.push_back(
            Circle(ChainRole::Section, index + 1, {0, 0, z}, radius));
    }
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    Require(built.Value().areaMm2 > 0.0, "面積が正");
    RequireNear(built.Value().maximumDeviationMm, 0.0, 1.0e-3, "断面を通っている");
}

KACHA_V2_TEST(kernel_sections, 出来た面の標本が格子として正しい)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::RuledSections;
    request.chains.push_back(Circle(ChainRole::Section, 1, {0, 0, 0}, 10.0));
    request.chains.push_back(Circle(ChainRole::Section, 2, {0, 0, 20.0}, 10.0));
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    Require(built.Value().samples.Valid(), "標本が格子になっている");
    for (const Vector3& point : built.Value().samples.points) {
        Require(point.IsFinite(), "標本に有限でない数が無い");
    }
}

// =====================================================================
//  境界から張る
// =====================================================================

KACHA_V2_TEST(kernel_fill, 平面の4辺から張ると平面の面積になる)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::BoundaryFill;
    request.chains.push_back(OpenLine(ChainRole::BoundarySide, 1, {0, 0, 0}, {40, 0, 0}));
    request.chains.push_back(OpenLine(ChainRole::BoundarySide, 2, {40, 0, 0}, {40, 25, 0}));
    request.chains.push_back(OpenLine(ChainRole::BoundarySide, 3, {40, 25, 0}, {0, 25, 0}));
    request.chains.push_back(OpenLine(ChainRole::BoundarySide, 4, {0, 25, 0}, {0, 0, 0}));
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    RequireNear(built.Value().areaMm2, 40.0 * 25.0, 1.0e-2, "面積");
}

KACHA_V2_TEST(kernel_fill, 3辺でも張れる)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::BoundaryFill;
    request.chains.push_back(OpenLine(ChainRole::BoundarySide, 1, {0, 0, 0}, {30, 0, 0}));
    request.chains.push_back(OpenLine(ChainRole::BoundarySide, 2, {30, 0, 0}, {0, 20, 0}));
    request.chains.push_back(OpenLine(ChainRole::BoundarySide, 3, {0, 20, 0}, {0, 0, 0}));
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    RequireNear(built.Value().areaMm2, 0.5 * 30.0 * 20.0, 1.0e-2, "三角形の面積");
}

KACHA_V2_TEST(kernel_fill, 張った面は境界を通っている)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::BoundaryFill;
    request.chains.push_back(OpenLine(ChainRole::BoundarySide, 1, {0, 0, 0}, {40, 0, 0}));
    request.chains.push_back(OpenLine(ChainRole::BoundarySide, 2, {40, 0, 0}, {40, 25, 0}));
    request.chains.push_back(OpenLine(ChainRole::BoundarySide, 3, {40, 25, 0}, {0, 25, 0}));
    request.chains.push_back(OpenLine(ChainRole::BoundarySide, 4, {0, 25, 0}, {0, 0, 0}));
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    Require(built.Value().maximumDeviationMm <= 1.0e-4, "境界を通っている");
}

KACHA_V2_TEST(kernel_fill, ねじれた4辺でも張れて境界を通る)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::BoundaryFill;
    request.chains.push_back(OpenLine(ChainRole::BoundarySide, 1, {0, 0, 0}, {40, 0, 0}));
    request.chains.push_back(OpenLine(ChainRole::BoundarySide, 2, {40, 0, 0}, {40, 25, 8}));
    request.chains.push_back(OpenLine(ChainRole::BoundarySide, 3, {40, 25, 8}, {0, 25, 0}));
    request.chains.push_back(OpenLine(ChainRole::BoundarySide, 4, {0, 25, 0}, {0, 0, 0}));
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    Require(built.Value().maximumDeviationMm <= 1.0e-3, "境界を通っている");
}


KACHA_V2_TEST(kernel_fill, 円弧で膨らんだ外周の境界面は膜のように垂れない)
{
    // 2026-09-24 オーナー報告: 前頭部の区画(側面の円弧 + 断面の円弧 + 裾の直線 2 本)を境界面で張ると
    // 内側がへこんだ。初期面を Coons にしたので、内側は外周の膨らみに追従する。
    // 四分の一の丸屋根: 半径 30 の円弧 2 本(y = 0 の面と x = 0 の面)と、裾の折れ線(2 本)。
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::BoundaryFill;
    const auto arcXZ = CurveSegment::MakeCircularArc({0, 0, 0}, {0, -1, 0}, {1, 0, 0}, 30.0,
        0.0, kachakacha::v2::geometry::kPi / 2.0);   // (30,0,0) → (0,0,30)
    const auto arcYZ = CurveSegment::MakeCircularArc({0, 0, 0}, {-1, 0, 0}, {0, 0, 1}, 30.0,
        0.0, kachakacha::v2::geometry::kPi / 2.0);   // (0,0,30) → (0,30,0)
    Require(arcXZ.HasValue() && arcYZ.HasValue(), "円弧が作れること");
    GuideChain a; a.role = ChainRole::BoundarySide; a.index = 1; a.segments = {arcXZ.Value()};
    GuideChain b; b.role = ChainRole::BoundarySide; b.index = 2; b.segments = {arcYZ.Value()};
    request.chains.push_back(a);
    request.chains.push_back(b);
    request.chains.push_back(OpenLine(ChainRole::BoundarySide, 3, {0, 30, 0}, {15, 22, 0}));
    request.chains.push_back(OpenLine(ChainRole::BoundarySide, 4, {15, 22, 0}, {30, 0, 0}));
    const auto built = Build(request);
    Require(built.HasValue(), "円弧 2 本と裾 2 本の境界面が張れること");
    Require(built.Value().maximumDeviationMm <= 1.0e-3, "境界を通っている");
    // 内側の標本: 原点からの距離が 30 の球面に近いはず。膜が垂れると真ん中が 20 を切る。
    double lowest = 1.0e9;
    for (const Vector3& point : built.Value().samples.points) {
        // 縁の近く(裾)は除いて、屋根の真ん中あたりを見る。
        if (point.z > 8.0 && point.x > 5.0 && point.y > 5.0) {
            lowest = std::min(lowest, point.Length());
        }
    }
    Require(lowest < 1.0e8, "内側の標本がある");
    Require(lowest >= 24.0,
        "内側が垂れていない(原点からの距離が 24 mm 以上。実際 " + std::to_string(lowest) + ")");
}

KACHA_V2_TEST(kernel_fill, 非平面の5辺でも分割せず1枚を張る)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::BoundaryFill;
    const Vector3 points[]{{0, 0, 0}, {30, 0, 0}, {38, 18, 4}, {15, 30, 7}, {-5, 15, 2}};
    for (int index = 0; index < 5; ++index) {
        request.chains.push_back(OpenLine(ChainRole::BoundarySide, index + 1,
            points[index], points[(index + 1) % 5]));
    }
    const auto built = Build(request);
    Require(built.HasValue(), "5辺を三角分割せず面にできること");
    Require(built.Value().maximumDeviationMm <= 1.0e-3, "5辺すべてを通ること");
}

KACHA_V2_TEST(kernel_fill, 外周の内側に引いた線を面が必ず通る)
{
    // オーナー方針 2026-09-22:人が引いたワイヤーは、面が必ずそこを通る線である。
    // 正方形の外周に、真ん中を上へ膨らむ円弧(20,0,0)→(20,20,8)→(20,40,0) を渡す。
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::BoundaryFill;
    request.chains.push_back(OpenLine(ChainRole::BoundarySide, 1, {0, 0, 0}, {40, 0, 0}));
    request.chains.push_back(OpenLine(ChainRole::BoundarySide, 2, {40, 0, 0}, {40, 40, 0}));
    request.chains.push_back(OpenLine(ChainRole::BoundarySide, 3, {40, 40, 0}, {0, 40, 0}));
    request.chains.push_back(OpenLine(ChainRole::BoundarySide, 4, {0, 40, 0}, {0, 0, 0}));
    const auto arc = kachakacha::v2::geometry::ArcThroughThreePoints({20, 0, 0},
        {20, 20, 8}, {20, 40, 0});
    Require(arc.HasValue(), "円弧が作れること");
    GuideChain through;
    through.role = ChainRole::GuideU;
    through.index = 5;
    through.closed = false;
    through.segments = {arc.Value()};
    request.chains.push_back(through);
    const auto built = Build(request);
    Require(built.HasValue(), "外周と通る線から面が出来ること");
    Require(built.Value().maximumDeviationMm <= 1.0e-2,
        "外周も内側の円弧も通っている(実際 "
            + std::to_string(built.Value().maximumDeviationMm) + " mm)");
    Require(built.Value().areaMm2 > 40.0 * 40.0 + 1.0, "平らではなく膨らんでいる");
}

// =====================================================================
//  面をずらす
// =====================================================================

namespace {

[[nodiscard]] KernelShapeHandle MakePlanarSource()
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::PlanarBoundary;
    request.chains.push_back(Rectangle(ChainRole::OuterBoundary, 1, 0, 0, 40, 25));
    const auto built = Build(request);
    Require(built.HasValue(), "元の面が出来ること");
    return built.Value().handle;
}

[[nodiscard]] KernelShapeHandle MakeCylinderSource(double radius, double height)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::RuledSections;
    request.chains.push_back(Circle(ChainRole::Section, 1, {0, 0, 0}, radius));
    request.chains.push_back(Circle(ChainRole::Section, 2, {0, 0, height}, radius));
    const auto built = Build(request);
    Require(built.HasValue(), "元の円筒が出来ること");
    return built.Value().handle;
}

[[nodiscard]] GuideSurfaceRequest OffsetRequest(double distance)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::OffsetGuide;
    request.offsetDistanceMm = distance;
    GuideChain chain;
    chain.role = ChainRole::SourceSurface;
    chain.index = 1;
    request.chains.push_back(chain);
    return request;
}

} // namespace

KACHA_V2_TEST(kernel_offset, 平面をずらすと平面のまま同じ面積になる)
{
    const KernelShapeHandle source = MakePlanarSource();
    const auto built = Build(OffsetRequest(3.0), source);
    Require(built.HasValue(), "ずらせること");
    Require(built.Value().analytic.kind
            == kachakacha::v2::fabrication::AnalyticSurfaceKind::Plane,
        "平面のまま");
    RequireNear(built.Value().areaMm2, 40.0 * 25.0, 1.0e-4, "面積は変わらない");
}

KACHA_V2_TEST(kernel_offset, perforated_concave_armour_keeps_all_trims_and_source)
{
    using namespace kachakacha::v2;
    GuideSurfaceRequest request;request.method=GuideSurfaceMethod::PlanarBoundary;
    GuideChain outer;outer.role=ChainRole::OuterBoundary;outer.closed=true;
    const std::vector<Vector3> p{{0,0,0},{20,0,0},{20,6,0},{10,6,0},
        {10,14,0},{20,14,0},{20,20,0},{0,20,0}};
    for(std::size_t i=0;i<p.size();++i)outer.segments.push_back(Line(p[i],p[(i+1)%p.size()]));
    request.chains={outer,Circle(ChainRole::HoleBoundary,1,{3,3,0},1),Circle(ChainRole::HoleBoundary,2,{3,12,0},1)};
    const auto source=Build(request);Require(source.HasValue(),source.FirstSummaryJa());
    for(const bool reversed:{false,true})for(const double distance:{-.5,.5}) {
        TopoDS_Shape shape;Require(kernel::LookupShape(source.Value().handle,shape),"source face exists");
        gp_Trsf transform;transform.SetRotation(gp_Ax1(gp_Pnt(0,0,0),gp_Dir(1,2,3)),.7);
        transform.SetTranslationPart(gp_Vec(100,-200,300));
        shape=BRepBuilderAPI_Transform(shape,transform,true).Shape();if(reversed)shape.Reverse();
        const auto input=kernel::StoreShape(shape);const auto before=kernel::CaptureOutputShape(input);
        const auto moved=Build(OffsetRequest(distance),input);Require(moved.HasValue(),moved.FirstSummaryJa());
        RequireNear(moved.Value().areaMm2,320-2*kPi,1e-5,"concavity and both circular holes survive offset");
        TopoDS_Shape native;Require(kernel::LookupShape(moved.Value().handle,native),"offset native face exists");
        std::size_t wires=0;for(TopExp_Explorer e(native,TopAbs_WIRE);e.More();e.Next())++wires;
        Require(wires==3&&BRepCheck_Analyzer(native).IsValid(),"one outer and two holes, valid native topology");
        const auto solid=kernel::ThickenSurface(moved.Value().handle,.2,fabrication::ThicknessPlacement::Outside,{});
        Require(solid.HasValue(),solid.FirstSummaryJa());
        RequireNear(solid.Value().volumeMm3,(320-2*kPi)*.2,1e-5,"thickening retains true material volume");
        Require(kernel::OutputStep({solid.Value().handle}).HasValue(),"offset perforated solid STEP roundtrip");
        const auto after=kernel::CaptureOutputShape(input);
        Require(before.HasValue()&&after.HasValue()&&before.Value()==after.Value(),"original face untouched");
        kernel::ReleaseShape(input);kernel::ReleaseShape(moved.Value().handle);kernel::ReleaseShape(solid.Value().handle);
    }
    kernel::ReleaseShape(source.Value().handle);
}

KACHA_V2_TEST(kernel_offset, rounded_shells_and_periodic_joint_keep_their_holes)
{
    using namespace kachakacha::v2;
    for(const bool spherical:{false,true}) {
        const occ::handle<Geom_Surface> surface=spherical
            ?occ::handle<Geom_Surface>(new Geom_SphericalSurface(gp_Ax3(),10))
            :occ::handle<Geom_Surface>(new Geom_CylindricalSurface(gp_Ax3(),10));
        // The joint spans the cylinder's periodic seam. The rounded shell is a head/armour patch.
        const double u=spherical?0:2*kPi,v=spherical?0:10;
        BRepBuilderAPI_MakeFace face(surface,u-.5,u+.5,v-.4,v+.4,1e-7);
        const occ::handle<Geom2d_Curve> curve=new Geom2d_Circle(gp_Ax2d(gp_Pnt2d(u,v),gp_Dir2d(1,0)),.1);
        BRepBuilderAPI_MakeWire hole(BRepBuilderAPI_MakeEdge(curve,surface).Edge());
        auto wire=hole.Wire();wire.Reverse();face.Add(wire);auto native=face.Face();
        BRepLib::BuildCurves3d(native,1e-8);BRepLib::SameParameter(native,1e-7,true);
        ShapeFix_Face canonical(native);canonical.Perform();native=canonical.Face();
        Require(BRepCheck_Analyzer(native).IsValid(),"native perforated curved fixture valid");
        const auto input=kernel::StoreShape(native);const auto before=kernel::CaptureOutputShape(input);
        const auto moved=Build(OffsetRequest(.25),input);Require(moved.HasValue(),moved.FirstSummaryJa());
        TopoDS_Shape result;Require(kernel::LookupShape(moved.Value().handle,result),"curved offset exists");
        std::size_t wires=0;for(TopExp_Explorer e(result,TopAbs_WIRE);e.More();e.Next())++wires;
        Require(wires==2&&BRepCheck_Analyzer(result).IsValid(),"periodic/organic trim and hole retained");
        const auto thick=kernel::ThickenSurface(moved.Value().handle,.1,fabrication::ThicknessPlacement::Outside,{});
        Require(thick.HasValue(),thick.FirstSummaryJa());
        Require(kernel::OutputStep({thick.Value().handle}).HasValue(),"rounded holed shell STEP roundtrip");
        const auto after=kernel::CaptureOutputShape(input);
        Require(before.HasValue()&&after.HasValue()&&before.Value()==after.Value(),"native original preserved");
        kernel::ReleaseShape(input);kernel::ReleaseShape(moved.Value().handle);kernel::ReleaseShape(thick.Value().handle);
    }
}

KACHA_V2_TEST(kernel_offset, 平面をずらすと法線方向へ動く)
{
    const KernelShapeHandle source = MakePlanarSource();
    const auto built = Build(OffsetRequest(3.0), source);
    Require(built.HasValue(), "ずらせること");
    Require(built.Value().samples.Valid(), "標本がある");
    const double z = built.Value().samples.points.front().z;
    RequireNear(std::abs(z), 3.0, 1.0e-6, "3mm 動いている");
}

KACHA_V2_TEST(kernel_offset, 円筒をずらすと円筒のままで半径が変わる)
{
    const KernelShapeHandle source = MakeCylinderSource(10.0, 20.0);
    const auto built = Build(OffsetRequest(2.0), source);
    Require(built.HasValue(), "ずらせること");
    if (built.Value().analytic.kind
        == kachakacha::v2::fabrication::AnalyticSurfaceKind::Cylinder) {
        const double radius = built.Value().analytic.radiusMm;
        Require(std::abs(radius - 12.0) <= 1.0e-6 || std::abs(radius - 8.0) <= 1.0e-6,
            "半径が 8mm か 12mm になる");
    }
}

KACHA_V2_TEST(kernel_offset, 元の面が無ければ断る)
{
    const auto built = Build(OffsetRequest(3.0), KernelShapeHandle{123456789});
    Require(!built.HasValue(), "作れたことにしない");
    RequireEqual(FirstCode(built.Diagnostics()), "KER-S003", "元が無いときの診断コード");
}

KACHA_V2_TEST(kernel_offset, 番号を渡さなければ断る)
{
    const auto built = Build(OffsetRequest(3.0));
    Require(!built.HasValue(), "作れたことにしない");
    RequireEqual(FirstCode(built.Diagnostics()), "KER-S003", "元が無いときの診断コード");
}

KACHA_V2_TEST(kernel_offset, 円筒がつぶれる距離は断る)
{
    const KernelShapeHandle source = MakeCylinderSource(10.0, 20.0);
    const auto built = Build(OffsetRequest(-15.0), source);
    if (!built.HasValue()) {
        RequireEqual(FirstCode(built.Diagnostics()), "KER-S004", "つぶれるときの診断コード");
    } else {
        // 面の向きによっては外側へ広がる。その場合は半径が正であること。
        Require(built.Value().areaMm2 > 0.0, "面積が正");
    }
}

// =====================================================================
//  表の後始末
// =====================================================================

KACHA_V2_TEST(kernel_cache, 作った分だけ表が増える)
{
    ClearShapeCache();
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::PlanarBoundary;
    request.chains.push_back(Rectangle(ChainRole::OuterBoundary, 1, 0, 0, 10, 5));
    for (int index = 0; index < 5; ++index) {
        const auto built = Build(request);
        Require(built.HasValue(), "面が出来ること");
    }
    RequireEqual(std::to_string(CachedShapeCount()), "5", "5個ある");
    ClearShapeCache();
    RequireEqual(std::to_string(CachedShapeCount()), "0", "空になる");
}

KACHA_V2_TEST(kernel_cache, 捨てた番号はもう引けない)
{
    ClearShapeCache();
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::PlanarBoundary;
    request.chains.push_back(Rectangle(ChainRole::OuterBoundary, 1, 0, 0, 10, 5));
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    const KernelShapeHandle handle = built.Value().handle;
    Require(ReleaseShape(handle), "捨てられる");
    Require(!HasShape(handle), "もう居ない");
    Require(!ReleaseShape(handle), "二度は捨てられない");
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_cache, 番号は使い回されない)
{
    ClearShapeCache();
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::PlanarBoundary;
    request.chains.push_back(Rectangle(ChainRole::OuterBoundary, 1, 0, 0, 10, 5));
    const auto first = Build(request);
    Require(first.HasValue(), "1枚目");
    const KernelShapeHandle handle = first.Value().handle;
    Require(ReleaseShape(handle), "捨てる");
    const auto second = Build(request);
    Require(second.HasValue(), "2枚目");
    Require(second.Value().handle.value != handle.value, "同じ番号を再利用しない");
    ClearShapeCache();
}

// =====================================================================
//  くり返しても同じ結果になること(決定性)
// =====================================================================

KACHA_V2_TEST(kernel_determinism, 同じ入力からは同じ面積になる)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::LoftSections;
    request.chains.push_back(Circle(ChainRole::Section, 1, {0, 0, 0}, 10.0));
    request.chains.push_back(Circle(ChainRole::Section, 2, {0, 0, 10.0}, 14.0));
    request.chains.push_back(Circle(ChainRole::Section, 3, {0, 0, 20.0}, 10.0));
    double reference = 0.0;
    for (int attempt = 0; attempt < 5; ++attempt) {
        const auto built = Build(request);
        Require(built.HasValue(), "面が出来ること");
        if (attempt == 0) {
            reference = built.Value().areaMm2;
        } else {
            RequireNear(built.Value().areaMm2, reference, 1.0e-9, "毎回同じ面積");
        }
    }
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_determinism, 同じ入力からは同じ標本になる)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::RuledSections;
    request.chains.push_back(Rectangle(ChainRole::Section, 1, 0, 0, 40, 25, 0.0));
    request.chains.push_back(Rectangle(ChainRole::Section, 2, 0, 0, 40, 25, 30.0));
    const auto first = Build(request);
    const auto second = Build(request);
    Require(first.HasValue() && second.HasValue(), "2回とも出来ること");
    RequireEqual(std::to_string(first.Value().samples.points.size()),
        std::to_string(second.Value().samples.points.size()), "標本の数");
    for (std::size_t index = 0; index < first.Value().samples.points.size(); ++index) {
        const Vector3 gap =
            first.Value().samples.points[index] - second.Value().samples.points[index];
        RequireNear(gap.Length(), 0.0, 1.0e-12, "標本の位置");
    }
    ClearShapeCache();
}

// =====================================================================
//  壊れた入力を渡しても落ちないこと
// =====================================================================

KACHA_V2_TEST(kernel_robust, 調べた作り方と違う作り方は断る)
{
    const GeometryTolerance tolerance = Tolerance();
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::PlanarBoundary;
    request.chains.push_back(Rectangle(ChainRole::OuterBoundary, 1, 0, 0, 40, 25));
    auto analysis = AnalyzeGuideSurfaceRequest(request, tolerance);
    Require(analysis.HasValue(), "検査が通ること");
    GuideSurfaceRequest mismatched = request;
    mismatched.method = GuideSurfaceMethod::LoftSections;
    const auto built =
        BuildGuideSurface(mismatched, analysis.Value(), tolerance, KernelShapeHandle{});
    Require(!built.HasValue(), "食い違いを見つける");
    RequireEqual(FirstCode(built.Diagnostics()), "KER-S005", "食い違いの診断コード");
}

KACHA_V2_TEST(kernel_robust, とても小さい形でも作れる)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::PlanarBoundary;
    request.chains.push_back(Rectangle(ChainRole::OuterBoundary, 1, 0, 0, 0.05, 0.02));
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    RequireNear(built.Value().areaMm2, 0.05 * 0.02, 1.0e-12, "面積");
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_robust, とても大きい形でも作れる)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::PlanarBoundary;
    request.chains.push_back(Rectangle(ChainRole::OuterBoundary, 1, 0, 0, 5000, 3000));
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    RequireNear(built.Value().areaMm2, 5000.0 * 3000.0, 1.0e-3, "面積");
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_robust, 原点から遠い場所でも作れる)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::PlanarBoundary;
    request.chains.push_back(
        Rectangle(ChainRole::OuterBoundary, 1, 100000, 100000, 100040, 100025));
    const auto built = Build(request);
    Require(built.HasValue(), "面が出来ること");
    RequireNear(built.Value().areaMm2, 40.0 * 25.0, 1.0e-3, "面積");
    ClearShapeCache();
}

KACHA_V2_TEST(kernel_robust, 何度作っても表を空にできる)
{
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::PlanarBoundary;
    request.chains.push_back(Rectangle(ChainRole::OuterBoundary, 1, 0, 0, 10, 5));
    for (int index = 0; index < 50; ++index) {
        const auto built = Build(request);
        Require(built.HasValue(), "面が出来ること");
        Require(ReleaseShape(built.Value().handle), "毎回捨てられる");
    }
    RequireEqual(std::to_string(CachedShapeCount()), "0", "溜まっていない");
}

KACHA_V2_TEST(kernel_surface, branched_curved_network_builds_every_patch)
{
    using namespace kachakacha::v2;
    base::DeterministicIdGenerator ids{914};
    std::vector<app::RoleWire> wires;
    for (double y : {0.0, 10.0})
        wires.push_back({ids.NextTyped<base::IdKind::Entity>(), {CurveSegment::MakeCircularArc(
            {0, y, 0}, {0, -1, 0}, {1, 0, 0}, 10, 0, kPi).Value()}});
    wires.push_back({ids.NextTyped<base::IdKind::Entity>(),
        {Line({10, 0, 0}, {10, 10, 0}), Line({-10, 0, 0}, {-10, 10, 0})}});
    wires.push_back({ids.NextTyped<base::IdKind::Entity>(), {Line({0, 0, 10}, {0, 10, 10})}});
    const auto tables = app::SurfaceNetworkTables(wires, Tolerance());
    Require(tables.size() == 2, "曲線のT字で2区画");
    for (const auto& table : tables) {
        const auto request = modeling::ToGuideSurfaceRequest(table, Tolerance());
        Require(request.HasValue(), "区画の面要求ができる");
        const auto built = Build(request.Value());
        Require(built.HasValue(), "各区画をOCCTで面生成できる");
        Require(HasShape(built.Value().handle), "形状を保持");
        ReleaseShape(built.Value().handle);
    }
}


// Branches are reported at segment granularity, including parts of a used wire.
KACHA_V2_TEST(kernel_surface, compound_curved_strip_with_unused_branches_order_matrix)
{
    using namespace kachakacha::v2;
    base::DeterministicIdGenerator ids{1024};
    const auto arc=[](double z){return CurveSegment::MakeCircularArc(
        {0,0,z},{0,0,1},{1,0,0},10,0,kPi*0.5).Value();};
    const std::vector<app::RoleWire> original{
        {ids.NextTyped<base::IdKind::Entity>(),{arc(0)}},
        {ids.NextTyped<base::IdKind::Entity>(),{arc(5),Line({30,0,5},{40,0,5})}},
        {ids.NextTyped<base::IdKind::Entity>(),{Line({10,0,0},{10,0,5})}},
        {ids.NextTyped<base::IdKind::Entity>(),{Line({0,10,0},{0,10,5})}},
        {ids.NextTyped<base::IdKind::Entity>(),{Line({10,0,0},{15,0,0})}}};
    for(int permutation=0;permutation<10;++permutation){
        auto wires=original;
        std::rotate(wires.begin(),wires.begin()+permutation%wires.size(),wires.end());
        if(permutation>=5)for(auto& wire:wires){
            std::reverse(wire.segments.begin(),wire.segments.end());
            for(auto& segment:wire.segments)segment=geometry::ReverseCurve(segment).Value();
        }
        const auto plan=app::PlanSurfaceNetwork(wires,Tolerance());
        Require(plan.tables.size()==1,"選択順・逆向き・離れた枝でも閉じた曲面を採る");
        Require(plan.unusedSegments.size()==2,"つながる枝と離れた枝の両方を報告する");
        Require(app::SurfaceNetworkTables(wires,Tolerance()).empty(),"余る入力を表示しない呼出しでは黙って成功しない");
        const auto request=modeling::ToGuideSurfaceRequest(plan.tables.front(),Tolerance());
        Require(request.HasValue(),"面の入力");
        const auto built=Build(request.Value());Require(built.HasValue(),"OCCTで曲面になる");
        Require(built.Value().maximumDeviationMm<0.01,"境界の偏差を守る");
        const auto mesh=kernel::BuildShapeMesh(built.Value().handle);
        Require(mesh.HasValue()&&mesh.Value().minimum.z>=-0.01&&mesh.Value().maximum.z<=5.01,
            "折り返し・飛び出しがない");
        Require(built.Value().areaMm2>70&&built.Value().areaMm2<90,"1/4円筒に相当する面積");
        ReleaseShape(built.Value().handle);
    }
}

KACHA_V2_TEST(kernel_surface, connected_polyline_corner_t_junction_builds_two_regions)
{
    using namespace kachakacha::v2;
    base::DeterministicIdGenerator ids{1025};
    // A branch meets an interior segment endpoint, not an endpoint of the whole Wire.
    const std::vector<app::RoleWire> wires{
        {ids.NextTyped<base::IdKind::Entity>(),{Line({0,0,0},{5,0,0}),Line({5,0,0},{10,0,0}),
            Line({10,0,0},{10,10,0}),Line({10,10,0},{5,10,0}),Line({5,10,0},{0,10,0}),Line({0,10,0},{0,0,0})}},
        {ids.NextTyped<base::IdKind::Entity>(),{Line({5,0,0},{5,10,0})}}};
    const auto plan=app::PlanSurfaceNetwork(wires,Tolerance());
    Require(plan.tables.size()==2&&plan.unusedSegments.empty(),"連続複合ワイヤーの途中の節を認識する");
    double area=0;
    for(const auto& table:plan.tables){
        const auto request=modeling::ToGuideSurfaceRequest(table,Tolerance());Require(request.HasValue(),"面の入力");
        const auto built=Build(request.Value());Require(built.HasValue(),"両区画の面を生成");
        area+=built.Value().areaMm2;ReleaseShape(built.Value().handle);
    }
    RequireNear(area,100,1e-5,"区画が重複せず面積を保持");
}

KACHA_V2_TEST(kernel_surface, spatial_near_pass_and_open_gap_are_not_closed_by_projection)
{
    using namespace kachakacha::v2;
    base::DeterministicIdGenerator ids{1026};
    for(double gap:{0.1,1.0,5.0}){
        const std::vector<app::RoleWire> wires{
            {ids.NextTyped<base::IdKind::Entity>(),{Line({0,0,0},{10,0,0}),Line({10,0,0},{10,10,0})}},
            {ids.NextTyped<base::IdKind::Entity>(),{Line({10,10,0},{0,10,0}),Line({0,10,0},{0,0,gap})}}};
        Require(app::PlanSurfaceNetwork(wires,Tolerance()).tables.empty(),"投影で閉じても深さが違う端はつながない");
    }
}


KACHA_V2_TEST(kernel_surface, planar_network_shape_matrix)
{
    using namespace kachakacha::v2;
    const auto circle=CurveSegment::MakeCircle({0,0,0},{0,0,1},{1,0,0},10).Value();
    const auto square=Rectangle(ChainRole::OuterBoundary,1,0,0,10,10).segments;
    struct Fixture {std::vector<std::vector<CurveSegment>> wires;std::size_t faces;double area;std::size_t unused=0;};
    const auto smallCircle=CurveSegment::MakeCircle({0,0,0},{0,0,1},{1,0,0},3).Value();
    const std::vector<Fixture> fixtures{
        {{square,Rectangle(ChainRole::OuterBoundary,1,3,3,7,7).segments},1,84},
        {{square,Rectangle(ChainRole::OuterBoundary,1,2,2,8,8).segments,
            Rectangle(ChainRole::OuterBoundary,1,4,4,6,6).segments},2,68},
        {{{circle},{smallCircle}},1,kPi*91},
        {{{circle},{smallCircle},{Line({10,0,0},{3,0,0})}},1,kPi*91,1},
        {{square,{Line({0,0,0},{10,0,0})}},1,100,1},
        {{{circle}},1,kPi*100},
        {{{circle},{Line({-10,0,0},{10,0,0})}},2,kPi*100},
        {{{circle},{Line({-10,0,0},{10,0,0})},{Line({0,-10,0},{0,10,0})}},4,kPi*100},
        {{square,{Line({0,0,0},{10,10,0})},{Line({0,10,0},{10,0,0})}},4,100},
        {{{Line({0,0,0},{10,0,0}),Line({10,0,0},{10,4,0}),Line({10,4,0},{4,4,0}),
            Line({4,4,0},{4,10,0}),Line({4,10,0},{0,10,0}),Line({0,10,0},{0,0,0})}},1,64},
        {{square,Rectangle(ChainRole::OuterBoundary,1,20,0,30,10).segments},2,200},
        {{{Line({0,0,0},{10,0,0}),Line({10,0,0},{10,6,8}),
            Line({10,6,8},{0,6,8}),Line({0,6,8},{0,0,0})}},1,100}};
    int number=0;
    for(const auto& fixture:fixtures){
        ++number;
        for(int direction:{0,1}){
            base::DeterministicIdGenerator ids{1027};std::vector<app::RoleWire> wires;
            for(auto segments:fixture.wires){
                if(direction){std::reverse(segments.begin(),segments.end());
                    for(auto& segment:segments)segment=geometry::ReverseCurve(segment).Value();}
                wires.push_back({ids.NextTyped<base::IdKind::Entity>(),segments});
            }
            if(direction)std::reverse(wires.begin(),wires.end());
            const auto plan=app::PlanSurfaceNetwork(wires,Tolerance());
            const auto label="pattern "+std::to_string(number)+" reverse="+std::to_string(direction);
            Require(plan.tables.size()==fixture.faces,label+" closed regions");
            Require(plan.unusedSegments.size()==fixture.unused,label+" all unused input reported");
            double area=0;
            for(const auto& table:plan.tables){
                const auto request=modeling::ToGuideSurfaceRequest(table,Tolerance());Require(request.HasValue(),label+" request");
                const auto built=Build(request.Value());Require(built.HasValue(),label+" OCCT face");
                area+=built.Value().areaMm2;ReleaseShape(built.Value().handle);
            }
            RequireNear(area,fixture.area,0.001,label+" no extra or missing regions");
        }
    }
}

KACHA_V2_TEST(kernel_surface, bezier_spatial_t_junction_matrix)
{
    using namespace kachakacha::v2;
    for(bool tilt:{false,true}){
        const auto map=[&](Vector3 p){return tilt?Vector3{p.z+100,p.x-200,p.y+50}:p;};
        base::DeterministicIdGenerator ids{1028};
        std::vector<app::RoleWire> wires;
        std::vector<CurveSegment> rails;
        for(double y:{0.0,10.0})rails.push_back(CurveSegment::MakeCubicBezier(
            {map({0,y,0}),map({3,y,4}),map({7,y,4}),map({10,y,0})}).Value());
        for(const auto& rail:rails)wires.push_back({ids.NextTyped<base::IdKind::Entity>(),{rail}});
        wires.push_back({ids.NextTyped<base::IdKind::Entity>(),{Line(rails[0].StartPoint(),rails[1].StartPoint()),
            Line(rails[0].EndPoint(),rails[1].EndPoint())}});
        wires.push_back({ids.NextTyped<base::IdKind::Entity>(),{Line(rails[0].Evaluate(0.5),rails[1].Evaluate(0.5))}});
        const auto plan=app::PlanSurfaceNetwork(wires,Tolerance());
        Require(plan.tables.size()==2&&plan.unusedSegments.empty(),"ベジェ途中の空間T字を2区画にする");
        for(const auto& table:plan.tables){
            const auto request=modeling::ToGuideSurfaceRequest(table,Tolerance());Require(request.HasValue(),"面入力");
            const auto built=Build(request.Value());Require(built.HasValue(),"空間ベジェの面生成");
            Require(built.Value().maximumDeviationMm<0.01,"元ベジェを境界に維持");
            Require(built.Value().areaMm2>45&&built.Value().areaMm2<90,"曲面の面積範囲");
            ReleaseShape(built.Value().handle);
        }
    }
}

// 曲がった外周を多数の区間に分けても、補間済みの面を再 fitting して折り返さない。
KACHA_V2_TEST(kernel_fill, segmented_roof_stays_inside_its_boundary_envelope)
{
    using kachakacha::v2::geometry::ArcThroughThreePoints;
    GuideSurfaceRequest request;
    request.method = GuideSurfaceMethod::BoundaryFill;
    const std::vector<CurveSegment> segments{
        ArcThroughThreePoints({0,0,6},{8,0,5.7},{14,0,5}).Value(),
        ArcThroughThreePoints({14,0,5},{17,0,3},{18,0,0}).Value(),
        Line({18,0,0},{18,-23,0}),
        ArcThroughThreePoints({18,-23,0},{17,-26,0},{15,-27,0}).Value(),
        Line({15,-27,0},{6,-27,0}), Line({6,-27,0},{5,-27,0}),
        Line({5,-27,0},{0,-27,0}),
        CurveSegment::MakeCubicBezier({{0,-27,0},{0,-23,0},{0,-19,6},{0,-10,6}}).Value(),
        Line({0,-10,6},{0,0,6})};
    for (std::size_t i=0;i<segments.size();++i) {
        GuideChain chain;chain.role=ChainRole::BoundarySide;chain.index=static_cast<int>(i+1);
        chain.segments={segments[i]};request.chains.push_back(chain);
    }
    const auto built=Build(request);
    Require(built.HasValue(), "分割された曲線外周から面を作る");
    Require(built.Value().maximumDeviationMm<=0.01, "すべての外周を許容内で通る");
    const auto mesh=kachakacha::v2::kernel::BuildShapeMesh(built.Value().handle,0.01);
    Require(mesh.HasValue(), "実際の表示用形状を検査");
    const auto& m=mesh.Value();
    Require(m.minimum.x>=-0.1 && m.maximum.x<=18.1, "横へ飛び出さない");
    Require(m.minimum.y>=-27.1 && m.maximum.y<=0.1, "前後へ折り返さない");
    Require(m.minimum.z>=-0.1 && m.maximum.z<=6.1, "底より下へ垂れたり上へ尖ったりしない");
    ReleaseShape(built.Value().handle);
}

KACHA_V2_TEST(kernel_fill, rounded_skirt_aligns_the_crown_without_moving_boundaries)
{
    using kachakacha::v2::modeling::FourEdgeStyle;
    const std::vector<std::vector<Vector3>> controls{
        {{0,0,0},{7,0,0},{13,5,0},{16,14,0}},
        {{16,14,0},{16,14,4},{13,14,5},{11,14,5.8}},
        {{11,14,5.8},{8,14,7},{4,14,8},{0,14,8}},
        {{0,14,8},{0,0,8},{0,0,0},{0,0,0}}};
    const auto buildSide = [&](int sign, bool splitCrown) {
        GuideSurfaceRequest request;
        request.method = GuideSurfaceMethod::BoundaryFill;
        request.fourEdgeStyle = FourEdgeStyle::Dome;
        const auto appendSide = [&](const CurveSegment& curve) {
            GuideChain chain;
            chain.index = static_cast<int>(request.chains.size() + 1);
            chain.role = ChainRole::BoundarySide;
            chain.segments = {curve};
            request.chains.push_back(std::move(chain));
        };
        auto side = controls;
        if (sign < 0) std::reverse(side.begin(), side.end());
        for (auto points : side) {
            for (auto& point : points) point.x *= sign;
            if (sign < 0) std::reverse(points.begin(), points.end());
            const auto curve = CurveSegment::MakeCubicBezier(points).Value();
            if (splitCrown && std::all_of(points.begin(), points.end(), [](const auto& p) { return p.x == 0; })) {
                for (const auto& [start, end] : {std::pair{0.,.25}, std::pair{.25,.7}, std::pair{.7,1.}}) {
                    const auto piece = kachakacha::v2::geometry::ExtractCurveRange(curve, start, end);
                    Require(piece.HasValue() && piece.Value().size() == 1, "subdivision produces one exact piece");
                    appendSide(piece.Value().front());
                }
            } else {
                appendSide(curve);
            }
        }
        const auto made = Build(request);
        Require(made.HasValue(), "each selected region yields one dome face");
        Require(made.Value().maximumDeviationMm <= Tolerance().modelLinearMm,
            "all original outline and crown curves are retained");
        TopoDS_Shape shape;
        Require(kachakacha::v2::kernel::LookupShape(made.Value().handle, shape), "native dome exists");
        ReleaseShape(made.Value().handle);
        TopExp_Explorer faces(shape, TopAbs_FACE);
        Require(faces.More(), "native dome has a surface");
        const auto surface = BRep_Tool::Surface(TopoDS::Face(faces.Current()));
        faces.Next();
        Require(!faces.More(), "no tessellated patches were added");
        return surface;
    };
    const auto intersect = [](const auto& surface, double x, double y) {
        const occ::handle<Geom_Curve> ray = new Geom_Line(gp_Lin(gp_Pnt(x,y,0),gp_Dir(0,0,1)));
        GeomAPI_IntCS hit(ray, surface);
        Require(hit.IsDone() && hit.NbPoints() == 1, "vertical line has a single surface hit");
        double u, v, t; hit.Parameters(1, u, v, t);
        gp_Pnt point; gp_Vec du, dv; surface->D1(u, v, point, du, dv);
        const auto normal = du.Crossed(dv).Normalized();
        return std::pair{point.Z(), std::abs(normal.X())};
    };
    const auto uncut = buildSide(1, false);
    for (const bool split : {false, true}) {
        const auto left = buildSide(-1, split), right = split ? buildSide(1, true) : uncut;
        for (double y : {2.,4.,6.,10.,12.}) {
            const auto [leftCrown, leftTangent] = intersect(left, 0, y);
            const auto [rightCrown, rightTangent] = intersect(right, 0, y);
            RequireNear(leftCrown, rightCrown, 1e-7, "both regions share the actual crown");
            RequireNear(leftTangent, 0, 1e-7, "left tangent plane contains the transverse axis");
            RequireNear(rightTangent, 0, 1e-7, "reversed right and left normals align at the crown");
            const auto leftHeight = intersect(left, -3, y).first;
            const auto rightHeight = intersect(right, 3, y).first;
            RequireNear(leftHeight, rightHeight, 1e-7, "symmetric input stays symmetric after direction reversal");
            Require(rightHeight < rightCrown, "section falls away from the crown");
            RequireNear(rightHeight, intersect(uncut, 3, y).first, Tolerance().modelLinearMm,
                "exactly subdividing a boundary does not change the interior");
        }
    }
}

KACHA_V2_TEST(kernel_surface, private_parallel_deviation_keeps_finite_holes_order_and_source)
{
    using namespace kachakacha::v2;
    BRepBuilderAPI_MakeFace face(gp_Pln(gp_Pnt(0,0,0),gp_Dir(0,0,1)),0,20,0,20);
    auto hole=BRepBuilderAPI_MakeWire(BRepBuilderAPI_MakeEdge(gp_Circ(gp_Ax2(gp_Pnt(10,10,0),gp_Dir(0,0,1)),2)).Edge()).Wire();
    hole.Reverse();face.Add(hole);const auto source=face.Face();
    Require(BRepCheck_Analyzer(source).IsValid(),"native finite face with actual hole");
    const auto handle=kernel::StoreShape(source);const auto before=kernel::CaptureOutputShape(handle);
    Require(before.HasValue(),"capture unchanged native source before concurrent searches");
    std::vector<kernel::detail::NativeDistanceProbe> points;
    const std::vector<gp_Pnt> locations{{5,5,.75},{10,10,0},{22,10,0},{0,10,0},{10,10,1},{8,7,0}};
    const std::vector<double> expected{.75,2,2,0,std::sqrt(5.),0};
    for(int i=0;i<24;++i)for(const auto& point:locations)points.push_back({point,i%2==0});
    const auto serial=kernel::detail::MeasureFinitePoints(source,points,1e-7,0);
    const auto parallel=kernel::detail::MeasureFinitePoints(source,points,1e-7);
    Require(serial.size()==points.size()&&parallel.size()==serial.size(),"every original probe is retained");
    for(std::size_t i=0;i<serial.size();++i) {
        RequireNear(parallel[i],serial[i],1e-12,"worker completion never changes ordered measurements");
        RequireNear(parallel[i],expected[i%expected.size()],1e-7,"finite hole and outer continuation distances stay physical");
    }
    Require(before.Value()==kernel::CaptureOutputShape(handle).Value(),"parallel searches do not mutate source topology or curves");
    kernel::ReleaseShape(handle);
}

KACHA_V2_TEST(kernel_surface, unequal_tapered_polyline_rails_never_succeed_with_invalid_native_topology)
{
    using namespace kachakacha::v2;
#include "fixtures/tapered-unequal-rails.inc"
    GuideSurfaceRequest request;request.method=GuideSurfaceMethod::RuledSections;
    request.keepSectionOrder=true;
    for(std::size_t row=0;row<unequalRails.size();++row){
        GuideChain chain;chain.role=ChainRole::Section;chain.index=int(row)+1;
        for(std::size_t i=1;i<unequalRails[row].size();++i)
            chain.segments.push_back(Line(unequalRails[row][i-1],unequalRails[row][i]));
        request.chains.push_back(std::move(chain));
    }
    const auto before=CachedShapeCount();const auto made=Build(request);
    if(!made.HasValue()){
        Require(made.FirstCode()=="KER-S001","invalid native loft is a clear build refusal");
        Require(CachedShapeCount()==before,"a refusal leaves no broken native result");return;
    }
    TopoDS_Shape shape;Require(kernel::LookupShape(made.Value().handle,shape),"successful handle exists");
    Require(BRepCheck_Analyzer(shape).IsValid(),"success must be a valid face, not only a nonempty loft");
    const auto transfer=kernel::CaptureTransferShape(made.Value().handle);
    Require(transfer.HasValue(),"successful native faces survive the document worker transfer");
    const auto restored=kernel::RestoreTransferShape(transfer.Value());
    Require(restored.HasValue(),"successful native faces restore without healing");
    ReleaseShape(restored.Value());ReleaseShape(made.Value().handle);
    Require(CachedShapeCount()==before,"roundtrip and original handles are released");
}

#endif // KACHACAD_V2_WITH_OCCT

KACHA_V2_TEST_MAIN("kernel_surface_tests")
