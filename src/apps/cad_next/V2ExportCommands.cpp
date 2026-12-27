#include "V2Calculation.h"
//! 書き出しのコマンド(WP-11)。棚を作り、中身を作り、ファイルへ置く。
//!
//! ここを V2MainWindow.cpp から分けたのは、
//! 「窓を組み立てる仕事」と「出すものを作る仕事」を混ぜないためである。
//!
//! 大事な約束は2つ。
//!   1. 出せない形は出さない。断るときに0バイトのファイルを残さない。
//!   2. 選んだものだけを出す。見えているだけのものを勝手に足さない。

#include "V2MainWindow.h"
#include "V2OutputTool.h"

#include "kachakacha/app/ExportContent.h"
#include "kachakacha/app/SceneBuilder.h"
#include "kachakacha/app/Selection.h"
#include "kachakacha/app/GroupTree.h"
#include "kachakacha/app/SubDocument.h"
#include "kachakacha/exporters/PdfWriter.h"
#include "kachakacha/io/AtomicFile.h"
#include "kachakacha/io/DocumentFile.h"
#include "kachakacha/kernel/OcctSolidExport.h"
#include "kachakacha/domain/Entity.h"

#include <QString>
#include <QStringList>

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>
#include <set>

namespace {
kachakacha::v2::base::Result<std::string> MakePatternContent(
    const std::vector<kachakacha::v2::exporters::PatternPage>& pages,
    int currentPage, kachakacha::v2::app::ExportFormat format,
    double referenceScale, const std::string& title, const V2PatternDock* dock)
{
    using namespace kachakacha::v2;
    if (pages.empty()) {
        return base::Result<std::string>::Failure(base::MakeError("EXP-D001",
            "ページがありません。",
            "先に「製作」→「型紙を作る」で型紙を作ってください。"));
    }
    const auto& page = pages[static_cast<std::size_t>(std::clamp(currentPage, 0,
        static_cast<int>(pages.size()) - 1))];
    if (dock && dock->MarksEnabled()) {
        const auto marked = dock->ForPrint(format == app::ExportFormat::Pdf ? pages : V2PatternDock::Pages{page});
        if (!marked.HasValue()) return base::Result<std::string>::Failure(marked.Diagnostics());
        return MakePatternContent(marked.Value(), 0, format, referenceScale, title, nullptr);
    }
    if (format == app::ExportFormat::Pdf) {
        exporters::PdfMetadata metadata;
        metadata.title = title;
        metadata.referenceScaleDenominator = referenceScale;
        return exporters::WritePatternPdf(pages, metadata);
    }
    // SVG/DXF contain the sheet currently displayed; PDF contains all sheets.
    return format == app::ExportFormat::Svg
        ? exporters::WritePatternSvg(page, title) : exporters::WritePatternDxf(page);
}
kachakacha::v2::base::Result<std::string> SelectedPanelPattern(
    const kachakacha::v2::app::ExportRequest& request,
    const std::vector<kachakacha::v2::exporters::PatternPage>& original,
    kachakacha::v2::base::EntityId model,std::size_t total,const V2PartNumberSelection& chosen,
    int currentPage,double scale,const V2PatternDock* dock)
{
    using namespace kachakacha::v2;using Out=base::Result<std::string>;
    if(chosen.unreadable||(!chosen.blank&&chosen.numbers.empty()))return Out::Failure(
        base::MakeError("EXP-P005","対象部材を指定してください。","存在する部材番号か「すべて」を指定してください。"));
    const auto pages=app::SelectPatternPanels(original,model,total,chosen.numbers,currentPage,request.format==app::ExportFormat::Pdf);
    if(!pages.HasValue())return Out::Failure(pages.Diagnostics());
    return MakePatternContent(pages.Value(),0,request.format,scale,"選択した部材",dock);
}
} // namespace

