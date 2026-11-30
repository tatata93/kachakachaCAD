// 「線から面」(app/LoopFaces)と、その土台の輪グラフ(app/LoopGraph)の検証。
//
// ここは仕様書(loop-faces)を丸写しにしない。実際に PlanLoopFaces / LoopFaceTable /
// CloseLoopGap を動かして得た値を確かめる。数が仕様と違えば、弱めずにその値を報告する。
#include "kachakacha/app/LoopFaces.h"

#include "kachakacha/app/LoopGraph.h"
#include "kachakacha/base/Ids.h"
#include "kachakacha/base/TestHarness.h"
#include "kachakacha/base/Uuid.h"
#include "kachakacha/geometry/Units.h"
#include "kachakacha/geometry/WireEdit.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

using kachakacha::v2::app::CloseLoopGap;
using kachakacha::v2::app::LoopFace;
using kachakacha::v2::app::LoopFaceMethod;
using kachakacha::v2::app::LoopFaceMethodLabelJa;
using kachakacha::v2::app::LoopFacePlan;
using kachakacha::v2::app::LoopFaceTable;
using kachakacha::v2::app::LoopGap;
using kachakacha::v2::app::LoopGapTextJa;
using kachakacha::v2::app::LoopPieceLabelJa;
using kachakacha::v2::app::LoopSplitTextJa;
using kachakacha::v2::app::SplitLoopSource;
namespace modeling = kachakacha::v2::modeling;
using kachakacha::v2::app::PlanLoopFaces;
using kachakacha::v2::app::MakeLoopEdge;
using kachakacha::v2::app::LoopEdge;
using kachakacha::v2::app::LoopGraph;
using kachakacha::v2::app::FindLoopCycles;
using kachakacha::v2::app::PruneDeadEnds;
using kachakacha::v2::base::EntityId;
using kachakacha::v2::base::Uuid;
using kachakacha::v2::geometry::CurveKind;
using kachakacha::v2::geometry::CurveSegment;
using kachakacha::v2::geometry::Distance;
using kachakacha::v2::geometry::GeometryTolerance;
using kachakacha::v2::geometry::kPi;
using kachakacha::v2::geometry::Vector3;
using kachakacha::v2::modeling::ChainRole;
using kachakacha::v2::modeling::GuideSurfaceMethod;
using kachakacha::v2::modeling::GuideTable;
using kachakacha::v2::modeling::GuideTableSelection;
using kachakacha::v2::test::Require;
using kachakacha::v2::test::RequireEqual;
using kachakacha::v2::test::RequireNear;

namespace {

//! 選択ごとに違う元ワイヤーidが要る(UI-R006)。番号をそのままバイト列にする。
[[nodiscard]] EntityId WireId(std::uint8_t number)
{
    std::array<std::uint8_t, 16> bytes{};
    bytes[15] = number;
    return EntityId(Uuid(bytes));
}

[[nodiscard]] CurveSegment L(Vector3 a, Vector3 b)
{
    const auto made = CurveSegment::MakeLine(a, b);
    Require(made.HasValue(), "fixture line is valid");
    return made.Value();
}

[[nodiscard]] CurveSegment Arc(Vector3 center, Vector3 normal, Vector3 reference, double radius,
    double startRad, double sweepRad)
{
    const auto made =
        CurveSegment::MakeCircularArc(center, normal, reference, radius, startRad, sweepRad);
    Require(made.HasValue(), "fixture arc is valid");
    return made.Value();
}

[[nodiscard]] GuideTableSelection Sel(std::uint8_t id, std::string label, CurveSegment segment)
{
    GuideTableSelection selection;
    selection.sourceWireId = WireId(id);
    selection.label = std::move(label);
    selection.segments = {std::move(segment)};
    return selection;
}

[[nodiscard]] GeometryTolerance MakeTolerance()
{
    GeometryTolerance tolerance;
    tolerance.modelLinearMm = 1e-4;
    tolerance.interactiveJoinMm = 0.01;
    return tolerance;
}

//! 表の1行の並びが、隣どうしの端点でつながる1周の鎖になっているか。
void RequireClosedChain(const std::vector<CurveSegment>& segments, std::string_view label)
{
    Require(!segments.empty(), std::string(label) + ": row has segments");
    for (std::size_t at = 0; at + 1 < segments.size(); ++at) {
        const double gap = Distance(segments[at].EndPoint(), segments[at + 1].StartPoint());
        Require(gap <= 0.01, std::string(label) + ": consecutive segments touch");
    }
    const double wrap = Distance(segments.back().EndPoint(), segments.front().StartPoint());
    Require(wrap <= 0.01, std::string(label) + ": last segment returns to first");
}

//! ある選択番号が、面の一覧の中で何回使われているか(表裏の判定に使う)。
[[nodiscard]] std::map<std::size_t, int> CountUsage(const std::vector<LoopFace>& faces)
{
    std::map<std::size_t, int> counts;
    for (const LoopFace& face : faces) {
        for (const std::size_t selection : face.selections) {
            ++counts[selection];
        }
    }
    return counts;
}

} // namespace

// ---- 1. 立方体のワイヤーフレーム: 平面6枚 ----

KACHA_V2_TEST(loop_faces, cube_wireframe_gives_six_planar_faces)
{
    const Vector3 c000{0, 0, 0};
    const Vector3 c100{1, 0, 0};
    const Vector3 c110{1, 1, 0};
    const Vector3 c010{0, 1, 0};
    const Vector3 c001{0, 0, 1};
    const Vector3 c101{1, 0, 1};
    const Vector3 c111{1, 1, 1};
    const Vector3 c011{0, 1, 1};

    std::vector<GuideTableSelection> selections;
    std::uint8_t id = 0;
    const auto add = [&](Vector3 a, Vector3 b) {
        selections.push_back(Sel(id, "e" + std::to_string(id), L(a, b)));
        ++id;
    };
    // 底面
    add(c000, c100);
    add(c100, c110);
    add(c110, c010);
    add(c010, c000);
    // 天面
    add(c001, c101);
    add(c101, c111);
    add(c111, c011);
    add(c011, c001);
    // 縦
    add(c000, c001);
    add(c100, c101);
    add(c110, c111);
    add(c010, c011);
    Require(selections.size() == 12, "twelve cube edges");

    const auto plan = PlanLoopFaces(selections, MakeTolerance());
    Require(plan.HasValue(), "cube wireframe plans");
    const LoopFacePlan& value = plan.Value();
    RequireEqual(std::to_string(value.faces.size()), "6", "six faces on a cube");
    for (const LoopFace& face : value.faces) {
        Require(face.method == LoopFaceMethod::Planar, "cube face is planar");
        Require(face.selections.size() == 4, "cube face has four edges");
    }
    Require(value.gaps.empty(), "no gaps on a closed cube");
    Require(value.unused.empty(), "no unused edges on a closed cube");
    RequireEqual(value.summaryJa, "平面 6・四辺面 0・境界面 0", "cube summary line");

    const std::map<std::size_t, int> usage = CountUsage(value.faces);
    Require(usage.size() == 12, "all twelve edges used");
    for (const auto& [selection, count] : usage) {
        Require(count == 2, "each cube edge borders exactly two faces");
    }
}

