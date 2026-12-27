#include "V2NumericSpinBox.h"
#include "V2ThickenDock.h"
#include "V2StockPanel.h"
#include "V2ContactStopInput.h"
#include "V2MainWindow.h"
#include "V2PanelFrame.h"

#include <QComboBox>
#include <QCheckBox>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QObject>
#include <QPushButton>
#include <QResizeEvent>
#include <QString>
#include <QSizePolicy>
#include <QVBoxLayout>
#include <QWidget>

namespace {

using kachakacha::v2::fabrication::ThicknessPlacement;

void FitStatusText(QLabel& label)
{
    label.setMinimumHeight(label.heightForWidth(label.width()));
}

class ThickenStatusLabel final : public QLabel {
public:
    using QLabel::QLabel;

protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QLabel::resizeEvent(event);
        if (event->size().width() != event->oldSize().width()) FitStatusText(*this);
    }
};

[[nodiscard]] bool ClickIfVisible(QPushButton* button)
{
    if (button == nullptr || !button->isVisible() || !button->isEnabled()) {
        return false;   // 見えていない・押せないものは押せない。
    }
    button->click();
    return true;
}

} // namespace

V2ThickenDock::V2ThickenDock(QWidget* parent)
    : QDockWidget(QStringLiteral("厚み"), parent)
{
    setObjectName(QStringLiteral("thickenDock"));
    auto* body = new QWidget(this);
    setWidget(body);
    auto* layout = new QVBoxLayout(body);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(4);
    BuildDirectionControls(layout);

    layout->addWidget(MakePanelSectionTitle(body, QStringLiteral("入力")));
    surfaceRole_ = new V2RoleInput(body, QStringLiteral("① 厚みを付ける面"));
    surfaceValue_ = surfaceRole_->value; reselect_ = surfaceRole_->clear;
    layout->addWidget(surfaceRole_);
    QObject::connect(reselect_, &QPushButton::clicked, this, [this] { if (reselectHandler_) reselectHandler_(); });
    QObject::connect(surfaceRole_->arm, &QPushButton::clicked, this, [this] { if (armSurface) armSurface(); });
    surfaceRole_->removeItem = [this](int i) { if (removeSurface) removeSurface(i); };

    layout->addWidget(MakePanelSectionTitle(body, QStringLiteral("操作")));
    layout->addWidget(new V2StockPanel(body,nullptr));
    BuildPlacementCards(layout);
    BuildVectorControls(layout);
    layout->addWidget(reverseNormal_);
    BuildCorrectionCards(layout);

    auto* form = new QFormLayout();
    thicknessLabel_ = MakePanelSectionTitle(body, QStringLiteral("厚み"));
    thickness_ = new V2NumericSpinBox(body);
    thickness_->setObjectName(QStringLiteral("thickenAmount"));
    thickness_->setRange(0.0, 1000.0);
    thickness_->setDecimals(3);
    thickness_->setSuffix(QStringLiteral(" mm"));
    form->addRow(thicknessLabel_, thickness_);
    targetLabel_ = MakePanelSectionTitle(body, QStringLiteral("終端の面"));
    target_ = new QComboBox(body);
    target_->setObjectName(QStringLiteral("thickenTarget"));
    form->addRow(targetLabel_, target_);
    layout->addLayout(form);
    if (auto* window = dynamic_cast<V2MainWindow*>(parentWidget())) {
        contactStop_ = new V2ContactStopInput(*window, body, "thickenContactStop");
        layout->addWidget(contactStop_);
    }
    stopRole_ = new V2RoleInput(body, QStringLiteral("② 終端の面"));
    stopRole_->list->hide(); stopRole_->remove->hide();
    layout->addWidget(stopRole_);
    QObject::connect(stopRole_->arm, &QPushButton::clicked, this, [this] { if (armStop) armStop(); });
    QObject::connect(stopRole_->clear, &QPushButton::clicked, this, [this] { if (targetHandler_) targetHandler_({}); });
    offset_ = new V2NumericSpinBox(stopRole_); offset_->setRange(-100000,100000);
    offset_->setDecimals(3); offset_->setSuffix(QStringLiteral(" mm"));
    offset_->setObjectName(QStringLiteral("thickenStopOffset"));
    offset_->setToolTip(QStringLiteral("伸ばす向きに沿って終端をずらします。＋は奥、−は手前。"));
    stopRole_->layout()->addWidget(new QLabel(QStringLiteral("終端オフセット（＋奥／−手前）"),stopRole_));
    stopRole_->layout()->addWidget(offset_);
    QObject::connect(offset_, &QDoubleSpinBox::valueChanged, this, [this](double v) { if (!loading_ && changeOffset) changeOffset(v); });
    QObject::connect(thickness_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        if (!loading_ && thicknessHandler_) {
            thicknessHandler_(value);
        }
    });
    QObject::connect(target_, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (loading_ || !targetHandler_) {
            return;
        }
        if (index < 0 || index >= static_cast<int>(targets_.size())) {
            return;
        }
        targetHandler_(targets_[static_cast<std::size_t>(index)].entityId);
    });

    layout->addWidget(MakePanelSectionTitle(body, QStringLiteral("生成対象")));
    output_ = new V2SolidOutputSelector(body, "thickenOutput");
    layout->addWidget(output_);
    auto* independent=new QCheckBox(QStringLiteral("元の面に依存させない（独立した部品）"),body);
    independent->setObjectName(QStringLiteral("thickenIndependent"));
    independent->setToolTip(QStringLiteral("作成時点の形状を固定します。元の面を変更・削除しても追従しません。境界ワイヤーは常に独立です。"));
    layout->addWidget(independent);
    BuildStatusControls(layout,body);
    layout->addStretch(1);

    auto* actions = new QHBoxLayout();
    cancel_ = new QPushButton(QStringLiteral("キャンセル Esc"), body);
    confirm_ = new QPushButton(QStringLiteral("確定 Enter"), body);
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
    actions->addWidget(cancel_);
    actions->addStretch(1);
    actions->addWidget(confirm_);
    MarkCancelConfirm(cancel_, confirm_);
    layout->addLayout(actions);
    PinToolActions(this, cancel_, confirm_);
}

