#include <QColor>
#include <QString>
#include <QStringList>
#include "V2MainWindow.h"
#include "V2ThickenPreviewState.h"
#include "V2ThickenDock.h"
#include "V2Viewport.h"
#include "kachakacha/app/ProfileRegion.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctFaceQuery.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include <algorithm>

void V2MainWindow::ShowThickenDirectionLabels()
{
    using namespace kachakacha::v2;
    const auto& input=thicken_->input;
    const bool both=!input.toPlane && input.placement==fabrication::ThicknessPlacement::Centered;
    if (input.direction && (!input.direction->IsFinite() || input.direction->Length()<1.e-9)) return;
    const double sign=(!input.toPlane && input.placement==fabrication::ThicknessPlacement::Inside ? -1.0 : 1.0)
        *(thicken_->reverseNormal ? -1.0 : 1.0);
    const auto& scene=viewport_->ShapeViews();
    const auto tolerance=session_->GetDocument().Snapshot().settings.tolerance;
    std::vector<V2Viewport::PlacedRoleLabel> arrows;
    for (std::size_t i=0;i<input.surfaces.size();++i) {
        const auto id=input.surfaces[i];
        const auto shape=std::find_if(scene.begin(),scene.end(),[&](const auto& view){return view.entityId==id;});
        if (shape==scene.end()) continue;
        const auto& face=thicken_->faces[i];
        const auto index=face?face->ref.pickedFaceIndex:std::nullopt;
        const auto& handles=index?partShapes_:guideShapes_;
        const auto handle=handles.find(id.ToString());
        if (handle==handles.end()) continue;
        const auto samplePoint=index ? face->ref.hitPoint : (shape->mesh.minimum+shape->mesh.maximum)*0.5;
        const auto pose=kernel::FacePoseNear(handle->second,index.value_or(0),samplePoint,tolerance);
        if (!pose.HasValue()) continue;
        const auto label=input.surfaces.size()==1?QStringLiteral("SURFACE")
            :QStringLiteral("SURFACE %1").arg(i+1);
        auto axis=input.direction ? geometry::Normalized(*input.direction,1.e-12) : pose.Value().normal;
        if(input.toPlane && !input.direction) {
            if (const auto target=WorkPlaneFrameOf(input.targetPlane)) {
                axis=target->normal;
                if(geometry::Dot(target->origin-pose.Value().point,axis)<0)axis=axis*-1.;
            } else {
                const auto targetShape=std::find_if(scene.begin(),scene.end(),[&](const auto& view){
                    return view.entityId==input.targetPlane;
                });
                if(targetShape==scene.end() || !input.targetFaceBrep.empty())continue;
                const auto delta=(targetShape->mesh.minimum+targetShape->mesh.maximum)*.5-samplePoint;
                if(delta.Length()<1.e-9)continue;
                axis=geometry::Normalized(delta,1.e-12);
            }
        }
        arrows.push_back({pose.Value().point,label,
            QColor(25,103,173),pose.Value().point+axis*(input.toPlane && !input.direction ? 1. : sign),true,both});
    }
    if (!arrows.empty()) viewport_->ShowToolRoleLabels(std::move(arrows));
}

bool V2MainWindow::AddThickenFace(const kachakacha::v2::app::SelectionRef& ref)
{
    using namespace kachakacha::v2;
    if (ref.kind != app::SelectionElementKind::Face || !ref.pickedFaceIndex) return false;
    if (thicken_->SourceIndex(ref.entityId, ref.pickedFaceIndex)) return false;
    const auto part = partShapes_.find(ref.entityId.ToString());
    if (part == partShapes_.end()) return false;
    const auto face = kernel::OutputFace(part->second, *ref.pickedFaceIndex);
    if (!face.HasValue()) { ReportDiagnostics(face.Diagnostics()); return false; }
    const auto captured = kernel::CaptureOutputShape(face.Value());
    kernel::ReleaseShape(face.Value());
    if (!captured.HasValue()) { ReportDiagnostics(captured.Diagnostics()); return false; }
    thicken_->AppendSource(ref.entityId, V2ThickenFacePick{ref,captured.Value(),part->second});
    return true;
}

