#include "kachakacha/app/ThickenInputState.h"

#include <algorithm>
#include <cstdio>

namespace kachakacha::v2::app {

namespace {

using fabrication::ThicknessPlacement;

//! mm を小数1桁で。「2.0mm」のような、一番下の一行に出す形。
[[nodiscard]] std::string FormatMm1(double value)
{
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), value>0&&value<.1?"%.3f":"%.1f", value);
    return std::string(buffer);
}

std::string FormatThickness(double value)
{
    char buffer[64];std::snprintf(buffer,sizeof(buffer),"%.3f",value);
    std::string shown(buffer);
    while(shown.size()>2&&shown.back()=='0'&&shown[shown.size()-2]!='.')shown.pop_back();
    return shown;
}

} // namespace

ThickenInputState WithThickenPick(const ThickenInputState& state, const base::EntityId& id)
{
    ThickenInputState next = state;
    if (id.IsNil()) {
        return next;
    }
    // 入っているものを押せば外れる。入っていなければ足す(何枚でも)。
    const auto found = std::find(next.surfaces.begin(), next.surfaces.end(), id);
    if (found != next.surfaces.end()) {
        next.surfaces.erase(found);
        return next;
    }
    next.surfaces.push_back(id);
    return next;
}

ThickenInputState WithoutThickenSurface(const ThickenInputState& state, const base::EntityId& id)
{
    ThickenInputState next = state;
    next.surfaces.erase(std::remove(next.surfaces.begin(), next.surfaces.end(), id),
        next.surfaces.end());
    return next;
}

bool ThickenReadyToBuild(const ThickenInputState& state) noexcept
{
    if (state.surfaces.empty()) {
        return false;
    }
    if (state.toPlane) {
        return !state.targetPlane.IsNil();
    }
    return state.thicknessMm > 0.0;
}

std::vector<std::string> ThickenStatusLinesJa(const ThickenInputState& state,
    const ThickenPreviewOutcome& outcome, bool previewShown)
{
    std::vector<std::string> lines;
    lines.push_back(state.surfaces.empty()
            ? "▶ 次のクリック → 面"
            : "▶ Enter で確定(3D で押し直すと外れます。ほかの面を押せば足せます)");
    lines.push_back(std::string("面: ")
        + (state.surfaces.empty() ? std::string("× まだ")
                : state.surfaces.size() == 1
                ? std::string("✓ 入っている")
                : "✓ " + std::to_string(state.surfaces.size()) + " 枚(1 枚ずつ別の部品にします)"));
    if (state.surfaces.empty()) {
        lines.push_back("× 3D で形状ガイドの面を押してください");
        return lines;
    }
    if (state.toPlane) {
        lines.push_back(std::string("相手の作業平面: ")
            + (state.targetPlane.IsNil() ? "× まだ" : "✓ 選んでいる"));
        if (state.targetPlane.IsNil()) {
            lines.push_back("× 相手の作業平面を選んでください");
            return lines;
        }
    } else if (state.thicknessMm <= 0.0) {
        lines.push_back("× 厚みは 0 より大きくしてください");
        return lines;
    }
    if (state.sideMethod == domain::ThickenSideMethod::RuledV1) {
        lines.push_back("折れ帯の表裏を直線で結びます。厚みの履歴を保存すると旧版では開けません。");
    }
    if (!outcome.evaluated) {
        return lines;
    }
    if (!outcome.available) {
        lines.push_back("× "
            + (outcome.refusalJa.empty() ? std::string("作れません") : outcome.refusalJa));
        return lines;
    }
    lines.push_back("✓ 生成可能: "
        + (outcome.count > 1 ? std::to_string(outcome.count) + " 個、体積の合計 " : std::string("体積 "))
        + FormatMm1(outcome.volumeMm3) + " mm3");
    if (!state.toPlane) lines.back() += std::string(state.direction ? "、指定方向の移動距離 " : "、指定厚み ")
        + FormatThickness(outcome.thicknessMm) + " mm";
    if(outcome.corrected) {
        const auto mm=[](double v){char b[64];std::snprintf(b,sizeof(b),"%.3f",v);return std::string(b);};
        lines.push_back("反対面を補正。法線厚み（対応点・標本）: "+mm(outcome.normalThicknessMinMm)+"〜"+mm(outcome.normalThicknessMaxMm)+" mm");
        lines.push_back("位置ずれ 最大 "+mm(outcome.maxOffsetDeviationMm)+" mm / RMS（最大部材）"+mm(outcome.rmsOffsetDeviationMm)+" mm");
    }
    for(const auto& note:outcome.boundaryNotesJa)lines.push_back(note);
    lines.push_back(previewShown ? "✓ 下見を表示中(まだ文書へ保存していません)"
                                  : "× 下見が作れませんでした");
    return lines;
}

std::string ThickenFooterLine(const ThickenInputState& state, const std::string& surfaceName,
    const std::string& planeName, const ThickenPreviewOutcome& outcome, bool previewShown)
{
    std::string line = "厚み: ";
    line += "SURFACE=" + (state.surfaces.empty() ? std::string("(なし)") : surfaceName);
    line += " / ";
    if (state.toPlane) {
        line += "PLANE=" + (state.targetPlane.IsNil() ? std::string("(なし)") : planeName);
        line += " / 平面まで";
    } else {
        if (state.direction) line += "指定方向 ";
        line += FormatThickness(state.thicknessMm) + "mm";
        line += " / " + std::string(ThicknessPlacementNameJa(state.placement));
    }
    if (outcome.evaluated && outcome.available) {
        line += " / VOLUME=" + FormatMm1(outcome.volumeMm3) + "mm3";
    }
    line += previewShown ? " / Preview only" : " / no preview";
    return line;
}

} // namespace kachakacha::v2::app
