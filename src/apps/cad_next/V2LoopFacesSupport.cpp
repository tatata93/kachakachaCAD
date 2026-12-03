// Preserve an existing body skin when a selected outline cuts a region from it.
// A concave perimeter is not four semantic sides of a Coons patch: refilling it
// can reproduce every boundary point while pulling the middle into a dent.
#include "V2LoopFacesTool.h"
#include "V2MainWindow.h"
#include "kachakacha/app/GroupTree.h"
#include "kachakacha/kernel/OcctSurfaceRegion.h"
#include <QString>
#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

using namespace kachakacha::v2;

namespace {
using modeling::ChainRole;
using modeling::GuideTable;
using modeling::GuideTableRow;
using Boundary = std::vector<geometry::CurveSegment>;

bool IsOuter(const GuideTableRow& row)
{
    return row.role==ChainRole::OuterBoundary || row.role==ChainRole::BoundarySide;
}

GuideTableRow OpeningFrom(const GuideTable& table)
{
    GuideTableRow opening;
    opening.role=ChainRole::HoleBoundary;
    for(const auto& row:table.rows) {
        if(!IsOuter(row))continue;
        opening.segments.insert(opening.segments.end(),row.segments.begin(),row.segments.end());
        for(const auto id:row.sourceWireIds) {
            if(std::find(opening.sourceWireIds.begin(),opening.sourceWireIds.end(),id)!=opening.sourceWireIds.end())continue;
            opening.sourceWireIds.push_back(id);
            opening.sourceLabels.emplace_back("選択境界");
        }
    }
    return opening;
}

bool HasOpening(const GuideTable& table)
{
    return std::any_of(table.rows.begin(),table.rows.end(),
        [](const auto& row){return row.role==ChainRole::HoleBoundary;});
}

double BoundarySize(const Boundary& outline,double tolerance)
{
    geometry::Bounds3 bounds;
    for(const auto& curve:outline) {
        const auto section=curve.Bounds(tolerance);
        if(section.empty)continue;
        bounds.Add(section.minimum);
        bounds.Add(section.maximum);
    }
    return bounds.DiagonalLength();
}

struct SupportedOutline {
    GuideTableRow boundary;
    std::vector<Boundary> loops;
    std::vector<modeling::KernelShapeHandle> supports;
    std::vector<GuideTableRow> inferredSources;
    double size=0;
};

bool CanCutOpenings(const SupportedOutline& parent,const std::vector<Boundary>& loops,
    const geometry::GeometryTolerance& tolerance)
{
    if(parent.supports.empty())return false;
    const auto cut=kernel::TrimSurfaceRegion(parent.supports,loops,tolerance,tolerance.interactiveJoinMm,
        nullptr,nullptr,kernel::SupportOpenings::SelectedOnly);
    if(!cut.HasValue())return false;
    kernel::ReleaseShape(cut.Value());
    return true;
}
}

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

void V2LoopFacesTool::AttachSourceSupports(modeling::GuideTable& table,bool opening,bool sharedOnly)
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
        if(sharedOnly&&shared==0)continue;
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
        if(!cut.HasValue()&&!sharedOnly)
            cut=kernel::TrimSurfaceRegion({candidate.handle},loops,tolerance,allowance);
        if(!cut.HasValue())continue;
        kernel::ReleaseShape(cut.Value());append(candidate.id);return;
    }
    // An opening can span adjacent faces; retain the established minimal set
    // of native supports rather than introducing unrelated dependencies.
    if(!opening)return;
    if(sharedOnly) {
        for(std::size_t first=0;first<candidates.size();++first)
            for(std::size_t second=first+1;second<candidates.size();++second) {
                const auto& a=candidates[first];
                const auto& b=candidates[second];
                const auto cut=kernel::TrimSurfaceRegion({a.handle,b.handle},loops,tolerance,
                    tolerance.interactiveJoinMm,nullptr,nullptr,kernel::SupportOpenings::SelectedOnly);
                if(!cut.HasValue())continue;
                kernel::ReleaseShape(cut.Value());
                append(a.id);append(b.id);
                return;
            }
    }
    const auto openings=sharedOnly?kernel::SupportOpenings::SelectedOnly:kernel::SupportOpenings::Preserve;
    for(const bool visible:{true,false}) {
        std::vector<modeling::KernelShapeHandle> handles;
        std::vector<base::EntityId> ids;
        for(const auto& candidate:candidates)if(!visible||candidate.visible) {
            handles.push_back(candidate.handle);ids.push_back(candidate.id);
        }
        if(handles.size()<2)continue;
        const auto cut=kernel::TrimSurfaceRegion(handles,loops,tolerance,tolerance.interactiveJoinMm,nullptr,nullptr,openings);
        if(!cut.HasValue())continue;
        kernel::ReleaseShape(cut.Value());
        for(std::size_t at=0;at<handles.size()&&handles.size()>1;) {
            auto trial=handles;trial.erase(trial.begin()+at);
            const auto reduced=kernel::TrimSurfaceRegion(trial,loops,tolerance,tolerance.interactiveJoinMm,nullptr,nullptr,openings);
            if(reduced.HasValue()) {kernel::ReleaseShape(reduced.Value());handles=std::move(trial);ids.erase(ids.begin()+at);}
            else ++at;
        }
        for(const auto id:ids)append(id);
        return;
    }
}

