// 形状ガイドの役割表を、選択から作る道と、保存した作り方から作り直す道(app/GuideTableBuild.h)。
//
// 開き直したときに、役割・向き・作り方が作ったときと同じに戻ることを押さえる。
// 断面だけを拾う作り直しだったので、外形U/外形V を持つ面が開き直すと消えていた。
#include "kachakacha/app/GuideTableBuild.h"
#include "kachakacha/app/OuterLoopSplit.h"
#include "kachakacha/geometry/ArcBuilders.h"
#include "kachakacha/geometry/CurveRange.h"
#include "kachakacha/geometry/WireEdit.h"
#include "kachakacha/app/SceneBuilder.h"
#include "kachakacha/base/TestHarness.h"
#include "kachakacha/document/Commands.h"
#include "kachakacha/io/DocumentFile.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <string>
#include <utility>

using kachakacha::v2::app::AppendSelectionToRow;
using kachakacha::v2::app::AutoSectionTable;
using kachakacha::v2::app::DefinitionFromGuideTable;
using kachakacha::v2::app::GuideSelectionOf;
using kachakacha::v2::app::GuideTableFromDefinition;
using kachakacha::v2::app::GuideTableInputIds;
using kachakacha::v2::base::DeterministicIdGenerator;
using kachakacha::v2::base::EntityId;
using kachakacha::v2::document::AddFeatureCommand;
using kachakacha::v2::document::Document;
using kachakacha::v2::domain::CreateWireDefinition;
using kachakacha::v2::domain::Entity;
using kachakacha::v2::domain::EntityKind;
using kachakacha::v2::domain::Feature;
using kachakacha::v2::domain::FeatureOutput;
using kachakacha::v2::domain::FeatureType;
using kachakacha::v2::geometry::CurveSegment;
using kachakacha::v2::geometry::Vector3;
using kachakacha::v2::modeling::ChainRole;
using kachakacha::v2::modeling::GuideSurfaceMethod;
using kachakacha::v2::modeling::GuideTable;
using kachakacha::v2::modeling::GuideTableSelection;
using kachakacha::v2::test::Require;
using kachakacha::v2::test::RequireEqual;

namespace {

struct Fixture {
    DeterministicIdGenerator ids{7};
    Document document{ids.NextTyped<kachakacha::v2::base::IdKind::Document>()};

    EntityId AddCurve(CurveSegment curve, const std::string& name)
    {
        Feature feature;
        feature.id = ids.NextTyped<kachakacha::v2::base::IdKind::Feature>();
        feature.type = FeatureType::CreateWire;
        feature.displayName = name;
        CreateWireDefinition definition;
        definition.segments.push_back(std::move(curve));
        definition.segmentIds.push_back(ids.NextTyped<kachakacha::v2::base::IdKind::Segment>());
        feature.definition = definition;
        Entity entity;
        entity.id = ids.NextTyped<kachakacha::v2::base::IdKind::Entity>();
        entity.kind = EntityKind::Wire;
        entity.displayName = name;
        entity.createdBy = feature.id;
        feature.outputs.push_back(FeatureOutput{"wire", entity.id, EntityKind::Wire});
        const auto result = document.Run(AddFeatureCommand(feature, {entity}, name));
        Require(result.committed, "線が入る: " + name);
        return entity.id;
    }

    EntityId AddLine(Vector3 a, Vector3 b, const std::string& name)
    {
        return AddCurve(CurveSegment::MakeLine(a, b).Value(), name);
    }

    [[nodiscard]] kachakacha::v2::modeling::SnapScene Scene()
    {
        return kachakacha::v2::app::BuildSceneFromDocument(document.Snapshot(), ids);
    }
};

} // namespace

