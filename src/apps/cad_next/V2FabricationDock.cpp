#include "V2NumericSpinBox.h"
#include "V2FabricationDock.h"
#include "V2PanelFrame.h"

#include "kachakacha/app/ApproxInput.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QObject>
#include <QPushButton>
#include <QSizePolicy>
#include <QSlider>
#include <QSpinBox>
#include <QScrollArea>
#include <QString>
#include <QTabWidget>
#include <QTabBar>
#include <QVBoxLayout>
#include <QWidget>

#include <string>
#include <utility>

using kachakacha::v2::app::FabricationChoice;
using kachakacha::v2::app::FabricationMethod;
using kachakacha::v2::app::ParameterId;
using kachakacha::v2::fabrication::FreezeOutput;

namespace {

//! 切る向きの欄の並び: 縦 / 横 / 自動 / U / V。値は 3 / 4 / 2 / 0 / 1(FabricationChoice::splitAxis)。
constexpr int kSplitAxisValues[5] = {3, 4, 2, 0, 1};
constexpr int kSplitAxisChoices = 5;

[[nodiscard]] QDoubleSpinBox* MakeCount(QWidget* parent, double minimum, double maximum)
{
    auto* field = new V2NumericSpinBox(parent);
    field->setRange(minimum, maximum);
    field->setDecimals(0);
    field->setSingleStep(1.0);
    return field;
}

[[nodiscard]] QDoubleSpinBox* MakeMm(QWidget* parent, double minimum, double maximum, double step)
{
    auto* field = new V2NumericSpinBox(parent);
    field->setRange(minimum, maximum);
    field->setDecimals(3);
    field->setSingleStep(step);
    field->setSuffix(QStringLiteral(" mm"));
    return field;
}

[[nodiscard]] QPushButton* MakeRun(QWidget* parent, const QString& text, const char* command,
    V2FabricationDock* dock)
{
    auto* button = new QPushButton(text, parent);
    button->setObjectName(QString::fromUtf8(command));
    QObject::connect(button, &QPushButton::clicked, dock, [dock, command] { dock->PressRun(command); });
    return button;
}

void PinFabricationAction(QWidget* footer, const char* name, QPushButton* confirm,
    V2FabricationDock* dock)
{
    auto* section = new QWidget(footer);
    section->setObjectName(QString::fromUtf8(name));
    auto* row = new QHBoxLayout(section);
    row->setContentsMargins(0, 0, 0, 0);
    auto* cancel = new QPushButton(section);
    MarkCancelConfirm(cancel, confirm);
    row->addWidget(cancel);
    row->addStretch(1);
    row->addWidget(confirm);
    QObject::connect(cancel, &QPushButton::clicked, dock,
        [dock] { dock->PressRun("selection.activate"); });
    footer->layout()->addWidget(section);
    section->hide();
}

} // namespace

V2FabricationDock::V2FabricationDock(QWidget* parent)
    : QDockWidget(QStringLiteral("製作"), parent)
{
    setObjectName(QStringLiteral("fabricationDock"));
    auto* body = new QWidget(this);
    actionFooter_ = new QWidget(this);
    auto* footerLayout = new QVBoxLayout(actionFooter_);
    footerLayout->setContentsMargins(6, 4, 6, 4);
    approxFooter_ = new QWidget(actionFooter_);
    footerLayout->addWidget(approxFooter_);
    auto* layout = new QVBoxLayout(body);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(4);

    model_ = new QLabel(QStringLiteral("近似モデル: (なし)"), body);
    model_->setWordWrap(true);
    layout->addWidget(model_);

    stages_ = new QTabWidget(body);
    stages_->setObjectName(QStringLiteral("fabricationStages"));
    stages_->setDocumentMode(true);
    stages_->tabBar()->hide();
    layout->addWidget(stages_, 1);

    auto* approximationPage = new QWidget(stages_);
    auto* approximationLayout = new QVBoxLayout(approximationPage);
    approximationLayout->setContentsMargins(4, 8, 4, 4);
    approximationLayout->setSpacing(4);
    // 最上段に「対象と候補」。道具を押した直後から、3D で押した対象と
    // 3通りの作り方の比べ(部材数・最大のずれ)がここに出る(引継ぎ 2026-09-17 の 3)。
    approximationLayout->addWidget(BuildApproxInput(approximationPage));
    approximationLayout->addWidget(BuildOptionsForm(approximationPage));
    approximationLayout->addWidget(BuildGenerationOptions(approximationPage));

    auto* buttons = new QWidget(approximationPage);
    auto* buttonLayout = new QVBoxLayout(buttons);
    buttonLayout->setContentsMargins(0, 0, 0, 0);
    buttonLayout->setSpacing(2);
    confirmApprox_ = MakeRun(buttons, QStringLiteral("近似を始める"), "fabrication.create", this);
    // キャンセルと確定は共通の枠の形(C-10)。キャンセルは Esc と同じ(近似をやめる)。
    cancelApprox_ = new QPushButton(buttons);
    MarkCancelConfirm(cancelApprox_, confirmApprox_);
    cancelApprox_->setEnabled(false);
    QObject::connect(cancelApprox_, &QPushButton::clicked, this, [this] {
        if (cancelHandler_) {
            cancelHandler_();
        }
    });
    auto* actionRow = new QHBoxLayout(approxFooter_);
    actionRow->setContentsMargins(0, 0, 0, 0);
    actionRow->addWidget(cancelApprox_);
    actionRow->addWidget(confirmApprox_, 1);
    buttonLayout->addWidget(MakeRun(buttons, QStringLiteral("近似プレビューを更新"), "fabrication.preview_update", this));
    buttonLayout->addWidget(MakeRun(buttons, QStringLiteral("選択境界を開口 / 折り線にする"), "fabrication.assign_role", this));
    buttonLayout->addWidget(MakeRun(buttons, QStringLiteral("選択した開いた線を切れ目にする"), "fabrication.assign_relief_cut", this));
    buttonLayout->addWidget(MakeRun(buttons, QStringLiteral("接続する部材の範囲を決める"), "fabrication.set_connection_scope", this));
    approximationLayout->addWidget(buttons);
    approximationLayout->addWidget(BuildDisplayRow(approximationPage));
    approximationLayout->addStretch(1);
    stages_->addTab(approximationPage, QStringLiteral("1 近似モデル"));

    auto* bendPage = new QWidget(stages_);
    auto* bendLayout = new QVBoxLayout(bendPage);
    bendLayout->setContentsMargins(4, 8, 4, 4);
    bendLayout->setSpacing(4);
    bendLayout->addWidget(BuildTargetSection(bendPage));
    bendLayout->addWidget(BuildBendSection(bendPage));
    // 部材の編集は曲げと同じ段に置く(引継ぎ 2026-09-17 の 5)。
    // 分ける・1つにする・切れ目・展開の基準は、曲げながら決めるものだからである。
    bendLayout->addWidget(BuildPartEditSection(bendPage));
    // 展開(matrix F-11/F-12)。部材の編集のすぐ下、生成カードのすぐ上に置く。
    bendLayout->addWidget(BuildUnfoldSection(bendPage));
    // 生成(正本 fabrication mock、matrix F-13/F-14)。「固定で作るもの」の欄をすぐ上に置き、
    // 3枚の「作り方」カード(現在状態 / Flat 0% / Target 100%)がその設定どおりに作る。
    // コンストラクタを100行以内に保つため、別関数に分けている。
    bendLayout->addWidget(BuildFreezeSection(bendPage));
    bendLayout->addStretch(1);
    stages_->addTab(bendPage, QStringLiteral("2 部材の編集・曲げ確認"));

    auto* material = BuildRangeAndMaterial(bendPage);
    advancedWidget_->layout()->addWidget(
        material->findChild<QWidget*>(QStringLiteral("approximationRange")));
    bendLayout->insertWidget(2, material);

    message_ = new QLabel(body);
    message_->setWordWrap(true);
    layout->addWidget(message_);
    layout->addStretch(1);

    setWidget(MakeScrollableToolPanel(body, actionFooter_));
    Connect();
    RefreshMethodRows();
}

