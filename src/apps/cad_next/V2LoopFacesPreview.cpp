#include "V2Calculation.h"
#include "V2LoopFacesTool.h"
#include "V2MainWindow.h"
#include "V2Viewport.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctTessellate.h"
#include <QTimer>
#include <QString>
#include <QObject>
#include <algorithm>

using namespace kachakacha::v2;

namespace {
void ReleasePreparedFaces(auto& faces)
{
    for(const auto& face:faces)if(face.built.handle.Valid())kernel::ReleaseShape(face.built.handle);
    faces.clear();
}
}

V2LoopFacesTool::~V2LoopFacesTool()
{
    delete previewTimer_;
    ReleasePreparedFaces(preparedFaces_);
}

std::vector<app::LoopFaceMethod> V2LoopFacesTool::MethodChoices(std::size_t face) const
{
    const auto& item=plan_->faces[face];
    if (solidBoundarySource_) return {item.method};
    if (!networkTables_.empty()) {
        if (item.method==app::LoopFaceMethod::FourEdge)
            return {app::LoopFaceMethod::FourEdge,app::LoopFaceMethod::BoundaryFill};
        return {item.method};
    }
    return app::LoopFaceMethodChoices(item.sideCount,item.method==app::LoopFaceMethod::Planar,
        item.method==app::LoopFaceMethod::Loft);
}

modeling::GuideTable V2LoopFacesTool::NetworkTable(std::size_t face) const
{
    auto table=networkTables_[face];
    if (MethodOf(face)==app::LoopFaceMethod::BoundaryFill)
        table.method=modeling::GuideSurfaceMethod::BoundaryFill;
    if (!PreservesSource(face)) {
        std::erase_if(table.rows, [](const auto& row) { return row.role == modeling::ChainRole::SourceSurface; });
        table.selectedOpeningsOnly=false;
    }
    return table;
}

QString V2LoopFacesTool::SurfaceSummary() const
{
    auto summary=QString::fromStdString(plan_->summaryJa);
    std::size_t translated=0;
    bool refilled=false;
    for (std::size_t face=0; face<preparedFaces_.size(); ++face) {
        if (!make_[face]) continue;
        if (!preparedFaces_[face].translatedSupportBrep.empty()) ++translated;
        else if (MethodOf(face)!=app::LoopFaceMethod::Planar && !PreservesSource(face)) refilled=true;
    }
    if (translated) {
        if (!refilled) summary.remove(QStringLiteral("。新しく張る曲面は近似"));
        summary+=QStringLiteral("。平行移動した支持面から%1面を切り出し").arg(translated);
    }
    return summary;
}

void V2LoopFacesTool::ResetSurfacePreview()
{
    if (previewTimer_) previewTimer_->stop();
    ++previewEpoch_;
    ReleasePreparedFaces(preparedFaces_);
    previewSources_.clear();
    if (previewPending_||previewReady_) window_.viewport_->SetToolPreviewFaces({});
    previewPending_=false;
    previewReady_=false;
    previewSummary_.clear();
    previewFaceStatus_.clear();
}

void V2LoopFacesTool::ScheduleSurfacePreview()
{
    ResetSurfacePreview();
    if (!plan_||plan_->faces.empty()) return;
    if (!previewTimer_) {
        previewTimer_=new QTimer(&window_);
        previewTimer_->setSingleShot(true);
        QObject::connect(previewTimer_,&QTimer::timeout,&window_,[this]{BuildSurfacePreview();});
    }
    previewPending_=true;
    previewSummary_=QStringLiteral("面を計算中…（入力を変更すると計算し直します）");
    previewFaceStatus_.assign(plan_->faces.size(),QStringLiteral("計算中…"));
    previewTimer_->start(0);
}

