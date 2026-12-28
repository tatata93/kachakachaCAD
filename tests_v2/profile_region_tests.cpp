#include "kachakacha/app/ProfileRegion.h"
#include "kachakacha/app/ProfileNetwork.h"
#include "kachakacha/app/ProfilePlaneIndex.h"
#include "kachakacha/app/ProfilePolygonIndex.h"
#include "kachakacha/app/Selection.h"
#include "kachakacha/base/Ids.h"
#include "kachakacha/base/TestHarness.h"
#include "kachakacha/geometry/CurveIntersection.h"
#include "kachakacha/modeling/SpurGear.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <numbers>
#include <limits>

using namespace kachakacha::v2;
using base::IdKind;
using geometry::CurveSegment;
using geometry::GeometryTolerance;
using geometry::Vector3;
using modeling::SnapCurve;
using modeling::SnapScene;
using test::Require;

namespace {

struct Bench {
    base::DeterministicIdGenerator ids{41};
    SnapScene scene;

    base::EntityId Line(Vector3 from, Vector3 to)
    {
        const auto curve = CurveSegment::MakeLine(from, to);
        Require(curve.HasValue(), "直線を作れる");
        const auto entity = ids.NextTyped<IdKind::Entity>();
        scene.curves.push_back({entity, ids.NextTyped<IdKind::Segment>(), curve.Value()});
        return entity;
    }

    void Rectangle(double x0, double y0, double x1, double y1, double z = 0.0)
    {
        Line({x0, y0, z}, {x1, y0, z});
        Line({x1, y0, z}, {x1, y1, z});
        Line({x1, y1, z}, {x0, y1, z});
        Line({x0, y1, z}, {x0, y0, z});
    }