KACHA_V2_TEST(guide_table_build, split_interval_and_reverse_survive_saved_definition)
{
    using namespace kachakacha::v2;
    Fixture fixture;
    const auto id = fixture.AddLine({0, 0, 0}, {10, 0, 0}, "boundary");
    const auto scene = fixture.Scene();
    GuideTable table;
    table.method = GuideSurfaceMethod::BoundaryFill;
    table.fourEdgeStyle = modeling::FourEdgeStyle::Dome;
    modeling::GuideTableRow row;
    row.role = ChainRole::BoundarySide;
    row.sourceWireIds = {id};
    row.segments = {CurveSegment::MakeLine({8, 0, 0}, {3, 0, 0}).Value()};
    table.rows.push_back(row);
    table.rows.front().reversed = true;
    const auto definition = DefinitionFromGuideTable(table, scene, 1e-6);
    Require(definition.HasValue(), "境界区間の参照を保存できる");
    Require(std::abs(definition.Value().chains[0].segments[0].startParameter - 0.3) < 1e-8,
        "元の線の途中を記録");
    const auto restored = GuideTableFromDefinition(fixture.document, {}, definition.Value());
    Require(restored.HasValue(), "元のワイヤーが非表示でも再評価できる");
    Require(definition.Value().fourEdgeStyle == 3
        && restored.Value().fourEdgeStyle == modeling::FourEdgeStyle::Dome,
        "新しいドームの張り方を保存値3で復元");
    Require(restored.Value().rows[0].reversed, "行の反転表示も復元");
    const auto& curve = restored.Value().rows[0].segments[0];
    Require(geometry::Distance(curve.StartPoint(), {8, 0, 0}) < 1e-8
        && geometry::Distance(curve.EndPoint(), {3, 0, 0}) < 1e-8,
        "区間と向きが同じに戻る");
}

KACHA_V2_TEST(guide_table_build, saved_planar_arcs_recover_only_unambiguous_line_overruns)
{
    using namespace kachakacha::v2;
    for (const double rightEnd : {18.5, 19.5, 19.0}) {
        Fixture fixture;
        const auto outer = CurveSegment::MakeCircularArc(
            {0, 0, 0}, {0, 0, 1}, {1, 0, 0}, 20, 0, std::numbers::pi).Value();
        const auto inner = CurveSegment::MakeCircularArc(
            {0, 0, 0}, {0, 0, 1}, {1, 0, 0}, 19, 0, std::numbers::pi).Value();
        const auto left = CurveSegment::MakeLine({-20, 0, 0}, {-18.5, 0, 0}).Value();
        const auto right = CurveSegment::MakeLine({20, 0, 0}, {rightEnd, 0, 0}).Value();

        GuideTable saved;
        saved.method = GuideSurfaceMethod::PlanarBoundary;
        modeling::GuideTableRow row;
        row.role = ChainRole::OuterBoundary;
        row.sourceWireIds = {fixture.AddCurve(outer, "outer"), fixture.AddCurve(left, "left"),
            fixture.AddCurve(inner, "inner"), fixture.AddCurve(right, "right")};
        row.segments = {outer, left, geometry::ReverseCurve(inner).Value(),
            geometry::ReverseCurve(right).Value()};
        saved.rows.push_back(row);
        const auto scene = fixture.Scene();
        const auto definition = DefinitionFromGuideTable(saved, scene, 1.0e-6);
        Require(definition.HasValue(), "full line references are saved");
        const auto reopened = GuideTableFromDefinition(fixture.document, {}, definition.Value());
        Require(reopened.HasValue(), "hidden inputs are read from their saved features");

        const auto& curves = reopened.Value().rows.front().segments;
        if (rightEnd > 19.0) {
            Require(geometry::Distance(curves[1].EndPoint(), left.EndPoint()) < 1.0e-9,
                "a real gap elsewhere leaves the original boundary intact");
            Require(geometry::Distance(curves[3].StartPoint(), right.EndPoint()) < 1.0e-9,
                "the short line is never extended across a gap");
            continue;
        }
        Require(geometry::Distance(curves[1].EndPoint(), inner.EndPoint()) < 1.0e-9,
            "the left overrun ends at the inner arc");
        Require(geometry::Distance(curves[3].StartPoint(), inner.StartPoint()) < 1.0e-9,
            "the opposite line is restored in the directed loop");
        Require(curves[0].Radius() == 20 && curves[2].Radius() == 19, "radii are unchanged");
        const auto& tolerance = fixture.document.Snapshot().settings.tolerance;
        const auto request = modeling::ToGuideSurfaceRequest(reopened.Value(), tolerance);
        Require(request.HasValue()
                && modeling::AnalyzeGuideSurfaceRequest(request.Value(), tolerance).HasValue(),
            "the recovered contour passes normal planar guide analysis");
        const auto originalLeft = GuideSelectionOf(fixture.document, {}, row.sourceWireIds[1]);
        Require(originalLeft && geometry::Distance(originalLeft->segments[0].EndPoint(),
                left.EndPoint()) < 1.0e-9, "the document still has the full source line");
        Require(definition.Value().chains[0].segments[1].endParameter == 1.0,
            "the stored reference interval still covers the full wire");
    }
}

