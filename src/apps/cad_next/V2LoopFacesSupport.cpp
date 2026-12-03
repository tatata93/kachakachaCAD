// Preserve an existing body skin when a selected outline cuts a region from it.
// A concave perimeter is not four semantic sides of a Coons patch: refilling it
// can reproduce every boundary point while pulling the middle into a dent.
#include "V2LoopFacesTool.h"
#include "V2MainWindow.h"
#include "kachakacha/app/GroupTree.h"
#include "kachakacha/kernel/OcctSurfaceRegion.h"
#include <QString>
#include <algorithm>
#include <vector>

using namespace kachakacha::v2;

bool V2LoopFacesTool::HasSource(std::size_t face) const
{
    if (face >= networkTables_.size()) return false;
    return std::any_of(networkTables_[face].rows.begin(),networkTables_[face].rows.end(),
        [](const auto& row){return row.role==modeling::ChainRole::SourceSurface;});
}

bool V2LoopFacesTool::PreservesSource(std::size_t face) const
{
    return HasSource(face) && !(face < methodOverride_.size() && methodOverride_[face] && OffersRefill(face));
}

std::vector<QString> V2LoopFacesTool::SourceMethods(std::size_t face) const
{
    if (!HasSource(face)) return {};
    std::vector<QString> methods{QStringLiteral("選んだ輪郭だけで作る（元の曲率）")};
    if (OffersRefill(face)) methods.push_back(QStringLiteral("境界から新たに張る（近似）"));
    methods.push_back(QStringLiteral("元の面から切り出す（既存穴を保持）"));
    return methods;
}

int V2LoopFacesTool::SourceMethodIndex(std::size_t face) const
{
    if (!PreservesSource(face)) return 1;
    if (networkTables_[face].selectedOpeningsOnly) return 0;
    return OffersRefill(face) ? 2 : 1;
}

bool V2LoopFacesTool::SetSourceMethod(std::size_t face, int index)
{
    if (!HasSource(face) || index < 0 || index > (OffersRefill(face) ? 2 : 1)) return false;
    const bool refill = OffersRefill(face) && index == 1;
    methodOverride_[face] = refill ? std::optional{app::LoopFaceMethod::BoundaryFill} : std::nullopt;
    networkTables_[face].selectedOpeningsOnly = index == 0;
    return true;
}

bool V2LoopFacesTool::OffersRefill(std::size_t face) const
{
    if (face >= networkTables_.size()) return false;
    const auto& rows = networkTables_[face].rows;
    using modeling::ChainRole;
    return std::any_of(rows.begin(), rows.end(), [](const auto& row) { return row.role == ChainRole::SourceSurface; })
        && std::all_of(rows.begin(), rows.end(), [](const auto& row) {
            return row.role == ChainRole::SourceSurface || row.role == ChainRole::BoundarySide;
        });
}

void V2LoopFacesTool::AttachSourceSupports(modeling::GuideTable& table,bool opening)
{
    if(table.method!=modeling::GuideSurfaceMethod::BoundaryFill)return;
    const auto tolerance=ToleranceNow();
    std::vector<std::vector<geometry::CurveSegment>> loops(1);
    std::vector<base::EntityId> boundaryIds;
    for(const auto& row:table.rows)if(row.role==modeling::ChainRole::BoundarySide) {
        loops.front().insert(loops.front().end(),row.segments.begin(),row.segments.end());
        for(const auto id:row.sourceWireIds)
            if(std::find(boundaryIds.begin(),boundaryIds.end(),id)==boundaryIds.end())boundaryIds.push_back(id);
    }
    for(const auto& row:table.rows)if(row.role==modeling::ChainRole::HoleBoundary)loops.push_back(row.segments);
    const auto& document=window_.session_->GetDocument();
    const auto snapshot=document.Snapshot();
    struct Candidate {base::EntityId id;modeling::KernelShapeHandle handle;bool visible;std::size_t shared;};
    std::vector<Candidate> candidates;
    for(const auto* shapes:{&window_.guideShapes_,&window_.partShapes_})for(const auto& [key,handle]:*shapes) {
        const auto id=base::EntityId::Parse(key);if(!id)continue;
        const auto* entity=document.FindEntity(*id);
        if(!entity||(entity->kind!=domain::EntityKind::Part&&entity->kind!=domain::EntityKind::GuideSurface))continue;
        const auto* feature=document.FindFeature(entity->createdBy);
        std::size_t shared=0;
        if(feature)for(const auto wire:boundaryIds)
            shared+=std::find(feature->inputEntityIds.begin(),feature->inputEntityIds.end(),wire)!=feature->inputEntityIds.end();
        candidates.push_back({*id,handle,app::EntityEffectivelyVisible(snapshot,*entity),shared});
    }
    std::stable_sort(candidates.begin(),candidates.end(),[](const auto& a,const auto& b){
        // Adding an opening should not replace the perimeter's existing support
        // with another face that happens to intersect the same projected wires.
        if(a.shared!=b.shared)return a.shared>b.shared;
        if(a.visible!=b.visible)return a.visible>b.visible;
        return a.id.ToString()<b.id.ToString();
    });
    const auto append=[&](base::EntityId id){
        modeling::GuideTableRow source;source.role=modeling::ChainRole::SourceSurface;
        source.sourceWireIds={id};source.sourceLabels={document.FindEntity(id)->displayName};table.rows.push_back(std::move(source));
        table.selectedOpeningsOnly=true;
    };
    for(const auto& candidate:candidates) {
        // Do not flatten an ordinary curved perimeter onto a merely nearby,
        // unrelated plane. The existing projection allowance is appropriate
        // only for an opening or a skin referencing the selected source wires.
        const double allowance=opening||candidate.shared?tolerance.interactiveJoinMm:0;
        auto cut=kernel::TrimSurfaceRegion({candidate.handle},loops,tolerance,allowance,nullptr,nullptr,
            kernel::SupportOpenings::SelectedOnly);
        // A support with an opening that spans several faces can still be
        // usable when the user explicitly keeps its original trim.
        if(!cut.HasValue())cut=kernel::TrimSurfaceRegion({candidate.handle},loops,tolerance,allowance);
        if(!cut.HasValue())continue;
        kernel::ReleaseShape(cut.Value());append(candidate.id);return;
    }
    // An opening can span adjacent faces; retain the established minimal set
    // of native supports rather than introducing unrelated dependencies.
    if(!opening)return;
    for(const bool visible:{true,false}) {
        std::vector<modeling::KernelShapeHandle> handles;
        std::vector<base::EntityId> ids;
        for(const auto& candidate:candidates)if(!visible||candidate.visible) {
            handles.push_back(candidate.handle);ids.push_back(candidate.id);
        }
        if(handles.size()<2)continue;
        const auto cut=kernel::TrimSurfaceRegion(handles,loops,tolerance,tolerance.interactiveJoinMm);
        if(!cut.HasValue())continue;
        kernel::ReleaseShape(cut.Value());
        for(std::size_t at=0;at<handles.size()&&handles.size()>1;) {
            auto trial=handles;trial.erase(trial.begin()+at);
            const auto reduced=kernel::TrimSurfaceRegion(trial,loops,tolerance,tolerance.interactiveJoinMm);
            if(reduced.HasValue()) {kernel::ReleaseShape(reduced.Value());handles=std::move(trial);ids.erase(ids.begin()+at);}
            else ++at;
        }
        for(const auto id:ids)append(id);
        return;
    }
}
