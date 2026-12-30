//! 固定のコマンド(V2MainWindow の一部)。
//!
//! 「固定」は、**作り方への依存を切って、いまの形そのものにする** ことである。
//!
//! なぜ要るか。作り方をたどれるのは良いことだが、
//! 元の線を直すと下流が全部作り直される。もう直さないと決めたものは、
//! 固定しておくと、うっかり元を触っても形が動かない。
//!
//! 固定しても **元は消さない。** 隠すだけである。
//! 消すと、どうやって作ったのかを二度とたどれなくなる。

#include "V2MainWindow.h"
#include "V2GenerationThickness.h"
#include "V2GeneratedCurves.h"
#include "V2FabricationMaterial.h"
#include "V2Calculation.h"
#include "V2OutputTool.h"
#include <QComboBox>

#include "kachakacha/app/SceneBuilder.h"
#include "kachakacha/fabrication/PlanarPanel.h"
#include "kachakacha/app/Selection.h"
#include "kachakacha/document/Commands.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctGuideSurface.h"

#include <QString>

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace {

using kachakacha::v2::base::EntityId;

struct BandRailWires {
    EntityId bottom, top;
    bool missingIntervals = false;
};

BandRailWires AddBandRailWires(V2MainWindow& window,
    const std::vector<kachakacha::v2::geometry::CurveSegment>& bottom,
    const std::vector<kachakacha::v2::geometry::CurveSegment>& top,
    std::size_t bottomPoints, std::size_t topPoints, const std::string& label,
    bool compactRails)
{
    if (!compactRails && (bottom.size()+1 != bottomPoints
        || top.size()+1 != topPoints || bottom.size()!=top.size())) {
        return {{}, {}, true};
    }
    // The paired stations define the interior of the ruled face. Merging
    // collinear runs independently changes their correspondence, even when
    // both wires still have exactly the same boundary geometry.
    return {window.AddPlainWire(bottom, (label + " 下").c_str(), compactRails),
        window.AddPlainWire(top, (label + " 上").c_str(), compactRails)};
}

// A flat view can hide a fold. Keep stations that are required at full
// assembly as well as the current pose, including the edges of windows.
std::vector<V2RailPoints> AssembledMaterialRails(
    const kachakacha::v2::domain::CreateFabricationModelDefinition& definition,
    const kachakacha::v2::app::FabricationEvaluation& evaluated)
{
    if (evaluated.materialPanels.empty()) return {};
    auto target = definition;
    target.masterPercent = 100;
    target.creaseProgress.clear();
    target.bandProgress.clear();
    return kachakacha::v2::app::FoldedRailsOf(target, evaluated, 0.0);
}

V2RailPoints CorrespondingBoundary(const V2RailPoints& loop,
    const std::vector<V2RailPoints>& assembled, std::size_t index, double tolerance)
{
    if (index >= assembled.size() || loop.size() != assembled[index].size()) return {};
    const auto& reference = assembled[index];
    V2RailPoints current, target;
    for (std::size_t i=0; i<loop.size(); ++i) {
        if (!current.empty() && Distance(current.back(),loop[i])<=tolerance*1.001
            && Distance(target.back(),reference[i])<=tolerance*1.001) continue;
        current.push_back(loop[i]);
        target.push_back(reference[i]);
    }
    if (current.size()<3) return {};
    if (Distance(current.front(),current.back())<=tolerance*1.001
        && Distance(target.front(),target.back())<=tolerance*1.001) {
        current.pop_back();
        target.pop_back();
    }
    current.push_back(current.front());
    target.push_back(target.front());
    return V2PairedRailPoints(current,target).first;
}

bool AddBandEnds(V2MainWindow& window, const V2RailPoints& lower, const V2RailPoints& upper,
    const std::string& label, int& wires)
{
    for (const auto ends : {std::pair{lower.front(), upper.front()}, std::pair{lower.back(), upper.back()}}) {
        const auto edge = kachakacha::v2::geometry::CurveSegment::MakeLine(ends.first, ends.second);
        if (!edge.HasValue()) continue;
        if (window.AddPlainWire({edge.Value()}, (label+" 短辺").c_str()).IsNil()) return false;
        ++wires;
    }
    return true;
}

// Carry the source face's oriented side through the rigid folding of each band.
// The geometric rail normal alone is insufficient: split axes can reverse it.
kachakacha::v2::geometry::Vector3 FrozenBandNormal(
    const kachakacha::v2::app::FabricationEvaluation& evaluated, std::size_t panel,
    const std::vector<kachakacha::v2::geometry::Vector3>& a,
    const std::vector<kachakacha::v2::geometry::Vector3>& b,
    const std::map<std::string, kachakacha::v2::modeling::KernelShapeHandle>& shapes)
{
    using namespace kachakacha::v2;
    for (const auto& face : evaluated.bandFaces) {
        const auto count = static_cast<std::size_t>(face.mesh.BandCount());
        if (panel >= count) { panel -= count; continue; }
        const auto found = shapes.find(face.entityId.ToString());
        if (found == shapes.end() || a.size() < 2 || b.size() != a.size()) return {};
        const auto& sourceA = face.mesh.world[panel];
        const auto& sourceB = face.mesh.world[panel + 1];
        const std::size_t i = (a.size() - 1) / 2;
        const auto sourceFace = face.faceIndex ? kernel::OutputFace(found->second, *face.faceIndex)
            : base::Result<modeling::KernelShapeHandle>::Success(found->second);
        if (!sourceFace.HasValue()) return {};
        const auto frame = kernel::OutputSurfaceFrame(sourceFace.Value(),
            (sourceA[i] + sourceB[i] + sourceA[i+1] + sourceB[i+1]) * .25);
        if (face.faceIndex) kernel::ReleaseShape(sourceFace.Value());
        if (!frame.HasValue()) return {};
        const auto sourceNormal = geometry::Cross(sourceB[i] - sourceA[i], sourceA[i+1] - sourceA[i]);
        const double sign = geometry::Dot(sourceNormal, frame.Value().normal) < 0 ? -1 : 1;
        return geometry::Cross(b[i] - a[i], a[i+1] - a[i]) * sign;
    }
    return {};
}

//! 固定する近似モデル 1 つぶんの写し。文書へ足すと entities / features の並びが作り直され、
//! ポインタは指す先を失う(実際にそれで固定の途中で落ちた)。使うものは先に写しておく。
struct FreezeJob {
    EntityId modelId;
    std::string modelName;
    kachakacha::v2::domain::CreateFabricationModelDefinition definition;
    kachakacha::v2::app::FabricationEvaluation evaluated;
};

//! 固定する近似モデル。選んでいるものを全部(選んだ順)。選んでいなければ文書の最後の 1 つ。
//! 1 つ目だけを固定していたので、2 つ選んでも 1 つしか固まらなかった。
[[nodiscard]] std::vector<FreezeJob> FreezeJobsFor(
    const kachakacha::v2::app::SelectionSet& selection,
    const kachakacha::v2::document::Document& document,
    const std::map<std::string, kachakacha::v2::app::FabricationEvaluation>& models)
{
    std::vector<EntityId> ids;
    for (const auto& id : selection.entityIds) {
        if (models.count(id.ToString()) != 0 && std::find(ids.begin(), ids.end(), id) == ids.end()) {
            ids.push_back(id);
        }
    }
    if (ids.empty()) {
        for (const auto& entity : document.Snapshot().entities) {
            if (entity.kind == kachakacha::v2::domain::EntityKind::FabricationModel
                && models.count(entity.id.ToString()) != 0) {
                ids.assign(1, entity.id);
            }
        }
    }
    std::vector<FreezeJob> jobs;
    for (const auto& id : ids) {
        const auto* entity = document.FindEntity(id);
        const auto* feature = entity == nullptr ? nullptr : document.FindFeature(entity->createdBy);
        const auto* definition = feature == nullptr
            ? nullptr
            : std::get_if<kachakacha::v2::domain::CreateFabricationModelDefinition>(
                  &feature->definition);
        const auto found = models.find(id.ToString());
        if (definition != nullptr && found != models.end()) {
            jobs.push_back(FreezeJob{id, entity->displayName, *definition, found->second});
        }
    }
    return jobs;
}

//! 近似モデルごとに固定する。全部を 1 回の元に戻すにまとめ、1 つでも作れなければ全部戻す。
//! 作ったもの(線・面・部品)には、どの近似モデルから作ったかを付ける(F-15。一覧で近似モデルの
//! 下の「生成物」に並ぶ)。由来は依存ではないので、近似モデルを消しても固定したものは残る。
template <class Freeze>
[[nodiscard]] bool FreezeEachModel(kachakacha::v2::document::Document& document,
    const std::string& label, const std::vector<FreezeJob>& jobs,
    kachakacha::v2::fabrication::FreezeOutput output, Freeze&& freeze)
{
    using kachakacha::v2::domain::EntityKind;
    using kachakacha::v2::domain::Visibility;
    kachakacha::v2::document::Document::Transaction transaction(document, label);
    for (const FreezeJob& job : jobs) {
        std::set<std::string> before;
        for (const auto& entity : document.Snapshot().entities) {
            before.insert(entity.id.ToString());
        }
        if (!freeze(job)) {
            return false;   // まとめごと無かったことにする
        }
        std::vector<EntityId> made;
        std::vector<EntityId> helpers;
        bool hasPart = false;
        for (const auto& entity : document.Snapshot().entities) {
            if (before.count(entity.id.ToString()) == 0
                && entity.kind != kachakacha::v2::domain::EntityKind::FabricationModel
                && entity.kind != kachakacha::v2::domain::EntityKind::WorkPlane) {
                made.push_back(entity.id);
                hasPart |= entity.kind == EntityKind::Part;
                if (output == kachakacha::v2::fabrication::FreezeOutput::PartsOnly
                    && entity.visibility == Visibility::Visible
                    && (entity.kind == EntityKind::Wire || entity.kind == EntityKind::GuideSurface)) {
                    helpers.push_back(entity.id);
                }
            }
        }
        if (!made.empty()
            && !document.Run(kachakacha::v2::document::SetGeneratedFromCommand(made, job.modelId))
                    .committed) {
            return false;
        }
        // 境界と面は部品の再構築に必要。今回の生成分だけを同じ取り消し単位で隠す。
        if (hasPart && !helpers.empty()
            && !document.Run(kachakacha::v2::document::SetVisibilityCommand(helpers,
                    Visibility::Hidden)).committed) return false;
    }
    return transaction.Commit();
}

//! 数えた結果。近似モデルが 2 つ以上なら、その数も言う。
[[nodiscard]] QString ModelCountNote(std::size_t models)
{
    return models > 1 ? QStringLiteral("(近似モデル %1 個)").arg(static_cast<int>(models))
                      : QString();
}

} // namespace

