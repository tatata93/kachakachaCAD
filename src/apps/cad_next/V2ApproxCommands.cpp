#include "V2Calculation.h"
#include <QVariant>
//! 「近似」を道具から始める(引継ぎ 2026-09-17 の 3)。
//!
//! これまでの近似は「選んでから押す」しかなく、押した瞬間に文書へ入っていた。
//! 何枚になるのか、どれだけずれるのかは、作ってからしか分からなかった。
//!
//! ここでは 近似を押す → 3D で面や立体を押す(もう一度押すと外れる)→
//! 3通りを **実際に作って** 見比べる → 選んだ候補だけ下見 → Enter で確定。
//! 確定は下見に使った作り方と結果をそのまま文書へ入れる(§9 と同じ決まり)。
//! 1回の確定は 1つの AddFeatureCommand = 1つの取り消し単位。
//!
//! 製作の棚(FabricationDock)とその工程タブ、EvaluateFabrication はそのまま使う。
//! backend を画面のために複製しない。

#include "V2MainWindow.h"
#include "V2ApproxPreview.h"
#include "V2FabricationMaterial.h"
#include "V2FabricationSources.h"

#include "V2FabricationDock.h"
#include "V2FaceActions.h"
#include "V2ParameterDock.h"
#include "V2Viewport.h"

#include "kachakacha/app/ApproxInput.h"
#include "kachakacha/app/CommandParameters.h"
#include "kachakacha/app/FabricationEvaluate.h"
#include "kachakacha/app/FabricationOptions.h"
#include "kachakacha/app/Selection.h"
#include "kachakacha/app/SurfacePreview.h"
#include "kachakacha/app/ToolRoleLabels.h"
#include "kachakacha/document/Commands.h"
#include "kachakacha/document/Document.h"
#include "kachakacha/domain/Feature.h"
#include "kachakacha/io/DocumentFile.h"

#include <QString>
#include <QStringList>
#include <QLabel>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

using kachakacha::v2::base::EntityId;
using kachakacha::v2::domain::EntityKind;

namespace {

[[nodiscard]] std::vector<EntityId> Missing(const std::vector<EntityId>& left,
    const std::vector<EntityId>& right)
{
    std::vector<EntityId> out;
    for (const EntityId& id : left) {
        if (std::find(right.begin(), right.end(), id) == right.end()) {
            out.push_back(id);
        }
    }
    return out;
}

} // namespace

//! 棚の欄と数の棚から、候補に共通の作り方を組み立てる。
kachakacha::v2::domain::CreateFabricationModelDefinition V2MainWindow::ApproxBaseDefinition()
    const
{
    kachakacha::v2::domain::CreateFabricationModelDefinition definition;
    definition.parts = approxInput_.sources;
    kachakacha::v2::app::ApplyFabricationChoice(definition, fabricationChoice_);
    definition.targetMaxDeviation.value = kachakacha::v2::app::ParameterValueOf(
        parameterDock_->Values(), kachakacha::v2::app::ParameterId::MaxDeviationMm);
    definition.targetMaxDeviation.kind = kachakacha::v2::geometry::QuantityKind::Length;
    definition.materialThickness.value = ExtrudeDistanceMm();
    definition.materialThickness.kind = kachakacha::v2::geometry::QuantityKind::Length;
    return definition;
}