    base::EntityId ClosedWireRectangle(double x0, double y0, double x1, double y1)
    {
        const auto entity = ids.NextTyped<IdKind::Entity>();
        const std::vector<std::pair<Vector3, Vector3>> sides{
            {{x0, y0, 0}, {x1, y0, 0}}, {{x1, y0, 0}, {x1, y1, 0}},
            {{x1, y1, 0}, {x0, y1, 0}}, {{x0, y1, 0}, {x0, y0, 0}}};
        for (const auto& [from, to] : sides) {
            const auto curve = CurveSegment::MakeLine(from, to);
            Require(curve.HasValue(), "矩形の辺を作れる");
            scene.curves.push_back(
                {entity, ids.NextTyped<IdKind::Segment>(), curve.Value()});
        }
        return entity;
    }
};

KACHA_V2_TEST(profile_region, five_mixed_curves_become_one_region)
{
    Bench bench;
    bench.Line({0, 0, 0}, {20, 0, 0});
    bench.Line({20, 0, 0}, {20, 10, 0});
    const auto arc = CurveSegment::MakeCircularArc({15, 10, 0}, {0, 0, 1}, {1, 0, 0},
        5.0, 0.0, std::numbers::pi);
    Require(arc.HasValue(), "円弧を作れる");
    bench.scene.curves.push_back({bench.ids.NextTyped<IdKind::Entity>(),
        bench.ids.NextTyped<IdKind::Segment>(), arc.Value()});
    bench.Line({10, 10, 0}, {0, 10, 0});
    bench.Line({0, 10, 0}, {0, 0, 0});

    const auto regions = app::DetectProfileRegions(bench.scene, GeometryTolerance::Default());
    Require(regions.size() == 1, "5本の直線と曲線を1領域にする");
    Require(regions.front().outer.segments.size() == 5, "曲線を正本のまま5本保持する");
}

KACHA_V2_TEST(profile_region, hole_and_multiple_planes_remain_distinct)
{
    Bench bench;
    bench.Rectangle(0, 0, 30, 20);
    bench.Rectangle(5, 5, 10, 10);
    bench.Rectangle(40, 0, 50, 10);
    bench.Rectangle(0, 0, 8, 8, 12.0);

    const auto regions = app::DetectProfileRegions(bench.scene, GeometryTolerance::Default());
    Require(regions.size() == 3, "穴は領域に数えず、別領域と別平面を数える");
    const auto holed = std::find_if(regions.begin(), regions.end(), [](const auto& region) {
        return !region.holes.empty();
    });
    Require(holed != regions.end(), "内側の輪を穴として持つ");
    Require(app::ProfileRegionContains(*holed, {2, 2, 0}, 0.01), "外周内を拾う");
    Require(!app::ProfileRegionContains(*holed, {7, 7, 0}, 0.01), "穴の中は拾わない");
}

KACHA_V2_TEST(profile_region, crosses_an_opening_spline_at_the_interior_of_both_curves)
{
    Bench bench;
    const auto spline = CurveSegment::MakeCubicBSpline({{-8, 0, 0}, {-5, 0, 0}, {-2, 1, 0},
        {2, 3, 0}, {5, 3, 0}, {8, 3, 0}}).Value();
    const auto splineId = bench.ids.NextTyped<IdKind::Entity>();
    const auto segmentId = bench.ids.NextTyped<IdKind::Segment>();
    bench.scene.curves.push_back({splineId, segmentId, spline});
    const auto contact = spline.Evaluate(0.37);
    const auto divider = bench.Line({contact.x, -8, 0}, {contact.x, 10, 0});

    const auto pieces = app::detail::SplitProfileNetwork(bench.scene.curves, GeometryTolerance::Default());
    std::size_t splineEnds = 0, dividerEnds = 0;
    for (const auto& piece : pieces) {
        if (piece.entityId == splineId) {
            Require(piece.segmentId == segmentId, "the fragment keeps the original segment identity");
            Require(piece.segment.Kind() == geometry::CurveKind::CubicBSpline
                    || piece.segment.Kind() == geometry::CurveKind::CubicBezier, "spline fragments stay cubic");
            for (double t : {0.0, 0.25, 0.5, 0.75, 1.0})
                Require(spline.ClosestPoint(piece.segment.Evaluate(t)).distance < 1e-8, "spline geometry is unchanged");
        }
        for (const auto& endpoint : {piece.segment.StartPoint(), piece.segment.EndPoint()}) {
            if (geometry::Distance(endpoint, contact) > 1e-8) continue;
            if (piece.entityId == splineId) ++splineEnds;
            if (piece.entityId == divider) ++dividerEnds;
        }
    }
    Require(splineEnds == 2 && dividerEnds == 2, "the real crossing is a node with four incident fragments");
}

KACHA_V2_TEST(profile_region, open_and_branched_curves_do_not_poison_closed_region)
{
    Bench bench;
    bench.Rectangle(0, 0, 10, 10);
    bench.Line({20, 0, 0}, {30, 0, 0});
    bench.Line({25, 0, 0}, {25, 5, 0});
    const auto regions = app::DetectProfileRegions(bench.scene, GeometryTolerance::Default());
    Require(regions.size() == 1, "開いた線や分岐があっても閉領域は残る");
}

KACHA_V2_TEST(profile_region, coincident_closed_wire_entities_stay_independent)
{
    Bench bench;
    bench.ClosedWireRectangle(0, 0, 10, 10);
    bench.ClosedWireRectangle(0, 0, 10, 10);
    const auto regions = app::DetectProfileRegions(bench.scene, GeometryTolerance::Default());
    Require(regions.size() == 2, "端点が重なる別Wireの閉輪郭を分岐扱いしない");
}

} // namespace