bool V2MainWindow::IsFreezeCommand(std::string_view id)
{
    return id == "derived.freeze" || id == "fabrication.freeze_state"
        || id == "fabrication.freeze_flat" || id == "fabrication.freeze_target"
        || id == "fabrication.freeze_wires";
}

void V2MainWindow::RunFreezeCommand(std::string_view id)
{
    v2ui::GenerationThickness::ResetReport(this);
    auto* placement=fabricationDock_->findChild<QComboBox*>(QStringLiteral("generationPlacement"));
    if(id!="derived.freeze" && placement!=nullptr && placement->currentIndex()==1){V2OutputTool::Generate(*this,id);return;}
    FocusFabricationStageFor(id);   // 生成は製作の棚の 2 段目
    if (id != "derived.freeze" && fabricationDock_->GenerationDestination()==1) { ExportFabricationGeneration(id); return; }
    if (id != "derived.freeze" && !ValidateGenerationParts()) { return; }
    if (id == "derived.freeze") {
        FreezeSelectedDerived();
        return;
    }
    if (id == "fabrication.freeze_state") {
        FreezeFabricationState();
        return;
    }
    if (id == "fabrication.freeze_flat") {
        FreezeFlatOutline();
        return;
    }
    if (id == "fabrication.freeze_target") {
        FreezeTargetShape();
        return;
    }
    if (id == "fabrication.freeze_wires") {
        FreezeContourWires();
    }
}

