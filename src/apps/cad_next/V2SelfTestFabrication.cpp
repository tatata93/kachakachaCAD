//! 近似(製作モデル)と曲げ状態のケース(工程3)。
//!
//! 曲がった面を近似モデルにし、曲げ具合を変え、固定して工程2へ戻し、
//! 曲面へ落とした窓が型紙へ届くところまでを、画面の道で確かめる。
//! V2SelfTestModeling.cpp から分けたのは、ファイルの長さの門(1500行)を守るため。

#include "V2SelfTest.h"

#include "V2FabricationDock.h"
#include "V2FabricationMaterial.h"
#include "V2FabricationSources.h"
#include "V2MainWindow.h"
#include "V2ParameterDock.h"
#include "V2ProjectionTool.h"

#include "kachakacha/app/CommandParameters.h"
#include "kachakacha/app/FabricationEvaluate.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctSurfaceRegion.h"
#include "kachakacha/geometry/WireEdit.h"
#include "kachakacha/app/Selection.h"
#include "kachakacha/app/ShelfLayout.h"
#include "kachakacha/io/AtomicFile.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctSolidExport.h"
#include "kachakacha/kernel/OcctTessellate.h"
#include "kachakacha/kernel/OcctThicken.h"
#include "kachakacha/modeling/MeshPick.h"

#include <filesystem>
#include <system_error>

#include <QCoreApplication>
#include <QFile>
#include <QIODevice>
#include <QPointF>
#include <QTemporaryDir>
#include <QString>
#include <QLabel>
#include <QWidget>
#include <QScopeGuard>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace kachakacha::v2::selftest {

[[nodiscard]] bool MakeCurvedGuideSurface(V2MainWindow& window)
{
    auto& viewport = window.Viewport();
    viewport.SetViewDirection(ViewDirection::Top);
    viewport.SetVisibleWidthMm(200.0);
    window.SelectTool(kachakacha::v2::modeling::DrawingTool::Arc);
    viewport.ClickAt(QPointF(viewport.width() * 0.30, viewport.height() * 0.60));
    viewport.ClickAt(QPointF(viewport.width() * 0.50, viewport.height() * 0.35));
    viewport.ClickAt(QPointF(viewport.width() * 0.70, viewport.height() * 0.60));
    // 30mm 離した平面を作って、同じ円弧をもう1本引く。
    window.SelectTool(kachakacha::v2::modeling::DrawingTool::Select);
    viewport.SetSelection(kachakacha::v2::app::SelectAllOfKind(
        window.Session().GetDocument().Snapshot(),
        kachakacha::v2::domain::EntityKind::WorkPlane));
    if (viewport.Selection().entityIds.empty()) {
        window.RunCommand("workplane.create");
        viewport.SetSelection(kachakacha::v2::app::SelectAllOfKind(
            window.Session().GetDocument().Snapshot(),
            kachakacha::v2::domain::EntityKind::WorkPlane));
    }
    window.SetWorkPlaneChooser([](const WorkPlaneChoice&,
                                   const kachakacha::v2::app::WorkPlaneFacts&) {
        WorkPlaneChoice choice;
        choice.method = kachakacha::v2::modeling::WorkPlaneMethod::OffsetFromPlane;
        choice.offsetMm = 30.0;
        return std::optional<WorkPlaneChoice>(choice);
    });
    window.RunCommand("workplane.create");
    if (!Explain((std::string("離した平面が作れる(") + window.StatusText().toStdString()
                     + ")").c_str(),
            window.StatusText().contains(QStringLiteral("作業面1")))) {
        return false;
    }
    // 2本目は吸着を止めて引く。上から見ると1本目と同じ場所なので、
    // 止めないと1本目の端点へ吸着して z=0 へ落ち、同じ円弧が2本になる。
    // 人が引くときも Ctrl を押して同じことをする。
    window.SelectTool(kachakacha::v2::modeling::DrawingTool::Arc);
    viewport.SetSnapSuppressed(true);
    viewport.ClickAt(QPointF(viewport.width() * 0.30, viewport.height() * 0.60));
    viewport.ClickAt(QPointF(viewport.width() * 0.50, viewport.height() * 0.35));
    viewport.ClickAt(QPointF(viewport.width() * 0.70, viewport.height() * 0.60));
    viewport.SetSnapSuppressed(false);
    window.SelectTool(kachakacha::v2::modeling::DrawingTool::Select);
    viewport.SetSelection(kachakacha::v2::app::SelectAllOfKind(
        window.Session().GetDocument().Snapshot(),
        kachakacha::v2::domain::EntityKind::Wire));
    if (!Explain((std::string("円弧が2本ある(実際は ")
                     + std::to_string(viewport.Selection().entityIds.size()) + ")").c_str(),
            viewport.Selection().entityIds.size() == 2)) {
        return false;
    }
    window.CreateGuideSurfaceFromSelection();
    if (!Explain((std::string("曲がった面ができる(") + window.StatusText().toStdString()
                     + ")").c_str(),
            window.StatusText().contains(QStringLiteral("面を作りました")))) {
        return false;
    }
    viewport.SetSelection(kachakacha::v2::app::SelectAllOfKind(
        window.Session().GetDocument().Snapshot(),
        kachakacha::v2::domain::EntityKind::GuideSurface));
    return true;
}

[[nodiscard]] bool CaseFabricationModelIsInTheDocument(V2MainWindow& window)
{
    // 近似モデルは文書のもの。作ると一覧に出て、保存して開き直しても戻る。
    // これまでは画面の配列にあるだけで、保存すると消えていた。
    if (!MakeCurvedGuideSurface(window)) {
        return false;
    }
    window.RunCommand("fabrication.create");   // 一度目は構えて下見
    window.RunCommand("fabrication.create");   // 二度目で確定
    if (!Explain((std::string("近似モデルができる(") + window.StatusText().toStdString()
                     + ")").c_str(),
            window.FabricationModelCount() == 1)) {
        return false;
    }
    int models = 0;
    for (const auto& entity : window.Session().GetDocument().Snapshot().entities) {
        if (entity.kind == kachakacha::v2::domain::EntityKind::FabricationModel) {
            ++models;
        }
    }
    if (!Explain("文書に近似モデルがある", models == 1)) {
        return false;
    }
    {
        QTemporaryDir traceDirectory;
        if (!traceDirectory.isValid()) return false;
        const auto previousTrace = qgetenv("KACHACAD_OPEN_TRACE_DIR");
        const auto restoreTrace = qScopeGuard([&] {
            if (previousTrace.isNull()) qunsetenv("KACHACAD_OPEN_TRACE_DIR");
            else qputenv("KACHACAD_OPEN_TRACE_DIR", previousTrace);
        });
        if (!qputenv("KACHACAD_OPEN_TRACE_DIR", traceDirectory.path().toUtf8())) return false;
        const auto nativeShapeCount = window.KernelShapeCount();
        const auto panelCount = window.FabricationPanelCount();
        window.RunCommand("edit.undo");
        if (!Explain("近似だけを取り消し、元の面を保持する", window.FabricationModelCount() == 0
                && window.FabricationPanelCount() == 0 && window.KernelShapeCount() == nativeShapeCount)) return false;
        window.RunCommand("edit.redo");
        if (!Explain("近似をやり直し、元の面を保持する", window.FabricationModelCount() == 1
                && panelCount > 0 && window.FabricationPanelCount() == panelCount
                && window.KernelShapeCount() == nativeShapeCount)) return false;
        QFile trace(traceDirectory.filePath(QStringLiteral("load-%1.jsonl").arg(QCoreApplication::applicationPid())));
        if (!Explain("近似だけを戻すときは他の形を再構築しない", !trace.exists()
                || (trace.open(QIODevice::ReadOnly) && !trace.readAll().contains("\"scope\":\"rebuild\"")))) return false;
    }
    const std::string path = kachakacha::v2::io::FromPath(
        std::filesystem::temp_directory_path() / "kacha_selftest_fabrication.kcd2");
    std::error_code code;
    std::filesystem::remove(kachakacha::v2::io::MakePath(path), code);
    window.SetPathChooser([&path](bool) { return QString::fromStdString(path); });
    window.RunCommand("file.save_as");
    if (!Explain("保存できる", window.StatusText().contains(QStringLiteral("保存しました")))) {
        return false;
    }
    window.RunCommand("file.new");
    if (!Explain("新しい文書では消える", window.FabricationModelCount() == 0)) {
        return false;
    }
    const bool opened = window.OpenDocumentFile(QString::fromStdString(path));
    std::filesystem::remove(kachakacha::v2::io::MakePath(path), code);
    if (!Explain("開き直せる", opened)) {
        return false;
    }
    return Explain((std::string("近似モデルが作り直される(") + window.StatusText().toStdString()
                       + ")").c_str(),
        window.FabricationModelCount() == 1);
}