std::vector<modeling::KernelShapeHandle> V2LoopFacesTool::SourceHandles(const GuideTable& table) const
{
    std::vector<modeling::KernelShapeHandle> result;
    for(const auto& row:table.rows)if(row.role==ChainRole::SourceSurface) {
        for(const auto id:row.sourceWireIds) {
            if(const auto shape=window_.guideShapes_.find(id.ToString());shape!=window_.guideShapes_.end())
                result.push_back(shape->second);
            else if(const auto part=window_.partShapes_.find(id.ToString());part!=window_.partShapes_.end())
                result.push_back(part->second);
        }
    }
    return result;
}

bool V2LoopFacesTool::ResolveSupportedOpenings(std::vector<GuideTable>& tables)
{
    if(tables.size()<2)return true;
    const auto tolerance=ToleranceNow();
    std::vector<SupportedOutline> outlines;
    for(const auto& table:tables) {
        auto& outline=outlines.emplace_back();
        outline.boundary=OpeningFrom(table);
        outline.size=BoundarySize(outline.boundary.segments,tolerance.interactiveJoinMm*.5);
        outline.loops.push_back(outline.boundary.segments);
        for(const auto& row:table.rows)if(row.role==ChainRole::HoleBoundary)outline.loops.push_back(row.segments);
        outline.supports=SourceHandles(table);
    }

    const auto fits=[&](std::size_t parent,std::size_t child){
        auto& outline=outlines[parent];
        auto loops=outline.loops;
        loops.push_back(outlines[child].boundary.segments);
        if(!outline.supports.empty())return CanCutOpenings(outline,loops,tolerance);

        // The selected outer rim can span several original faces when the
        // divider is unselected. Only consider supports sharing those old
        // outer wires, and require that the selected hole cuts those faces.
        auto trialTable=tables[parent];
        trialTable.rows.push_back(outlines[child].boundary);
        AttachSourceSupports(trialTable,true,true);
        SupportedOutline trial;
        trial.supports=SourceHandles(trialTable);
        if(!CanCutOpenings(trial,loops,tolerance))return false;
        outline.supports=std::move(trial.supports);
        for(auto& row:trialTable.rows)if(row.role==ChainRole::SourceSurface)
            outline.inferredSources.push_back(std::move(row));
        return true;
    };
    std::vector<std::optional<std::size_t>> parents(tables.size());
    for(std::size_t child=0;child<tables.size();++child) {
        if(HasOpening(tables[child]) || outlines[child].boundary.segments.empty())continue;
        for(std::size_t parent=0;parent<tables.size();++parent) {
            if(outlines[parent].size<=outlines[child].size+tolerance.modelLinearMm)continue;
            const auto& chosen=parents[child];
            if(chosen && outlines[parent].size>outlines[*chosen].size+tolerance.modelLinearMm)continue;
            if(!fits(parent,child))continue;
            if(chosen && std::abs(outlines[parent].size-outlines[*chosen].size)<=tolerance.modelLinearMm)
                return false;
            parents[child]=parent;
        }
    }
    std::vector<bool> isOpening(tables.size(),false);
    // A loop inside an opening is an island. Keep even nesting levels as
    // separate faces and apply only their immediate children as openings.
    for(std::size_t i=0;i<tables.size();++i) {
        for(auto parent=parents[i];parent;parent=parents[*parent]) isOpening[i]=!isOpening[i];
    }
    for(std::size_t i=0;i<tables.size();++i) {
        if(isOpening[i])continue;
        auto loops=outlines[i].loops;
        for(std::size_t child=0;child<tables.size();++child)
            if(parents[child]==i)loops.push_back(outlines[child].boundary.segments);
        if(loops.size()==outlines[i].loops.size())continue;
        if(loops.size()>outlines[i].loops.size()+1 && !CanCutOpenings(outlines[i],loops,tolerance))return false;
        for(auto& source:outlines[i].inferredSources)tables[i].rows.push_back(std::move(source));
        for(std::size_t child=0;child<tables.size();++child)
            if(parents[child]==i)tables[i].rows.push_back(outlines[child].boundary);
        tables[i].selectedOpeningsOnly=true;
    }
    std::size_t keep=0;
    for(std::size_t i=0;i<tables.size();++i)if(!isOpening[i]) {
        if(keep!=i)tables[keep]=std::move(tables[i]);
        ++keep;
    }
    tables.resize(keep);
    return true;
}

bool V2LoopFacesTool::AttachNetworkSupports(bool notch)
{
    for(auto& table:networkTables_)AttachSourceSupports(table,notch||HasOpening(table));
    return ResolveSupportedOpenings(networkTables_);
}