//! 「Flat Wire」。いまの曲げ具合は変えずに、0%(平らに展開した状態)の輪郭を線にする。
//! 近似モデルは残る(正本 製作: ApproxPart自体は破壊しない)。選んだ近似モデルを全部、
//! 1 回の元に戻すで消えるようにまとめる(線を 1 本ずつ入れていたので、戻すのも 1 本ずつだった)。
void V2MainWindow::FreezeFlatOutline()
{
    const auto jobs=FreezeJobsFor(viewport_->Selection(),session_->GetDocument(),fabricationModels_);
    if(jobs.empty()) { SetStatus(QStringLiteral("先に近似モデルを選んでください。")); return; }
    const auto saved=freezeOutput_; freezeOutput_=kachakacha::v2::fabrication::FreezeOutput::WiresOnly;
    int wires=0;
    const bool committed=FreezeEachModel(session_->GetDocument(),"展開状態の輪郭を生成",jobs,freezeOutput_,[&](const FreezeJob& job){
        auto flat=job.definition; flat.masterPercent=0; flat.bandProgress.clear(); flat.creaseProgress.clear();
        if(!job.evaluated.gptPanels.empty()) { return FreezeGptContours(flat,job.evaluated,wires); }
        int w=0,s=0,p=0;
        if(!FreezeWithDefinition(flat,job.modelName,job.evaluated,"展開 0%",w,s,p)) { return false; }
        wires+=w; return true;
    });
    freezeOutput_=saved; AdoptCurrentDocument();
    SetStatus(committed ? QStringLiteral("Flat Wire: 短辺を含む線を%1本生成しました。").arg(wires)
                        : QStringLiteral("生成できなかったため、元へ戻しました。"));
}