//! 3候補を同じbackendで比較する。同一定義はこのbatch内だけで結果を共有する。
void V2MainWindow::EvaluateApproxCandidates()
{
    approxOutcomes_.clear();
    approxEvaluations_.clear();
    approxDefinitions_.clear();
    const auto& specs = kachakacha::v2::app::ApproxCandidateSpecs();
    const bool joined=approxInput_.candidateChosenByUser && approxInput_.selectedCandidate==3;
    const std::size_t count=joined?4:specs.size();
    approxOutcomes_.resize(count);
    approxEvaluations_.resize(count);
    approxDefinitions_.resize(count);
    if (approxInput_.sources.empty()) {
        return;
    }
    const auto base = ApproxBaseDefinition();
    // Candidate definitions vary the method and split settings, not their
    // source entities/faces. Keep one immutable native region snapshot per batch.
    auto sources=FabricationSourcesFor(base.parts,base.splitSolidFaces);
    if (joined && !PrepareSheetSources(session_->GetDocument(),session_->Scene(),base.parts,sources)) {
        approxOutcomes_[3].evaluated=true;
        approxOutcomes_[3].refusalJa="各面の外周と開口を取得できません。元の面と境界線を確認してください。";
        return;
    }
    const double tolerance =
        session_->GetDocument().Snapshot().settings.tolerance.interactiveJoinMm;
    std::vector<std::string> definitionKeys;
    definitionKeys.reserve(specs.size());
    for (std::size_t index = joined?3:0; index < count; ++index) {
        auto definition = joined?base:kachakacha::v2::app::ApproxCandidateDefinition(base,
            static_cast<int>(index));
        if (joined) {
            definition.method=3;
            definition.adaptiveSpacing=false;
            definition.masterPercent=fabricationDock_->FlatSheetPreview()?0:100;
        }
        approxDefinitions_[index] = definition;
        // Compare the complete stored definition, including expressions and future
        // fields. A matching part count or similar geometry is not equivalence.
        // Sources and tolerance are immutable for this batch; nothing survives it.
        kachakacha::v2::io::DocumentFile keyFile;
        kachakacha::v2::domain::Feature keyFeature;
        keyFeature.type = kachakacha::v2::domain::FeatureType::CreateFabricationModel;
        keyFeature.definition = definition;
        keyFile.snapshot.features.push_back(std::move(keyFeature));
        const auto key = kachakacha::v2::io::WriteDocumentJson(keyFile);
        const auto same = std::find(definitionKeys.begin(), definitionKeys.end(), key);
        if (same != definitionKeys.end()) {
            const auto previous = static_cast<std::size_t>(same - definitionKeys.begin());
            approxOutcomes_[index] = approxOutcomes_[previous];
            approxEvaluations_[index] = approxEvaluations_[previous];
            definitionKeys.push_back(key);
            continue;
        }
        definitionKeys.push_back(key);
        auto& outcome = approxOutcomes_[index];
        outcome.evaluated = true;
        if (sources.empty()) {
            outcome.available = false;
            outcome.refusalJa = "元になる面が取れません";
            continue;
        }
        const auto evaluated = V2Calculation::Call(nullptr, "部材近似と展開を計算しています…", [](const auto&... values) { return kachakacha::v2::app::EvaluateFabrication(values...); }, definition, sources,
            FabricationMarkingsFor(definition), tolerance);
        if (!evaluated.HasValue()) {
            outcome.available = false;
            outcome.refusalJa = evaluated.FirstMessageJa();
            if (evaluated.FirstDiagnostic().code == kachakacha::v2::app::kGeometryJobCancelled) return;
            continue;
        }
        outcome.available = true;
        outcome.partCount = evaluated.Value().panels.size();
        outcome.maximumDeviationMm = evaluated.Value().maximumDeviationMm;
        outcome.reachedTolerance = evaluated.Value().reachedTolerance;
        approxEvaluations_[index] = evaluated.Value();
    }
    if (!approxInput_.candidateChosenByUser) {
        // 作り方(標準/少部品優先/精度優先/手動条件)が既定の候補を決める(指示書 F-02)。
        approxInput_.selectedCandidate = kachakacha::v2::app::CandidateForPolicy(
            approxInput_.policy, approxOutcomes_, base.method);
    }
}