//! 表示(F-04)の行。コンストラクタを 100 行以内に保つために分けた。
QWidget* V2FabricationDock::BuildDisplayRow(QWidget* page)
{
    // 表示(F-04)。元の面と近似の姿を見比べる。見るだけの切り替えで、文書は変えない。
    // 誤差の色分けは、近似の核が点ごとの外れを返さないので押せない形で理由を出す。
    auto* display = new QWidget(page);
    auto* displayLayout = new QHBoxLayout(display);
    displayLayout->setContentsMargins(0, 0, 0, 0);
    displayLayout->addWidget(MakePanelSectionTitle(display, QStringLiteral("表示")));
    showSource_ = new QCheckBox(QStringLiteral("元の面"), display);
    showSource_->setChecked(true);
    showSource_->setToolTip(QStringLiteral("近似の元にした面を出します。消しても文書は変わりません。"));
    showApprox_ = new QCheckBox(QStringLiteral("近似の姿"), display);
    showApprox_->setChecked(true);
    showApprox_->setToolTip(QStringLiteral("いまの曲げ状態での部材の境目と姿を出します。"));
    auto* heatmap = new QCheckBox(QStringLiteral("誤差の色"), display);
    heatmap->setEnabled(false);
    heatmap->setToolTip(QStringLiteral("近似の核が点ごとの外れを返さないので、まだ塗れません"
                                       "(最大誤差は数で出ています)。"));
    displayLayout->addWidget(showSource_);
    displayLayout->addWidget(showApprox_);
    displayLayout->addWidget(heatmap);
    displayLayout->addStretch(1);
    return display;
}

QWidget* V2FabricationDock::BuildApproxInput(QWidget* body)
{
    auto* box = new QWidget(body);
    auto* layout = new QVBoxLayout(box);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(2);
    layout->addWidget(MakePanelSectionTitle(box, QStringLiteral("対象")));
    auto* row = new QHBoxLayout();
    sourcesValue_ = new QLabel(QStringLiteral("(3D で面か立体を押してください)"), box);
    sourcesValue_->setWordWrap(true);
    row->addWidget(sourcesValue_, 1);
    clearSources_ = new QPushButton(QStringLiteral("解除"), box);
    QObject::connect(clearSources_, &QPushButton::clicked, this, [this] {
        if (!loading_ && clearSourcesHandler_) {
            clearSourcesHandler_();
        }
    });
    row->addWidget(clearSources_);
    layout->addLayout(row);
    layout->addWidget(MakeRun(box,QStringLiteral("立体の面を選ぶ"),"fabrication.from_face",this));
    auto* sheetRow = new QHBoxLayout();
    joinSheet_ = new QCheckBox(QStringLiteral("共有辺で折る1枚板"), box);
    joinSheet_->setObjectName("approxJoinSheet");
    joinSheet_->setToolTip(QStringLiteral("直線の辺でつながる平面を選択します。外周と穴は切断線、面の境目は折り線になります。"));
    flatSheet_ = new QCheckBox(QStringLiteral("展開して下見"), box);
    flatSheet_->setObjectName("approxSheetFlat");
    sheetRow->addWidget(joinSheet_);
    sheetRow->addWidget(flatSheet_);
    layout->addLayout(sheetRow);
    auto* plan = new QLabel(box);
    plan->setObjectName("approxSheetPlan");
    plan->setAlignment(Qt::AlignCenter);
    plan->hide();
    layout->addWidget(plan);
    QObject::connect(joinSheet_, &QCheckBox::clicked, this, [this](bool joined) {
        if (!loading_ && candidateHandler_) candidateHandler_(joined ? 3 : 0);
    });
    QObject::connect(flatSheet_, &QCheckBox::clicked, this, [this] {
        if (!loading_ && candidateHandler_) candidateHandler_(3);
    });
    // 共通UI: 対象を先に示し、その下に方法と条件を置く。
    auto* compare=new QWidget(box);
    auto* compareLayout=new QVBoxLayout(compare); compareLayout->setContentsMargins(0,0,0,0);
    auto* toggle=new QPushButton(QStringLiteral("▸ 候補を比較・作り方を選ぶ"),box);
    compareToggle_=toggle;
    toggle->setObjectName(QStringLiteral("fabricationCompareToggle")); toggle->setCheckable(true);
    layout->addWidget(toggle); layout->addWidget(compare); compare->hide();
    QObject::connect(toggle,&QPushButton::toggled,compare,&QWidget::setVisible);
    compareLayout->addWidget(MakePanelSectionTitle(compare, QStringLiteral("作り方")));
    // 4 枚を 2×2 に。横 1 列だと 330px の棚で 2 枚しか見えなかった(PC 画面 2026-09-19)。
    auto* policyRow = new QGridLayout();
    policyRow->setHorizontalSpacing(2);
    policyRow->setVerticalSpacing(2);
    const auto& specs = kachakacha::v2::app::ApproxPolicySpecs();
    for (std::size_t index = 0; index < specs.size(); ++index) {
        auto* button = new QPushButton(QString::fromUtf8(specs[index].labelJa.c_str()), box);
        button->setCheckable(true);
        button->setToolTip(QString::fromUtf8(specs[index].hintJa.c_str()));
        const int at = static_cast<int>(index);
        QObject::connect(button, &QPushButton::clicked, this, [this, at] {
            if (!loading_ && policyHandler_) {
                policyHandler_(at);
            }
        });
        policyRow->addWidget(button, at / 2, at % 2);
        policies_.push_back(button);
    }
    compareLayout->addLayout(policyRow);
    ShowPolicy(0);
    compareLayout->addWidget(MakePanelSectionTitle(compare, QStringLiteral("候補(実際に作って比べます)")));
    for (int index = 0; index < 3; ++index) {
        auto* button = new QPushButton(box);
        button->setCheckable(true);
        QObject::connect(button, &QPushButton::clicked, this, [this, index] {
            if (!loading_ && candidateHandler_) {
                candidateHandler_(index);
            }
        });
        candidates_.push_back(button);
        compareLayout->addWidget(button);
    }
    ShowApproxInput(QString(), {}, -1, false, false);
    return box;
}

void V2FabricationDock::ShowApproxInput(const QString& sourcesJa,
    const std::vector<QString>& candidateLinesJa, int selectedCandidate, bool canConfirm, bool active)
{
    loading_ = true;
    if(auto* role=parentWidget()->findChild<QWidget*>("approxSelectionRoles"))role->setVisible(active);
    const bool joined = active && selectedCandidate == 3;
    joinSheet_->setEnabled(active);
    joinSheet_->setChecked(joined);
    if (!joined) flatSheet_->setChecked(false);
    flatSheet_->setVisible(joined);
    if (joined) compareToggle_->setChecked(false);
    compareToggle_->setVisible(!joined);
    if (equalParts_) {
        equalParts_->setEnabled(!joined);
        splitAxis_->setEnabled(!joined);
        adaptive_->setEnabled(!joined);
        method_->setEnabled(!joined);
    }
    if (auto* plan=joinSheet_->parentWidget()->findChild<QLabel*>("approxSheetPlan"))
        plan->setVisible(joined && canConfirm && flatSheet_->isChecked());
    for (auto* policy : policies_) policy->setEnabled(active);
    sourcesJa_ = sourcesJa;
    if (sourcesValue_ != nullptr) {
        sourcesValue_->setText(sourcesJa.isEmpty()
                ? QStringLiteral("(3D で面か立体を押してください)")
                : sourcesJa);
    }
    if (clearSources_ != nullptr) {
        clearSources_->setEnabled(!sourcesJa.isEmpty());
    }
    for (std::size_t index = 0; index < candidates_.size(); ++index) {
        QPushButton* button = candidates_[index];
        const QString details = index < candidateLinesJa.size() ? candidateLinesJa[index]
                                                               : QStringLiteral("—");
        button->setToolTip(details);
        QString label = details;
        label.replace(QStringLiteral(" / "), QStringLiteral("\n"));
        label.replace(QStringLiteral(" — "), QStringLiteral("\n"));
        label.replace(QStringLiteral("。"), QStringLiteral("。\n"));
        button->setText(label.trimmed());
        button->setChecked(static_cast<int>(index) == selectedCandidate);
        button->setEnabled(index < candidateLinesJa.size());
    }
    if (confirmApprox_ != nullptr) {
        confirmApprox_->setEnabled(!active || canConfirm);
        confirmApprox_->setText(active ? QStringLiteral("製作モデルを作る(確定 Enter)") : QStringLiteral("近似を始める"));
    }
    if (cancelApprox_ != nullptr) { cancelApprox_->setEnabled(active); }
    loading_ = false;
}

