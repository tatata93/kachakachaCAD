//! 部材の分割と統合(オーナー指示 2026-09-14 §32)。
//!
//! 自動で出した分け方は出発点であって、答えではない。
//! 「この2枚はつないだまま切りたい」「ここは分けたい」は人が決める。
//!
//! **誤差が増えるからという理由だけで禁止しない。** 2枚を1枚にすれば
//! たいてい誤差は増えるが、接着線が1本減るほうがきれいに作れることがある。
//! こちらは「前はこう、後はこう」を見せるところまでにする。
//!
//! 判断は core(`fabrication/PanelEdit`)がする。ここは相手を集めて渡すだけ。

#include "V2MainWindow.h"

#include "V2FabricationDock.h"
#include "V2FabricationLabels.h"
#include "V2Viewport.h"

#include "kachakacha/app/Selection.h"
#include "kachakacha/app/ToolRoleLabels.h"
#include "kachakacha/document/Commands.h"
#include "kachakacha/document/Document.h"
#include "kachakacha/document/Commands.h"
#include "kachakacha/document/Document.h"
#include "kachakacha/fabrication/BandPartition.h"

#include <QPointF>
#include <QString>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace {

// 平面をそのまま使う部材は帯の分割位置を持たない。平面と帯の混在にも対応する。
QString PartitionProblem(const kachakacha::v2::app::FabricationEvaluation* model,
    const std::vector<std::size_t>& numbers, bool havePartition)
{
    if (!model) return QStringLiteral("近似モデルを選んでください。");
    const auto n = model->panels.size();
    if (std::any_of(numbers.begin(), numbers.end(), [n](auto i) { return i >= n; }))
        return QStringLiteral("対象部材の番号を確認してください。");
    if (model->method == kachakacha::v2::app::FabricationMethod::BandApproximation
        && std::any_of(numbers.begin(), numbers.end(),
            [model](auto i) { return i >= model->bandPanelCount; })) {
        return QStringLiteral("対象に独立した平面パネルが含まれます。この操作は同じ面から分けた帯専用です。"
                              "平面の形を変えるには元の面で外周と開口を編集してください。");
    }
    if (!havePartition) {
        return QStringLiteral("この近似モデルでは帯と部材が1対1で対応していません。"
                              "同じ面から分けた帯を選んでください。");
    }
    return {};
}

} // namespace

//! いまの製作モデルの部材の数。無ければ 0。
std::size_t V2MainWindow::FabricationPanelCount() const
{
    const auto found = fabricationModels_.find(CurrentFabricationModelId().ToString());
    return found == fabricationModels_.end() ? 0 : found->second.panels.size();
}