[[nodiscard]] bool CaseAssemblyPercentActuallyBends(V2MainWindow& window)
{
    // 組立率を変えると、形が本当に動く。これまでは数字が変わるだけだった。
    if (!MakeCurvedGuideSurface(window)) {
        return false;
    }
    window.RunCommand("fabrication.create");   // 一度目は構えて下見
    window.RunCommand("fabrication.create");   // 二度目で確定
    if (!Explain("近似モデルができる", window.FabricationModelCount() == 1)) {
        return false;
    }
    auto& viewport = window.Viewport();
    if (!Explain((std::string("曲げ状態の姿勢が画面に出る(レール ")
                     + std::to_string(viewport.FoldPreviewRailCount()) + " 本)").c_str(),
            viewport.FoldPreviewRailCount() >= 2)) {
        return false;
    }
    const std::uint64_t revision = window.Session().GetDocument().Revision();
    window.SetAssemblyChooser([](double) { return std::optional<double>(0.0); });
    window.RunCommand("fabrication.set_assembly");
    if (!Explain((std::string("組立率が文書に入る(") + window.StatusText().toStdString()
                     + ")").c_str(),
            window.Session().GetDocument().Revision() != revision
                && window.StatusText().contains(QStringLiteral("0%")))) {
        return false;
    }
    // 部材ごとの曲げ(V1 の part_model_part_assembly)。1 番だけ 100% に戻す。
    auto& dock = window.FabricationDock();
    dock.SetAssemblyPercent(100.0);
    dock.SetPartNumbersText(QStringLiteral("1"));
    dock.PressApplyAssembly();
    const auto* entity = window.Session().GetDocument().FindEntity(
        window.CurrentFabricationModel());
    const auto* feature = entity == nullptr
        ? nullptr
        : window.Session().GetDocument().FindFeature(entity->createdBy);
    const auto* definition = feature == nullptr
        ? nullptr
        : std::get_if<kachakacha::v2::domain::CreateFabricationModelDefinition>(
              &feature->definition);
    if (!Explain((std::string("1 番だけ曲げが変わる(") + window.StatusText().toStdString()
                     + ")").c_str(),
            definition != nullptr && !definition->bandProgress.empty()
                && std::abs(definition->bandProgress.front() - 1.0) < 1.0e-9
                && std::abs(definition->bandProgress.back()) < 1.0e-9)) {
        return false;
    }
    // 無い番号は断る。文書は変わらない。
    const auto before = window.Session().GetDocument().Revision();
    dock.SetPartNumbersText(QStringLiteral("999"));
    dock.PressApplyAssembly();
    if (!Explain((std::string("無い部材番号は断る(") + window.StatusText().toStdString()
                     + ")").c_str(),
            window.Session().GetDocument().Revision() == before
                && window.StatusText().contains(QStringLiteral("UI-F006")))) {
        return false;
    }
    dock.SetPartNumbersText(QString());
    // 元に戻せる。文書の作り方を書き換えているからである。
    window.RunCommand("edit.undo");
    window.RunCommand("edit.undo");
    return Explain("元に戻せる", window.Session().GetDocument().Revision() == revision);
}

[[nodiscard]] bool CaseFabricationMethodCanBeSwitched(V2MainWindow& window)
{
    // V1 方式と V2 方式を切り替えられる。既定は V1 方式(帯)。
    if (!Explain("既定は帯近似",
            window.FabricationMethodInUse()
                == kachakacha::v2::app::FabricationMethod::BandApproximation)) {
        return false;
    }
    window.RunCommand("fabrication.set_method");
    if (!Explain((std::string("切り替わる(") + window.StatusText().toStdString() + ")").c_str(),
            window.FabricationMethodInUse()
                == kachakacha::v2::app::FabricationMethod::ClassifyFaces)) {
        return false;
    }
    window.RunCommand("fabrication.set_method");
    return Explain("戻る",
        window.FabricationMethodInUse()
            == kachakacha::v2::app::FabricationMethod::BandApproximation);
}