// ---- 2. 四面体: 三角の平面4枚、辺は表裏2枚ずつ ----

KACHA_V2_TEST(loop_faces, tetrahedron_gives_four_triangular_faces)
{
    const Vector3 p0{0, 0, 0};
    const Vector3 p1{2, 0, 0};
    const Vector3 p2{1, 2, 0};
    const Vector3 p3{1, 1, 2};

    std::vector<GuideTableSelection> selections;
    std::uint8_t id = 0;
    const auto add = [&](Vector3 a, Vector3 b) {
        selections.push_back(Sel(id, "e" + std::to_string(id), L(a, b)));
        ++id;
    };
    add(p0, p1);
    add(p0, p2);
    add(p0, p3);
    add(p1, p2);
    add(p1, p3);
    add(p2, p3);

    const GeometryTolerance tolerance = MakeTolerance();
    const auto plan = PlanLoopFaces(selections, tolerance);
    Require(plan.HasValue(), "tetrahedron plans");
    const LoopFacePlan& value = plan.Value();
    RequireEqual(std::to_string(value.faces.size()), "4", "four triangular faces");
    for (const LoopFace& face : value.faces) {
        Require(face.method == LoopFaceMethod::Planar, "tetrahedron face is planar");
        Require(face.selections.size() == 3, "tetrahedron face has three edges");
    }
    const std::map<std::size_t, int> usage = CountUsage(value.faces);
    Require(usage.size() == 6, "all six edges used");
    for (const auto& [selection, count] : usage) {
        Require(count == 2, "each tetrahedron edge borders exactly two faces");
    }

    for (const LoopFace& face : value.faces) {
        const auto table = LoopFaceTable(selections, face, tolerance);
        Require(table.HasValue(), "tetrahedron face makes a table");
        const GuideTable& built = table.Value();
        Require(built.method == GuideSurfaceMethod::PlanarBoundary, "planar table method");
        Require(built.rows.size() == 1, "planar table has one row");
        RequireClosedChain(built.rows.front().segments, "tetrahedron face");
    }
}

// ---- 3. 対角線つきの正方形: 4辺の輪は弦持ちで外れ、三角2枚になる ----

KACHA_V2_TEST(loop_faces, square_with_diagonal_gives_two_triangles_not_the_square)
{
    const Vector3 a{0, 0, 0};
    const Vector3 b{2, 0, 0};
    const Vector3 c{2, 2, 0};
    const Vector3 d{0, 2, 0};

    std::vector<GuideTableSelection> selections;
    selections.push_back(Sel(0, "ab", L(a, b)));
    selections.push_back(Sel(1, "bc", L(b, c)));
    selections.push_back(Sel(2, "cd", L(c, d)));
    selections.push_back(Sel(3, "da", L(d, a)));
    selections.push_back(Sel(4, "ac", L(a, c)));   // 対角線

    const auto plan = PlanLoopFaces(selections, MakeTolerance());
    Require(plan.HasValue(), "square with diagonal plans");
    const LoopFacePlan& value = plan.Value();
    RequireEqual(std::to_string(value.faces.size()), "2", "two triangular faces, not the square");
    for (const LoopFace& face : value.faces) {
        Require(face.method == LoopFaceMethod::Planar, "triangle face is planar");
        Require(face.selections.size() == 3, "triangle face has three edges");
    }
    Require(value.unused.empty(), "every line is used by some triangle");
    const std::map<std::size_t, int> usage = CountUsage(value.faces);
    Require(usage.at(4) == 2, "the diagonal borders both triangles");
}

// ---- 4. 鞍形の四辺: 平らでないので四辺面(Coons) ----

KACHA_V2_TEST(loop_faces, saddle_quad_gives_four_edge_patch)
{
    const Vector3 a{0, 0, 0};
    const Vector3 b{2, 0, 1};
    const Vector3 c{2, 2, 0};
    const Vector3 d{0, 2, 1};

    std::vector<GuideTableSelection> selections;
    selections.push_back(Sel(0, "ab", L(a, b)));
    selections.push_back(Sel(1, "bc", L(b, c)));
    selections.push_back(Sel(2, "cd", L(c, d)));
    selections.push_back(Sel(3, "da", L(d, a)));

    const GeometryTolerance tolerance = MakeTolerance();
    const auto plan = PlanLoopFaces(selections, tolerance);
    Require(plan.HasValue(), "saddle quad plans");
    const LoopFacePlan& value = plan.Value();
    RequireEqual(std::to_string(value.faces.size()), "1", "one face for the saddle quad");
    const LoopFace& face = value.faces.front();
    Require(face.method == LoopFaceMethod::FourEdge, "saddle quad is a four-edge patch");
    RequireNear(face.planeDeviationMm, 0.5, 1e-6, "saddle plane deviation");

    const auto table = LoopFaceTable(selections, face, tolerance);
    Require(table.HasValue(), "saddle quad makes a table");
    const GuideTable& built = table.Value();
    Require(built.method == GuideSurfaceMethod::FourEdgePatch, "four-edge patch method");
    Require(built.rows.size() == 4, "four rows, one per edge");
    for (const auto& row : built.rows) {
        Require(row.role == ChainRole::BoundarySide, "four-edge row role is BoundarySide");
    }
}

// ---- 5. 一頂点が持ち上がった五角形: 境界面(近似) ----

KACHA_V2_TEST(loop_faces, lifted_pentagon_gives_boundary_fill)
{
    const Vector3 a{0, 0, 0};
    const Vector3 b{2, 0, 0};
    const Vector3 c{3, 2, 0};
    const Vector3 d{1, 3, 1};   // 持ち上げた頂点
    const Vector3 e{-1, 2, 0};

    std::vector<GuideTableSelection> selections;
    selections.push_back(Sel(0, "ab", L(a, b)));
    selections.push_back(Sel(1, "bc", L(b, c)));
    selections.push_back(Sel(2, "cd", L(c, d)));
    selections.push_back(Sel(3, "de", L(d, e)));
    selections.push_back(Sel(4, "ea", L(e, a)));

    const GeometryTolerance tolerance = MakeTolerance();
    const auto plan = PlanLoopFaces(selections, tolerance);
    Require(plan.HasValue(), "lifted pentagon plans");
    const LoopFacePlan& value = plan.Value();
    RequireEqual(std::to_string(value.faces.size()), "1", "one face for the pentagon");
    const LoopFace& face = value.faces.front();
    Require(face.method == LoopFaceMethod::BoundaryFill, "non-planar 5-edge loop is boundary fill");
    RequireEqual(LoopFaceMethodLabelJa(LoopFaceMethod::BoundaryFill), "境界面(近似)",
        "boundary fill label");

    const auto table = LoopFaceTable(selections, face, tolerance);
    Require(table.HasValue(), "pentagon makes a table");
    const GuideTable& built = table.Value();
    Require(built.method == GuideSurfaceMethod::BoundaryFill, "boundary fill method");
    Require(built.rows.size() == 5, "five rows, one per edge");
    for (const auto& row : built.rows) {
        Require(row.role == ChainRole::BoundarySide, "boundary fill row role is BoundarySide");
    }
}