//! 3D の選択が変わった。製作モードで押したものが、いまの近似モデルの部材の
//! 元になった物体なら「対象部材」欄をその番号にする。
//!
//! **数え直すだけで足す・外すは作らない。** Ctrl はすでに選択そのものを
//! 足す・外すへ変えているので(V2ViewportInput.cpp の SelectionMode)、
//! ここは「いま選んでいるもの」を毎回そのまま番号へ数え直せば、
//! Replace は置き換えに、Ctrl は足す・外すになる。
void V2MainWindow::RefreshFabricationPartPickForSelectionChange()
{
    if (viewport_ == nullptr) {
        return;
    }
    // 押した位置は 1 回きり。ここで読まないと、後の(一覧などからの)選択変更で古い押し跡が効く。
    const auto clicked = viewport_->TakeLastSelectPoint();
    if (fabricationDock_ == nullptr || approxShelfShown_
        || Mode() != kachakacha::v2::app::UiMode::Fabrication) {
        return;
    }
    // 押した場所が下見の帯の上なら、その帯の部材(帯の近似は元の面を押しても、どの帯かまでは
    // 分からなかった。オーナー報告 2026-09-28「選択した部材がわからない」)。
    if (PickFoldBandFromLastClick(clicked)) {
        return;
    }
    const auto found = fabricationModels_.find(CurrentFabricationModelId().ToString());
    if (found == fabricationModels_.end()) {
        return;
    }
    const auto& evaluation = found->second;
    std::vector<int> numbers;
    std::vector<kachakacha::v2::app::ToolRoleLabel> labels;
    for (const auto& ref : viewport_->Selection().ordered) {
        const auto index = kachakacha::v2::app::PanelIndexForPick(evaluation, ref.entityId,
            ref.pickedFaceIndex);
        if (!index.has_value()) {
            continue;   // このモデルの部材ではないもの(作業平面など)は黙って飛ばす。
        }
        const int number = static_cast<int>(*index) + 1;
        if (std::find(numbers.begin(), numbers.end(), number) != numbers.end()) {
            continue;   // 面ごとの部材で、同じ物体の別の面をまとめて選んだ場合など。
        }
        numbers.push_back(number);
        labels.push_back(kachakacha::v2::app::ToolRoleLabel{ref.entityId,
            "PART " + std::to_string(number)});
    }
    if (numbers.empty()) {
        // 何も部材を押していない。欄は人が最後に書いた/選んだままにするが、
        // 前に押した部材の札は消す。残すと、もう選んでいないのに札だけ残る。
        if (viewport_ != nullptr) {
            viewport_->HideToolRoleLabels();
        }
        return;
    }
    std::sort(numbers.begin(), numbers.end());
    QString text;
    for (const int number : numbers) {
        if (!text.isEmpty()) {
            text += QStringLiteral(", ");
        }
        text += QString::number(number);
    }
    fabricationDock_->SetPartNumbersText(text);
    ShowRoleLabels(labels);
}

//! 最後に 3D で押した位置が下見の帯の上なら、その帯の近似モデルを現在にして
//! 「対象部材」をその番号にする。押していなければ偽。
bool V2MainWindow::PickFoldBandFromLastClick(const std::optional<QPointF>& point)
{
    if (foldBandPicking_ || !point.has_value()) {
        return false;
    }
    const auto hits = viewport_->FoldBandsAt(*point);
    if (hits.empty()) {
        return false;
    }
    // 帯が画面で重なっていれば、押した元の面から決まる現在のモデルの帯を優先する。
    const auto current = CurrentFabricationModelId();
    const auto groupOf = [&](int band, std::size_t& local) -> const FoldGroup* {
        std::size_t offset = 0;
        for (const auto& group : foldGroups_) {
            if (static_cast<std::size_t>(band) < offset + group.pairs) {
                local = static_cast<std::size_t>(band) - offset;
                return &group;
            }
            offset += group.pairs;
        }
        return nullptr;
    };
    std::size_t local = 0;
    const FoldGroup* chosen = nullptr;
    for (const int band : hits) {
        std::size_t at = 0;
        const FoldGroup* group = groupOf(band, at);
        if (group == nullptr || !group->bands) {
            continue;   // GPT 版の輪は番号の付け方が違う。
        }
        if (chosen == nullptr || group->model == current) {
            chosen = group;
            local = at;
            if (group->model == current) {
                break;
            }
        }
    }
    if (chosen != nullptr) {
        const auto& group = *chosen;
        const auto evaluated=fabricationModels_.find(group.model.ToString());
        std::vector<std::size_t> panels{local};
        if(evaluated!=fabricationModels_.end()&&local<evaluated->second.bandPanels.size())panels=evaluated->second.bandPanels[local];
        if(panels.empty())return false;
        const int number=static_cast<int>(panels.front())+1;
        QString numbers;for(auto panel:panels){if(!numbers.isEmpty())numbers+=QStringLiteral(", ");numbers+=QString::number(panel+1);}
        if (!(current == group.model)) {
            // 帯が元の面から離れて(曲げ 0% で持ち上がって)いても、押した帯のモデルを選ぶ。
            kachakacha::v2::app::SelectionSet one;
            one.entityIds.push_back(group.model);
            foldBandPicking_ = true;
            viewport_->SetSelection(one);
            foldBandPicking_ = false;
        }
        fabricationDock_->SetPartNumbersText(numbers);
        RefreshFabricationPartInfo(group.model);
        RefreshFoldEmphasis();
        SetStatus(QStringLiteral("部材 %1 を対象にしました(曲げ状態・部材の編集はこの部材に当たります)。")
                .arg(number));
        return true;
    }
    return false;
}