void V2FabricationDock::SetCandidateHandler(std::function<void(int)> handler)
{
    candidateHandler_ = std::move(handler);
}

bool V2FabricationDock::ShowSource() const
{
    return showSource_ == nullptr || showSource_->isChecked();
}

bool V2FabricationDock::FlatSheetPreview() const
{
    return flatSheet_->isChecked();
}

bool V2FabricationDock::ShowApprox() const
{
    return showApprox_ == nullptr || showApprox_->isChecked();
}

void V2FabricationDock::SetShowSource(bool shown)
{
    if (showSource_ != nullptr) {
        showSource_->setChecked(shown);   // 人が押したのと同じ道(toggled が画面を描き直す)
    }
}

void V2FabricationDock::SetShowApprox(bool shown)
{
    if (showApprox_ != nullptr) {
        showApprox_->setChecked(shown);
    }
}

void V2FabricationDock::SetDisplayHandler(std::function<void()> handler)
{
    displayHandler_ = std::move(handler);
}

void V2FabricationDock::SetCancelHandler(std::function<void()> handler)
{
    cancelHandler_ = std::move(handler);
}

bool V2FabricationDock::ClickCancelApprox()
{
    if (cancelApprox_ == nullptr || !cancelApprox_->isVisible() || !cancelApprox_->isEnabled()) {
        return false;
    }
    cancelApprox_->click();
    return true;
}

void V2FabricationDock::SetClearSourcesHandler(std::function<void()> handler)
{
    clearSourcesHandler_ = std::move(handler);
}

bool V2FabricationDock::ClickCandidate(int candidate)
{
    if (candidate < 0 || candidate >= static_cast<int>(candidates_.size())) {
        return false;
    }
    if(compareToggle_)compareToggle_->setChecked(true);
    QPushButton* button = candidates_[static_cast<std::size_t>(candidate)];
    if (!button->isVisible() || !button->isEnabled()) {
        return false;
    }
    button->click();
    return true;
}

std::vector<QString> V2FabricationDock::GenerateCardLabels() const
{
    std::vector<QString> labels;
    for (const QPushButton* card : generateCards_) {
        labels.push_back(card->text());
    }
    return labels;
}

bool V2FabricationDock::ClickGenerateCard(const QString& labelJa)
{
    for (QPushButton* card : generateCards_) {
        if (card->text() != labelJa) {
            continue;
        }
        if (!card->isVisible() || !card->isEnabled()) {
            return false;
        }
        card->click();
        return true;
    }
    return false;
}

std::vector<QString> V2FabricationDock::UnfoldCardLabels() const
{
    std::vector<QString> labels;
    for (const QPushButton* card : unfoldCards_) {
        labels.push_back(card->text());
    }
    return labels;
}

bool V2FabricationDock::ClickUnfoldCard(const QString& labelJa)
{
    for (QPushButton* card : unfoldCards_) {
        if (card->text() != labelJa) {
            continue;
        }
        if (!card->isVisible() || !card->isEnabled()) {
            return false;
        }
        card->click();
        return true;
    }
    return false;
}

bool V2FabricationDock::UnfoldCardEnabled(const QString& labelJa) const
{
    for (const QPushButton* card : unfoldCards_) {
        if (card->text() == labelJa) {
            return card->isEnabled();
        }
    }
    return false;
}

QString V2FabricationDock::UnfoldCardTip(const QString& labelJa) const
{
    for (const QPushButton* card : unfoldCards_) {
        if (card->text() == labelJa) {
            return card->toolTip();
        }
    }
    return QString();
}

QString V2FabricationDock::UnfoldTargetReasonJa() const
{
    return unfoldTargetReason_ == nullptr ? QString() : unfoldTargetReason_->text();
}

//! いま選んでいるカードの道を、既存の PressRun(=RunFabricationCommand)で走らせる。
//! 基準辺指定は、set_unfold_base が実際に読む「対象部材」欄の番号をそのまま使い、
//! 続けて create_pattern を走らせる(§F-11/F-12。核に道が2つあるので2回に分ける)。
void V2FabricationDock::PressUnfold()
{
    bool baselineChosen = false;
    for (const QPushButton* card : unfoldCards_) {
        if (card->text() == QStringLiteral("基準辺指定") && card->isChecked()) {
            baselineChosen = true;
        }
    }
    if (baselineChosen) {
        PressRun("fabrication.set_unfold_base");
    }
    PressRun("fabrication.create_pattern");
}

bool V2FabricationDock::ClickClearSources()
{
    if (clearSources_ == nullptr || !clearSources_->isVisible() || !clearSources_->isEnabled()) {
        return false;
    }
    clearSources_->click();
    return true;
}

int V2FabricationDock::SelectedCandidateShown() const
{
    if (joinSheet_->isChecked()) return 3;
    for (std::size_t index = 0; index < candidates_.size(); ++index) {
        if (candidates_[index]->isChecked()) {
            return static_cast<int>(index);
        }
    }
    return -1;
}

QString V2FabricationDock::CandidateTextJa(int candidate) const
{
    if (candidate < 0 || candidate >= static_cast<int>(candidates_.size())) {
        return QString();
    }
    return candidates_[static_cast<std::size_t>(candidate)]->toolTip();
}

//! 対象の欄の中身。空のときの「(3D で面か立体を押してください)」は案内であって中身ではない。
QString V2FabricationDock::SourcesTextJa() const
{
    return sourcesJa_;
}