// ---- 6. 半月(直線+半円): 2辺の輪も面になる ----

KACHA_V2_TEST(loop_faces, half_moon_two_edge_cycle_is_a_face)
{
    const Vector3 left{-5, 0, 0};
    const Vector3 right{5, 0, 0};
    std::vector<GuideTableSelection> selections;
    selections.push_back(Sel(0, "chord", L(left, right)));
    selections.push_back(
        Sel(1, "arc", Arc(Vector3{0, 0, 0}, Vector3{0, 0, 1}, Vector3{1, 0, 0}, 5.0, 0.0, kPi)));

    const auto plan = PlanLoopFaces(selections, MakeTolerance());
    Require(plan.HasValue(), "half moon plans");
    const LoopFacePlan& value = plan.Value();
    RequireEqual(std::to_string(value.faces.size()), "1", "one face for the half moon");
    const LoopFace& face = value.faces.front();
    Require(face.method == LoopFaceMethod::Planar, "half moon face is planar");
    Require(face.selections.size() == 2, "half moon face has two selections");
}

// ---- 7. ずれ(直線どうし): 見つけて、寄せて、面になる ----

KACHA_V2_TEST(loop_faces, gap_between_two_lines_is_found_and_closed)
{
    const Vector3 p0{0, 0, 0};
    const Vector3 p1{2, 0, 0};
    const Vector3 p2{1, 2, 0};
    const Vector3 p2b{1, 2, 0.3};   // rの始点は0.3mm離れている

    std::vector<GuideTableSelection> selections;
    selections.push_back(Sel(0, "p", L(p0, p1)));
    selections.push_back(Sel(1, "q", L(p1, p2)));
    selections.push_back(Sel(2, "r", L(p2b, p0)));
    constexpr std::size_t qIndex = 1;
    constexpr std::size_t rIndex = 2;

    const GeometryTolerance tolerance = MakeTolerance();
    const auto plan = PlanLoopFaces(selections, tolerance);
    Require(plan.HasValue(), "gap plan succeeds because a gap was found");
    const LoopFacePlan& value = plan.Value();
    Require(value.faces.empty(), "no closed loop yet");
    Require(value.gaps.size() == 1, "exactly one gap");
    Require(value.unused.size() == 3, "all three lines are unused (no face yet)");

    const LoopGap& gap = value.gaps.front();
    const bool firstIsQ = gap.firstSelection == qIndex;
    const bool firstIsR = gap.firstSelection == rIndex;
    Require(firstIsQ || firstIsR, "gap's first side is q or r");
    const bool matchedPair = (firstIsQ && gap.secondSelection == rIndex)
        || (firstIsR && gap.secondSelection == qIndex);
    Require(matchedPair, "gap is exactly between q and r");
    // qのその端はatEnd、rのその端はatEndでない側。
    const bool qAtEnd = firstIsQ ? gap.firstAtEnd : gap.secondAtEnd;
    const bool rAtEnd = firstIsQ ? gap.secondAtEnd : gap.firstAtEnd;
    Require(qAtEnd, "q's far end is its end point");
    Require(!rAtEnd, "r's far end is its start point");
    RequireNear(gap.distanceMm, 0.3, 1e-9, "gap distance is 0.3mm");
    Require(gap.movable, "both sides are straight lines, so it is movable");

    const std::string text = LoopGapTextJa(selections, gap);
    Require(text.find("0.300 mm") != std::string::npos, "gap text mentions 0.300 mm");

    const auto fix = CloseLoopGap(selections, gap);
    Require(fix.HasValue(), "closing the gap succeeds");
    const auto& fixed = fix.Value();
    RequireNear(fixed.movedMm, 0.15, 1e-9, "both lines move half the gap");
    Require(fixed.first.has_value(), "first line moved");
    Require(fixed.second.has_value(), "second line moved");
    const Vector3 midpoint{1.0, 2.0, 0.15};
    const Vector3 firstPoint =
        gap.firstAtEnd ? fixed.first->EndPoint() : fixed.first->StartPoint();
    const Vector3 secondPoint =
        gap.secondAtEnd ? fixed.second->EndPoint() : fixed.second->StartPoint();
    RequireNear(Distance(firstPoint, midpoint), 0.0, 1e-9, "first line moved to the midpoint");
    RequireNear(Distance(secondPoint, midpoint), 0.0, 1e-9, "second line moved to the midpoint");

    // 直した線を入れ直して、面になることを確かめる。
    std::vector<GuideTableSelection> fixedSelections = selections;
    fixedSelections[gap.firstSelection].segments = {fixed.first.value()};
    fixedSelections[gap.secondSelection].segments = {fixed.second.value()};
    const auto replanned = PlanLoopFaces(fixedSelections, tolerance);
    Require(replanned.HasValue(), "replanning after the fix succeeds");
    const LoopFacePlan& replan = replanned.Value();
    RequireEqual(std::to_string(replan.faces.size()), "1", "one face after closing the gap");
    Require(replan.faces.front().method == LoopFaceMethod::Planar, "closed loop is planar");
    Require(replan.gaps.empty(), "no gaps remain after the fix");
}

// ---- 8. ずれ(片方が円弧): 直線だけが動く ----

KACHA_V2_TEST(loop_faces, gap_between_arc_and_line_moves_only_the_line)
{
    const CurveSegment arc =
        Arc(Vector3{0, 0, 0}, Vector3{0, 0, 1}, Vector3{1, 0, 0}, 5.0, 0.0, kPi / 2.0);
    RequireNear(Distance(arc.StartPoint(), Vector3{5, 0, 0}), 0.0, 1e-9, "arc starts at (5,0,0)");
    RequireNear(Distance(arc.EndPoint(), Vector3{0, 5, 0}), 0.0, 1e-9, "arc ends at (0,5,0)");
    const CurveSegment line = L(Vector3{0, 5.2, 0}, Vector3{5, 0, 0});

    std::vector<GuideTableSelection> selections;
    selections.push_back(Sel(0, "arc", arc));
    selections.push_back(Sel(1, "line", line));
    constexpr std::size_t arcIndex = 0;
    constexpr std::size_t lineIndex = 1;

    const auto plan = PlanLoopFaces(selections, MakeTolerance());
    Require(plan.HasValue(), "arc/line gap plan succeeds");
    const LoopFacePlan& value = plan.Value();
    Require(value.faces.empty(), "no loop closes (both edges are dead ends)");
    Require(value.gaps.size() == 1, "exactly one gap");
    const LoopGap& gap = value.gaps.front();
    const bool firstIsArc = gap.firstSelection == arcIndex;
    const bool matchedPair = (firstIsArc && gap.secondSelection == lineIndex)
        || (gap.firstSelection == lineIndex && gap.secondSelection == arcIndex);
    Require(matchedPair, "gap is between the arc and the line");
    RequireNear(gap.distanceMm, 0.2, 1e-9, "gap distance is 0.2mm");
    Require(gap.movable, "the line side makes it movable");

    const auto fix = CloseLoopGap(selections, gap);
    Require(fix.HasValue(), "closing the arc/line gap succeeds");
    const auto& fixed = fix.Value();
    RequireNear(fixed.movedMm, 0.2, 1e-9, "the whole gap is closed by moving the line");
    if (firstIsArc) {
        Require(!fixed.first.has_value(), "the arc side is not moved");
        Require(fixed.second.has_value(), "the line side is moved");
        const Vector3 point =
            gap.secondAtEnd ? fixed.second->EndPoint() : fixed.second->StartPoint();
        RequireNear(Distance(point, Vector3{0, 5, 0}), 0.0, 1e-9, "line moved to the arc's end");
    } else {
        Require(!fixed.second.has_value(), "the arc side is not moved");
        Require(fixed.first.has_value(), "the line side is moved");
        const Vector3 point = gap.firstAtEnd ? fixed.first->EndPoint() : fixed.first->StartPoint();
        RequireNear(Distance(point, Vector3{0, 5, 0}), 0.0, 1e-9, "line moved to the arc's end");
    }
}

