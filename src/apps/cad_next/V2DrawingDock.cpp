#include "V2NumericSpinBox.h"
#include "V2DrawingDock.h"
#include "V2TrimSourcePolicy.h"
#include "V2ToolIcons.h"
#include <QSize>
#include "V2PanelFrame.h"

#include <QAbstractButton>
#include <QCheckBox>
#include <QComboBox>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QFrame>
#include <QFont>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QObject>
#include <QPushButton>
#include <QScrollArea>
#include <QString>
#include <QTabWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>

#include <cstddef>
#include <string>
#include <utility>
#include <vector>
#include <string_view>

namespace {

//! 作り方カードを 1 行に並べる枚数。380px の棚に収まる数。
constexpr int kMethodCardsPerRow = 3;

using kachakacha::v2::app::DirectWireIsPlanar;
using kachakacha::v2::app::DirectWireKind;
using kachakacha::v2::app::DirectWireKinds;
using kachakacha::v2::app::DirectWirePointCount;
using kachakacha::v2::app::DirectWireRequest;
using kachakacha::v2::geometry::Vector3;
using kachakacha::v2::modeling::ArcMode;
using kachakacha::v2::modeling::ToolSettings;

constexpr double kPi = 3.14159265358979323846;

[[nodiscard]] QString Text(std::string_view value)
{
    return QString::fromUtf8(std::string(value).c_str());
}

QWidget* DrawingPanel(QWidget* body, QTabWidget* modes, QPushButton* cancel,
    QPushButton* confirm, QPushButton* create)
{
    auto* footer = new QWidget(body->parentWidget());
    auto* row = new QHBoxLayout(footer);
    row->setContentsMargins(6, 4, 6, 4);
    row->addWidget(cancel);
    row->addStretch(1);
    row->addWidget(confirm);
    row->addWidget(create);
    create->hide();
    QObject::connect(modes, &QTabWidget::currentChanged, footer,
        [confirm, create](int index) {
            confirm->setVisible(index == 0);
            create->setVisible(index == 1);
        });
    return MakeScrollableToolPanel(body, footer);
}

} // namespace