QWidget* V2FabricationDock::BuildOptionsForm(QWidget* body)
{
    auto* formWidget = new QWidget(body);
    form_ = new QFormLayout(formWidget);
    form_->setContentsMargins(0, 0, 0, 0);
    // 380px の棚に収める: 長いラベルの行は折り返し、伸ばせる欄は伸ばす。
    form_->setRowWrapPolicy(QFormLayout::WrapLongRows);
    form_->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form_->addRow(MakePanelSectionTitle(formWidget, QStringLiteral("近似条件")));
    method_ = new QComboBox(formWidget);
    method_->addItem(QStringLiteral("帯に分けて近似"));
    method_->addItem(QStringLiteral("面の形から展開"));
    form_->addRow(QStringLiteral("方式"), method_);
    // 切る向きは人の言葉で(縦 = 上下に走る線で割る「みかんの皮」、横 = 水平の帯)。
    // U/V は面のパラメータで、面によって向きが違うので後ろに置く(オーナー指示 2026-09-25)。
    splitAxis_ = new QComboBox(formWidget);
    splitAxis_->addItem(QStringLiteral("縦に割る(上下に走る線で)"));
    splitAxis_->addItem(QStringLiteral("横に割る(水平に走る線で)"));
    splitAxis_->addItem(QStringLiteral("自動(曲がっている方向を横切る)"));
    splitAxis_->addItem(QStringLiteral("U 方向で切る"));
    splitAxis_->addItem(QStringLiteral("V 方向で切る"));
    form_->addRow(QStringLiteral("切る向き"), splitAxis_);
    adaptive_ = new QCheckBox(QStringLiteral("間隔を自動調整（急な曲がりを細かく）"), this);
    adaptive_->setObjectName(QStringLiteral("fabricationAdaptiveSpacing"));
    form_->addRow(QStringLiteral("分割間隔"), adaptive_);
    splitAtCorners_ = new QCheckBox(QStringLiteral("縁の角(折れ)で必ず割る"), formWidget);
    splitAtCorners_->setChecked(true);
    form_->addRow(QStringLiteral("角"), splitAtCorners_);
    equalParts_ = MakeCount(formWidget, 0.0, 200.0);
    equalParts_->setValue(4.0);
    equalParts_->setSpecialValueText(QStringLiteral("0(許すずれから)"));
    form_->addRow(QStringLiteral("面 1 枚を何枚に"), equalParts_);
    automatic_ = new QCheckBox(QStringLiteral("許すずれから自動で切る(枚数が 0 のとき)"), formWidget);
    automatic_->setChecked(true);
    form_->addRow(QStringLiteral("境界"), automatic_);
    manual_ = new QLineEdit(formWidget);
    manual_->setPlaceholderText(QStringLiteral("0.3, 0.6(分割軸の 0〜1)"));
    form_->addRow(QStringLiteral("手動境界"), manual_);
    // 立体を面ごとに分ける。箱なら6枚の型紙になる。
    // 切らないと、立体からは「平らな1枚」しか型紙にならない。
    splitSolidFaces_ = new QCheckBox(QStringLiteral("立体を面ごとに分ける"), formWidget);
    splitSolidFaces_->setChecked(false);
    form_->addRow(QStringLiteral("立体の扱い"), splitSolidFaces_);
    maxParts_ = MakeCount(formWidget, 1.0, 200.0);
    maxParts_->setValue(12.0);
    form_->addRow(QStringLiteral("部材数の上限"), maxParts_);
    minWidth_ = MakeMm(formWidget, 0.0, 1000.0, 0.5);
    minWidth_->setValue(4.0);
    minWidth_->setToolTip(QStringLiteral("枚数が0なら最小幅を守って分割します。枚数を指定した場合は枚数を優先し、細い部材を数値で知らせます。"));
    form_->addRow(QStringLiteral("部材の最小幅"), minWidth_);
    // 切れ目の上限。紙とプラ板と真鍮で、残してよい幅は違う。
    // 隠した既定値にすると、断られた理由が分かっても直せない。
    reliefDepth_ = MakeCount(formWidget, 1.0, 99.0);
    reliefDepth_->setSuffix(QStringLiteral(" %"));
    reliefDepth_->setValue(55.0);
    reliefDepth_->setToolTip(
        QStringLiteral("部材の幅に対する、切れ目の深さの上限。100% は幅いっぱいで、"
                       "切った時点で2枚になります。"));
    form_->addRow(QStringLiteral("切れ目の深さの上限"), reliefDepth_);
    reliefLigament_ = MakeMm(formWidget, 0.01, 100.0, 0.1);
    reliefLigament_->setValue(0.5);
    reliefLigament_->setToolTip(
        QStringLiteral("切れ目の先から向こう側の縁まで、最低これだけ残します。"
                       "既定は 0.3mm 厚のプラ板の値です。"));
    form_->addRow(QStringLiteral("切れ目の先に残す幅"), reliefLigament_);
    fidelity_ = MakeCount(formWidget, 1.0, 20.0);
    fidelity_->setValue(6.0);
    form_->addRow(QStringLiteral("再現度"), fidelity_);
    thickness_ = MakeMm(formWidget, 0.0, 100.0, 0.1);
    thickness_->setObjectName(QStringLiteral("fabricationThickness"));
    thickness_->setToolTip(QStringLiteral("数の棚の「板厚」と同じ値です。"));
    form_->addRow(QStringLiteral("板厚"), thickness_);
    deviation_ = MakeMm(formWidget, 0.0, 100.0, 0.05);
    deviation_->setToolTip(QStringLiteral("数の棚の「展開で許すずれ」と同じ値です。"));
    form_->addRow(QStringLiteral("許すずれ"), deviation_);
    return ArrangeQuickOptions(formWidget);

}

QWidget* V2FabricationDock::BuildRangeAndMaterial(QWidget* body)
{
    // 範囲は近似の入力、材料は部材編集の条件として各ツールへ配置する。
    auto* container = new QWidget(body);
    container->setObjectName(QStringLiteral("materialOptions"));
    auto* layout = new QVBoxLayout(container);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* widget = new QWidget(container);
    widget->setObjectName(QStringLiteral("approximationRange"));
    layout->addWidget(widget);
    auto* form = new QFormLayout(widget);
    form->setContentsMargins(0, 0, 0, 0);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    const auto makeUnit = [widget](double value) {
        auto* field = new V2NumericSpinBox(widget);
        field->setRange(0.0, 1.0);
        field->setDecimals(3);
        field->setSingleStep(0.05);
        field->setValue(value);
        return field;
    };
    auto* uRow = new QWidget(widget);
    auto* uLayout = new QHBoxLayout(uRow);
    uLayout->setContentsMargins(0, 0, 0, 0);
    rangeUMin_ = makeUnit(0.0);
    rangeUMax_ = makeUnit(1.0);
    uLayout->addWidget(rangeUMin_);
    uLayout->addWidget(new QLabel(QStringLiteral("〜"), uRow));
    uLayout->addWidget(rangeUMax_);
    form->addRow(QStringLiteral("範囲 u"), uRow);
    auto* vRow = new QWidget(widget);
    auto* vLayout = new QHBoxLayout(vRow);
    vLayout->setContentsMargins(0, 0, 0, 0);
    rangeVMin_ = makeUnit(0.0);
    rangeVMax_ = makeUnit(1.0);
    vLayout->addWidget(rangeVMin_);
    vLayout->addWidget(new QLabel(QStringLiteral("〜"), vRow));
    vLayout->addWidget(rangeVMax_);
    form->addRow(QStringLiteral("範囲 v"), vRow);

    widget = new QWidget(container);
    layout->addWidget(widget);
    form = new QFormLayout(widget);
    form->setContentsMargins(0, 0, 0, 0);
    form->addRow(MakePanelSectionTitle(widget, QStringLiteral("材料")));
    material_ = new QLineEdit(widget);
    material_->setPlaceholderText(QStringLiteral("プラ板 0.5 など"));
    form->addRow(QStringLiteral("材料"), material_);
    layers_ = MakeCount(widget, 1.0, 20.0);
    layers_->setValue(1.0);
    form->addRow(QStringLiteral("積層の枚数"), layers_);
    // ボタン文言を短くし、詳しい説明はツールチップへ(380px の棚に収めるため)。
    applyMaterial_ = new QPushButton(QStringLiteral("選んだものに当てる"), widget);
    applyMaterial_->setToolTip(QStringLiteral("材料と積層の枚数を、選んでいる部材に当てます。"));
    form->addRow(applyMaterial_);
    return container;
}