void V2ThickenDock::BuildVectorControls(QVBoxLayout* layout)
{
    auto* row = new QHBoxLayout();
    row->addWidget(new QLabel(QStringLiteral("方向"), widget()));
    direction_ = new QComboBox(widget());
    direction_->setObjectName(QStringLiteral("thickenDirection"));
    direction_->addItems({QStringLiteral("面の法線"),QStringLiteral("指定方向")});
    row->addWidget(direction_);
    vectorRow_ = new QWidget(widget());
    auto* fields = new QHBoxLayout(vectorRow_);
    fields->setContentsMargins(0,0,0,0);
    fields->setSpacing(2);
    const auto changed = [this] {
        if (loading_ || !changeDirection) return;
        if (direction_->currentIndex()==0) changeDirection(std::nullopt);
        else changeDirection(kachakacha::v2::geometry::Vector3{
            xyz_[0]->value(),xyz_[1]->value(),xyz_[2]->value()});
    };
    for (int i=0;i<3;++i) {
        const auto axis = QStringLiteral("XYZ").mid(i,1);
        auto* field = xyz_[i] = new V2NumericSpinBox(vectorRow_);
        field->setObjectName(QStringLiteral("thickenDirection")+axis);
        field->setAccessibleName(QStringLiteral("方向 ")+axis);
        field->setRange(-100000.,100000.);
        field->setDecimals(6);
        field->setKeyboardTracking(false);
        field->setValue(i==2?1.:0.);
        field->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
        fields->addWidget(new QLabel(axis,vectorRow_));
        fields->addWidget(field,1);
        connect(field,&QDoubleSpinBox::valueChanged,this,changed);
    }
    connect(direction_,&QComboBox::currentIndexChanged,this,changed);
    layout->addLayout(row);
    layout->addWidget(vectorRow_);
}

