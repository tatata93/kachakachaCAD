//! 右の「現在の操作」パネルを組み立てるところ(V2MainWindow の一部)。
//!
//! app/ShelfLayout が選んだ設定ページを、同時に一つだけ見せる。
//! V2MainWindow.cpp が 1500 行の上限に届いたので、組み立てだけをここへ移した。

#include "V2MainWindow.h"
#include "V2QuickDisplayControls.h"
#include <QCheckBox>
#include <QDoubleSpinBox>
#include "V2WorkPlaneRoleInputs.h"
#include "V2SelectionRoleInputs.h"
#include "V2ThickenDock.h"
#include "V2StockPanel.h"
#include "V2ContactStopInput.h"
#include "V2ThickenPreviewState.h"
#include "V2SolidOutputPreview.h"
#include "V2OverlapBrowser.h"
#include "V2GptSurfaceTool.h"
#include "V2GptFabricationTool.h"
#include "V2EdgeFinishTool.h"
#include "V2ShellSplitTool.h"
#include "V2HoverEditTool.h"
#include "V2LoopFacesTool.h"
#include "V2SolidTool.h"
#include "V2SurfaceAnalysisTool.h"
#include "V2SurfaceEditTool.h"
#include "V2OperationPanelHost.h"

#include "kachakacha/app/CommandParameters.h"

#include <QDockWidget>
#include <QMainWindow>
#include <QPointF>
#include <QString>
#include <optional>

namespace {
void ArrangeRightDocks(QMainWindow& window, QDockWidget* grid, QDockWidget* operation)
{
    window.addDockWidget(Qt::RightDockWidgetArea, grid);
    window.addDockWidget(Qt::RightDockWidgetArea, operation);
    window.splitDockWidget(grid, operation, Qt::Vertical);
    window.resizeDocks({grid, operation}, {250, 650}, Qt::Vertical);
    grid->hide();
}
std::optional<double> ChangedThickenAmount(const V2ThickenPreviewState& state,
    const kachakacha::v2::app::ParameterSet& values)
{
    if(!state.shelfShown)return std::nullopt;
    const auto amount=kachakacha::v2::app::ParameterValueOf(values,kachakacha::v2::app::ParameterId::ThickenThicknessMm);
    // The thickness pane sets its input before mirroring this value. Only
    // external changes need another preview refresh, not the echoed value.
    return amount!=state.input.thicknessMm?std::optional<double>(amount):std::nullopt;
}
}

