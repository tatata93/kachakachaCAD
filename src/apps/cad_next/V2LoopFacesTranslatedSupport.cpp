#include "V2LoopFacesTool.h"

#include "V2Calculation.h"
#include "V2MainWindow.h"
#include "V2ShapeLifetime.h"
#include "kachakacha/app/ExplorerModel.h"
#include "kachakacha/app/GuideTableBuild.h"
#include "kachakacha/document/Commands.h"
#include "kachakacha/kernel/OcctOutput.h"

#include <algorithm>
#include <cmath>

using namespace kachakacha::v2;

namespace {
using ModelWire = modeling::GuideTableSelection;
using geometry::CurveSegment;
using geometry::Vector3;
using modeling::ChainRole;

bool SameTranslatedCurve(const CurveSegment& source, const CurveSegment& target, Vector3 delta, double tolerance)
{
    if (source.Kind() != target.Kind()) return false;
    const auto& points = source.ControlPoints();
    const auto& translated = target.ControlPoints();
    if (!points.empty()) {
        return std::equal(points.begin(), points.end(), translated.begin(), translated.end(),
            [&](Vector3 a, Vector3 b) { return (a + delta - b).Length() <= tolerance; });
    }
    constexpr double angleTolerance = 1e-12;
    return (source.Center() + delta - target.Center()).Length() <= tolerance
        && std::abs(source.Radius() - target.Radius()) <= tolerance
        && (source.Normal() - target.Normal()).Length() <= angleTolerance
        && (source.ReferenceDirection() - target.ReferenceDirection()).Length() <= angleTolerance
        && std::abs(source.StartAngleRad() - target.StartAngleRad()) <= angleTolerance
        && std::abs(source.SweepAngleRad() - target.SweepAngleRad()) <= angleTolerance;
}

bool SameTranslatedWire(const ModelWire& source, const ModelWire& target, Vector3 delta, double tolerance)
{
    return std::equal(source.segments.begin(), source.segments.end(), target.segments.begin(), target.segments.end(),
        [&](const auto& a, const auto& b) { return SameTranslatedCurve(a, b, delta, tolerance); });
}

bool AllWiresMatch(const std::vector<ModelWire>& source, const std::vector<ModelWire>& target,
    Vector3 delta, double tolerance)
{
    std::vector<const ModelWire*> available;
    for (const auto& wire : source) available.push_back(&wire);
    for (const auto& wire : target) {
        // Match a complete source wire exactly once. Each selected loop can
        // use only part of that wire, so compare the original curve payload.
        const auto match=std::find_if(available.begin(), available.end(), [&](const auto* candidate) {
            return SameTranslatedWire(*candidate, wire, delta, tolerance);
        });
        if (match==available.end()) return false;
        available.erase(match);
    }
    return true;
}

std::vector<ModelWire> WiresOf(const document::Document& document, const modeling::SnapScene& scene,
    const std::vector<base::EntityId>& inputs)
{
    std::vector<ModelWire> wires;
    for (const auto id : inputs) {
        const auto* entity=document.FindEntity(id);
        if (!entity || entity->kind!=domain::EntityKind::Wire) continue;
        const auto wire=app::GuideSelectionOf(document, scene, id);
        if (!wire) return {};
        wires.push_back(*wire);
    }
    return wires;
}

struct SupportPlacement {
    base::EntityId source;
    modeling::KernelShapeHandle handle;
    Vector3 delta;
};

std::optional<SupportPlacement> FindPlacement(const document::Document& document, const modeling::SnapScene& scene,
    const v2ui::NativeShapes& shapes, const std::vector<ModelWire>& target, double tolerance)
{
    std::optional<SupportPlacement> placed;
    for (const auto& [key, handle] : shapes) {
        const auto id=base::EntityId::Parse(key);
        const auto* entity=id ? document.FindEntity(*id) : nullptr;
        const auto* feature=entity ? document.FindFeature(entity->createdBy) : nullptr;
        if (!feature || !std::holds_alternative<domain::CreateGuideSurfaceDefinition>(feature->definition)) continue;
        if (feature->inputEntityIds.size() < target.size()) continue;
        const auto source=WiresOf(document, scene, feature->inputEntityIds);
        if (source.size()!=target.size()) continue;
        for (const auto& wire : source) {
            const auto delta=target.front().segments.front().StartPoint()-wire.segments.front().StartPoint();
            if (delta.Length() <= tolerance || !AllWiresMatch(source, target, delta, tolerance)) continue;
            // Identical input curves can support different fitted surfaces.
            // Reuse only an unambiguous original surface and translation.
            if (placed && (placed->source!=*id || (placed->delta-delta).Length()>tolerance)) return {};
            placed=SupportPlacement{*id,handle,delta};
        }
    }
    return placed;
}

void AppendSource(modeling::GuideTable& table, base::EntityId id, const std::string& label)
{
    modeling::GuideTableRow source;
    source.role=ChainRole::SourceSurface;
    source.sourceWireIds={id};
    source.sourceLabels={label};
    table.rows.push_back(std::move(source));
    table.selectedOpeningsOnly=true;
}
}