void V2ThickenDock::BuildDirectionControls(QVBoxLayout* layout)
{
    linearExtrusion_ = new QPushButton(QStringLiteral("一定方向の押し出し"), widget());
    linearExtrusion_->setObjectName(QStringLiteral("extrudeLinear"));
    linearExtrusion_->hide();
    layout->addWidget(linearExtrusion_);
    QObject::connect(linearExtrusion_, &QPushButton::clicked, this, [this] {
        if (chooseLinearExtrusion) chooseLinearExtrusion();
    });
    reverseNormal_ = new QPushButton(QStringLiteral("厚みが増える向きを反転"), widget());
    reverseNormal_->setObjectName(QStringLiteral("thickenReverseNormal"));
    reverseNormal_->setCheckable(true);
    reverseNormal_->setToolTip(QStringLiteral("面が持つ法線を外側の基準にします。法線が意図する内側を向く場合は反転します。"));
    QObject::connect(reverseNormal_, &QPushButton::toggled, this, [this](bool reversed) {
        if (!loading_ && changeNormalDirection) changeNormalDirection(reversed);
    });
}

void V2ThickenDock::SetExtrusionMode(bool active, bool reversed)
{
    linearExtrusion_->setVisible(active);
    reverseNormal_->setEnabled(!centeredCard_->isChecked()
        && (!toPlaneCard_->isChecked() || direction_->currentIndex()==1));
    const bool wasLoading = loading_;
    loading_ = true;
    reverseNormal_->setChecked(reversed);
    loading_ = wasLoading;
}

void V2ThickenDock::SetInspectionAvailable(bool available)
{
    inspect_->setVisible(available);
}

void V2ThickenDock::BuildStatusControls(QVBoxLayout* layout, QWidget* parent)
{
    layout->addWidget(MakePanelSectionTitle(parent, QStringLiteral("状態")));
    status_ = new ThickenStatusLabel(parent);
    status_->setObjectName(QStringLiteral("thickenStatus"));
    status_->setWordWrap(true);
    status_->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Minimum);
    layout->addWidget(status_);
    inspect_ = new QPushButton(QStringLiteral("拒否された形状を診断…"),parent);
    inspect_->setObjectName(QStringLiteral("thickenInspectRefusal"));
    inspect_->hide();
    QObject::connect(inspect_, &QPushButton::clicked, this, [this] {
        if (inspectRefusal) inspectRefusal();
    });
    layout->addWidget(inspect_);
}

void V2ThickenDock::BuildPlacementCards(QVBoxLayout* layout)
{
    // 1. 作り方。外側・中央・内側・平面まで。押して切り替える(押された形がいまの作り方)。
    layout->addWidget(MakePanelSectionTitle(widget(), QStringLiteral("作り方")));
    auto* cards = new QHBoxLayout();
    outsideCard_ = new QPushButton(QStringLiteral("外側"), widget());
    centeredCard_ = new QPushButton(QStringLiteral("中央"), widget());
    insideCard_ = new QPushButton(QStringLiteral("内側"), widget());
    outsideCard_->setToolTip(QStringLiteral("元の面を内面に固定します。矢印の側に材料を作ります。"));
    centeredCard_->setToolTip(QStringLiteral("元の面を中央として、両側へ厚みの半分ずつ付けます。"));
    insideCard_->setToolTip(QStringLiteral("元の面を外面に固定します。矢印の側に材料を作ります。"));
    toPlaneCard_ = new QPushButton(QStringLiteral("面まで"), widget());
    for (QPushButton* card : {outsideCard_, centeredCard_, insideCard_, toPlaneCard_}) {
        card->setCheckable(true);
        cards->addWidget(card);
    }
    QObject::connect(outsideCard_, &QPushButton::clicked, this, [this] {
        if (!loading_ && placementHandler_) {
            placementHandler_(ThicknessPlacement::Outside);
        }
    });
    QObject::connect(centeredCard_, &QPushButton::clicked, this, [this] {
        if (!loading_ && placementHandler_) {
            placementHandler_(ThicknessPlacement::Centered);
        }
    });
    QObject::connect(insideCard_, &QPushButton::clicked, this, [this] {
        if (!loading_ && placementHandler_) {
            placementHandler_(ThicknessPlacement::Inside);
        }
    });
    QObject::connect(toPlaneCard_, &QPushButton::clicked, this, [this] {
        if (!loading_ && toPlaneHandler_) {
            toPlaneHandler_();
        }
    });
    layout->addLayout(cards);
}