void V2MainWindow::BuildEditingShelves()
{
    // 編集の棚(V1 の「選択内容の数値編集」)。選んでいるものの数値を欄で直す。
    editDock_ = new V2EditDock(this);
    editDock_->SetApplyHandler([this] { ApplySelectedEdit(); });
    editDock_->SetCloseGapHandler([this](bool atEnd) { CloseSelectedWireEnd(atEnd); });
    editDock_->hide();
    // 面取りの棚(V1 の「面取り」欄)。量は数の棚と同じ値、残す側と B の切戻しはここだけ。
    cornerDock_ = new V2CornerDock(this);
    InstallSelectionRoleInputs(*this,*cornerDock_,true);
    cornerDock_->SetRunHandler([this](const char* command) {
        if (!HandleCornerToolKey(Qt::Key_Return)) RunWireEditCommand(command);
    });
    cornerDock_->SetChoiceChangedHandler([this] { RefreshCornerDock(); });
    cornerDock_->SetCancelHandler([this] { SendKeyToViewport(Qt::Key_Escape); });
    // 製作の棚(V1 の近似モデル画面)。方式・分割・曲げ・固定・型紙を 1 枚に。
    fabricationDock_ = new V2FabricationDock(this);
    InstallSelectionRoleInputs(*this,*fabricationDock_,3);
    fabricationDock_->SetRunHandler([this](const char* command) { RunCommand(command); });
    fabricationDock_->SetChoiceChangedHandler([this] {
        if (!AdoptFabricationChoice()) { return; }
        // 欄が変われば、道具の最中なら候補を作り直す。欄と下見がずれたままにしない。
        if (approxShelfShown_) {
            RefreshApproxAll();
        }
    });
    fabricationDock_->SetCandidateHandler([this](int candidate) {
        ChooseApproxCandidate(candidate);
    });
    fabricationDock_->SetClearSourcesHandler([this] { ClearApproxSources(); });
    // 「対象部材」が変わったら、3D の下見でその部材を塗り直す(どれを選んだかが見える)。
    fabricationDock_->SetPartNumbersChangedHandler([this] {
        RefreshFoldEmphasis();
        RefreshFabricationPartInfo(CurrentFabricationModelId());
        RefreshExportCounts();
    });
    // 近似の「キャンセル Esc」(共通の枠、C-10)。Esc と同じ道。
    fabricationDock_->SetCancelHandler([this] {
        if (!HandleToolKey(Qt::Key_Escape, nullptr)) {
            SetStatus(QStringLiteral("近似: いまやめるものはありません。"));
        }
    });
    // 表示の切り替え(元の面・近似の姿)。見るだけなので文書は変えず、描き直すだけ。
    fabricationDock_->SetDisplayHandler([this] {
        RefreshShapeViews();
        RefreshFabricationView();
    });
    fabricationDock_->SetPolicyHandler([this](int policy) { ChooseApproxPolicy(policy); });
    fabricationDock_->SetAssemblyHandler([this](double percent, const QString& parts) {
        if (parts.trimmed().isEmpty()) {
            SetStatus(QStringLiteral("対象部材を選ぶか「すべて」を指定してください。"));
            return;
        }
        SetAssemblyPercent(percent, parts == QStringLiteral("すべて") ? QString() : parts);
        // 曲げ具合と半径は同じことの言い換えである。片方を動かしたら両方を映す。
        RefreshBendRadius();
    });
    fabricationDock_->SetRadiusHandler([this](double radiusMm, bool locked) {
        ApplyBendRadius(radiusMm, locked);
    });
    fabricationDock_->SetFreezeOutputHandler(
        [this](kachakacha::v2::fabrication::FreezeOutput value) { freezeOutput_ = value; });
    fabricationDock_->SetMaterialHandler(
        [this](const QString& material, int layers) { ApplyMaterialToSelection(material, layers); });

    // 配列の棚(指示書 D-23)。wire.array_linear/circular が構えている間だけ出す。
    arrayDock_ = new V2ArrayDock(this);
    InstallSelectionRoleInputs(*this,*arrayDock_,false);
    arrayDock_->SetActionHandlers([this] { ConfirmArray(); },
        [this] {
            HandleToolKey(Qt::Key_Escape, nullptr);
        });
}