KACHA_V2_TEST(profile_region, regions_are_grouped_by_the_plane_they_lie_on)
{
    // 押し出しの輪郭が違う平面にあるとき、平面ごとに別の押し出しにする(入力の数)。
    Bench bench;
    bench.Rectangle(0, 0, 30, 20);            // z = 0
    bench.Rectangle(5, 5, 10, 10);            // z = 0 の穴(同じ領域)
    bench.Rectangle(40, 0, 50, 10);           // z = 0 の別の領域
    bench.Rectangle(0, 0, 8, 8, 12.0);        // z = 12(平行な別の平面)
    // x = 60 の縦の四角(向きの違う平面)
    bench.Line({60, 0, 0}, {60, 10, 0});
    bench.Line({60, 10, 0}, {60, 10, 8});
    bench.Line({60, 10, 8}, {60, 0, 8});
    bench.Line({60, 0, 8}, {60, 0, 0});

    const auto regions = app::DetectProfileRegions(bench.scene, GeometryTolerance::Default());
    Require(regions.size() == 4, "領域は 4 つ(穴は数えない)");
    const auto groups = app::GroupProfileRegionsByPlane(regions, 1.0e-5);
    Require(groups.size() == 3, "平面は 3 つ(z = 0 / z = 12 / x = 60): "
            + std::to_string(groups.size()));
    std::size_t together = 0;
    for (const auto& group : groups) {
        together = std::max(together, group.size());
        const auto& owner = regions[group.front()].plane;
        for (const std::size_t index : group) {
            for (const Vector3& point : regions[index].outer.sampled) {
                Require(std::abs(geometry::Dot(point - owner.origin, owner.normal)) <= 1.0e-5,
                    "同じ組の領域は同じ平面に載る");
            }
        }
    }
    Require(together == 2, "z = 0 の 2 つの領域が 1 組になる");

    // 1 つの平面だけなら 1 組。
    Bench flat;
    flat.Rectangle(0, 0, 10, 10);
    flat.Rectangle(20, 0, 30, 10);
    const auto flatGroups = app::GroupProfileRegionsByPlane(
        app::DetectProfileRegions(flat.scene, GeometryTolerance::Default()), 1.0e-5);
    Require(flatGroups.size() == 1 && flatGroups.front().size() == 2, "同じ平面の 2 つは 1 組");
}

KACHA_V2_TEST(profile_region, t_and_x_junctions_form_individual_regions)
{
    Bench bench;
    bench.Rectangle(0, 0, 10, 10);
    bench.Line({5, -2, 0}, {5, 12, 0});
    bench.Line({-2, 5, 0}, {12, 5, 0});
    auto regions = app::DetectProfileRegions(bench.scene, GeometryTolerance::Default());
    Require(regions.size() == 4, "実交点を分けて4区画: " + std::to_string(regions.size()));
    for (const auto& region : regions) Require(std::abs(region.areaMm2 - 25) < 1e-5,
        "飛び出した線は区画に含めない");
    std::reverse(bench.scene.curves.begin(), bench.scene.curves.end());
    regions = app::DetectProfileRegions(bench.scene, GeometryTolerance::Default());
    Require(regions.size() == 4, "選択順に依存しない");
}

KACHA_V2_TEST(profile_region, spatial_branch_does_not_destroy_planar_faces)
{
    Bench bench;
    bench.Rectangle(0, 0, 10, 10);
    bench.Line({0, 0, 0}, {0, 0, 10});
    bench.Line({0, 0, 10}, {10, 0, 10});
    bench.Line({10, 0, 10}, {10, 0, 0});
    bench.Line({5, 0, 0}, {5, 5, 7});
    const auto regions = app::DetectProfileRegions(bench.scene, GeometryTolerance::Default());
    Require(regions.size() == 2, "3Dの共有辺と空間分岐でも平面を2枚検出: "
        + std::to_string(regions.size()));
}

KACHA_V2_TEST(profile_region, closed_polyline_can_be_partitioned)
{
    Bench bench;
    bench.ClosedWireRectangle(0, 0, 10, 10);
    bench.Line({3, 0, 0}, {3, 10, 0});
    const auto regions = app::DetectProfileRegions(bench.scene, GeometryTolerance::Default());
    Require(regions.size() == 2, "1本の閉ポリラインでも途中で2区画: "
        + std::to_string(regions.size()));
    Require(std::abs(regions[0].areaMm2 - 30) < 1e-5
        && std::abs(regions[1].areaMm2 - 70) < 1e-5, "隣の区画を穴と誤認しない");
}

KACHA_V2_TEST(profile_region, curved_t_junction_keeps_exact_arc)
{
    Bench bench;
    const auto arc = CurveSegment::MakeCircularArc({0, 0, 0}, {0, 0, 1}, {1, 0, 0},
        10, 0, std::numbers::pi).Value();
    bench.scene.curves.push_back({bench.ids.NextTyped<IdKind::Entity>(),
        bench.ids.NextTyped<IdKind::Segment>(), arc});
    bench.Line({-10, 0, 0}, {10, 0, 0});
    bench.Line({0, 0, 0}, {0, 10, 0});
    const auto regions = app::DetectProfileRegions(bench.scene, GeometryTolerance::Default());
    Require(regions.size() == 2, "円弧の途中への接続で2区画: " + std::to_string(regions.size()));
    for (const auto& region : regions) {
        Require(std::any_of(region.outer.segments.begin(), region.outer.segments.end(),
            [](const auto& c) { return c.Kind() == geometry::CurveKind::CircularArc
                && std::abs(c.Radius() - 10) < 1e-10; }), "円弧の種類と半径を保持");
    }
}