//! 選んでいる候補だけを下見に出す。**文書へは書かない。**
void V2MainWindow::ShowApproxPreview()
{
    if (viewport_ == nullptr) {
        return;
    }
    viewport_->HideToolPreview();
    const std::size_t chosen =
        static_cast<std::size_t>(std::max(0, approxInput_.selectedCandidate));
    if (chosen >= approxEvaluations_.size() || !approxEvaluations_[chosen].has_value()) {
        return;
    }
    const auto& definition = approxDefinitions_[chosen];
    const auto& evaluation = *approxEvaluations_[chosen];
    // V1 方式(帯)なら、いまの曲げ状態での帯のレール。
    std::vector<std::vector<kachakacha::v2::geometry::Vector3>> lines =
        kachakacha::v2::app::FoldedRailsOf(definition, evaluation, 8.0);
    if (evaluation.sheet && lines.empty()) {
        approxOutcomes_[chosen].available=false;
        approxOutcomes_[chosen].refusalJa="1枚板の下見を作れません。";
        approxEvaluations_[chosen].reset();
        return;
    }
    if (lines.empty()) {
        // V2 方式(面ごと)はレールが無い。元の面の格子と輪郭を出す。
        for (const auto& source :
            FabricationSourcesFor(definition.parts, definition.splitSolidFaces)) {
            if (source.samples.has_value()) {
                auto grid = kachakacha::v2::app::SurfaceGridLines(*source.samples, 7);
                lines.insert(lines.end(), grid.begin(), grid.end());
            }
            if (source.flatBoundary.has_value()) {
                auto edge = kachakacha::v2::app::SurfaceBoundaryLines(*source.flatBoundary, 6);
                lines.insert(lines.end(), edge.begin(), edge.end());
            }
        }
    }
    if(evaluation.bandMesh){std::string error;
        if(!ShowBandApproxPreview(*viewport_,lines,evaluation,error)){
            approxOutcomes_[chosen].available=false;approxOutcomes_[chosen].refusalJa=error;approxEvaluations_[chosen].reset();return;
        }
        if(!evaluation.materialPanels.empty()){
            const auto rails=lines;lines.clear();for(const auto& piece:evaluation.materialPanels)for(auto loop:V2MaterialLoops(piece,rails)){
                if(!loop.empty())loop.push_back(loop.front());lines.push_back(std::move(loop));
            }
        }
    }
    if (evaluation.sheet && definition.masterPercent==0)
        if (auto* plan=findChild<QLabel*>("approxSheetPlan"))
            ShowSheetPlan(*plan,evaluation.panels.front());
    viewport_->ShowToolPreview(std::move(lines));
}

//! 棚・札・一番下の一行を、いまの入力に合わせる。
void V2MainWindow::RefreshApproxDock()
{
    if (fabricationDock_ == nullptr) {
        return;
    }
    const auto& document = session_->GetDocument();
    QString sources;
    for (const EntityId& id : approxInput_.sources) {
        const auto* entity = document.FindEntity(id);
        if (!sources.isEmpty()) {
            sources += QStringLiteral(", ");
        }
        sources += entity != nullptr && !entity->displayName.empty()
            ? QString::fromStdString(entity->displayName)
            : QStringLiteral("名前のないもの");
    }
    std::vector<QString> lines;
    const auto& specs = kachakacha::v2::app::ApproxCandidateSpecs();
    for (std::size_t index = 0; index < specs.size(); ++index) {
        lines.push_back(QString::fromStdString(kachakacha::v2::app::ApproxCandidateLineJa(
            specs[index], index < approxOutcomes_.size() ? approxOutcomes_[index]
                                                          : kachakacha::v2::app::ApproxCandidateOutcome{})));
    }
    const std::size_t chosen =
        static_cast<std::size_t>(std::max(0, approxInput_.selectedCandidate));
    const bool canConfirm = chosen < approxEvaluations_.size()
        && approxEvaluations_[chosen].has_value();
    fabricationDock_->ShowApproxInput(sources, lines,
        approxInput_.sources.empty() && chosen!=3 ? -1 : approxInput_.selectedCandidate, canConfirm);
    fabricationDock_->ShowPolicy(static_cast<int>(approxInput_.policy));
    QString status=approxInput_.sources.empty()
        ? QStringLiteral("3Dで面や立体を選び、枚数・誤差・方向を設定してください。")
        : QStringLiteral("対象 %1つ。もう一度押すと対象から外れます。").arg(approxInput_.sources.size());
    if (canConfirm) {
        status += QStringLiteral("\n") + QString::fromStdString(approxEvaluations_[chosen]->summaryJa);
        if (approxEvaluations_[chosen]->sheet) {
            QStringList angles;
            for (const auto& fold:approxEvaluations_[chosen]->panels.front().folds)
                angles << QString::number(fold.angleRad*180./3.141592653589793,'f',2)+QStringLiteral("°");
            if (!angles.empty()) status+=QStringLiteral("\n折り角 ")+angles.join(QStringLiteral(" / "));
            status+=fabricationDock_->FlatSheetPreview()?QStringLiteral("\n展開 0%"):QStringLiteral("\n組立 100%");
        }
        status += QStringLiteral("\n下見を表示中。Enterで確定します。");
    } else if(chosen<approxOutcomes_.size() && approxOutcomes_[chosen].evaluated) {
        status += QStringLiteral("\n")+QString::fromStdString(approxOutcomes_[chosen].refusalJa);
    }
    const auto refusal=fabricationDock_->property("approxInputRefusal").toString();
    fabricationDock_->SetMessage(refusal.isEmpty()?status:refusal+QStringLiteral("\n")+status);
    ShowToolFooter(chosen==3 && approxShelfShown_ ? QStringLiteral("近似 / 共有辺で折る1枚板  ")+status.simplified()
            : approxShelfShown_ ? QString::fromStdString(kachakacha::v2::app::ApproxFooterLine(approxInput_,
                  approxOutcomes_, canConfirm))
            : QString());
    // 3D の札。何を対象にしているかを、名前ではなく画面で示す。
    std::vector<kachakacha::v2::app::ToolRoleLabel> labels;
    for (std::size_t index = 0; index < approxInput_.sources.size(); ++index) {
        labels.push_back(kachakacha::v2::app::ToolRoleLabel{approxInput_.sources[index],
            approxInput_.sources.size() == 1
                ? std::string("SOURCE")
                : "SOURCE " + std::to_string(index + 1)});
    }
    ShowRoleLabels(labels);
}