void V2MainWindow::BuildRightShelves()
{
    // 測る棚。はじめは畳んでおく。使うときに「測る」で出す。
    measureDock_ = new V2MeasureDock(this);
    measureDock_->hide();
    measureDock_->SetModeChangedHandler([this] {
        viewport_->ClearMeasurePicks();
        RefreshMeasurements();
    });
    measureDock_->SetKeepHandler([this] { KeepMeasuredDimension(); });
    measureDock_->SetClearHandler([this] { ClearMeasurement(); });
    viewport_->SetMeasurePicksChangedCallback([this] { RefreshMeasurements(); });
    BuildEditingShelves();

    // 作業平面の棚(V1 の「平面を作る」タブ)。作図は平面を決めてから始まるので、
    // 札の1つとして最初から置く。「作業平面を作る」を押すと前に出る。
    workPlaneDock_ = new V2WorkPlaneDock(this);
    auto* section=workPlaneDock_->findChild<QCheckBox*>(QStringLiteral("sectionView"));
    auto* reverse=workPlaneDock_->findChild<QCheckBox*>(QStringLiteral("reverseSection"));
    connect(section,&QCheckBox::toggled,viewport_,[this,reverse](bool enabled){viewport_->SetSectionView(enabled,reverse->isChecked());});
    connect(reverse,&QCheckBox::toggled,viewport_,[this,section](bool reversed){viewport_->SetSectionView(section->isChecked(),reversed);});
    BindQuickGridControl(*viewport_,*workPlaneDock_->findChild<QCheckBox*>(QStringLiteral("gridOnTop")));
    connect(workPlaneDock_->findChild<QCheckBox*>(QStringLiteral("gridOnTop")),&QCheckBox::toggled,viewport_,&V2Viewport::SetGridOnTop);
    connect(workPlaneDock_->findChild<QDoubleSpinBox*>(QStringLiteral("sectionOffset")),&QDoubleSpinBox::valueChanged,viewport_,[this,section,reverse](double value){
        viewport_->setProperty("sectionOffsetMm",value);viewport_->SetSectionView(section->isChecked(),reverse->isChecked());
    });
    workPlaneDock_->SetCreateHandler([this] { HandleWorkPlaneToolKey(Qt::Key_Return, nullptr); });
    workPlaneDock_->SetCancelHandler([this] { HandleWorkPlaneToolKey(Qt::Key_Escape, nullptr); });
    // 欄が変わるたびに、作る前の平面を3Dへ下見として出す(D-24)。
    workPlaneDock_->SetChangedHandler([this] { RefreshWorkPlanePreview(); });
    InstallWorkPlaneRoleInputs(*this,*workPlaneDock_,[this] { RefreshWorkPlaneDock(); RefreshWorkPlanePreview(); });

    // 作図の棚(V1 の「作図」タブ)。円弧の作り方・補助線・指定点・数値で線を作る。
    drawingDock_ = new V2DrawingDock(this);
    InstallSelectionRoleInputs(*this,*drawingDock_,2);
    drawingDock_->SetSettingsHandler(
        [this](const kachakacha::v2::modeling::ToolSettings& settings) {
            ApplyToolSettings(settings);
        });
    drawingDock_->SetCreateWireHandler([this] { CreateWireFromDock(); });
    // 核に無い作り方のカードを押したら、理由を状態行へ(「押せるが何も起きない」を作らない)。
    drawingDock_->SetBlockedMethodHandler([this](const QString& reasonJa) { SetStatus(reasonJa); });
    // 作り方カードが名指しした入力欄を、3D の入力列で先に選んでおく(D-02 の「直径指定」)。
    drawingDock_->SetCursorFieldHandler([this](const QString& fieldId) {
        if (viewport_ != nullptr) {
            viewport_->SetPreferredCursorField(fieldId);
        }
    });
    // 共通の枠(C-10): スナップは状態行の Snap と同じ値。キャンセル・確定は 3D で
    // Esc・Enter を押したのと同じ道(窓の道具のキーの受け口も通る)。
    drawingDock_->SetSnapChecked(snapEnabled_);
    drawingDock_->SetSnapHandler([this](bool on) {
        if (on != snapEnabled_) {
            ToggleSnap();
        }
    });
    drawingDock_->SetCancelHandler([this] { SendKeyToViewport(Qt::Key_Escape); });
    drawingDock_->SetConfirmHandler([this] { SendKeyToViewport(Qt::Key_Return); });

    // グリッドの棚と表示の棚(V1 のグリッド欄・表示タブ)。見え方だけで、文書は変えない。
    gridDock_ = new V2GridDock(this);
    gridDock_->SetApplyHandler([this](const V2GridChoice& choice) { ApplyGridChoice(choice); });
    gridDock_->SetPickOriginHandler([this] { RunCommand("grid.move_origin"); });
    gridDock_->SetPickAngleHandler([this] { AlignGridByClick(); });
    displayDock_ = new V2DisplayDock(this);
    displayDock_->SetApplyHandler(
        [this](const V2DisplayChoice& choice) { ApplyDisplayChoice(choice); });
    displayDock_->SetStageHandler(
        [this](kachakacha::v2::app::DisplayStage stage) { ApplyDisplayStage(stage); });

    BuildOutputShelves();

    RefreshCornerDock();
    RefreshFabricationDock();

    operationDock_ = new QDockWidget(QStringLiteral("現在の操作"), this);
    operationDock_->setObjectName(QStringLiteral("currentOperationDock"));
    operationDock_->setFeatures(QDockWidget::NoDockWidgetFeatures);
    operationDock_->setMinimumWidth(280);
    operationHost_ = new V2OperationPanelHost(operationDock_);
    for (const auto shelf : kachakacha::v2::app::AllShelves()) {
        if (shelf == kachakacha::v2::app::Shelf::Grid) continue;
        if (QDockWidget* source = DockForShelf(shelf); source != nullptr
            && source->widget() != nullptr) {
            // 中身は統合パネルへ移す。空になった元Dockを表示したままにすると、
            // Qtの初期位置(左上 0,0 / 100x30)へ全Dockが重なって文字が潰れる。
            source->hide();
            operationHost_->AddPage(shelf, source->widget());
        }
    }
    operationHost_->SetActionLookup([this](std::string_view id){return ActionFor(id);});
    operationHost_->SetToolHandler([this](auto mode,const auto& tool) {
        if (Mode()!=mode) SetMode(mode);
        RunRibbonVariant(tool);
    });
    operationDock_->setWidget(operationHost_);
    ArrangeRightDocks(*this, gridDock_, operationDock_);
    RefreshRightShelves();
}

