#include "V2FabricationSources.h"
#include "kachakacha/kernel/OcctFaceQuery.h"
#include "kachakacha/kernel/OcctFabricationRegion.h"

// The trimmed guide may have a curved support. Keep its actual trim curves
// (including arcs), while retaining the native UV region for deviation checks.
bool PrepareSheetSources(const kachakacha::v2::document::Document& doc,
    const kachakacha::v2::modeling::SnapScene& scene,
    const std::vector<kachakacha::v2::base::EntityId>& ids,
    std::vector<kachakacha::v2::app::FabricationSource>& sources)
{
    using namespace kachakacha::v2;
    using modeling::ChainRole;
    if (sources.size()!=ids.size()) return false;
    for (std::size_t i=0; i<ids.size(); ++i) {
        auto& source=sources[i];
        if (!(ids[i]==source.entityId)) return false;
        const auto* entity=doc.FindEntity(ids[i]);
        const auto* feature=entity?doc.FindFeature(entity->createdBy):nullptr;
        const auto* guide=feature?std::get_if<domain::CreateGuideSurfaceDefinition>(&feature->definition):nullptr;
        if (!guide || (guide->method!=5 && guide->method!=8)) continue;
        if (guide->roles.size()!=guide->chains.size()) return false;
        std::vector<geometry::CurveSegment> outer;
        std::vector<std::vector<geometry::CurveSegment>> holes;
        for (std::size_t j=0; j<guide->chains.size(); ++j) {
            const auto role=static_cast<ChainRole>(guide->roles[j]);
            if (role==ChainRole::SourceSurface) continue;
            const auto chain=app::ResolveGuideSegmentChain(doc,scene,guide->chains[j]);
            if (!chain.HasValue()) return false;
            const auto& edges=chain.Value().segments;
            if (role==ChainRole::HoleBoundary) holes.push_back(edges);
            else if (role==ChainRole::OuterBoundary || role==ChainRole::BoundarySide)
                outer.insert(outer.end(),edges.begin(),edges.end());
            else return false;
        }
        if (outer.empty() || (!source.evaluate && !source.flatBoundary)) return false;
        if (source.flatBoundary && source.flatOpenings.size()!=holes.size()) return false;
        source.flatBoundary=std::move(outer);
        source.flatOpenings=std::move(holes);
    }
    return true;
}

void AppendNativeFabricationSources(kachakacha::v2::modeling::KernelShapeHandle handle,
    kachakacha::v2::base::EntityId entity,const std::string& name,
    std::vector<kachakacha::v2::app::FabricationSource>& sources)
{
    using namespace kachakacha::v2;
    const auto count=kernel::ShapeFaceCount(handle);
    if(!count.HasValue()) {
        app::FabricationSource source;source.entityId=entity;source.name=name;
        source.samplingDiagnostics=count.Diagnostics();sources.push_back(std::move(source));return;
    }
    for(std::size_t face=0;face<count.Value();++face) {
        app::FabricationSource source;source.entityId=entity;source.faceIndex=face;
        source.name=name+(count.Value()>1 ? " 面"+std::to_string(face+1) : "");
        // A trimmed scan chart warps parameter lines around notches. It is not
        // the supporting surface from which physical strips must be developed.
        const auto boundary=kernel::FaceBoundaryOf(handle,face,geometry::GeometryTolerance{});
        if(boundary.HasValue()) {
            source.flatBoundary=boundary.Value().outerLoop;
            source.flatOpenings=boundary.Value().holeLoops;
        } else {
            const auto region=kernel::FabricationRegionOf(handle,face,.0005);
            if(region.HasValue()) {
                source.samples=region.Value().samples;source.evaluate=region.Value().evaluate;
                // A complete UV rectangle still needs its material/assembly
                // correspondence when classification is followed by freezing.
                // Omitting it produced a pattern without any rails to freeze.
                source.materialRegionsUv.push_back({region.Value().loops});
                source.boundarySamplingDeviationMm=region.Value().boundarySamplingDeviationMm;
            } else source.samplingDiagnostics=region.Diagnostics();
        }
        sources.push_back(std::move(source));
    }
}