//! いまの帯の境目と、部材ごとの幅。近似がまだなら空。
bool V2MainWindow::CurrentBandPartition(std::vector<double>& railParameters,
    std::vector<double>& widthsMm) const
{
    const auto found = fabricationModels_.find(CurrentFabricationModelId().ToString());
    if (found == fabricationModels_.end() || !found->second.bands.has_value()
        || !found->second.bandMesh.has_value()) {
        return false;
    }
    for(std::size_t band=0;band<found->second.bandPanels.size();++band)
        if(found->second.bandPanels[band]!=std::vector<std::size_t>{band})return false;
    railParameters = found->second.bands->railParameters;
    widthsMm.clear();
    const auto& mesh = *found->second.bandMesh;
    for (int band = 0; band < mesh.BandCount(); ++band) {
        const auto row = static_cast<std::size_t>(band);
        if (row + 1 >= mesh.world.size() || mesh.world[row].empty()
            || mesh.world[row + 1].empty()) {
            widthsMm.push_back(0.0);
            continue;
        }
        const std::size_t column =
            std::min(mesh.world[row].size(), mesh.world[row + 1].size()) / 2;
        widthsMm.push_back((mesh.world[row+1][column]-mesh.world[row][column]).Length());
    }
    return !railParameters.empty();
}

//! 分け方を文書へ書く。以後は自動で切り直さない(人が決めたほうを残す)。
//!
//! 部材ごとに持っていた値(組立率・折り線の進み・半径と固定・展開の基準)は
//! **引き継ぐ。** 変えていない部材の値まで消すのは、利用者の入力を勝手に
//! 捨てることである(Codex Q1-Q5-R3 B3)。引き継ぎの決まりは core が持つ。
bool V2MainWindow::ApplyBandBoundaries(const std::vector<double>& inner,
    const QString& what, const std::string& messageJa,
    const kachakacha::v2::fabrication::BandValueRemap& carried)
{
    using kachakacha::v2::document::UpdateFeatureDefinitionCommand;

    const auto* entity = session_->GetDocument().FindEntity(CurrentFabricationModelId());
    const auto* feature =
        entity == nullptr ? nullptr : session_->GetDocument().FindFeature(entity->createdBy);
    const auto* current = feature == nullptr
        ? nullptr
        : std::get_if<kachakacha::v2::domain::CreateFabricationModelDefinition>(
              &feature->definition);
    if (current == nullptr) {
        SetStatus(QStringLiteral("%1: 近似の作り方が見つかりません。").arg(what));
        return false;
    }
    auto definition = *current;
    definition.automaticBoundaries = false;
    definition.manualBoundaries = inner;
    // 人が分けた/1 つにした境目が正本。枚数指定と角の自動分割は外す(残すと境目を上書きして
    // 「見せた形と出来た形が違う」になる。角の境目は inner にもう入っている)。
    definition.adaptiveSpacing = false; // Explicit manual edit keeps the chosen boundaries.
    definition.equalPartCount = 0;
    definition.splitAtCorners = false;
    definition.bandProgress = carried.bandProgress;
    definition.creaseProgress = carried.creaseProgress;
    definition.bendRadiusMm = carried.bendRadiusMm;
    definition.bendRadiusLock = carried.bendRadiusLock;
    definition.unfoldBaseRail = carried.unfoldBaseRail;
    const auto changed = session_->GetDocument().Run(UpdateFeatureDefinitionCommand(
        feature->id, definition, feature->inputEntityIds, what.toStdString()));
    if (!changed.committed) {
        ReportDiagnostics(changed.diagnostics);
        return false;
    }
    AdoptCurrentDocument();
    // 境目を変えたら、帯へ切り直さないと枚数が変わらない。
    // 覚えている近似は前の切り方のままである。
    RebuildKernelShapes();
    RefreshFabricationView();
    RefreshBendRadius();
    (void)messageJa;
    return true;
}