// ---- 9. ずれ(両方が円弧): 寄せられない ----

KACHA_V2_TEST(loop_faces, gap_between_two_arcs_cannot_be_closed)
{
    const CurveSegment arc1 =
        Arc(Vector3{0, 0, 0}, Vector3{0, 0, 1}, Vector3{1, 0, 0}, 1.0, 0.0, kPi / 2.0);
    RequireNear(Distance(arc1.EndPoint(), Vector3{0, 1, 0}), 0.0, 1e-9, "arc1 ends at (0,1,0)");
    // arc2の始点を、arc1の終点から0.2mmだけ離す。arc2のもう一方の端は遠くへ逃がす。
    const CurveSegment arc2 =
        Arc(Vector3{-1, 1.2, 0}, Vector3{0, 0, 1}, Vector3{1, 0, 0}, 1.0, 0.0, kPi / 2.0);
    RequireNear(Distance(arc2.StartPoint(), Vector3{0, 1.2, 0}), 0.0, 1e-9,
        "arc2 starts at (0,1.2,0)");

    std::vector<GuideTableSelection> selections;
    selections.push_back(Sel(0, "arc1", arc1));
    selections.push_back(Sel(1, "arc2", arc2));

    const auto plan = PlanLoopFaces(selections, MakeTolerance());
    Require(plan.HasValue(), "two-arc gap plan succeeds");
    const LoopFacePlan& value = plan.Value();
    Require(value.faces.empty(), "no loop closes");
    Require(value.gaps.size() == 1, "exactly one gap");
    const LoopGap& gap = value.gaps.front();
    RequireNear(gap.distanceMm, 0.2, 1e-9, "gap distance is 0.2mm");
    Require(!gap.movable, "neither side is a straight line");

    const auto fix = CloseLoopGap(selections, gap);
    Require(!fix.HasValue(), "closing an arc/arc gap is refused");
    RequireEqual(fix.Diagnostics().front().code, "GEO-E011", "refusal code is GEO-E011");

    const std::string text = LoopGapTextJa(selections, gap);
    Require(text.find("寄せられません") != std::string::npos, "gap text says it cannot be closed");
}

// ---- 10. 断りの入り口: 空・輪もずれも無い・線が多すぎる ----

KACHA_V2_TEST(loop_faces, empty_selection_is_refused)
{
    const std::vector<GuideTableSelection> selections;
    const auto plan = PlanLoopFaces(selections, MakeTolerance());
    Require(!plan.HasValue(), "empty selection is refused");
    RequireEqual(plan.Diagnostics().front().code, "UI-R004", "no-input code is UI-R004");
}

// 輪も無くずれも無い開いた線が並んでいれば、ロフト(断面の並び)として提案する(2026-09-23 拡張)。
KACHA_V2_TEST(loop_faces, two_unrelated_open_lines_become_a_loft)
{
    std::vector<GuideTableSelection> selections;
    selections.push_back(Sel(0, "far1", L(Vector3{0, 0, 0}, Vector3{1, 0, 0})));
    selections.push_back(Sel(1, "far2", L(Vector3{100, 100, 0}, Vector3{101, 100, 0})));
    const auto plan = PlanLoopFaces(selections, MakeTolerance());
    Require(plan.HasValue(), "two open lines are offered as a loft");
    RequireEqual(std::to_string(plan.Value().faces.size()), "1", "one loft face");
    Require(plan.Value().faces.front().method == LoopFaceMethod::Loft, "method is Loft");
    RequireEqual(std::to_string(plan.Value().faces.front().selections.size()), "2",
        "both lines are sections");
    const auto table = LoopFaceTable(selections, plan.Value().faces.front(), MakeTolerance());
    Require(table.HasValue(), "the loft table is built");
    Require(table.Value().method == modeling::GuideSurfaceMethod::RuledSections,
        "two sections make a ruled surface");
    RequireEqual(std::to_string(table.Value().rows.size()), "2", "two section rows");
}

// 線が触れ合っている(輪にならない T 字だけ)なら、ロフトにはしない。
KACHA_V2_TEST(loop_faces, touching_lines_without_a_loop_are_refused)
{
    std::vector<GuideTableSelection> selections;
    selections.push_back(Sel(0, "a", L(Vector3{0, 0, 0}, Vector3{10, 0, 0})));
    selections.push_back(Sel(1, "b", L(Vector3{10, 0, 0}, Vector3{10, 10, 0})));
    const auto plan = PlanLoopFaces(selections, MakeTolerance());
    Require(!plan.HasValue(), "an open L shape is refused");
    RequireEqual(plan.Diagnostics().front().code, "UI-R011", "no-loop code is UI-R011");
}