void V2MainWindow::RunExportCommand(std::string_view id)
{
    using kachakacha::v2::app::ExportFormat;
    if (exportDock_ == nullptr) {
        return;
    }
    ShowShelf(kachakacha::v2::app::Shelf::Export);
    if (id == "export.validate") {
        ValidateSelectedSolid();
        return;
    }
    struct FormatBinding {
        std::string_view id;
        ExportFormat format;
    };
    const FormatBinding kBindings[] = {
        {"export.stl", ExportFormat::Stl},
        {"export.step", ExportFormat::Step},
        {"export.svg", ExportFormat::Svg},
        {"export.dxf", ExportFormat::Dxf},
        {"export.pdf_1to1", ExportFormat::Pdf},
    };
    for (const FormatBinding& binding : kBindings) {
        if (binding.id != id) {
            continue;
        }
        if (!exportDock_->ChooseFormat(binding.format)) {
            SetStatus(exportDock_->LastMessage());
            return;
        }
        SetStatus(QStringLiteral("%1 出す先を決めてください。")
                .arg(exportDock_->SummaryText()));
        return;
    }
}

void V2MainWindow::BuildExportDock()
{
    exportDock_ = new V2ExportDock(this);
    exportDock_->SetDiagnosticSink([this](const QString& text) { AddDiagnostic(text); });
    exportDock_->SetContentMaker(
        [this](const kachakacha::v2::app::ExportRequest& request) {
            return MakeExportContent(request);
        });
    exportDock_->SetInteractiveHandler([this](const kachakacha::v2::app::ExportPanelState& state) {
        using namespace kachakacha::v2;
        if(state.format!=app::ExportFormat::Stl && state.format!=app::ExportFormat::Step && state.target!=app::ExportTarget::SelectedEntities)return false;
        if(state.target==app::ExportTarget::VisibleParts){app::SelectionSet selection;
            for(const auto& entity:session_->GetDocument().Snapshot().entities)
                if(entity.kind==domain::EntityKind::Part && app::EntityEffectivelyVisible(session_->GetDocument().Snapshot(),entity))selection.entityIds.push_back(entity.id);
            viewport_->SetSelection(selection);
        }
        V2OutputTool::Open(*this,state.format==app::ExportFormat::Stl?0:state.format==app::ExportFormat::Step?1:2);return true;
    });
    RefreshExportCounts();
}

