//! 生成の「作り方」カード(HP-GN)。正本 fabrication mock、matrix F-13/F-14。
//!
//! 「生成」節は 現在状態 → Flat 0% → Target 100% の3枚のカードで、
//! それぞれ fabrication.freeze_state / freeze_flat / freeze_target を通す。
//! 押すたびに文書が変わり、1回の取り消しで戻ること(§34 の考え方どおり)。
//! HP-GN-03 は帯の「輪郭 Wire」(fabrication.freeze_wires)。固定で作るもの
//! (Wire/Part/両方)の設定に関わらず線だけを作ることを見る。

#include "V2SelfTest.h"

#include "V2EntityTree.h"
#include "V2FabricationDock.h"
#include "V2MainWindow.h"
#include "V2Ribbon.h"
#include "V2Viewport.h"

#include "kachakacha/app/Selection.h"
#include "kachakacha/domain/Entity.h"
#include "kachakacha/geometry/CurveSegment.h"
#include "kachakacha/io/DocumentFile.h"
#include "kachakacha/io/AtomicFile.h"
#include "kachakacha/kernel/OcctOutput.h"

#include <QString>
#include <QComboBox>
#include <QCheckBox>
#include <variant>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QByteArray>
#include <QTemporaryDir>
#include <QScopeGuard>

#include <functional>
#include <string>
#include <vector>

