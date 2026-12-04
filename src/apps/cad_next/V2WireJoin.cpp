#include "V2MainWindow.h"

#include "kachakacha/app/Selection.h"
#include "kachakacha/document/Commands.h"
#include "kachakacha/geometry/WireConnect.h"

#include <QString>

#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {
using namespace kachakacha::v2;

struct JoinedSpan {
    geometry::CurveSegment segment;
    base::EntityId source;
    base::SegmentId id;
};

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

std::vector<JoinedSpan> JoinResultSpans(const std::vector<geometry::JoinedCurve>& joined,
    const std::vector<const modeling::SnapCurve*>& picked, const std::vector<base::EntityId>& consumed,
    const modeling::SnapScene& scene)
{
    std::vector<JoinedSpan> spans;
    spans.reserve(joined.size());
    for (const auto& result : joined) {
        const auto& source = *picked[result.inputIndex];
        spans.push_back({result.segment, source.entityId, source.segmentId});
    }
    std::unordered_map<base::EntityId, std::unordered_set<base::SegmentId>> selected;
    for (const auto* input : picked) selected[input->entityId].insert(input->segmentId);
    for (const auto wire : consumed) {
        for (const auto& curve : scene.curves) {
            if (curve.entityId == wire && !selected.at(wire).contains(curve.segmentId)) {
                spans.push_back({curve.segment, wire, curve.segmentId});
            }
        }
    }
    return spans;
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
    curves.reserve(picked.size());
    for (const auto* curve : picked) curves.push_back(curve->segment);
    const auto joined = geometry::JoinCurvesWithSources(curves, geometry::GeometryTolerance{}.interactiveJoinMm);
    if (!joined.HasValue()) {
        ReportDiagnostics(joined.Diagnostics());
        return;
    }
    const auto consumed = JoinOwners(selection, picked);
    auto spans = JoinResultSpans(joined.Value(), picked, consumed, scene);

    const auto label = labelJa.toStdString();
    domain::Feature feature;
    feature.id = ids_->NextTyped<base::IdKind::Feature>();
    feature.type = domain::FeatureType::TransformWire;
    feature.displayName = label;
    domain::Entity entity;
    entity.id = ids_->NextTyped<base::IdKind::Entity>();
    entity.kind = domain::EntityKind::Wire;
    entity.displayName = label;
    entity.createdBy = feature.id;
    if (const auto* source = consumed.empty() ? nullptr : doc.FindEntity(consumed.front())) {
        entity.groupId = source->groupId;
        entity.datum = source->datum;
        entity.construction = source->construction;
    }
    feature.outputs.push_back({"wire", entity.id, entity.kind});

    document::Document::Transaction transaction(doc, label);
    RemoveConsumedWires(consumed);
    domain::CreateWireDefinition wire;
    wire.segments.reserve(spans.size());
    wire.segmentIds.reserve(spans.size());
    for (auto& span : spans) {
        wire.segments.push_back(std::move(span.segment));
        // A retained source may still supply a surface or dimension. Its segment keeps its ID.
        if (!span.id.IsNil() && !doc.FindEntity(span.source)) wire.segmentIds.push_back(span.id);
        else wire.segmentIds.push_back(ids_->NextTyped<base::IdKind::Segment>());
    }
    feature.definition = std::move(wire);
    const auto added = doc.Run(document::AddFeatureCommand(feature, {entity}, label,
        document::OutputGroup::PreserveExplicit));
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