kachakacha::v2::base::Result<std::string> V2MainWindow::MakeExportContent(
    const kachakacha::v2::app::ExportRequest& request)
{
    using kachakacha::v2::app::ExportFormat;
    using kachakacha::v2::app::ExportTarget;
    using Out = kachakacha::v2::base::Result<std::string>;
    RefreshExportCounts();
    const auto& snapshot = session_->GetDocument().Snapshot();
    const auto patternContent = [this, &request](const std::string& title) {
        return MakePatternContent(patternPages_,
            patternDock_ == nullptr ? 0 : patternDock_->CurrentPage(), request.format,
            kachakacha::v2::app::ParameterValueOf(parameterDock_->Values(),
                kachakacha::v2::app::ParameterId::ScaleDenominator), title, patternDock_);
    };
    if (request.target == ExportTarget::Project) {
        kachakacha::v2::io::DocumentFile file;
        file.snapshot = snapshot;
        file.metadata.title = windowTitle().toStdString();
        return kachakacha::v2::app::MakeProjectContent(file);
    }
    if (request.target == ExportTarget::SelectedEntities) {
        // 選んだものと、それを作るのに要る上流だけの別文書(V1 の BuildOutputProject)。
        const auto made = kachakacha::v2::app::ExtractSubDocument(snapshot,
            viewport_->Selection().entityIds);
        if (!made.HasValue()) {
            return Out::Failure(made.Diagnostics());
        }
        // 残したものは名前で知らせる。黙って残すと「選んでいないのに入っている」と見える。
        if (const auto note = kachakacha::v2::app::KeptDependenciesNote(made.Value())) {
            AddDiagnostic(QStringLiteral("%1 %2")
                    .arg(QString::fromStdString(note->code),
                        QString::fromStdString(note->detailsJa)));
        }
        kachakacha::v2::io::DocumentFile file;
        file.snapshot = made.Value().snapshot;
        file.metadata.title = windowTitle().toStdString() + " (選んだものだけ)";
        return kachakacha::v2::app::MakeProjectContent(file);
    }
    if (request.target == ExportTarget::CurrentPattern) {
        return patternContent("型紙");
    }
    if (request.target == ExportTarget::SelectedWires) {
        kachakacha::v2::app::WirePatternRequest wires;
        wires.title = "ワイヤー";
        // 余白は数の棚から取る。決め打ちにすると、紙に合わせて詰められない。
        wires.marginMm = kachakacha::v2::app::ParameterValueOf(parameterDock_->Values(),
            kachakacha::v2::app::ParameterId::PatternMarginMm);
        // 選んだものだけを出す。画面に出ているものを勝手に足さない。
        wires.segments = kachakacha::v2::app::SelectedCurves(viewport_->Selection(),
            session_->Scene());
        return kachakacha::v2::app::MakeWireContent(wires, request.format,
            snapshot.settings.tolerance.interactiveJoinMm);
    }
    if (request.target == ExportTarget::SelectedFabricationPanels) {
        // 部材の絵は型紙と同じものである。別に作ると食い違う。
        if (request.format == ExportFormat::Svg || request.format == ExportFormat::Dxf
            || request.format == ExportFormat::Pdf) {
            const auto model=CurrentFabricationModelId();
            const auto found=fabricationModels_.find(model.ToString());
            return SelectedPanelPattern(request,patternPages_,model,
                found==fabricationModels_.end()?0:found->second.panels.size(),ReadPartNumbers(),
                patternDock_?patternDock_->CurrentPage():0,
                kachakacha::v2::app::ParameterValueOf(parameterDock_->Values(),kachakacha::v2::app::ParameterId::ScaleDenominator),patternDock_);
        }
        // 立体で出すときは、その部材のもとになった部品の形を出す。
        return MakeSolidContent(PanelSourceShapes(), request.format);
    }
    if (request.target == ExportTarget::SelectedParts
        || request.target == ExportTarget::VisibleParts) {
        return MakeSolidContent(
            PartShapesFor(request.target == ExportTarget::SelectedParts), request.format);
    }
    return Out::Failure(kachakacha::v2::base::MakeError("EXP-013",
        "書き出せませんでした。",
        std::string(kachakacha::v2::app::ExportTargetNameJa(request.target))
            + " はまだ出せません。"));
}

std::vector<kachakacha::v2::modeling::KernelShapeHandle> V2MainWindow::PartShapesFor(
    bool selectedOnly) const
{
    std::vector<kachakacha::v2::modeling::KernelShapeHandle> shapes;
    const auto& snapshot = session_->GetDocument().Snapshot();
    for (const auto& entity : snapshot.entities) {
        if (entity.kind != kachakacha::v2::domain::EntityKind::Part) {
            continue;
        }
        const std::string key = entity.id.ToString();
        if (selectedOnly) {
            // 選んだものだけ。見えているかどうかでは決めない。
            if (viewport_ == nullptr
                || !kachakacha::v2::app::IsSelected(viewport_->Selection(), entity.id)) {
                continue;
            }
        } else if (!kachakacha::v2::app::EntityEffectivelyVisible(snapshot,entity)) {
            continue;
        }
        const auto found = partShapes_.find(key);
        if (found != partShapes_.end()) {
            shapes.push_back(found->second);
        }
    }
    return shapes;
}

std::vector<kachakacha::v2::modeling::KernelShapeHandle>
V2MainWindow::PanelSourceShapes() const
{
    // 部材は部品から作った。もとの部品の形を出す。
    std::vector<kachakacha::v2::modeling::KernelShapeHandle> shapes;
    const auto& snapshot = session_->GetDocument().Snapshot();
    for (const auto& panel : fabricationPanels_) {
        for (const auto& entity : snapshot.entities) {
            if (entity.kind != kachakacha::v2::domain::EntityKind::Part
                || entity.displayName != panel.panelId) {
                continue;
            }
            const auto found = partShapes_.find(entity.id.ToString());
            if (found != partShapes_.end()) {
                shapes.push_back(found->second);
            }
        }
    }
    return shapes;
}