namespace kachakacha::v2::selftest {
namespace {

using kachakacha::v2::app::SelectAllOfKind;
using kachakacha::v2::domain::EntityKind;

//! 矩形から面を1枚作り、既定の候補(帯 = B)で製作モデルを1つ確定するところまで。
//! ArmApproxOnFreshSurface(V2SelfTestHumanPathApprox.cpp)と同じ最小手順を、
//! 別ファイルの匿名名前空間から呼べないのでここに持つ。
[[nodiscard]] bool ArmFabricationModel(V2MainWindow& window)
{
    window.RunCommand("file.new");
    if (!Explain("手で矩形を引ける", DrawRectangleByHand(window))
        || !Explain("境界を画面から拾える", ClickOnAnyCurve(window, Qt::NoModifier))) {
        return false;
    }
    window.RunCommand("surface.create");
    if (!Explain("Enterで面を確定できる", window.HandleToolKey(Qt::Key_Return, nullptr))
        || !Explain("形状ガイドができる", CountOfKind(window, EntityKind::GuideSurface) == 1)) {
        return false;
    }
    auto& viewport = window.Viewport();
    viewport.SetViewDirection(ViewDirection::Isometric);
    viewport.FitToDocument();
    viewport.SetSelection(kachakacha::v2::app::SelectionSet{});   // 選択を外して構える
    window.RunCommand("fabrication.create");
    if (!Explain("形状ガイドを画面から拾える", ClickOnAnyGuideSurface(window))
        || !Explain("Enterで近似を確定できる", window.HandleToolKey(Qt::Key_Return, nullptr))) {
        return false;
    }
    return Explain("製作モデルが1つできる", window.FabricationModelCount() == 1);
}

//! 製作モデルを1つ選び、棚を「2 部材の編集・曲げ確認」(生成の3枚がある段)へ切り替える。
[[nodiscard]] bool SelectFabricationModelAndShowGenerateStage(V2MainWindow& window)
{
    window.Viewport().SetSelection(
        SelectAllOfKind(window.Session().GetDocument().Snapshot(), EntityKind::FabricationModel));
    if (!window.Ribbon().ClickCategory(QStringLiteral("生成"))
        || !window.Ribbon().ClickTool(QStringLiteral("形状を生成"))) return false;
    window.Viewport().SetSelection({});
    window.Viewport().SetSelection(
        SelectAllOfKind(window.Session().GetDocument().Snapshot(), EntityKind::FabricationModel));
    if (!Explain("対象を選び直しても生成ツールを保持する", window.FabricationDock().ToolActive())) return false;
    return Explain("曲げ確認の段(生成のカードがある)へ切り替えられる",
        window.FabricationDock().StageIndex() == 1);
}

//! 一覧で、近似モデルの下の「生成物」の行の子の数(無ければ -1)。節の見出しの「生成物」は
//! 2 列目が「節」なので数えない(ここで見るのは近似モデルの下のほう、F-15)。
[[nodiscard]] int GeneratedRowCount(V2MainWindow& window)
{
    std::function<int(const QTreeWidgetItem*)> find;
    find = [&find](const QTreeWidgetItem* item) -> int {
        if (item == nullptr) {
            return -1;
        }
        if (item->text(0) == QStringLiteral("生成物")
            && item->text(1).endsWith(QStringLiteral("個"))) {
            return item->childCount();
        }
        for (int index = 0; index < item->childCount(); ++index) {
            if (const int count = find(item->child(index)); count >= 0) {
                return count;
            }
        }
        return -1;
    };
    const auto* tree = window.EntityTree();
    for (int index = 0; tree != nullptr && index < tree->topLevelItemCount(); ++index) {
        if (const int count = find(tree->topLevelItem(index)); count >= 0) {
            return count;
        }
    }
    return -1;
}

//! 一覧の節(「ワイヤー」など)の直下の行の数。
[[nodiscard]] int SectionRowCount(V2MainWindow& window, const QString& section)
{
    const auto* tree = window.EntityTree();
    if (tree == nullptr || tree->topLevelItemCount() == 0) {
        return -1;
    }
    const auto* root = tree->topLevelItem(0);
    for (int index = 0; index < root->childCount(); ++index) {
        if (root->child(index)->text(0) == section) {
            return root->child(index)->childCount();
        }
    }
    return -1;
}

//! HP-GN-01。生成のカードは 現在状態/Flat 0%/Target 100% の3枚で、Target 100% は
//! 固定で作るものの設定どおりに固定物を作り、近似モデルは残り、1回の取り消しで戻る。
[[nodiscard]] bool CaseGenerateCardsListStatesAndTargetFreezes(V2MainWindow& window)
{
    if (!ArmFabricationModel(window)
        || !SelectFabricationModelAndShowGenerateStage(window)) {
        return false;
    }
    auto& dock = window.FabricationDock();
    const std::vector<QString> labels = dock.GenerateCardLabels();
    const std::vector<QString> expected{
        QStringLiteral("現在状態"), QStringLiteral("Flat 0%"), QStringLiteral("Target 100%")};
    if (!Explain("生成のカードは 現在状態/Flat 0%/Target 100% の3枚", labels == expected)) {
        return false;
    }
    const int wiresBefore = CountOfKind(window, EntityKind::Wire);
    const int partsBefore = CountOfKind(window, EntityKind::Part);
    const int surfacesBefore = CountOfKind(window, EntityKind::GuideSurface);
    const int wireRowsBefore = SectionRowCount(window, QStringLiteral("ワイヤー"));
    if (!Explain("「Target 100%」のカードが見えていて押せる",
            dock.ClickGenerateCard(QStringLiteral("Target 100%")))) {
        return false;
    }
    if (!Explain("条件選択だけでは生成しない", CountOfKind(window, EntityKind::Wire) == wiresBefore)) return false;
    dock.SetPartNumbersText(QString());
    if (!dock.ClickGenerateConfirm()) return false;
    if (!Explain("空欄では生成せず対象指定を案内する",
        CountOfKind(window, EntityKind::Wire) == wiresBefore
        && window.StatusText().contains(QStringLiteral("対象部材")))) return false;
    dock.SetPartNumbersText(QStringLiteral("すべて"));
    if (!Explain("明示した全対象で確定できる", dock.ClickGenerateConfirm())) return false;
    // F-15: 作ったものは一覧の近似モデルの下の「生成物」に並び、ワイヤーの節には増えない。
    const int made = CountOfKind(window, EntityKind::Wire) - wiresBefore
        + CountOfKind(window, EntityKind::Part) - partsBefore
        + CountOfKind(window, EntityKind::GuideSurface) - surfacesBefore;
    if (!Explain((std::string("一覧の近似モデルの下の「生成物」に作ったもの(") + std::to_string(made)
                     + " 個)が並ぶ(並んだのは " + std::to_string(GeneratedRowCount(window))
                     + " 個)")
                     .c_str(),
            made > 0 && GeneratedRowCount(window) == made)
        || !Explain("生成物はワイヤーの節には増えない",
            SectionRowCount(window, QStringLiteral("ワイヤー")) == wireRowsBefore)) {
        return false;
    }
    const bool grew = CountOfKind(window, EntityKind::Wire) > wiresBefore
        || CountOfKind(window, EntityKind::Part) > partsBefore
        || CountOfKind(window, EntityKind::GuideSurface) > surfacesBefore;
    if (!Explain((std::string("固定物が増える(帯は ") + window.StatusText().toStdString() + ")")
                     .c_str(),
            grew)
        || !Explain("目標100%を固定したという帯が出る",
            window.StatusText().contains(QStringLiteral("目標形状(100%)を固定")))
        || !Explain("近似モデルは1つのまま残る", window.FabricationModelCount() == 1)) {
        return false;
    }
    window.RunCommand("edit.undo");
    return Explain("1回の取り消しで固定物が消える(線/面/部品とも元どおり、生成物の行も消える)",
        CountOfKind(window, EntityKind::Wire) == wiresBefore
            && CountOfKind(window, EntityKind::Part) == partsBefore
            && CountOfKind(window, EntityKind::GuideSurface) == surfacesBefore
            && GeneratedRowCount(window) == -1);
}

[[nodiscard]] bool CaseGenerationThickness(V2MainWindow& window)
{
    if (!ArmFabricationModel(window) || !SelectFabricationModelAndShowGenerateStage(window)) return false;
    auto& dock = window.FabricationDock();
    auto* output = window.findChild<QComboBox*>("fabricationGenerationOutput");
    auto* side = window.findChild<QComboBox*>("generationThicknessSide");
    auto* correction = window.findChild<QCheckBox*>("generationCorrectOpposite");
    if (!Explain("板厚は従来の向きが初期値で補正はオフ", output && side && correction
        && side->currentIndex() == 0 && !correction->isChecked())) return false;
    const int before = CountOfKind(window, EntityKind::Part);
    for (int mode : {0, 1, 2, 3}) {
        output->setCurrentIndex(mode);
        for (const auto& title : {QStringLiteral("現在状態"),QStringLiteral("Flat 0%"),QStringLiteral("Target 100%")}) {
            if (!dock.ClickGenerateCard(title)) return false;
            const bool active = (mode == 1 || mode == 2) && title != QStringLiteral("Flat 0%");
            if (!Explain("部品の厚みを作る場合だけ方向と補正を選べる",
                side->isVisible() == active && correction->isVisible() == active)) return false;
        }
    }
    output->setCurrentIndex(1);
    side->setCurrentIndex(2);
    correction->setChecked(true);
    dock.SetPartNumbersText(QStringLiteral("すべて"));
    if (!Explain("生成前は立体を増やさない", before == CountOfKind(window,EntityKind::Part))
        || !dock.ClickGenerateConfirm()
        || !Explain("選んだ向きで部品を生成", CountOfKind(window,EntityKind::Part)>before)) return false;
    bool found = false;
    for (const auto& f : window.Session().GetDocument().Snapshot().features) {
        if (const auto* t = std::get_if<kachakacha::v2::domain::ThickenSurfaceDefinition>(&f.definition)) {
            if (!t->correctOpposite || t->placement != static_cast<int>(
                kachakacha::v2::fabrication::ThicknessPlacement::Outside)) return false;
            found = true;
        }
    }
    window.RunCommand("edit.undo");
    return Explain("補正と向きが履歴に残り、元の近似モデルだけに戻る",
        found && CountOfKind(window,EntityKind::Part) == before && window.FabricationModelCount()==1);
}

//! HP-GN-02。「Flat 0%」のカードは線だけを作り、近似モデルは壊さずに残す。
[[nodiscard]] bool CaseFlatCardMakesWiresAndKeepsModel(V2MainWindow& window)
{
    if (!ArmFabricationModel(window)
        || !SelectFabricationModelAndShowGenerateStage(window)) {
        return false;
    }
    auto& dock = window.FabricationDock();
    const int wiresBefore = CountOfKind(window, EntityKind::Wire);
    if (!Explain("「Flat 0%」のカードが見えていて押せる",
            dock.ClickGenerateCard(QStringLiteral("Flat 0%")))) {
        return false;
    }
    if (!Explain("Flatを選んだだけでは生成しない", CountOfKind(window, EntityKind::Wire) == wiresBefore)
        || !Explain("確定で生成する", dock.ClickGenerateConfirm())) return false;
    if (!Explain("線が増える", CountOfKind(window, EntityKind::Wire) > wiresBefore)
        || !Explain("近似モデルは残る(壊さない)", window.FabricationModelCount() == 1)) {
        return false;
    }
    // 展開 0% の線は 1 回の取り消しで全部消える(線を 1 本ずつ戻していた)。
    window.RunCommand("edit.undo");
    return Explain("1回の取り消しで展開の線が全部消える",
        CountOfKind(window, EntityKind::Wire) == wiresBefore && window.FabricationModelCount() == 1);
}

//! HP-GN-03。「輪郭 Wire」(fabrication.freeze_wires)は、固定で作るものが
//! 「部品のみ」でも線だけを作る(F-14。以前は fabrication.freeze_state と
//! 同じ中身の張りぼてボタンだった)。
[[nodiscard]] bool CaseContourWiresIgnoreFreezeOutputSetting(V2MainWindow& window)
{
    using kachakacha::v2::fabrication::FreezeOutput;

    if (!ArmFabricationModel(window)
        || !SelectFabricationModelAndShowGenerateStage(window)) {
        return false;
    }
    // 固定で作るものを「部品のみ」にする(既定の「線のみ」から1回切り替え)。
    window.RunCommand("fabrication.freeze_output");
    if (!Explain("固定で作るものが部品のみになる",
            window.FreezeOutputInUse() == FreezeOutput::PartsOnly)) {
        return false;
    }
    const int wiresBefore = CountOfKind(window, EntityKind::Wire);
    const int partsBefore = CountOfKind(window, EntityKind::Part);
    window.RunCommand("fabrication.freeze_wires");
    if (!Explain("線が増える", CountOfKind(window, EntityKind::Wire) > wiresBefore)
        || !Explain("部品は増えない(固定で作るものが部品のみでも線だけを作る)",
            CountOfKind(window, EntityKind::Part) == partsBefore)
        || !Explain("固定で作るものの設定は書き換わらずに残る",
            window.FreezeOutputInUse() == FreezeOutput::PartsOnly)) {
        return false;
    }
    return Explain("近似モデルは残る(壊さない)", window.FabricationModelCount() == 1);
}

bool CaseMatchedRailsSurviveColdReopen(V2MainWindow& window)
{
    using namespace kachakacha::v2;
    using geometry::Vector3;
#include "../../../tests_v2/fixtures/tapered-paired-stations.inc"
    std::vector<base::EntityId> wires;
    for(const auto& points:pairedRails){
        std::vector<geometry::CurveSegment> curves;
        for(std::size_t i=1;i<points.size();++i){
            const auto line=geometry::CurveSegment::MakeLine(points[i-1],points[i]);
            if(!line.HasValue())return false;curves.push_back(line.Value());
        }
        const auto id=window.AddPlainWire(curves,"対応する断面",false);
        if(id.IsNil())return false;wires.push_back(id);
    }
    const auto guide=window.CreateGuideSurfaceFromWires(wires,"対応する断面からの面");
    if(!Explain("the generated face keeps the station correspondence",!guide.IsNil()))return false;
    const auto key=guide.ToString();const auto found=window.guideShapes_.find(key);
    if(found==window.guideShapes_.end())return false;
    const auto before=kernel::CaptureOutputShape(found->second);
    if(!Explain("generated native geometry passes validity before saving",before.HasValue()))return false;
    io::DocumentFile file;file.snapshot=window.Session().GetDocument().Snapshot();
    const auto archive=io::SaveDocument(file);QTemporaryDir folder;
    const auto path=folder.filePath("paired-generated.kcd2");
    if(!archive.HasValue()||!io::WriteFileAtomically(path.toStdString(),archive.Value()).HasValue())return false;
    const auto previous=qgetenv("KACHACAD_DOCUMENT_CACHE_DIR");
    qputenv("KACHACAD_DOCUMENT_CACHE_DIR",folder.filePath("empty-cache").toUtf8());
    const auto restore=qScopeGuard([&]{if(previous.isNull())qunsetenv("KACHACAD_DOCUMENT_CACHE_DIR");
        else qputenv("KACHACAD_DOCUMENT_CACHE_DIR",previous);});
    window.RunCommand("file.new");
    if(!Explain("cold rebuild of the saved face succeeds",window.OpenDocumentFile(path)))return false;
    const auto rebuilt=window.guideShapes_.find(key);if(rebuilt==window.guideShapes_.end())return false;
    const auto after=kernel::CaptureOutputShape(rebuilt->second);
    return Explain("cold rebuild preserves native curves, orientation and topology",after.HasValue()
        &&after.Value()==before.Value()&&CountOfKind(window,EntityKind::GuideSurface)==1);
}

} // namespace

std::vector<SelfTestCase> GenerateCases()
{
    return {
        {"HP-GN-04 corresponding generated rails survive cold rebuild",CaseMatchedRailsSurviveColdReopen},
        {"HP-GN-01 生成の作り方カードは 現在/Flat/Target で、Target 100% は固定物を作る",
            CaseGenerateCardsListStatesAndTargetFreezes},
        {"HP-GN-05 生成する部品の板厚方向と補正を選び、履歴を取り消せる", CaseGenerationThickness},
        {"HP-GN-02 Flat 0% は線を作り、近似モデルは残り、1回の取り消しで線が全部消える",
            CaseFlatCardMakesWiresAndKeepsModel},
        {"HP-GN-03 輪郭 Wire は固定で作るものが部品でも線だけを作る",
            CaseContourWiresIgnoreFreezeOutputSetting},
    };
}

} // namespace kachakacha::v2::selftest