//! 3D の選択の印を、対象の合計に合わせる。対象が正本。
void V2MainWindow::MirrorApproxSourcesToSelection()
{
    approxMirror_ = approxInput_.sources;
    kachakacha::v2::app::SelectionSet mirrored;
    mirrored.entityIds = approxMirror_;
    for (const EntityId& id : approxMirror_) {
        kachakacha::v2::app::SelectionRef ref;
        ref.entityId = id;
        mirrored.ordered.push_back(ref);
    }
    approxMirroring_ = true;
    viewport_->SetSelection(std::move(mirrored));
    approxMirroring_ = false;
}

//! 入力が変わった。作り直し、下見と棚を出し直す。
void V2MainWindow::RefreshApproxAll()
{
    fabricationDock_->setProperty("approxInputRefusal",QString());
    if (!AdoptFabricationChoice()) { return; }
    EvaluateApproxCandidates();
    ShowApproxPreview();
    RefreshApproxDock();
}

//! 3D の選択が変わった。差分を対象へ入れる/外す。面か立体だけを受ける。
void V2MainWindow::RefreshApproxForSelectionChange()
{
    if (!approxShelfShown_ || approxMirroring_ || viewport_ == nullptr) {
        return;
    }
    if(V2FaceActions::Run(*this,"fabrication.create"))return;
    const auto& now = viewport_->Selection().entityIds;
    const auto added = Missing(now, approxMirror_);
    const auto removed = Missing(approxMirror_, now);
    const auto& document = session_->GetDocument();
    // 対象が文書から消えた(削除・取り消し)なら、外すのではなく道具を解く。
    // 対象 0 のまま構えていると、線を押しても選択から外されて何もできなくなる。
    for (const EntityId& id : removed) {
        if (document.FindEntity(id) == nullptr) {
            EndApprox();
            SetStatus(QStringLiteral("近似: 対象にしていた面が無くなったので、近似をやめました。"));
            return;
        }
    }
    std::vector<EntityId> accepted;
    for (const EntityId& id : added) {
        const auto* entity = document.FindEntity(id);
        if (entity != nullptr
            && (entity->kind == EntityKind::Part || entity->kind == EntityKind::GuideSurface)) {
            accepted.push_back(id);
        }
    }
    if (accepted.empty() && removed.empty()) {
        // 受けなかったもの(線など)を選択に残さない。黙って外すと「押しても何も起きない」に
        // 見えるので、何を押せばよいかを言う(オーナー報告 2026-09-29: 近似の反応が分からない)。
        if (!added.empty()) {
            // 帯は 3D の「選んでいるもの」の一言にすぐ上書きされるので、棚の欄にも残す。
            const QString why = QStringLiteral("近似: 線は対象にできません。面か立体を押してください"
                                               "(線から面を作るなら、先に 作図 → 面作成 → 面にする)。");
            SetStatus(why);
            if (fabricationDock_ != nullptr) {
                fabricationDock_->setProperty("approxInputRefusal",why);
                fabricationDock_->SetMessage(why);
            }
        }
        MirrorApproxSourcesToSelection();
        return;
    }
    approxInput_ = kachakacha::v2::app::WithoutApproxSources(approxInput_, removed);
    approxInput_ = kachakacha::v2::app::WithApproxSourcesToggled(approxInput_, accepted);
    MirrorApproxSourcesToSelection();
    RefreshApproxAll();
    SetStatus(approxInput_.sources.empty()
        ? QStringLiteral("近似: 面か立体を選んでください。")
        : QStringLiteral("近似: 対象 %1つ。右の設定と下見を確認し、Enterで確定します。")
              .arg(approxInput_.sources.size()));
}