V2DrawingDock::V2DrawingDock(QWidget* parent)
    : QDockWidget(QStringLiteral("作図"), parent)
{
    setObjectName(QStringLiteral("drawingDock"));
    body_ = new QWidget(this);
    auto* layout = new QVBoxLayout(body_);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(8);

    activeTool_ = new QLabel(body_);
    activeTool_->setObjectName(QStringLiteral("activeDrawingTool"));
    QFont activeFont = activeTool_->font();
    activeFont.setBold(true);
    activeFont.setPointSize(activeFont.pointSize() + 2);
    activeTool_->setFont(activeFont);
    activeTool_->setText(QStringLiteral("使用中: 選択"));
    layout->addWidget(activeTool_);

    inputModes_ = new QTabWidget(body_);
    inputModes_->setObjectName(QStringLiteral("drawingInputModes"));
    inputModes_->setDocumentMode(true);
    layout->addWidget(inputModes_, 1);

    auto* interactivePage = new QWidget(inputModes_);
    auto* interactiveLayout = new QVBoxLayout(interactivePage);
    interactiveLayout->setContentsMargins(4, 8, 4, 4);
    interactiveLayout->setSpacing(6);

    toolTitle_ = MakePanelSectionTitle(interactivePage, QStringLiteral("入力"));
    interactiveLayout->addWidget(toolTitle_);
    toolForm_ = new QFormLayout();
    toolForm_->setContentsMargins(0, 0, 0, 0);
    toolForm_->setSpacing(3);
    BuildArcRows(toolForm_);
    interactiveLayout->addLayout(toolForm_);

    // 作り方カード(正本の methods)。作り方を先に選び、必要な欄だけを出す。
    methodTitle_ = MakePanelSectionTitle(interactivePage, QStringLiteral("作り方"));
    interactiveLayout->addWidget(methodTitle_);
    methodRow_ = new QWidget(interactivePage);
    // 横一列に並べると 380px の棚で 4 枚目(円弧の「始点接線・半径・中心角」)が切れて
    // 横スクロールが出る(PC 1.5 倍 2026-09-19)。3 枚ごとに折り返す升目にする。
    methodLayout_ = new QGridLayout(methodRow_);
    methodLayout_->setContentsMargins(0, 0, 0, 0);
    methodLayout_->setSpacing(4);
    interactiveLayout->addWidget(methodRow_);
    // 決める欄が無い道具のときに、代わりに出す一文。
    // 空の棚を出すと「壊れた」ようにしか見えない。作り方があれば、そのカードの一文。
    hint_ = new QLabel(interactivePage);
    hint_->setObjectName(QStringLiteral("drawingNextStep"));
    hint_->setWordWrap(true);
    interactiveLayout->addWidget(hint_);

    interactiveLayout->addWidget(MakePanelSectionTitle(interactivePage, QStringLiteral("オプション")));
    interactiveLayout->addWidget(v2ui::MakeTrimKeepOriginal(interactivePage, "trimKeepOriginal"));
    construction_ = new QCheckBox(QStringLiteral("補助線として作図"), interactivePage);
    interactiveLayout->addWidget(construction_);
    keepPoints_ = new QCheckBox(QStringLiteral("指定した点を作図点として残す"), interactivePage);
    interactiveLayout->addWidget(keepPoints_);
    // ベジェだけ: 制御点を順に結んだ折れ線を補助線として残す(D-11)。
    controlPolygon_ = new QCheckBox(QStringLiteral("制御多角形を補助線として残す"), interactivePage);
    interactiveLayout->addWidget(controlPolygon_);
    QObject::connect(construction_, &QCheckBox::toggled, this, [this] { EmitSettings(); });
    QObject::connect(keepPoints_, &QCheckBox::toggled, this, [this] { EmitSettings(); });
    QObject::connect(controlPolygon_, &QCheckBox::toggled, this, [this] { EmitSettings(); });

    BuildCommonAndActions(interactiveLayout, interactivePage);
    inputModes_->addTab(interactivePage, QStringLiteral("画面で作図"));

    auto* coordinatePage = new QWidget(inputModes_);
    auto* coordinateLayout = new QVBoxLayout(coordinatePage);
    coordinateLayout->setContentsMargins(4, 8, 4, 4);
    coordinateLayout->setSpacing(6);
    auto* wireTitle = new QLabel(QStringLiteral("座標と寸法を入力"), coordinatePage);
    coordinateLayout->addWidget(wireTitle);
    wireForm_ = new QFormLayout();
    wireForm_->setContentsMargins(0, 0, 0, 0);
    wireForm_->setSpacing(3);
    BuildDirectWireRows(wireForm_);
    coordinateLayout->addLayout(wireForm_);

    createWire_ = new QPushButton(coordinatePage);
    createWire_->setObjectName(QStringLiteral("drawingCreateCoordinates"));
    QObject::connect(createWire_, &QPushButton::clicked, this, [this] { PressCreateWire(); });
    coordinateLayout->addWidget(createWire_);
    message_ = new QLabel(coordinatePage);
    message_->setWordWrap(true);
    coordinateLayout->addWidget(message_);
    coordinateLayout->addStretch(1);
    inputModes_->addTab(coordinatePage, QStringLiteral("座標で作成"));
    QObject::connect(inputModes_, &QTabWidget::currentChanged, this,
        [this] { ApplyDirectWireVisibility(); });
    // 棚の中身は巻物にする。欄が多い棚の最小幅で右の棚全体が広がり、
    // 画面(作図の場所)が狭くなって入力列が画面の外へ寄っていた。
    setWidget(DrawingPanel(body_, inputModes_, cancel_, confirm_, createWire_));
    ApplyArcVisibility();
    ApplyDirectWireVisibility();
    ApplyToolRows();
}