[[nodiscard]] bool CaseWindowProjectedOntoCurvedSurfaceOpensInBands(V2MainWindow& window)
{
    // 曲がった面に窓を開ける道。前面(ZX 面)に描いた四角を、面へ落として開口にする。
    // 落ちた線は帯の型紙へ切り出される(またぐなら、またぐ全ての帯へ)。
    if (!MakeCurvedGuideSurface(window)) {
        return false;
    }
    window.RunCommand("fabrication.create");   // 一度目は構えて下見
    window.RunCommand("fabrication.create");   // 二度目で確定
    if (!Explain("近似モデルができる", window.FabricationModelCount() == 1)) {
        return false;
    }
    // 前から見る面(ZX)を作って、その上に四角を描く。
    window.SetWorkPlaneChooser([](const WorkPlaneChoice&,
                                   const kachakacha::v2::app::WorkPlaneFacts&) {
        WorkPlaneChoice choice;
        choice.method = kachakacha::v2::modeling::WorkPlaneMethod::Standard;
        choice.standard = kachakacha::v2::modeling::StandardPlaneKind::ZX;
        return std::optional<WorkPlaneChoice>(choice);
    });
    window.Viewport().SetSelection(kachakacha::v2::app::SelectionSet{});
    window.RunCommand("workplane.create");
    auto& viewport = window.Viewport();
    viewport.SetViewDirection(ViewDirection::Front);
    viewport.SetVisibleWidthMm(200.0);
    const int wiresBefore = static_cast<int>(kachakacha::v2::app::SelectAllOfKind(
        window.Session().GetDocument().Snapshot(), kachakacha::v2::domain::EntityKind::Wire)
                                                 .entityIds.size());
    // 画面の縦横比は環境で違う(窓のある PC では縦長)。mm で指して画面の点に直す。
    // 壁は z = 0..30 なので、四角は z = 8..20、x = ±8 に置く。
    const double heightMm = 200.0 * viewport.height() / std::max(1, viewport.width());
    const auto at = [&](double xMm, double zMm) {
        return QPointF(viewport.width() * (0.5 + xMm / 200.0),
            viewport.height() * (0.5 - zMm / heightMm));
    };
    window.SelectTool(kachakacha::v2::modeling::DrawingTool::Rectangle);
    viewport.ClickAt(at(-8.0, 8.0));
    viewport.HoverAt(at(8.0, 20.0));
    viewport.ClickAt(at(8.0, 20.0));
    window.SelectTool(kachakacha::v2::modeling::DrawingTool::Select);
    const auto wires = kachakacha::v2::app::SelectAllOfKind(
        window.Session().GetDocument().Snapshot(), kachakacha::v2::domain::EntityKind::Wire);
    if (!Explain((std::string("四角が描ける(") + window.StatusText().toStdString() + ")")
                     .c_str(),
            static_cast<int>(wires.entityIds.size()) == wiresBefore + 1)) {
        return false;
    }
    // 四角と面を選んで、曲面へ投影。
    kachakacha::v2::app::SelectionSet both;
    both.entityIds.push_back(wires.entityIds.back());
    for (const auto& id : kachakacha::v2::app::SelectAllOfKind(
             window.Session().GetDocument().Snapshot(),
             kachakacha::v2::domain::EntityKind::GuideSurface)
             .entityIds) {
        both.entityIds.push_back(id);
    }
    viewport.SetSelection(both);
    if (!Explain("曲面へ投影が押せる", window.CommandEnabled("wire.project_surface", nullptr))) {
        return false;
    }
    window.RunCommand("wire.project_surface");
    auto* projection = dynamic_cast<V2ProjectionTool*>(window.findChild<QWidget*>("projectionPanel"));
    if (!Explain("PROJ legacy window has projection panel",projection!=nullptr)) return false;
    if (!projection->Preview()) {
        auto* status=projection->findChild<QLabel*>("projectionStatus");
        return Explain((std::string("PROJ legacy preview: ")+(status?status->text().toStdString():"missing status")).c_str(),false);
    }
    if (!Explain("PROJ legacy projection commits",projection->Commit())) return false;
    if (!window.StatusText().contains(QStringLiteral("面へ落とし"))) {
        // 落ちないときは、四角と面がどこにあるかを出す。PC でしか出ない失敗を推測で直さないため。
        std::string where = "四角:";
        for (const auto& curve : window.Session().Scene().curves) {
            if (curve.entityId == wires.entityIds.back()) {
                const auto p = curve.segment.StartPoint();
                where += " (" + std::to_string(p.x) + "," + std::to_string(p.y) + ","
                    + std::to_string(p.z) + ")";
            }
        }
        where += " 画面 " + std::to_string(viewport.width()) + "x"
            + std::to_string(viewport.height());
        return Explain((std::string("面へ落ちる(") + window.StatusText().toStdString() + " "
                           + where + ")").c_str(),
            false);
    }
    // 落ちた線を開口にする。
    const auto after = kachakacha::v2::app::SelectAllOfKind(
        window.Session().GetDocument().Snapshot(), kachakacha::v2::domain::EntityKind::Wire);
    kachakacha::v2::app::SelectionSet projected;
    projected.entityIds.push_back(after.entityIds.back());
    viewport.SetSelection(projected);
    window.RunCommand("fabrication.assign_role");
    if (!Explain((std::string("開口になる(") + window.StatusText().toStdString() + ")").c_str(),
            window.StatusText().contains(QStringLiteral("開口を 1 つ")))) {
        return false;
    }
    return Explain((std::string("帯の型紙に窓の取り分がある(")
                       + std::to_string(window.FabricationOpeningCount()) + ")").c_str(),
        window.FabricationOpeningCount() >= 1);
}

[[nodiscard]] bool CaseFreezeAtBendStateMakesWiresSurfaceAndPart(V2MainWindow& window)
{
    // 工程3 → 工程2 へ戻る道。いまの曲げ状態(50%)で固定すると、
    // 線・面・部品が普通のものとして文書に入り、その部品を STEP で出せる。
    if (!MakeCurvedGuideSurface(window)) {
        return false;
    }
    window.RunCommand("fabrication.create");   // 一度目は構えて下見
    window.RunCommand("fabrication.create");   // 二度目で確定
    if (!Explain("近似モデルができる", window.FabricationModelCount() == 1)) {
        return false;
    }
    window.SetAssemblyChooser([](double) { return std::optional<double>(50.0); });
    window.RunCommand("fabrication.set_assembly");
    if (!Explain("50% にできる", window.StatusText().contains(QStringLiteral("50%")))) {
        return false;
    }
    // 作るものを「両方」にする(ワイヤーのみ → 部品のみ → 両方)。
    window.RunCommand("fabrication.freeze_output");
    window.RunCommand("fabrication.freeze_output");
    if (!Explain("両方を作る指定にできる",
            window.FreezeOutputInUse() == kachakacha::v2::fabrication::FreezeOutput::Both)) {
        return false;
    }
    const auto countKind = [&window](kachakacha::v2::domain::EntityKind kind) {
        int count = 0;
        for (const auto& entity : window.Session().GetDocument().Snapshot().entities) {
            if (entity.kind == kind
                && entity.visibility == kachakacha::v2::domain::Visibility::Visible) {
                ++count;
            }
        }
        return count;
    };
    const int wiresBefore = countKind(kachakacha::v2::domain::EntityKind::Wire);
    const int surfacesBefore = countKind(kachakacha::v2::domain::EntityKind::GuideSurface);
    const int partsBefore = CountOfKind(window, kachakacha::v2::domain::EntityKind::Part);
    window.RunCommand("fabrication.freeze_state");
    const QString status = window.StatusText();
    if (!Explain((std::string("固定できる(") + status.toStdString() + ")").c_str(),
            status.contains(QStringLiteral("現在状態を固定(")))) {
        return false;
    }
    if (!Explain("線が増える", countKind(kachakacha::v2::domain::EntityKind::Wire) > wiresBefore)) {
        return false;
    }
    if (!Explain("面が増える",
            countKind(kachakacha::v2::domain::EntityKind::GuideSurface) > surfacesBefore)) {
        return false;
    }
    if (!Explain((std::string("部品が増える(") + std::to_string(partsBefore) + " → "
                     + std::to_string(CountOfKind(window, kachakacha::v2::domain::EntityKind::Part)) + ")").c_str(),
            CountOfKind(window, kachakacha::v2::domain::EntityKind::Part) > partsBefore)) {
        return false;
    }
    // 固定した名前に曲げ状態が入る(V1 と同じ:「(組立 50%)」)。
    bool named = false;
    for (const auto& entity : window.Session().GetDocument().Snapshot().entities) {
        if (entity.displayName.find("50%") != std::string::npos) {
            named = true;
        }
    }
    if (!Explain("名前に曲げ状態が入る", named)) {
        return false;
    }
    window.Viewport().SetSelection(kachakacha::v2::app::SelectAllOfKind(
        window.Session().GetDocument().Snapshot(),
        kachakacha::v2::domain::EntityKind::Part));
    return Explain("固定した部品を STEP で出せる", window.CanExportSelectedParts());
}