std::optional<V2LoopFacesTool::TranslatedSupportFace> V2LoopFacesTool::BuildOnTranslatedSupport(
    const modeling::GuideTable& table)
{
    if (table.method!=modeling::GuideSurfaceMethod::BoundaryFill) return {};
    bool hasOpening=false;
    std::vector<base::EntityId> ids;
    for (const auto& row : table.rows) {
        if (row.role!=ChainRole::BoundarySide && row.role!=ChainRole::OuterBoundary && row.role!=ChainRole::HoleBoundary)
            return {};
        if (row.continuity!=modeling::SurfaceContinuity::G0) return {};
        hasOpening|=row.role==ChainRole::HoleBoundary;
        for (const auto id : row.sourceWireIds)
            if (std::find(ids.begin(),ids.end(),id)==ids.end()) ids.push_back(id);
    }
    if (!hasOpening || ids.empty()) return {};
    const auto& document=window_.Session().GetDocument();
    const auto& scene=window_.Session().Scene();
    const auto target=WiresOf(document,scene,ids);
    if (target.size()!=ids.size()) return {};
    const auto tolerance=ToleranceNow();
    const auto matched=FindPlacement(document,scene,window_.guideShapes_,target,tolerance.modelLinearMm);
    if (!matched) return {};
    geometry::OutputPlacement placement;
    placement.keepPosition=false;
    placement.destination.origin=matched->delta;
    const auto placed=kernel::PlaceOutputShape(matched->handle,placement);
    if (!placed.HasValue()) return {};
    const v2ui::ShapeListOwner owner({placed.Value()});
    auto placedTable=table;
    AppendSource(placedTable,matched->source,"平行移動した支持面");
    const auto request=modeling::ToGuideSurfaceRequest(placedTable,tolerance);
    if (!request.HasValue()) return {};
    auto filled=request.Value();
    for (auto& chain : filled.chains)
        if (chain.role==ChainRole::SourceSurface) chain.supportShapeHandle=placed.Value().value;
    const auto analysis=modeling::AnalyzeGuideSurfaceRequest(filled,tolerance);
    if (!analysis.HasValue()) return {};
    const auto saved=kernel::CaptureOutputShape(placed.Value());
    if (!saved.HasValue()) return {};
    auto built=V2Calculation::Call(nullptr,"平行移動した支持面から切り出しています…",
        [](const auto&... values) { return kernel::BuildGuideSurfaceForCreation(values...); },
        filled,analysis.Value(),tolerance);
    if (!built.HasValue()) return {};
    return TranslatedSupportFace{std::move(built.Value()),saved.Value()};
}

bool V2LoopFacesTool::AdoptTranslatedSupport(modeling::GuideTable& table, const std::string& brep)
{
    auto& document=window_.Session().GetDocument();
    const auto snapshot=document.Snapshot();
    for (const auto& entity : snapshot.entities) {
        if (entity.kind!=domain::EntityKind::GuideSurface || entity.visibility!=domain::Visibility::Hidden
            || !window_.guideShapes_.contains(entity.id.ToString())) continue;
        const auto* feature=document.FindFeature(entity.createdBy);
        const auto* saved=feature ? std::get_if<domain::FreezeDerivedDefinition>(&feature->definition) : nullptr;
        if (!saved || saved->frozenBrep!=brep) continue;
        AppendSource(table,entity.id,entity.displayName);
        return true;
    }
    const auto restored=kernel::RestoreOutputShape(brep);
    if (!restored.HasValue()) {
        window_.ReportDiagnostics(restored.Diagnostics());
        return false;
    }
    v2ui::ShapeListOwner owner({restored.Value()});
    domain::Entity support;
    support.id=window_.ids_->NextTyped<base::IdKind::Entity>();
    support.kind=domain::EntityKind::GuideSurface;
    support.visibility=domain::Visibility::Hidden;
    support.editPolicy=domain::EditPolicy::Frozen;
    support.displayName=app::UniqueDisplayName(snapshot,support.kind,"平行移動した支持面");
    domain::Feature feature;
    feature.id=window_.ids_->NextTyped<base::IdKind::Feature>();
    feature.type=domain::FeatureType::FreezeDerived;
    feature.displayName=support.displayName;
    feature.definition=domain::FreezeDerivedDefinition{{},brep};
    feature.outputs.push_back({"face",support.id,support.kind});
    support.createdBy=feature.id;
    const auto added=document.Run(document::AddFeatureCommand(feature,{support},"面にする"));
    if (!added.committed) {
        window_.ReportDiagnostics(added.diagnostics);
        return false;
    }
    window_.guideShapes_[support.id.ToString()]=owner.Take(0);
    AppendSource(table,support.id,support.displayName);
    return true;
}