KACHA_V2_TEST(guide_table_build, reversed_spline_boundary_ranges_keep_the_source_reference)
{
    using namespace kachakacha::v2;
    Fixture fixture;
    const auto spline = CurveSegment::MakeCubicBSpline({{-8, 0, 0}, {-5, 0, 0}, {-2, 1, 0},
        {2, 3, 0}, {5, 3, 0}, {8, 3, 0}}).Value();
    const auto id = fixture.AddCurve(spline, "opening spline");
    const auto scene = fixture.Scene();
    auto range = geometry::ExtractCurveRange(spline, 0.12, 0.92).Value();
    Require(range.size() == 3, "partial ends and a full interior span");
    std::reverse(range.begin(), range.end());
    for (auto& segment : range) segment = geometry::ReverseCurve(segment).Value();

    GuideTable table;
    table.method = GuideSurfaceMethod::BoundaryFill;
    modeling::GuideTableRow row;
    row.role = ChainRole::BoundarySide;
    row.sourceWireIds = {id};
    row.segments = range;
    table.rows.push_back(row);
    const auto definition = DefinitionFromGuideTable(table, scene, 1e-6);
    Require(definition.HasValue(), "exact fragments refer to the original spline");
    const auto& refs = definition.Value().chains.front();
    Require(refs.segments.size() == 3 && std::all_of(refs.segments.begin(), refs.segments.end(),
        [&](const auto& ref) { return ref.entityId == id && ref.segmentId == scene.curves.front().segmentId; }),
        "each fragment references the same stored source segment");
    Require(refs.reversed == std::vector<bool>{true, true, true}, "saved curve directions");
    const auto restored = GuideTableFromDefinition(fixture.document, {}, definition.Value());
    Require(restored.HasValue() && restored.Value().rows.at(0).segments.size() == range.size(), "rebuild the saved ranges");
    for (std::size_t i = 0; i < range.size(); ++i) {
        const auto& segment = restored.Value().rows[0].segments[i];
        for (double t : {0.0, 0.25, 0.5, 0.75, 1.0})
            Require(geometry::Distance(segment.Evaluate(t), range[i].Evaluate(t)) < 1e-8, "reopened fragment matches");
    }
}

KACHA_V2_TEST(guide_table_build, dense_rail_references_prefer_exact_segments)
{
    using namespace kachakacha::v2;
    Fixture fixture;
    const auto id=fixture.AddLine({0,0,0},{.004,0,0},"rail");
    auto scene=fixture.Scene();
    for(int i=1;i<4;++i)scene.curves.push_back({id,
        fixture.ids.NextTyped<base::IdKind::Segment>(),
        CurveSegment::MakeLine({i*.004,0,0},{(i+1)*.004,0,0}).Value()});
    GuideTable table;table.method=GuideSurfaceMethod::RuledSections;
    modeling::GuideTableRow row;row.role=ChainRole::Section;row.sourceWireIds={id};
    for(const auto& curve:scene.curves)row.segments.push_back(curve.segment);
    table.rows.push_back(row);
    const auto stored=DefinitionFromGuideTable(table,scene,.01);
    Require(stored.HasValue(),"許容値より短い区間も参照を保存できる");
    const auto& refs=stored.Value().chains.front().segments;
    Require(refs.size()==scene.curves.size(),"全区間を保存");
    for(std::size_t i=0;i<refs.size();++i)
        Require(refs[i].segmentId==scene.curves[i].segmentId,"隣の短い区間へ化けない");
}