KACHA_V2_TEST(profile_region, projected_crossing_and_nonplanar_loop_are_not_flattened)
{
    Bench bench;
    bench.Rectangle(0, 0, 10, 10);
    bench.Line({5, -2, 2}, {5, 12, 2});
    bench.Line({20, 0, 0}, {30, 0, 0});
    bench.Line({30, 0, 0}, {30, 10, 3});
    bench.Line({30, 10, 3}, {20, 10, 0});
    bench.Line({20, 10, 0}, {20, 0, 0});
    const auto regions = app::DetectProfileRegions(bench.scene, GeometryTolerance::Default());
    Require(regions.size() == 1 && std::abs(regions.front().areaMm2 - 100) < 1e-5,
        "画面だけの交差と非平面輪郭を平面へ投影しない");
}

KACHA_V2_TEST(profile_region, corner_diagonal_and_selected_cell)
{
    Bench bench;
    bench.ClosedWireRectangle(0, 0, 10, 10);
    bench.Line({0, 0, 0}, {10, 10, 0});
    auto regions = app::DetectProfileRegions(bench.scene, GeometryTolerance::Default());
    Require(regions.size() == 2, "角同士を結ぶ対角線でも区画を分ける");
    const auto a = app::ProfileRegionInterior(regions[0]);
    const auto b = app::ProfileRegionInterior(regions[1]);
    app::SelectionSet selected;
    app::PickCandidate first, second;
    first.entityId = second.entityId = bench.scene.curves.front().entityId;
    first.profileSeed = a;
    second.profileSeed = b;
    selected = app::ApplySelection(selected, first, app::SelectionMode::Add);
    selected = app::ApplySelection(selected, second, app::SelectionMode::Add);
    Require(app::SelectedProfileSeeds(selected).size() == 2, "同じワイヤーの隣接区画を別々に選択");
    selected = app::ApplySelection(selected, first, app::SelectionMode::Subtract);
    app::FilterProfileRegions(regions, app::SelectedProfileSeeds(selected), 1e-6);
    Require(regions.size() == 1 && app::ProfileRegionContains(regions[0], b, 1e-6),
        "片方を外しても隣の区画は維持");
}

KACHA_V2_TEST(profile_region, bezier_t_junction_and_tilted_plane)
{
    Bench bench;
    const auto curve = CurveSegment::MakeCubicBezier(
        {{0, 0, 0}, {0, 4, 4}, {10, 4, 4}, {10, 0, 0}}).Value();
    bench.scene.curves.push_back({bench.ids.NextTyped<IdKind::Entity>(),
        bench.ids.NextTyped<IdKind::Segment>(), curve});
    bench.Line({0, 0, 0}, {10, 0, 0});
    bench.Line({5, 0, 0}, curve.Evaluate(0.5));
    const auto regions = app::DetectProfileRegions(bench.scene, GeometryTolerance::Default());
    Require(regions.size() == 2, "斜めの平面内でベジェ途中へのT接続を検出");
    for (const auto& region : regions)
        Require(std::any_of(region.outer.segments.begin(), region.outer.segments.end(),
            [](const auto& c) { return c.Kind() == geometry::CurveKind::CubicBezier; }),
            "ベジェを折れ線へ置換しない");
}

KACHA_V2_TEST(profile_region, bridge_to_hole_does_not_create_a_disconnected_boundary)
{
    Bench bench;
    bench.Rectangle(0, 0, 10, 10);
    bench.Rectangle(3, 3, 7, 7);
    bench.Line({0, 0, 0}, {3, 3, 0});
    const auto regions = app::DetectProfileRegions(bench.scene, GeometryTolerance::Default());
    Require(regions.size() == 1 && regions[0].holes.size() == 1,
        "穴へつながる枝があっても外周と穴を別の閉輪にする");
    Require(std::abs(regions[0].areaMm2 - 84) < 1e-6, "枝を面積へ混ぜない");
    const auto& segments = regions[0].outer.segments;
    for (std::size_t i = 0; i < segments.size(); ++i)
        Require(geometry::Distance(segments[i].EndPoint(),
            segments[(i + 1) % segments.size()].StartPoint()) < 1e-6,
            "外周の途中で穴へ飛ばない");
}