[[nodiscard]] bool CaseFabricationDockHoldsOptionsAndMirrorsParameters(V2MainWindow& window)
{
    // 製作の棚(V1 の近似モデル画面を 1 枚に)。方式・分割軸・境界・上限は棚の欄。
    auto& dock = window.FabricationDock();
    dock.FocusCommand("fabrication.edit_part");
    if (!Explain("部材編集の設定へ切り替えられる", dock.StageIndex() == 1)) {
        return false;
    }
    dock.FocusCommand("fabrication.create");
    dock.SetSplitAxisIndex(4);   // V 方向(欄の並びは 縦 / 横 / 自動 / U / V)
    dock.SetAutomaticBoundaries(false);
    dock.SetManualBoundariesText(QStringLiteral("0.25, 0.5"));
    dock.SetMaximumPartCount(20);
    const auto& choice = window.FabricationChoice();
    if (!Explain((std::string("欄が次に作る作り方に入る(軸 ") + std::to_string(choice.splitAxis)
                     + ", 境界 " + std::to_string(choice.manualBoundaries.size()) + ", 上限 "
                     + std::to_string(choice.maximumPartCount) + ")").c_str(),
            choice.splitAxis == 1 && !choice.automaticBoundaries
                && choice.manualBoundaries.size() == 2 && choice.maximumPartCount == 20)) {
        return false;
    }
    // 読めない境界は理由が棚に出て、前の値のまま。
    dock.SetManualBoundariesText(QStringLiteral("0.25, abc"));
    if (!Explain((std::string("読めない境界は断る(") + dock.MessageText().toStdString() + ")").c_str(),
            dock.MessageText().contains(QStringLiteral("UI-F001"))
                && window.FabricationChoice().manualBoundaries.size() == 2)) {
        return false;
    }
    // 方式の切替(命令)は棚の方式に映る。固定の種類も同じ。
    window.RunCommand("fabrication.set_method");
    if (!Explain("方式が棚に映る",
            dock.Choice().method == kachakacha::v2::app::FabricationMethod::ClassifyFaces)) {
        return false;
    }
    window.RunCommand("fabrication.freeze_output");
    if (!Explain("固定の種類が棚に映る",
            dock.FreezeOutputChoice() == kachakacha::v2::fabrication::FreezeOutput::PartsOnly)) {
        return false;
    }
    // 板厚は数の棚と同じ値。数の棚で打つと棚に映る。
    if (!Explain("板厚を入れられる",
            window.ParameterDock().Apply(kachakacha::v2::app::ParameterId::ExtrudeDistance,
                QStringLiteral("0.3")))) {
        return false;
    }
    dock.SetSplitAxisIndex(0);   // 縦に戻す(既定)
    // 棚のボタンは台帳の命令を通す。選ばずに押すと理由が出る。
    window.Viewport().SetSelection(kachakacha::v2::app::SelectionSet{});
    dock.PressRun("fabrication.create");
    return Explain((std::string("選ばずに押すと理由が出る(") + window.StatusText().toStdString()
                       + ")").c_str(),
        !window.StatusText().isEmpty() && window.FabricationModelCount() == 0);
}

[[nodiscard]] bool CaseFabricationDockRangeAndMaterial(V2MainWindow& window)
{
    // 範囲(V1 の plate_range)と材料・積層(plate の材料、plate_laminate)。
    auto& dock = window.FabricationDock();
    dock.SetRange(0.2, 0.8, 0.0, 1.0);
    if (!Explain((std::string("範囲が次に作る作り方に入る(u ")
                     + std::to_string(window.FabricationChoice().rangeUMin) + "〜"
                     + std::to_string(window.FabricationChoice().rangeUMax) + ")").c_str(),
            std::abs(window.FabricationChoice().rangeUMin - 0.2) < 1e-9
                && std::abs(window.FabricationChoice().rangeUMax - 0.8) < 1e-9)) {
        return false;
    }
    dock.SetRange(0.9, 0.8, 0.0, 1.0);
    if (!Explain((std::string("壊れた範囲は断る(") + dock.MessageText().toStdString() + ")").c_str(),
            dock.MessageText().contains(QStringLiteral("UI-F005"))
                && std::abs(window.FabricationChoice().rangeUMin - 0.2) < 1e-9)) {
        return false;
    }
    dock.SetRange(0.0, 1.0, 0.0, 1.0);
    // 材料は形状ガイドに付く。線を選んで当てても付かない。
    if (!MakeCurvedGuideSurface(window)) {
        return false;
    }
    window.Viewport().SetSelection(kachakacha::v2::app::SelectAllOfKind(
        window.Session().GetDocument().Snapshot(), kachakacha::v2::domain::EntityKind::Wire));
    dock.SetMaterial(QStringLiteral("プラ板"), 2);
    dock.PressApplyMaterial();
    if (!Explain((std::string("線には付かない(") + window.StatusText().toStdString() + ")").c_str(),
            window.StatusText().contains(QStringLiteral("選んでから")))) {
        return false;
    }
    const auto surfaces = kachakacha::v2::app::SelectAllOfKind(
        window.Session().GetDocument().Snapshot(),
        kachakacha::v2::domain::EntityKind::GuideSurface);
    if (!Explain("形状ガイドがある", !surfaces.entityIds.empty())) {
        return false;
    }
    window.Viewport().SetSelection(surfaces);
    dock.PressApplyMaterial();
    const auto* entity = window.Session().GetDocument().FindEntity(surfaces.entityIds.front());
    if (!Explain((std::string("材料と積層が付く(") + window.StatusText().toStdString() + ")").c_str(),
            entity != nullptr && entity->manufacturing.has_value()
                && entity->manufacturing->materialName == "プラ板"
                && entity->manufacturing->layerCount == 2)) {
        return false;
    }
    window.RunCommand("edit.undo");
    entity = window.Session().GetDocument().FindEntity(surfaces.entityIds.front());
    return Explain("戻すと外れる", entity != nullptr && !entity->manufacturing.has_value());
}

[[nodiscard]] bool CaseWrapProjectionStartsWithOneSurface(V2MainWindow& window)
{
    // 回り込み投影(V1 の「複数の面へ回り込み投影」)。面が1枚なら「曲面へ投影」の側。
    window.RunCommand("file.new");
    if (!MakeCurvedGuideSurface(window)) {
        return false;
    }
    auto& viewport = window.Viewport();
    // 面の手前に線を1本引く。落とす向きは作業平面の法線。
    window.SelectTool(kachakacha::v2::modeling::DrawingTool::Line);
    viewport.ClickAt(QPointF(viewport.width() * 0.35, viewport.height() * 0.50));
    viewport.ClickAt(QPointF(viewport.width() * 0.65, viewport.height() * 0.50));
    window.SelectTool(kachakacha::v2::modeling::DrawingTool::Select);
    const auto wires = kachakacha::v2::app::SelectAllOfKind(
        window.Session().GetDocument().Snapshot(),
        kachakacha::v2::domain::EntityKind::Wire);
    const auto surfaces = kachakacha::v2::app::SelectAllOfKind(
        window.Session().GetDocument().Snapshot(),
        kachakacha::v2::domain::EntityKind::GuideSurface);
    if (!Explain("線と面がある", !wires.entityIds.empty() && !surfaces.entityIds.empty())) {
        return false;
    }
    // 面1枚と線を選んで押す。専用ツールに取り込み、確定前は文書を変えない。
    kachakacha::v2::app::SelectionSet one;
    one.entityIds.push_back(wires.entityIds.back());
    one.entityIds.push_back(surfaces.entityIds.front());
    viewport.SetSelection(one);
    const auto before = window.Session().GetDocument().Revision();
    window.RunCommand("wire.wrap_project");
    auto* tool=dynamic_cast<V2ProjectionTool*>(window.findChild<QWidget*>("projectionPanel"));
    return Explain("PROJ winding starts with one surface, without committing",
        tool&&tool->WireCount()==1&&tool->TargetCount()==1&&window.Session().GetDocument().Revision()==before);
}

//! HP-FB-05。メニューの「組立状態」は窓を出さず、右の棚の組立率の欄へ案内する。
//! 打っただけでは文書は変わらず、「当てる」で初めて入る(棚と窓で別々の値を持たない)。
[[nodiscard]] bool CaseSetAssemblyGoesToTheShelfNotADialog(V2MainWindow& window)
{
    using kachakacha::v2::app::Shelf;
    if (!MakeCurvedGuideSurface(window)) {
        return false;
    }
    window.RunCommand("fabrication.create");
    window.RunCommand("fabrication.create");
    if (!Explain("近似モデルができる", window.FabricationModelCount() == 1)) {
        return false;
    }
    // 自己試験の差し替え口を外し、本番と同じ道(窓なし)を通す。
    window.SetAssemblyChooser(nullptr);
    const std::uint64_t revision = window.Session().GetDocument().Revision();
    window.RunCommand("fabrication.set_assembly");
    auto& dock = window.FabricationDock();
    if (!Explain("製作の棚の 2 段目(曲げ)が前に出る",
            window.ShelfShown(Shelf::Fabrication) && dock.StageIndex() == 1)) {
        return false;
    }
    if (!Explain((std::string("案内が「当てる」を指す(") + window.StatusText().toStdString()
                     + ")").c_str(),
            window.StatusText().contains(QStringLiteral("当てる")))) {
        return false;
    }
    if (!Explain("案内しただけでは文書は変わらない",
            window.Session().GetDocument().Revision() == revision)) {
        return false;
    }
    dock.TypeAssemblyPercent(50.0);
    dock.PressApplyAssembly();
    return Explain("棚の「当てる」で文書に入る",
        window.Session().GetDocument().Revision() != revision);
}