void V2MainWindow::PrepareThickenProfile()
{
    using namespace kachakacha::v2;
    const auto& snapshot=session_->GetDocument().Snapshot();
    const auto& selection=thicken_->linearSelection;
    std::vector<base::EntityId> wires;
    for (const auto id:selection.entityIds) {
        const auto* entity=session_->GetDocument().FindEntity(id);
        if (entity && entity->kind==domain::EntityKind::Wire) wires.push_back(id);
    }
    if (wires.empty()) return;
    thicken_->sourceHint="選んだ線で平面の閉じた輪郭を一つ指定してください。曲面の輪郭は、使う支持面を指定して「面にする」で作成してください。";
    if (wires.size()!=selection.entityIds.size()) return;
    auto regions=app::DetectProfileRegions(session_->Scene(),wires,snapshot.settings.tolerance);
    app::FilterProfileRegions(regions,app::SelectedProfileSeeds(selection),snapshot.settings.tolerance.modelLinearMm);
    if (regions.size()!=1 || regions.front().plane.maximumDeviationMm>snapshot.settings.tolerance.modelLinearMm)
        return;
    const auto& region=regions.front();
    const auto used=app::ProfileRegionEntityIds(region);
    if (std::any_of(wires.begin(),wires.end(),[&](auto id) {
        return std::find(used.begin(),used.end(),id)==used.end();
    })) return;
    modeling::GuideSurfaceRequest request;
    const auto add=[&](const app::ProfileBoundary& boundary,modeling::ChainRole role,int index) {
        modeling::GuideChain chain;
        chain.role=role; chain.index=index; chain.closed=true; chain.segments=boundary.segments;
        request.chains.push_back(std::move(chain));
    };
    add(region.outer,modeling::ChainRole::OuterBoundary,1);
    for (std::size_t i=0;i<region.holes.size();++i)
        add(region.holes[i],modeling::ChainRole::HoleBoundary,static_cast<int>(i+1));
    const auto plan=modeling::AnalyzeGuideSurfaceRequest(request,snapshot.settings.tolerance);
    if (!plan.HasValue()) return;
    const auto surface=kernel::BuildGuideSurface(request,plan.Value(),snapshot.settings.tolerance);
    if (!surface.HasValue()) { thicken_->sourceHint=surface.FirstSummaryJa(); return; }
    const auto brep=kernel::CaptureOutputShape(surface.Value().handle);
    kernel::ReleaseShape(surface.Value().handle);
    if (!brep.HasValue()) { thicken_->sourceHint=brep.FirstSummaryJa(); return; }
    app::SelectionRef ref; ref.entityId=wires.front();
    thicken_->AppendSource(ref.entityId,V2ThickenFacePick{ref,brep.Value()});
    thicken_->sourceHint.clear();
}

void V2MainWindow::BeginThickenSourcePick()
{
    using namespace kachakacha::v2;
    viewport_->CancelReferencePick();
    thickenDock_->SetPickingStop(false);
    viewport_->BeginElementPick([this](const app::PickCandidate& pick) {
        const auto* entity=session_->GetDocument().FindEntity(pick.entityId);
        if (!entity) return false;
        return entity->kind==domain::EntityKind::GuideSurface
            || (entity->kind==domain::EntityKind::Part
                && pick.kind==app::SelectionElementKind::Face && pick.pickedFaceIndex);
    }, [this](std::optional<app::PickCandidate> pick) {
        if (!pick) return;
        const auto* entity=session_->GetDocument().FindEntity(pick->entityId);
        if (!entity) return;
        if (entity->kind==domain::EntityKind::GuideSurface) {
            thicken_->ToggleGuide(pick->entityId);
        } else {
            if (const auto old=thicken_->SourceIndex(pick->entityId,pick->pickedFaceIndex)) {
                thicken_->RemoveSource(*old);
            } else {
                app::SelectionRef ref;
                ref.entityId=pick->entityId;
                ref.kind=pick->kind;
                ref.pickedFaceIndex=pick->pickedFaceIndex;
                ref.hitPoint=pick->hitPoint;
                if (!AddThickenFace(ref)) return;
            }
        }
        MirrorThickenToSelection();
        RefreshThickenAll();
    });
    SetStatus(QStringLiteral("元の面を選択中。3Dビュー、または左一覧の面・「部分を指定」を使えます。"));
}