kachakacha::v2::base::EntityId V2MainWindow::AddPlainWire(
    std::vector<kachakacha::v2::geometry::CurveSegment> segments, const char* labelJa,
    bool compactSegments)
{
    using kachakacha::v2::document::AddFeatureCommand;
    using kachakacha::v2::domain::CreateWireDefinition;
    using kachakacha::v2::domain::Entity;
    using kachakacha::v2::domain::EntityKind;
    using kachakacha::v2::domain::Feature;
    using kachakacha::v2::domain::FeatureOutput;
    using kachakacha::v2::domain::FeatureType;

    if (segments.empty()) {
        return kachakacha::v2::base::EntityId{};
    }
    Feature feature;
    feature.id = ids_->NextTyped<kachakacha::v2::base::IdKind::Feature>();
    feature.type = FeatureType::CreateWire;
    feature.displayName = labelJa;
    // 入力を持たせない。持たせると、また元に付いていってしまう。
    CreateWireDefinition definition;
    definition.segments = compactSegments ? V2CompactGeneratedCurves(segments) : std::move(segments);
    for (std::size_t index = 0; index < definition.segments.size(); ++index) {
        definition.segmentIds.push_back(
            ids_->NextTyped<kachakacha::v2::base::IdKind::Segment>());
    }
    feature.definition = std::move(definition);

    Entity entity;
    entity.id = ids_->NextTyped<kachakacha::v2::base::IdKind::Entity>();
    entity.kind = EntityKind::Wire;
    entity.displayName = labelJa;
    entity.createdBy = feature.id;
    feature.outputs.push_back(FeatureOutput{"wire", entity.id, EntityKind::Wire});

    const auto added = session_->GetDocument().Run(
        AddFeatureCommand(feature, {entity}, labelJa));
    if (!added.committed) {
        ReportDiagnostics(added.diagnostics);
        return kachakacha::v2::base::EntityId{};
    }
    return entity.id;
}

void V2MainWindow::FreezeSelectedDerived()
{
    // 選んだものごとに 1 本ずつ固定する(全部を 1 本の線にまとめていた)。1 回の元に戻すで消える。
    const auto selection = viewport_->Selection();
    std::vector<std::pair<EntityId, std::vector<kachakacha::v2::geometry::CurveSegment>>> sources;
    for (const auto& id : selection.entityIds) {
        kachakacha::v2::app::SelectionSet one;
        one.entityIds.push_back(id);
        auto segments = kachakacha::v2::app::SelectedCurves(one, session_->Scene());
        if (!segments.empty()) {
            sources.emplace_back(id, std::move(segments));
        }
    }
    if (sources.empty()) {
        SetStatus(QStringLiteral(
            "現在状態を固定: 線を持っている、作られたものを1つ以上選んでください。"));
        return;
    }
    int segmentCount = 0;
    bool committed = false;
    {
        kachakacha::v2::document::Document::Transaction transaction(session_->GetDocument(),
            "現在状態を固定");
        bool ok = true;
        std::vector<EntityId> originals;
        for (const auto& [id, segments] : sources) {
            if (AddPlainWire(segments, "固定").IsNil()) {
                ok = false;
                break;
            }
            segmentCount += static_cast<int>(segments.size());
            originals.push_back(id);
        }
        // 元は消さない。隠すだけ。消すと作り方をたどれなくなる。
        ok = ok
            && session_->GetDocument()
                   .Run(kachakacha::v2::document::SetVisibilityCommand(originals,
                       kachakacha::v2::domain::Visibility::Hidden))
                   .committed;
        committed = ok && transaction.Commit();
    }
    AdoptCurrentDocument();
    if (!committed) {
        SetStatus(QStringLiteral("現在状態を固定: 作れなかったため元へ戻しました。\n") + StatusText());
        return;
    }
    SetStatus(QStringLiteral(
        "現在状態を固定: %1 個のもの(%2本の線)を、作り方に付いていかない形にしました。"
        "元は隠してあります。")
            .arg(static_cast<int>(sources.size()))
            .arg(segmentCount));
}