kachakacha::v2::base::Result<std::string> V2MainWindow::MakeSolidContent(
    const std::vector<kachakacha::v2::modeling::KernelShapeHandle>& shapes,
    kachakacha::v2::app::ExportFormat format)
{
    using Out = kachakacha::v2::base::Result<std::string>;
    if (shapes.empty()) {
        // 形を持っていないものを、出せたことにしない。
        return Out::Failure(kachakacha::v2::base::MakeError("EXP-013",
            "書き出せませんでした。",
            "選んだ部品の立体がまだありません。先に「形」→「押し出し」などで作ってください。"));
    }
    const double tolerance =
        session_->GetDocument().Snapshot().settings.tolerance.interactiveJoinMm;
    if (format == kachakacha::v2::app::ExportFormat::Step) {
        // Pointer joining distance is not the model's geometric accuracy.
        // Match the stricter STEP round-trip check, so an already validated
        // solid is not run through native self-intersection checks again.
        const double solidTolerance=std::min(1e-6,
            session_->GetDocument().Snapshot().settings.tolerance.modelLinearMm);
        const auto built = V2Calculation::Call(nullptr, "選択した部品のSTEPを生成しています…",
        [](const auto&... values) { return kachakacha::v2::kernel::BuildStepForSelection(values...); }, shapes, solidTolerance);
        if (!built.HasValue()) {
            return Out::Failure(built.Diagnostics());
        }
        return Out::Success(built.Value().content, built.Diagnostics());
    }
    const auto built = V2Calculation::Call(nullptr, "選択した部品のSTLを生成しています…",
        [](const auto&... values) { return kachakacha::v2::kernel::BuildBinaryStlForSelection(values...); }, shapes, tolerance);
    if (!built.HasValue()) {
        return Out::Failure(built.Diagnostics());
    }
    return Out::Success(built.Value().content, built.Diagnostics());
}

void V2MainWindow::RefreshExportCounts()
{
    if (exportDock_ == nullptr) {
        return;
    }
    const auto& snapshot = session_->GetDocument().Snapshot();
    if (patternDock_ && !patternPages_.empty() && !patternDock_->MatchesSource(snapshot)) {
        patternPages_.clear();
        patternDock_->SetPages({});
    }
    processContext_.patternBuilt = !patternPages_.empty();
    int visibleParts = 0;
    for (const auto& entity : snapshot.entities) {
        if (entity.kind == kachakacha::v2::domain::EntityKind::Part
            && kachakacha::v2::app::EntityEffectivelyVisible(snapshot,entity)) {
            ++visibleParts;
        }
    }
    // 選んでいる数は画面が数え直さない。選択の側から取る。
    kachakacha::v2::app::ProcessContext context = processContext_;
    if (viewport_ != nullptr) {
        const auto& selection = viewport_->Selection();
        context.selectedWireCount = kachakacha::v2::app::SelectedCountOfKind(selection,
            snapshot, kachakacha::v2::domain::EntityKind::Wire);
        context.selectedPartCount = kachakacha::v2::app::SelectedCountOfKind(selection,
            snapshot, kachakacha::v2::domain::EntityKind::Part);
        context.selectedEntityCount = static_cast<int>(selection.entityIds.size());
    }
    auto counts=kachakacha::v2::app::ExportCountsFrom(context,visibleParts,true);
    const auto chosen=ReadPartNumbers();
    const auto model=fabricationModels_.find(CurrentFabricationModelId().ToString());
    const auto total=model==fabricationModels_.end()?0:model->second.panels.size();
    const bool valid=!chosen.unreadable&&(chosen.blank||!chosen.numbers.empty())
        &&std::all_of(chosen.numbers.begin(),chosen.numbers.end(),[&](auto index){return index<total;});
    const std::set<std::size_t> unique(chosen.numbers.begin(),chosen.numbers.end());
    counts.selectedFabricationPanels=valid?static_cast<int>(chosen.blank?total:unique.size()):0;
    exportDock_->SetCounts(counts);
}