void V2MainWindow::BindThickenInputs()
{
    using namespace kachakacha::v2;
    auto choices=ExtrudeTargets();
    const auto name=[this](const base::EntityId& id) {
        const auto* entity=session_->GetDocument().FindEntity(id);
        return entity ? QString::fromStdString(entity->displayName) : QStringLiteral("未選択");
    };
    QStringList surfaces;
    for(std::size_t i=0;i<thicken_->input.surfaces.size();++i) {
        const auto id=thicken_->input.surfaces[i];
        const auto& face=thicken_->faces[i];
        surfaces.push_back(!face?name(id):face->ref.pickedFaceIndex
            ? name(id)+QStringLiteral("：フェイス %1（選択時の形を保持）").arg(*face->ref.pickedFaceIndex+1)
            : QStringLiteral("閉じた平面輪郭（選択時の形を保持）"));
    }
    thickenDock_->SetSurfaceItems(surfaces);
    for(const auto& entity:session_->GetDocument().Snapshot().entities)
        if(entity.kind==domain::EntityKind::GuideSurface
            &&std::find(thicken_->input.surfaces.begin(),thicken_->input.surfaces.end(),entity.id)==thicken_->input.surfaces.end())
            choices.push_back({entity.id,name(entity.id)});
    thickenDock_->SetTargets(choices);
    thickenDock_->ShowStop(name(thicken_->input.targetPlane)
        +(thicken_->input.targetFaceBrep.empty()?QString():QStringLiteral("：フェイス（選択時の形を保持）")));
    thickenDock_->armSurface=[this] {BeginThickenSourcePick();};
    thickenDock_->armStop=[this] {BeginThickenStopPick();};
    thickenDock_->removeSurface=[this](int i) {
        if(i<0||i>=static_cast<int>(thicken_->input.surfaces.size()))return;
        thicken_->RemoveSource(static_cast<std::size_t>(i));
        MirrorThickenToSelection(); RefreshThickenAll();
    };
    thickenDock_->changeOffset=[this](double value) {thicken_->input.targetOffsetMm=value;RefreshThickenAll();};
}

void V2MainWindow::BeginThickenStopPick()
{
    using namespace kachakacha::v2;
    viewport_->CancelReferencePick(); thickenDock_->SetPickingStop(true);
    viewport_->BeginElementPick([this](const app::PickCandidate& pick) {
        const auto* entity=session_->GetDocument().FindEntity(pick.entityId);
        if(!entity)return false;
        if(entity->kind==domain::EntityKind::Part)
            return pick.kind==app::SelectionElementKind::Face&&pick.pickedFaceIndex.has_value();
        return entity->kind==domain::EntityKind::GuideSurface||WorkPlaneFrameOf(pick.entityId).has_value();
    },[this](std::optional<app::PickCandidate> pick) {
        thickenDock_->SetPickingStop(false);
        if(!pick)return;
        std::string brep;
        const auto* entity=session_->GetDocument().FindEntity(pick->entityId);
        if(!entity)return;
        if(entity->kind==domain::EntityKind::Part) {
            const auto shape=partShapes_.find(pick->entityId.ToString());
            if(shape==partShapes_.end()||!pick->pickedFaceIndex)return;
            const auto face=kernel::OutputFace(shape->second,*pick->pickedFaceIndex);
            if(!face.HasValue()){ReportDiagnostics(face.Diagnostics());return;}
            const auto captured=kernel::CaptureOutputShape(face.Value()); kernel::ReleaseShape(face.Value());
            if(!captured.HasValue()){ReportDiagnostics(captured.Diagnostics());return;}
            brep=captured.Value();
        }
        thicken_->input.targetPlane=pick->entityId;
        thicken_->input.targetFaceBrep=std::move(brep);
        RefreshThickenAll();
    });
    SetStatus(QStringLiteral("終端の面を選択中。3Dのフェイス／面、左ペインの面／作業平面を選んでください。"));
}