//! 「近似」を押した。1度目は道具を構えて棚を出し、2度目は確定。
void V2MainWindow::RunFabricationCreate()
{
    if (approxShelfShown_) {
        if (approxEvaluations_.empty()) RefreshApproxAll();
        else ConfirmApprox();
        return;
    }
    if (!AdoptFabricationChoice()) { return; }
    // 選んであるもののうち、面と立体を対象に取り込む(選んでから押す道も残す)。
    // 先に他の道具(面を作るなど)を解く。解くと選択が空になる道具があるので、選択は先に控える。
    const auto selected = viewport_->Selection().entityIds;
    EndArmedTools();
    // 製作の棚を前へ。工程タブは「1 近似モデル」。(モードの切り替えも道具を解くので、構えるのはその後。)
    SetMode(kachakacha::v2::app::UiMode::Fabrication);
    approxInput_ = kachakacha::v2::app::ApproxInputState{};
    const auto& document = session_->GetDocument();
    for (const EntityId& id : selected) {
        const auto* entity = document.FindEntity(id);
        if (entity != nullptr
            && (entity->kind == EntityKind::Part || entity->kind == EntityKind::GuideSurface)) {
            approxInput_.sources.push_back(id);
        }
    }
    approxShelfShown_ = true;
    if (fabricationDock_ != nullptr) {
        fabricationDock_->SetStageIndex(0);
    }
    RefreshRightShelves();
    viewport_->SetToolPickActive(true);
    viewport_->SetToolPickToggle(true);
    MirrorApproxSourcesToSelection();
    RefreshApproxAll();
    SetStatus(QStringLiteral("近似\n3D で面か立体を押してください。押すたびに候補を作って比べます。"
                             "Enter で確定、Esc でやめます。"));
}

//! 候補のボタン。選んだ候補だけを下見に出す。
void V2MainWindow::ChooseApproxCandidate(int candidate)
{
    if (!approxShelfShown_) return; // Settings may also be changed before starting or after confirming.
    const bool wasSheet=approxInput_.selectedCandidate==3;
    approxInput_.selectedCandidate = candidate;
    approxInput_.candidateChosenByUser = true;
    if (wasSheet && candidate==3 && approxDefinitions_.size()==4)
        approxDefinitions_[3].masterPercent=fabricationDock_->FlatSheetPreview()?0:100;
    else if (wasSheet || candidate==3) EvaluateApproxCandidates();
    ShowApproxPreview();
    RefreshApproxDock();
}

