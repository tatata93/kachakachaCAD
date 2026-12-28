#pragma once

#include "kachakacha/app/FabricationEvaluate.h"

#include <QString>
#include <optional>
#include <string>

namespace v2ui {

// 帯近似の設定でも、既に平面の部材はそのまま平面パネルとして扱われる。
inline QString PanelMethodLabel(const kachakacha::v2::app::FabricationEvaluation& model,
    std::optional<std::size_t> panel = std::nullopt)
{
    using namespace kachakacha::v2::app;
    if (model.method == FabricationMethod::BandApproximation && model.bandPanelCount < model.panels.size()) {
        if (panel && *panel >= model.bandPanelCount) return QStringLiteral("平面パネル");
        if (!panel && model.bandPanelCount == 0) return QStringLiteral("平面パネル");
        if (!panel) return QStringLiteral("帯と平面パネル");
    }
    return QString::fromStdString(std::string(FabricationMethodNameJa(model.method)));
}

} // namespace v2ui