// T 字: 線の端が別の線の途中に乗っていれば、その線を分けた片で輪を探す。
KACHA_V2_TEST(loop_faces, a_line_ending_on_the_middle_of_another_splits_it)
{
    // 三角 (0,0)-(10,0)-(5,8) の底辺の真ん中 (5,0) へ、頂点から線を下ろす。
    std::vector<GuideTableSelection> selections;
    selections.push_back(Sel(0, "base", L(Vector3{0, 0, 0}, Vector3{10, 0, 0})));
    selections.push_back(Sel(1, "right", L(Vector3{10, 0, 0}, Vector3{5, 8, 0})));
    selections.push_back(Sel(2, "left", L(Vector3{5, 8, 0}, Vector3{0, 0, 0})));
    selections.push_back(Sel(3, "drop", L(Vector3{5, 8, 0}, Vector3{5, 0, 0})));
    const auto plan = PlanLoopFaces(selections, MakeTolerance());
    Require(plan.HasValue(), "the plan is made");
    RequireEqual(std::to_string(plan.Value().splits.size()), "1", "one split");
    RequireEqual(std::to_string(plan.Value().splits.front().source), "0", "the base is split");
    RequireNear(plan.Value().splits.front().parameters.front(), 0.5, 1.0e-9, "at its middle");
    RequireEqual(std::to_string(plan.Value().faces.size()), "2", "two triangles");
    Require(plan.Value().pieces.size() == 6, "4 originals + 2 pieces");
    Require(plan.Value().pieces[0].split, "the base is marked split");
    Require(plan.Value().pieces[4].part && plan.Value().pieces[5].part, "the two pieces are parts");
    Require(LoopSplitTextJa(selections, plan.Value().splits.front()).find("途中に乗って")
            != std::string::npos,
        "the split sentence names the junction");
    // 片の名前。
    RequireEqual(LoopPieceLabelJa(selections, plan.Value(), 4), std::string("base(片 1)"), "piece 1 label");
    // 実際に分けると 2 本の線になる。
    const auto parts = SplitLoopSource(selections, plan.Value().splits.front());
    Require(parts.HasValue(), "the base is split into parts");
    RequireEqual(std::to_string(parts.Value().size()), "2", "two parts");
    RequireNear(Distance(parts.Value()[0].back().EndPoint(), Vector3{5, 0, 0}), 0.0, 1.0e-9,
        "the first part ends at the junction");
    // 表は、片が分けられる前(番号が selections の外)では作れない(UI-R013)。
    const auto table = LoopFaceTable(selections, plan.Value().faces.front(), MakeTolerance());
    Require(!table.HasValue(), "the table waits for the split");
    RequireEqual(table.Diagnostics().front().code, "UI-R013", "split-pending code");
}

KACHA_V2_TEST(loop_faces, spline_boundary_preserves_geometry_at_two_junctions)
{
    const auto spline = CurveSegment::MakeCubicBSpline({{-2, 0, 0}, {0, 0, 0}, {3, -1, 0},
        {7, -1, 0}, {10, 0, 0}, {12, 0, 0}}).Value();
    const auto start = spline.StartPoint();
    const auto end = spline.EndPoint();
    const Vector3 upperStart{start.x, 8, 0};
    const Vector3 upperEnd{end.x, 8, 0};
    std::vector<GuideTableSelection> selections{
        Sel(1, "spline", spline), Sel(2, "right", L(end, upperEnd)),
        Sel(3, "upper", L(upperEnd, upperStart)), Sel(4, "left", L(upperStart, start))};
    constexpr std::array<double, 4> parameters{0.0, 0.23, 0.76, 1.0};
    for (std::size_t i = 1; i + 1 < parameters.size(); ++i) {
        const auto point = spline.Evaluate(parameters[i]);
        selections.push_back(Sel(static_cast<std::uint8_t>(4 + i), "divider", L(point, {point.x, 8, 0})));
    }

    const auto plan = PlanLoopFaces(selections, MakeTolerance());
    Require(plan.HasValue(), plan.FirstSummaryJa());
    Require(plan.Value().faces.size() == 3, "two dividers create three adjacent regions");
    const auto split = std::find_if(plan.Value().splits.begin(), plan.Value().splits.end(),
        [](const auto& item) { return item.source == 0; });
    Require(split != plan.Value().splits.end(), "the spline is split at the dividers");
    const auto parts = SplitLoopSource(selections, *split);
    Require(parts.HasValue() && parts.Value().size() == 3, "three continuous spline ranges");
    for (std::size_t i = 0; i < parts.Value().size(); ++i) {
        const auto& chain = parts.Value()[i];
        RequireNear(Distance(chain.front().StartPoint(), spline.Evaluate(parameters[i])), 0, 1e-8, "range start");
        RequireNear(Distance(chain.back().EndPoint(), spline.Evaluate(parameters[i + 1])), 0, 1e-8, "range end");
        for (const auto& curve : chain) {
            Require(curve.Kind() == CurveKind::CubicBezier || curve.Kind() == CurveKind::CubicBSpline,
                "each range stays cubic");
            for (double t : {0.0, 0.25, 0.5, 0.75, 1.0}) {
                RequireNear(spline.ClosestPoint(curve.Evaluate(t)).distance, 0, 1e-8, "original cubic geometry");
            }
        }
    }
}

// 円の途中に 2 本の線の端が乗る(円を 2 か所で分ける)。
KACHA_V2_TEST(loop_faces, a_circle_is_split_where_two_lines_land_on_it)
{
    std::vector<GuideTableSelection> selections;
    GuideTableSelection circle = Sel(0, "circle", L(Vector3{0, 0, 0}, Vector3{1, 0, 0}));
    circle.segments = {CurveSegment::MakeCircle(Vector3{0, 0, 0}, Vector3{0, 0, 1}, Vector3{1, 0, 0}, 5.0).Value()};
    selections.push_back(circle);
    selections.push_back(Sel(1, "spoke1", L(Vector3{0, 0, 0}, Vector3{5, 0, 0})));
    selections.push_back(Sel(2, "spoke2", L(Vector3{0, 0, 0}, Vector3{0, 5, 0})));
    const auto plan = PlanLoopFaces(selections, MakeTolerance());
    Require(plan.HasValue(), "the plan is made");
    RequireEqual(std::to_string(plan.Value().splits.size()), "1", "the circle is split once (2 places)");
    RequireEqual(std::to_string(plan.Value().splits.front().parameters.size()), "2", "two places");
    const auto parts = SplitLoopSource(selections, plan.Value().splits.front());
    Require(parts.HasValue(), "the circle is split into arcs");
    RequireEqual(std::to_string(parts.Value().size()), "2", "two arcs");
    // 2 枚: 扇(spoke1, 円弧の短い方, spoke2)と、残り。
    RequireEqual(std::to_string(plan.Value().faces.size()), "2", "two faces");
}

KACHA_V2_TEST(loop_faces, too_many_disconnected_lines_are_refused)
{
    std::vector<GuideTableSelection> selections;
    for (int index = 0; index < 25; ++index) {
        const double base = static_cast<double>(index) * 100.0;
        selections.push_back(Sel(static_cast<std::uint8_t>(index), "l" + std::to_string(index),
            L(Vector3{base, 0, 0}, Vector3{base + 1.0, 0, 0})));
    }
    Require(selections.size() == 25, "twenty-five lines");
    const auto plan = PlanLoopFaces(selections, MakeTolerance());
    Require(!plan.HasValue(), "too many lines are refused");
    RequireEqual(plan.Diagnostics().front().code, "UI-R012", "too-many code is UI-R012");
}

// ---- 11. LoopGraph そのもの ----

KACHA_V2_TEST(loop_graph, node_of_merges_within_tolerance_and_counts_distinct)
{
    LoopGraph graph(0.01);
    const std::size_t a = graph.NodeOf(Vector3{0, 0, 0});
    const std::size_t aAgain = graph.NodeOf(Vector3{0, 0, 0.005});   // 許容差の内側
    const std::size_t b = graph.NodeOf(Vector3{0, 0, 1});            // 許容差の外側
    Require(a == aAgain, "points within tolerance share a node");
    Require(a != b, "points outside tolerance get different nodes");
    Require(graph.NodeCount() == 2, "two distinct nodes were created");
}