void V2MainWindow::FreezeFabricationState()
{
    v2ui::GenerationThickness::ResetReport(this);
    // いまの曲げ状態を、文書の普通のものにする(工程3 → 工程2 へ戻る道)。
    // 画面に出ている姿勢(FoldedRailsOf)そのものを使う。別の作り方で作り直すと、
    // 見えている形と出てくる形が食い違う ── V1 で実際に起きた(bandRails の教訓)。
    const auto jobs = FreezeJobsFor(viewport_->Selection(), session_->GetDocument(),
        fabricationModels_);
    if (jobs.empty()) {
        SetStatus(QStringLiteral(
            "現在状態を固定: 先に「製作モデルを作る」で近似モデルを作ってください。"));
        return;
    }
    int wires = 0;
    int surfaces = 0;
    int parts = 0;
    for (const auto& job:jobs) {
        if (job.evaluated.sheet && job.definition.masterPercent!=0 &&
            freezeOutput_!=kachakacha::v2::fabrication::FreezeOutput::WiresOnly) {
            SetStatus(QStringLiteral("折った1枚板はワイヤーで生成できます。面・立体の生成は展開 0% にしてください。"));
            return;
        }
    }
    std::string stateName = "型紙の形";
    const auto selection = viewport_->Selection();
    const bool committed = FreezeEachModel(session_->GetDocument(), "現在状態を固定", jobs, freezeOutput_,
        [&](const FreezeJob& job) {
            stateName = kachakacha::v2::app::FoldStateSummaryJa(job.definition);
            if (!job.evaluated.gptPanels.empty()) {
                return FreezeGptContours(job.definition, job.evaluated, wires, &surfaces);
            }
            stateName = kachakacha::v2::app::FoldStateSummaryJa(job.definition);
            int w = 0;
            int s = 0;
            int p = 0;
            if (!FreezeWithDefinition(job.definition, job.modelName, job.evaluated, stateName, w,
                    s, p)) {
                return false;
            }
            wires += w;
            surfaces += s;
            parts += p;
            return true;
        });
    if (freezeOutput_ == kachakacha::v2::fabrication::FreezeOutput::PartsOnly)
        viewport_->SetSelection(selection);
    AdoptCurrentDocument();
    if (!committed) {
        SetStatus(QStringLiteral("現在状態を固定: 作れなかったため元へ戻しました。\n") + StatusText());
        return;
    }
    const bool onlyParts = parts > 0 && freezeOutput_ == kachakacha::v2::fabrication::FreezeOutput::PartsOnly;
    SetStatus((onlyParts
            ? QStringLiteral("現在状態を固定(%1)　部品 %4 個を表示。補助線 %2 本と面 %3 枚は非表示です%5。")
            : QStringLiteral("現在状態を固定(%1): 線 %2 本、面 %3 枚、部品 %4 個にしました%5。"))
            .arg(QString::fromStdString(stateName))
            .arg(wires)
            .arg(surfaces)
            .arg(parts)
            .arg(ModelCountNote(jobs.size())) + v2ui::GenerationThickness::Report(this));
}