//! いま文書に入っている境目が、当てようとした境目と同じか。
//!
//! 枚数が合っていても切り方が違えば、見せた形とは別物である。
bool V2MainWindow::BoundariesMatch(const std::vector<double>& inner) const
{
    const auto* definition = CurrentFabricationDefinition();
    if (definition == nullptr) {
        return false;
    }
    if (definition->manualBoundaries.size() != inner.size()) {
        return false;
    }
    for (std::size_t index = 0; index < inner.size(); ++index) {
        if (std::abs(definition->manualBoundaries[index] - inner[index]) > 1.0e-9) {
            return false;
        }
    }
    return true;
}

//! 見せた案と、いま出した案が同じものか。
//!
//! 「2度目」は同じ形を当てるときだけである。指紋で入力の変化を見ているが、
//! 入力を数え上げる限り必ず数え漏れる(実際、全体の組立率を漏らしていた)。
//! **出てきた案そのものを見比べる**ほうが確かである(Codex Q1-Q5-R5 B1)。
bool V2MainWindow::SamePartitionProposal(
    const kachakacha::v2::fabrication::BandPartitionPreview& shown,
    const kachakacha::v2::fabrication::BandPartitionPreview& now)
{
    if (shown.possible != now.possible || shown.partsBefore != now.partsBefore
        || shown.partsAfter != now.partsAfter
        || shown.railParameters.size() != now.railParameters.size()) {
        return false;
    }
    for (std::size_t index = 0; index < shown.railParameters.size(); ++index) {
        if (std::abs(shown.railParameters[index] - now.railParameters[index]) > 1.0e-9) {
            return false;
        }
    }
    for (const auto& pair : {std::pair<double, double>{shown.widthBeforeMm, now.widthBeforeMm},
             std::pair<double, double>{shown.firstWidthMm, now.firstWidthMm},
             std::pair<double, double>{shown.secondWidthMm, now.secondWidthMm}}) {
        if (std::abs(pair.first - pair.second) > 1.0e-6) {
            return false;
        }
    }
    return true;
}

