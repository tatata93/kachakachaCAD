#include "V2MainWindow.h"
#include "V2WireSource.h"

#include "kachakacha/app/Selection.h"
#include "kachakacha/document/Commands.h"
#include "kachakacha/geometry/WireConnect.h"

#include <QString>

#include <algorithm>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {
using namespace kachakacha::v2;

std::vector<base::EntityId> JoinOwners(const app::SelectionSet& selection,
    const std::vector<const modeling::SnapCurve*>& picked)
{
    std::unordered_set<base::EntityId> owners;
    for (const auto* input : picked) owners.insert(input->entityId);
    std::vector<base::EntityId> consumed;
    for (const auto id : selection.entityIds) {
        if (owners.contains(id)) consumed.push_back(id);
    }
    return consumed;
}

auto UnselectedSpans(const std::vector<const modeling::SnapCurve*>& picked, const modeling::SnapScene& scene)
{
    std::unordered_map<base::EntityId, std::unordered_set<base::SegmentId>> selected;
    for (const auto* input : picked) selected[input->entityId].insert(input->segmentId);
    std::unordered_map<base::EntityId, domain::CreateWireDefinition> remaining;
    for (const auto& curve : scene.curves) {
        const auto choice = selected.find(curve.entityId);
        if (choice == selected.end() || choice->second.contains(curve.segmentId)) continue;
        auto& wire = remaining[curve.entityId];
        wire.segments.push_back(curve.segment);
        wire.segmentIds.push_back(curve.segmentId);
    }
    return remaining;
}

bool CanReplaceJoinSource(const document::Document& doc, const domain::Entity& entity)
{
    const auto* feature = doc.FindFeature(entity.createdBy);
    if (!feature || !feature->enabled || feature->outputs.size() != 1) return false;
    if (!doc.DownstreamFeatures(entity.id).empty()) return false;
    const auto& dimensions = doc.Snapshot().referenceDimensions;
    return std::none_of(dimensions.begin(), dimensions.end(), [&](const auto& dimension) {
        return std::find(dimension.targets.begin(), dimension.targets.end(), entity.id) != dimension.targets.end()
            || std::any_of(dimension.segments.begin(), dimension.segments.end(),
                [&](const auto& ref) { return ref.entityId == entity.id; });
    });
}

document::CommandResult AddJoinWire(document::Document& doc, base::IdGenerator& ids,
    domain::CreateWireDefinition wire, const std::string& name, const domain::Entity* prototype)
{
    domain::Feature feature;
    feature.id = ids.NextTyped<base::IdKind::Feature>();
    feature.type = domain::FeatureType::TransformWire;
    feature.displayName = name;
    domain::Entity entity;
    entity.id = ids.NextTyped<base::IdKind::Entity>();
    entity.kind = domain::EntityKind::Wire;
    entity.displayName = name;
    entity.createdBy = feature.id;
    if (prototype) {
        entity.groupId = prototype->groupId;
        entity.datum = prototype->datum;
        entity.construction = prototype->construction;
    }
    feature.outputs.push_back({"wire", entity.id, entity.kind});
    feature.definition = std::move(wire);
    return doc.Run(document::AddFeatureCommand(feature, {entity}, name, document::OutputGroup::PreserveExplicit));
}

document::CommandResult KeepJoinRemainder(document::Document& doc, base::IdGenerator& ids,
    domain::CreateWireDefinition wire, const domain::Entity& source, const std::string& label, bool inPlace)
{
    for (auto& segmentId : wire.segmentIds) {
        if (!inPlace || segmentId.IsNil()) segmentId = ids.NextTyped<base::IdKind::Segment>();
    }
    wire.construction = source.construction;
    if (inPlace) return doc.Run(v2ui::ReplaceTransformedWire(source.id, std::move(wire), label));

    // Dependent features still use the source. Only the unselected geometry stays visible.
    const auto sourceId = source.id;
    const auto added = AddJoinWire(doc, ids, std::move(wire), source.displayName, &source);
    if (!added.committed) return added;
    return doc.Run(document::SetVisibilityCommand({sourceId}, domain::Visibility::Hidden));
}
} // namespace

void V2MainWindow::RunWireJoin(const kachakacha::v2::app::SelectionSet& selection, const QString& labelJa)
{
    using namespace kachakacha::v2;
    auto& doc = session_->GetDocument();
    const auto& scene = session_->Scene();
    const auto picked = app::SelectedCurveSpans(selection, scene);
    if (picked.empty()) {
        SetStatus(QStringLiteral("%1: 先に線を選んでください。").arg(labelJa));
        return;
    }
    std::vector<geometry::CurveSegment> curves;
    std::vector<std::pair<base::EntityId, base::SegmentId>> inputReferences;
    curves.reserve(picked.size());
    inputReferences.reserve(picked.size());
    for (const auto* curve : picked) {
        curves.push_back(curve->segment);
        inputReferences.emplace_back(curve->entityId, curve->segmentId);
    }
    const auto joined = geometry::JoinCurvesWithSources(curves, geometry::GeometryTolerance{}.interactiveJoinMm);
    if (!joined.HasValue()) {
        ReportDiagnostics(joined.Diagnostics());
        return;
    }
    const auto owners = JoinOwners(selection, picked);
    auto remaining = UnselectedSpans(picked, scene);
    const auto label = labelJa.toStdString();
    const auto* first = owners.empty() ? nullptr : doc.FindEntity(owners.front());
    const auto prototype = first ? std::optional<domain::Entity>(*first) : std::nullopt;
    document::Document::Transaction transaction(doc, label);
    std::unordered_set<base::EntityId> replaced;
    std::vector<base::EntityId> consumed;
    for (const auto id : owners) {
        const auto rest = remaining.find(id);
        if (rest == remaining.end()) {
            consumed.push_back(id);
            continue;
        }
        const auto* source = doc.FindEntity(id);
        if (!source) {
            SetStatus(labelJa + QStringLiteral(": 元のワイヤーが見つかりません。"));
            return;
        }
        const bool inPlace = CanReplaceJoinSource(doc, *source);
        const auto kept = KeepJoinRemainder(doc, *ids_, std::move(rest->second), *source, label, inPlace);
        if (!kept.committed) {
            ReportDiagnostics(kept.diagnostics);
            return;
        }
        if (inPlace) replaced.insert(id);
    }
    RemoveConsumedWires(consumed);
    domain::CreateWireDefinition wire;
    wire.segments.reserve(joined.Value().size());
    wire.segmentIds.reserve(joined.Value().size());
    for (const auto& span : joined.Value()) {
        const auto [sourceId, segmentId] = inputReferences[span.inputIndex];
        wire.segments.push_back(span.segment);
        const bool transferable = replaced.contains(sourceId) || !doc.FindEntity(sourceId);
        wire.segmentIds.push_back(transferable && !segmentId.IsNil() ? segmentId
            : ids_->NextTyped<base::IdKind::Segment>());
    }
    const auto added = AddJoinWire(doc, *ids_, std::move(wire), label, prototype ? &*prototype : nullptr);
    if (!added.committed) {
        ReportDiagnostics(added.diagnostics);
        return;
    }
    if (!transaction.Commit()) {
        AdoptCurrentDocument();
        SetStatus(labelJa + QStringLiteral(": 途中で失敗したので、何も変えていません。"));
        return;
    }
    AdoptCurrentDocument();
    SetStatus(QStringLiteral("%1: %2本の線から%3本にしました。").arg(labelJa)
        .arg(static_cast<int>(curves.size())).arg(static_cast<int>(joined.Value().size())));
}