//! 部品の棚と型紙の下見。BuildRightShelves の続き。
void V2MainWindow::BuildOutputShelves()
{
    // 部品の棚(V1 の部品タブ)。部品モードだけ道具の設定が右に無かった。
    partDock_ = new V2PartDock(this);
    partDock_->SetRunHandler([this](const char* command) { RunCommand(command); });
    partDock_->SetParameterHandler(
        [this](kachakacha::v2::app::ParameterId id, double value) {
            (void)parameterDock_->Apply(id, QString::number(value, 'f', 3));
        });
    partDock_->SetPlacementHandler(
        [this](kachakacha::v2::fabrication::ThicknessPlacement value) {
            thicknessPlacement_ = value;
            SetStatus(QStringLiteral("厚みの付け方: %1")
                    .arg(QString::fromUtf8(
                        kachakacha::v2::fabrication::ThicknessPlacementNameJa(value))));
        });

    // 押し出しの棚。押し出しの最中だけ出す(オーナー指示 2026-09-14 §7)。
    // 窓で全部決めてから作る道をやめ、右で見ながら決められるようにする。
    BuildSurfaceDock();

    InstallContactPicker(*viewport_, [this](const QPointF& point) { return PickContactRegion(point); });
    booleanDock_ = new V2BooleanDock(this);
    booleanDock_->SetOperationHandler(
        [this](kachakacha::v2::app::BooleanKind kind) { ChooseBooleanOperation(kind); });
    booleanDock_->SetActivateHandler(
        [this](kachakacha::v2::app::BooleanSlot slot) { ActivateBooleanSlot(slot); });
    booleanDock_->SetClearHandler(
        [this](kachakacha::v2::app::BooleanSlot slot) { ClearBooleanSlot(slot); });
    booleanDock_->SetContactHandlers([this] { RefreshBooleanAll(); }, [this] { SwapContactInputs(); });
    booleanDock_->SetActionHandlers([this] { ConfirmBoolean(); },
        [this] {
            EndBoolean(true);
            SetStatus(QStringLiteral("足す・引く: やめました。"));
        });

    BuildThickenDock();
    // 面の編集(合わせる・つなぐ・整える・対称・U/V 線・面へ投影)。状態と棚は道具が持つ。
    surfaceEdit_ = std::make_unique<V2SurfaceEditTool>(*this);
    // 面の解析(ゼブラ・曲率・U/V 線・曲率コーム・境目・ずれ、製作性の目安)。
    surfaceAnalysis_ = std::make_unique<V2SurfaceAnalysisTool>(*this);
    // 立体を作る(回転体・ロフト立体・スイープ、P-08/P-09)。状態と棚は道具が持つ。
    solidTool_ = std::make_unique<V2SolidTool>(*this);
    // 辺の丸め・面取り(P-12)。状態と棚は道具が持つ。
    edgeFinishTool_ = std::make_unique<V2EdgeFinishTool>(*this);
    // シェル・分割(P-13)。状態と棚は道具が持つ。
    shellSplitTool_ = std::make_unique<V2ShellSplitTool>(*this);
    // トリム・延長・分割(線の上に置いて押す。Inventor の手順)。
    hoverEdit_ = std::make_unique<V2HoverEditTool>(*this);
    gptSurface_ = std::make_unique<V2GptSurfaceTool>(*this);
    gptFabrication_ = std::make_unique<V2GptFabricationTool>(*this);
    loopFaces_ = std::make_unique<V2LoopFacesTool>(*this);
    viewport_->SetEditClickCallback([this](const QPointF& position) {
        return hoverEdit_ != nullptr && hoverEdit_->Click(position);
    });

    extrudeDock_ = new V2ExtrudeDock(this);
    V2StockPanel::Of(*extrudeDock_).Bind(*this,[this]{RefreshExtrudeFromDock();});
    extrudeDock_->SetDistanceHandler([this](double value) { UpdateExtrudePreview(value); });
    extrudeDock_->SetOptionHandler([this] { RefreshExtrudeFromDock(); });
    extrudeDock_->SetActionHandlers([this] { ConfirmExtrude(); },
        [this] {
            EndExtrudePreview(true);
            SetStatus(QStringLiteral("押し出し: やめました。"));
        },
        [this] { EditExtrudeWithDialog(); });
    extrudeDock_->SetReselectHandlers([this] { ReselectExtrudeInput(true); },
        [this] { ReselectExtrudeInput(false); });

    // 型紙の下見。出す前に紙の形で見る。見ないまま出すと、
    // 紙に収まっていないことに、印刷してから気づく。
    patternDock_ = new V2PatternDock(this);

    // 数の棚。板厚などは、変えられないと使えない。はじめから出しておく。
    parameterDock_ = new V2ParameterDock(this);
    parameterDock_->SetDiagnosticSink([this](const QString& text) {
        AddDiagnostic(text);
        SetStatus(text);
    });
    parameterDock_->SetChangedHandler([this] {
        RefreshCornerDock();
        RefreshFabricationDock();
        RefreshPartDock();
        if (approxShelfShown_ && AdoptFabricationChoice()) { RefreshApproxAll(); }
        // 板厚を数の棚から直したときも、厚みの道具の欄と下見をそろえる。
        if(const auto amount=ChangedThickenAmount(*thicken_,parameterDock_->Values())) {
            thicken_->input.thicknessMm=*amount;
            RefreshThickenAll();
        }
    });
    fabricationDock_->SetParameterHandler(
        [this](kachakacha::v2::app::ParameterId id, double value) {
            (void)parameterDock_->Apply(id, QString::number(value, 'f', 3));
        });
    cornerDock_->SetSizeHandler([this](double value) {
        (void)parameterDock_->Apply(kachakacha::v2::app::ParameterId::CornerSize,
            QString::number(value, 'f', 3));
    });
}