//! 共通(スナップ)と、下のキャンセル・確定(道具の棚の共通の枠、C-10)。
//! コンストラクタを 100 行以内に保つために分けた。
void V2DrawingDock::BuildCommonAndActions(QVBoxLayout* layout, QWidget* page)
{
    // 共通(正本の作図の棚: どの道具でも同じもの)。スナップは状態行の Snap と同じ切り替え。
    layout->addWidget(MakePanelSectionTitle(page, QStringLiteral("共通")));
    snap_ = new QCheckBox(QStringLiteral("スナップ有効"), page);
    snap_->setChecked(true);
    snap_->setToolTip(QStringLiteral("点・線の端・交点へ吸い付けます。状態行の Snap と同じ切り替えで、"
                                     "S を押している間だけ止めることもできます。"));
    layout->addWidget(snap_);
    auto* selectHelp = new QLabel(QStringLiteral("作図中も Ctrl＋クリックで線分を選択、Deleteで削除。\nCtrl＋ドラッグはワイヤー全体を範囲選択します。"), page);
    selectHelp->setWordWrap(true);
    selectHelp->setToolTip(QStringLiteral("作図途中の点・数値は残ります。重なる線は右クリックの候補から選べます。"));
    layout->addWidget(selectHelp);
    QObject::connect(snap_, &QCheckBox::toggled, this, [this](bool on) {
        if (!loading_ && snapHandler_) {
            snapHandler_(on);
        }
    });

    layout->addStretch(1);
    // キャンセル・確定(共通の枠)。3D で Esc・Enter を押したのと同じ道を通る
    // (Ctrl やキーを知らなくても、マウスだけで折れ線を締めたり、やめたりできる)。
    layout->addLayout(MakeCancelConfirmRow(page, &cancel_, &confirm_));
    confirm_->setToolTip(QStringLiteral("いま引いている線を締めて作ります(Enter と同じ)。"));
    QObject::connect(cancel_, &QPushButton::clicked, this, [this] {
        if (cancelHandler_) {
            cancelHandler_();
        }
    });
    QObject::connect(confirm_, &QPushButton::clicked, this, [this] {
        if (confirmHandler_) {
            confirmHandler_();
        }
    });
}

void V2DrawingDock::SetSnapChecked(bool on)
{
    if (snap_ == nullptr) {
        return;
    }
    loading_ = true;
    snap_->setChecked(on);
    loading_ = false;
}

bool V2DrawingDock::SnapChecked() const
{
    return snap_ != nullptr && snap_->isChecked();
}

void V2DrawingDock::SetSnapHandler(std::function<void(bool)> handler)
{
    snapHandler_ = std::move(handler);
}

void V2DrawingDock::SetCancelHandler(std::function<void()> handler)
{
    cancelHandler_ = std::move(handler);
}

void V2DrawingDock::SetConfirmHandler(std::function<void()> handler)
{
    confirmHandler_ = std::move(handler);
}

namespace {

[[nodiscard]] bool ClickIfUsable(QAbstractButton* button)
{
    if (button == nullptr || !button->isVisible() || !button->isEnabled()) {
        return false;   // 見えていない・押せないものは押せない。
    }
    button->click();
    return true;
}

} // namespace

bool V2DrawingDock::ClickSnap()
{
    return ClickIfUsable(snap_);
}

bool V2DrawingDock::ClickCancel()
{
    return ClickIfUsable(cancel_);
}

bool V2DrawingDock::ClickConfirm()
{
    return ClickIfUsable(confirm_);
}

void V2DrawingDock::SetTool(kachakacha::v2::modeling::DrawingTool tool)
{
    const bool changed = tool_ != tool;
    tool_ = tool;
    using Tool=kachakacha::v2::modeling::DrawingTool;
    if (auto* keep = body_->findChild<QCheckBox*>(QStringLiteral("trimKeepOriginal"))) {
        keep->setVisible(tool == Tool::Trim);
        if (changed && tool == Tool::Trim) keep->setChecked(false);
    }
    if(auto* role=body_->findChild<QWidget*>("transformSelectionRoles"))role->setVisible(
        tool==Tool::Move||tool==Tool::Copy||tool==Tool::Rotate||tool==Tool::Mirror||tool==Tool::Scale);
    if (changed) {
        inputModes_->setCurrentIndex(0);
        // 道具を替えた時だけ既定の入力方法を選ぶ。再描画で明示した3D直線を戻さない。
        const auto choose = [this](DirectWireKind kind) {
            const auto& kinds = DirectWireKinds();
            for (std::size_t i = 0; i < kinds.size(); ++i)
                if (kinds[i] == kind) { wireKind_->setCurrentIndex(static_cast<int>(i)); break; }
        };
        switch (tool) {
        case Tool::Line: choose(DirectWireKind::PlanarLine); break;
        case Tool::Rectangle: choose(DirectWireKind::PlanarRectangle); break;
        case Tool::Circle: choose(DirectWireKind::PlanarCircle); break;
        case Tool::Arc: choose(DirectWireKind::PlanarArc); break;
        case Tool::Bezier: choose(DirectWireKind::PlanarBezier); break;
        default: break;
        }
        message_->clear();
    }
    ApplyDirectWireVisibility();
    ApplyToolRows();
}