//! 見せる相手と、決めたあとに変える境目を、**同じ1つの候補から**作る。
//!
//! 別々に作ると「分けられます」と言った相手と実際に変える境目が食い違い、
//! 見せた前後の姿と出来上がりがずれる(Codex Q1-Q5-R2 B2)。
void V2MainWindow::ApplyBandPartition(
    const kachakacha::v2::fabrication::BandPartitionPreview& preview, const QString& what,
    const kachakacha::v2::fabrication::BandValueRemap& carried)
{
    const QString text =
        QString::fromStdString(kachakacha::v2::fabrication::DescribeBandPartitionJa(preview));
    if (!preview.possible) {
        SetStatus(QStringLiteral("%1: %2").arg(what, text));
        return;
    }
    // 中の境目だけを渡す。両端の 0 と 1 は作り直す側が付ける。
    std::vector<double> inner;
    for (std::size_t index = 1; index + 1 < preview.railParameters.size(); ++index) {
        inner.push_back(preview.railParameters[index]);
    }
    // まとめて1つの操作にする。**見せた形と出来た形が違ったら、書かずに戻す。**
    // 警告だけ出して違う形を残すと、利用者のモデルが黙って変わる
    // (Codex Q1-Q5-R3 B2)。
    bool ok = false;
    std::size_t actual = 0;
    {
        kachakacha::v2::document::Document::Transaction transaction(
            session_->GetDocument(), what.toStdString());
        if (ApplyBandBoundaries(inner, what, preview.messageJa, carried)) {
            actual = FabricationPanelCount();
            // 枚数だけでは足りない。**同じ枚数で違う切り方**になっていても
            // 通ってしまう(Codex Q1-Q5-R5 B1)。境目そのものを見比べる。
            ok = actual == preview.partsAfter && BoundariesMatch(inner);
        }
        if (ok) {
            ok = transaction.Commit();
        }
        // Commit していなければ、ここを抜けるときに書く前へ戻る。
    }
    AdoptCurrentDocument();
    RebuildKernelShapes();
    RefreshFabricationView();
    RefreshBendRadius();
    if (!ok) {
        SetStatus(QStringLiteral("%1: 見せた形と出来た形が違ったので、"
                                 "何も変えずに戻しました(%2 枚と言って %3 枚)。")
                .arg(what)
                .arg(static_cast<int>(preview.partsAfter))
                .arg(static_cast<int>(actual)));
        return;
    }
    // 捨てたものは、見せたときと**同じ言い方**で言う。
    // 前もって「組立率」と見せておきながら、済んだあとで「半径」と言っていた
    // (Codex Q1-Q5-R5 B2)。事実と違うことを言わない。
    const QString dropped = DroppedValuesTextJa(carried);
    SetStatus(QStringLiteral("%1: %2 いまは %3 枚です。以後は自動で切り直しません。%4")
            .arg(what)
            .arg(QString::fromStdString(preview.messageJa))
            .arg(static_cast<int>(actual))
            .arg(dropped.isEmpty()
                    ? QString()
                    : QStringLiteral("%1 は引き継げないので捨てました。").arg(dropped)));
}

//! 捨てる値の言い方。**見せるときと済んだあとで、同じ文を使う。**
QString V2MainWindow::DroppedValuesTextJa(
    const kachakacha::v2::fabrication::BandValueRemap& carried)
{
    QString text;
    for (const auto& lost : carried.droppedValues) {
        if (!text.isEmpty()) {
            text += QStringLiteral("、");
        }
        text += QStringLiteral("部材%1の%2")
                    .arg(static_cast<int>(lost.part))
                    .arg(QString::fromStdString(lost.what));
    }
    return text;
}

//! いま部材ごとに持っている値。引き継ぎの元になる。
kachakacha::v2::fabrication::BandValueRemap V2MainWindow::BandValuesNow() const
{
    kachakacha::v2::fabrication::BandValueRemap values;
    const auto* definition = CurrentFabricationDefinition();
    if (definition == nullptr) {
        return values;
    }
    values.bandProgress = definition->bandProgress;
    values.creaseProgress = definition->creaseProgress;
    values.bendRadiusMm = definition->bendRadiusMm;
    values.bendRadiusLock = definition->bendRadiusLock;
    values.unfoldBaseRail = definition->unfoldBaseRail;
    return values;
}

//! 案を見せた相手の指紋。**どの模型の、どの値に対して見せた案か。**
//!
//! 案を見せたあとで別の製作模型を選んだり、組立率や半径を変えたりしても、
//! 番号と指示名しか見ていなかったので「2度目」と判定して当ててしまえた。
//! 見せていない形が、見せた形として確定し得た(Codex Q1-Q5-R4 B1)。
//! ここで、案がどの状態に対するものだったかを一緒に覚える。
std::string V2MainWindow::FabricationInputSignature() const
{
    const auto* definition = CurrentFabricationDefinition();
    if (definition == nullptr) {
        return {};
    }
    std::string text = CurrentFabricationModelId().ToString();
    text += '|';
    // 全体の曲げ状態。ここを入れ忘れていたので、案を見せたあとに組立率を
    // 動かしても「同じ状態」と読めてしまった。自己試験がそれを見つけた。
    text += std::to_string(static_cast<long long>(std::llround(definition->masterPercent * 1000.0)));
    text += '|';
    // 近似の方式と、自動で切るかどうか。どちらも分け方そのものを変える。
    text += std::to_string(definition->method);
    text += ',';
    text += definition->automaticBoundaries ? '1' : '0';
    text += '|';
    // 分け方そのもの。
    for (const double rail : definition->manualBoundaries) {
        text += std::to_string(static_cast<long long>(std::llround(rail * 1000000.0)));
        text += ',';
    }
    text += '|';
    // 引き継ぐ値。案はこれらの上に組み立てられている。
    for (const double value : definition->bandProgress) {
        text += std::to_string(static_cast<long long>(std::llround(value * 1000000.0)));
        text += ',';
    }
    text += '|';
    for (const double value : definition->creaseProgress) {
        text += std::to_string(static_cast<long long>(std::llround(value * 1000000.0)));
        text += ',';
    }
    text += '|';
    for (const double value : definition->bendRadiusMm) {
        text += std::to_string(static_cast<long long>(std::llround(value * 1000000.0)));
        text += ',';
    }
    text += '|';
    for (const int lock : definition->bendRadiusLock) {
        text += std::to_string(lock);
        text += ',';
    }
    text += '|';
    text += std::to_string(definition->unfoldBaseRail);
    return text;
}