//! 「Target 100%」。いまの曲げ具合は変えずに、100%(目標の形)の状態を固定して、
//! 固定で作るもの(freezeOutput_)の設定どおりに線や部品にする。近似モデルは残る。
void V2MainWindow::FreezeTargetShape()
{
    v2ui::GenerationThickness::ResetReport(this);
    const auto jobs = FreezeJobsFor(viewport_->Selection(), session_->GetDocument(),
        fabricationModels_);
    if (jobs.empty()) {
        SetStatus(QStringLiteral(
            "目標形状(100%)を固定: 先に「近似」で近似モデルを作ってください。"));
        return;
    }
    int wires = 0;
    int surfaces = 0;
    int parts = 0;
    const auto selection = viewport_->Selection();
    const bool committed = FreezeEachModel(session_->GetDocument(), "目標形状(100%)を固定", jobs, freezeOutput_,
        [&](const FreezeJob& job) {
            if (!job.evaluated.gptPanels.empty()) {
                auto target = job.definition; target.masterPercent = 100; target.bandProgress.clear();
                return FreezeGptContours(target, job.evaluated, wires, &surfaces);
            }
            // 文書の作り方は触らず、写しを 100%(目標の形)にする。FreezeFlatOutline と同じ考え。
            kachakacha::v2::domain::CreateFabricationModelDefinition target = job.definition;
            target.masterPercent = 100.0;
            target.creaseProgress.clear();
            target.bandProgress.clear();
            int w = 0;
            int s = 0;
            int p = 0;
            if (!FreezeWithDefinition(target, job.modelName, job.evaluated, "目標100%", w, s, p)) {
                return false;
            }
            wires += w;
            surfaces += s;
            parts += p;
            return true;
        });
    if (freezeOutput_ == kachakacha::v2::fabrication::FreezeOutput::PartsOnly)
        viewport_->SetSelection(selection);
    AdoptCurrentDocument();
    if (!committed) {
        SetStatus(QStringLiteral(
            "目標形状(100%)を固定: 途中で作れなかったので、固定する前へ戻しました。\n") + StatusText());
        return;
    }
    const bool onlyParts = parts > 0 && freezeOutput_ == kachakacha::v2::fabrication::FreezeOutput::PartsOnly;
    SetStatus((onlyParts
        ? QStringLiteral("目標形状(100%)を固定　部品 %3 個を表示。補助線 %1 本と面 %2 枚は非表示です%4。")
        : QStringLiteral(
        "目標形状(100%)を固定: 線 %1 本、面 %2 枚、部品 %3 個にしました%4。"
        "近似モデルはそのまま残っています。"))
            .arg(wires)
            .arg(surfaces)
            .arg(parts)
            .arg(ModelCountNote(jobs.size())) + v2ui::GenerationThickness::Report(this));
}

//! 「輪郭を線にする」(F-14)。いまの曲げ状態の輪郭だけを線として作る。
//! 「現在形状を生成」(freeze_state)と見た目がそっくりで、以前は同じ
//! fabrication.freeze_state を指していた張りぼてのボタンだった。ここで
//! 独立させ、固定で作るもの(freezeOutput_)の設定に関わらず線だけを作る
//! (利用者が「部品のみ」を選んでいても、この道具だけは線を作る)。
void V2MainWindow::FreezeContourWires()
{
    using kachakacha::v2::fabrication::FreezeOutput;

    const auto jobs = FreezeJobsFor(viewport_->Selection(), session_->GetDocument(),
        fabricationModels_);
    if (jobs.empty()) {
        SetStatus(QStringLiteral(
            "輪郭を線にする: 先に「近似」で近似モデルを作ってください。"));
        return;
    }
    // 固定で作るものを線のみへ一時的に切り替える。呼び終えたら必ず元へ戻す
    // (この道具が「固定で作るもの」の選び方そのものを書き換えてはならない)。
    const FreezeOutput saved = freezeOutput_;
    freezeOutput_ = FreezeOutput::WiresOnly;
    int wires = 0;
    std::string stateName = "型紙の形";
    const bool committed = FreezeEachModel(session_->GetDocument(), "輪郭を線にする", jobs, freezeOutput_,
        [&](const FreezeJob& job) {
            stateName = kachakacha::v2::app::FoldStateSummaryJa(job.definition);
            if (!job.evaluated.gptPanels.empty()) {
                return FreezeGptContours(job.definition, job.evaluated, wires);
            }
            stateName = kachakacha::v2::app::FoldStateSummaryJa(job.definition);
            int w = 0;
            int s = 0;
            int p = 0;
            if (!FreezeWithDefinition(job.definition, job.modelName, job.evaluated, stateName, w,
                    s, p)) {
                return false;
            }
            wires += w;
            return true;
        });
    freezeOutput_ = saved;
    AdoptCurrentDocument();
    if (!committed) {
        SetStatus(QStringLiteral("輪郭を線にする: 途中で作れなかったので、作る前へ戻しました。"));
        return;
    }
    SetStatus(QStringLiteral(
        "輪郭を線にする(%1): 線 %2 本にしました%3。近似モデルはそのまま残っています。")
            .arg(QString::fromStdString(stateName))
            .arg(wires)
            .arg(ModelCountNote(jobs.size())));
}