KACHA_V2_TEST(profile_region, coincident_multi_segment_wires_remain_separate)
{
    Bench bench;
    bench.ClosedWireRectangle(0, 0, 10, 10);
    bench.ClosedWireRectangle(0, 0, 10, 10);
    const auto regions = app::DetectProfileRegions(bench.scene, GeometryTolerance::Default());
    Require(regions.size() == 2, "重なった閉ポリラインを別々に選べる");
    Require(app::ProfileRegionEntityIds(regions[0]) != app::ProfileRegionEntityIds(regions[1]),
        "輪郭の出所を混ぜない");
}

KACHA_V2_TEST(profile_region, a_coincident_segment_does_not_hide_a_divider_on_the_same_wire)
{
    for (bool reverse : {false, true}) {
        Bench bench;
        const auto outer = bench.ClosedWireRectangle(0, 0, 10, 10);
        const auto other = bench.Line({2, 0, 0}, {8, 0, 0});
        bench.Line({4, -1, 0}, {4, 11, 0});
        bench.scene.curves.back().entityId = other;
        if (reverse) std::reverse(bench.scene.curves.begin(), bench.scene.curves.end());
        const auto regions = app::DetectProfileRegions(bench.scene, GeometryTolerance::Default());
        Require(regions.size() == 2 && std::abs(regions[0].areaMm2 - 40) < 1e-6
            && std::abs(regions[1].areaMm2 - 60) < 1e-6,
            "同じ相手ワイヤーに重複辺があっても交差する別区間で分割する");
        const auto selected = app::DetectProfileRegions(bench.scene, {outer}, GeometryTolerance::Default());
        Require(selected.size() == 1 && std::abs(selected[0].areaMm2 - 100) < 1e-6,
            "相手を除いた再計算では外周を分割しない");
    }
}

KACHA_V2_TEST(profile_region, dense_tooth_arcs_keep_an_independent_bore)
{
    for (double module : {0.1, 0.2, 0.5, 1.0, 2.0}) {
        for (int teeth : {18, 24, 40, 64, 100}) {
            Bench bench;
            const modeling::WorkPlaneFrame frame{{11, -7, 5}, {1, 0, 0}, {0, .8, .6}, {0, -.6, .8}};
            const auto gear = modeling::MakeSpurGear({module, teeth, .6, .6}, frame);
            Require(gear.error.empty() && gear.bore.size() == 1, "軸穴付き歯形が作れる");
            const auto add = [&](const auto& segments) {
                const auto entity = bench.ids.NextTyped<IdKind::Entity>();
                for (const auto& curve : segments)
                    bench.scene.curves.push_back({entity, bench.ids.NextTyped<IdKind::Segment>(), curve});
                return entity;
            };
            const auto rim = add(gear.outline);
            const auto bore = add(gear.bore);
            const auto regions = app::DetectProfileRegions(bench.scene, GeometryTolerance::Default());
            Require(regions.size() == 1 && regions.front().holes.size() == 1, "歯先と軸穴を交差としない");
            const auto& region = regions.front();
            Require(region.outer.segments.size() == gear.outline.size()
                && region.holes[0].segments.size() == 1
                && region.holes[0].segments[0].Kind() == geometry::CurveKind::Circle
                && app::ProfileRegionEntityIds(region) == std::vector<base::EntityId>{rim, bore},
                "外周の全区間、軸穴の円と両方の出所を保持する");
            Require(!app::ProfileRegionContains(region, frame.origin, 1e-6)
                && app::ProfileRegionContains(region, frame.PointAt(.5, 0), 1e-6),
                "穴の中心は空隙、穴と歯底の間は材料");
        }
    }
}