KACHA_V2_TEST(guide_table_build, おまかせは2本でルールド3本でロフト)
{
    Fixture fixture;
    const auto a = fixture.AddLine({0, 0, 0}, {100, 0, 0}, "a");
    const auto b = fixture.AddLine({0, 50, 0}, {100, 50, 10}, "b");
    const auto c = fixture.AddLine({0, 100, 0}, {100, 100, 0}, "c");
    const auto scene = fixture.Scene();
    const auto two = AutoSectionTable(fixture.document, scene, {a, b});
    Require(two.diagnostics.empty(), "2本は通る");
    RequireEqual(std::to_string(two.sections), std::string("2"), "断面2");
    Require(two.table.method == GuideSurfaceMethod::RuledSections, "2本はルールド");
    const auto three = AutoSectionTable(fixture.document, scene, {a, b, c});
    RequireEqual(std::to_string(three.sections), std::string("3"), "断面3");
    Require(three.table.method == GuideSurfaceMethod::LoftSections, "3本はロフト");
}

KACHA_V2_TEST(guide_table_build, 役割と向きと作り方が作り直しで戻る)
{
    Fixture fixture;
    const auto u1 = fixture.AddLine({0, 0, 0}, {100, 0, 0}, "u1");
    const auto u2 = fixture.AddLine({0, 100, 0}, {100, 100, 0}, "u2");
    const auto s1 = fixture.AddLine({0, 0, 0}, {0, 100, 0}, "s1");
    const auto s2 = fixture.AddLine({100, 0, 0}, {100, 100, 0}, "s2");
    const auto scene = fixture.Scene();
    GuideTable table;
    table.method = GuideSurfaceMethod::GuidedLoft;
    const auto add = [&](ChainRole role, EntityId id) {
        const auto chosen = GuideSelectionOf(fixture.document, scene, id);
        Require(chosen.has_value(), "線が拾える");
        const auto added = kachakacha::v2::modeling::AddSelectionAsNewRow(table, role, *chosen);
        Require(added.HasValue(), "行が足せる");
        table = added.Value();
    };
    add(ChainRole::GuideU, u1);
    add(ChainRole::GuideU, u2);
    add(ChainRole::Section, s1);
    add(ChainRole::Section, s2);
    const auto reversed = kachakacha::v2::modeling::ReverseRow(table, 1);
    Require(reversed.HasValue(), "2行目を逆にできる");
    table = reversed.Value();

    const auto definition = DefinitionFromGuideTable(table);
    RequireEqual(std::to_string(definition.roles.size()), std::string("4"), "役割4つ");
    RequireEqual(std::to_string(definition.method),
        std::to_string(static_cast<int>(GuideSurfaceMethod::GuidedLoft)), "作り方");

    const auto rebuilt = GuideTableFromDefinition(fixture.document, scene, definition);
    Require(rebuilt.HasValue(), "作り直せる");
    const GuideTable& again = rebuilt.Value();
    Require(again.method == GuideSurfaceMethod::GuidedLoft, "作り方が戻る");
    RequireEqual(std::to_string(again.rows.size()), std::string("4"), "行数が戻る");
    Require(again.rows[0].role == ChainRole::GuideU, "1行目は外形U");
    Require(again.rows[2].role == ChainRole::Section, "3行目は断面");
    Require(again.rows[1].reversed, "2行目は逆のまま");
    Require(!again.rows[0].reversed, "1行目は正のまま");
    // 逆にした行は、線の向きも逆で戻る(始点が x=100 側)。
    Require(again.rows[1].segments.front().StartPoint().x > 99.0, "逆向きの線で戻る");
    Require(GuideTableInputIds(again).size() == 4, "入力の id が4つ");
}

