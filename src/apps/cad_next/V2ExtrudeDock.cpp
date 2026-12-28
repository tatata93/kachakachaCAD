#include "V2NumericSpinBox.h"
#include "V2MainWindow.h"
#include "V2ExtrudeDock.h"
#include "V2StockPanel.h"
#include "V2ContactStopInput.h"
#include "V2PanelFrame.h"

#include "kachakacha/app/ExtrudeOptions.h"
#include "kachakacha/app/ExtrudePlan.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDockWidget>
#include <QObject>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QKeyEvent>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <cstddef>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>

namespace {

// The closed list changes selection on every arrow key. Keep direct picks
// synchronous, but don't build a solid for each entry the user passes.
class StopSelector final : public QComboBox {
public:
    using QComboBox::QComboBox;
    bool navigating = false;
protected:
    void keyPressEvent(QKeyEvent* event) override {
        const auto key = event->key();
        QScopedValueRollback<bool> guard(navigating, key == Qt::Key_Up || key == Qt::Key_Down
            || key == Qt::Key_PageUp || key == Qt::Key_PageDown || key == Qt::Key_Home || key == Qt::Key_End);
        QComboBox::keyPressEvent(event);
    }
};

using kachakacha::v2::modeling::ExtrudeBooleanMode;
using kachakacha::v2::modeling::ExtrudeDirectionMode;
using kachakacha::v2::modeling::ExtrudeExtentMode;

[[nodiscard]] QString Text(std::string_view value)
{
    return QString::fromUtf8(std::string(value).c_str());
}

constexpr const char* kFromBlockedJa =
    "開始面(From)はまだ選べません(核に開始面の押し出しがありません)。輪郭の面から押します。";
constexpr const char* kTaperBlockedJa = "テーパーはまだ付けられません(核に角度付き押し出しがありません)。";

//! 操作の欄に並べる順。立体を選んでいるときだけ出す。
constexpr ExtrudeBooleanMode kBooleans[] = {
    ExtrudeBooleanMode::AddToPart,
    ExtrudeBooleanMode::SubtractFromPart,
    ExtrudeBooleanMode::NewPart,
};

} // namespace

//! 見出しと「1. 入力」(UI の正本の header-card と section 1)。
//!
//! 組み立てを分けてあるのは、1関数100行の門のためである。
//! 切る場所は「入力の欄」と「結果の欄」の境目にした。
void V2ExtrudeDock::BuildHeaderAndInputRows(QVBoxLayout* layout)
{
    // 見出しと、いまの様子(UI の正本の header-card)。
    state_ = new QLabel(body_);
    state_->setWordWrap(true);
    layout->addWidget(state_);
    auto* surfaceThickness = new QPushButton(QStringLiteral("面に沿う厚み"), body_);
    surfaceThickness->setObjectName(QStringLiteral("extrudeSurfaceThickness"));
    layout->addWidget(surfaceThickness);
    QObject::connect(surfaceThickness, &QPushButton::clicked, this, [this] {
        if (chooseSurfaceThickness) chooseSurfaceThickness();
    });
    auto* note = new QLabel(QStringLiteral(
        "押す面・閉じた輪郭を選び、方向と距離を設定します。線上のクリックで1本ずつ追加・解除、内側のクリックで領域を選べます。"),
        body_);
    note->setWordWrap(true);
    layout->addWidget(note);

    // 1. 入力。**対象と輪郭を別の欄にする**(UI の正本「1. 入力」)。
    // 1本の文字列にしていたので、どちらを選び直すのか読めなかった。
    layout->addWidget(MakePanelSectionTitle(body_, QStringLiteral("入力")));
    targetRole_ = new V2RoleInput(body_, QStringLiteral("② 足す／引く相手"));
    profileRole_ = new V2RoleInput(body_, QStringLiteral("① 押す面／輪郭"));
    targetValue_ = targetRole_->value; reselectTarget_ = targetRole_->clear;
    profileValue_ = profileRole_->value; profileLabel_ = profileRole_->name;
    reselectProfile_ = profileRole_->clear;
    profileRole_->arm->setObjectName(QStringLiteral("extrudePickProfile"));
    targetRole_->arm->setObjectName(QStringLiteral("extrudePickTarget"));
    layout->addWidget(profileRole_); layout->addWidget(targetRole_);
    QObject::connect(profileRole_->arm, &QPushButton::clicked, this, [this] {
        SetActiveInput(false); if (armInput) armInput(false);
    });
    QObject::connect(targetRole_->arm, &QPushButton::clicked, this, [this] {
        SetActiveInput(true); if (armInput) armInput(true);
    });
    targetRole_->removeItem = [this](int) { if (reselectTargetHandler_) reselectTargetHandler_(); };
    profileRole_->removeItem = [this](int index) { if (removeProfile) removeProfile(index); };

    // 読み取りの全文は、欄が狭いときのために残す。
    input_ = new QLabel(body_);
    input_->setWordWrap(true);
    input_->setVisible(false);

    layout->addWidget(MakePanelSectionTitle(body_, QStringLiteral("結果")));

}