KACHA_V2_TEST(profile_region, disjoint_curved_profiles_preserve_small_holed_region)
{
    Bench bench;
    const auto target = bench.ClosedWireRectangle(0, 0, 10, 8);
    const auto hole = bench.ClosedWireRectangle(2, 2, 4, 4);
    // Curved profiles in other planes must not change the selected small sheet.
    // Four Bezier spans retain exact joins and exercise control-hull rejection.
    for (int profile = 0; profile < 24; ++profile) {
        const auto id = bench.ids.NextTyped<IdKind::Entity>();
        const double x = profile * 15.0;
        const Vector3 corners[] = {{x, 0, 50}, {x + 10, 0, 50},
            {x + 10, 10, 50}, {x, 10, 50}};
        for (int edge = 0; edge < 4; ++edge) {
            const auto a = corners[edge], b = corners[(edge + 1) % 4];
            const Vector3 bulge = edge % 2 ? Vector3{1, 0, 0} : Vector3{0, 1, 0};
            const auto curve = CurveSegment::MakeCubicBezier(
                {a, a + (b - a) * (1.0 / 3) + bulge,
                    a + (b - a) * (2.0 / 3) + bulge, b});
            Require(curve.HasValue(), "離れた曲線輪郭を作れる");
            bench.scene.curves.push_back({id, bench.ids.NextTyped<IdKind::Segment>(), curve.Value()});
        }
    }
    const auto all = app::DetectProfileRegions(bench.scene, GeometryTolerance::Default());
    Require(all.size() == 25, "別平面の曲線輪郭と穴付き矩形を維持する");
    const auto selected = app::DetectProfileRegions(bench.scene, {target, hole}, GeometryTolerance::Default());
    Require(selected.size() == 1 && selected[0].holes.size() == 1,
        "選んだ外周と穴だけで平面を作れる");
    Require(std::abs(selected[0].areaMm2 - 76) < 1e-6,
        "無関係な曲線を除いても面積と穴を変えない");
    Require(app::ProfileRegionEntityIds(selected[0]).size() == 2,
        "曲線の出所を混ぜない");
}

KACHA_V2_TEST(profile_region, plane_index_never_loses_full_curve_plane_matches)
{
    std::vector<CurveSegment> curves;
    for (int i = 0; i < 160; ++i) {
        const double z = i % 3 == 0 ? .01 : i % 3 == 1 ? -.01 : double(i);
        const double x = (i % 2 ? 1 : -1) * i * 2.5;
        curves.push_back(CurveSegment::MakeLine({x, 0, z}, {x + 1, 5, z}).Value());
    }
    curves.push_back(CurveSegment::MakeCubicBezier(
        {{1, 0, 0}, {3, 8, 0}, {6, -8, 0}, {9, 0, 0}}).Value());
    curves.push_back(CurveSegment::MakeCubicBSpline(
        {{1, 0, .01}, {3, 8, .01}, {6, -8, .01}, {9, 0, .01}}).Value());
    curves.push_back(CurveSegment::MakeCircle({0, 0, 0}, {0, 0, 1}, {1, 0, 0}, 5).Value());
    curves.push_back(CurveSegment::MakeCircularArc({0, 0, 0}, {1, 1, 1}, {1, -1, 0},
        2, .14, 2.4).Value());
    curves.push_back(CurveSegment::MakeLine({1e9, -1e9, 1e9}, {1e9 + 1, -1e9 + 2, 1e9}).Value());
    curves.push_back(CurveSegment::MakeLine({1e9 + .01, -1e9, 1e9}, {1e9 + 1, -1e9, 1e9}).Value());
    for (const auto point : std::vector<Vector3>{{.01, 0, .01}, {-.01, 0, .01}, {0, .01, .01}, {0, 0, .02}})
        curves.push_back(CurveSegment::MakeLine(point, point + Vector3{1, 0, 0}).Value());
    curves.push_back(curves[0]); // Coincident sources must retain both identities.
    std::vector<Vector3> starts;
    for (const auto& curve : curves) starts.push_back(curve.StartPoint());
    const app::detail::ProfilePlaneIndex index(std::move(starts));
    const std::vector<std::pair<Vector3, Vector3>> planes = {
        {{0, 0, 0}, {0, 0, 7}}, {{0, 0, 0}, {1, 1, 1}},
        {{10, 0, 0}, {3, 0, 0}}, {{1e9, -1e9, 1e9}, {0, 0, -11}}};
    for (const auto& [origin, normal] : planes) {
        const auto candidates = index.Candidates(origin, normal, .01);
        Require(std::is_sorted(candidates.begin(), candidates.end()), "元の選択順を保つ");
        Require(std::adjacent_find(candidates.begin(), candidates.end()) == candidates.end(),
            "候補を重複しない");
        for (std::size_t i = 0; i < curves.size(); ++i)
            if (geometry::CurveLiesInPlane(curves[i], origin, normal, .01))
                Require(std::binary_search(candidates.begin(), candidates.end(), i),
                    "許容境界・曲線・重複・大きな座標の平面内曲線を落とさない");
    }
    for (const auto& curve : curves) {
        const auto point = curve.StartPoint();
        const auto candidates = index.Near(point, .01);
        for (std::size_t i = 0; i < curves.size(); ++i)
            if (geometry::Distance(curves[i].StartPoint(), point) <= .01)
                Require(std::binary_search(candidates.begin(), candidates.end(), i),
                    "近接点索引で重複・許容境界・大きな座標の端点を落とさない");
    }
}