QWidget* V2FabricationDock::BuildBendSection(QWidget* body)
{
    auto* bendWidget = new QWidget(body);
    bendWidget->setObjectName(QStringLiteral("bendWidget"));
    auto* bend = new QFormLayout(bendWidget);
    bend->setContentsMargins(0, 0, 0, 0);
    bend->setRowWrapPolicy(QFormLayout::WrapLongRows);
    bend->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    auto* assemblyRow = new QWidget(bendWidget);
    auto* assemblyLayout = new QHBoxLayout(assemblyRow);
    assemblyLayout->setContentsMargins(0, 0, 0, 0);
    assembly_ = new V2NumericSpinBox(assemblyRow);
    assembly_->setRange(0.0, 100.0);
    assembly_->setDecimals(1);
    assembly_->setSingleStep(5.0);
    assembly_->setSuffix(QStringLiteral(" %"));
    assembly_->setValue(100.0);
    applyAssembly_ = new QPushButton(QStringLiteral("曲げを適用"), assemblyRow);
    assemblyLayout->addWidget(assembly_);
    PinFabricationAction(actionFooter_, "bendActions", applyAssembly_, this);
    bend->addRow(QStringLiteral("組立率"), assemblyRow);
    // 曲げ状態(正本 F-10): スライダ 0〜100 と基準値 0/25/50/75/100。
    // どちらも「組立率を打って当てる」と同じ道を通る。別の道を作らない。
    // スライダと5個の基準値ボタンを同じ行に並べると 380px の棚からはみ出すため、
    // スライダを1行、基準値ボタンを次の行に分ける(PC画面 2026-09-19)。
    auto* bendRow = new QWidget(bendWidget);
    auto* bendLayout = new QHBoxLayout(bendRow);
    bendLayout->setContentsMargins(0, 0, 0, 0);
    bendSlider_ = new QSlider(Qt::Horizontal, bendRow);
    bendSlider_->setRange(0, 100);
    bendSlider_->setValue(100);
    bendSlider_->setToolTip(QStringLiteral("0% = 実際の展開、100% = 目標の形。下端の「曲げを適用」で確定します。"));
    bendLayout->addWidget(bendSlider_, 1);
    QObject::connect(bendSlider_, &QSlider::sliderReleased, this, [this] {
        TypeAssemblyPercent(static_cast<double>(bendSlider_->value()));
    });
    bend->addRow(QStringLiteral("曲げ状態"), bendRow);
    auto* presetRow = new QWidget(bendWidget);
    auto* presetLayout = new QHBoxLayout(presetRow);
    presetLayout->setContentsMargins(0, 0, 0, 0);
    presetLayout->setSpacing(2);
    for (const int percent : {0, 25, 50, 75, 100}) {
        auto* preset = new QPushButton(QStringLiteral("%1").arg(percent), presetRow);
        preset->setToolTip(QStringLiteral("組立率を %1% に設定します。「曲げを適用」で確定します。").arg(percent));
        // 40px 固定にして、5個並べても 380px の棚に収める。
        preset->setFixedWidth(40);
        preset->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        QObject::connect(preset, &QPushButton::clicked, this, [this, percent] {
            TypeAssemblyPercent(static_cast<double>(percent));
        });
        presetLayout->addWidget(preset);
        bendPresets_.push_back(preset);
    }
    bend->addRow(QString(), presetRow);
    // 半径。曲げ具合と同じことの言い換えである。どちらから入れてもよい(§30)。
    auto* radiusRow = new QWidget(bendWidget);
    auto* radiusLayout = new QHBoxLayout(radiusRow);
    radiusLayout->setContentsMargins(0, 0, 0, 0);
    radius_ = new V2NumericSpinBox(radiusRow);
    radius_->setRange(0.0, 100000.0);
    radius_->setDecimals(3);
    radius_->setSingleStep(0.5);
    radius_->setSuffix(QStringLiteral(" mm"));
    radius_->setToolTip(QStringLiteral(
        "いまの組立率での半径です。手元の丸棒や治具の径へ合わせたいときは、"
        "その値を入れて「固定」を押してください。近似をやり直しても戻りません。"));
    // 欄自体は伸ばし、「固定」ボタンと「自動」ラベルは元の大きさのまま保つ
    // (380px の棚で欄がゼロ幅に潰れないよう最小幅を外す)。
    radius_->setMinimumWidth(0);
    radius_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    lockRadius_ = new QPushButton(QStringLiteral("固定"), radiusRow);
    radiusState_ = new QLabel(QStringLiteral("自動"), radiusRow);
    radiusLayout->addWidget(radius_, 1);
    radiusLayout->addWidget(lockRadius_);
    radiusLayout->addWidget(radiusState_);
    bend->addRow(QStringLiteral("半径"), radiusRow);
    // 「固定で作るもの」の欄は、生成の3枚のカード(現在状態 / Flat 0% / Target 100%)の
    // すぐ上に置く(コンストラクタの freezeButtons)。ここでは作らない。
    return bendWidget;
}

QWidget* V2FabricationDock::BuildPartEditSection(QWidget* body)
{
    auto* editWidget = new QWidget(body);
    editWidget->setObjectName(QStringLiteral("editWidget"));
    auto* layout = new QVBoxLayout(editWidget);
    layout->setContentsMargins(0, 4, 0, 0);
    layout->setSpacing(2);
    layout->addWidget(new QLabel(QStringLiteral("部材の編集(「対象部材」に当てる)"),
        editWidget));
    // ボタン文言を短くし、外した説明はツールチップへ(380px の棚に収めるため)。
    // 分ける: 挙げた部材をそれぞれ N 枚に等分する(入力の数: 部材も枚数も決まった数ではない)。
    auto* splitRow = new QWidget(editWidget);
    splitRow->setObjectName(QStringLiteral("splitRow"));
    auto* splitLayout = new QHBoxLayout(splitRow);
    splitLayout->setContentsMargins(0, 0, 0, 0);
    auto* splitPart = MakeRun(splitRow, QStringLiteral("分割をプレビュー"),
        "fabrication.split_part", this);
    splitPart->setToolTip(QStringLiteral("「対象部材」の部材(何枚でも)を、それぞれ右の枚数に"
                                         "等分します。2 枚のときは右の位置で分けます。"
                                         "下見を確認して、下端の「編集を確定」を押してください。"));
    splitPieces_ = new V2IntegerSpinBox(splitRow);
    splitPieces_->setRange(2, 8);
    splitPieces_->setValue(2);
    splitPieces_->setSuffix(QStringLiteral(" 枚に"));
    splitPieces_->setToolTip(QStringLiteral("1 枚を何枚に等分するか。"));
    // 2 枚に分けるときだけ、位置を選べる(番号の小さい側から測る)。3 枚以上は等分。
    splitPercent_ = new V2IntegerSpinBox(splitRow);
    splitPercent_->setRange(5, 95);
    splitPercent_->setSingleStep(5);
    splitPercent_->setValue(50);
    splitPercent_->setPrefix(QStringLiteral("位置 "));
    splitPercent_->setSuffix(QStringLiteral(" %"));
    splitPercent_->setToolTip(QStringLiteral("2 枚に分けるときの位置。部材の番号が小さい側から"
                                             "測った幅の割合です(50% が真ん中)。"));
    QObject::connect(splitPieces_, &QSpinBox::valueChanged, splitPercent_, [this](int pieces) {
        splitPercent_->setEnabled(pieces == 2);
        splitPercent_->setToolTip(pieces == 2
                ? QStringLiteral("2 枚に分けるときの位置。部材の番号が小さい側から"
                                 "測った幅の割合です(50% が真ん中)。")
                : QStringLiteral("3 枚以上は等分します。位置は 2 枚に分けるときだけ使います。"));
    });
    splitLayout->addWidget(splitPart, 1);
    splitLayout->addWidget(splitPieces_);
    splitLayout->addWidget(splitPercent_);
    layout->addWidget(splitRow);
    auto* mergeParts = MakeRun(editWidget, QStringLiteral("結合をプレビュー"),
        "fabrication.merge_parts", this);
    mergeParts->setToolTip(QStringLiteral("「対象部材」が 1 つならその次と、2, 3, 4 のように"
                                          "隣り合う番号なら全部を 1 枚にします。"
                                          "下見を確認して、下端の「編集を確定」を押してください。"));
    layout->addWidget(mergeParts);
    auto* reliefCut = MakeRun(editWidget, QStringLiteral("開いた線を切れ目に"),
        "fabrication.assign_relief_cut", this);
    reliefCut->setToolTip(QStringLiteral("選択した開いた線を切れ目にします。"));
    layout->addWidget(reliefCut);
    auto* unfoldBase = MakeRun(editWidget, QStringLiteral("展開の基準辺にする"),
        "fabrication.set_unfold_base", this);
    unfoldBase->setToolTip(QStringLiteral("対象部材の辺を展開の基準にします。"));
    layout->addWidget(unfoldBase);
    auto* confirm = new QPushButton(QStringLiteral("編集を確定"), editWidget);
    QObject::connect(confirm, &QPushButton::clicked, this, [this] {
        const auto command = activeCommand_;
        partitionConfirmation_ = true;
        PressRun(command.c_str());
        partitionConfirmation_ = false;
    });
    PinFabricationAction(actionFooter_, "partitionActions", confirm, this);
    return editWidget;
}