QString V2DrawingDock::HintText() const
{
    return hint_ == nullptr ? QString() : hint_->text();
}

QString V2DrawingDock::ActiveToolText() const
{
    return activeTool_ == nullptr ? QString() : activeTool_->text();
}

int V2DrawingDock::InputModeIndex() const
{
    return inputModes_ == nullptr ? -1 : inputModes_->currentIndex();
}

void V2DrawingDock::SetInputModeIndex(int index)
{
    if (inputModes_ != nullptr && index >= 0 && index < inputModes_->count()) {
        inputModes_->setCurrentIndex(index);
    }
}

//! いまの道具で意味のある欄だけを出す。決め方は core(app/DrawingShelfRows)。
void V2DrawingDock::ApplyToolRows()
{
    const auto rows = kachakacha::v2::app::DrawingShelfRowsFor(tool_);
    // 見出しに道具の名前を入れる。「作図」だけでは、どの道具の欄か読めない。
    setWindowTitle(QString::fromStdString(
        kachakacha::v2::app::DrawingShelfTitleJa(tool_)));
    RebuildMethodCards();
    if (rows.arc) {
        // 半径と中心角は、さらに作り方で決まる。二重に決めない。
        ApplyArcVisibility();
    } else {
        toolForm_->setRowVisible(arcRadius_, false);
        toolForm_->setRowVisible(arcSweep_, false);
        toolForm_->setRowVisible(arcFlip_, false);
    }
    // 倍率はスケールの「倍率」のときだけ(基準の2点のときは点が倍率を決める)。
    toolForm_->setRowVisible(scaleFactor_,
        rows.scale && scaleMode_ == kachakacha::v2::modeling::ScaleMode::Factor);
    construction_->setVisible(rows.construction);
    keepPoints_->setVisible(rows.keepPoints);
    controlPolygon_->setVisible(rows.controlPolygon);
    toolTitle_->setVisible(rows.arc || rows.scale);
    // 一文はいつも出す。作り方があればそのカードの一文、無ければ道具の使い方。
    if (methodIndex_ >= 0 && methodIndex_ < static_cast<int>(methodCards_.size())) {
        hint_->setText(Text(methodCards_[static_cast<std::size_t>(methodIndex_)].hintJa));
    } else {
        hint_->setText(Text(kachakacha::v2::app::DrawingToolHintJa(tool_)));
    }
    hint_->setVisible(true);
}

//! いまの道具のカードを並べ直す。何を並べるかは core(app/DrawingMethodCards)。
void V2DrawingDock::RebuildMethodCards()
{
    for (QToolButton* button : methodButtons_) {
        methodLayout_->removeWidget(button);
        delete button;
    }
    methodButtons_.clear();
    methodCards_ = kachakacha::v2::app::DrawingMethodCardsFor(tool_);
    ToolSettings now;
    now.arcMode = arcMode_;
    now.circleMode = circleMode_;
    now.splineMode = splineMode_;
    now.scaleMode = scaleMode_;
    methodIndex_ = kachakacha::v2::app::CurrentDrawingMethodIndex(tool_, now);
    for (std::size_t index = 0; index < methodCards_.size(); ++index) {
        const auto& card = methodCards_[index];
        auto* button = new QToolButton(methodRow_);
        button->setObjectName(QStringLiteral("drawingMethodCard"));
        button->setText(Text(card.labelJa));
        button->setCheckable(true);
        button->setAutoRaise(false);
        button->setIcon(V2ToolIcon({},kachakacha::v2::modeling::DrawingToolNameJa(tool_),static_cast<int>(index)));
        button->setIconSize(QSize(24,24));
        button->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
        button->setMinimumHeight(52);
        button->setFocusPolicy(Qt::StrongFocus);
        button->setAccessibleName(Text(card.labelJa));
        button->setToolTip(Text(card.Blocked() ? card.blockedReasonJa : card.hintJa));
        button->setEnabled(!card.Blocked());
        button->setChecked(static_cast<int>(index) == methodIndex_);
        const int at = static_cast<int>(index);
        QObject::connect(button, &QToolButton::clicked, this, [this, at] { ChooseMethod(at); });
        methodLayout_->addWidget(button, at / kMethodCardsPerRow, at % kMethodCardsPerRow);
        button->show();   // 親が見えたあとに作った子は show() まで見えない(HP-DM)
        methodButtons_.push_back(button);
    }
    methodRow_->setVisible(!methodCards_.empty());
    methodTitle_->setVisible(!methodCards_.empty());
}