//! 見せている案を捨てる。文書は触らない(そもそも触っていない)。
void V2MainWindow::ForgetPendingPartition()
{
    pendingPartition_.reset();
}

//! 1度目は見せるだけ。2度目で当てる。
//!
//! 「前と後を見せてから決める」と説明しているのに、押した瞬間に変わっていた
//! (Codex Q1-Q5-R3 B1)。1度目は文書を一切触らず、前と後を帯に出す。
//! 同じ指示をもう一度出したら当てる。番号を変えたら、その番号で見せ直す。
void V2MainWindow::ProposeOrApplyPartition(const QString& what,
    const std::vector<std::size_t>& numbers,
    const kachakacha::v2::fabrication::BandPartitionPreview& preview,
    const kachakacha::v2::fabrication::BandValueRemap& carried)
{
    // 「2度目」は、**同じ指示・同じ番号・同じ相手・同じ値**のときだけ。
    // どれか1つでも変わっていれば、見せた案はもう今の形の案ではない。
    const std::string signature = FabricationInputSignature();
    const bool sameAsShown = pendingPartition_.has_value()
        && pendingPartition_->what == what && pendingPartition_->numbers == numbers
        && pendingPartition_->signature == signature && !signature.empty()
        // 指紋だけでなく、**いま出した案そのもの**が見せたものと同じであること。
        && SamePartitionProposal(pendingPartition_->preview, preview);
    if (pendingPartition_.has_value() && !sameAsShown
        && pendingPartition_->what == what && pendingPartition_->numbers == numbers) {
        // 同じ指示・同じ番号なのに相手か値が変わった。黙って当てない。
        SetStatus(QStringLiteral(
            "%1: 見せてからモデルか値が変わりました。いまの形で出し直します。").arg(what));
    }
    if (!preview.possible) {
        ForgetPendingPartition();
        SetStatus(QStringLiteral("%1: %2").arg(what,
            QString::fromStdString(
                kachakacha::v2::fabrication::DescribeBandPartitionJa(preview))));
        return;
    }
    const bool previewOnly = fabricationDock_->ToolActive()
        && !fabricationDock_->PartitionConfirmation();
    if (!sameAsShown || previewOnly) {
        PendingPartition pending;
        pending.what = what;
        pending.numbers = numbers;
        pending.signature = signature;
        pending.preview = preview;
        pending.carried = carried;
        pendingPartition_ = std::move(pending);
        // 何が消えるのかを、番号だけでなく名前で言う。
        const QString dropped = DroppedValuesTextJa(carried);
        SetStatus(QStringLiteral("%1(まだ変えていません): %2%3 "
                                 "下端の「編集を確定」で、この形にします。"
                                 "やめるときは Esc か道具を替えてください。")
                .arg(what)
                .arg(QString::fromStdString(
                    kachakacha::v2::fabrication::DescribeBandPartitionJa(preview)))
                .arg(dropped.isEmpty()
                        ? QString()
                        : QStringLiteral(" %1 は引き継げません。").arg(dropped)));
        return;
    }
    const PendingPartition decided = *pendingPartition_;
    ForgetPendingPartition();
    ApplyBandPartition(decided.preview, decided.what, decided.carried);
}