//! 生成(正本 fabrication mock、matrix F-13/F-14)。「固定で作るもの」の欄をすぐ上に置き、
//! 3枚の「作り方」カード(現在状態 / Flat 0% / Target 100%)がその設定どおりに作る。
//! コンストラクタから分けたのは、コンストラクタを100行以内に保つため。
//! 展開(matrix F-11/F-12)。作り方(自動展開 / 基準辺指定 / 複数部材配置)を選び、
//! 配置(展開先・表裏)を見せ、「展開」ボタンで走らせる。
//!
//! **基準辺指定は 3D の線選びではない。** set_unfold_base(V2BendRadiusCommands.cpp)が
//! 実際に読むのは「対象部材」欄の番号(3D で部材を押しても同じ欄に入る、F-05/06/07)
//! である。無い道を見せると、線を選んでも動かないという不一致を作ってしまう。
//!
//! 展開先は紙(A4 型紙)しか core に無い(create_pattern が固定でそこへ置く)。
//! 表裏の反転も核に無い。どちらも欄ごと disabled にして理由を出す(V2ExtrudeDock と同じ形)。
QWidget* V2FabricationDock::BuildUnfoldSection(QWidget* body)
{
    auto* unfoldWidget = new QWidget(body);
    unfoldWidget->setObjectName(QStringLiteral("unfoldWidget"));
    auto* layout = new QVBoxLayout(unfoldWidget);
    layout->setContentsMargins(0, 4, 0, 0);
    layout->setSpacing(2);
    layout->addWidget(new QLabel(QStringLiteral("展開(作り方)"), unfoldWidget));

    struct CardSpec {
        QString label;
        QString tipJa;
        bool enabled;
    };
    const CardSpec specs[3] = {
        {QStringLiteral("自動展開"),
            QStringLiteral("先頭の辺(既定)を基準に、そのまま型紙にします。"), true},
        {QStringLiteral("基準辺指定"),
            QStringLiteral(
                "3D で部材を押すか「対象部材」欄に基準にしたい部材の番号を書いてから"
                "『展開』を押してください(その手前の境目が基準になります)。"),
            true},
        {QStringLiteral("複数部材配置"),
            QStringLiteral(
                "複数部材の同一平面配置はまだできません"
                "(型紙は A4 に自動配置します)。"),
            false},
    };
    auto* cardsRow = new QHBoxLayout();
    cardsRow->setSpacing(2);
    for (const CardSpec& spec : specs) {
        auto* card = new QPushButton(spec.label, unfoldWidget);
        card->setCheckable(true);
        card->setEnabled(spec.enabled);
        card->setToolTip(spec.tipJa);
        // 3枚を横に並べても 380px の棚に収まるよう、縮んでよいことにする。
        card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        card->setMinimumWidth(0);
        // 「基準辺指定」を選んだときだけ、実際の使い方(対象部材欄)を一言で出す。
        const bool isBaseline = spec.label == QStringLiteral("基準辺指定");
        const QString hint = spec.tipJa;
        QObject::connect(card, &QPushButton::clicked, this, [this, card, isBaseline, hint] {
            for (QPushButton* other : unfoldCards_) {
                if (other != card) {
                    other->setChecked(false);
                }
            }
            card->setChecked(true);
            if (unfoldHint_ != nullptr) {
                unfoldHint_->setText(isBaseline ? hint : QString());
            }
        });
        unfoldCards_.push_back(card);
        cardsRow->addWidget(card);
    }
    layout->addLayout(cardsRow);
    unfoldCards_.front()->setChecked(true);   // 既定は自動展開。
    unfoldHint_ = new QLabel(unfoldWidget);
    unfoldHint_->setWordWrap(true);
    layout->addWidget(unfoldHint_);

    auto* placement = new QFormLayout();
    placement->setContentsMargins(0, 0, 0, 0);
    placement->setRowWrapPolicy(QFormLayout::WrapLongRows);
    placement->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    unfoldTarget_ = new QComboBox(unfoldWidget);
    unfoldTarget_->addItem(QStringLiteral("紙(A4 型紙)"));
    unfoldTarget_->addItem(QStringLiteral("XY平面"));
    unfoldTarget_->addItem(QStringLiteral("現在の作業面"));
    unfoldTarget_->addItem(QStringLiteral("新しい作業面"));
    unfoldTarget_->setCurrentIndex(0);
    // 4つとも並べて見せるが、選べるのは紙だけ(核に作業面への展開が無い)。
    // 欄ごと disabled にして、理由をそばのラベルへ常時出す(V2ExtrudeDock と同じ形)。
    unfoldTarget_->setEnabled(false);
    const QString targetReasonJa = QStringLiteral(
        "展開先は紙(型紙)だけです(核に作業面・XY平面への展開がありません)。");
    unfoldTarget_->setToolTip(targetReasonJa);
    placement->addRow(QStringLiteral("展開先"), unfoldTarget_);
    unfoldTargetReason_ = new QLabel(targetReasonJa, unfoldWidget);
    unfoldTargetReason_->setWordWrap(true);
    placement->addRow(QString(), unfoldTargetReason_);

    unfoldFlip_ = new QComboBox(unfoldWidget);
    unfoldFlip_->addItem(QStringLiteral("表"));
    unfoldFlip_->addItem(QStringLiteral("裏"));
    unfoldFlip_->setEnabled(false);
    unfoldFlip_->setToolTip(
        QStringLiteral("表裏の反転はまだできません(核に反転がありません)。"));
    placement->addRow(QStringLiteral("表裏"), unfoldFlip_);
    layout->addLayout(placement);

    unfoldRun_ = new QPushButton(QStringLiteral("展開"), unfoldWidget);
    QObject::connect(unfoldRun_, &QPushButton::clicked, this, [this] { PressUnfold(); });
    PinFabricationAction(actionFooter_, "unfoldActions", unfoldRun_, this);
    return unfoldWidget;
}

//! 組立率を打った。同じ部材の半径へ言い換える(R(p) = R100 × 100 / p)。
void V2FabricationDock::SyncRadiusFromPercent()
{
    if (loading_ || !bendShown_ || radius_ == nullptr) {
        return;
    }
    loading_ = true;
    const auto shown =
        kachakacha::v2::fabrication::RadiusAtPercent(shownBend_, assembly_->value());
    radius_->setValue(shown.value_or(0.0));
    radius_->setEnabled(shown.has_value());
    loading_ = false;
}

//! 半径を打った。同じ部材の組立率へ言い換える(p = R100 × 100 / R)。
//! この板では曲げられない半径(100% より小さい)なら、組立率は動かさない。
void V2FabricationDock::SyncPercentFromRadius()
{
    if (loading_ || !bendShown_ || radius_ == nullptr) {
        return;
    }
    const auto percent =
        kachakacha::v2::fabrication::PercentForRadius(shownBend_, radius_->value());
    if (!percent.has_value()) {
        return;
    }
    loading_ = true;
    assembly_->setValue(*percent);
    loading_ = false;
}