//! 作り方のカード。候補を人が押していなければ、作り方に合う候補へ既定を替えて下見し直す。
//! 手動条件は棚の欄(方式・上限・最小幅…)で決めるので、その段を前に出す。
void V2MainWindow::ChooseApproxPolicy(int policy)
{
    const auto& specs = kachakacha::v2::app::ApproxPolicySpecs();
    if (policy < 0 || policy >= static_cast<int>(specs.size())) {
        return;
    }
    approxInput_.policy = specs[static_cast<std::size_t>(policy)].policy;
    approxInput_.candidateChosenByUser = false;
    if (approxInput_.selectedCandidate==3) EvaluateApproxCandidates();
    const int method = ApproxBaseDefinition().method;   // 棚の方式(0 = 面ごと、1 = 帯)
    approxInput_.selectedCandidate =
        kachakacha::v2::app::CandidateForPolicy(approxInput_.policy, approxOutcomes_, method);
    ShowApproxPreview();
    RefreshApproxDock();
    SetStatus(QStringLiteral("近似: 作り方を「%1」にしました。%2")
            .arg(QString::fromUtf8(specs[static_cast<std::size_t>(policy)].labelJa.c_str()),
                QString::fromUtf8(specs[static_cast<std::size_t>(policy)].hintJa.c_str())));
}

//! 対象の「解除」。
void V2MainWindow::ClearApproxSources()
{
    approxInput_.sources.clear();
    if (approxInput_.selectedCandidate!=3) approxInput_.candidateChosenByUser = false;
    MirrorApproxSourcesToSelection();
    RefreshApproxAll();
    SetStatus(QStringLiteral("近似: 対象を空にしました。"));
}

//! やめる。文書は始める前とまったく同じ。
void V2MainWindow::EndApprox(bool keepTool)
{
    if(fabricationDock_)fabricationDock_->setProperty("approxInputRefusal",QString());
    approxShelfShown_ = keepTool;
    approxOutcomes_.clear();
    approxEvaluations_.clear();
    approxDefinitions_.clear();
    // 取消後も最後の対象で再開できる。選択との差分も同じ対象を保持し、
    // 再選択時に残っていた対象を誤って解除することを防ぐ。
    approxMirror_ = keepTool ? approxInput_.sources : std::vector<EntityId>{};
    if (viewport_ != nullptr) {
        viewport_->HideToolPreview();
        viewport_->HideToolRoleLabels();
        viewport_->SetToolPickActive(keepTool);
        viewport_->SetToolPickToggle(keepTool);
    }
    if (keepTool) {
        // Keep the targets useful for restarting, and keep them visible as targets.
        RefreshApproxDock();
    } else {
        approxInput_ = kachakacha::v2::app::ApproxInputState{};
    }
    if (fabricationDock_ != nullptr) {
        const auto sources = keepTool ? fabricationDock_->SourcesTextJa() : QString();
        fabricationDock_->ShowApproxInput(sources, {}, -1, false, false);
        fabricationDock_->SetMessage(keepTool
            ? QStringLiteral("近似を取り消しました。対象は保持しています。「近似を始める」で再計算できます。対象の面を押すと追加・解除できます。")
            : QString());
    }
    ShowToolFooter(QString());
}