//! カードを押した。円弧なら作り方(ArcMode)が変わる。押せないカードは理由を言う。
void V2DrawingDock::ChooseMethod(int index)
{
    if (index < 0 || index >= static_cast<int>(methodCards_.size())) {
        return;
    }
    const auto& card = methodCards_[static_cast<std::size_t>(index)];
    if (card.Blocked()) {
        if (blockedMethodHandler_) {
            blockedMethodHandler_(Text(card.blockedReasonJa));
        }
        return;
    }
    methodIndex_ = index;
    for (std::size_t at = 0; at < methodButtons_.size(); ++at) {
        methodButtons_[at]->setChecked(static_cast<int>(at) == index);
    }
    hint_->setText(Text(card.hintJa));
    // カードが欄を名指ししていれば、カーソル横の入力列でその欄を選んでおく
    // (円の「直径指定」→ 直径)。押しても何も起きないカードを作らない。
    if (cursorFieldHandler_) {
        cursorFieldHandler_(Text(card.cursorFieldId));
    }
    if (card.arcMode.has_value() && *card.arcMode != arcMode_) {
        arcMode_ = *card.arcMode;
        ApplyArcVisibility();
        EmitSettings();
    }
    if (card.circleMode.has_value() && *card.circleMode != circleMode_) {
        circleMode_ = *card.circleMode;
        EmitSettings();
    }
    if (card.splineMode.has_value() && *card.splineMode != splineMode_) {
        splineMode_ = *card.splineMode;
        EmitSettings();
    }
    if (card.scaleMode.has_value() && *card.scaleMode != scaleMode_) {
        scaleMode_ = *card.scaleMode;
        toolForm_->setRowVisible(scaleFactor_,
            scaleMode_ == kachakacha::v2::modeling::ScaleMode::Factor);
        EmitSettings();
    }
}

QToolButton* V2DrawingDock::MethodButton(const QString& labelJa) const
{
    for (QToolButton* button : methodButtons_) {
        if (button->text() == labelJa) {
            return button;
        }
    }
    return nullptr;
}

std::vector<QString> V2DrawingDock::MethodLabels() const
{
    std::vector<QString> labels;
    for (QToolButton* button : methodButtons_) {
        labels.push_back(button->text());
    }
    return labels;
}

QString V2DrawingDock::CurrentMethodLabel() const
{
    if (methodIndex_ < 0 || methodIndex_ >= static_cast<int>(methodButtons_.size())) {
        return QString();
    }
    return methodButtons_[static_cast<std::size_t>(methodIndex_)]->text();
}

bool V2DrawingDock::MethodEnabled(const QString& labelJa) const
{
    QToolButton* button = MethodButton(labelJa);
    return button != nullptr && button->isVisible() && button->isEnabled();
}

QString V2DrawingDock::MethodTip(const QString& labelJa) const
{
    QToolButton* button = MethodButton(labelJa);
    return button == nullptr ? QString() : button->toolTip();
}

bool V2DrawingDock::ClickMethod(const QString& labelJa)
{
    QToolButton* button = MethodButton(labelJa);
    if (button == nullptr || !button->isVisible()) {
        return false;
    }
    if (!button->isEnabled()) {
        // 押せない理由を言う(押したことにはしない)。
        for (std::size_t index = 0; index < methodButtons_.size(); ++index) {
            if (methodButtons_[index] == button) {
                ChooseMethod(static_cast<int>(index));
            }
        }
        return false;
    }
    button->click();
    return true;
}

void V2DrawingDock::SetBlockedMethodHandler(std::function<void(const QString&)> handler)
{
    blockedMethodHandler_ = std::move(handler);
}