// 「面にする」は輪をたどる向きに最初の線を逆にしてから 2 本目を足す。保存した作り方には
// その逆が残らないので、作り直しで 2 本目が行の端につながらず UI-R005 になっていた
// (オーナー報告 2026-09-29: 面が一覧に残ったまま 3D から消える)。行を逆にして足し直す。
KACHA_V2_TEST(guide_table_build, 最初の線が逆向きに引かれた行も作り直しで同じ形に戻る)
{
    Fixture fixture;
    const auto a = fixture.AddLine({10, 0, 0}, {0, 0, 0}, "a");   // 輪と逆向きに引いた線
    const auto b = fixture.AddLine({0, 0, 0}, {0, 10, 0}, "b");
    const auto scene = fixture.Scene();
    const auto& tolerance = fixture.document.Snapshot().settings.tolerance;
    // 作ったときの行: a を逆にしてから b を足す(始点 (0,0) → 終点 (0,10) ではなく
    // 始点 (10,0)... ではない。a 逆 = (0,0)→(10,0) では b が付かないので、輪の向きは (10,0)→(0,0)→(0,10))。
    GuideTable table;
    table.method = GuideSurfaceMethod::FourEdgePatch;
    auto chosenA = GuideSelectionOf(fixture.document, scene, a);
    auto chosenB = GuideSelectionOf(fixture.document, scene, b);
    Require(chosenA.has_value() && chosenB.has_value(), "線が拾える");
    // a は引いた向き (10,0)→(0,0) のままで b がつながる。逆に引いた側を試すため、
    // 行の最初を「b を逆にしたもの」にして a を足す: (0,10)→(0,0) → a 逆 (0,0)→(10,0)。
    GuideTableSelection bFlipped;
    bFlipped.sourceWireId = chosenB->sourceWireId;
    bFlipped.label = chosenB->label;
    bFlipped.segments.push_back(
        kachakacha::v2::geometry::ReverseCurve(chosenB->segments.front()).Value());
    auto made = kachakacha::v2::modeling::AddSelectionAsNewRow(table, ChainRole::BoundarySide, bFlipped);
    Require(made.HasValue(), "逆にした b で行が始まる");
    auto appended = AppendSelectionToRow(made.Value(), 0, *chosenA, tolerance);
    Require(appended.HasValue(), "a が足せる(引いた向きと逆でも足すときにそろう)");
    table = appended.Value();
    const auto start = table.rows[0].segments.front().StartPoint();
    const auto end = table.rows[0].segments.back().EndPoint();
    Require(std::abs(start.y - 10.0) < 1.0e-9 && std::abs(end.x - 10.0) < 1.0e-9,
        "作ったときの行は (0,10) → (0,0) → (10,0)");

    // 保存 → 作り直し。前は b を引いた向きのまま始めて a が付かず UI-R005 だった。
    auto definition = DefinitionFromGuideTable(table);
    for (int round = 0; round < 2; ++round) {
        const auto rebuilt = GuideTableFromDefinition(fixture.document, scene, definition);
        Require(rebuilt.HasValue(), "作り直せる(" + std::to_string(round + 1) + " 回目)");
        const auto& row = rebuilt.Value().rows[0];
        RequireEqual(std::to_string(row.segments.size()), std::string("2"), "線 2 本");
        const auto s2 = row.segments.front().StartPoint();
        const auto e2 = row.segments.back().EndPoint();
        const bool same = std::abs(s2.y - 10.0) < 1.0e-9 && std::abs(e2.x - 10.0) < 1.0e-9;
        const bool mirrored = std::abs(s2.x - 10.0) < 1.0e-9 && std::abs(e2.y - 10.0) < 1.0e-9;
        Require(same || mirrored, "同じ輪をたどる行に戻る(向きは問わない)");
        Require((row.segments.front().EndPoint() - row.segments.back().StartPoint()).Length() < 1.0e-9,
            "2 本が (0,0) でつながっている");
        definition = DefinitionFromGuideTable(rebuilt.Value());
    }
}