//! freeze_state と freeze_target の共通の道。渡す定義が違うだけで、レールから
//! 線・面・部品を作るところから先は同じにする(コードを2度書かない)。
//! 1つの取り消しで戻せるよう、ひとまとまり(Transaction)にする。
bool V2MainWindow::FreezeWithDefinition(
    const kachakacha::v2::domain::CreateFabricationModelDefinition& definition,
    const std::string& modelName, const kachakacha::v2::app::FabricationEvaluation& evaluated,
    const std::string& stateName, int& wires, int& surfaces, int& parts)
{
    using kachakacha::v2::fabrication::FreezeOutput;
    wires = surfaces = parts = 0;
    kachakacha::v2::document::Document::Transaction transaction(
        session_->GetDocument(), "固定(" + stateName + ")");
    // 折り曲げ板は帯の対ではない。下の FreezePlanarPanels で外周・窓と折り線を別々に作る。
    const auto rails = evaluated.sheet ? std::vector<std::vector<kachakacha::v2::geometry::Vector3>>{}
                                      : kachakacha::v2::app::FoldedRailsOf(definition, evaluated, 0.0);
    const auto assembledRails = AssembledMaterialRails(definition, evaluated);
    const double tolerance = session_->GetDocument().Snapshot().settings.tolerance.modelLinearMm;
    auto sourceShapes = guideShapes_;
    sourceShapes.insert(partShapes_.begin(), partShapes_.end());
    const auto selected=SelectedPartNumbers();
    for (std::size_t band = 0; band + 1 < rails.size(); band += 2) {
        const bool trimmed=band/2<evaluated.materialBands.size()&&evaluated.materialBands[band/2];
        for(const auto& material:evaluated.materialPanels)if(material.bandIndex==band/2){
            if(!selected.empty()&&std::find(selected.begin(),selected.end(),material.panelIndex)==selected.end())continue;
            const auto loops=V2MaterialLoops(material,rails);
            const auto label=modelName+" 部材"+std::to_string(material.panelIndex+1)+" ("+stateName+")";
            std::vector<kachakacha::v2::geometry::CurveSegment> edges;
            const auto assembled = V2MaterialLoops(material, assembledRails);
            for (std::size_t loop=0; loop<loops.size(); ++loop) {
                const auto points = CorrespondingBoundary(loops[loop], assembled, loop, tolerance);
                if (points.empty()) {
                    SetStatus(QStringLiteral("組立状態と現在の輪郭の対応点を確認できません。"));
                    return false;
                }
                const auto curves = PolylineOf(points);
                if (curves.size()<3 || curves.size()+1!=points.size()
                    || AddPlainWire(curves,(label+(loop?" 窓":" 外周")).c_str(),false).IsNil()) return false;
                edges.insert(edges.end(),curves.begin(),curves.end());++wires;
            }
            if(freezeOutput_==FreezeOutput::WiresOnly)continue;
            const auto normal=FrozenBandNormal(evaluated,band/2,rails[band],rails[band+1],sourceShapes);
            const auto built=V2Calculation::Call(nullptr,"窓と切り欠きを保つ部材を生成しています…",V2BuildMaterialSurface,
                std::vector<std::vector<kachakacha::v2::geometry::Vector3>>{rails[band],rails[band+1]},loops,
                session_->GetDocument().Snapshot().settings.tolerance,.001,normal);
            if(!built.HasValue()){ReportDiagnostics(built.Diagnostics());return false;}
            const auto stored=V2StoreMaterialGuide(session_->GetDocument(),*ids_,built.Value().handle,label);
            if(!stored.HasValue()){kachakacha::v2::kernel::ReleaseShape(built.Value().handle);ReportDiagnostics(stored.Diagnostics());return false;}
            const auto entity=stored.Value();guideShapes_[entity.ToString()]=built.Value().handle;guideSamples_[entity.ToString()]=built.Value().samples;
            guideEdges_[entity.ToString()]=std::move(edges);++surfaces;AdoptCurrentDocument();
            if(freezeOutput_==FreezeOutput::PartsOnly||freezeOutput_==FreezeOutput::Both){
                viewport_->SetSelection(kachakacha::v2::app::SelectionSet{{entity}});const auto before=partShapes_.size();
                RunThickenSurface(definition.materialThickness.value);if(partShapes_.size()<=before)return false;++parts;
            }
        }
        if(trimmed)continue;
        const auto panelIndex=band/2<evaluated.bandPanels.size()&&!evaluated.bandPanels[band/2].empty()
            ?evaluated.bandPanels[band/2].front():band/2;
        if (!selected.empty() && std::find(selected.begin(),selected.end(),panelIndex)==selected.end()) { continue; }
        const std::string label = modelName + " 部材"
            + std::to_string(panelIndex + 1) + " (" + stateName + ")";
        const auto [bottomPoints, topPoints] = V2PairedRailPoints(rails[band], rails[band+1]);
        const auto paired = AddBandRailWires(*this, PolylineOf(bottomPoints), PolylineOf(topPoints),
            bottomPoints.size(), topPoints.size(), label, freezeOutput_ == FreezeOutput::WiresOnly);
        if (paired.missingIntervals) {
            SetStatus(QStringLiteral("生成面: 対応する断面に長さのない区間があります。分割位置や元の形状を確認してください。"));
            return false;
        }
        const auto bottom = paired.bottom, top = paired.top;
        if (bottom.IsNil() || top.IsNil()) return false;
        wires += 2;
        if (!AddBandEnds(*this, rails[band], rails[band+1], label, wires)) return false;
        if (freezeOutput_ == FreezeOutput::WiresOnly) {
            continue;
        }
        // 通常の帯は、保存後も2本のレールを参照するルールド面として残す。
        AdoptCurrentDocument();
        const auto normal = FrozenBandNormal(evaluated, band / 2, rails[band], rails[band+1], sourceShapes);
        if (normal.LengthSquared() < 1e-18) {
            SetStatus(QStringLiteral("生成面: 元の面の向きを判定できません。面の形と参照を確認してください。"));
            return false;
        }
        const std::size_t mid = (rails[band].size() - 1) / 2;
        const auto point = (rails[band][mid] + rails[band+1][mid]
            + rails[band][mid+1] + rails[band+1][mid+1]) * .25;
        const auto surfaceId = CreateGuideSurfaceFromWires({bottom, top}, label + " 近似面", point, normal);
        if (surfaceId.IsNil()) return false;
        ++surfaces;
        if (freezeOutput_ == FreezeOutput::PartsOnly || freezeOutput_ == FreezeOutput::Both) {
            // 部品: その面に板厚を付ける。
            viewport_->SetSelection(kachakacha::v2::app::SelectionSet{{surfaceId}});
            const int before = static_cast<int>(partShapes_.size());
            RunThickenSurface(definition.materialThickness.value);
            if (static_cast<int>(partShapes_.size()) > before) {
                ++parts;
            } else return false;
        }
    }
    if (!FreezePlanarPanels(definition,evaluated,wires,surfaces,parts)) return false;
    if(selected.empty())for(const auto& wire:V2FixedConnectionCurves(definition,evaluated,ConnectionScopeCurves(definition),stateName)){
        if(!AddPlainWire(wire.second,wire.first.c_str()).IsNil())++wires;
    }
    AdoptCurrentDocument();
    return transaction.Commit();
}