void V2ThickenDock::BuildCorrectionCards(QVBoxLayout* layout)
{
    correctionRow_ = new QWidget(widget());
    auto* row = new QHBoxLayout(correctionRow_);
    row->setContentsMargins(0,0,0,0);
    strictCard_ = new QPushButton(QStringLiteral("一定厚み"),correctionRow_);
    correctionCard_ = new QPushButton(QStringLiteral("反対面を補正"),correctionRow_);
    ruledCard_ = new QPushButton(QStringLiteral("折れ帯"),correctionRow_);
    ruledCard_->setObjectName(QStringLiteral("thickenRuledBand"));
    ruledCard_->setToolTip(QStringLiteral("平面が連なる帯の表裏を直線で結び、側面の対角線をなくします。厚み履歴を残すと旧版では開けません。"));
    strictCard_->setObjectName(QStringLiteral("thickenStrict"));
    correctionCard_->setObjectName(QStringLiteral("thickenCorrectOpposite"));
    strictCard_->setToolTip(QStringLiteral("指定厚みを厳密に保ちます。自己交差する条件では生成しません。"));
    correctionCard_->setToolTip(QStringLiteral("元の面を保ち、必要な場合に反対面の法線変位を滑らかにします。厚みのずれを表示します。中央付けは両側の新しい面を補正します。"));
    using Method = kachakacha::v2::domain::ThickenSideMethod;
    const auto add = [&](QPushButton* button, bool corrected, Method method) {
        button->setCheckable(true);
        button->setAutoExclusive(true);
        row->addWidget(button);
        QObject::connect(button, &QPushButton::clicked, this, [this, corrected, method] {
            if (!loading_ && correctionHandler_) correctionHandler_(corrected, method);
        });
    };
    add(strictCard_, false, Method::Legacy);
    add(correctionCard_, true, Method::Legacy);
    add(ruledCard_, false, Method::RuledV1);
    layout->addWidget(correctionRow_);
}

void V2ThickenDock::SetCorrectionHandler(MethodHandler handler)
{
    correctionHandler_ = std::move(handler);
}

bool V2ThickenDock::ClickCorrection(bool corrected)
{
    return ClickIfVisible(corrected ? correctionCard_ : strictCard_);
}

void V2ThickenDock::ShowInput(const kachakacha::v2::app::ThickenInputState& state,
    const QString& surfaceNameJa, const std::vector<QString>& statusLinesJa, bool canConfirm)
{
    if (contactStop_) contactStop_->SetAvailable(!state.toPlane);
    loading_ = true;
    surfaceValue_->setText(state.surfaces.empty() ? QStringLiteral("(選んでいません)")
                                                   : surfaceNameJa);
    outsideCard_->setChecked(!state.toPlane && state.placement == ThicknessPlacement::Outside);
    centeredCard_->setChecked(!state.toPlane && state.placement == ThicknessPlacement::Centered);
    insideCard_->setChecked(!state.toPlane && state.placement == ThicknessPlacement::Inside);
    toPlaneCard_->setChecked(state.toPlane);
    const bool ruled = state.sideMethod == kachakacha::v2::domain::ThickenSideMethod::RuledV1;
    strictCard_->setChecked(!state.correctOpposite && !ruled);
    correctionCard_->setChecked(state.correctOpposite);
    ruledCard_->setChecked(ruled);
    direction_->setItemText(0,state.toPlane ? QStringLiteral("終端へ自動") : QStringLiteral("面の法線"));
    direction_->setCurrentIndex(state.direction ? 1 : 0);
    vectorRow_->setVisible(state.direction.has_value());
    if (state.direction) {
        xyz_[0]->setValue(state.direction->x);
        xyz_[1]->setValue(state.direction->y);
        xyz_[2]->setValue(state.direction->z);
    }
    correctionRow_->setVisible(!state.toPlane && !state.direction);
    thicknessLabel_->setText(state.direction ? QStringLiteral("移動距離") : QStringLiteral("厚み"));
    reverseNormal_->setToolTip(state.direction ? QStringLiteral("入力した方向の正逆を切り替えます。")
        : QStringLiteral("面が持つ法線を外側の基準にします。法線が意図する内側を向く場合は反転します。"));
    if (auto* choice=direction_->parentWidget()->findChild<QCheckBox*>(QStringLiteral("thickenIndependent")))
        choice->setVisible(!state.direction);
    thickness_->setValue(state.thicknessMm);
    thicknessLabel_->setVisible(!state.toPlane);
    thickness_->setVisible(!state.toPlane);
    targetLabel_->setVisible(state.toPlane);
    target_->setVisible(state.toPlane);
    stopRole_->setVisible(state.toPlane);
    offset_->setValue(state.targetOffsetMm);
    target_->setCurrentIndex(-1);
    if (state.toPlane) {
        for (std::size_t index = 0; index < targets_.size(); ++index) {
            if (targets_[index].entityId == state.targetPlane) {
                target_->setCurrentIndex(static_cast<int>(index));
            }
        }
    }
    QString status;
    for (const QString& line : statusLinesJa) {
        if (!status.isEmpty()) {
            status += QStringLiteral("\n");
        }
        status += line;
    }
    status_->setText(status);
    FitStatusText(*status_);
    confirm_->setEnabled(canConfirm);
    loading_ = false;
}