bool CaseMaterialSupportStraightRuns(V2MainWindow& window)
{
    using namespace kachakacha::v2;
    using geometry::Vector3;
    const auto tolerance=window.Session().GetDocument().Snapshot().settings.tolerance;
    for(const bool bent:{false,true}){
        const auto point=[&](double x,double y){return Vector3{x,y,bent?std::max(0.,x-5)*.2:0};};
        std::vector<std::vector<Vector3>> rails(2),loops(1);
        for(int i=0;i<=100;++i)for(int row=0;row<2;++row)rails[row].push_back(point(i*.1,row*10));
        loops[0]=rails[0];loops[0].insert(loops[0].end(),rails[1].rbegin(),rails[1].rend());
        loops.push_back({point(2,2),point(3,2),point(3,4),point(2,4)});
        loops.push_back({point(6,6),point(8,6),point(8,8),point(6,8)});
        const auto originalRails=rails,originalLoops=loops;
        const auto made=V2BuildMaterialSurface(rails,loops,tolerance,.001,{0,0,1});
        if(!Explain("dense flat runs with two holes make a material surface",made.HasValue()))return false;
        std::vector<modeling::KernelShapeHandle> owned{made.Value().handle};
        const auto release=qScopeGuard([&]{for(const auto h:owned)kernel::ReleaseShape(h);});
        const auto mesh=kernel::BuildShapeMesh(made.Value().handle);
        if(!mesh.HasValue())return false;
        const auto hit=[&](const modeling::ShapeMesh& shape,double x,double y){
            for(const auto& triangle:shape.triangles)if(modeling::RayHitsTriangle({x,y,10},{0,0,-1},triangle))return true;
            return false;
        };
        if(!Explain("compaction preserves both holes and the material between them",!hit(mesh.Value(),2.5,3)
            &&!hit(mesh.Value(),7,7)&&hit(mesh.Value(),4,5)&&hit(mesh.Value(),9,5)
            &&rails==originalRails&&loops==originalLoops))return false;
        const auto frame=kernel::OutputSurfaceFrame(made.Value().handle,point(9,5));
        const auto expected=geometry::Normalized(Vector3{bent?-.2:0,0,1});
        if(!Explain("the real bend retains its surface normal",frame.HasValue()
            &&geometry::Dot(frame.Value().normal,expected)>1-1e-10))return false;
        const auto solid=kernel::ThickenSurface(made.Value().handle,.5,fabrication::ThicknessPlacement::Inside,tolerance);
        if(!Explain("compacted material supports still thicken",solid.HasValue()))return false;
        owned.push_back(solid.Value().handle);
        const auto checked=kernel::CheckSolidForExport(solid.Value().handle,tolerance.modelLinearMm);
        const auto shown=kernel::BuildShapeMesh(solid.Value().handle);
        Note(QStringLiteral("material support bent=%1 valid=%2 volume=%3 faces=%4 hole1=%5 hole2=%6 body=%7")
            .arg(bent).arg(checked.HasValue()&&checked.Value().Ok()).arg(checked.HasValue()?checked.Value().volumeMm3:0)
            .arg(shown.HasValue()?shown.Value().faceCount:0).arg(shown.HasValue()&&hit(shown.Value(),2.5,3))
            .arg(shown.HasValue()&&hit(shown.Value(),7,7)).arg(shown.HasValue()&&hit(shown.Value(),4,5)).toUtf8().constData());
        if(!Explain("solid remains closed with positive volume and no dense straight-run face splitting",checked.HasValue()
            &&checked.Value().Ok()&&checked.Value().volumeMm3>0&&shown.HasValue()
            &&shown.Value().faceCount<40&&!hit(shown.Value(),2.5,3)&&!hit(shown.Value(),7,7)
            &&hit(shown.Value(),4,5)))return false;
        if(!bent&&!Explain("two cutouts and 0.5 mm thickness give the analytic volume 47 mm3",
            std::abs(checked.Value().volumeMm3-47)<1e-8))return false;
        const auto bytes=kernel::CaptureOutputShape(solid.Value().handle);
        if(!bytes.HasValue())return false;
        const auto restored=kernel::RestoreOutputShape(bytes.Value());
        if(!restored.HasValue())return false;owned.push_back(restored.Value());
        const auto again=kernel::CheckSolidForExport(restored.Value(),tolerance.modelLinearMm);
        if(!Explain("native round trip preserves compacted solid volume",again.HasValue()&&again.Value().Ok()
            &&std::abs(again.Value().volumeMm3-checked.Value().volumeMm3)<1e-8))return false;
    }
    return true;
}

bool CaseMaterialOpeningClassification(V2MainWindow& window)
{
    using namespace kachakacha::v2;
    using geometry::Vector3;
    const auto tolerance = window.Session().GetDocument().Snapshot().settings.tolerance;
    for (const bool bent : {false, true}) {
        const auto point = [bent](double x, double y) {
            return Vector3{x, y, bent ? std::max(0., x - 5) * .2 : 0.};
        };
        const auto rectangle = [&](double x0, double y0, double x1, double y1) {
            return std::vector{point(x0, y0), point(x1, y0), point(x1, y1), point(x0, y1)};
        };
        const std::vector<std::vector<Vector3>> rails{
            {point(0, 0), point(5, 0), point(10, 0)},
            {point(0, 10), point(5, 10), point(10, 10)}};
        const std::vector<std::vector<Vector3>> material{
            {rails[0][0], rails[0][1], rails[0][2], rails[1][2], rails[1][1], rails[1][0]},
            {point(2, 2), point(4, 2), point(2, 4)}};
        const auto withOpenings = [&](const std::vector<Vector3>& secondOpening) {
            auto loops = material;
            loops.push_back(secondOpening);
            return V2BuildMaterialSurface(rails, loops, tolerance, .001, {0, 0, 1});
        };
        const auto separated = withOpenings({point(4.1, 4.1), point(2.2, 4.1), point(4.1, 2.2)});
        if (!Explain("disjoint openings can have overlapping bounds", separated.HasValue())) return false;
        kernel::ReleaseShape(separated.Value().handle);

        const auto close = withOpenings(rectangle(.005, 6, 1., 7));
        if (!Explain("a narrow positive clearance still retains the opening", close.HasValue())) return false;
        kernel::ReleaseShape(close.Value().handle);

        for (const auto& opening : {rectangle(2.2, 2.2, 2.4, 2.4),
                                    rectangle(3, 2.5, 3.5, 3.),
                                    rectangle(3, 1., 4., 2.),
                                    rectangle(0., 6., 1., 7.),
                                    rectangle(-.005, 6., 1., 7.)}) {
            const auto rejected = withOpenings(opening);
            if (rejected.HasValue()) kernel::ReleaseShape(rejected.Value().handle);
            if (!Explain("nested, intersecting, touching and outside openings are rejected",
                         !rejected.HasValue() && !rejected.Diagnostics().empty()
                         && rejected.Diagnostics().front().code == "FAB-O003")) return false;
        }
    }
    return true;
}