void V2DrawingDock::SetCursorFieldHandler(std::function<void(const QString&)> handler)
{
    cursorFieldHandler_ = std::move(handler);
}

void V2DrawingDock::BuildArcRows(QFormLayout* form)
{
    // 作り方(3点 / 始点・終点・半径 / 始点接線)はカードで決める。ここは値の欄だけ。
    arcRadius_ = new V2NumericSpinBox(body_);
    arcRadius_->setRange(0.001, 100000.0);
    arcRadius_->setDecimals(3);
    arcRadius_->setSingleStep(1.0);
    arcRadius_->setSuffix(QStringLiteral(" mm"));
    arcRadius_->setValue(10.0);
    form->addRow(QStringLiteral("半径"), arcRadius_);
    arcSweep_ = new V2NumericSpinBox(body_);
    arcSweep_->setRange(-360.0, 360.0);
    arcSweep_->setDecimals(3);
    arcSweep_->setSingleStep(5.0);
    arcSweep_->setSuffix(QStringLiteral(" 度"));
    arcSweep_->setValue(90.0);
    form->addRow(QStringLiteral("中心角"), arcSweep_);
    arcFlip_ = new QPushButton(QStringLiteral("曲がる側を反転（法線反転）"), body_);
    arcFlip_->setObjectName(QStringLiteral("arcFlipNormal"));
    form->addRow(QStringLiteral("向き"), arcFlip_);
    QObject::connect(arcFlip_, &QPushButton::clicked, this, [this] {
        arcSweep_->setValue(arcSweep_->value() == 0.0 ? -90.0 : -arcSweep_->value());
    });
    QObject::connect(arcRadius_, &QDoubleSpinBox::valueChanged, this,
        [this] { EmitSettings(); });
    QObject::connect(arcSweep_, &QDoubleSpinBox::valueChanged, this,
        [this] { EmitSettings(); });
    // スケールの倍率(D-22)。作り方が「倍率」のときだけ出す(基準の2点は点が決める)。
    scaleFactor_ = new V2NumericSpinBox(body_);
    scaleFactor_->setObjectName(QStringLiteral("drawingScaleFactor"));
    scaleFactor_->setRange(0.001, 1000.0);
    scaleFactor_->setDecimals(4);
    scaleFactor_->setSingleStep(0.1);
    scaleFactor_->setPrefix(QStringLiteral("× "));
    scaleFactor_->setValue(2.0);
    form->addRow(QStringLiteral("倍率"), scaleFactor_);
    QObject::connect(scaleFactor_, &QDoubleSpinBox::valueChanged, this,
        [this] { EmitSettings(); });
}

void V2DrawingDock::BuildDirectWireRows(QFormLayout* form)
{
    wireKind_ = new QComboBox(body_);
    wireKind_->setObjectName(QStringLiteral("drawingCoordinateKind"));
    for (const DirectWireKind kind : DirectWireKinds()) {
        wireKind_->addItem(Text(kachakacha::v2::app::DirectWireKindNameJa(kind)));
    }
    form->addRow(QStringLiteral("種類"), wireKind_);
    for (std::size_t index = 0; index < wirePoints_.size(); ++index) {
        wirePoints_[index] = AddVectorRow(form,
            QStringLiteral("点%1 mm").arg(static_cast<int>(index) + 1));
        for(std::size_t axis=0;axis<3;++axis)wirePoints_[index][axis]->setObjectName(
            QStringLiteral("drawingCoordinateP%1_%2").arg(index+1).arg(axis));
    }
    wireRadius_ = new V2NumericSpinBox(body_, V2NumericSpinBox::Precision::ModelGeometry);
    wireRadius_->setObjectName(QStringLiteral("drawingCoordinateRadius"));
    // 0 も入れられる。断るのは core(UI-D002)で、欄が黙って 0.001 に寄せない。
    wireRadius_->setRange(0.0, 100000.0);
    wireRadius_->setSingleStep(1.0);
    wireRadius_->setSuffix(QStringLiteral(" mm"));
    wireRadius_->setValue(10.0);
    form->addRow(QStringLiteral("半径"), wireRadius_);
    wireName_ = new QLineEdit(body_);
    form->addRow(QStringLiteral("名前"), wireName_);
    wireConstruction_ = new QCheckBox(QStringLiteral("補助線にする"), body_);
    form->addRow(wireConstruction_);
    QObject::connect(wireKind_, &QComboBox::currentIndexChanged, this,
        [this] { message_->clear(); ApplyDirectWireVisibility(); });
}