void V2ThickenDock::SetTargets(const std::vector<ExtrudeTargetChoice>& targets)
{
    bool same = targets.size() == targets_.size();
    for (std::size_t index = 0; same && index < targets.size(); ++index) {
        same = targets[index].entityId == targets_[index].entityId
            && targets[index].labelJa == targets_[index].labelJa;
    }
    if (same) {
        return;
    }
    const auto chosen = TargetEntityId();
    targets_ = targets;
    const bool blocked = target_->blockSignals(true);
    target_->clear();
    for (const auto& choice : targets_) {
        target_->addItem(choice.labelJa);
    }
    if (targets_.empty()) {
        target_->addItem(QStringLiteral("(作業平面がありません。先に作業面を作ってください)"));
    }
    if (chosen.has_value()) {
        for (std::size_t index = 0; index < targets_.size(); ++index) {
            if (targets_[index].entityId == *chosen) {
                target_->setCurrentIndex(static_cast<int>(index));
            }
        }
    }
    target_->blockSignals(blocked);
}

std::optional<kachakacha::v2::base::EntityId> V2ThickenDock::TargetEntityId() const
{
    const int index = target_ == nullptr ? -1 : target_->currentIndex();
    if (index < 0 || index >= static_cast<int>(targets_.size())) {
        return std::nullopt;
    }
    return targets_[static_cast<std::size_t>(index)].entityId;
}

void V2ThickenDock::SetReselectHandler(std::function<void()> handler)
{
    reselectHandler_ = std::move(handler);
}

void V2ThickenDock::SetPlacementHandler(std::function<void(ThicknessPlacement)> handler)
{
    placementHandler_ = std::move(handler);
}

void V2ThickenDock::SetToPlaneHandler(std::function<void()> handler)
{
    toPlaneHandler_ = std::move(handler);
}

void V2ThickenDock::SetTargetHandler(
    std::function<void(const kachakacha::v2::base::EntityId&)> handler)
{
    targetHandler_ = std::move(handler);
}

void V2ThickenDock::SetThicknessHandler(std::function<void(double)> handler)
{
    thicknessHandler_ = std::move(handler);
}

void V2ThickenDock::SetActionHandlers(std::function<void()> confirm, std::function<void()> cancel)
{
    confirmHandler_ = std::move(confirm);
    cancelHandler_ = std::move(cancel);
}

bool V2ThickenDock::ClickReselect()
{
    return ClickIfVisible(reselect_);
}

bool V2ThickenDock::ClickPlacementCard(ThicknessPlacement value)
{
    switch (value) {
    case ThicknessPlacement::Outside:  return ClickIfVisible(outsideCard_);
    case ThicknessPlacement::Centered: return ClickIfVisible(centeredCard_);
    case ThicknessPlacement::Inside:   return ClickIfVisible(insideCard_);
    }
    return false;
}

bool V2ThickenDock::ClickToPlaneCard()
{
    return ClickIfVisible(toPlaneCard_);
}

bool V2ThickenDock::ClickConfirm()
{
    return ClickIfVisible(confirm_);
}

QString V2ThickenDock::SurfaceTextJa() const
{
    return surfaceValue_->text();
}

QString V2ThickenDock::StatusTextJa() const
{
    return status_->text();
}

bool V2ThickenDock::ThicknessRowShown() const
{
    return thickness_ != nullptr && thickness_->isVisible();
}

bool V2ThickenDock::TargetRowShown() const
{
    return target_ != nullptr && target_->isVisible();
}