bool CaseFlatMaterialDenseContours(V2MainWindow& window)
{
    using namespace kachakacha::v2;using geometry::Vector3;
    const auto tolerance=window.Session().GetDocument().Snapshot().settings.tolerance;
    for(const bool tilted:{false,true})for(const bool reversed:{false,true}){
        const auto u=tilted?geometry::Normalized(Vector3{1,2,0}):Vector3{1,0,0};
        const auto v=tilted?geometry::Normalized(Vector3{-2,1,3}):Vector3{0,1,0};
        const auto normal=geometry::Cross(u,v)*(reversed?-1.:1.);
        const auto point=[&](double x,double y){return Vector3{tilted?23.:0,tilted?-41.:0,tilted?12.:0}+u*x+v*y;};
        std::vector<std::vector<Vector3>> rails(2),loops(1);
        for(int i=0;i<=160;++i)for(int row=0;row<2;++row)
            rails[row].push_back(point(i/16.,row*8.+.3*std::sin(i/32.)));
        loops[0]=rails[0];loops[0].insert(loops[0].end(),rails[1].rbegin(),rails[1].rend());
        for(double x:{3.,7.}){std::vector<Vector3> hole;
            for(int i=0;i<96;++i){const double a=6.283185307179586*i/96.;hole.push_back(point(x+std::cos(a),4+std::sin(a)));}
            loops.push_back(hole);
        }
        const auto originalRails=rails,originalLoops=loops;
        const auto made=V2BuildMaterialSurface(rails,loops,tolerance,.001,normal);
        if(!Explain("dense flat contours create a single support without moving their vertices",made.HasValue()))return false;
        std::vector<modeling::KernelShapeHandle> owned{made.Value().handle};
        const auto release=qScopeGuard([&]{for(const auto h:owned)kernel::ReleaseShape(h);});
        const auto solid=kernel::ThickenSurface(made.Value().handle,.1,fabrication::ThicknessPlacement::Inside,tolerance);
        if(!Explain("the flat polygon and both openings thicken",solid.HasValue()))return false;
        owned.push_back(solid.Value().handle);
        const auto mesh=kernel::BuildShapeMesh(solid.Value().handle);
        const auto checked=kernel::CheckSolidForExport(solid.Value().handle,tolerance.modelLinearMm);
        double area=0;for(std::size_t l=0;l<loops.size();++l){Vector3 sum{};
            for(std::size_t i=0;i<loops[l].size();++i)sum=sum+geometry::Cross(loops[l][i]-loops[l][0],loops[l][(i+1)%loops[l].size()]-loops[l][0]);
            area+=(l?-1:1)*std::abs(geometry::Dot(sum,normal))*.5;
        }
        Note(QStringLiteral("flat dense material tilted=%1 reversed=%2 faces=%3 volume=%4 expected=%5")
            .arg(tilted).arg(reversed).arg(mesh.HasValue()?mesh.Value().faceCount:0)
            .arg(checked.HasValue()?checked.Value().volumeMm3:0,0,'g',16).arg(area*.1,0,'g',16).toUtf8().constData());
        if(!Explain("flat contours stay compact with analytic polygon volume and unchanged inputs",mesh.HasValue()
            &&mesh.Value().faceCount<=5&&checked.HasValue()&&checked.Value().Ok()
            &&std::abs(checked.Value().volumeMm3-area*.1)<1e-8&&rails==originalRails&&loops==originalLoops))return false;
        const auto hit=[&](double x,double y){for(const auto& triangle:mesh.Value().triangles)
            if(modeling::RayHitsTriangle(point(x,y)+normal*10,-normal,triangle))return true;return false;};
        if(!Explain("both holes remain open and the strip between them remains material",!hit(3,4)&&!hit(7,4)&&hit(5,4)))return false;
        const auto bytes=kernel::CaptureOutputShape(solid.Value().handle);if(!bytes.HasValue())return false;
        const auto restored=kernel::RestoreOutputShape(bytes.Value());if(!restored.HasValue())return false;owned.push_back(restored.Value());
        const auto again=kernel::CheckSolidForExport(restored.Value(),tolerance.modelLinearMm);
        if(!Explain("the compact exact polygon survives native and strict STEP output",again.HasValue()&&again.Value().Ok()
            &&std::abs(again.Value().volumeMm3-area*.1)<1e-8&&kernel::BuildStepText(restored.Value(),tolerance.modelLinearMm).HasValue()))return false;
    }
    return true;
}

bool CaseMaterialSupportOrientationRetained(V2MainWindow& window)
{
    using namespace kachakacha::v2;
    using geometry::Vector3;
    std::vector<std::vector<Vector3>> rails(2);
    for(int i=0;i<=100;++i)for(int row=0;row<2;++row)rails[row].push_back({i*.05,row*10.,0});
    for(const auto end:{Vector3{6,0,1},Vector3{3,0,2},Vector3{2,0,3}})
        for(int row=0;row<2;++row)rails[row].push_back(end+Vector3{0,row*10.,0});
    auto outer=rails[0];outer.insert(outer.end(),rails[1].rbegin(),rails[1].rend());
    const auto tolerance=window.Session().GetDocument().Snapshot().settings.tolerance;
    const auto made=V2BuildMaterialSurface(rails,{outer},tolerance,.001,{0,0,-1});
    if(!Explain("nonuniform rails spanning more than 90 degrees build",made.HasValue()))return false;
    const auto release=qScopeGuard([&]{kernel::ReleaseShape(made.Value().handle);});
    const auto frame=kernel::OutputSurfaceFrame(made.Value().handle,{2,5,0});
    return Explain("reducing knot density keeps the original cell used for inside and outside",frame.HasValue()
        &&geometry::Dot(frame.Value().normal,{0,0,-1})>1-1e-10);
}

bool CaseMaterialSupportWarpRetained(V2MainWindow& window)
{
    using namespace kachakacha::v2;
    using geometry::Vector3;
    const auto tolerance=window.Session().GetDocument().Snapshot().settings.tolerance;
    // Both rails are straight, but merging their twisted cells would move the
    // diagonal of the core's planar triangle patches and change the surface.
    const std::vector<std::vector<Vector3>> rails{{{0,0,0},{1,0,0},{2,0,0}},{{0,2,0},{1,2,1},{2,2,2}}};
    const std::vector<std::vector<Vector3>> loops{{{0,0,0},{2,0,0},{2,2,2},{0,2,0}}};
    const auto made=V2BuildMaterialSurface(rails,loops,tolerance,.001);
    if(!Explain("twisted cells still make their original material patches",made.HasValue()))return false;
    const auto release=qScopeGuard([&]{kernel::ReleaseShape(made.Value().handle);});
    for(const auto expected:{Vector3{.25,.5,0},Vector3{.75,1.5,.5},Vector3{1.25,.5,.25},Vector3{1.75,1.5,1.25}}){
        const auto frame=kernel::OutputSurfaceFrame(made.Value().handle,expected);
        if(!Explain("support compaction does not replace twisted triangles with a different surface",frame.HasValue()
            &&geometry::Distance(frame.Value().origin,expected)<tolerance.modelLinearMm))return false;
    }
    return true;
}