std::vector<kachakacha::v2::geometry::CurveSegment> V2MainWindow::PolylineOf(
    const std::vector<kachakacha::v2::geometry::Vector3>& points)
{
    // レールは点列。隣どうしを直線でつなぐ。長さ0の線は入れない(作れない)。
    std::vector<kachakacha::v2::geometry::CurveSegment> segments;
    for (std::size_t index = 1; index < points.size(); ++index) {
        const auto made = kachakacha::v2::geometry::CurveSegment::MakeLine(
            points[index - 1], points[index]);
        if (made.HasValue()) {
            segments.push_back(made.Value());
        }
    }
    return segments;
}

void V2MainWindow::CycleFreezeOutput()
{
    using kachakacha::v2::fabrication::FreezeOutput;
    freezeOutput_ = freezeOutput_ == FreezeOutput::WiresOnly ? FreezeOutput::PartsOnly
        : freezeOutput_ == FreezeOutput::PartsOnly           ? FreezeOutput::Both
        : freezeOutput_ == FreezeOutput::Both                ? FreezeOutput::WiresAndSurfaces
                                                             : FreezeOutput::WiresOnly;
    RefreshFabricationDock();
    SetStatus(QStringLiteral("固定で作るもの: %1")
            .arg(QString::fromUtf8(std::string(
                kachakacha::v2::fabrication::FreezeOutputNameJa(freezeOutput_))
                                       .c_str())));
}