KACHA_V2_TEST(loop_graph, find_loop_cycles_finds_the_triangle)
{
    LoopGraph graph(0.01);
    const Vector3 a{0, 0, 0};
    const Vector3 b{2, 0, 0};
    const Vector3 c{1, 2, 0};
    std::vector<LoopEdge> edges;
    edges.push_back(MakeLoopEdge(0, {L(a, b)}, graph));
    edges.push_back(MakeLoopEdge(1, {L(b, c)}, graph));
    edges.push_back(MakeLoopEdge(2, {L(c, a)}, graph));

    const auto cycles = FindLoopCycles(edges);
    Require(!cycles.empty(), "at least one cycle is found");
    const bool hasTriangle = std::any_of(cycles.begin(), cycles.end(),
        [](const auto& cycle) { return cycle.edges.size() == 3; });
    Require(hasTriangle, "one of the cycles has exactly three edges");
}

KACHA_V2_TEST(loop_graph, prune_dead_ends_marks_only_the_dangling_edge)
{
    LoopGraph graph(0.01);
    const Vector3 a{0, 0, 0};
    const Vector3 b{2, 0, 0};
    const Vector3 c{1, 2, 0};
    const Vector3 dangling{1, 5, 0};
    std::vector<LoopEdge> edges;
    edges.push_back(MakeLoopEdge(0, {L(a, b)}, graph));
    edges.push_back(MakeLoopEdge(1, {L(b, c)}, graph));
    edges.push_back(MakeLoopEdge(2, {L(c, a)}, graph));
    edges.push_back(MakeLoopEdge(3, {L(c, dangling)}, graph));   // 行き止まり

    PruneDeadEnds(edges, graph.NodeCount());
    Require(edges[0].alive, "triangle edge 0 survives");
    Require(edges[1].alive, "triangle edge 1 survives");
    Require(edges[2].alive, "triangle edge 2 survives");
    Require(!edges[3].alive, "the dangling edge is pruned");
}

// ---- 辺の隣(連続の相手): 同じ計画の輪どうし / すでにある面の縁 ----

KACHA_V2_TEST(loop_faces, shared_line_makes_the_two_loops_each_others_neighbor)
{
    const Vector3 a{0, 0, 0};
    const Vector3 b{2, 0, 0};
    const Vector3 c{2, 2, 0};
    const Vector3 d{0, 2, 0};
    std::vector<GuideTableSelection> selections;
    selections.push_back(Sel(0, "ab", L(a, b)));
    selections.push_back(Sel(1, "bc", L(b, c)));
    selections.push_back(Sel(2, "cd", L(c, d)));
    selections.push_back(Sel(3, "da", L(d, a)));
    selections.push_back(Sel(4, "ac", L(a, c)));
    const auto plan = PlanLoopFaces(selections, MakeTolerance());
    Require(plan.HasValue(), "plans");
    const LoopFacePlan& value = plan.Value();
    RequireEqual(std::to_string(value.faces.size()), "2", "two triangles");
    for (std::size_t f = 0; f < 2; ++f) {
        const LoopFace& face = value.faces[f];
        RequireEqual(std::to_string(face.edges.size()), "3", "one edge entry per side");
        int shared = 0;
        for (std::size_t e = 0; e < face.selections.size(); ++e) {
            if (face.selections[e] == 4) {
                Require(face.edges[e].neighborFace.has_value()
                        && *face.edges[e].neighborFace == 1 - f,
                    "the diagonal's neighbor is the other triangle");
                Require(!face.edges[e].neighborSurface.has_value(), "no existing surface there");
                ++shared;
            } else {
                Require(!face.edges[e].neighborFace.has_value(), "outer sides have no neighbor");
            }
        }
        RequireEqual(std::to_string(shared), "1", "exactly one shared edge");
    }
}

KACHA_V2_TEST(loop_faces, an_edge_on_an_existing_surface_boundary_names_that_surface)
{
    const Vector3 a{0, 0, 0};
    const Vector3 b{2, 0, 0};
    const Vector3 c{2, 2, 1};
    const Vector3 d{0, 2, 1};
    std::vector<GuideTableSelection> selections;
    selections.push_back(Sel(0, "ab", L(a, b)));
    selections.push_back(Sel(1, "bc", L(b, c)));
    selections.push_back(Sel(2, "cd", L(c, d)));
    selections.push_back(Sel(3, "da", L(d, a)));
    // すでにある面の縁(核の折れ線): ab に重なる。
    std::vector<kachakacha::v2::app::LoopNeighborCurve> neighbors;
    kachakacha::v2::app::LoopNeighborCurve curve;
    curve.surface = WireId(90);
    curve.polyline = {Vector3{0, 0, 0}, Vector3{1, 0, 0}, Vector3{2, 0, 0}};
    neighbors.push_back(curve);
    const auto plan = PlanLoopFaces(selections, MakeTolerance(), neighbors);
    Require(plan.HasValue(), "plans");
    const LoopFace& face = plan.Value().faces.front();
    Require(face.method == LoopFaceMethod::Planar || face.method == LoopFaceMethod::FourEdge, "a quad");
    int named = 0;
    for (std::size_t e = 0; e < face.selections.size(); ++e) {
        if (face.selections[e] == 0) {
            Require(face.edges[e].neighborSurface.has_value()
                    && *face.edges[e].neighborSurface == WireId(90),
                "ab lies on the existing surface's boundary");
            ++named;
        } else {
            Require(!face.edges[e].neighborSurface.has_value(), "other sides touch no surface");
        }
    }
    RequireEqual(std::to_string(named), "1", "exactly one edge names the surface");
    Require(kachakacha::v2::app::LoopFaceEdgeTextJa(face.edges[0], "面 3").find("面 3") != std::string::npos
            || kachakacha::v2::app::LoopFaceEdgeTextJa(face.edges[0], "面 3") == "隣なし",
        "edge text is one of the known forms");
}