namespace {
struct PreviewShapes {
    std::vector<modeling::KernelShapeHandle> handles;
    ~PreviewShapes() {for (const auto handle:handles) kernel::ReleaseShape(handle);}
};

base::Result<std::string> ResolvePreviewSupports(modeling::GuideSurfaceRequest& request,
    const std::map<std::string,modeling::KernelShapeHandle>& handles,
    const std::optional<geometry::Vector3>& translation, PreviewShapes& placedShapes)
{
    using TextResult = base::Result<std::string>;
    std::string supportBrep;
    for (auto& chain : request.chains) {
        const bool source=chain.role==modeling::ChainRole::SourceSurface;
        const auto found=handles.find((source?chain.sourceEntityId:chain.supportSurfaceId).ToString());
        if (found==handles.end()) continue;
        chain.supportShapeHandle=found->second.value;
        if (!translation || !source) continue;
        geometry::OutputPlacement placement;
        placement.keepPosition=false;
        placement.destination.origin=*translation;
        auto placed=kernel::PlaceOutputShape(found->second,placement);
        if (!placed.HasValue()) return TextResult::Failure(placed.Diagnostics());
        placedShapes.handles.push_back(placed.Value());
        chain.supportShapeHandle=placed.Value().value;
        auto captured=kernel::CaptureOutputShape(placed.Value());
        if (!captured.HasValue()) return captured;
        supportBrep=std::move(captured.Value());
    }
    return TextResult::Success(std::move(supportBrep));
}
}

std::map<std::string,std::uint64_t> V2LoopFacesTool::CurrentSurfaceSources() const
{
    std::map<std::string,std::uint64_t> sources;
    for (const auto* map : {&window_.guideShapes_,&window_.partShapes_})
        for (const auto& [id,handle] : *map) sources[id]=handle.value;
    return sources;
}