KACHA_V2_TEST(profile_region, dense_spatial_panel_rails_do_not_poison_planar_profile)
{
    Bench bench;
    bench.ClosedWireRectangle(-20, -20, -10, -12);
    const auto point = [](double x, double y) {
        return Vector3{x + .03 * (x - 4) * std::sin(y * .5), y,
            20 + .08 * x * x + .04 * y * y};
    };
    for (int band = 0; band < 8; ++band) {
        for (int side = 0; side < 2; ++side) {
            const auto id = bench.ids.NextTyped<IdKind::Entity>();
            for (int station = 0; station < 64; ++station) {
                const auto curve = CurveSegment::MakeLine(point(band + side, station * .2),
                    point(band + side, (station + 1) * .2));
                Require(curve.HasValue(), "細かい3D境界線を作れる");
                bench.scene.curves.push_back({id, bench.ids.NextTyped<IdKind::Segment>(), curve.Value()});
            }
        }
        bench.Line(point(band, 0), point(band + 1, 0));
        bench.Line(point(band, 12.8), point(band + 1, 12.8));
    }
    const auto regions = app::DetectProfileRegions(bench.scene, GeometryTolerance::Default());
    Require(regions.size() == 1 && std::abs(regions[0].areaMm2 - 80) < 1e-6,
        "千区間以上の隣接する3D輪郭を平面へ混ぜず、選べる矩形を保つ");
}

KACHA_V2_TEST(profile_region, indexed_polygon_crossings_preserve_vertices_and_concavities)
{
    std::vector<geometry::Point2> ring;
    for (int i = 0; i < 128; ++i) {
        const double angle = i * 2 * std::numbers::pi / 128;
        const double radius = i % 2 ? 8 : 20;
        ring.push_back({radius * std::cos(angle), radius * std::sin(angle)});
    }
    // Include horizontal, zero-length and retraced edges. Such boundaries must
    // retain the same ray convention even when containment is not a valid face.
    ring.insert(ring.end(), {{20, 0}, {20, 0}, {18, 0}, {20, 0}});
    for (int reverse = 0; reverse < 2; ++reverse) {
        const app::detail::ProfilePolygonIndex index(ring);
        for (int u = -24; u <= 24; ++u)
            for (int v = -24; v <= 24; ++v) {
                const geometry::Point2 point{u * .91, v * .83};
                Require(index.Contains(point) == geometry::ContainsPoint(ring, point),
                    "凹部と長い辺を含む輪郭の内外を変えない");
            }
        for (const auto vertex : ring)
            for (const double v : {vertex.v, std::nextafter(vertex.v, -std::numeric_limits<double>::infinity()),
                     std::nextafter(vertex.v, std::numeric_limits<double>::infinity())}) {
                const geometry::Point2 point{vertex.u, v};
                Require(index.Contains(point) == geometry::ContainsPoint(ring, point),
                    "頂点と隣接する浮動小数点で境界の扱いを変えない");
            }
        std::reverse(ring.begin(), ring.end());
    }
    const std::vector<geometry::Point2> noPoints;
    const app::detail::ProfilePolygonIndex empty(noPoints);
    Require(!empty.Contains({0, 0}), "空の輪郭から領域を作らない");
}