KACHA_V2_TEST(loop_faces, continuity_reaches_the_table_only_with_a_support_surface)
{
    const Vector3 a{0, 0, 0};
    const Vector3 b{2, 0, 1};
    const Vector3 c{2, 2, 0};
    const Vector3 d{0, 2, 1};
    std::vector<GuideTableSelection> selections;
    selections.push_back(Sel(0, "ab", L(a, b)));
    selections.push_back(Sel(1, "bc", L(b, c)));
    selections.push_back(Sel(2, "cd", L(c, d)));
    selections.push_back(Sel(3, "da", L(d, a)));
    const auto plan = PlanLoopFaces(selections, MakeTolerance());
    Require(plan.HasValue(), "plans");
    const LoopFace& face = plan.Value().faces.front();
    Require(face.method == LoopFaceMethod::FourEdge, "saddle quad is a four-edge patch");
    using kachakacha::v2::modeling::SurfaceContinuity;
    std::vector<SurfaceContinuity> continuity(4, SurfaceContinuity::G1);
    std::vector<EntityId> supports(4);
    supports[1] = WireId(90);   // 2 番目の辺だけ支持面がある
    const auto table = LoopFaceTable(selections, face, MakeTolerance(), continuity, supports);
    Require(table.HasValue(), "table builds");
    RequireEqual(std::to_string(table.Value().rows.size()), "4", "four boundary rows");
    for (std::size_t r = 0; r < 4; ++r) {
        const auto& row = table.Value().rows[r];
        if (r == 1) {
            Require(row.continuity == SurfaceContinuity::G1 && row.supportSurfaceId == WireId(90),
                "the supported edge keeps G1 and its support");
        } else {
            Require(row.continuity == SurfaceContinuity::G0 && row.supportSurfaceId.IsNil(),
                "an edge without a support stays G0 (never silently G1)");
        }
    }
    // 平面の輪には連続を付けない(表は外形 1 行のまま)。
    const auto planar = LoopFaceTable(selections, face, MakeTolerance());
    Require(planar.HasValue() && planar.Value().rows[1].continuity == SurfaceContinuity::G0,
        "without continuity input every row is G0");
}

// ---- 側(角で束ねた辺): 裾が 2 本の直線に割れていても 4 辺 = 四辺面 ----

KACHA_V2_TEST(loop_faces, a_gently_bent_bottom_counts_as_one_side_so_five_lines_are_a_four_edge_patch)
{
    // 前頭部の区画(2026-09-24 オーナー報告): 側面の円弧の代わりに折れた線でも同じ。
    // 上辺(高い)・右辺・裾 2 本(170° で折れる)・左辺 = 線 5 本、角 4 つ。
    const Vector3 a{0, 0, 0};
    const Vector3 b{0, 0, 30};      // 左辺は縦
    const Vector3 c{60, 0, 30};     // 上辺
    const Vector3 d{60, 0, 0};      // 右辺は縦
    const Vector3 m{30, 5, 0};      // 裾の折れ点(少し y へ)。170° 程度の折れ
    std::vector<GuideTableSelection> selections;
    selections.push_back(Sel(0, "左", L(a, b)));
    selections.push_back(Sel(1, "上", L(b, c)));
    selections.push_back(Sel(2, "右", L(c, d)));
    selections.push_back(Sel(3, "裾1", L(d, m)));
    selections.push_back(Sel(4, "裾2", L(m, a)));
    const auto plan = PlanLoopFaces(selections, MakeTolerance());
    Require(plan.HasValue(), "five lines plan");
    RequireEqual(std::to_string(plan.Value().faces.size()), "1", "one loop");
    const LoopFace& face = plan.Value().faces.front();
    RequireEqual(std::to_string(face.selections.size()), "5", "five edges");
    RequireEqual(std::to_string(face.sideCount), "4", "but four sides (the bottom bend is not a corner)");
    Require(face.method == LoopFaceMethod::FourEdge, "so it is a four-edge patch, not a boundary fill");
    // 裾 1 と裾 2 は同じ側。
    std::size_t bottomSide = 99;
    for (std::size_t e = 0; e < face.selections.size(); ++e) {
        if (face.selections[e] == 3) { bottomSide = face.sideOf[e]; }
    }
    for (std::size_t e = 0; e < face.selections.size(); ++e) {
        if (face.selections[e] == 4) {
            RequireEqual(std::to_string(face.sideOf[e]), std::to_string(bottomSide), "both hem lines share a side");
        }
    }
    const auto table = LoopFaceTable(selections, face, MakeTolerance());
    Require(table.HasValue(), "four-edge table builds");
    RequireEqual(std::to_string(table.Value().rows.size()), "4", "four boundary rows (the hem is one row)");
    Require(table.Value().method == GuideSurfaceMethod::FourEdgePatch, "method is FourEdgePatch");
    int twoLineRows = 0;
    for (const auto& row : table.Value().rows) {
        if (row.sourceWireIds.size() == 2) { ++twoLineRows; }
    }
    RequireEqual(std::to_string(twoLineRows), "1", "exactly one row holds the two hem lines");
    Require(kachakacha::v2::app::LoopFaceMethodChoices(face.sideCount, false, false).front() == LoopFaceMethod::FourEdge,
        "choices offer four-edge first");
}

KACHA_V2_TEST(loop_faces, a_sharp_bend_is_a_corner_so_five_lines_stay_five_sides)
{
    const Vector3 a{0, 0, 0};
    const Vector3 b{0, 0, 30};
    const Vector3 c{60, 0, 30};
    const Vector3 d{60, 0, 0};
    const Vector3 m{30, 25, 0};     // 裾が大きく折れる(角)
    std::vector<GuideTableSelection> selections;
    selections.push_back(Sel(0, "左", L(a, b)));
    selections.push_back(Sel(1, "上", L(b, c)));
    selections.push_back(Sel(2, "右", L(c, d)));
    selections.push_back(Sel(3, "裾1", L(d, m)));
    selections.push_back(Sel(4, "裾2", L(m, a)));
    const auto plan = PlanLoopFaces(selections, MakeTolerance());
    Require(plan.HasValue(), "plans");
    const LoopFace& face = plan.Value().faces.front();
    RequireEqual(std::to_string(face.sideCount), "5", "a real corner keeps five sides");
    Require(face.method == LoopFaceMethod::BoundaryFill, "five sides fall back to boundary fill");
}

//! オーナーの atama.kcd2(2026-09-24「全然作れない」): 裾の円弧 3 本(z = 0)+ 断面の直線 4 本
//! (y = 0)+ 真ん中の肋の円弧(x = 0、裾の大円弧の途中に T 字で乗る)。線を引いた向きはそのまま。
//! PC では側 3 の行に 2 本目の円弧を足すところで UI-R005(2.449 mm = 裾の円弧の弦)が出て
//! 1 枚も作れなかった: 側の最初の辺を逆向きにたどるとき、行が線の向きのままだった。
[[nodiscard]] std::vector<GuideTableSelection> AtamaWires()
{
    std::vector<GuideTableSelection> wires;
    wires.push_back(Sel(0, "円弧", Arc({0, -8.65115876, 0}, {0, 0, -1},
        {-0.313868727, 0.949466388, 0}, 11.1511588, 0.0, 0.638529871)));   // 裾の大円弧
    wires.push_back(Sel(1, "円 1", Arc({-3, 0, 0}, {0, 0, 1}, {1, 0, 0}, 2.0, 1.82347658, 1.31811607)));
    wires.push_back(Sel(2, "円 2", Arc({3, 0, 0}, {0, 0, 1}, {1, 0, 0}, 2.0, 0.0, 1.31811607)));
    wires.push_back(Sel(3, "直線 1", L({5, 0, 0}, {3, 0, 3})));
    wires.push_back(Sel(4, "直線 2", L({-5, 0, 0}, {-3, 0, 3})));
    wires.push_back(Sel(5, "直線 3", L({3, 0, 3}, {0, 0, 3.5})));
    wires.push_back(Sel(6, "直線 4", L({0, 0, 3.5}, {-3, 0, 3})));
    wires.push_back(Sel(7, "肋", Arc({0, -0.111111111, 0.777777778}, {-1, 0, 0},
        {0, 0.0407823695, 0.999168053}, 2.72448885, 0.0, 1.81950632)));
    return wires;
}