//! 確定。**下見に使った作り方と結果をそのまま**文書へ入れる。1つの取り消し単位。
void V2MainWindow::ConfirmApprox()
{
    using kachakacha::v2::document::AddFeatureCommand;
    using kachakacha::v2::domain::Entity;
    using kachakacha::v2::domain::Feature;
    using kachakacha::v2::domain::FeatureOutput;
    using kachakacha::v2::domain::FeatureType;
    const std::size_t chosen =
        static_cast<std::size_t>(std::max(0, approxInput_.selectedCandidate));
    if (chosen >= approxEvaluations_.size() || !approxEvaluations_[chosen].has_value()) {
        SetStatus(QStringLiteral("近似: まだ作れません。部品か形状ガイドの面を 3D で押して対象にし、作れる候補を選んでください。"));
        RefreshApproxDock();
        return;
    }
    const auto definition = approxDefinitions_[chosen];
    const auto evaluation = *approxEvaluations_[chosen];
    if (evaluation.sheet && definition.masterPercent!=0 && fabricationDock_->AutomaticGeneration()==2) {
        const auto why=QStringLiteral("近似面も生成するには「展開して下見」をオンにしてください。折った状態では近似モデルまたはワイヤーを選べます。");
        fabricationDock_->SetMessage(why);
        SetStatus(why);
        return;
    }
    // 帯へ近似し直す方式で面が 2 枚以上なら、面ごとに近似モデルを 1 つずつ作る(曲げ状態・
    // 部材の編集は近似モデル 1 つ = 帯メッシュ 1 つで動くため)。1 回の取り消しで全部戻る。
    std::vector<std::pair<kachakacha::v2::domain::CreateFabricationModelDefinition,
        kachakacha::v2::app::FabricationEvaluation>> jobs;
    if (evaluation.method == kachakacha::v2::app::FabricationMethod::BandApproximation
        && evaluation.bandFaces.size() > 1) {
        const double tolerance =
            session_->GetDocument().Snapshot().settings.tolerance.interactiveJoinMm;
        for (const auto& part : definition.parts) {
            auto one = definition;
            one.parts = {part};
            const auto sources = FabricationSourcesFor(one.parts, one.splitSolidFaces);
            const auto made = V2Calculation::Call(nullptr, "部材近似と展開を計算しています…", [](const auto&... values) { return kachakacha::v2::app::EvaluateFabrication(values...); }, one, sources,
                FabricationMarkingsFor(one), tolerance);
            if (!made.HasValue()) {
                ReportDiagnostics(made.Diagnostics());
                return;
            }
            jobs.emplace_back(one, made.Value());
        }
    } else {
        jobs.emplace_back(definition, evaluation);
    }
    kachakacha::v2::document::Document::Transaction transaction(session_->GetDocument(),
        "製作モデルを作る");
    std::vector<std::pair<std::string, kachakacha::v2::app::FabricationEvaluation>> made;
    std::size_t number = 0;
    for (const auto& job : jobs) {
        ++number;
        Feature feature;
        feature.id = ids_->NextTyped<kachakacha::v2::base::IdKind::Feature>();
        feature.type = FeatureType::CreateFabricationModel;
        feature.displayName = jobs.size() > 1 ? "近似モデル " + std::to_string(number) : "近似モデル";
        feature.inputEntityIds = job.first.parts;
        feature.definition = job.first;
        Entity entity;
        entity.id = ids_->NextTyped<kachakacha::v2::base::IdKind::Entity>();
        entity.kind = EntityKind::FabricationModel;
        entity.displayName = feature.displayName;
        entity.createdBy = feature.id;
        feature.outputs.push_back(
            FeatureOutput{"fabrication", entity.id, EntityKind::FabricationModel});
        const auto added = session_->GetDocument().Run(
            AddFeatureCommand(feature, {entity}, "製作モデルを作る"));
        if (!added.committed) {
            ReportDiagnostics(added.diagnostics);
            return;
        }
        made.emplace_back(entity.id.ToString(), job.second);
    }
    if (!transaction.Commit()) {
        SetStatus(QStringLiteral("製作モデルを作る: 途中で失敗したので、何も変えていません。"));
        return;
    }
    for (auto& item : made) {
        fabricationModels_[item.first] = std::move(item.second);
    }
    QString summary = QString::fromStdString(evaluation.summaryJa);
    if (jobs.size() > 1) {
        summary = QStringLiteral("面 %1 枚をそれぞれ近似モデルにしました(1 回の取り消しで全部戻る)。")
                      .arg(jobs.size()) + summary;
    }
    EndApprox();
    AdoptCurrentDocument();
    RefreshFabricationView();
    SetStatus(QStringLiteral("製作モデルを作る: %1").arg(summary));
    std::vector<kachakacha::v2::base::EntityId> modelIds;
    for (const auto& item:made) {
        for (const auto& entity:session_->GetDocument().Snapshot().entities) {
            if(entity.id.ToString()==item.first) { modelIds.push_back(entity.id); }
        }
    }
    AutomaticallyGenerate(modelIds);
}