KACHA_V2_TEST(guide_table_build, 元の線が消えていれば理由を出して断る)
{
    Fixture fixture;
    const auto a = fixture.AddLine({0, 0, 0}, {100, 0, 0}, "a");
    const auto b = fixture.AddLine({0, 50, 0}, {100, 50, 0}, "b");
    const auto scene = fixture.Scene();
    auto definition = DefinitionFromGuideTable(AutoSectionTable(fixture.document, scene,
        {a, b}).table);
    definition.chains[1].segments.front().entityId =
        fixture.ids.NextTyped<kachakacha::v2::base::IdKind::Entity>();
    const auto rebuilt = GuideTableFromDefinition(fixture.document, scene, definition);
    Require(!rebuilt.HasValue(), "消えた線では作り直せない");
    RequireEqual(rebuilt.Diagnostics().front().code, std::string("GEO-R002"), "理由の番号");
}

KACHA_V2_TEST(guide_table_build, 既存行への追加は逆向きの線も受ける)
{
    Fixture fixture;
    const auto a = fixture.AddLine({0, 0, 0}, {100, 0, 0}, "a");
    // b は a の終点から離れる向きではなく、終点へ向かう向きで描かれている。
    const auto b = fixture.AddLine({100, 100, 0}, {100, 0, 0}, "b");
    const auto scene = fixture.Scene();
    GuideTable table;
    table.method = GuideSurfaceMethod::GuidedLoft;
    const auto first = kachakacha::v2::modeling::AddSelectionAsNewRow(table, ChainRole::GuideU,
        *GuideSelectionOf(fixture.document, scene, a));
    table = first.Value();
    const auto& tolerance = fixture.document.Snapshot().settings.tolerance;
    const auto appended = AppendSelectionToRow(table, 0,
        *GuideSelectionOf(fixture.document, scene, b), tolerance);
    Require(appended.HasValue(), "逆向きでもつながる");
    RequireEqual(std::to_string(appended.Value().rows[0].segments.size()), std::string("2"),
        "線が2本になる");
    Require(appended.Value().rows[0].segments.back().EndPoint().y > 99.0, "終点が続く側");
}

KACHA_V2_TEST(guide_table_build, 離した面は元の面の行と距離を持つ)
{
    Fixture fixture;
    GuideTable table;
    table.method = GuideSurfaceMethod::OffsetGuide;
    table.offsetDistanceMm = 2.5;
    const EntityId surface = fixture.ids.NextTyped<kachakacha::v2::base::IdKind::Entity>();
    const auto added = kachakacha::v2::modeling::AddSourceSurfaceRow(table, surface, "面");
    Require(added.HasValue(), "元の面の行が入る");
    table = added.Value();
    const auto twice = kachakacha::v2::modeling::AddSourceSurfaceRow(table, surface, "面");
    Require(!twice.HasValue(), "2枚目は断る");
    RequireEqual(twice.Diagnostics().front().code, std::string("UI-R010"), "理由の番号");
    const auto request = kachakacha::v2::modeling::ToGuideSurfaceRequest(table,
        fixture.document.Snapshot().settings.tolerance);
    Require(request.HasValue(), "要求になる");
    Require(request.Value().offsetDistanceMm == 2.5, "距離が渡る");
    Require(request.Value().chains.front().role == ChainRole::SourceSurface, "役割が渡る");
    const auto definition = DefinitionFromGuideTable(table);
    Require(definition.offsetDistanceMm == 2.5, "距離が保存の形へ写る");
}