//! 「部材を1つにする」。棚の「対象部材」の番号が 1 つならその次と、隣り合う番号が
//! 2 つ以上(2, 3, 4)なら全部を 1 枚にする(入力の数: 1 つにする枚数は 2 と決まっていない)。
void V2MainWindow::MergeFabricationParts()
{
    auto numbers = SelectedPartNumbers();
    std::sort(numbers.begin(), numbers.end());
    numbers.erase(std::unique(numbers.begin(), numbers.end()), numbers.end());
    const bool adjacent = numbers.size() >= 2 && numbers.back() - numbers.front() + 1 == numbers.size();
    if (numbers.empty() || (numbers.size() >= 2 && !adjacent)) {
        SetStatus(QStringLiteral(
            "部材を1つにする: 棚の「対象部材」に、番号を 1 つ(その番号と次の番号を 1 枚に)か、"
            "2, 3, 4 のように隣り合う番号を書いてください(離れた部材は 1 枚にできません)。"));
        return;
    }
    std::vector<double> rails;
    std::vector<double> widths;
    const auto model = fabricationModels_.find(CurrentFabricationModelId().ToString());
    const auto problem = PartitionProblem(model == fabricationModels_.end() ? nullptr : &model->second,
        numbers, CurrentBandPartition(rails, widths));
    if (!problem.isEmpty()) {
        SetStatus(QStringLiteral("部材を1つにする　") + problem);
        return;
    }
    const std::size_t parts = rails.empty() ? 0 : rails.size() - 1;
    const std::size_t first = numbers.front();
    const std::size_t last = numbers.size() == 1 ? first + 1 : numbers.back();
    ProposeOrApplyPartition(QStringLiteral("部材を1つにする"), numbers,
        kachakacha::v2::fabrication::PreviewBandMergeRange(rails, widths, first, last),
        kachakacha::v2::fabrication::RemapForMergeRange(BandValuesNow(), parts, first, last));
}

//! 「部材を分ける」。棚の「対象部材」で挙げた部材(何枚でも)を、それぞれ棚の枚数に等分する。
//! 2 枚のときは棚の位置(番号の小さい側から %)で分ける(F-06 位置指定)。
void V2MainWindow::SplitFabricationPart()
{
    const auto numbers = SelectedPartNumbers();
    if (numbers.empty()) {
        SetStatus(QStringLiteral(
            "部材を分ける: 棚の「対象部材」に、分ける部材の番号を 1 つ以上書いてください"
            "(3D で部材を押しても入ります)。"));
        return;
    }
    std::vector<double> rails;
    std::vector<double> widths;
    const auto model = fabricationModels_.find(CurrentFabricationModelId().ToString());
    const auto problem = PartitionProblem(model == fabricationModels_.end() ? nullptr : &model->second,
        numbers, CurrentBandPartition(rails, widths));
    if (!problem.isEmpty()) {
        SetStatus(QStringLiteral("部材を分ける　") + problem);
        return;
    }
    // 細くなりすぎる分け方は core が断る。基準は近似の作り方が持つ最小幅。
    const auto* definition = CurrentFabricationDefinition();
    const double minimumMm = definition == nullptr ? 4.0 : definition->minimumPartWidthMm;
    const std::size_t parts = rails.empty() ? 0 : rails.size() - 1;
    const std::size_t pieces = fabricationDock_ == nullptr
        ? 2
        : static_cast<std::size_t>(std::max(2, fabricationDock_->SplitPieces()));
    // 2 枚なら位置を選べる(F-06)。50% は等分と同じ形と言い方になる(core が同じ道を通す)。
    const int percent = fabricationDock_ == nullptr ? 50 : fabricationDock_->SplitPercent();
    const auto preview = pieces == 2
        ? kachakacha::v2::fabrication::PreviewBandSplitAt(rails, widths, numbers,
              static_cast<double>(percent) / 100.0, minimumMm)
        : kachakacha::v2::fabrication::PreviewBandSplitEach(rails, widths, numbers, pieces,
              minimumMm);
    ProposeOrApplyPartition(QStringLiteral("部材を分ける"), numbers, preview,
        kachakacha::v2::fabrication::RemapForSplitEach(BandValuesNow(), parts, numbers,
            pieces));
}