KACHA_V2_TEST(profile_region, disconnected_loops_in_one_wire_keep_holes_and_source_order)
{
    Bench bench;
    const auto wire = bench.ClosedWireRectangle(0, 0, 20, 20);
    bench.ClosedWireRectangle(5, 5, 15, 15);
    bench.ClosedWireRectangle(40, 0, 50, 10);
    // One Wire may own several disconnected loops, with other entities nested
    // inside only one of them. Do not partition away that separate hole.
    for (auto& curve : bench.scene.curves)
        if (curve.segment.StartPoint().x >= 40) curve.entityId = wire;
    for (int i = 0; i < 128; ++i)
        bench.Line({100 + i * 3., 0, 50}, {101 + i * 3., 1, 50});
    for (int reverse = 0; reverse < 2; ++reverse) {
        const auto regions = app::DetectProfileRegions(bench.scene, GeometryTolerance::Default());
        Require(regions.size() == 2, "同じWireの離れた閉輪郭と別Wireの穴を保持");
        Require(std::abs(regions[0].areaMm2 - 100) < 1e-6
                && std::abs(regions[1].areaMm2 - 300) < 1e-6
                && regions[1].holes.size() == 1,
            "未接続の線を混ぜず、二つの領域の面積と穴を維持");
        Require(!app::ProfileRegionContains(regions[1], {10, 10, 0}, 1e-6),
            "穴の中を押し出し領域にしない");
        std::reverse(bench.scene.curves.begin(), bench.scene.curves.end());
    }
}

KACHA_V2_TEST(profile_region, nested_islands_use_the_smallest_containing_parent)
{
    Bench bench;
    bench.ClosedWireRectangle(5, 5, 15, 15); // hole, listed before its parent
    bench.ClosedWireRectangle(0, 0, 20, 20);
    bench.ClosedWireRectangle(8, 8, 12, 12); // hole in the island
    bench.ClosedWireRectangle(6, 6, 14, 14);
    for (int reverse = 0; reverse < 2; ++reverse) {
        const auto regions = app::DetectProfileRegions(bench.scene, GeometryTolerance::Default());
        Require(regions.size() == 2 && regions[0].holes.size() == 1
                && regions[1].holes.size() == 1,
            "四重の輪郭から穴のある外板と穴のある島を作る");
        Require(std::abs(regions[0].areaMm2 - 48) < 1e-6
                && std::abs(regions[1].areaMm2 - 300) < 1e-6,
            "入力順によらず最小の外周を親にし、穴の深さと面積を保持");
        std::reverse(bench.scene.curves.begin(), bench.scene.curves.end());
    }
}

KACHA_V2_TEST(profile_region, endpoint_on_contact_tolerance_keeps_network_split_at_large_coordinates)
{
    for (const double shift : {0., 1e9, -1e9}) {
        Bench bench;
        const auto rail = bench.Line({shift, 0, 0}, {shift + 10, 0, 0});
        bench.Line({shift + 3, .01, 0}, {shift + 3, 4, 0});
        auto tolerance = GeometryTolerance::Default();
        tolerance.interactiveJoinMm = bench.scene.curves[0].segment.ClosestPoint(
            bench.scene.curves[1].segment.StartPoint()).distance;
        const auto pieces = app::detail::SplitProfileNetwork(bench.scene.curves, tolerance);
        Require(std::count_if(pieces.begin(), pieces.end(), [&](const auto& piece) {
                    return piece.entityId == rail;
                }) == 2,
            "接触許容差ちょうどの端点を大きな座標でも失わず元の線を分ける");
        for (const auto& piece : pieces)
            if (piece.entityId == rail) {
                Require(piece.segmentId == bench.scene.curves[0].segmentId,
                    "分割後も元の区間IDを保持する");
                for (const auto p : {piece.segment.StartPoint(), piece.segment.EndPoint()})
                    Require(std::abs(p.y) < 1e-12 && std::abs(p.z) < 1e-12,
                        "許容差内の相手へ元の線を動かさない");
            }
    }
}

int main()
{
    return test::Registry::Instance().RunAll("profile_region_tests");
}