void V2FabricationDock::Connect()
{
    QObject::connect(method_, &QComboBox::currentIndexChanged, this, [this] {
        if(!loading_&&candidateHandler_)
            candidateHandler_(method_->currentIndex()==0?1:0);
        RefreshMethodRows();
        Emit();
    });
    QObject::connect(splitAxis_, &QComboBox::currentIndexChanged, this, [this] { QuickOptionsChanged(); });
    QObject::connect(adaptive_, &QCheckBox::toggled, this, [this] { QuickOptionsChanged(); });
    QObject::connect(splitAtCorners_, &QCheckBox::toggled, this, [this] { Emit(); });
    QObject::connect(equalParts_, &QDoubleSpinBox::valueChanged, this, [this] { QuickOptionsChanged(); });
    QObject::connect(automatic_, &QCheckBox::toggled, this, [this] { Emit(); });
    QObject::connect(splitSolidFaces_, &QCheckBox::toggled, this, [this] { Emit(); });
    for (QCheckBox* shown : {showSource_, showApprox_}) {
        QObject::connect(shown, &QCheckBox::toggled, this, [this] {
            if (displayHandler_) {
                displayHandler_();
            }
        });
    }
    QObject::connect(lockRadius_, &QPushButton::clicked, this,
        [this] { PressLockRadius(); });
    QObject::connect(assembly_, &QDoubleSpinBox::valueChanged, this,
        [this] { SyncRadiusFromPercent(); });
    QObject::connect(radius_, &QDoubleSpinBox::valueChanged, this,
        [this] { SyncPercentFromRadius(); });
    QObject::connect(manual_, &QLineEdit::textChanged, this, [this] { Emit(); });
    QObject::connect(maxParts_, &QDoubleSpinBox::valueChanged, this, [this] { Emit(); });
    QObject::connect(minWidth_, &QDoubleSpinBox::valueChanged, this, [this] { Emit(); });
    QObject::connect(reliefDepth_, &QDoubleSpinBox::valueChanged, this, [this] { Emit(); });
    QObject::connect(reliefLigament_, &QDoubleSpinBox::valueChanged, this,
        [this] { Emit(); });
    QObject::connect(fidelity_, &QDoubleSpinBox::valueChanged, this, [this] { Emit(); });
    QObject::connect(thickness_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        if (!loading_ && parameterHandler_) {
            parameterHandler_(ParameterId::ExtrudeDistance, value);
        }
    });
    QObject::connect(deviation_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        if (!loading_ && parameterHandler_) {
            parameterHandler_(ParameterId::MaxDeviationMm, value);
        }
    });
    QObject::connect(rangeUMin_, &QDoubleSpinBox::valueChanged, this, [this] { Emit(); });
    QObject::connect(rangeUMax_, &QDoubleSpinBox::valueChanged, this, [this] { Emit(); });
    QObject::connect(rangeVMin_, &QDoubleSpinBox::valueChanged, this, [this] { Emit(); });
    QObject::connect(rangeVMax_, &QDoubleSpinBox::valueChanged, this, [this] { Emit(); });
    QObject::connect(applyMaterial_, &QPushButton::clicked, this, [this] { PressApplyMaterial(); });
    QObject::connect(applyAssembly_, &QPushButton::clicked, this, [this] { PressApplyAssembly(); });
    QObject::connect(freeze_, &QComboBox::currentIndexChanged, this, [this] {
        if (!loading_ && freezeHandler_) {
            freezeHandler_(FreezeOutputChoice());
        }
    });
}

void V2FabricationDock::RefreshMethodRows()
{
    // 分割軸・境界・上限・最小幅は V1 方式(帯)だけが使う。V2 方式では隠す。
    const bool band = method_->currentIndex() == 0;
    form_->setRowVisible(splitAtCorners_, band);
    form_->setRowVisible(automatic_, band);
    form_->setRowVisible(manual_, band);
    form_->setRowVisible(maxParts_, band);
    form_->setRowVisible(minWidth_, band);
    // 面ごとに分けるのは V2 方式(面を分類して展開)の話である。
    // 帯へ近似し直す V1 方式では、そもそも面の分類をしない。
    form_->setRowVisible(splitSolidFaces_, !band);
}

void V2FabricationDock::Emit()
{
    if (!loading_ && choiceChanged_) {
        choiceChanged_();
    }
}

FabricationChoice V2FabricationDock::Choice() const
{
    FabricationChoice choice;
    choice.method = method_->currentIndex() == 0 ? FabricationMethod::BandApproximation
                                                 : FabricationMethod::ClassifyFaces;
    const int axisIndex = splitAxis_->currentIndex();
    choice.splitAxis = axisIndex >= 0 && axisIndex < kSplitAxisChoices ? kSplitAxisValues[axisIndex] : 3;
    choice.adaptiveSpacing = method_->currentIndex() == 0 && adaptive_->isChecked();
    choice.splitAtCorners = splitAtCorners_->isChecked();
    choice.equalPartCount = static_cast<int>(equalParts_->value());
    choice.automaticBoundaries = automatic_->isChecked();
    choice.splitSolidFaces = splitSolidFaces_->isChecked();
    choice.maximumPartCount = static_cast<int>(maxParts_->value());
    choice.minimumPartWidthMm = minWidth_->value();
    // 欄は % で見せて、中では比で持つ。% のまま比較すると桁を間違える。
    choice.maximumReliefDepthRatio = reliefDepth_->value() / 100.0;
    choice.minimumReliefLigamentMm = reliefLigament_->value();
    choice.fidelity = static_cast<int>(fidelity_->value());
    choice.rangeUMin = rangeUMin_->value();
    choice.rangeUMax = rangeUMax_->value();
    choice.rangeVMin = rangeVMin_->value();
    choice.rangeVMax = rangeVMax_->value();
    const auto parsed = kachakacha::v2::app::ParseBoundaryList(manual_->text().toStdString());
    if (parsed.HasValue()) {
        choice.manualBoundaries = parsed.Value();
    }
    return choice;
}

bool V2FabricationDock::ManualBoundariesReadable(QString* error) const
{
    const auto parsed = kachakacha::v2::app::ParseBoundaryList(manual_->text().toStdString());
    if (parsed.HasValue()) {
        return true;
    }
    if (error != nullptr) {
        *error = QString::fromStdString(parsed.FirstCode() + " "
            + parsed.FirstSummaryJa() + " " + parsed.FirstDetailsJa());
    }
    return false;
}

void V2FabricationDock::SetChoice(const FabricationChoice& choice)
{
    loading_ = true;
    method_->setCurrentIndex(choice.method == FabricationMethod::BandApproximation ? 0 : 1);
    for (int index = 0; index < kSplitAxisChoices; ++index) {
        if (kSplitAxisValues[index] == choice.splitAxis) {
            splitAxis_->setCurrentIndex(index);
        }
    }
    adaptive_->setChecked(choice.adaptiveSpacing);
    splitAtCorners_->setChecked(choice.splitAtCorners);
    equalParts_->setValue(static_cast<double>(choice.equalPartCount));
    automatic_->setChecked(choice.automaticBoundaries);
    splitSolidFaces_->setChecked(choice.splitSolidFaces);
    manual_->setText(QString::fromStdString(
        kachakacha::v2::app::FormatBoundaryList(choice.manualBoundaries)));
    maxParts_->setValue(static_cast<double>(choice.maximumPartCount));
    minWidth_->setValue(choice.minimumPartWidthMm);
    reliefDepth_->setValue(choice.maximumReliefDepthRatio * 100.0);
    reliefLigament_->setValue(choice.minimumReliefLigamentMm);
    fidelity_->setValue(static_cast<double>(choice.fidelity));
    rangeUMin_->setValue(choice.rangeUMin);
    rangeUMax_->setValue(choice.rangeUMax);
    rangeVMin_->setValue(choice.rangeVMin);
    rangeVMax_->setValue(choice.rangeVMax);
    loading_ = false;
    RefreshMethodRows();
}

void V2FabricationDock::SetMaterialHandler(
    std::function<void(const QString& material, int layers)> handler)
{
    materialHandler_ = std::move(handler);
}

void V2FabricationDock::SetMaterial(const QString& material, int layers)
{
    material_->setText(material);
    layers_->setValue(static_cast<double>(layers));
}

QString V2FabricationDock::MaterialName() const
{
    return material_->text();
}

int V2FabricationDock::LayerCount() const
{
    return static_cast<int>(layers_->value());
}

void V2FabricationDock::PressApplyMaterial()
{
    if (materialHandler_) {
        materialHandler_(material_->text(), LayerCount());
    }
}

void V2FabricationDock::SetRange(double uMin, double uMax, double vMin, double vMax)
{
    rangeUMin_->setValue(uMin);
    rangeUMax_->setValue(uMax);
    rangeVMin_->setValue(vMin);
    rangeVMax_->setValue(vMax);
}

void V2FabricationDock::SetChoiceChangedHandler(std::function<void()> handler)
{
    choiceChanged_ = std::move(handler);
}

void V2FabricationDock::SetParameterMm(ParameterId id, double value)
{
    loading_ = true;
    if (id == ParameterId::ExtrudeDistance) {
        thickness_->setValue(value);
    } else if (id == ParameterId::MaxDeviationMm) {
        deviation_->setValue(value);
    }
    loading_ = false;
}

void V2FabricationDock::SetParameterHandler(std::function<void(ParameterId, double)> handler)
{
    parameterHandler_ = std::move(handler);
}

void V2FabricationDock::SetAssemblyPercent(double percent)
{
    loading_ = true;
    assembly_->setValue(percent);
    if (bendSlider_ != nullptr) {
        bendSlider_->setValue(static_cast<int>(percent + 0.5));
    }
    loading_ = false;
}