//! 「厚み」の棚(指示書 matrix P-10)。BuildOutputShelves から切り出した
//! (1関数100行の門)。
void V2MainWindow::BuildThickenDock()
{
    thickenDock_ = new V2ThickenDock(this);
    V2StockPanel::Of(*thickenDock_).Bind(*this,[this]{RefreshThickenAll();});
    thickenDock_->inspectRefusal = [this] { InspectThickenRefusal(); };
    thickenDock_->ContactStop()->changed = [this] { RefreshThickenAll(); };
    thickenDock_->chooseLinearExtrusion = [this] { SwitchExtrusionDirectionMode(); };
    thickenDock_->changeDirection = [this](auto direction) {
        if (thicken_->input.direction == direction) return;
        thicken_->input.direction = direction;
        if (direction) thicken_->input.sideMethod = kachakacha::v2::domain::ThickenSideMethod::Legacy;
        RefreshThickenAll();
    };
    thickenDock_->changeNormalDirection = [this](bool reversed) {
        if (thicken_->reverseNormal == reversed) return;
        thicken_->reverseNormal = reversed;
        RefreshThickenAll();
    };
    thickenDock_->SetReselectHandler([this] { ReselectThicken(); });
    thickenDock_->SetPlacementHandler(
        [this](kachakacha::v2::fabrication::ThicknessPlacement value) {
            ChooseThickenPlacement(value);
        });
    thickenDock_->SetToPlaneHandler([this] { ChooseThickenToPlane(); });
    thickenDock_->SetTargetHandler(
        [this](const kachakacha::v2::base::EntityId& id) { ChooseThickenTarget(id); });
    thickenDock_->SetThicknessHandler([this](double value) { ApplyThickenThicknessMm(value); });
    thickenDock_->SetOutputHandler([this] {
        if (thicken_->outcome.available) ShowSolidOutputPreview(*viewport_, thicken_->builtMesh, thickenDock_->OutputMode());
        RefreshThickenDock();
    });
    thickenDock_->SetCorrectionHandler([this](bool corrected, auto method) {
        if (thicken_->input.correctOpposite == corrected && thicken_->input.sideMethod == method) return;
        thicken_->input.correctOpposite = corrected;
        thicken_->input.sideMethod = method;
        RefreshThickenAll();
    });
    thickenDock_->SetActionHandlers([this] { ConfirmThicken(); },
        [this] {
            EndThicken(true);
            SetStatus(QStringLiteral("厚み: やめました。"));
        });
}

