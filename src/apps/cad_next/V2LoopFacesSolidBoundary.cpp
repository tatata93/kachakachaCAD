#include "V2LoopFacesTool.h"

#include "V2GeneratedBoundaryOutput.h"
#include "V2LoopFacesWireMatch.h"
#include "V2MainWindow.h"
#include "V2ShapeLifetime.h"
#include "kachakacha/app/ExplorerModel.h"
#include "kachakacha/app/GuideTableBuild.h"
#include "kachakacha/kernel/OcctFaceQuery.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctTessellate.h"

#include <algorithm>
#include <map>
#include <set>
#include <utility>

using namespace kachakacha::v2;

namespace {
using Wire = modeling::GuideTableSelection;
using geometry::Vector3;

struct BoundaryMatch {
    base::EntityId part;
    Vector3 translation;
    std::size_t faceCount;
};

bool WholeSelection(const document::Document& document, const modeling::SnapScene& scene,
    const std::vector<Wire>& selected, double tolerance)
{
    std::set<base::EntityId> ids;
    for (const auto& wire : selected) {
        const auto full=app::GuideSelectionOf(document,scene,wire.sourceWireId);
        if (!ids.insert(wire.sourceWireId).second || wire.segments.empty() || !full
            || !v2ui::SameTranslatedWire(*full,wire,{},tolerance)) return false;
    }
    return true;
}

std::optional<Vector3> SameBoundaryPlacement(const std::vector<Wire>& saved,
    const std::vector<Wire>& selected, double tolerance)
{
    const auto anchor=selected.front().segments.front().StartPoint();
    std::optional<Vector3> result;
    for (const auto& wire : saved) {
        const auto delta=anchor-wire.segments.front().StartPoint();
        if (!v2ui::SameTranslatedWire(wire,selected.front(),delta,tolerance)) continue;
        if (result && (*result-delta).Length()<=tolerance) continue;
        if (!v2ui::AllWiresMatch(saved,selected,delta,tolerance)) continue;
        if (result) return {};
        result=delta;
    }
    return result;
}

std::optional<Vector3> SavedBoundaryPlacement(modeling::KernelShapeHandle shape,
    const std::vector<Wire>& saved, double tolerance)
{
    const auto runs=V2GeneratedShapeBoundaries(shape,tolerance);
    if (!runs.HasValue() || runs.Value().size()!=saved.size()) return {};
    std::vector<Wire> current;
    for (const auto& run : runs.Value()) current.push_back({{}, {}, run});
    return SameBoundaryPlacement(current,saved,tolerance);
}

std::optional<BoundaryMatch> MatchGeneratedSolid(const document::Document& document,
    const modeling::SnapScene& scene, const v2ui::NativeShapes& parts,
    const std::vector<Wire>& selected, double tolerance)
{
    std::map<base::EntityId,std::vector<base::EntityId>> groups;
    for (const auto& entity : document.Snapshot().entities) {
        if (entity.kind==domain::EntityKind::Wire && entity.generatedFrom
            && parts.contains(entity.generatedFrom->ToString()))
            groups[*entity.generatedFrom].push_back(entity.id);
    }
    std::optional<BoundaryMatch> result;
    bool ambiguous=false;
    for (const auto& [part,ids] : groups) {
        if (ids.size()!=selected.size()) continue;
        std::vector<Wire> saved;
        for (const auto id : ids)
            if (auto wire=app::GuideSelectionOf(document,scene,id)) saved.push_back(std::move(*wire));
        if (saved.size()!=ids.size()) continue;
        const auto translation=SameBoundaryPlacement(saved,selected,tolerance);
        if (!translation) continue;
        const auto shape=parts.at(part.ToString());
        // Provenance can outlive an edit to the part or to a generated wire.
        // Validate the present solid before reusing its face topology.
        const auto savedPlacement=SavedBoundaryPlacement(shape,saved,tolerance);
        if (!savedPlacement) continue;
        const auto count=kernel::ShapeFaceCount(shape);
        if (!count.HasValue() || count.Value()==0) continue;
        const BoundaryMatch match{part,*savedPlacement+*translation,count.Value()};
        const bool original=std::all_of(selected.begin(),selected.end(),[&](const auto& item) {
            return std::find(ids.begin(),ids.end(),item.sourceWireId)!=ids.end();
        });
        if (original) return match;
        if (result) ambiguous=true;
        result=match;
    }
    return ambiguous?std::nullopt:result;
}
}

