#pragma once

#include "kachakacha/fabrication/FabricationSettings.h"
#include "kachakacha/kernel/OcctThicken.h"

#include <QCheckBox>
#include <QComboBox>
#include <QVBoxLayout>
#include <QWidget>
#include <algorithm>
#include <string_view>

namespace v2ui {

// Scoped to the explicit part-generation panel. Automatic generation and the
// normal thickness tool must not inherit a hidden override from an earlier job.
class GenerationThickness final : public QWidget {
    using Placement = kachakacha::v2::fabrication::ThicknessPlacement;
public:
    explicit GenerationThickness(QWidget* owner) : QWidget(owner)
    {
        setObjectName("generationThickness");
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(2);
        side_ = new QComboBox(this);
        side_->setObjectName("generationThicknessSide");
        side_->addItem(QStringLiteral("板厚方向は「厚み」の設定を使用"), -1);
        side_->addItem(QStringLiteral("内側（近似面の裏へ）"), static_cast<int>(Placement::Inside));
        side_->addItem(QStringLiteral("外側（近似面の表へ）"), static_cast<int>(Placement::Outside));
        side_->addItem(QStringLiteral("中央（両側へ半分ずつ）"), static_cast<int>(Placement::Centered));
        side_->setToolTip(QStringLiteral("板厚を増やす向きは各面の法線が基準です。左右で法線が逆のときは部材を別々に選んでください。"));
        layout->addWidget(side_);
        correct_ = new QCheckBox(QStringLiteral("反対面を補正（板厚にずれが生じます）"), this);
        correct_->setObjectName("generationCorrectOpposite");
        correct_->setToolTip(QStringLiteral("必要な面でのみ補正します。生成後に法線厚みと位置ずれの標本値を表示します。"));
        layout->addWidget(correct_);
        ruled_ = new QCheckBox(QStringLiteral("折れ帯の表裏を直線で結ぶ（旧版では開けません）"), this);
        ruled_->setObjectName("generationRuledBand");
        ruled_->setToolTip(QStringLiteral("平面が折れ目でつながる帯に使用します。新しい厚み履歴が残る文書は版3で保存します。"));
        layout->addWidget(ruled_);
        connect(correct_, &QCheckBox::toggled, this, [this](bool checked) {
            if (checked) ruled_->setChecked(false);
        });
        connect(ruled_, &QCheckBox::toggled, this, [this](bool checked) {
            if (checked) correct_->setChecked(false);
        });
    }

    void ShowFor(int output, std::string_view command)
    {
        setVisible((output == 1 || output == 2) &&
            (command == "fabrication.freeze_state" || command == "fabrication.freeze_target"));
    }
    static GenerationThickness* Find(QWidget* dock)
    {
        return dock ? dynamic_cast<GenerationThickness*>(dock->findChild<QWidget*>("generationThickness")) : nullptr;
    }
    static GenerationThickness* Active(QWidget* dock)
    {
        auto* panel = Find(dock);
        return panel && panel->isVisible() && panel->isEnabled() ? panel : nullptr;
    }
    static void ResetReport(QWidget* dock)
    {
        if (auto* panel = Find(dock)) panel->count_ = 0;
    }
    static QString Report(QWidget* dock)
    {
        const auto* panel = Find(dock);
        if (!panel || !panel->count_) return {};
        return QStringLiteral("\n補正 %1 枚。法線厚み（標本）%2〜%3 mm、位置ずれ最大 %4 mm、RMS（最大部材）%5 mm。")
            .arg(panel->count_).arg(panel->min_,0,'f',4).arg(panel->max_,0,'f',4)
            .arg(panel->deviation_,0,'f',4).arg(panel->rms_,0,'f',4);
    }
    void Record(const kachakacha::v2::kernel::ThickenedSolid& solid)
    {
        if (!solid.corrected) return;
        min_ = count_ ? std::min(min_,solid.normalThicknessMinMm) : solid.normalThicknessMinMm;
        max_ = count_ ? std::max(max_,solid.normalThicknessMaxMm) : solid.normalThicknessMaxMm;
        deviation_ = count_ ? std::max(deviation_,solid.maxOffsetDeviationMm) : solid.maxOffsetDeviationMm;
        rms_ = count_ ? std::max(rms_,solid.rmsOffsetDeviationMm) : solid.rmsOffsetDeviationMm;
        ++count_;
    }
    Placement Side(Placement fallback) const
    {
        const int choice = side_->currentData().toInt();
        return choice < 0 ? fallback : static_cast<Placement>(choice);
    }
    bool Correct() const { return correct_->isChecked(); }
    bool RuledBand() const { return ruled_->isChecked(); }
private:
    QComboBox* side_ = nullptr;
    QCheckBox* correct_ = nullptr;
    QCheckBox* ruled_ = nullptr;
    int count_ = 0;
    double min_ = 0., max_ = 0., deviation_ = 0., rms_ = 0.;
};
} // namespace v2ui