bool CaseNativeMaterialAcrossTangentFaces(V2MainWindow& window)
{
    using namespace kachakacha::v2;using geometry::Vector3;using geometry::CurveSegment;
    const auto tolerance=window.Session().GetDocument().Snapshot().settings.tolerance;
    base::DeterministicIdGenerator ids{2301};const auto sourceId=ids.NextTyped<base::IdKind::Entity>();
    const auto line=[](Vector3 a,Vector3 b){return CurveSegment::MakeLine(a,b).Value();};
    const auto profile=[&](double y,double top,double bottom){
        return std::vector<CurveSegment>{line({0,y,top},{0,y,7}),CurveSegment::MakeCircularArc(
            {-30,y,7},{0,-1,0},{1,0,0},30,0,-std::asin((7-bottom)/30)).Value()};
    };
    const auto front=profile(0,20,0),rear=profile(40,20,0);
    modeling::GuideSurfaceRequest request;request.method=modeling::GuideSurfaceMethod::RuledSections;
    request.keepSectionOrder=true;
    for(int i=0;i<2;++i){modeling::GuideChain chain;chain.role=modeling::ChainRole::Section;
        chain.index=i+1;chain.sourceEntityId=ids.NextTyped<base::IdKind::Entity>();chain.segments=i?rear:front;
        request.chains.push_back(std::move(chain));}
    const auto analysis=modeling::AnalyzeGuideSurfaceRequest(request,tolerance);if(!analysis.HasValue())return false;
    const auto support=kernel::BuildGuideSurface(request,analysis.Value(),tolerance);
    if(!support.HasValue())return false;
    const auto releaseSupport=qScopeGuard([&]{kernel::ReleaseShape(support.Value().handle);});
    std::vector<std::vector<CurveSegment>> loops{front};
    loops[0].push_back(line(front.back().EndPoint(),rear.back().EndPoint()));
    for(auto i=rear.rbegin();i!=rear.rend();++i)loops[0].push_back(geometry::ReverseCurve(*i).Value());
    loops[0].push_back(line(rear.front().StartPoint(),front.front().StartPoint()));
    // A trim's correctness must not depend on coinciding with a regular UV scan.
    auto door=profile(10.13,14,1);const auto other=profile(16.13,14,1);
    door.push_back(line(door.back().EndPoint(),other.back().EndPoint()));
    for(auto i=other.rbegin();i!=other.rend();++i)door.push_back(geometry::ReverseCurve(*i).Value());
    door.push_back(line(other.front().StartPoint(),door.front().StartPoint()));loops.push_back(std::move(door));
    loops.push_back({line({0,26,12},{0,32,12}),line({0,32,12},{0,32,16}),
        line({0,32,16},{0,26,16}),line({0,26,16},{0,26,12})});
    const auto trimmed=kernel::TrimSurfaceRegion({support.Value().handle},loops,tolerance);
    if(!Explain("a closed opening crosses the tangent plane/cylinder seam",trimmed.HasValue()))return false;
    const auto releaseTrim=qScopeGuard([&]{kernel::ReleaseShape(trimmed.Value());});
    std::vector<app::FabricationSource> sources;
    AppendNativeFabricationSources(trimmed.Value(),sourceId,"connected faces",sources);
    if(!Explain("two native material regions remain",sources.size()==2))return false;
    for(const auto& source:sources)if(source.samples&&
        !Explain("curved trim uses its support surface and explicit material boundary",!source.materialRegionsUv.empty()))return false;
    domain::CreateFabricationModelDefinition definition;definition.parts={sourceId};definition.method=1;
    definition.equalPartCount=definition.maximumPartCount=1;definition.splitAtCorners=false;definition.splitAxis=2;
    definition.targetMaxDeviation.value=.1;definition.materialThickness.value=.5;
    const auto made=app::EvaluateFabrication(definition,sources,{},tolerance.interactiveJoinMm);
    if(!Explain("a one-axis sheet with a crossing opening stays within tolerance",made.HasValue()
        &&made.Value().reachedTolerance&&made.Value().maximumDeviationMm<=.1))return false;
    if(!Explain("small nonzero deviations are not presented as exact zero",
        made.Value().maximumDeviationMm==0||made.Value().summaryJa.find("最大 0 mm")==std::string::npos))return false;
    const auto area=[](const auto& polygon){double sum=0;for(std::size_t i=0;i<polygon.size();++i){
        const auto a=polygon[i],b=polygon[(i+1)%polygon.size()];sum+=a.u*b.v-a.v*b.u;}return std::abs(sum)*.5;};
    double materialArea=0;std::size_t holes=0;
    for(const auto& panel:made.Value().panels){materialArea+=area(panel.outline);holes+=panel.openings.size();
        for(const auto& opening:panel.openings)materialArea-=area(opening);}
    const double expected=(40*13-6*7-6*4)+40*30*std::asin(7./30)-6*30*std::asin(6./30);
    Note(QStringLiteral("native material area: actual=%1 expected=%2 max=%3mm")
        .arg(materialArea,0,'g',12).arg(expected,0,'g',12).arg(made.Value().maximumDeviationMm,0,'g',8).toUtf8().constData());
    return Explain("window and crossing notch are removed from the actual 1:1 patterns",
        made.Value().panels.size()==2&&holes==1&&std::abs(materialArea-expected)<.01);
}

bool CaseMaterialSupportShortFoldRetained(V2MainWindow& window)
{
    using namespace kachakacha::v2;
    using geometry::Vector3;
    const auto tolerance=window.Session().GetDocument().Snapshot().settings.tolerance;
    const std::vector<std::vector<Vector3>> rails{{{0,0,0},{.001,0,1e-10},{.002,0,0}},
        {{0,10,0},{.001,10,1e-10},{.002,10,0}}};
    auto outer=rails[0];outer.insert(outer.end(),rails[1].rbegin(),rails[1].rend());
    const auto made=V2BuildMaterialSurface(rails,{outer},tolerance,.001,{0,0,1});
    if(!Explain("a short shallow fold builds",made.HasValue()))return false;
    const auto release=qScopeGuard([&]{kernel::ReleaseShape(made.Value().handle);});
    const auto frame=kernel::OutputSurfaceFrame(made.Value().handle,{.0005,5,5e-11});
    const auto normal=geometry::Normalized(Vector3{-1e-7,0,1});
    return Explain("a sub-position-tolerance fold still retains its normal for later offsets",frame.HasValue()
        &&geometry::Cross(frame.Value().normal,normal).Length()<tolerance.modelAngularRad);
}

bool CaseNativeRectangularCurvedMaterial(V2MainWindow& window)
{
    using namespace kachakacha::v2;
    using geometry::Vector3;
    using geometry::CurveSegment;
    const auto tolerance=window.Session().GetDocument().Snapshot().settings.tolerance;
    const double angle=std::asin(4./30.);
    for(const bool transformed:{false,true}){
        const auto rotate=[&](Vector3 p){
            if(!transformed)return p;
            const auto axis=geometry::Normalized(Vector3{1,2,3});const double theta=.73;
            return p*std::cos(theta)+geometry::Cross(axis,p)*std::sin(theta)
                +axis*(geometry::Dot(axis,p)*(1-std::cos(theta)));
        };
        const auto point=[&](Vector3 p){return rotate(p)+(transformed?Vector3{12,-3,5}:Vector3{});};
        modeling::GuideSurfaceRequest request;request.method=modeling::GuideSurfaceMethod::RuledSections;
        request.keepSectionOrder=true;
        for(int row=0;row<2;++row){
            const auto arc=CurveSegment::MakeCircularArc(point({-12.2,-12+row*6.5,7}),
                rotate({0,-1,0}),rotate({1,0,0}),29.85,0,-angle);
            if(!arc.HasValue())return false;
            modeling::GuideChain chain;chain.role=modeling::ChainRole::Section;chain.index=row+1;
            chain.segments.push_back(transformed?geometry::ReverseCurve(arc.Value()).Value():arc.Value());
            request.chains.push_back(std::move(chain));
        }
        const auto analysis=modeling::AnalyzeGuideSurfaceRequest(request,tolerance);
        if(!analysis.HasValue())return false;
        const auto support=kernel::BuildGuideSurface(request,analysis.Value(),tolerance);
        if(!Explain("a hole-free cylindrical face builds",support.HasValue()))return false;
        const auto release=qScopeGuard([&]{kernel::ReleaseShape(support.Value().handle);});
        const auto original=kernel::CaptureOutputShape(support.Value().handle);
        std::vector<app::FabricationSource> sources;
        AppendNativeFabricationSources(support.Value().handle,{},"curved rectangle",sources);
        if(!Explain("a rectangular UV chart retains its native material boundary",sources.size()==1
            &&sources[0].samples&&sources[0].materialRegionsUv.size()==1
            &&sources[0].materialRegionsUv[0].loops.size()==1))return false;
        domain::CreateFabricationModelDefinition definition;definition.method=0;
        definition.targetMaxDeviation.value=.001;definition.materialThickness.value=.3;
        const auto made=app::EvaluateFabrication(definition,sources,{},tolerance.modelLinearMm);
        if(!Explain("classification retains both the pattern and its assembly correspondence",made.HasValue()
            &&made.Value().panels.size()==1&&made.Value().bandMesh
            &&made.Value().materialPanels.size()==1))return false;
        const auto& material=made.Value().materialPanels[0];
        for(const double percent:{0.,100.}){
            auto state=definition;state.masterPercent=percent;
            const auto rails=app::FoldedRailsOf(state,made.Value(),0);
            if(!Explain("both flat and assembled states have their two rails",rails.size()==2))return false;
            const auto loops=V2MaterialLoops(material,rails);
            if(!Explain("one closed contour is available in either state",loops.size()==1&&loops[0].size()>=4))return false;
            const auto curves=V2MaterialCurves(loops[0],true,tolerance.modelLinearMm);
            if(!Explain("the generated contour can become an ordinary editable wire",!curves.empty()
                &&!window.AddPlainWire(curves,"曲面の境界").IsNil()))return false;
            if(percent==0){
                Vector3 twiceArea{};const auto origin=loops[0][0];
                for(std::size_t i=0;i<loops[0].size();++i)twiceArea=twiceArea
                    +geometry::Cross(loops[0][i]-origin,loops[0][(i+1)%loops[0].size()]-origin);
                if(!Explain("the flat contour retains the cylindrical material area",
                    std::abs(twiceArea.Length()*.5-6.5*29.85*angle)<.001))return false;
            }
        }
        const auto after=kernel::CaptureOutputShape(support.Value().handle);
        if(!Explain("source native geometry is unchanged",original.HasValue()&&after.HasValue()
            &&original.Value()==after.Value()))return false;
    }
    return true;
}