//! 「面を作る」の棚を作って配線する(作っている最中だけ出す。UI の正本)。
void V2MainWindow::BuildSurfaceDock()
{
    surfaceDock_ = new V2SurfaceDock(this);
    surfaceDock_->SetMethodHandler(
        [this](kachakacha::v2::modeling::GuideSurfaceMethod method) {
            ChooseSurfaceMethod(method);
        });
    surfaceDock_->SetActivateHandler([this](kachakacha::v2::modeling::ChainRole slot) {
        ActivateSurfaceSlot(slot);
    });
    surfaceDock_->SetClearHandler([this](kachakacha::v2::modeling::ChainRole slot) {
        ClearSurfaceSlot(slot);
    });
    surfaceDock_->SetOrderingHandler(
        [this](kachakacha::v2::app::SurfaceOrdering ordering) {
            ChooseSurfaceOrdering(ordering);
        });
    surfaceDock_->SetMoveSectionHandler([this](int from, int to) {
        MoveSurfaceSection(from, to);
    });
    // 一覧の 1 行を外す / 向き反転(可変長の欄。3D でもう一度押すのと同じ結果)。
    const auto entryAt = [this](kachakacha::v2::modeling::ChainRole slot, int row) {
        const auto& entries = slot == kachakacha::v2::modeling::ChainRole::Section
            ? kachakacha::v2::app::SurfaceSectionOrder(surfaceInput_)
            : kachakacha::v2::app::SurfaceSlotEntries(surfaceInput_, slot);
        return row >= 0 && row < static_cast<int>(entries.size())
            ? entries[static_cast<std::size_t>(row)]
            : kachakacha::v2::base::EntityId{};
    };
    surfaceDock_->SetRemoveEntryHandler(
        [this, entryAt](kachakacha::v2::modeling::ChainRole slot, int row) {
            const auto id = entryAt(slot, row);
            if (id.IsNil()) {
                return;
            }
            surfaceInput_ = kachakacha::v2::app::WithoutSurfaceEntries(surfaceInput_, {id});
            ReclassifySurfaceRoles();
            MirrorSurfaceEntriesToSelection();
            RefreshSurfacePreview();
            RefreshSurfaceRoleLabels();
            RefreshSurfaceDock();
        });
    surfaceDock_->SetFlipEntryHandler(
        [this, entryAt](kachakacha::v2::modeling::ChainRole slot, int row) {
            const auto id = entryAt(slot, row);
            if (id.IsNil()) {
                return;
            }
            surfaceInput_ = kachakacha::v2::app::WithEntryReversedToggled(surfaceInput_, id);
            RefreshSurfacePreview();
            RefreshSurfaceRoleLabels();
            RefreshSurfaceDock();
        });
    // 境界の辺ごとの連続条件と支持面(境界面・四辺面)。
    surfaceDock_->SetContinuityHandler(
        [this](int row, kachakacha::v2::modeling::SurfaceContinuity order) {
            if (row < 0 || row >= static_cast<int>(surfaceInput_.boundaries.size())) {
                return;
            }
            surfaceInput_ = kachakacha::v2::app::WithEdgeContinuity(surfaceInput_,
                surfaceInput_.boundaries[static_cast<std::size_t>(row)], order);
            RefreshSurfacePreview();
            RefreshSurfaceDock();
        });
    surfaceDock_->SetPickSupportHandler([this](int row) {
        if (row < 0 || row >= static_cast<int>(surfaceInput_.boundaries.size())) {
            return;
        }
        surfaceInput_.supportPickFor = surfaceInput_.boundaries[static_cast<std::size_t>(row)];
        RefreshSurfaceRoleLabels();RefreshSurfaceDock();
        SetStatus(QStringLiteral("面を作る: 3D で隣の面(支持面)を押してください。"));
    });
    // おまかせ: 一覧の行の役割(自動/断面/ガイド/境界/通る線/中心線)、他の候補、おまかせに戻す。
    surfaceDock_->SetEntryRoleHandler([this, entryAt](kachakacha::v2::modeling::ChainRole slot,
                                          int row, kachakacha::v2::app::WireRoleChoice role) {
        SetSurfaceWireRole(entryAt(slot, row), role);
    });
    surfaceDock_->SetRoleAssistHandlers([this] { ResumeSurfaceAutoRoles(); },
        [this](int index) { UseSurfaceCandidate(index); });
    surfaceDock_->SetFourEdgeStyleHandler(
        [this](kachakacha::v2::modeling::FourEdgeStyle style) {
            surfaceInput_.fourEdgeStyle = style;
            RefreshSurfacePreview();
            RefreshSurfaceDock();
        });
    surfaceDock_->SetOffsetDistanceHandler([this](double distance){
        surfaceInput_.offsetDistanceMm=distance;RefreshSurfacePreview();RefreshSurfaceDock();
    });
    surfaceDock_->SetActionHandlers([this] { ConfirmSurface(); },
        [this] {
            EndSurfacePreview(true);
            SetStatus(QStringLiteral("面を作る: やめました。"));
        },
        [this] { ResetSurfaceInput(); });

}