KACHA_V2_TEST(guide_table_build, boundary_holes_retain_multiple_native_support_rows)
{
    Fixture fixture;
    GuideTable table;
    table.method = GuideSurfaceMethod::BoundaryFill;
    const auto a = fixture.ids.NextTyped<kachakacha::v2::base::IdKind::Entity>();
    const auto b = fixture.ids.NextTyped<kachakacha::v2::base::IdKind::Entity>();
    const auto first = kachakacha::v2::modeling::AddSourceSurfaceRow(table, a, "front");
    Require(first.HasValue(), "first native support");
    const auto second = kachakacha::v2::modeling::AddSourceSurfaceRow(first.Value(), b, "side");
    Require(second.HasValue(), "adjacent native support");
    const auto definition = DefinitionFromGuideTable(second.Value());
    Require(definition.chains.size() == 2, "both supports enter the saved definition");
    Require(definition.roles.size() == 2, "both native support roles are saved");
    for (const auto role : definition.roles)
        Require(role == static_cast<int>(ChainRole::SourceSurface), "native support role");
    auto complete=second.Value();
    kachakacha::v2::modeling::GuideTableRow boundary;
    boundary.role=ChainRole::BoundarySide;boundary.sourceWireIds={a};
    const std::vector<Vector3> points={{0,0,0},{10,0,0},{10,10,0},{0,10,0},{0,0,0}};
    for(std::size_t i=1;i<points.size();++i)boundary.segments.push_back(CurveSegment::MakeLine(points[i-1],points[i]).Value());
    complete.rows.push_back(boundary);
    const auto request = kachakacha::v2::modeling::ToGuideSurfaceRequest(complete,
        fixture.document.Snapshot().settings.tolerance);
    Require(request.HasValue() && request.Value().chains.size() == 3, "both supports enter the kernel request");
}

KACHA_V2_TEST(guide_table_build, 回転体の軸と角度は表から要求と保存の形へ渡る)
{
    GuideTable table;
    table.method = GuideSurfaceMethod::Revolve;
    table.revolveAxisPoint = {1.0, 2.0, 3.0};
    table.revolveAxisDirection = {0.0, 1.0, 0.0};
    table.revolveAngleRad = 1.5;
    const auto definition = DefinitionFromGuideTable(table);
    Require(definition.method == static_cast<int>(GuideSurfaceMethod::Revolve), "作り方");
    Require(definition.revolveAxisPoint.x == 1.0 && definition.revolveAxisDirection.y == 1.0
            && definition.revolveAngleRad == 1.5,
        "軸と角度が保存の形へ写る");
    Require(kachakacha::v2::modeling::RoleUsedByMethod(GuideSurfaceMethod::Revolve,
                ChainRole::Section),
        "回転体は断面の役割を使う");
}

KACHA_V2_TEST_MAIN("guide_table_build")

// ---------------------------------------------------------------------------
// 境界面: 外周の輪と、面が必ず通る線に分ける(オーナー方針 2026-09-22)。
// ---------------------------------------------------------------------------

namespace {

using kachakacha::v2::app::SplitOuterLoop;
using kachakacha::v2::modeling::GuideTableSelection;

[[nodiscard]] GuideTableSelection LineSelection(Vector3 a, Vector3 b, const std::string& name)
{
    // 線ごとに別のワイヤー。同じ ID だと「すでに別の行に入っています」になる。
    static DeterministicIdGenerator wires{91};
    GuideTableSelection selection;
    selection.sourceWireId = wires.NextTyped<kachakacha::v2::base::IdKind::Entity>();
    selection.label = name;
    selection.segments.push_back(CurveSegment::MakeLine(a, b).Value());
    return selection;
}

[[nodiscard]] kachakacha::v2::geometry::GeometryTolerance SplitTolerance()
{
    return {};
}

} // namespace