//! 「2. 結果」の欄(範囲・距離・方向・演算・出力)。1関数100行の門のため組み立てを分ける。
void V2ExtrudeDock::BuildOptionRows(QVBoxLayout* layout)
{
    // 2. いま変えられる主なもの。
    form_ = new QFormLayout();
    form_->setContentsMargins(0, 0, 0, 0);
    form_->setSpacing(3);
    distance_ = new V2NumericSpinBox(body_, V2NumericSpinBox::Precision::ModelGeometry);
    distance_->setObjectName(QStringLiteral("extrudeDistance"));
    distance_->setRange(-100000.0, 100000.0);
    distance_->setSingleStep(1.0);
    distance_->setSuffix(QStringLiteral(" mm"));
    distance_->setValue(10.0);

    // 開始面(From)。核に無いので押せない形 + 理由(指示書 P-03)。
    fromValue_ = new QLabel(QStringLiteral("輪郭の面から(固定)"), body_);
    fromValue_->setEnabled(false);
    fromValue_->setToolTip(QString::fromUtf8(kFromBlockedJa));
    form_->addRow(QStringLiteral("開始面"), fromValue_);

    // 範囲は 5 通り全部をここに(P-02)。詳細の窓へ回さない。
    extent_ = new QComboBox(body_);
    extent_->setObjectName(QStringLiteral("extrudeExtent"));
    for (const auto mode : kachakacha::v2::app::ExtrudeExtents()) {
        extent_->addItem(Text(kachakacha::v2::app::ExtrudeExtentNameJa(mode)));
    }
    form_->addRow(QStringLiteral("範囲"), extent_);
    form_->addRow(QStringLiteral("距離"), distance_);
    BuildContactStopRow();
    secondDistance_ = new V2NumericSpinBox(body_, V2NumericSpinBox::Precision::ModelGeometry);
    secondDistance_->setObjectName(QStringLiteral("extrudeSecondDistance"));
    secondDistance_->setRange(0.0, 100000.0);
    secondDistance_->setSingleStep(1.0);
    secondDistance_->setSuffix(QStringLiteral(" mm"));
    secondDistance_->setValue(10.0);
    form_->addRow(QStringLiteral("逆側の距離"), secondDistance_);
    BuildStopRows();
    endCap_ = new V2EndCapInput(dynamic_cast<V2MainWindow*>(parentWidget()), body_);
    endCap_->changed = [this] { if (!loading_ && optionHandler_) optionHandler_(); };
    form_->addRow(endCap_);

    BuildDirectionFields();

    // テーパー。核に無いので押せない形 + 理由(P-07)。
    taper_ = new V2NumericSpinBox(body_);
    taper_->setRange(-89.0, 89.0);
    taper_->setDecimals(1);
    taper_->setSuffix(QStringLiteral(" 度"));
    taper_->setEnabled(false);
    taper_->setToolTip(QString::fromUtf8(kTaperBlockedJa));
    form_->addRow(QStringLiteral("テーパー"), taper_);

    boolean_ = new QComboBox(body_);
    for (const ExtrudeBooleanMode mode : kBooleans) {
        boolean_->addItem(
            QString::fromUtf8(std::string(kachakacha::v2::app::ExtrudeBooleanNameJa(mode))
                    .c_str()));
    }
    boolean_->setObjectName("extrudeOperation");
    boolean_->setCurrentIndex(2);
    form_->addRow(QStringLiteral("操作"), boolean_);
    form_->addRow(new V2StockPanel(body_,boolean_));

    outputPreset_ = new QComboBox(body_);
    for (const auto preset : kachakacha::v2::app::ExtrudeOutputPresets()) {
        outputPreset_->addItem(QString::fromUtf8(
            std::string(kachakacha::v2::app::ExtrudeOutputPresetNameJa(preset)).c_str()));
    }
    form_->addRow(QStringLiteral("出力プリセット"), outputPreset_);

    outBody_ = new QCheckBox(QStringLiteral("ソリッド / 面"), body_);
    outStartWire_ = new QCheckBox(QStringLiteral("開始側の輪郭ワイヤー"), body_);
    outEndWire_ = new QCheckBox(QStringLiteral("押し出し先の輪郭ワイヤー"), body_);
    outSideWires_ = new QCheckBox(QStringLiteral("側面ワイヤー"), body_);
    outBody_->setChecked(true);
    form_->addRow(QStringLiteral("出力"), outBody_);
    form_->addRow(QString(), outStartWire_);
    form_->addRow(QString(), outEndWire_);
    form_->addRow(QString(), outSideWires_);
    layout->addLayout(form_);

}