bool V2LoopFacesTool::TrySolidBoundaryPlan()
{
    const auto& document=window_.Session().GetDocument();
    const auto& scene=window_.Session().Scene();
    const auto tolerance=ToleranceNow().modelLinearMm;
    if (!WholeSelection(document,scene,selections_,tolerance)) return false;
    const auto match=MatchGeneratedSolid(document,scene,window_.partShapes_,selections_,tolerance);
    if (!match) return false;
    const auto* entity=document.FindEntity(match->part);
    if (!entity || entity->kind!=domain::EntityKind::Part) return false;
    solidBoundarySource_=SolidBoundarySource{match->part,match->translation};
    app::LoopFacePlan plan;
    plan.faces.resize(match->faceCount);
    plan.summaryJa="「"+entity->displayName+"」の全境界に一致。"+std::to_string(match->faceCount)
        +"面から、曲面と開口を保った独立した固定面を作れます";
    plan_=std::move(plan);
    styles_.assign(match->faceCount,modeling::FourEdgeStyle::Coons);
    methodOverride_.assign(match->faceCount,std::nullopt);
    make_.assign(match->faceCount,true);
    continuity_.assign(match->faceCount,{});
    leaveGap_.clear();
    return true;
}

void V2LoopFacesTool::BuildSolidBoundaryPreview()
{
    auto sources=CurrentSurfaceSources();
    const auto revision=window_.Session().GetDocument().Revision();
    std::vector<PreparedFace> faces(plan_->faces.size());
    modeling::ShapeMesh combined;
    const auto part=window_.partShapes_.find(solidBoundarySource_->part.ToString());
    geometry::OutputPlacement placement;
    placement.keepPosition=false;
    placement.destination.origin=solidBoundarySource_->translation;
    const auto placed=part==window_.partShapes_.end()
        ?base::Result<modeling::KernelShapeHandle>::Failure(base::MakeError("FACE-E001","元の立体が見つかりません。"))
        :kernel::PlaceOutputShape(part->second,placement);
    v2ui::ShapeListOwner previews(std::vector<modeling::KernelShapeHandle>{});
    if (!placed.HasValue()) {
        std::fill(previewFaceStatus_.begin(),previewFaceStatus_.end(),QStringLiteral("元の立体を読み取れません"));
        FinishSurfacePreview(faces,sources,revision,combined,true,previews.values);
        return;
    }
    const v2ui::ShapeListOwner stock({placed.Value()});
    bool failed=false;
    for (std::size_t i=0; i<faces.size(); ++i) {
        if (!make_[i]) {
            previewFaceStatus_[i]=QStringLiteral("作らない");
            continue;
        }
        const auto face=kernel::OutputFace(placed.Value(),i);
        if (face.HasValue()) {
            previews.values.push_back(face.Value());
            auto mesh=kernel::BuildShapeMesh(face.Value(),0,8);
            if (mesh.HasValue() && !mesh.Value().triangles.empty()) {
                faces[i].built.handle=face.Value();
                faces[i].mesh=mesh.Value();
                const auto& triangles=faces[i].mesh.triangles;
                combined.triangles.insert(combined.triangles.end(),triangles.begin(),triangles.end());
                previewFaceStatus_[i]=QStringLiteral("下見OK / 立体から固定面を取り出し");
                continue;
            }
        }
        failed=true;
        previewFaceStatus_[i]=QStringLiteral("元の面を表示できません");
    }
    FinishSurfacePreview(faces,sources,revision,combined,failed,previews.values);
}

int V2LoopFacesTool::CommitSolidBoundaryFaces()
{
    auto& document=window_.Session().GetDocument();
    int made=0;
    for (std::size_t i=0; i<preparedFaces_.size(); ++i) {
        if (!make_[i]) continue;
        auto& preview=preparedFaces_[i];
        const auto shape=preview.built.handle;
        const auto brep=kernel::CaptureOutputShape(shape);
        if (!brep.HasValue()) {
            window_.ReportDiagnostics(brep.Diagnostics());
            return 0;
        }
        const auto label=app::UniqueDisplayName(document.Snapshot(),domain::EntityKind::GuideSurface,"面(立体から固定)");
        const auto id=window_.AddFrozenToolFace(brep.Value(),label.c_str(),domain::Visibility::Visible);
        if (id.IsNil()) return 0;
        window_.guideShapes_[id.ToString()]=shape;
        window_.shapeMeshes_[shape.value]=std::move(preview.mesh);
        preview.built.handle={};
        ++made;
    }
    return made;
}