KACHA_V2_TEST(outer_loop, 外周6本と上下の頂点を結ぶ円弧は外周と通る線に分かれる)
{
    // オーナー報告の形:上の頂点と下の頂点を円弧が結び、そこで 3 本が集まる。
    // 全部を 1 本の輪にしようとして GEO-W002(枝分かれ)で止まっていた。
    const Vector3 top{0, 0, 50}, left{-40, 0, 10}, lowLeft{-30, 10, 0}, bottom{0, 5, 0},
        lowRight{30, 10, 0}, right{45, 0, 10};
    std::vector<GuideTableSelection> selections{
        LineSelection(top, left, "a"), LineSelection(left, lowLeft, "b"),
        LineSelection(lowLeft, bottom, "c"), LineSelection(bottom, lowRight, "d"),
        LineSelection(lowRight, right, "e"), LineSelection(right, top, "f")};
    GuideTableSelection arc = LineSelection(top, bottom, "arc");
    arc.segments.clear();
    arc.segments.push_back(
        kachakacha::v2::geometry::ArcThroughThreePoints(top, {0, -12, 25}, bottom).Value());
    selections.insert(selections.begin() + 2, arc);   // 並びの途中に混ぜても同じ答え
    const auto split = SplitOuterLoop(selections, SplitTolerance());
    Require(split.HasValue(), "分けられる");
    Require(split.Value().loop.size() == 6, "外周は直線6本");
    Require(split.Value().passThrough.size() == 1, "通る線は1本");
    Require(split.Value().passThrough.front() == 2, "通る線は円弧");
}

KACHA_V2_TEST(outer_loop, 外周の辺の途中にT字で当たる線は通る線になる)
{
    // オーナー報告の 2 枚目:縦の線の下端が外周の斜めの辺の途中に当たっている。
    const Vector3 a{0, 0, 0}, b{20, 20, 0}, c{50, 20, 0}, d{60, -30, 0};
    std::vector<GuideTableSelection> selections{LineSelection(a, b, "b3"),
        LineSelection(b, c, "b4"), LineSelection(c, d, "b1"), LineSelection(d, a, "b5"),
        // b の真下へ。下端 (20, -10) は辺 d→a の途中(端点ではない)。
        LineSelection(b, {20, -10, 0}, "b2")};
    const auto split = SplitOuterLoop(selections, SplitTolerance());
    Require(split.HasValue(), "分けられる");
    Require(split.Value().loop.size() == 4, "外周は4本");
    Require(split.Value().passThrough.size() == 1, "通る線は1本");
    Require(split.Value().passThrough.front() == 4, "通る線は縦の線");
}

KACHA_V2_TEST(outer_loop, 閉じた輪が無ければ理由を言う)
{
    std::vector<GuideTableSelection> selections{LineSelection({0, 0, 0}, {10, 0, 0}, "a"),
        LineSelection({10, 0, 0}, {10, 10, 0}, "b"), LineSelection({10, 10, 0}, {3, 9, 0}, "c")};
    const auto split = SplitOuterLoop(selections, SplitTolerance());
    Require(!split.HasValue(), "輪が無いので分けられない");
    RequireEqual(split.Diagnostics().front().code, std::string("UI-R011"), "理由のコード");
}

KACHA_V2_TEST(outer_loop, 境界面の表は外周の辺ごとの行と通る線の行になる)
{
    const Vector3 a{0, 0, 0}, b{40, 0, 0}, c{40, 40, 0}, d{0, 40, 0};
    std::vector<GuideTableSelection> selections{LineSelection(a, b, "1"),
        LineSelection(b, c, "2"), LineSelection(c, d, "3"), LineSelection(d, a, "4"),
        LineSelection({20, 0, 0}, {20, 40, 0}, "mid")};
    GuideTable table;
    table.method = GuideSurfaceMethod::BoundaryFill;
    const auto filled = kachakacha::v2::app::AddBoundaryFillRows(table, selections,
        SplitTolerance());
    Require(filled.HasValue(), "表が作れる");
    // 外周は 1 本ずつの行(辺ごとに連続条件を持てる)、通る線は最後。
    Require(filled.Value().rows.size() == 5, "外周4行 + 通る線1行");
    for (std::size_t row = 0; row < 4; ++row) {
        Require(filled.Value().rows[row].role == ChainRole::BoundarySide, "外周は境界辺");
    }
    Require(filled.Value().rows[4].role == ChainRole::GuideU, "最後は通る線");
}