std::array<QDoubleSpinBox*, 3> V2DrawingDock::AddVectorRow(QFormLayout* form,
    const QString& label)
{
    auto* row = new QWidget(body_);
    auto* rowLayout = new QHBoxLayout(row);
    rowLayout->setContentsMargins(0, 0, 0, 0);
    rowLayout->setSpacing(2);
    std::array<QDoubleSpinBox*, 3> fields{};
    for (std::size_t index = 0; index < 3; ++index) {
        auto* field = new V2NumericSpinBox(row, V2NumericSpinBox::Precision::ModelGeometry);
        field->setRange(-100000.0, 100000.0);
        field->setAccessibleName(label+QStringLiteral(" %1").arg(index+1));
        field->setSingleStep(1.0);
        rowLayout->addWidget(field);
        fields[index] = field;
    }
    form->addRow(label, row);
    return fields;
}

void V2DrawingDock::ApplyArcVisibility()
{
    if (!kachakacha::v2::app::DrawingShelfRowsFor(tool_).arc) {
        return;   // 円弧の道具でないなら、この区画はそもそも出ていない。
    }
    const ArcMode mode = arcMode_;
    // 3点・中心から決めるときは半径も中心角も使わない(点が決める)。
    // 出したままにすると効くのか分からない。
    toolForm_->setRowVisible(arcRadius_,
        mode == ArcMode::EndpointsAndRadius || mode == ArcMode::StartTangent);
    toolForm_->setRowVisible(arcSweep_, mode == ArcMode::StartTangent);
    toolForm_->setRowVisible(arcFlip_, mode == ArcMode::StartTangent || mode == ArcMode::EndpointsAndRadius);
}

void V2DrawingDock::ApplyDirectWireVisibility()
{
    const DirectWireRequest request = DirectWire();
    const int needed = DirectWirePointCount(request.kind);
    const bool planar = DirectWireIsPlanar(request.kind);
    const bool rectangle = request.kind == DirectWireKind::PlanarRectangle;
    activeTool_->setText(QStringLiteral("使用中: %1").arg(inputModes_->currentIndex() == 1
        ? Text(kachakacha::v2::app::DirectWireKindNameJa(request.kind))
        : Text(kachakacha::v2::modeling::DrawingToolNameJa(tool_))));
    wireName_->setPlaceholderText(rectangle ? QStringLiteral("空なら「矩形」") : QStringLiteral("空なら「数値の線」"));
    switch (request.kind) {
    case DirectWireKind::PlanarRectangle: createWire_->setText(QStringLiteral("対角2点で矩形を作る")); break;
    case DirectWireKind::PlanarCircle: createWire_->setText(QStringLiteral("中心と半径で円を作る")); break;
    case DirectWireKind::PlanarArc: createWire_->setText(QStringLiteral("3点で円弧を作る")); break;
    case DirectWireKind::PlanarBezier: createWire_->setText(QStringLiteral("4点でベジェを作る")); break;
    default: createWire_->setText(QStringLiteral("この座標で線を作る")); break;
    }
    for (std::size_t index = 0; index < wirePoints_.size(); ++index) {
        if (auto* label = qobject_cast<QLabel*>(wireForm_->labelForField(wirePoints_[index][0]->parentWidget()))) {
            label->setText(rectangle ? (index == 0 ? QStringLiteral("始点 U, V mm") : QStringLiteral("対角 U, V mm"))
                : QStringLiteral("点%1 mm").arg(index+1));
        }
        wireForm_->setRowVisible(wirePoints_[index][0]->parentWidget(),
            static_cast<int>(index) < needed);
        // 平面上は (u, v) の2つ。3つ目(z)は 3D のときだけ。
        wirePoints_[index][2]->setVisible(!planar);
    }
    wireForm_->setRowVisible(wireRadius_, request.kind == DirectWireKind::PlanarCircle);
}

void V2DrawingDock::EmitSettings()
{
    if (!loading_ && settingsHandler_) {
        settingsHandler_(Settings());
    }
}