//! T 字で分けたあとの線(道具の ApplySplits と同じ: 元の線を 1 つ目の片に差し替え、残りを後ろに足す)。
[[nodiscard]] std::vector<GuideTableSelection> AfterSplits(const std::vector<GuideTableSelection>& wires,
    const LoopFacePlan& plan)
{
    std::vector<GuideTableSelection> next = wires;
    std::uint8_t nextId = 100;
    for (const auto& split : plan.splits) {
        const auto parts = SplitLoopSource(wires, split);
        Require(parts.HasValue(), "the T-junction source splits");
        next[split.source].segments = parts.Value().front();
        for (std::size_t index = 1; index < parts.Value().size(); ++index) {
            GuideTableSelection piece;
            piece.sourceWireId = WireId(nextId++);
            piece.label = wires[split.source].label + "(片 " + std::to_string(index + 1) + ")";
            piece.segments = parts.Value()[index];
            next.push_back(piece);
        }
    }
    return next;
}

KACHA_V2_TEST(loop_faces, the_owners_atama_wires_make_two_four_edge_tables_whatever_the_drawn_direction)
{
    const auto wires = AtamaWires();
    const auto first = PlanLoopFaces(wires, MakeTolerance());
    Require(first.HasValue(), "the owner's wires plan");
    RequireEqual(std::to_string(first.Value().splits.size()), "1", "the rib makes one T-junction");
    RequireEqual(std::to_string(first.Value().faces.size()), "2", "left and right halves");
    const auto split = AfterSplits(wires, first.Value());
    RequireEqual(std::to_string(split.size()), "9", "the big arc became two pieces");
    const auto plan = PlanLoopFaces(split, MakeTolerance());
    Require(plan.HasValue(), "plans again after the split");
    RequireEqual(std::to_string(plan.Value().faces.size()), "2", "still two loops");
    for (const LoopFace& face : plan.Value().faces) {
        Require(face.method == LoopFaceMethod::FourEdge, "each half has four sides: "
            + std::to_string(face.sideCount));
        const auto table = LoopFaceTable(split, face, MakeTolerance());
        std::string why;
        for (const auto& item : table.Diagnostics()) {
            why += item.code + " " + item.summaryJa + " " + item.detailsJa;
        }
        Require(table.HasValue(), "the four-edge table builds without UI-R005: " + why);
        RequireEqual(std::to_string(table.Value().rows.size()), "4", "one row per side");
        std::vector<CurveSegment> ring;
        for (const auto& row : table.Value().rows) {
            for (std::size_t at = 0; at + 1 < row.segments.size(); ++at) {
                Require(Distance(row.segments[at].EndPoint(), row.segments[at + 1].StartPoint()) <= 0.01,
                    "segments inside a side row follow head to tail");
            }
            ring.insert(ring.end(), row.segments.begin(), row.segments.end());
        }
        RequireClosedChain(ring, "the four rows go round the loop in one direction");
    }
}

//! 同じ線を全部逆向きに引いても同じ結果(向きに頼らない)。
KACHA_V2_TEST(loop_faces, the_owners_atama_wires_drawn_backwards_still_make_both_tables)
{
    std::vector<GuideTableSelection> wires = AtamaWires();
    for (auto& wire : wires) {
        const auto reversed = kachakacha::v2::geometry::ReverseCurve(wire.segments.front());
        Require(reversed.HasValue(), "fixture reverses");
        wire.segments = {reversed.Value()};
    }
    const auto first = PlanLoopFaces(wires, MakeTolerance());
    Require(first.HasValue(), "the reversed wires plan");
    const auto split = AfterSplits(wires, first.Value());
    const auto plan = PlanLoopFaces(split, MakeTolerance());
    Require(plan.HasValue(), "plans again after the split");
    RequireEqual(std::to_string(plan.Value().faces.size()), "2", "two loops");
    for (const LoopFace& face : plan.Value().faces) {
        const auto table = LoopFaceTable(split, face, MakeTolerance());
        Require(table.HasValue(), "the table builds for reversed wires too");
        RequireEqual(std::to_string(table.Value().rows.size()), "4", "one row per side");
    }
}

KACHA_V2_TEST(loop_faces, exact_fine_concave_lip_keeps_short_edges_and_no_false_junctions)
{
    const std::vector<Vector3> points{{0,0,0},{1,0,0},{1,.005,0},{.006,.005,0},{.006,.009,0},{0,.009,0}};
    std::vector<GuideTableSelection> selections;
    for(std::size_t i=0;i<points.size();++i)
        selections.push_back(Sel(static_cast<std::uint8_t>(i+1),"edge",L(points[i],points[(i+1)%points.size()])));
    const auto plan=PlanLoopFaces(selections,MakeTolerance());
    Require(plan.HasValue(),"fine exact boundary can be planned");
    Require(plan.Value().splits.empty(),"short parallel sides do not create T junctions");
    Require(plan.Value().gaps.empty(),"an exactly closed outline has no gaps");
    Require(plan.Value().unused.empty(),"all six sides remain in the outline");
    Require(plan.Value().faces.size()==1,"one concave face");
    const auto table=LoopFaceTable(selections,plan.Value().faces.front(),MakeTolerance());
    Require(table.HasValue(),"the fine outline creates a usable table");
}

KACHA_V2_TEST(loop_faces, sub_pick_distance_gap_requires_explicit_repair)
{
    std::vector<GuideTableSelection> selections{
        Sel(1,"bottom",L({0,0,0},{10,0,0})),Sel(2,"right",L({10,0,0},{10,10,0})),
        Sel(3,"top",L({10,10,0},{0,10,0})),Sel(4,"left",L({0,10,0},{0,.005,0}))};
    const auto plan=PlanLoopFaces(selections,MakeTolerance());
    Require(plan.HasValue()&&plan.Value().faces.empty(),"a real .005mm gap does not silently close");
    Require(plan.Value().gaps.size()==1,"the free endpoints are offered for repair");
    const auto gap=plan.Value().gaps.front();const auto fix=CloseLoopGap(selections,gap);
    Require(fix.HasValue(),"explicit line endpoint repair is available");
    if(fix.Value().first)selections[gap.firstSelection].segments={*fix.Value().first};
    if(fix.Value().second)selections[gap.secondSelection].segments={*fix.Value().second};
    const auto repaired=PlanLoopFaces(selections,MakeTolerance());
    Require(repaired.HasValue()&&repaired.Value().faces.size()==1&&repaired.Value().gaps.empty(),"repair creates exactly one closed face");
}

KACHA_V2_TEST_MAIN("loop_faces_tests")