bool CasePlanarFabricationShowsPanelWithHole(V2MainWindow& window)
{
    window.RunCommand("file.new");
    const auto world = [](double u, double v) { return geometry::Vector3{12. + .8*u, 3. + v, -21. + .6*u}; };
    const auto loop = [&](double x, double y, double width, double height) {
        return std::vector{world(x, y), world(x + width, y), world(x + width, y + height), world(x, y + height)};
    };
    const auto outer = loop(0, 0, 30, 20);
    const auto opening = loop(7, 2, 8, 6);
    const auto tolerance = window.Session().GetDocument().Snapshot().settings.tolerance;
    const auto surface = V2BuildMaterialSurface({{outer[0], outer[1]}, {outer[3], outer[2]}},
        {outer, opening}, tolerance, tolerance.modelLinearMm);
    if (!Explain("working fixture contains a native tilted plane with a hole", surface.HasValue())) return false;
    const auto release = qScopeGuard([&] { kernel::ReleaseShape(surface.Value().handle); });
    base::DeterministicIdGenerator ids(1830000);
    const auto stored = V2StoreMaterialGuide(window.Session().GetDocument(), ids, surface.Value().handle, "平面の窓枠");
    if (!stored.HasValue() || !window.SaveAndReopen("fabrication-planar-source.kcd2")) return false;
    const auto source = stored.Value();
    const auto selectSource = [&] { app::SelectionSet selected; selected.entityIds = {source}; window.Viewport().SetSelection(selected); };
    selectSource();
    window.FabricationDock().SetShowApprox(true);
    window.RunCommand("fabrication.create");
    window.RunCommand("fabrication.create");
    if (!Explain("fabrication tool creates one planar assembly", window.FabricationModelCount() == 1)) return false;
    const auto& entities = window.Session().GetDocument().Snapshot().entities;
    const auto model = std::find_if(entities.begin(), entities.end(), [](const auto& entity) {
        return entity.kind == domain::EntityKind::FabricationModel;
    });
    if (model == entities.end()) return false;
    const auto panel = model->id;
    selectSource();
    window.RunCommand("view.hide_selected");
    const auto sourceHidden = [&] {
        const auto* entity = window.Session().GetDocument().FindEntity(source);
        return entity && entity->visibility == domain::Visibility::Hidden;
    };
    const auto exactDisplay = [&] {
        const auto& views = window.Viewport().ShapeViews();
        const auto shown = std::find_if(views.begin(), views.end(), [&](const auto& view) { return view.entityId == panel; });
        if (shown == views.end() || shown->mesh.edges.size() != 2 || shown->mesh.triangles.empty()) return false;
        double area = 0.;
        const geometry::Vector3 normal{-.6, 0., .8};
        for (const auto& triangle : shown->mesh.triangles) {
            for (const auto point : triangle.points)
                if (std::abs(geometry::Dot(point - outer.front(), normal)) > 1.e-8) return false;
            area += geometry::Cross(triangle.points[1] - triangle.points[0],
                triangle.points[2] - triangle.points[0]).Length() * .5;
        }
        return std::abs(area - (600. - 48.)) < 1.e-7;
    };
    if (!Explain("with the source hidden the displayed panel keeps its position, outer edge and opening",
            sourceHidden() && exactDisplay())) return false;
    if (!window.SaveAndReopen("fabrication-planar-with-hole.kcd2")) return false;
    return Explain("reopening preserves the planar display and empty window", sourceHidden() && exactDisplay());
}

std::vector<SelfTestCase> FabricationCases()
{
    return {
        {"HP-FAB-PLANAR 平面部材は元面を隠しても穴と組立位置を保つ", CasePlanarFabricationShowsPanelWithHole},
        {"HP-FAB-NATIVE-RECT hole-free curved faces retain flat and assembled contours",CaseNativeRectangularCurvedMaterial},
        {"HP-FAB-NATIVE-TRIM tangent faces preserve crossing cutouts in one-piece patterns",CaseNativeMaterialAcrossTangentFaces},
        {"HP-FAB-COMPACT flat dense contours retain exact holes in compact solids",CaseFlatMaterialDenseContours},
        {"HP-FAB-COMPACT straight support runs preserve bends and multiple holes",CaseMaterialSupportStraightRuns},
        {"HP-FAB-OPENING-CLASS disjoint, crossing and touching cutout boundaries",CaseMaterialOpeningClassification},
        {"HP-FAB-COMPACT twisted cells retain their triangle geometry",CaseMaterialSupportWarpRetained},
        {"HP-FAB-COMPACT nonuniform knot density retains surface orientation",CaseMaterialSupportOrientationRetained},
        {"HP-FAB-COMPACT shallow short folds retain their normals",CaseMaterialSupportShortFoldRetained},
        {"PROJ 回り込み投影は1面から開始できる", &CaseWrapProjectionStartsWithOneSurface},
        {"製作の棚の範囲と材料・積層が効く", &CaseFabricationDockRangeAndMaterial},
        {"HP-FAB-SHELF 製作の棚が欄を持ち数の棚と方式を映す", &CaseFabricationDockHoldsOptionsAndMirrorsParameters},
        {"近似モデルは文書に入り開き直しても戻る", &CaseFabricationModelIsInTheDocument},
        {"組立率を変えると本当に曲がる", &CaseAssemblyPercentActuallyBends},
        {"HP-FB-05 組立状態は窓を出さず棚の欄へ案内し、当てるまで文書は変わらない",
            &CaseSetAssemblyGoesToTheShelfNotADialog},
        {"近似の方式を切り替えられる", &CaseFabricationMethodCanBeSwitched},
        {"曲げ状態で固定すると線と面と部品になる", &CaseFreezeAtBendStateMakesWiresSurfaceAndPart},
        {"PROJ 曲面へ落とした窓が帯の型紙に開く", &CaseWindowProjectedOntoCurvedSurfaceOpensInBands},
    };
}

} // namespace kachakacha::v2::selftest
