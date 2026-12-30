#include "kachakacha/app/FabricationEvaluate.h"

#include "kachakacha/fabrication/ReliefCut.h"

#include "kachakacha/app/FabricationOpenings.h"

#include "kachakacha/fabrication/CurvedPanel.h"
#include "kachakacha/fabrication/PlanarPanel.h"
#include "kachakacha/geometry/WireChain.h"

#include <algorithm>
#include <limits>
#include <cmath>
#include <cstdio>

namespace kachakacha::v2::app {
namespace {

using base::MakeError;
using base::Result;
using fabrication::BandMesh;
using fabrication::PatternPanel;

bool IsCompleteMaterialRectangle(const std::vector<fabrication::BandMaterialRegion>& regions)
{
    if(regions.size()!=1||regions[0].loops.size()!=1||regions[0].loops[0].size()<4)return false;
    const auto& loop=regions[0].loops[0];
    const double epsilon=geometry::GeometryTolerance{}.numericEpsilon;
    double twiceArea=0;
    for(std::size_t i=0;i<loop.size();++i){
        const auto a=loop[i],b=loop[(i+1)%loop.size()];
        const bool onU=std::abs(a.u-b.u)<=epsilon&&(std::abs(a.u)<=epsilon||std::abs(a.u-1)<=epsilon);
        const bool onV=std::abs(a.v-b.v)<=epsilon&&(std::abs(a.v)<=epsilon||std::abs(a.v-1)<=epsilon);
        if(!onU&&!onV)return false;
        twiceArea+=a.u*b.v-a.v*b.u;
    }
    return std::abs(std::abs(twiceArea)*.5-1)<=epsilon*(loop.size()+1);
}

[[nodiscard]] std::string Rounded(double value)
{
    if(value!=0&&std::abs(value)<.001){char buffer[64];
        std::snprintf(buffer,sizeof(buffer),"%.6g",value);return buffer;}
    const double snapped = std::round(value * 1000.0) / 1000.0;
    std::string text = std::to_string(snapped);
    while (text.size() > 1 && text.back() == '0') {
        text.pop_back();
    }
    if (!text.empty() && text.back() == '.') {
        text.pop_back();
    }
    return text;
}

//! 型紙になった部材の切れ目を、まとめて検査する。断る理由だけを返す。
//!
//! 検査の中身は core(fabrication/ReliefCut)にある。ここは型紙の形を
//! そちらの言葉へ詰め替えるだけである。
//!
//! 上限は近似の定義から来る。紙とプラ板と真鍮で、残してよい幅が違う。
[[nodiscard]] std::vector<base::Diagnostic> CheckReliefCutsOnPanels(
    const std::vector<PatternPanel>& panels, double toleranceMm,
    double maximumDepthRatio, double minimumLigamentMm)
{
    fabrication::FabricationSettings settings;
    settings.maximumReliefDepthRatio = maximumDepthRatio;
    settings.minimumLigamentMm = minimumLigamentMm;
    std::vector<base::Diagnostic> problems;
    for (const PatternPanel& panel : panels) {
        if (panel.reliefCuts.empty()) {
            continue;
        }
        fabrication::ReliefPanel target;
        target.panelId = panel.panelId;
        target.outline = panel.outline;
        target.openings = panel.openings;
        std::vector<fabrication::ReliefCut> cuts;
        cuts.reserve(panel.reliefCuts.size());
        for (std::size_t index = 0; index < panel.reliefCuts.size(); ++index) {
            fabrication::ReliefCut cut;
            // 名前は「どの部材の何本目か」。番号だけだと、部材が増えたときに追えない。
            cut.cutId = panel.panelId + " の切れ目 " + std::to_string(index + 1);
            cut.centerPath = panel.reliefCuts[index];
            // 利用者が引いたのは1本の線なので、まっすぐな切れ目として見る。
            cut.shape = fabrication::ReliefShape::StraightSlit;
            cuts.push_back(std::move(cut));
        }
        const auto validated = fabrication::ValidateReliefCuts(target, cuts, settings,
            toleranceMm);
        if (!validated.HasValue()) {
            for (const auto& diagnostic : validated.Diagnostics()) {
                problems.push_back(diagnostic);
            }
        }
    }
    return problems;
}

//! 平らな部材を作る。開口と折り線は、外周と同じ平面に載っている部材へ入れる。
//! 窓は、それが描かれている壁のものである。人に選ばせない。近いほうへ寄せない。
[[nodiscard]] Result<std::vector<PatternPanel>> BuildPlanarWithMarkings(
    std::vector<fabrication::PlanarPanelRequest> planar, const FabricationMarkings& markings,
    double toleranceMm, double maximumReliefDepthRatio, double minimumReliefLigamentMm)
{
    using Out = Result<std::vector<PatternPanel>>;
    for (const auto& opening : markings.openings) {
        const auto chosen = fabrication::PanelForOpening(planar, opening, toleranceMm);
        if (!chosen.has_value()) {
            return Out::Failure(MakeError("FAB-M003",
                "その線は、どの部材の面にも載っていません。",
                "開口や折り線は、部材と同じ平面の上に描いてください。"));
        }
        planar[*chosen].openings.push_back(opening);
    }
    for (const auto& fold : markings.folds) {
        const auto chosen = fabrication::PanelForOpening(planar, fold, toleranceMm);
        if (!chosen.has_value()) {
            return Out::Failure(MakeError("FAB-M003",
                "その線は、どの部材の面にも載っていません。",
                "開口や折り線は、部材と同じ平面の上に描いてください。"));
        }
        // 折り線は切らない。切ると、折るところで板が分かれてしまう。
        planar[*chosen].folds.push_back(fold);
        planar[*chosen].foldIsMountain.push_back(true);
    }
    for (const auto& cut : markings.reliefCuts) {
        // 切れ目は開いた線。閉じた線を切ると、それは開口(穴)であって切れ目ではない。
        if (geometry::SegmentsFormClosedLoop(cut, geometry::GeometryTolerance{})) {
            return Out::Failure(MakeError("FAB-M005", "切れ目は開いた線にしてください。",
                "閉じた線は「境界の役割」で開口にしてください。"));
        }
        const auto chosen = fabrication::PanelForOpening(planar, cut, toleranceMm);
        if (!chosen.has_value()) {
            return Out::Failure(MakeError("FAB-M003",
                "その線は、どの部材の面にも載っていません。",
                "切れ目は、平らな部材と同じ平面の上に描いてください(曲がった面の切れ目はまだ入りません)。"));
        }
        planar[*chosen].reliefCuts.push_back(cut);
    }
    auto built = fabrication::BuildPlanarPanels(planar, toleranceMm);
    if (!built.HasValue()) {
        return built;
    }
    // 切れ目が、部材を千切ったり小片を落としたりしないかを確かめる(§7.5)。
    //
    // ここまで、利用者が引いた切れ目は一度も検査されずに型紙へ載っていた。
    // 深すぎる切れ目、開口へ食い込む切れ目、交わる切れ目は、
    // 切ってから初めて分かる。材料を使い切ったあとで分かるのがいちばん困る。
    const auto checked = CheckReliefCutsOnPanels(built.Value(), toleranceMm,
        maximumReliefDepthRatio, minimumReliefLigamentMm);
    if (!checked.empty()) {
        return Out::Failure(checked);
    }
    return built;
}

Result<FabricationEvaluation> EvaluateByBands(const domain::CreateFabricationModelDefinition&,
    const std::vector<FabricationSource>&,const FabricationMarkings&,double);
//! V2 方式: 面ごとに「伸ばさずに平らにできるか」を検査して展開する。
[[nodiscard]] Result<FabricationEvaluation> EvaluateByClassification(
    const domain::CreateFabricationModelDefinition& definition,
    const std::vector<FabricationSource>& sources, const FabricationMarkings& markings,
    double toleranceMm)
{
    using Out = Result<FabricationEvaluation>;
    if(std::any_of(sources.begin(),sources.end(),[](const auto& source){return !source.materialRegionsUv.empty();})){
        for(const auto& source:sources)if(source.samples){
            const auto checked=fabrication::BuildCurvedPanel(source.name,*source.samples,definition.targetMaxDeviation.value);
            if(!checked.HasValue())return Out::Failure(checked.Diagnostics());
        }
        auto one=definition;one.method=1;one.equalPartCount=one.maximumPartCount=1;one.splitAtCorners=false;
        one.splitAxis=2;one.adaptiveSpacing=false;one.automaticBoundaries=true;one.manualBoundaries.clear();
        auto result=EvaluateByBands(one,sources,markings,toleranceMm);
        if(result.HasValue()){auto made=result.Value();made.summaryJa="展開可能な曲面の外周と穴を保持。"+made.summaryJa;return Out::Success(std::move(made),result.Diagnostics());}
        return result;
    }
    FabricationEvaluation made;
    made.method = FabricationMethod::ClassifyFaces;
    std::vector<fabrication::PlanarPanelRequest> planar;
    // planar は下でまとめて型紙にするので、どの物体からの依頼かを並びのまま覚えておく。
    // 3D で押した物体を部材番号へ変えるためだけに使う(PanelIndexForPick)。
    std::vector<PanelOrigin> planarOrigins;
    for (const FabricationSource& source : sources) {
        if (source.samples.has_value()) {
            const auto panel = fabrication::BuildCurvedPanel(source.name, *source.samples,
                definition.targetMaxDeviation.value);
            if (!panel.HasValue()) {
                // 伸ばさずには平らにできない面は断る。近い形へ均して成功にしない。
                // 均したいなら、V1 方式(帯近似)を選ぶ。
                return Out::Failure(panel.Diagnostics());
            }
            made.panels.push_back(panel.Value().panel);
            made.panelOrigins.push_back(PanelOrigin{source.entityId, source.faceIndex});
            made.maximumDeviationMm =
                std::max(made.maximumDeviationMm, panel.Value().distortionMm);
            continue;
        }
        if (source.flatBoundary.has_value()) {
            fabrication::PlanarPanelRequest request;
            request.panelId = source.name;
            request.boundary = *source.flatBoundary;
            request.openings = source.flatOpenings;
            planar.push_back(std::move(request));
            planarOrigins.push_back(PanelOrigin{source.entityId, source.faceIndex});
        }
    }
    if (!planar.empty()) {
        const auto panels = BuildPlanarWithMarkings(std::move(planar), markings, toleranceMm,
            definition.maximumReliefDepthRatio, definition.minimumReliefLigamentMm);
        if (!panels.HasValue()) {
            return Out::Failure(panels.Diagnostics());
        }
        // BuildPlanarWithMarkings は依頼と同じ数・同じ並びで返す(分けたり束ねたりしない)。
        for (std::size_t index = 0; index < panels.Value().size(); ++index) {
            made.panels.push_back(panels.Value()[index]);
            made.panelOrigins.push_back(index < planarOrigins.size()
                    ? planarOrigins[index]
                    : PanelOrigin{});
        }
    }
    made.reachedTolerance = true;
    made.summaryJa = "面を分類して " + std::to_string(made.panels.size()) + " 枚の部材にしました。";
    return Out::Success(std::move(made));
}

//! 帯近似した面1つぶんの中身。開口を切り出すのに、メッシュと境目を覚えておく。
struct BandedSource {
    fabrication::BandApproximationResult bands;
    fabrication::BandMesh mesh;
    std::size_t firstPanelIndex = 0;
    std::vector<FabricationEvaluation::MaterialPanel> materials;
    std::vector<std::vector<std::size_t>> bandPanels;
    double boundarySquared=0;std::size_t boundarySamples=0;
};

//! 面1つを帯へ近似し、型紙の部材にする。
[[nodiscard]] Result<BandedSource> ApproximateSource(
    const domain::CreateFabricationModelDefinition& definition,
    const FabricationSource& source, std::vector<PatternPanel>& panels)
{
    using Out = Result<BandedSource>;
    const fabrication::SampledSurface surface(*source.samples, source.evaluate);
    fabrication::BandApproximationOptions options = BandOptionsOf(definition);
    // 自動 / 縦 / 横 は面ごとに実際の軸へ決める(縦横は世界の上下、自動は曲がりで)。
    options.splitAxis = fabrication::ResolveSplitAxis(surface, SplitDirectionOf(definition));
    if(options.equalPartCount==1&&!options.splitAtCorners&&SplitDirectionOf(definition)==fabrication::BandSplitDirection::Auto)
        options.splitAxis=fabrication::MeasureAxisDeviation(surface,fabrication::BandSplitAxis::U)
            <fabrication::MeasureAxisDeviation(surface,fabrication::BandSplitAxis::V)
            ?fabrication::BandSplitAxis::U:fabrication::BandSplitAxis::V;
    auto bands = fabrication::ApproximateBands(surface, options);
    if (!bands.HasValue()) {
        return Out::Failure(bands.Diagnostics());
    }
    const auto parameters=fabrication::AdaptiveRailParameters(surface,options.splitAxis,
        bands.Value().railParameters,definition.targetMaxDeviation.value*(source.materialRegionsUv.empty()?.01:.1));
    if(!parameters.HasValue())return Out::Failure(parameters.Diagnostics());
    const auto mesh = fabrication::DevelopBandMesh(surface, options.splitAxis,
        bands.Value().railParameters,96,parameters.Value());
    if (!mesh.HasValue()) {
        return Out::Failure(mesh.Diagnostics());
    }
    BandedSource made;
    made.bands = bands.Value();
    made.bands.maximumDeviationMm+=fabrication::RailSamplingDeviation(surface,options.splitAxis,
        made.bands.railParameters,parameters.Value());
    made.bands.reachedRequestedTolerance=made.bands.maximumDeviationMm<=options.maximumDeviationMm+1e-9;
    made.mesh = mesh.Value();
    if(made.mesh.BandCount()==1){
        // A one-axis sheet may follow parallel generators within the requested
        // approximation budget. Avoid microscopic twisted facets in a nearly
        // extruded source; measure and report the adjustment, never relax tolerance.
        geometry::Vector3 direction{};
        for(std::size_t i=0;i<made.mesh.world[0].size();++i)direction=direction+made.mesh.world[1][i]-made.mesh.world[0][i];
        if(direction.LengthSquared()>1e-18){
            direction=geometry::Normalized(direction);const auto axis=options.splitAxis;
            const auto aligned=[&](double u,double v){
                const double along=axis==fabrication::BandSplitAxis::U?v:u,across=axis==fabrication::BandSplitAxis::U?u:v;
                const auto a=surface.EvaluateSplit(axis,0,along),b=surface.EvaluateSplit(axis,1,along);
                return (a+b)*.5+direction*((across-.5)*geometry::Dot(b-a,direction));
            };
            double adjustment=0;
            for(std::size_t i=1;i<parameters.Value().size();++i)for(int k=0;k<=4;++k){
                const double t=parameters.Value()[i-1]+(parameters.Value()[i]-parameters.Value()[i-1])*k/4.;
                for(double across:{0.,1.}){const double u=axis==fabrication::BandSplitAxis::U?across:t,v=axis==fabrication::BandSplitAxis::U?t:across;
                    adjustment=std::max(adjustment,geometry::Distance(surface.Evaluate(u,v),aligned(u,v)));}
            }
            if(adjustment>1e-12&&made.bands.maximumDeviationMm+adjustment+source.boundarySamplingDeviationMm<=options.maximumDeviationMm){
                const fabrication::SampledSurface adjusted(*source.samples,aligned);
                const auto developed=fabrication::DevelopBandMesh(adjusted,axis,made.bands.railParameters,96,parameters.Value());
                if(!developed.HasValue())return Out::Failure(developed.Diagnostics());
                made.mesh=developed.Value();made.bands.maximumDeviationMm+=adjustment;
            }
        }
    }
    made.firstPanelIndex = panels.size();
    made.bandPanels.resize(made.mesh.BandCount());
    const auto angles = fabrication::MeasureCreaseAngles(made.mesh);
    if(source.materialRegionsUv.empty()) {
        for (auto& panel : PanelsFromBandMesh(source.name, made.mesh, angles)) {
            made.bandPanels[panels.size()-made.firstPanelIndex].push_back(panels.size());
            panels.push_back(std::move(panel));
        }
    } else {
        made.bands.maximumDeviationMm+=source.boundarySamplingDeviationMm;
        made.bands.reachedRequestedTolerance=made.bands.maximumDeviationMm<=options.maximumDeviationMm+1e-9;
        for(int band=0;band<made.mesh.BandCount();++band)for(const auto& material:source.materialRegionsUv){
            const double low=made.bands.railParameters[band],high=made.bands.railParameters[band+1];
            const auto clipped=fabrication::ClipBandMaterial(material.loops,options.splitAxis,low,high);
            if(!clipped.HasValue())return Out::Failure(clipped.Diagnostics());
            std::vector<std::vector<geometry::Vector3>> flat(2);
            for(int row=0;row<2;++row)for(auto point:made.mesh.developedBands[band][row])flat[row].push_back({point.u,point.v,0});
            for(auto piece:clipped.Value()){
                fabrication::BandMesh localMesh;localMesh.rows=2;localMesh.columns=made.mesh.columns;localMesh.world={made.mesh.world[band],made.mesh.world[band+1]};
                std::vector<std::vector<geometry::Vector3>> uvRails(2);
                for(int row=0;row<2;++row)for(double s:made.mesh.longitudinalParameters)
                    uvRails[row].push_back(options.splitAxis==fabrication::BandSplitAxis::U
                        ?geometry::Vector3{row?high:low,s,0}:geometry::Vector3{s,row?high:low,0});
                for(auto& loop:piece.loops)for(auto& uv:loop){
                    const auto mapped=fabrication::MapPointToBandState(localMesh,uvRails,surface.Evaluate(uv.u,uv.v));
                    if(!mapped.HasValue())return Out::Failure(mapped.Diagnostics());
                    made.bands.maximumDeviationMm=std::max(made.bands.maximumDeviationMm,
                        mapped.Value().distanceMm+source.boundarySamplingDeviationMm);
                    made.boundarySquared+=mapped.Value().distanceMm*mapped.Value().distanceMm;++made.boundarySamples;
                    uv={mapped.Value().point.x,mapped.Value().point.y};
                }
                for(auto& loop:piece.loops)fabrication::CompactMaterialLoop(loop);
                PatternPanel panel;panel.panelId=source.name+" 部材"+std::to_string(panels.size()-made.firstPanelIndex+1);
                for(std::size_t i=0;i<piece.loops.size();++i){
                    const auto path=fabrication::MapBandMaterialLoop(piece.loops[i],options.splitAxis,low,high,made.mesh.longitudinalParameters,flat);
                    if(path.size()<3)return Out::Failure(MakeError("FAB-O001","材料境界の展開に失敗しました。",{}));
                    std::vector<geometry::Point2> loop;for(auto p:path)loop.push_back({p.x,p.y});
                    if(i==0)panel.outline=std::move(loop);else panel.openings.push_back(std::move(loop));
                }
                made.materials.push_back({panels.size(),static_cast<std::size_t>(band),options.splitAxis,low,high,made.mesh.longitudinalParameters,piece.loops});
                made.bandPanels[band].push_back(panels.size());
                panels.push_back(std::move(panel));
            }
        }
        made.bands.reachedRequestedTolerance=made.bands.maximumDeviationMm<=options.maximumDeviationMm+1e-9;
        if(panels.size()==made.firstPanelIndex)return Out::Failure(MakeError("FAB-O001","選んだ範囲に材料がありません。",{}));
    }
    return Out::Success(std::move(made));
}

//! 開口を、帯の部材か平らな部材のどちらかへ入れる。どこにも載っていなければ断る。
//! 帯へ入った開口は planar 側へ渡さない(同じ窓が2回開くのを防ぐ)。
[[nodiscard]] Result<FabricationMarkings> AssignOpeningsToBands(
    const FabricationMarkings& markings, const std::vector<BandedSource>& banded,
    const std::vector<fabrication::PlanarPanelRequest>& planar, double toleranceMm,
    std::vector<PatternPanel>& panels)
{
    using Out = Result<FabricationMarkings>;
    FabricationMarkings remaining;
    remaining.folds = markings.folds;
    remaining.reliefCuts = markings.reliefCuts;
    for (const auto& opening : markings.openings) {
        bool placed = false;
        for (const BandedSource& source : banded) {
            BandOpeningTarget target;
            target.mesh = &source.mesh;
            target.railParameters = source.bands.railParameters;
            target.firstPanelIndex = source.firstPanelIndex;
            // 載っているかの許容は「近似の偏差 + 0.35mm」。接続スコープと同じ値。
            target.snapToleranceMm = source.bands.maximumDeviationMm + 0.35;
            if (ClipOpeningIntoBandPanels(target, opening, toleranceMm, panels)) {
                placed = true;
                break;
            }
        }
        if (placed) {
            continue;
        }
        if (fabrication::PanelForOpening(planar, opening, toleranceMm).has_value()) {
            remaining.openings.push_back(opening);
            continue;
        }
        return Out::Failure(MakeError("FAB-M003",
            "その線は、どの部材の面にも載っていません。",
            "開口や折り線は、部材の面(帯へ近似した面か、平らな面)の上に描いてください。"));
    }
    return Out::Success(std::move(remaining));
}

//! V1 方式: 面を帯へ近似し直す。
[[nodiscard]] Result<FabricationEvaluation> EvaluateByBands(
    const domain::CreateFabricationModelDefinition& definition,
    const std::vector<FabricationSource>& sources, const FabricationMarkings& markings,
    double toleranceMm)
{
    using Out = Result<FabricationEvaluation>;
    FabricationEvaluation made;
    made.method = FabricationMethod::BandApproximation;
    if(!markings.openings.empty()&&std::any_of(sources.begin(),sources.end(),[](const auto& source){return !source.materialRegionsUv.empty();}))
        return Out::Failure(MakeError("FAB-O001","穴付き曲面へ追加する窓は、元の面へ先に反映してください。",
            "面にする、またはトリムで外周と全ての窓を含む面を作ってから近似します。開口を無視して生成しません。"));
    std::vector<fabrication::PlanarPanelRequest> planar;
    std::vector<PanelOrigin> planarOrigins;
    std::vector<BandedSource> banded;
    for (const FabricationSource& source : sources) {
        if (source.samples.has_value()) {
            const std::size_t before = made.panels.size();
            std::size_t bandOffset=0;for(const auto& face:made.bandFaces)bandOffset+=face.mesh.BandCount();
            auto approximated = ApproximateSource(definition, source, made.panels);
            if (!approximated.HasValue()) {
                return Out::Failure(approximated.Diagnostics());
            }
            // 1つの面から帯(部材)が何枚できても、押した面はどれも同じ物体。
            // どの帯を押したかまでは分からないので、最初の帯として覚える
            // (FabricationEvaluation::PanelOrigin のコメントの通り、既知の限界)。
            for (std::size_t index = before; index < made.panels.size(); ++index) {
                made.panelOrigins.push_back(PanelOrigin{source.entityId, source.faceIndex});
            }
            made.maximumDeviationMm = std::max(made.maximumDeviationMm,
                approximated.Value().bands.maximumDeviationMm);
            made.reachedTolerance = made.reachedTolerance
                && approximated.Value().bands.reachedRequestedTolerance;
            if(approximated.Value().boundarySamples)made.rmsDeviationMm=std::max(made.rmsDeviationMm,
                std::sqrt(approximated.Value().boundarySquared/approximated.Value().boundarySamples));
            made.bandFaces.push_back(FabricationEvaluation::BandedFace{source.entityId,
                source.faceIndex, approximated.Value().bands, approximated.Value().mesh});
            for(auto material:approximated.Value().materials){material.bandIndex+=bandOffset;made.materialPanels.push_back(std::move(material));}
            for(const auto& indices:approximated.Value().bandPanels){
                made.bandPanels.push_back(indices);
                made.materialBands.push_back(!source.materialRegionsUv.empty());
            }
            banded.push_back(std::move(approximated.Value()));
            continue;
        }
        if (source.flatBoundary.has_value()) {
            fabrication::PlanarPanelRequest request;
            request.panelId = source.name;
            request.boundary = *source.flatBoundary;
            request.openings = source.flatOpenings;
            planar.push_back(std::move(request));
            planarOrigins.push_back(PanelOrigin{source.entityId, source.faceIndex});
        }
    }
    made.bandPanelCount=made.panels.size();
    // 開口は、帯の型紙へ切り出す(またぐ窓は、またぐ全ての帯へ)。平らな部材の分は残す。
    const auto remaining = AssignOpeningsToBands(markings, banded, planar, toleranceMm,
        made.panels);
    if (!remaining.HasValue()) {
        return Out::Failure(remaining.Diagnostics());
    }
    if (!planar.empty()) {
        const auto panels = BuildPlanarWithMarkings(std::move(planar), remaining.Value(),
            toleranceMm, definition.maximumReliefDepthRatio,
            definition.minimumReliefLigamentMm);
        if (!panels.HasValue()) {
            return Out::Failure(panels.Diagnostics());
        }
        for (std::size_t index = 0; index < panels.Value().size(); ++index) {
            made.panels.push_back(panels.Value()[index]);
            made.panelOrigins.push_back(index < planarOrigins.size()
                    ? planarOrigins[index]
                    : PanelOrigin{});
        }
    }
    // 帯メッシュは1面ぶんだけ覚える。複数の面を1つの近似モデルにするときは、
    // 面ごとに近似モデルを作る(曲げ状態は面ごとに別のものなので)。
    if (!banded.empty()) {
        made.bands = std::move(banded.front().bands);
        made.bandMesh = std::move(banded.front().mesh);
    }
    const auto flatCount = made.panels.size() - made.bandPanelCount;
    if (made.bandPanelCount == 0) {
        made.summaryJa = "平面パネル " + std::to_string(flatCount) + " 枚の部材を作りました。";
    } else if (flatCount != 0) {
        made.summaryJa = "帯 " + std::to_string(made.bandPanelCount) + " 枚と平面パネル "
            + std::to_string(flatCount) + " 枚、計 " + std::to_string(made.panels.size())
            + " 枚の部材を作りました。";
    } else {
        made.summaryJa = "帯へ近似して " + std::to_string(made.bandPanelCount) + " 枚の部材にしました。";
    }
    made.summaryJa += "ずれは最大 " + Rounded(made.maximumDeviationMm) + " mm"
        + (made.reachedTolerance ? "(許容内)" : "(許容を超えています)") + "。";
    if (definition.adaptiveSpacing && made.bandPanelCount != 0) {
        made.summaryJa += " 帯の間隔を自動調整。";
    }
    // 枚数で割ったときは細すぎる帯も作る。黙らずに言う(作れない細さは人が決める)。
    double narrowest = std::numeric_limits<double>::infinity();
    bool narrower = false;
    for (const auto& face : made.bandFaces) {
        narrower = narrower || face.bands.narrowerThanMinimum;
        narrowest = std::min(narrowest, face.bands.narrowestWidthMm);
    }
    if (narrower) {
        made.summaryJa += "いちばん細い帯は " + Rounded(narrowest) + " mm で、最小幅 "
            + Rounded(definition.minimumPartWidthMm) + " mm より細い。";
        if (definition.adaptiveSpacing && definition.equalPartCount > 0) {
            made.summaryJa += " 指定枚数を優先しています。幅を優先する場合は枚数を0にしてください。";
        }
    }
    return Out::Success(std::move(made));
}

} // namespace

std::string_view FabricationMethodNameJa(FabricationMethod method) noexcept
{
    switch (method) {
    case FabricationMethod::GptApproximation: return "GPT版（柱面近似）";
    case FabricationMethod::JoinedSheet: return "共有辺で折る1枚板";
    case FabricationMethod::ClassifyFaces:     return "面を分類して展開(V2方式)";
    case FabricationMethod::BandApproximation: return "帯へ近似し直す(V1方式)";
    }
    return "不明";
}

FabricationMethod FabricationMethodOf(
    const domain::CreateFabricationModelDefinition& definition) noexcept
{
    if (definition.method == 2) { return FabricationMethod::GptApproximation; }
    if (definition.method == 3) return FabricationMethod::JoinedSheet;
    return definition.method == 1 ? FabricationMethod::BandApproximation
                                  : FabricationMethod::ClassifyFaces;
}

std::optional<std::size_t> PanelIndexForPick(const FabricationEvaluation& evaluation,
    base::EntityId entityId, std::optional<std::size_t> pickedFaceIndex) noexcept
{
    for (std::size_t index = 0; index < evaluation.panelOrigins.size(); ++index) {
        const PanelOrigin& origin = evaluation.panelOrigins[index];
        if (!(origin.entityId == entityId)) {
            continue;
        }
        if (evaluation.sheet && (!origin.faceIndex || !pickedFaceIndex || origin.faceIndex==pickedFaceIndex))
            return 0;
        if (origin.faceIndex.has_value()) {
            // 立体を面ごとに分けた部材。押した面の番号が合って初めて、その部材。
            if (pickedFaceIndex.has_value() && *origin.faceIndex == *pickedFaceIndex) {
                return index;
            }
            continue;
        }
        // 面で分けていない部材(平らな1枚、または曲がった面をまるごと)。物体だけで決まる。
        return index;
    }
    return std::nullopt;
}

fabrication::BandSplitDirection SplitDirectionOf(
    const domain::CreateFabricationModelDefinition& definition) noexcept
{
    switch (definition.splitAxis) {
    case 0: return fabrication::BandSplitDirection::U;
    case 1: return fabrication::BandSplitDirection::V;
    case 3: return fabrication::BandSplitDirection::Vertical;
    case 4: return fabrication::BandSplitDirection::Horizontal;
    default: return fabrication::BandSplitDirection::Auto;
    }
}

fabrication::BandApproximationOptions BandOptionsOf(
    const domain::CreateFabricationModelDefinition& definition)
{
    fabrication::BandApproximationOptions options;
    // 2(自動)・3(縦)・4(横)のときの実際の軸は、面ごとに EvaluateFabrication が決める。ここでは V にしておく。
    options.splitAxis = definition.splitAxis == 0 ? fabrication::BandSplitAxis::U
                                                  : fabrication::BandSplitAxis::V;
    options.automaticBoundaries = definition.automaticBoundaries;
    options.maximumDeviationMm = definition.targetMaxDeviation.value;
    options.maximumPartCount = definition.maximumPartCount;
    options.minimumPartWidthMm = definition.minimumPartWidthMm;
    options.manualBoundaries = definition.manualBoundaries;
    options.adaptiveSpacing = definition.adaptiveSpacing;
    options.splitAtCorners = definition.splitAtCorners;
    options.equalPartCount = definition.equalPartCount;
    return options;
}

Result<FabricationEvaluation> EvaluateFabrication(
    const domain::CreateFabricationModelDefinition& definition,
    const std::vector<FabricationSource>& sources, const FabricationMarkings& markings,
    double toleranceMm)
{
    using Out = Result<FabricationEvaluation>;
    if (definition.method == 2) {
        return Out::Failure(MakeError("GPT-F006", "GPT版は元の面から再計算してください。", "既存方式へ置き換えず、GPT版の欄を使用してください。"));
    }
    if (definition.adaptiveSpacing && definition.method != 1) {
        return Out::Failure(MakeError("FAB-B001", "自動間隔は帯近似で使ってください。", "面の分類方式は分割間隔を持ちません。"));
    }
    if (sources.empty()) {
        return Out::Failure(MakeError("FAB-M001", "近似する元がありません。",
            "平らな1枚を持つ部品か、形状ガイドを選んでください。"));
    }
    if (!(definition.targetMaxDeviation.value > 0.0)) {
        return Out::Failure(MakeError("FAB-M002", "許すずれが正の数ではありません。",
            "どこまでのずれなら許すかを決めてください。"));
    }
    // 面の範囲(V1 の板材の「範囲」)。曲がった面の標本を範囲の中だけにしてから近似する。
    // 平らな部品(輪郭)には範囲は無い。
    if (definition.method == 3) {
        if (!markings.openings.empty() || !markings.folds.empty() || !markings.reliefCuts.empty()
            || !definition.connectionWires.empty() || definition.rangeUMin!=0. || definition.rangeUMax!=1.
            || definition.rangeVMin!=0. || definition.rangeVMax!=1.)
            return Out::Failure(MakeError("FAB-M001","1枚板は面全体と面の開口を使います。追加の線や部分範囲を外してください。",{}));
        FabricationEvaluation joined;
        std::string reason;
        if (!JoinPlanarFaces(sources,definition.targetMaxDeviation.value,joined,reason))
            return Out::Failure(MakeError("FAB-M001",reason,{}));
        return Out::Success(std::move(joined));
    }
    std::vector<FabricationSource> cropped = sources;
    for (const auto& source : sources) {
        if (!source.samplingDiagnostics.empty()) { return Out::Failure(source.samplingDiagnostics); }
    }
    for (FabricationSource& source : cropped) {
        if (!source.samples.has_value()) {
            continue;
        }
        auto part = fabrication::CropSamples(*source.samples, definition.rangeUMin,
            definition.rangeUMax, definition.rangeVMin, definition.rangeVMax);
        if (!part.HasValue()) {
            return Out::Failure(part.Diagnostics());
        }
        source.samples = std::move(part.Value());
        if (source.evaluate) {
            const auto evaluate = source.evaluate;
            const double u0=definition.rangeUMin, du=definition.rangeUMax-u0;
            const double v0=definition.rangeVMin, dv=definition.rangeVMax-v0;
            source.evaluate = [evaluate,u0,du,v0,dv](double u,double v) {
                return evaluate(u0+du*u,v0+dv*v);
            };
        }
        if(!source.materialRegionsUv.empty()) {
            std::vector<fabrication::BandMaterialRegion> regions;
            for(auto region:source.materialRegionsUv){
                for(auto& loop:region.loops)for(auto& p:loop){p.u=(p.u-definition.rangeUMin)/(definition.rangeUMax-definition.rangeUMin);p.v=(p.v-definition.rangeVMin)/(definition.rangeVMax-definition.rangeVMin);}
                const auto u=fabrication::ClipBandMaterial(region.loops,fabrication::BandSplitAxis::U,0,1);if(!u.HasValue())return Out::Failure(u.Diagnostics());
                for(const auto& regionU:u.Value()){
                    const auto v=fabrication::ClipBandMaterial(regionU.loops,fabrication::BandSplitAxis::V,0,1);if(!v.HasValue())return Out::Failure(v.Diagnostics());
                    regions.insert(regions.end(),v.Value().begin(),v.Value().end());
                }
            }
            if(regions.empty())return Out::Failure(MakeError("FAB-O001","選んだ範囲に材料がありません。",{}));
            source.materialRegionsUv=std::move(regions);
        }
    }
    if(FabricationMethodOf(definition)==FabricationMethod::BandApproximation){
        // Only after clipping has validated the material, use the original
        // untrimmed strip path for a complete domain with no holes or notches.
        // Classification keeps its boundary so a later freeze has its rails.
        for(auto& source:cropped)if(IsCompleteMaterialRectangle(source.materialRegionsUv)){
            source.materialRegionsUv.clear();source.boundarySamplingDeviationMm=0;
        }
        return EvaluateByBands(definition,cropped,markings,toleranceMm);
    }
    return EvaluateByClassification(definition,cropped,markings,toleranceMm);
}

std::vector<PatternPanel> PanelsFromBandMesh(const std::string& baseName,
    const BandMesh& mesh, const std::vector<double>& creaseAnglesRad)
{
    std::vector<PatternPanel> panels;
    for (int band = 0; band < mesh.BandCount(); ++band) {
        const auto& bottom = mesh.developedBands.size()==static_cast<std::size_t>(mesh.BandCount())
            ? mesh.developedBands[band][0] : mesh.developed[static_cast<std::size_t>(band)];
        const auto& top = mesh.developedBands.size()==static_cast<std::size_t>(mesh.BandCount())
            ? mesh.developedBands[band][1] : mesh.developed[static_cast<std::size_t>(band)+1];
        PatternPanel panel;
        panel.panelId = baseName + " 部材" + std::to_string(band + 1);
        // 外周: 下レールを順に、上レールを逆に。閉じた輪になる。
        panel.outline.insert(panel.outline.end(), bottom.begin(), bottom.end());
        panel.outline.insert(panel.outline.end(), top.rbegin(), top.rend());
        // 隣の帯との境目は折り線。上レールがそれに当たる(最後の帯には無い)。
        if (band + 1 < mesh.BandCount()) {
            PatternPanel::Fold fold;
            fold.foldId = panel.panelId + " 折り線";
            fold.path = top;
            const std::size_t rail = static_cast<std::size_t>(band);
            const int sense = rail < mesh.creaseDirections.size()
                ? mesh.creaseDirections[rail]
                : 0;
            fold.sense = sense < 0 ? fabrication::FoldSense::Valley
                                   : fabrication::FoldSense::Mountain;
            fold.angleRad = rail < creaseAnglesRad.size() ? creaseAnglesRad[rail] : 0.0;
            panel.folds.push_back(std::move(fold));
        }
        panels.push_back(std::move(panel));
    }
    return panels;
}

ResolvedFoldState ResolveFoldState(
    const domain::CreateFabricationModelDefinition& definition, const BandMesh& mesh)
{
    ResolvedFoldState state;
    state.masterProgress = std::clamp(definition.masterPercent, 0.0, 100.0) / 100.0;
    // 個別値が空、または数が合わなければ master で埋める。
    // 帯数は再近似で変わりうるので、古い個別値を理由に開けなくしない。
    const std::size_t creases = static_cast<std::size_t>(mesh.CreaseCount());
    const std::size_t bandCount = static_cast<std::size_t>(mesh.BandCount());
    state.creaseProgress.assign(creases, state.masterProgress);
    if (definition.creaseProgress.size() == creases) {
        for (std::size_t index = 0; index < creases; ++index) {
            state.creaseProgress[index] =
                std::clamp(definition.creaseProgress[index], 0.0, 1.0);
        }
    }
    state.bandProgress.assign(bandCount, state.masterProgress);
    if (definition.bandProgress.size() == bandCount) {
        for (std::size_t index = 0; index < bandCount; ++index) {
            state.bandProgress[index] = std::clamp(definition.bandProgress[index], 0.0, 1.0);
        }
    }
    // 部材ごとに固定した半径を、いま測った形へ重ねる。
    // ここで倍率まで出しておくと、形を作るところが半径を知らなくてよい。
    const auto angles = fabrication::MeasureCreaseAngles(mesh);
    state.bends = fabrication::ApplyStoredBendRadii(
        fabrication::MeasureBandBendRadii(mesh, angles), definition.bendRadiusMm,
        definition.bendRadiusLock);
    state.creaseFactors = fabrication::BendRadiusCreaseFactors(mesh, angles, state.bends);
    // 展開の基準にする辺。帯の数は近似をやり直すと変わるので、
    // 範囲の外なら黙って先頭へ戻す。基準が消えたことを理由に開けなくしない。
    state.unfoldBaseRail = (definition.unfoldBaseRail > 0
                               && definition.unfoldBaseRail < mesh.rows)
        ? definition.unfoldBaseRail
        : 0;
    return state;
}

std::vector<std::vector<geometry::Vector3>> FoldedRailsOf(
    const domain::CreateFabricationModelDefinition& definition,
    const FabricationEvaluation& evaluation, double liftMm)
{
    if (evaluation.sheet) {
        std::vector<std::vector<geometry::Vector3>> loops;
        for (const auto& path : SheetPaths(evaluation,definition.masterPercent/100.))
            loops.push_back(geometry::SampleChain(path,.002));
        return loops;
    }
    if (!evaluation.gptPanels.empty()) {
        std::vector<std::vector<geometry::Vector3>> loops;
        for (std::size_t index = 0; index < evaluation.gptPanels.size(); ++index) {
            const auto& panel = evaluation.gptPanels[index];
            const double progress = definition.bandProgress.size() == evaluation.gptPanels.size()
                ? definition.bandProgress[index] : definition.masterPercent / 100.0;
            loops.push_back(fabrication::GptPanelLoop(panel, panel.pattern.outline, progress));
            for (const auto& hole : panel.pattern.openings) {
                loops.push_back(fabrication::GptPanelLoop(panel, hole, progress));
            }
        }
        return loops;
    }
    if (!evaluation.bandMesh.has_value()) {
        return {};
    }
    auto firstDefinition=definition;
    const std::size_t totalBands=evaluation.bandPanels.size();
    const bool globalProgress=totalBands>0&&definition.bandProgress.size()==totalBands;
    if(globalProgress)firstDefinition.bandProgress.assign(definition.bandProgress.begin(),
        definition.bandProgress.begin()+evaluation.bandMesh->BandCount());
    const ResolvedFoldState state = ResolveFoldState(firstDefinition, *evaluation.bandMesh);
    // 折り線の個別値は master との比で持ち、帯の進行度でさらに補間される。
    // V1 と同じ扱い: creaseProgress は「1 = 完成形の折り角」で、帯の t が掛かる。
    std::vector<double> creaseRelative(state.creaseProgress.size(), 1.0);
    for (std::size_t index = 0; index < state.creaseProgress.size(); ++index) {
        creaseRelative[index] = state.masterProgress > 1.0e-9
            ? std::min(1.0, state.creaseProgress[index] / state.masterProgress)
            : 1.0;
    }
    // 固定した半径は、測った角への倍率として折り線ごとに掛かる。
    for (std::size_t index = 0; index < creaseRelative.size(); ++index) {
        if (index < state.creaseFactors.size()) {
            creaseRelative[index] *= state.creaseFactors[index];
        }
    }
    const auto rails = fabrication::BuildBandFoldRails(*evaluation.bandMesh,
        creaseRelative, state.bandProgress, liftMm);
    std::vector<std::vector<geometry::Vector3>> lines =
        rails.HasValue() ? rails.Value() : std::vector<std::vector<geometry::Vector3>>{};
    // 2 枚目以降の面: 折りの個別値は持たないので、全体の曲げ具合だけで出す。
    std::size_t bandOffset=evaluation.bandMesh->BandCount();
    for (std::size_t face = 1; face < evaluation.bandFaces.size(); ++face) {
        const auto& mesh = evaluation.bandFaces[face].mesh;
        const std::vector<double> relative(static_cast<std::size_t>(mesh.CreaseCount()), 1.0);
        std::vector<double> progress(static_cast<std::size_t>(mesh.BandCount()),state.masterProgress);
        if(globalProgress)std::copy_n(definition.bandProgress.begin()+bandOffset,progress.size(),progress.begin());
        bandOffset+=progress.size();
        const auto more = fabrication::BuildBandFoldRails(mesh, relative, progress, liftMm);
        if (more.HasValue()) {
            lines.insert(lines.end(), more.Value().begin(), more.Value().end());
        }
    }
    return lines;
}

std::vector<AdaptedWire> AdaptConnectionWires(const BandMesh& mesh,
    const std::vector<std::vector<geometry::Vector3>>& state,
    const std::vector<std::pair<std::string, std::vector<geometry::CurveSegment>>>& wires,
    double snapToleranceMm, int samplesPerCurve)
{
    std::vector<AdaptedWire> adapted;
    const int samples = std::max(2, samplesPerCurve);
    for (const auto& [name, curves] : wires) {
        if (curves.empty()) {
            continue;
        }
        AdaptedWire wire;
        wire.name = name + "_接続";
        // 線を折れ線として標本化する。曲線1本ごとに samples 個。
        for (std::size_t index = 0; index < curves.size(); ++index) {
            const int last = index + 1 == curves.size() ? samples : samples - 1;
            for (int sample = 0; sample <= last; ++sample) {
                const geometry::Vector3 original =
                    curves[index].Evaluate(static_cast<double>(sample) / samples);
                const auto mapped = fabrication::MapPointToBandState(mesh, state, original);
                // 載っている点だけを寄せる。離れている点は元のまま残す。
                if (mapped.HasValue() && mapped.Value().distanceMm <= snapToleranceMm) {
                    wire.points.push_back(mapped.Value().point);
                    ++wire.snappedPoints;
                } else {
                    wire.points.push_back(original);
                }
            }
        }
        wire.closed = wire.points.size() >= 3
            && (wire.points.front() - wire.points.back()).Length() <= 1.0e-6;
        adapted.push_back(std::move(wire));
    }
    return adapted;
}

std::string FoldStateSummaryJa(const domain::CreateFabricationModelDefinition& definition)
{
    std::string text = "組立 " + Rounded(definition.masterPercent) + "%";
    if (!definition.bandProgress.empty()) {
        text += "(帯ごとに個別指定)";
    } else if (!definition.creaseProgress.empty()) {
        text += "(折り線ごとに個別指定)";
    }
    return text;
}

} // namespace kachakacha::v2::app