ToolSettings V2DrawingDock::Settings() const
{
    ToolSettings settings;
    settings.arcMode = arcMode_;
    settings.circleMode = circleMode_;
    settings.splineMode = splineMode_;
    settings.scaleMode = scaleMode_;
    settings.scaleFactor = scaleFactor_->value();
    settings.radiusMm = arcRadius_->value();
    settings.sweepAngleRad = arcSweep_->value() * kPi / 180.0;
    settings.construction = construction_->isChecked();
    settings.keepPoints = keepPoints_->isChecked();
    settings.keepControlPolygon = controlPolygon_->isChecked();
    return settings;
}

void V2DrawingDock::SetSettings(const ToolSettings& settings)
{
    loading_ = true;
    arcMode_ = settings.arcMode;
    circleMode_ = settings.circleMode;
    splineMode_ = settings.splineMode;
    scaleMode_ = settings.scaleMode;
    scaleFactor_->setValue(settings.scaleFactor);
    arcRadius_->setValue(settings.radiusMm);
    arcSweep_->setValue(settings.sweepAngleRad * 180.0 / kPi);
    construction_->setChecked(settings.construction);
    keepPoints_->setChecked(settings.keepPoints);
    controlPolygon_->setChecked(settings.keepControlPolygon);
    loading_ = false;
    RebuildMethodCards();   // 円弧の作り方が変わったなら、押されたカードも変わる
    ApplyArcVisibility();
    toolForm_->setRowVisible(scaleFactor_, kachakacha::v2::app::DrawingShelfRowsFor(tool_).scale
            && scaleMode_ == kachakacha::v2::modeling::ScaleMode::Factor);
    EmitSettings();
}

void V2DrawingDock::SetSettingsHandler(std::function<void(const ToolSettings&)> handler)
{
    settingsHandler_ = std::move(handler);
}

DirectWireRequest V2DrawingDock::DirectWire() const
{
    DirectWireRequest request;
    const int index = wireKind_->currentIndex();
    const auto& kinds = DirectWireKinds();
    if (index >= 0 && index < static_cast<int>(kinds.size())) {
        request.kind = kinds[static_cast<std::size_t>(index)];
    }
    const bool planar = DirectWireIsPlanar(request.kind);
    for (const auto& row : wirePoints_) {
        request.points.push_back(Vector3{row[0]->value(), row[1]->value(),
            planar ? 0.0 : row[2]->value()});
    }
    request.radiusMm = wireRadius_->value();
    request.construction = wireConstruction_->isChecked();
    return request;
}

QString V2DrawingDock::DirectWireName() const
{
    return wireName_->text().trimmed();
}

void V2DrawingDock::SetDirectWire(const DirectWireRequest& request, const QString& name)
{
    const auto& kinds = DirectWireKinds();
    for (std::size_t index = 0; index < kinds.size(); ++index) {
        if (kinds[index] == request.kind) {
            wireKind_->setCurrentIndex(static_cast<int>(index));
        }
    }
    for (std::size_t index = 0; index < wirePoints_.size(); ++index) {
        const Vector3 point = index < request.points.size() ? request.points[index] : Vector3{};
        wirePoints_[index][0]->setValue(point.x);
        wirePoints_[index][1]->setValue(point.y);
        wirePoints_[index][2]->setValue(point.z);
    }
    wireRadius_->setValue(request.radiusMm);
    wireConstruction_->setChecked(request.construction);
    wireName_->setText(name);
    ApplyDirectWireVisibility();
}

void V2DrawingDock::SetCreateWireHandler(std::function<void()> handler)
{
    createWireHandler_ = std::move(handler);
}

void V2DrawingDock::PressCreateWire()
{
    if (createWireHandler_) {
        createWireHandler_();
    }
}

void V2DrawingDock::SetDirectWireKindIndex(int index)
{
    wireKind_->setCurrentIndex(index);
    ApplyDirectWireVisibility();
}

void V2DrawingDock::ShowMessage(const QString& text)
{
    message_->setText(text);
}

bool V2DrawingDock::ScaleFactorShown() const
{
    return scaleFactor_ != nullptr && scaleFactor_->isVisible() && scaleFactor_->isEnabled();
}

bool V2DrawingDock::TypeScaleFactor(double factor)
{
    if (!ScaleFactorShown()) {
        return false;
    }
    scaleFactor_->setValue(factor);
    return true;
}