V2ExtrudeDock::V2ExtrudeDock(QWidget* parent)
    : QDockWidget(QStringLiteral("押し出し"), parent)
{
    setObjectName(QStringLiteral("extrudeDock"));
    body_ = new QWidget(this);
    auto* rootLayout = new QVBoxLayout(body_);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(6);

    auto* content = new QWidget(body_);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(4);

    BuildHeaderAndInputRows(layout);

    BuildOptionRows(layout);

    // 3. 状態と、下の3つのボタン(UI の正本「3. 状態」と actions)。
    layout->addWidget(MakePanelSectionTitle(body_, QStringLiteral("状態")));
    result_ = new QLabel(body_);
    result_->setObjectName(QStringLiteral("extrudeResult"));
    result_->setWordWrap(true);
    layout->addWidget(result_);

    details_ = new QPushButton(QStringLiteral("詳細..."), body_);
    layout->addWidget(details_);
    layout->addStretch(1);

    auto* scroll = new QScrollArea(body_);
    scroll->setObjectName(QStringLiteral("extrudeSettingsScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidget(content);
    rootLayout->addWidget(scroll, 1);
    warning_=new QLabel(body_);
    warning_->setObjectName(QStringLiteral("extrudeMaterialWarning"));
    warning_->setWordWrap(true);
    warning_->setTextFormat(Qt::PlainText);
    warning_->setStyleSheet(QStringLiteral("QLabel { background:#fff3cd; color:#533f00; padding:5px; }"));
    warning_->hide();
    rootLayout->addWidget(warning_);

    // 並びは正本のとおり: キャンセル / 再プレビュー / 確定。
    auto* buttons = new QHBoxLayout();
    cancel_ = new QPushButton(QStringLiteral("キャンセル Esc"), body_);
    rePreview_ = new QPushButton(QStringLiteral("再プレビュー"), body_);
    confirm_ = new QPushButton(QStringLiteral("確定 Enter"), body_);
    buttons->addWidget(cancel_);
    buttons->addWidget(rePreview_);
    buttons->addWidget(confirm_);
    MarkCancelConfirm(cancel_, confirm_);
    rootLayout->addLayout(buttons);
    setWidget(body_);

    ConnectRows();
    ApplyRows();
}

//! 欄の便りを繋ぐ。組み立てと分けてあるのは、1関数100行の門のためである。
//! 切る場所は「並べる」と「繋ぐ」の境目にした。
void V2ExtrudeDock::ConnectRows()
{
    QObject::connect(distance_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        if (!loading_ && distanceHandler_) {
            distanceHandler_(value);
        }
    });
    const auto option = [this] {
        if (!loading_ && optionHandler_) {
            CancelTargetDelay();
            optionHandler_();
        }
    };
    QObject::connect(direction_, &QComboBox::currentIndexChanged, this, [this, option] {
        ApplyExtentRows();
        option();
    });
    QObject::connect(extent_, &QComboBox::currentIndexChanged, this, [this, option] {
        ApplyExtentRows();
        option();
    });
    ConnectStopSelector();
    QObject::connect(secondDistance_, &QDoubleSpinBox::valueChanged, this,
        [option](double) { option(); });
    for (QDoubleSpinBox* field : {customX_, customY_, customZ_}) {
        QObject::connect(field, &QDoubleSpinBox::valueChanged, this,
            [option](double) { option(); });
    }
    // 出力プリセット → 4項目。
    QObject::connect(outputPreset_, &QComboBox::currentIndexChanged, this,
        [this, option] {
            if (loading_) {
                return;
            }
            SyncOutputRows(true);
            option();
        });
    // 4項目 → プリセットの名前。どちらを触っても表示が食い違わない。
    for (QCheckBox* box : {outBody_, outStartWire_, outEndWire_, outSideWires_}) {
        QObject::connect(box, &QCheckBox::toggled, this, [this, option] {
            if (loading_) {
                return;
            }
            SyncOutputRows(false);
            option();
        });
    }
    QObject::connect(boolean_, &QComboBox::currentIndexChanged, this, [this, option] {
        if (!loading_) {
            // 人が選んだ。以後、棚を出し直しても既定へ戻さない。
            operationChosenByUser_ = true;
            ApplyRows();
        }
        option();
    });
    QObject::connect(reverse_, &QPushButton::clicked, this, [this, option] {
        reversed_ = !reversed_;
        option();
    });
    QObject::connect(confirm_, &QPushButton::clicked, this, [this] {
        if (confirmHandler_) {
            confirmHandler_();
        }
    });
    QObject::connect(cancel_, &QPushButton::clicked, this, [this] {
        if (cancelHandler_) {
            cancelHandler_();
        }
    });
    QObject::connect(rePreview_, &QPushButton::clicked, this, [this] {
        // 下見を作り直す。いまの欄のとおりに出し直すだけで、文書は変えない。
        if (optionHandler_) {
            optionHandler_();
        }
    });
    QObject::connect(details_, &QPushButton::clicked, this, [this] {
        if (detailsHandler_) {
            detailsHandler_();
        }
    });
    QObject::connect(reselectTarget_, &QPushButton::clicked, this, [this] {
        if (reselectTargetHandler_) {
            reselectTargetHandler_();
        }
    });
    QObject::connect(reselectProfile_, &QPushButton::clicked, this, [this] {
        if (reselectProfileHandler_) {
            reselectProfileHandler_();
        }
    });
}

//! 入力(加工する立体と輪郭)が同じか。演算の既定を当て直すかの判断に使う。
bool V2ExtrudeDock::SameInputs(const kachakacha::v2::app::ExtrudePlan& left,
    const kachakacha::v2::app::ExtrudePlan& right)
{
    return left.targetSolid == right.targetSolid && left.profiles == right.profiles;
}

void V2ExtrudeDock::ShowPlan(const kachakacha::v2::app::ExtrudePlan& plan,
    const QString& targetNameJa, const QString& profileNamesJa)
{
    const kachakacha::v2::app::ExtrudePlan previous = plan_;
    plan_ = plan;
    QString text;
    if (!targetNameJa.isEmpty()) {
        text += QStringLiteral("対象立体：%1\n").arg(targetNameJa);
    }
    if (!profileNamesJa.isEmpty()) {
        text += QStringLiteral("%1：%2\n")
                    .arg(plan.profileIsFace ? QStringLiteral("面") : QStringLiteral("輪郭"))
                    .arg(profileNamesJa);
    }
    if (!plan.needsJa.empty()) {
        // 足りないときは、何を選べばよいかをここに出す。
        text += QString::fromStdString(plan.needsJa);
    }
    input_->setText(text.trimmed());
    // 2欄に分けて出す。**どちらを選び直すのかが読める。**
    targetValue_->setText(targetNameJa.isEmpty() ? QStringLiteral("(選んでいません)")
                                                 : targetNameJa);
    profileLabel_->setText(QStringLiteral("① 押す面／輪郭"));
    targetRole_->SetItems(targetNameJa.isEmpty() ? QStringList{} : QStringList{targetNameJa});
    profileValue_->setText(profileNamesJa.isEmpty() ? QStringLiteral("(選んでいません)")
                                                    : profileNamesJa);
    state_->setText(plan.readyToPreview ? QStringLiteral("押し出し — プレビュー可能")
                                        : QStringLiteral("押し出し — 面・輪郭を選択"));
    // 既定の操作を当てるのは **入力が変わったときだけ** である(R1 B4)。
    // 棚を出し直すたびに当て直すと、人が選んだ「足す/引く/新しい部品」が
    // 黙って戻る。入力が同じなら、選んだままにしておく。
    const bool inputChanged = plan.kind != previous.kind || !SameInputs(plan, previous);
    if (inputChanged || !operationChosenByUser_) {
        loading_ = true;
        for (int index = 0; index < static_cast<int>(std::size(kBooleans)); ++index) {
            if (kBooleans[index] == plan.defaultOperation) {
                boolean_->setCurrentIndex(index);
                break;
            }
        }
        loading_ = false;
        if (inputChanged) {
            operationChosenByUser_ = false;
        }
    }
    ApplyRows();
}

//! いまの入力で意味のない欄は出さない。
void V2ExtrudeDock::ApplyRows()
{
    using kachakacha::v2::app::ExtrudeInputKind;
    const bool hasTarget = plan_.kind == ExtrudeInputKind::SolidAndProfile
        || plan_.kind == ExtrudeInputKind::SolidAndFace;
    form_->setRowVisible(boolean_,true);
    auto& stock = V2StockPanel::Of(*this);
    stock.setVisible(!hasTarget);
    targetRole_->setVisible(hasTarget || !stock.Enabled());
    const bool ready = plan_.readyToPreview;
    // 面を選んだ場合も、法線・任意方向・直線方向を選び分ける。
    form_->setRowVisible(direction_, true);
    form_->setRowVisible(reverse_, true);
    form_->setRowVisible(extent_, true);
    form_->setRowVisible(fromValue_, false);
    form_->setRowVisible(taper_, false);
    ApplyExtentRows();
    confirm_->setEnabled(ready);
    details_->setEnabled(ready);
    // 入力前にも役割を指定して選べる。
    reselectTarget_->setVisible(true);
    reselectProfile_->setVisible(true);
    reselectTarget_->setText(QStringLiteral("全解除"));
    reselectProfile_->setText(QStringLiteral("全解除"));
    // 「状態」の中身は `ShowStatusLines` が持つ(UI の正本「3. 状態」)。
    // ここで書くと、通った道を出したあとに一言で上書きしてしまう。
    if (!ready) {
        result_->setText(QString());
        warning_->clear();warning_->hide();
    }
}

void V2ExtrudeDock::SetDistanceMm(double value)
{
    loading_ = true;
    distance_->setValue(value);
    loading_ = false;
}

//! 人が距離を打ったのと同じ扱いにする。試験も本物と同じ道を通す。
//!
//! `SetDistanceMm` は棚を書き直すための道で、知らせを止めてある。
//! 試験がそれを使うと、矢印は前の距離のままになり、
//! 「棚に出ている値」と「実際に作る形」が食い違ったまま試験が通ってしまう。
void V2ExtrudeDock::TypeDistanceMm(double value)
{
    distance_->setValue(value);
    if (distanceHandler_) {
        distanceHandler_(value);
    }
}

//! 棚で選んでいる向きの決め方。
//!
//! ふだん出ているのは「面に垂直」と「作業平面に垂直」の2つ。
//! 前者は選んだ輪郭(または面)の平面の法線、後者はいま作図している面の法線。
//! **ここを読まないと、欄は見た目だけで何も変わらない**(Codex R4 B1)。
//!
//! 詳細の窓で X 方向や自由な向きを決めたときは、3つ目としてその名前が出る。
//! 出さずにいると、棚は「作業平面に垂直」と見せながら別の向きへ押すことになり、
//! そのうえ棚の欄をひとつ触っただけで、決めた向きが黙って捨てられていた
//! (Codex P1-EXTRUDE-R6 B2)。
//! 範囲と方向に応じて、距離 / 逆側の距離 / 相手 / 向きの数 を出し入れする。
//! 効かない欄を出したままにすると「選んだのに効かない」になる。
void V2ExtrudeDock::ApplyExtentRows()
{
    // Cancel only the picker whose mode is being left, also for blocked-signal restores.
    if (directionPick_ && directionPick_->isChecked()
        && DirectionMode() != ExtrudeDirectionMode::SelectedVector && directionPickHandler_)
        directionPickHandler_();
    if (stopPick_ && stopPick_->isChecked()
        && ExtentMode() != ExtrudeExtentMode::ToTarget && stopPickHandler_)
        stopPickHandler_();
    if (endCap_) endCap_->SetExtentVisible(ExtentMode() == ExtrudeExtentMode::ToTarget);
    if (form_ == nullptr || distance_ == nullptr) {
        return;
    }
    const ExtrudeExtentMode extent = ExtentMode();
    form_->setRowVisible(distance_, kachakacha::v2::app::ExtentUsesDistance(extent));
    form_->setRowVisible(secondDistance_,
        kachakacha::v2::app::ExtentUsesSecondDistance(extent));
    form_->setRowVisible(stopRow_, kachakacha::v2::app::ExtentUsesTarget(extent));
    form_->setRowVisible(stopOffset_, kachakacha::v2::app::ExtentUsesTarget(extent));
    const ExtrudeDirectionMode direction = DirectionMode();
    form_->setRowVisible(customRow_, direction == ExtrudeDirectionMode::CustomXYZ);
    form_->setRowVisible(directionReferenceRow_, direction == ExtrudeDirectionMode::SelectedVector);
}

//! 棚で選んでいる向きの決め方。7 通り全部を名前で出している(P-04)。
//! **ここを読まないと、欄は見た目だけで何も変わらない**(Codex R4 B1)。
ExtrudeDirectionMode V2ExtrudeDock::DirectionMode() const
{
    const auto& modes = kachakacha::v2::app::ExtrudeDirections();
    const int index = direction_ == nullptr ? -1 : direction_->currentIndex();
    if (index < 0 || index >= static_cast<int>(modes.size())) {
        return ExtrudeDirectionMode::ProfileNormal;
    }
    return modes[static_cast<std::size_t>(index)];
}

void V2ExtrudeDock::ChooseDirection(ExtrudeDirectionMode mode)
{
    if (direction_ == nullptr) {
        return;
    }
    // 出し入れの途中で「人が選んだ」ことにしない。棚を映すだけである。
    const bool blocked = direction_->blockSignals(true);
    const auto& modes = kachakacha::v2::app::ExtrudeDirections();
    for (std::size_t index = 0; index < modes.size(); ++index) {
        if (modes[index] == mode) {
            direction_->setCurrentIndex(static_cast<int>(index));
        }
    }
    direction_->blockSignals(blocked);
    ApplyExtentRows();
}

kachakacha::v2::geometry::Vector3 V2ExtrudeDock::CustomDirection() const
{
    if (DirectionMode() == ExtrudeDirectionMode::SelectedVector) {
        const int index = directionReference_->currentIndex() - 1;
        return index >= 0 && index < static_cast<int>(directionReferences_.size())
            ? directionReferences_[index].direction : kachakacha::v2::geometry::Vector3{};
    }
    return kachakacha::v2::geometry::Vector3{customX_->value(), customY_->value(),
        customZ_->value()};
}

void V2ExtrudeDock::SetCustomDirection(const kachakacha::v2::geometry::Vector3& direction)
{
    const bool was = loading_;
    loading_ = true;
    for (QDoubleSpinBox* field : {customX_, customY_, customZ_}) {
        field->blockSignals(true);
    }
    customX_->setValue(direction.x);
    customY_->setValue(direction.y);
    customZ_->setValue(direction.z);
    for (QDoubleSpinBox* field : {customX_, customY_, customZ_}) {
        field->blockSignals(false);
    }
    loading_ = was;
}

//! 棚で選んでいる終端。5 通り全部を名前で出している(P-02)。
ExtrudeExtentMode V2ExtrudeDock::ExtentMode() const
{
    const auto& modes = kachakacha::v2::app::ExtrudeExtents();
    const int index = extent_ == nullptr ? -1 : extent_->currentIndex();
    if (index < 0 || index >= static_cast<int>(modes.size())) {
        return ExtrudeExtentMode::Distance;
    }
    return modes[static_cast<std::size_t>(index)];
}

//! 人が選んだのと同じ道(signal を塞がない)。**自己試験はこちらを使う。**
//! ChooseExtent/ChooseDirection は棚を映すだけなので、combo の配線が切れても気づけない。
bool V2ExtrudeDock::PickDirection(ExtrudeDirectionMode mode)
{
    if (direction_ == nullptr) {
        return false;
    }
    const auto& modes = kachakacha::v2::app::ExtrudeDirections();
    for (std::size_t index = 0; index < modes.size(); ++index) {
        if (modes[index] == mode) {
            direction_->setCurrentIndex(static_cast<int>(index));
            return true;
        }
    }
    return false;
}

bool V2ExtrudeDock::PickExtent(ExtrudeExtentMode mode)
{
    if (extent_ == nullptr) {
        return false;
    }
    const auto& modes = kachakacha::v2::app::ExtrudeExtents();
    for (std::size_t index = 0; index < modes.size(); ++index) {
        if (modes[index] == mode) {
            extent_->setCurrentIndex(static_cast<int>(index));
            return true;
        }
    }
    return false;
}

void V2ExtrudeDock::ChooseExtent(ExtrudeExtentMode mode)
{
    if (extent_ == nullptr) {
        return;
    }
    const bool blocked = extent_->blockSignals(true);
    const auto& modes = kachakacha::v2::app::ExtrudeExtents();
    for (std::size_t index = 0; index < modes.size(); ++index) {
        if (modes[index] == mode) {
            extent_->setCurrentIndex(static_cast<int>(index));
        }
    }
    extent_->blockSignals(blocked);
    ApplyExtentRows();
}

double V2ExtrudeDock::SecondDistanceMm() const
{
    return secondDistance_->value();
}

void V2ExtrudeDock::SetSecondDistanceMm(double value)
{
    const bool blocked = secondDistance_->blockSignals(true);
    secondDistance_->setValue(value);
    secondDistance_->blockSignals(blocked);
}

void V2ExtrudeDock::ConnectStopSelector()
{
    QObject::connect(targetDelay_, &QTimer::timeout, this, [this] {
        if (!loading_ && target_->isVisible() && optionHandler_) optionHandler_();
    });
    QObject::connect(target_, &QComboBox::currentIndexChanged, this, [this] {
        if (loading_ || !optionHandler_) return;
        if (!static_cast<StopSelector*>(target_)->navigating) {
            CancelTargetDelay();
            optionHandler_();
            return;
        }
        const bool first = !TargetPreviewPending();
        targetDelay_->start();
        if (first) optionHandler_(); // Invalidate the old preview immediately.
    });
}

bool V2ExtrudeDock::TargetPreviewPending() const
{
    return targetDelay_ && targetDelay_->isActive();
}

void V2ExtrudeDock::CancelTargetDelay()
{
    if (targetDelay_) targetDelay_->stop();
}

//! 終端候補の更新時はID・線上の位置・個別フェイスを照合して選択を戻す。
void V2ExtrudeDock::SetTargets(const std::vector<ExtrudeTargetChoice>& targets)
{
    bool same = targets.size() == targets_.size();
    for (std::size_t index = 0; same && index < targets.size(); ++index) {
        same = targets[index].entityId == targets_[index].entityId
            && targets[index].labelJa == targets_[index].labelJa;
    }
    if (same) {
        return;
    }
    const auto chosenId = TargetEntityId();
    const auto chosenParameter = TargetParameter();
    const auto frozen = TargetFaceBrep();
    const auto chosenLabel = target_->currentText();
    targets_ = targets;
    if (chosenId && !frozen.empty()) targets_.push_back({*chosenId, chosenLabel, {}, -1.0, frozen});
    const bool blocked = target_->blockSignals(true);
    target_->clear();
    for (const auto& choice : targets_) {
        target_->addItem(choice.labelJa);
    }
    if (targets_.empty()) {
        target_->setPlaceholderText(QStringLiteral("終端の面を選択してください"));
    }
    target_->setCurrentIndex(-1);
    for (int i = 0; chosenId && i < static_cast<int>(targets_.size()); ++i)
        if (targets_[i].entityId == *chosenId && targets_[i].parameter == chosenParameter
            && targets_[i].faceBrep == frozen) target_->setCurrentIndex(i);
    target_->blockSignals(blocked);
}

std::optional<kachakacha::v2::base::EntityId> V2ExtrudeDock::TargetEntityId() const
{
    const int index = target_ == nullptr ? -1 : target_->currentIndex();
    if (index < 0 || index >= static_cast<int>(targets_.size())) {
        return std::nullopt;
    }
    return targets_[static_cast<std::size_t>(index)].entityId;
}

void V2ExtrudeDock::ChooseTarget(const std::optional<kachakacha::v2::base::EntityId>& id)
{
    if (target_ == nullptr || !id.has_value()) {
        return;
    }
    const bool blocked = target_->blockSignals(true);
    for (std::size_t index = 0; index < targets_.size(); ++index) {
        if (targets_[index].entityId == *id) {
            target_->setCurrentIndex(static_cast<int>(index));
            break;
        }
    }
    target_->blockSignals(blocked);
}

std::vector<QString> V2ExtrudeDock::ExtentLabels() const
{
    std::vector<QString> labels;
    for (int index = 0; index < extent_->count(); ++index) {
        labels.push_back(extent_->itemText(index));
    }
    return labels;
}

std::vector<QString> V2ExtrudeDock::DirectionLabels() const
{
    std::vector<QString> labels;
    for (int index = 0; index < direction_->count(); ++index) {
        labels.push_back(direction_->itemText(index));
    }
    return labels;
}

bool V2ExtrudeDock::SecondDistanceShown() const
{
    return secondDistance_ != nullptr && secondDistance_->isVisible();
}

bool V2ExtrudeDock::TargetRowShown() const
{
    return target_ != nullptr && target_->isVisible();
}

QString V2ExtrudeDock::FromBlockedReasonJa() const
{
    return fromValue_ == nullptr || fromValue_->isEnabled() ? QString()
                                                            : fromValue_->toolTip();
}

QString V2ExtrudeDock::TaperBlockedReasonJa() const
{
    return taper_ == nullptr || taper_->isEnabled() ? QString() : taper_->toolTip();
}

kachakacha::v2::app::ExtrudeOutputs V2ExtrudeDock::Outputs() const
{
    kachakacha::v2::app::ExtrudeOutputs outputs;
    outputs.body = outBody_ != nullptr && outBody_->isChecked();
    outputs.startWire = outStartWire_ != nullptr && outStartWire_->isChecked();
    outputs.endWire = outEndWire_ != nullptr && outEndWire_->isChecked();
    outputs.sideWires = outSideWires_ != nullptr && outSideWires_->isChecked();
    return outputs;
}

void V2ExtrudeDock::ShowOutputs(const kachakacha::v2::app::ExtrudeOutputs& outputs)
{
    if (outBody_ == nullptr) {
        return;
    }
    const bool was = loading_;
    loading_ = true;
    outBody_->setChecked(outputs.body);
    outStartWire_->setChecked(outputs.startWire);
    outEndWire_->setChecked(outputs.endWire);
    outSideWires_->setChecked(outputs.sideWires);
    SyncOutputRows(false);
    loading_ = was;
}

//! 出力の欄どうしを合わせる。
//!
//! プリセットを選んだら4項目をそのとおりにする。4項目を触ったら、
//! いまの組み合わせに当たるプリセットの名前へ変える(無ければ「カスタム」)。
//! **どちらを触っても、画面の2つの表示が食い違わない。**
void V2ExtrudeDock::SyncOutputRows(bool fromPreset)
{
    using kachakacha::v2::app::ExtrudeOutputPresets;
    if (outputPreset_ == nullptr || outBody_ == nullptr) {
        return;
    }
    const auto& presets = ExtrudeOutputPresets();
    const bool was = loading_;
    loading_ = true;
    if (fromPreset) {
        const int index = outputPreset_->currentIndex();
        if (index >= 0 && index < static_cast<int>(presets.size())
            && presets[static_cast<std::size_t>(index)]
                != kachakacha::v2::app::ExtrudeOutputPreset::Custom) {
            const auto wanted = kachakacha::v2::app::OutputsForPreset(
                presets[static_cast<std::size_t>(index)]);
            outBody_->setChecked(wanted.body);
            outStartWire_->setChecked(wanted.startWire);
            outEndWire_->setChecked(wanted.endWire);
            outSideWires_->setChecked(wanted.sideWires);
        }
    } else {
        const auto preset = kachakacha::v2::app::PresetForOutputs(Outputs());
        for (std::size_t index = 0; index < presets.size(); ++index) {
            if (presets[index] == preset) {
                outputPreset_->setCurrentIndex(static_cast<int>(index));
                break;
            }
        }
    }
    // ソリッドを作らないなら、足す・引くは起きない。触れる欄にしておくと
    // 「選んだのに効かない」ことになる(オーナー指示)。
    if (boolean_ != nullptr) {
        const bool applies = outBody_->isChecked();
        boolean_->setEnabled(applies);
        boolean_->setToolTip(applies
                ? QStringLiteral("足す・引く・新しい部品。加工する立体があるときに効きます。")
                : QStringLiteral("ソリッドを作らないので、足す・引くは起きません。"));
    }
    loading_ = was;
}

void V2ExtrudeDock::ShowStatusLines(const std::vector<QString>& lines, bool canConfirm)
{
    QStringList warnings;
    for(const auto& line:lines)if(line.startsWith(QStringLiteral("警告: ")))warnings.push_back(line);
    warning_->setText(warnings.join(QStringLiteral("\n")));
    warning_->setVisible(!warnings.empty());
    if (result_ != nullptr) {
        QString text;
        for (const QString& line : lines) {
            if (!text.isEmpty()) {
                text += QStringLiteral("\n");
            }
            text += line;
        }
        result_->setText(text);
    }
    if (confirm_ != nullptr) {
        confirm_->setEnabled(canConfirm);
    }
    if (showOperationHint) {
        const auto operation = Outputs().body ? boolean_->currentText() : QStringLiteral("ワイヤーのみ");
        const auto detail = canConfirm ? QStringLiteral("Enter で確定、Esc で中止")
            : (lines.empty() ? QStringLiteral("入力を確認してください。") : lines.back());
        showOperationHint(QStringLiteral("押し出し　操作：%1　%2").arg(operation, detail));
    }
}

bool V2ExtrudeDock::CanConfirm() const
{
    return confirm_ && confirm_->isEnabled();
}

double V2ExtrudeDock::DistanceMm() const
{
    return distance_->value();
}

kachakacha::v2::modeling::ExtrudeBooleanMode V2ExtrudeDock::BooleanMode() const
{
    const int index = boolean_->currentIndex();
    if (index < 0 || index >= static_cast<int>(std::size(kBooleans))) {
        return ExtrudeBooleanMode::NewPart;
    }
    return kBooleans[index];
}

bool V2ExtrudeDock::Symmetric() const
{
    return ExtentMode() == kachakacha::v2::modeling::ExtrudeExtentMode::SymmetricDistance;
}

bool V2ExtrudeDock::Reversed() const
{
    return reversed_;
}

void V2ExtrudeDock::SetDistanceHandler(std::function<void(double)> handler)
{
    distanceHandler_ = std::move(handler);
}

void V2ExtrudeDock::SetOptionHandler(std::function<void()> handler)
{
    optionHandler_ = std::move(handler);
}

void V2ExtrudeDock::SetActionHandlers(std::function<void()> confirm,
    std::function<void()> cancel, std::function<void()> details)
{
    confirmHandler_ = std::move(confirm);
    cancelHandler_ = std::move(cancel);
    detailsHandler_ = std::move(details);
}

void V2ExtrudeDock::SetReselectHandlers(std::function<void()> target,
    std::function<void()> profile)
{
    reselectTargetHandler_ = std::move(target);
    reselectProfileHandler_ = std::move(profile);
}

QString V2ExtrudeDock::InputTextJa() const
{
    return input_->text();
}

QString V2ExtrudeDock::TargetTextJa() const
{
    return targetValue_->text();
}

QString V2ExtrudeDock::ProfileTextJa() const
{
    return profileValue_->text();
}

// isVisible() は親(棚・窓)が画面に出ていないと偽になる。
// 画面を出さない自己試験では、出すと決めた欄まで「出ていない」ことになる。
// ここで見たいのは「出すと決めたか」なので isHidden() の裏を返す。
bool V2ExtrudeDock::OperationRowShown() const
{
    return !boolean_->isHidden();
}

bool V2ExtrudeDock::ReselectTargetShown() const
{
    return !reselectTarget_->isHidden();
}

bool V2ExtrudeDock::ReselectProfileShown() const
{
    return !reselectProfile_->isHidden();
}

void V2ExtrudeDock::PressReselectTarget()
{
    if (reselectTargetHandler_) {
        reselectTargetHandler_();
    }
}

void V2ExtrudeDock::PressReselectProfile()
{
    if (reselectProfileHandler_) {
        reselectProfileHandler_();
    }
}

void V2ExtrudeDock::PressConfirm()
{
    if (confirmHandler_) {
        confirmHandler_();
    }
}

void V2ExtrudeDock::PressCancel()
{
    if (cancelHandler_) {
        cancelHandler_();
    }
}

void V2ExtrudeDock::PressReverse()
{
    reversed_ = !reversed_;
    if (optionHandler_) {
        optionHandler_();
    }
}

void V2ExtrudeDock::ChooseBoolean(kachakacha::v2::modeling::ExtrudeBooleanMode mode)
{
    for (int index = 0; index < static_cast<int>(std::size(kBooleans)); ++index) {
        if (kBooleans[index] == mode) {
            boolean_->setCurrentIndex(index);
            // 欄を選んだのと同じ扱いにする。試験も本物と同じ道を通す。
            operationChosenByUser_ = true;
            break;
        }
    }
}

void V2ExtrudeDock::BuildDirectionFields()
{
    // 方向は 7 通り全部(P-04)。「数値で決める」は x, y, z の欄が生える。
    direction_ = new QComboBox(body_);
    direction_->setObjectName(QStringLiteral("extrudeDirection"));
    for (const auto mode : kachakacha::v2::app::ExtrudeDirections()) {
        direction_->addItem(Text(kachakacha::v2::app::ExtrudeDirectionNameJa(mode)));
    }
    form_->addRow(QStringLiteral("方向"), direction_);
    BuildDirectionReferenceRow();
    customRow_ = new QWidget(body_);
    auto* customLayout = new QHBoxLayout(customRow_);
    customLayout->setContentsMargins(0, 0, 0, 0);
    customLayout->setSpacing(2);
    for (QDoubleSpinBox** field : {&customX_, &customY_, &customZ_}) {
        *field = new V2NumericSpinBox(customRow_);
        (*field)->setRange(-100000.0, 100000.0);
        (*field)->setDecimals(6);
        (*field)->setObjectName(QStringLiteral("extrudeDirection")
            + (field==&customX_ ? QStringLiteral("X") : field==&customY_ ? QStringLiteral("Y") : QStringLiteral("Z")));
        (*field)->setKeyboardTracking(false);
        (*field)->setSingleStep(1.0);
        customLayout->addWidget(*field);
    }
    customZ_->setValue(1.0);
    form_->addRow(QStringLiteral("向き x y z"), customRow_);

    reverse_ = new QPushButton(QStringLiteral("方向を反転"), body_);
    reverse_->setObjectName(QStringLiteral("extrudeReverse"));
    reverse_->setCheckable(true);
    form_->addRow(QString(), reverse_);
}

void V2ExtrudeDock::BuildDirectionReferenceRow()
{
    directionReferenceRow_ = new QWidget(body_);
    auto* row = new QHBoxLayout(directionReferenceRow_);
    row->setContentsMargins(0, 0, 0, 0);
    directionReference_ = new QComboBox(directionReferenceRow_);
    directionReference_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    directionReference_->setObjectName(QStringLiteral("extrudeDirectionReference"));
    directionReference_->addItem(QStringLiteral("方向に使う直線を選択"));
    row->addWidget(directionReference_, 1);
    directionPick_ = new QPushButton(QStringLiteral("3Dで選ぶ"), directionReferenceRow_);
    directionPick_->setObjectName(QStringLiteral("extrudePickDirection"));
    directionPick_->setCheckable(true);
    row->addWidget(directionPick_);
    form_->addRow(QStringLiteral("方向の直線"), directionReferenceRow_);
    QObject::connect(directionPick_, &QPushButton::clicked, this, [this] {
        if (directionPickHandler_) directionPickHandler_();
    });
    QObject::connect(directionReference_, &QComboBox::currentIndexChanged, this, [this] {
        if (!loading_ && optionHandler_) optionHandler_();
    });
}

void V2ExtrudeDock::SetDirectionPickHandler(std::function<void()> handler)
{
    directionPickHandler_ = std::move(handler);
}

void V2ExtrudeDock::SetDirectionPicking(bool active)
{
    directionPick_->setChecked(active);
    directionPick_->setText(active ? QStringLiteral("選択中…") : QStringLiteral("3Dで選ぶ"));
}

std::vector<kachakacha::v2::base::EntityId> V2ExtrudeDock::DirectionReferenceIds() const
{
    std::vector<kachakacha::v2::base::EntityId> result;
    for (const auto& reference : directionReferences_) result.push_back(reference.entityId);
    return result;
}

bool V2ExtrudeDock::ChooseDirectionReference(kachakacha::v2::base::EntityId id)
{
    for (std::size_t i = 0; i < directionReferences_.size(); ++i) {
        if (directionReferences_[i].entityId == id) {
            directionReference_->setCurrentIndex(static_cast<int>(i + 1));
            return true;
        }
    }
    return false;
}

void V2ExtrudeDock::SetDirectionReferences(const std::vector<ExtrudeTargetChoice>& references)
{
    const int current = directionReference_->currentIndex() - 1;
    const auto id = current >= 0 && current < static_cast<int>(directionReferences_.size())
        ? directionReferences_[current].entityId : kachakacha::v2::base::EntityId{};
    const bool blocked = directionReference_->blockSignals(true);
    directionReferences_ = references;
    directionReference_->clear();
    directionReference_->addItem(QStringLiteral("方向に使う直線を選択"));
    for (std::size_t k = 0; k < references.size(); ++k) {
        directionReference_->addItem(references[k].labelJa);
        if (references[k].entityId == id) directionReference_->setCurrentIndex(static_cast<int>(k + 1));
    }
    directionReference_->blockSignals(blocked);
}

double V2ExtrudeDock::TargetParameter() const
{
    const int index = target_->currentIndex();
    return index >= 0 && index < static_cast<int>(targets_.size()) ? targets_[index].parameter : -1.0;
}

bool V2ExtrudeDock::DirectionReady() const
{
    const auto mode = DirectionMode();
    return (mode != ExtrudeDirectionMode::SelectedVector && mode != ExtrudeDirectionMode::CustomXYZ)
        || (CustomDirection().IsFinite() && CustomDirection().Length() > 1.0e-9);
}

void V2ExtrudeDock::SetReversed(bool reversed)
{
    reversed_ = reversed;
    reverse_->setChecked(reversed);
}

void V2ExtrudeDock::BuildContactStopRow()
{
    if (auto* window = dynamic_cast<V2MainWindow*>(parentWidget())) {
        contactStop_ = new V2ContactStopInput(*window, body_, "extrudeContactStop");
        contactStop_->changed = [this] { if (!loading_ && optionHandler_) optionHandler_(); };
        form_->addRow(contactStop_);
    }
}

void V2ExtrudeDock::BuildStopRows()
{
    form_->setRowWrapPolicy(QFormLayout::WrapLongRows);
    stopRow_ = new QWidget(body_);
    auto* layout = new QVBoxLayout(stopRow_);
    layout->setContentsMargins(0, 0, 0, 0);
    target_ = new StopSelector(stopRow_);
    targetDelay_ = new QTimer(target_);
    targetDelay_->setObjectName(QStringLiteral("extrudeTargetDelay"));
    targetDelay_->setSingleShot(true);
    targetDelay_->setInterval(140);
    layout->addWidget(new QLabel(QStringLiteral("③ 終端の面・線・点"), stopRow_));
    target_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    target_->setMinimumContentsLength(12);
    target_->setObjectName(QStringLiteral("extrudeStopReference"));
    target_->setPlaceholderText(QStringLiteral("終端の面を選択してください"));
    layout->addWidget(target_);
    auto* buttons = new QHBoxLayout();
    stopPick_ = new QPushButton(QStringLiteral("3Dビューで終端面を選ぶ"), stopRow_);
    stopPick_->setObjectName(QStringLiteral("extrudePickStop"));
    stopPick_->setCheckable(true);
    auto* clear = new QPushButton(QStringLiteral("解除"), stopRow_);
    clear->setObjectName(QStringLiteral("extrudeClearStop"));
    buttons->addWidget(stopPick_, 1); buttons->addWidget(clear);
    layout->addLayout(buttons);
    QObject::connect(stopPick_, &QPushButton::clicked, this, [this] { if (stopPickHandler_) stopPickHandler_(); });
    QObject::connect(clear, &QPushButton::clicked, this, [this] { target_->setCurrentIndex(-1); });
    form_->addRow(stopRow_);
    stopOffset_ = new V2NumericSpinBox(body_, V2NumericSpinBox::Precision::ModelGeometry);
    stopOffset_->setObjectName(QStringLiteral("extrudeStopOffset"));
    stopOffset_->setRange(-100000.0, 100000.0);
    stopOffset_->setSingleStep(0.1);
    stopOffset_->setSuffix(QStringLiteral(" mm"));
    stopOffset_->setToolTip(QStringLiteral("押し出し方向へ終端を移動。正は奥、負は手前。0は指定面まで。曲面の法線方向の距離ではありません。"));
    form_->addRow(QStringLiteral("終端オフセット"), stopOffset_);
    QObject::connect(stopOffset_, &QDoubleSpinBox::valueChanged, this, [this] { if (!loading_ && optionHandler_) optionHandler_(); });
}

void V2ExtrudeDock::SetStopPickHandler(std::function<void()> handler) { stopPickHandler_ = std::move(handler); }
void V2ExtrudeDock::SetStopPicking(bool active) {
    stopPick_->setChecked(active);
    stopPick_->setText(active ? QStringLiteral("3Dの面をクリック…") : QStringLiteral("3Dビューで終端面を選ぶ"));
}
double V2ExtrudeDock::TargetOffsetMm() const { return stopOffset_->value(); }
void V2ExtrudeDock::SetTargetOffsetMm(double value) {
    const bool blocked = stopOffset_->blockSignals(true); stopOffset_->setValue(value); stopOffset_->blockSignals(blocked);
}
std::string V2ExtrudeDock::TargetFaceBrep() const {
    const int i = target_->currentIndex();
    return i >= 0 && i < static_cast<int>(targets_.size()) ? targets_[i].faceBrep : std::string{};
}
void V2ExtrudeDock::PickStop(const ExtrudeTargetChoice& choice) {
    for (int i = 0; i < static_cast<int>(targets_.size()); ++i) {
        if (targets_[i].entityId == choice.entityId && targets_[i].parameter == choice.parameter
            && targets_[i].faceBrep == choice.faceBrep) { target_->setCurrentIndex(i); return; }
    }
    targets_.push_back(choice); target_->addItem(choice.labelJa);
    target_->setCurrentIndex(static_cast<int>(targets_.size()) - 1);
}
void V2ExtrudeDock::RestoreStop(const kachakacha::v2::app::ExtrudeChoice& choice) {
    endCap_->SetOptions(choice.endCap);
    const bool blocked = target_->blockSignals(true);
    if (!choice.targetEntityId) target_->setCurrentIndex(-1);
    else PickStop({*choice.targetEntityId, QStringLiteral("終端フェイス（選択時の形を保持）"), {}, choice.targetParameter, choice.targetFaceBrep});
    target_->blockSignals(blocked); SetTargetOffsetMm(choice.targetOffsetMm);
}