//! 棚の「曲げる部材」の欄を、**一度だけ**読む。
//!
//! どちらも空の並びを返していたので、`abc` と書いてあっても「空欄」と同じ
//! 扱いになり、部材1の半径を出していた(Codex Q1-Q5-R5 B3)。
//! **書いてあるのに読めないことは、空欄とは違う。**
//!
//! 読み取りを呼ぶ場所ごとに
//! 別々に解析していたので、片方だけが読めない字を弾き、もう片方は空欄と同じに
//! 扱って部材1の半径を見せていた(Codex Q1-Q5-R6 B1)。
//! **どちらなのかを型で持ち、読むのは1回にする。**
V2MainWindow::PartNumberSelection V2MainWindow::ReadPartNumbers() const
{
    PartNumberSelection selection;
    if (fabricationDock_ == nullptr) {
        return selection;   // 棚が無い。空欄と同じ
    }
    const QString text = fabricationDock_->PartNumbersText().trimmed();
    if (text == QStringLiteral("すべて")) return selection;
    selection.blank = false;
    if (text.isEmpty()) {
        selection.unreadable = true;
        selection.whyJa = "対象部材を選ぶか「すべて」を指定してください。";
        return selection;
    }
    const auto parsed = kachakacha::v2::app::ParsePartNumberList(text.toStdString());
    if (!parsed.HasValue()) {
        selection.unreadable = true;
        selection.whyJa = parsed.FirstMessageJa();
        return selection;
    }
    for (const int number : parsed.Value()) {
        if (number >= 1) {
            selection.numbers.push_back(static_cast<std::size_t>(number - 1));
        }
    }
    return selection;
}

bool V2MainWindow::PartNumbersUnreadable() const
{
    return ReadPartNumbers().unreadable;
}

std::vector<std::size_t> V2MainWindow::SelectedPartNumbers() const
{
    return ReadPartNumbers().numbers;
}

//! 「方式 / 最大誤差」の一言を、いま「対象部材」欄にある最初の番号で映す。
//!
//! **部材ごとの方式や誤差は持っていない。** FabricationEvaluation が持つのは
//! モデル全体の1つの値だけである。分けているように見せると、無い数字を
//! 作ったことになる。だから「(モデル全体)」と正直に添えて出す。
void V2MainWindow::RefreshFabricationPartInfo(const kachakacha::v2::base::EntityId& modelId)
{
    if (fabricationDock_ == nullptr) {
        return;
    }
    const auto found = fabricationModels_.find(modelId.ToString());
    const auto selection = ReadPartNumbers();
    if (found == fabricationModels_.end() || selection.numbers.empty()
        || selection.numbers.front() >= found->second.panels.size()) {
        fabricationDock_->SetPartInfoText(QStringLiteral("(3D で部材を押すと出ます)"));
        return;
    }
    const auto& evaluation = found->second;
    const QString methodJa = v2ui::PanelMethodLabel(evaluation, selection.numbers.front());
    fabricationDock_->SetPartInfoText(
        QStringLiteral("部材 %1: %2 / 最大誤差 %3 mm(モデル全体)")
            .arg(static_cast<int>(selection.numbers.front()) + 1)
            .arg(methodJa)
            .arg(evaluation.maximumDeviationMm, 0, 'f', 3));
}
