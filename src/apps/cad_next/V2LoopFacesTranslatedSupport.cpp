#include "V2LoopFacesTool.h"

#include "V2Calculation.h"
#include "V2LoopFacesWireMatch.h"
#include "V2MainWindow.h"
#include "V2ShapeLifetime.h"
#include "kachakacha/app/ExplorerModel.h"
#include "kachakacha/app/GuideTableBuild.h"
#include "kachakacha/document/Commands.h"
#include "kachakacha/geometry/WireEdit.h"
#include "kachakacha/kernel/OcctOutput.h"

#include <algorithm>
#include <cmath>
#include <set>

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
}

bool v2ui::SameTranslatedWire(const ModelWire& source, const ModelWire& target, Vector3 delta, double tolerance)
{
    return std::equal(source.segments.begin(), source.segments.end(), target.segments.begin(), target.segments.end(),
        [&](const auto& a, const auto& b) { return SameTranslatedCurve(a, b, delta, tolerance); });
}

bool v2ui::AllWiresMatch(const std::vector<ModelWire>& source, const std::vector<ModelWire>& target,
    Vector3 delta, double tolerance)
{
    if (source.size()!=target.size()) return false;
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

namespace {
using v2ui::AllWiresMatch;
using v2ui::SameTranslatedWire;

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

void SetSource(modeling::GuideTable& table, base::EntityId id, const std::string& label)
{
    auto source = std::find_if(table.rows.begin(),table.rows.end(),
        [](const auto& row) { return row.role==ChainRole::SourceSurface; });
    if (source==table.rows.end()) {
        source=table.rows.emplace(table.rows.end());
        source->role=ChainRole::SourceSurface;
        table.selectedOpeningsOnly=true;
    }
    source->sourceWireIds={id};
    source->sourceLabels={label};
}

using WireMap = std::map<base::EntityId,ModelWire>;
using WireMatch = std::map<base::EntityId,const ModelWire*>;

struct StoredRecipe {
    const domain::CreateGuideSurfaceDefinition* definition;
    base::EntityId output;
    base::EntityId support;
    std::set<base::EntityId> wires;
    bool hidden;
};

std::optional<StoredRecipe> RecipeFor(const domain::Entity& entity, const domain::Feature& feature)
{
    using modeling::GuideSurfaceMethod;
    const auto* definition=std::get_if<domain::CreateGuideSurfaceDefinition>(&feature.definition);
    if (!definition || definition->gptBuilder || definition->roles.size()!=definition->chains.size()) return {};
    const auto method=static_cast<GuideSurfaceMethod>(definition->method);
    if (method!=GuideSurfaceMethod::PlanarBoundary && method!=GuideSurfaceMethod::FourEdgePatch
        && method!=GuideSurfaceMethod::BoundaryFill) return {};
    if (std::any_of(definition->continuity.begin(),definition->continuity.end(),[](int mode) { return mode!=0; }))
        return {};
    StoredRecipe recipe{definition,entity.id,{}, {},entity.visibility==domain::Visibility::Hidden};
    for (std::size_t i=0; i<definition->chains.size(); ++i) {
        const auto role=static_cast<ChainRole>(definition->roles[i]);
        const auto& segments=definition->chains[i].segments;
        if (role==ChainRole::SourceSurface) {
            if (!recipe.support.IsNil() || segments.size()!=1) return {};
            recipe.support=segments.front().entityId;
        } else {
            if (role!=ChainRole::OuterBoundary && role!=ChainRole::HoleBoundary && role!=ChainRole::BoundarySide)
                return {};
            for (const auto& segment : segments) recipe.wires.insert(segment.entityId);
        }
    }
    return recipe.wires.empty()?std::nullopt:std::optional{std::move(recipe)};
}

WireMatch MatchWireSet(const std::vector<ModelWire>& target, const WireMap& source,
    Vector3 delta, double tolerance)
{
    WireMatch match;
    const bool stationary=delta.Length()<=tolerance;
    for (const auto& selected : target) {
        auto exact=source.find(selected.sourceWireId);
        if (stationary) {
            if (exact==source.end() || !SameTranslatedWire(exact->second,selected,delta,tolerance)) return {};
        } else {
            exact=source.end();
            for (auto it=source.begin(); it!=source.end(); ++it) {
                if (!SameTranslatedWire(it->second,selected,delta,tolerance)) continue;
                if (exact!=source.end()) return {};
                exact=it;
            }
        }
        if (exact==source.end() || !match.emplace(exact->first,&selected).second) return {};
    }
    return match;
}

std::vector<const StoredRecipe*> CompleteRecipes(const std::vector<StoredRecipe>& recipes, const WireMatch& match)
{
    std::set<base::EntityId> used, supports;
    std::set<std::set<base::EntityId>> boundaries;
    std::vector<const StoredRecipe*> complete;
    for (const auto& recipe : recipes) {
        if (!std::all_of(recipe.wires.begin(),recipe.wires.end(),[&](auto wire) { return match.contains(wire); }))
            continue;
        if (!boundaries.insert(recipe.wires).second) return {};
        used.insert(recipe.wires.begin(),recipe.wires.end());
        if (!recipe.support.IsNil()) supports.insert(recipe.support);
        complete.push_back(&recipe);
    }
    if (used.size()!=match.size()) return {};
    // A hidden carrier is already used to cut the finished surface. Showing
    // the untrimmed carrier too would cover the opening in that surface.
    std::erase_if(complete,[&](auto recipe) { return recipe->hidden && supports.contains(recipe->output); });
    return complete;
}

struct StoredPlacement {
    Vector3 delta;
    WireMatch wires;
    std::vector<const StoredRecipe*> recipes;
};

std::optional<StoredPlacement> StoredPlacementFor(const std::vector<ModelWire>& target,
    const WireMap& source, const std::vector<StoredRecipe>& recipes, double tolerance)
{
    const auto at=[&](Vector3 delta) {
        auto wires=MatchWireSet(target,source,delta,tolerance);
        auto complete=CompleteRecipes(recipes,wires);
        return StoredPlacement{delta,std::move(wires),std::move(complete)};
    };
    auto stationary=at({});
    if (!stationary.recipes.empty()) return stationary;
    const auto& anchor=target.front();
    std::optional<StoredPlacement> placed;
    for (const auto& entry : source) {
        const auto& wire=entry.second;
        const auto delta=anchor.segments.front().StartPoint()-wire.segments.front().StartPoint();
        if (delta.Length()<=tolerance || (placed && (placed->delta-delta).Length()<=tolerance)
            || !SameTranslatedWire(wire,anchor,delta,tolerance)) continue;
        auto candidate=at(delta);
        if (candidate.recipes.empty()) continue;
        if (placed) return {};
        placed=std::move(candidate);
    }
    return placed;
}

std::vector<modeling::GuideTable> RemapTables(const document::Document& document,
    const modeling::SnapScene& scene, const StoredPlacement& placement)
{
    std::vector<modeling::GuideTable> tables;
    for (const auto* recipe : placement.recipes) {
        auto table=app::GuideTableFromDefinition(document,scene,*recipe->definition);
        if (!table.HasValue()) return {};
        auto remapped=table.Value();
        for (auto& row : remapped.rows) {
            if (row.role==ChainRole::SourceSurface) continue;
            row.sourceLabels.clear();
            for (auto& id : row.sourceWireIds) {
                const auto* target=placement.wires.at(id);
                id=target->sourceWireId;
                row.sourceLabels.push_back(target->label);
            }
            for (auto& segment : row.segments) segment=geometry::TranslateCurve(segment,placement.delta);
        }
        tables.push_back(std::move(remapped));
    }
    return tables;
}
}

bool V2LoopFacesTool::MatchStoredBoundaries()
{
    const auto& document=window_.Session().GetDocument();
    const auto& scene=window_.Session().Scene();
    const double tolerance=ToleranceNow().modelLinearMm;
    for (const auto& selection : selections_) {
        const auto full=app::GuideSelectionOf(document,scene,selection.sourceWireId);
        if (!full || selection.segments.empty() || !SameTranslatedWire(*full,selection,{},tolerance)) return false;
    }
    std::vector<StoredRecipe> recipes;
    WireMap source;
    for (const auto& entity : document.Snapshot().entities) {
        if (entity.kind!=domain::EntityKind::GuideSurface || !window_.guideShapes_.contains(entity.id.ToString())) continue;
        const auto* feature=document.FindFeature(entity.createdBy);
        auto recipe=feature?RecipeFor(entity,*feature):std::nullopt;
        if (!recipe) continue;
        if (!recipe->support.IsNil() && !window_.guideShapes_.contains(recipe->support.ToString())
            && !window_.partShapes_.contains(recipe->support.ToString())) continue;
        for (auto id : recipe->wires) {
            if (source.contains(id)) continue;
            if (auto wire=app::GuideSelectionOf(document,scene,id)) source.emplace(id,std::move(*wire));
        }
        recipes.push_back(std::move(*recipe));
    }
    if (source.size()<selections_.size()) return false;
    const auto placement=StoredPlacementFor(selections_,source,recipes,tolerance);
    if (!placement) return false;
    auto tables=RemapTables(document,scene,*placement);
    if (tables.empty()) return false;
    if (placement->delta.Length()>tolerance) networkTranslation_=placement->delta;
    networkTables_=std::move(tables);
    return true;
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
    SetSource(placedTable,matched->source,"平行移動した支持面");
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
        SetSource(table,entity.id,entity.displayName);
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
    SetSource(table,support.id,support.displayName);
    return true;
}