void V2LoopFacesTool::BuildSurfacePreview()
{
    if (previewTimer_) previewTimer_->stop();
    if (!Active()||!plan_||!previewPending_) return;
    previewPending_=false;
    if (solidBoundarySource_) {
        BuildSolidBoundaryPreview();
        return;
    }
    const auto epoch=previewEpoch_;
    const auto revision=window_.Session().GetDocument().Revision();
    std::vector<PreparedFace> prepared(plan_->faces.size());
    auto sources=CurrentSurfaceSources();
    dock_->SetProgressText(QStringLiteral("面を計算中…"));
    auto handles=window_.guideShapes_;
    handles.insert(window_.partShapes_.begin(),window_.partShapes_.end());
    PreviewShapes temporary;
    base::DeterministicIdGenerator ids{9271};
    std::vector<base::EntityId> builtIds(plan_->faces.size());
    std::vector<modeling::GuideTableSelection> pieces;
    for (const auto& piece:plan_->pieces)
        pieces.push_back({selections_[piece.source].sourceWireId,selections_[piece.source].label,piece.segments});
    modeling::ShapeMesh combined;
    bool failed=false;
    for (const auto at:BuildOrder()) {
        auto face=plan_->faces[at];face.method=MethodOf(at);
        std::vector<modeling::SurfaceContinuity> continuity;
        std::vector<base::EntityId> supports;
        EdgeSupports(at,builtIds,continuity,supports);
        const auto table=networkTables_.empty()?app::LoopFaceTable(pieces,face,ToleranceNow(),continuity,supports)
            :base::Result<modeling::GuideTable>::Success(NetworkTable(at));
        auto error=table.FirstSummaryJa();
        if (table.HasValue()) {
            auto styled=table.Value();styled.fourEdgeStyle=styles_[at];
            auto request=modeling::ToGuideSurfaceRequest(styled,ToleranceNow());
            error=request.FirstSummaryJa();
            if (request.HasValue()) {
                auto filled=request.Value();
                PreviewShapes placedSupports;
                auto support=ResolvePreviewSupports(filled,handles,networkTranslation_,placedSupports);
                const auto analysis=support.HasValue()?modeling::AnalyzeGuideSurfaceRequest(filled,ToleranceNow())
                    :base::Result<modeling::GuideSurfaceAnalysis>::Failure(support.Diagnostics());
                error=analysis.FirstSummaryJa();
                if (analysis.HasValue()) {
                    auto built=V2Calculation::Call(nullptr, "面を生成しています…",
                        [](const auto&... values) { return kernel::BuildGuideSurfaceForCreation(values...); },
                        filled,analysis.Value(),ToleranceNow());
                    auto supportBrep=std::move(support.Value());
                    const bool current=epoch==previewEpoch_ && revision==window_.Session().GetDocument().Revision() && plan_;
                    if (!built.HasValue() && current && !methodOverride_[at]) {
                        if (auto translated=BuildOnTranslatedSupport(styled)) {
                            built=base::Result<modeling::GuideSurfaceResult>::Success(std::move(translated->built));
                            supportBrep=std::move(translated->supportBrep);
                        }
                    }
                    if (built.HasValue()) temporary.handles.push_back(built.Value().handle);
                    if(epoch!=previewEpoch_||revision!=window_.Session().GetDocument().Revision()||!plan_)return;
                    error=built.FirstSummaryJa();
                    if(!built.HasValue()&&!built.Diagnostics().empty()&&!built.Diagnostics().front().detailsJa.empty())
                        error+=" "+built.Diagnostics().front().detailsJa;
                    if (built.HasValue()) {
                        builtIds[at]=ids.NextTyped<base::IdKind::Entity>();
                        handles[builtIds[at].ToString()]=built.Value().handle;
                        const auto mesh=kernel::BuildShapeMesh(built.Value().handle,0,8);
                        error=mesh.FirstSummaryJa();
                        if (mesh.HasValue() && !mesh.Value().triangles.empty()) {
                            prepared[at]={built.Value(),mesh.Value(),std::move(supportBrep)};
                            combined.triangles.insert(combined.triangles.end(),mesh.Value().triangles.begin(),mesh.Value().triangles.end());
                            previewFaceStatus_[at]=QStringLiteral("下見OK / 境界の最大ずれ %1 mm").arg(built.Value().maximumDeviationMm,0,'g',3);
                            if (!prepared[at].translatedSupportBrep.empty())
                                previewFaceStatus_[at]+=QStringLiteral(" / 平行移動した支持面から切り出し");
                            continue;
                        }
                        if (mesh.HasValue()) {
                            error = "面は生成できましたが、表示用に三角形へ分割できませんでした。";
                        }
                    }
                }
            }
        }
        failed=true;
        previewFaceStatus_[at]=QStringLiteral("生成不可: ")+QString::fromStdString(error);
    }
    for (std::size_t at=0;at<make_.size();++at) if (!make_[at]) previewFaceStatus_[at]=QStringLiteral("作らない");
    if(epoch!=previewEpoch_||revision!=window_.Session().GetDocument().Revision())return;
    FinishSurfacePreview(prepared,sources,revision,combined,failed,temporary.handles);
}

void V2LoopFacesTool::FinishSurfacePreview(std::vector<PreparedFace>& prepared,
    std::map<std::string,std::uint64_t>& sources, std::uint64_t revision, const modeling::ShapeMesh& combined,
    bool failed, std::vector<modeling::KernelShapeHandle>& temporary)
{
    previewReady_=!failed&&!combined.triangles.empty();
    if(previewReady_) {
        preparedFaces_=std::move(prepared);previewSources_=std::move(sources);previewRevision_=revision;
        temporary.clear(); // The preview owns these until they are committed or cancelled.
    }
    previewSummary_=previewReady_?QStringLiteral("面の下見を表示中。形を確認してEnterで確定します。")
        :QStringLiteral("面の下見を作れません。各候補の理由を確認し、入力・作り方を変更してください。");
    std::vector<std::vector<geometry::Vector3>> triangles;
    if (previewReady_) for (const auto& t:combined.triangles) triangles.push_back({t.points[0],t.points[1],t.points[2]});
    window_.viewport_->SetToolPreviewFaces(std::move(triangles),previewReady_?&combined:nullptr);
    ShowDock();
    window_.ShowToolFooter(QStringLiteral("面にする: %1 / Preview only").arg(SurfaceSummary()));
    window_.SetStatus(previewSummary_);
}
