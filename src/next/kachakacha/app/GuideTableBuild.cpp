#include "kachakacha/app/GuideTableBuild.h"
#include "kachakacha/app/PlanarBoundaryAlignment.h"

#include "kachakacha/base/Diagnostic.h"
#include "kachakacha/domain/Entity.h"
#include "kachakacha/geometry/WireEdit.h"
#include "kachakacha/geometry/WireChain.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <utility>

namespace kachakacha::v2::app {

using base::Diagnostic;
using base::EntityId;
using base::MakeError;
using base::Result;
using domain::CreateGuideSurfaceDefinition;
using domain::EntityKind;
using modeling::ChainRole;
using modeling::GuideSurfaceMethod;
using modeling::GuideTable;
using modeling::GuideTableSelection;

std::optional<GuideTableSelection> GuideSelectionOf(const document::Document& document,
    const modeling::SnapScene& scene, const EntityId& wireId)
{
    const auto* entity = document.FindEntity(wireId);
    if (entity == nullptr || entity->kind != EntityKind::Wire) {
        return std::nullopt;
    }
    GuideTableSelection chosen;
    chosen.sourceWireId = wireId;
    chosen.label = entity->displayName;
    for (const auto& curve : scene.curves) {
        if (curve.entityId == wireId) {
            chosen.segments.push_back(curve.segment);
        }
    }
    if (chosen.segments.empty()) {
        // 隠した線(回転体の断面の写しなど)は場面に無い。作り方が持つ線をそのまま使う。
        // 無ければ、面を作り直せない(隠した線を使った面が開き直せなかった)。
        const auto* feature = document.FindFeature(entity->createdBy);
        const auto* wire = feature != nullptr
            ? std::get_if<domain::CreateWireDefinition>(&feature->definition)
            : nullptr;
        if (wire != nullptr) {
            chosen.segments = wire->segments;
        }
    }
    if (chosen.segments.empty()) {
        return std::nullopt;
    }
    return chosen;
}

GuideTableDraft AutoSectionTable(const document::Document& document,
    const modeling::SnapScene& scene, const std::vector<EntityId>& wireIds)
{
    GuideTableDraft made;
    // 作り方は断面の数で決まる。2本なら渡すだけ(ルールド)、3本以上なら
    // なめらかに通す(ロフト)。2本にロフトは使えないし、
    // 3本をルールドで渡すと真ん中の断面が捨てられる。
    made.table.method = GuideSurfaceMethod::RuledSections;
    for (const auto& id : wireIds) {
        const auto chosen = GuideSelectionOf(document, scene, id);
        if (!chosen.has_value()) {
            continue;
        }
        const auto added = modeling::AddSelectionAsNewRow(made.table, ChainRole::Section,
            *chosen);
        if (!added.HasValue()) {
            made.diagnostics = added.Diagnostics();
            return made;
        }
        made.table = added.Value();
        ++made.sections;
    }
    if (made.sections >= 3) {
        const auto switched = modeling::SetGuideTableMethod(made.table,
            GuideSurfaceMethod::LoftSections);
        if (!switched.HasValue()) {
            made.diagnostics = switched.Diagnostics();
            return made;
        }
        made.table = switched.Value();
    }
    return made;
}

namespace {

// A saved full-length line may extend past the endpoint of its adjacent arc.
// Recover the common interval on a copy of the boundary. The source line and
// the stored references still represent the user's full-length wire.
void RestorePlanarLineOverruns(GuideTable& table, double toleranceMm)
{
    using geometry::CurveKind;
    using geometry::Distance;
    using geometry::Dot;
    if (table.method != GuideSurfaceMethod::PlanarBoundary) return;

    for (auto& row : table.rows) {
        const auto& source = row.segments;
        if ((row.role != ChainRole::OuterBoundary && row.role != ChainRole::HoleBoundary)
            || source.size() < 3) continue;

        std::vector<geometry::CurveSegment> boundary;
        for (std::size_t i = 0; i < source.size(); ++i) {
            const auto& line = source[i];
            const auto& previous = source[(i + source.size() - 1) % source.size()];
            const auto& next = source[(i + 1) % source.size()];
            if (line.Kind() != CurveKind::Line || previous.Kind() != CurveKind::CircularArc
                || next.Kind() != CurveKind::CircularArc) continue;

            const auto start = line.StartPoint();
            const auto end = line.EndPoint();
            const auto direction = end - start;
            const auto junctionBefore = previous.EndPoint();
            const auto junctionAfter = next.StartPoint();
            const bool startJoined = Distance(start, junctionBefore) <= toleranceMm;
            const bool endJoined = Distance(end, junctionAfter) <= toleranceMm;
            if (startJoined == endJoined) continue;

            const auto junction = startJoined ? junctionAfter : junctionBefore;
            const double position = Dot(junction - start, direction) / direction.LengthSquared();
            if (!(position > 0.0 && position < 1.0)
                || Distance(start + direction * position, junction) > toleranceMm
                || Distance(junction, startJoined ? start : end) <= toleranceMm) continue;

            const auto shortened = geometry::CurveSegment::MakeLine(
                startJoined ? start : junction, endJoined ? end : junction);
            if (!shortened.HasValue()) continue;
            if (boundary.empty()) boundary = source;
            boundary[i] = shortened.Value();
        }

        if (boundary.empty()) continue;
        bool closed = true;
        auto previousEnd = boundary.back().EndPoint();
        for (const auto& curve : boundary) {
            closed = closed && Distance(previousEnd, curve.StartPoint()) <= toleranceMm;
            previousEnd = curve.EndPoint();
        }
        if (closed) row.segments = std::move(boundary);
    }
}

bool MatchesPlanarHoleRows(const GuideTable& table, const detail::PlanarBoundaryAlignment& alignment,
    const geometry::GeometryTolerance& tolerance)
{
    std::size_t start = 0;
    for (const auto& row : table.rows) {
        const auto end = start + row.segments.size();
        detail::PlanarAlignmentLoop loop;
        auto previous = alignment.curves[end - 1].EndPoint();
        for (auto index = start; index < end; ++index) {
            const auto& curve = alignment.curves[index];
            if (geometry::Distance(previous, curve.StartPoint()) > tolerance.modelLinearMm) return false;
            previous = curve.EndPoint();
            loop.Include(alignment, index);
        }
        if (!loop.CanAlign(row.role == ChainRole::OuterBoundary, alignment.repairsGap,
                tolerance.modelLinearMm)) return false;
        start = end;
    }
    return true;
}

void RestorePlanarHoleAlignment(GuideTable& table, const geometry::GeometryTolerance& tolerance)
{
    if (table.method != GuideSurfaceMethod::PlanarBoundary || table.rows.size() < 2) return;
    std::vector<const geometry::CurveSegment*> curves;
    bool open = false;
    for (const auto& row : table.rows) {
        if ((row.role != ChainRole::OuterBoundary && row.role != ChainRole::HoleBoundary) || row.segments.empty()) return;
        auto previous = row.segments.back().EndPoint();
        for (const auto& curve : row.segments) {
            open = open || geometry::Distance(previous, curve.StartPoint()) > tolerance.modelLinearMm;
            previous = curve.EndPoint();
            curves.push_back(&curve);
        }
    }
    if (std::count_if(table.rows.begin(), table.rows.end(), [](const auto& row) {
            return row.role == ChainRole::OuterBoundary;
        }) != 1) return;

    for (const auto* reference : detail::PlanarBoundaryReferenceArcs(curves)) {
        if (!open && std::all_of(curves.begin(), curves.end(), [&](const auto* curve) {
                return detail::BoundaryPlaneDeviation(*curve, *reference) <= tolerance.modelLinearMm;
            })) return;
        auto alignment = detail::ProjectPlanarBoundaryEnds(curves, *reference, tolerance);
        if (alignment && alignment->maximumMovementMm <= tolerance.modelLinearMm && !alignment->repairsGap)
            return;
        if (!alignment || !alignment->closesAllEnds || !MatchesPlanarHoleRows(table, *alignment, tolerance)) continue;
        std::size_t index = 0;
        for (auto& row : table.rows) for (auto& curve : row.segments)
            curve = std::move(alignment->curves[index++]);
        return;
    }
}

[[nodiscard]] Result<GuideTable> AddDefinitionRow(const document::Document& document,
    const modeling::SnapScene& scene, GuideTable table, ChainRole role,
    const domain::WireChainRef& chain, std::size_t rowNumber)
{
    const std::string where = std::to_string(rowNumber) + "行目";
    if (chain.segments.empty()) {
        return Result<GuideTable>::Failure(MakeError("GEO-R001",
            "保存した作り方に、元の線が無い行があります。", where));
    }
    if (role == ChainRole::SourceSurface) {
        const auto* entity = document.FindEntity(chain.segments.front().entityId);
        if (entity == nullptr || (entity->kind != EntityKind::GuideSurface
            && !(table.method==GuideSurfaceMethod::BoundaryFill&&entity->kind==EntityKind::Part))) {
            return Result<GuideTable>::Failure(MakeError("GEO-R002",
                "保存した作り方が指す元の面が、文書にありません。", where));
        }
        return modeling::AddSourceSurfaceRow(table, entity->id, entity->displayName);
    }
    const auto& tolerance = document.Snapshot().settings.tolerance;
    if (!chain.segments.front().segmentId.IsNil()) {
        const auto selected = ResolveGuideSegmentChain(document, scene, chain);
        if (!selected.HasValue()) return Result<GuideTable>::Failure(selected.Diagnostics());
        auto next = table;
        modeling::GuideTableRow restored;
        restored.role = role;
        restored.reversed = chain.rowReversed;
        restored.segments = selected.Value().segments;
        next.rows.push_back(std::move(restored));
        auto& row = next.rows.back();
        row.sourceWireIds.clear();
        for (const auto& ref : chain.segments) {
            if (std::find(row.sourceWireIds.begin(), row.sourceWireIds.end(), ref.entityId)
                == row.sourceWireIds.end()) {
                row.sourceWireIds.push_back(ref.entityId);
                const auto* entity = document.FindEntity(ref.entityId);
                row.sourceLabels.push_back(entity ? entity->displayName : "境界");
            }
        }
        return Result<GuideTable>::Success(std::move(next));
    }
    bool first = true;
    for (const auto& ref : chain.segments) {
        const auto chosen = GuideSelectionOf(document, scene, ref.entityId);
        if (!chosen.has_value()) {
            return Result<GuideTable>::Failure(MakeError("GEO-R002",
                "保存した作り方が指す線が、文書にありません。",
                where + ": " + ref.entityId.ToString()));
        }
        const auto added = first
            ? modeling::AddSelectionAsNewRow(table, role, *chosen)
            : AppendSelectionToRow(table, table.rows.size() - 1, *chosen, tolerance);
        if (!added.HasValue()) {
            return added;
        }
        table = added.Value();
        first = false;
    }
    const bool reversed = !chain.reversed.empty() && chain.reversed.front();
    if (reversed) {
        return modeling::ReverseRow(table, table.rows.size() - 1);
    }
    return Result<GuideTable>::Success(std::move(table));
}

} // namespace

Result<GuideTable> GuideTableFromDefinition(const document::Document& document,
    const modeling::SnapScene& scene, const CreateGuideSurfaceDefinition& definition)
{
    if (definition.roles.size() != definition.chains.size()) {
        return Result<GuideTable>::Failure(MakeError("GEO-R001",
            "保存した作り方の役割と線の数が合いません。",
            std::to_string(definition.roles.size()) + " 役割、"
                + std::to_string(definition.chains.size()) + " 鎖"));
    }
    GuideTable table;
    table.method = static_cast<GuideSurfaceMethod>(definition.method);
    table.offsetDistanceMm = definition.offsetDistanceMm;
    table.revolveAxisPoint = definition.revolveAxisPoint;
    table.revolveAxisDirection = definition.revolveAxisDirection;
    table.revolveAngleRad = definition.revolveAngleRad;
    table.lockSectionOrder = definition.lockSectionOrder;
    table.selectedOpeningsOnly = definition.selectedOpeningsOnly;
    table.fourEdgeStyle = static_cast<modeling::FourEdgeStyle>(
        std::clamp(definition.fourEdgeStyle, 0, 3));
    for (std::size_t index = 0; index < definition.chains.size(); ++index) {
        const auto role = static_cast<ChainRole>(definition.roles[index]);
        auto added = AddDefinitionRow(document, scene, std::move(table), role,
            definition.chains[index], index + 1);
        if (!added.HasValue()) {
            return added;
        }
        table = added.Value();
        // 連続条件と支持面(古い文書には無い = G0)。
        if (index < definition.continuity.size()) {
            table.rows.back().continuity = static_cast<modeling::SurfaceContinuity>(
                std::clamp(definition.continuity[index], 0, 2));
        }
        if (index < definition.supportSurfaces.size()) {
            table.rows.back().supportSurfaceId = definition.supportSurfaces[index];
        }
    }
    RestorePlanarHoleAlignment(table, document.Snapshot().settings.tolerance);
    RestorePlanarLineOverruns(table, document.Snapshot().settings.tolerance.modelLinearMm);
    return Result<GuideTable>::Success(std::move(table));
}

CreateGuideSurfaceDefinition DefinitionFromGuideTable(const GuideTable& table)
{
    CreateGuideSurfaceDefinition definition;
    definition.method = static_cast<int>(table.method);
    definition.offsetDistanceMm = table.offsetDistanceMm;
    definition.revolveAxisPoint = table.revolveAxisPoint;
    definition.revolveAxisDirection = table.revolveAxisDirection;
    definition.revolveAngleRad = table.revolveAngleRad;
    definition.lockSectionOrder = table.lockSectionOrder;
    definition.selectedOpeningsOnly = table.selectedOpeningsOnly;
    definition.fourEdgeStyle = static_cast<int>(table.fourEdgeStyle);
    bool anyContinuity = false;
    for (const auto& row : table.rows) {
        anyContinuity = anyContinuity || row.continuity != modeling::SurfaceContinuity::G0
            || !row.supportSurfaceId.IsNil();
    }
    for (const auto& row : table.rows) {
        if (anyContinuity) {
            definition.continuity.push_back(static_cast<int>(row.continuity));
            definition.supportSurfaces.push_back(row.supportSurfaceId);
        }
        definition.roles.push_back(static_cast<int>(row.role));
        domain::WireChainRef chain;
        // 逆向きの行は、元の並びで覚える。作り直しは「並べてから逆にする」ので、
        // 逆にした並びを覚えると、作り直したときに二重に逆になる。
        std::vector<EntityId> ids = row.sourceWireIds;
        if (row.reversed) {
            std::reverse(ids.begin(), ids.end());
        }
        for (const auto& wireId : ids) {
            domain::SegmentRef ref;
            ref.entityId = wireId;
            chain.segments.push_back(ref);
            chain.reversed.push_back(row.reversed);
        }
        definition.chains.push_back(std::move(chain));
    }
    return definition;
}

std::vector<EntityId> GuideTableInputIds(const GuideTable& table)
{
    std::vector<EntityId> ids;
    for (const auto& row : table.rows) {
        ids.insert(ids.end(), row.sourceWireIds.begin(), row.sourceWireIds.end());
    }
    return ids;
}

Result<GuideTable> AppendSelectionToRow(const GuideTable& table, std::size_t rowIndex,
    const GuideTableSelection& selection, const geometry::GeometryTolerance& tolerance)
{
    const auto direct = modeling::AddSelectionToRow(table, rowIndex, selection, tolerance);
    if (direct.HasValue()) {
        return direct;
    }
    // 端につながらないときは、選んだ線を逆向きにしてもう一度だけ試す。
    // 人が線を引いた向きは、表の向きと合っているとは限らない。
    GuideTableSelection flipped;
    flipped.sourceWireId = selection.sourceWireId;
    flipped.label = selection.label;
    for (auto item = selection.segments.rbegin(); item != selection.segments.rend(); ++item) {
        const auto reversed = geometry::ReverseCurve(*item);
        if (!reversed.HasValue()) {
            return direct;
        }
        flipped.segments.push_back(reversed.Value());
    }
    const auto retried = modeling::AddSelectionToRow(table, rowIndex, flipped, tolerance);
    if (retried.HasValue()) {
        return retried;
    }
    // 行の最初の線が輪と逆向きに引かれていて、次の線が行の**始点**につながることがある
    // (「面にする」は輪をたどる向きに線を逆にしてから表に入れる。保存した作り方には
    // 最初の線を逆にしたことが残らないので、開き直し・取り消しの作り直しで UI-R005 になり、
    // 面が一覧に残ったまま 3D から消えていた。オーナー報告 2026-09-29)。行を逆にしてもう一度。
    const auto reversedRow = modeling::ReverseRow(table, rowIndex);
    if (!reversedRow.HasValue()) {
        return direct;
    }
    const auto atStart = modeling::AddSelectionToRow(reversedRow.Value(), rowIndex, selection, tolerance);
    if (atStart.HasValue()) {
        return atStart;
    }
    const auto atStartFlipped =
        modeling::AddSelectionToRow(reversedRow.Value(), rowIndex, flipped, tolerance);
    return atStartFlipped.HasValue() ? atStartFlipped : direct;
}

Result<GuideTable> AddSelectionsAsConnectedRow(const GuideTable& table, ChainRole role,
    const std::vector<GuideTableSelection>& selections,
    const geometry::GeometryTolerance& tolerance)
{
    if (selections.empty()) {
        return Result<GuideTable>::Failure(MakeError("UI-R004",
            "選んだ線がありません。", "輪郭にする線を選んでください。"));
    }
    std::vector<geometry::ChainInput> inputs;
    for (const GuideTableSelection& selection : selections) {
        for (const geometry::CurveSegment& segment : selection.segments) {
            std::array<std::uint8_t, 16> bytes{};
            const std::size_t number = inputs.size() + 1;
            bytes[15] = static_cast<std::uint8_t>(number & 0xFF);
            bytes[14] = static_cast<std::uint8_t>((number >> 8) & 0xFF);
            inputs.push_back({selection.sourceWireId,
                base::SegmentId(base::Uuid(bytes)), segment});
        }
    }
    const auto analyzed = geometry::AnalyzeChain(inputs, tolerance);
    if (!analyzed.HasValue()) {
        return Result<GuideTable>::Failure(analyzed.Diagnostics());
    }
    GuideTableSelection combined;
    combined.sourceWireId = selections.front().sourceWireId;
    for (const GuideTableSelection& selection : selections) {
        if (!combined.label.empty()) {
            combined.label += " + ";
        }
        combined.label += selection.label;
    }
    for (const geometry::OrientedSegment& ordered : analyzed.Value().order.segments) {
        const auto found = std::find_if(inputs.begin(), inputs.end(), [&](const auto& input) {
            return input.entityId == ordered.entityId && input.segmentId == ordered.segmentId;
        });
        if (found == inputs.end()) {
            continue;
        }
        geometry::CurveSegment segment = found->segment;
        if (ordered.reversed) {
            const auto reversed = geometry::ReverseCurve(segment);
            if (!reversed.HasValue()) {
                return Result<GuideTable>::Failure(reversed.Diagnostics());
            }
            segment = reversed.Value();
        }
        combined.segments.push_back(std::move(segment));
    }
    auto added = modeling::AddSelectionAsNewRow(table, role, combined);
    if (!added.HasValue()) {
        return added;
    }
    GuideTable next = added.Value();
    auto& row = next.rows.back();
    row.sourceWireIds.clear();
    row.sourceLabels.clear();
    for (const GuideTableSelection& selection : selections) {
        row.sourceWireIds.push_back(selection.sourceWireId);
        row.sourceLabels.push_back(selection.label);
    }
    return Result<GuideTable>::Success(std::move(next));
}

std::string_view GuideSurfaceMethodLabelJa(GuideSurfaceMethod method) noexcept
{
    switch (method) {
    case GuideSurfaceMethod::PlanarBoundary: return "平面(閉じた外形と穴)";
    case GuideSurfaceMethod::RuledSections:  return "2本を直線でつなぐ（ルールド面）";
    case GuideSurfaceMethod::LoftSections:   return "ロフト(断面2つ以上 + ガイド・中心線は任意)";
    case GuideSurfaceMethod::GuidedLoft:     return "案内付きロフト(互換: ガイド1本以上と断面)";
    case GuideSurfaceMethod::GordonNetwork:  return "曲線網(近似 / Filling: U と V を通す)";
    case GuideSurfaceMethod::BoundaryFill:   return "境界埋め(非平面の閉じた輪郭)";
    case GuideSurfaceMethod::OffsetGuide:    return "オフセット面（元の面から一定距離）";
    case GuideSurfaceMethod::Revolve:        return "回転面（断面を軸のまわりに回す）";
    case GuideSurfaceMethod::FourEdgePatch:  return "四辺面(4 辺で囲う 1 枚)";
    case GuideSurfaceMethod::CurveNetworkExact: return "曲線網(Gordon: U と V を全部通す)";
    }
    return "不明";
}

const std::vector<GuideSurfaceMethod>& GuideSurfaceMethods()
{
    static const std::vector<GuideSurfaceMethod> methods{
        GuideSurfaceMethod::PlanarBoundary, GuideSurfaceMethod::RuledSections,
        GuideSurfaceMethod::LoftSections, GuideSurfaceMethod::GuidedLoft,
        GuideSurfaceMethod::GordonNetwork, GuideSurfaceMethod::BoundaryFill,
        GuideSurfaceMethod::FourEdgePatch, GuideSurfaceMethod::CurveNetworkExact,
        GuideSurfaceMethod::OffsetGuide};
    return methods;
}

} // namespace kachakacha::v2::app