double V2FabricationDock::AssemblyPercent() const
{
    return assembly_->value();
}

void V2FabricationDock::TypeAssemblyPercent(double percent)
{
    assembly_->setValue(percent);   // valueChanged → SyncRadiusFromPercent
    if (bendSlider_ != nullptr) {
        bendSlider_->setValue(static_cast<int>(percent + 0.5));   // スライダも同じ値を指す
    }
}

void V2FabricationDock::TypeRadiusMm(double radiusMm)
{
    if (radius_ != nullptr) {
        radius_->setValue(radiusMm);   // valueChanged → SyncPercentFromRadius
    }
}

int V2FabricationDock::SplitPieces() const
{
    return splitPieces_ == nullptr ? 2 : splitPieces_->value();
}

void V2FabricationDock::SetSplitPieces(int pieces)
{
    if (splitPieces_ != nullptr) {
        splitPieces_->setValue(pieces);
    }
}

int V2FabricationDock::SplitPercent() const
{
    return splitPercent_ == nullptr || !splitPercent_->isEnabled() ? 50 : splitPercent_->value();
}

void V2FabricationDock::SetSplitPercent(int percent)
{
    if (splitPercent_ != nullptr) {
        splitPercent_->setValue(percent);
    }
}

QString V2FabricationDock::PartNumbersText() const
{
    return parts_->text();
}

void V2FabricationDock::SetPartNumbersText(const QString& text)
{
    parts_->setText(text);
}

void V2FabricationDock::SetPartNumbersChangedHandler(std::function<void()> handler)
{
    partNumbersChanged_ = std::move(handler);
}

void V2FabricationDock::SetPartInfoText(const QString& text)
{
    if (partInfo_ != nullptr) {
        partInfo_->setText(text);
    }
}

QString V2FabricationDock::PartInfoText() const
{
    return partInfo_ == nullptr ? QString() : partInfo_->text();
}

void V2FabricationDock::SetAssemblyHandler(
    std::function<void(double percent, const QString& parts)> handler)
{
    assemblyHandler_ = std::move(handler);
}

void V2FabricationDock::PressApplyAssembly()
{
    if (assemblyHandler_) {
        assemblyHandler_(assembly_->value(), parts_->text());
    }
}

FreezeOutput V2FabricationDock::FreezeOutputChoice() const
{
    switch (freeze_->currentIndex()) {
    case 1:  return FreezeOutput::PartsOnly;
    case 2:  return FreezeOutput::Both;
    case 3:  return FreezeOutput::WiresAndSurfaces;
    default: return FreezeOutput::WiresOnly;
    }
}

void V2FabricationDock::SetFreezeOutput(kachakacha::v2::fabrication::FreezeOutput value)
{
    loading_ = true;
    freeze_->setCurrentIndex(value == FreezeOutput::PartsOnly ? 1
            : value == FreezeOutput::Both                     ? 2
            : value == FreezeOutput::WiresAndSurfaces          ? 3
                                                              : 0);
    loading_ = false;
}

void V2FabricationDock::SetFreezeOutputHandler(
    std::function<void(kachakacha::v2::fabrication::FreezeOutput)> handler)
{
    freezeHandler_ = std::move(handler);
}

void V2FabricationDock::SetRunHandler(std::function<void(const char*)> handler)
{
    runHandler_ = std::move(handler);
}

void V2FabricationDock::PressRun(const char* command)
{
    if (runHandler_) {
        runHandler_(command);
    }
}

void V2FabricationDock::SetMessage(const QString& text)
{
    message_->setText(text);
}

QString V2FabricationDock::MessageText() const
{
    return message_->text();
}

int V2FabricationDock::StageIndex() const
{
    return stages_ == nullptr ? -1 : stages_->currentIndex();
}

void V2FabricationDock::SetStageIndex(int index)
{
    if (stages_ != nullptr && index >= 0 && index < stages_->count()) {
        stages_->setCurrentIndex(index);
    }
}

//! 組立率の欄へ入力の焦点を移す(メニュー「組立状態」の行き先。窓は出さない)。
void V2FabricationDock::FocusAssemblyField()
{
    if (assembly_ != nullptr) {
        assembly_->setFocus();
        assembly_->selectAll();
    }
}

void V2FabricationDock::SetModelText(const QString& text)
{
    model_->setText(text);
}

void V2FabricationDock::SetManualBoundariesText(const QString& text)
{
    manual_->setText(text);
}

void V2FabricationDock::SetAutomaticBoundaries(bool automatic)
{
    automatic_->setChecked(automatic);
}

void V2FabricationDock::SetMaximumPartCount(int count)
{
    maxParts_->setValue(static_cast<double>(count));
}

void V2FabricationDock::SetSplitAxisIndex(int index)
{
    splitAxis_->setCurrentIndex(index);
}

int V2FabricationDock::SplitAxisIndex() const
{
    return splitAxis_->currentIndex();
}

void V2FabricationDock::SetSplitAtCorners(bool on)
{
    splitAtCorners_->setChecked(on);
}

void V2FabricationDock::SetEqualPartCount(int count)
{
    equalParts_->setValue(static_cast<double>(count));
}

double V2FabricationDock::RadiusMm() const
{
    return radius_ == nullptr ? 0.0 : radius_->value();
}

bool V2FabricationDock::RadiusLocked() const
{
    return radiusLocked_;
}

void V2FabricationDock::ShowRadius(const kachakacha::v2::fabrication::BendRadius& bend,
    double percent)
{
    if (radius_ == nullptr) {
        return;
    }
    loading_ = true;
    shownBend_ = bend;
    bendShown_ = bend.flatLengthMm > 0.0 && bend.radiusMm > 0.0;
    const auto shown = kachakacha::v2::fabrication::RadiusAtPercent(bend, percent);
    radius_->setValue(shown.value_or(0.0));
    radius_->setEnabled(shown.has_value());
    radiusLocked_ = bend.lock == kachakacha::v2::fabrication::ValueLock::Locked;
    if (radiusState_ != nullptr) {
        radiusState_->setText(QString::fromUtf8(
            std::string(kachakacha::v2::fabrication::ValueLockNameJa(bend.lock)).c_str()));
    }
    if (lockRadius_ != nullptr) {
        lockRadius_->setText(radiusLocked_ ? QStringLiteral("固定を外す")
                                           : QStringLiteral("固定"));
    }
    loading_ = false;
}

bool V2FabricationDock::RadiusUsable() const
{
    return radius_ != nullptr && radius_->isEnabled();
}

QString V2FabricationDock::RadiusStateTextJa() const
{
    return radiusState_ == nullptr ? QString() : radiusState_->text();
}

void V2FabricationDock::ShowRadiusUnavailable(const QString& whyJa)
{
    if (radius_ == nullptr) {
        return;
    }
    loading_ = true;
    bendShown_ = false;
    radius_->setValue(0.0);
    radius_->setEnabled(false);
    radiusLocked_ = false;
    if (radiusState_ != nullptr) {
        radiusState_->setText(whyJa);
    }
    if (lockRadius_ != nullptr) {
        lockRadius_->setText(QStringLiteral("固定"));
    }
    loading_ = false;
}

void V2FabricationDock::SetRadiusHandler(std::function<void(double, bool)> handler)
{
    radiusHandler_ = std::move(handler);
}

void V2FabricationDock::PressLockRadius()
{
    if (radiusHandler_) {
        // 押すと自動と固定が入れ替わる。いま欄に出ている半径をそのまま渡す。
        radiusHandler_(RadiusMm(), !radiusLocked_);
    }
}

void V2FabricationDock::SetPolicyHandler(std::function<void(int)> handler)
{
    policyHandler_ = std::move(handler);
}

bool V2FabricationDock::ClickBendPreset(int percent)
{
    for (QPushButton* button : bendPresets_) {
        if (button->text() == QStringLiteral("%1").arg(percent) && button->isVisible()) {
            button->click();
            return true;
        }
    }
    return false;
}

std::vector<int> V2FabricationDock::BendPresets() const
{
    std::vector<int> values;
    for (QPushButton* button : bendPresets_) {
        values.push_back(button->text().toInt());
    }
    return values;
}