void V2MainWindow::ValidateSelectedSolid()
{
    // 出す前に形そのものを調べる。出してから失敗すると、
    // 何が悪かったのかを、出来なかったファイルから読み取ることになる。
    // 選んだ部品を全部調べる(1 つ目だけを調べて「出せます」と言わない)。
    const double tolerance =
        session_->GetDocument().Snapshot().settings.tolerance.modelLinearMm;
    int checkedCount = 0;
    double totalVolume = 0.0;
    double largestDiagonal = 0.0;
    QStringList problems;
    for (const auto& entity : session_->GetDocument().Snapshot().entities) {
        if (entity.kind != kachakacha::v2::domain::EntityKind::Part
            || !kachakacha::v2::app::IsSelected(viewport_->Selection(), entity.id)) {
            continue;
        }
        const auto found = partShapes_.find(entity.id.ToString());
        if (found == partShapes_.end()) {
            continue;
        }
        const QString name = QString::fromStdString(entity.displayName);
        const auto checked = V2Calculation::Call(nullptr, "部品の閉鎖性・体積・自己交差を検査しています…",
        [](const auto&... values) { return kachakacha::v2::kernel::CheckSolidForExport(values...); }, found->second, tolerance);
        if (!checked.HasValue()) {
            ReportDiagnostics(checked.Diagnostics());
            problems << QStringLiteral("%1: 調べられません").arg(name);
            continue;
        }
        ++checkedCount;
        const auto& value = checked.Value();
        if (!value.Ok()) {
            // どこが駄目なのかを言う。「出せません」だけでは直しようがない。
            QStringList reasons;
            if (!value.closed) {
                reasons << QStringLiteral("閉じていません");
            }
            if (!value.positiveVolume) {
                reasons << QStringLiteral("体積がありません");
            }
            if (!value.selfIntersectionFree) {
                reasons << QStringLiteral("自分と交わっています");
            }
            problems << QStringLiteral("%1: %2").arg(name, reasons.join(QStringLiteral("、")));
            continue;
        }
        totalVolume += value.volumeMm3;
        largestDiagonal = std::max(largestDiagonal, value.boundingDiagonalMm);
    }
    if (checkedCount == 0 && problems.isEmpty()) {
        SetStatus(QStringLiteral(
            "出力を検査: 選んだ部品の立体がまだありません。先に作ってください。"));
        return;
    }
    if (!problems.isEmpty()) {
        SetStatus(QStringLiteral("出力を検査: 出せません(%1)。")
                .arg(problems.join(QStringLiteral(" / "))));
        AddDiagnostic(QStringLiteral("EXP-013 %1").arg(problems.join(QStringLiteral(" / "))));
        return;
    }
    if (checkedCount == 1) {
        SetStatus(QStringLiteral(
            "出力を検査: 出せます。体積 %1 mm3、外接箱の対角 %2 mm。")
                .arg(totalVolume, 0, 'f', 4)
                .arg(largestDiagonal, 0, 'f', 3));
        return;
    }
    SetStatus(QStringLiteral(
        "出力を検査: %1 個とも出せます。体積の合計 %2 mm3、いちばん大きい外接箱の対角 %3 mm。")
            .arg(checkedCount)
            .arg(totalVolume, 0, 'f', 4)
            .arg(largestDiagonal, 0, 'f', 3));
}

bool V2MainWindow::CanExportSelectedParts()
{
    // 「出せる」と言えるのは、実際に中身が作れたときだけである。
    // 一覧に部品が並んでいることは、形があることを意味しない。
    const auto shapes = PartShapesFor(true);
    return MakeSolidContent(shapes, kachakacha::v2::app::ExportFormat::Step).HasValue();
}
