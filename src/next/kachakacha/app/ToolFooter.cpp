#include "kachakacha/app/ToolFooter.h"
#include <charconv>

namespace kachakacha::v2::app {
namespace {

[[nodiscard]] std::string BooleanToken(modeling::ExtrudeBooleanMode mode)
{
    switch (mode) {
    case modeling::ExtrudeBooleanMode::NewPart:      return "New";
    case modeling::ExtrudeBooleanMode::AddToPart:    return "Add";
    case modeling::ExtrudeBooleanMode::SubtractFromPart: return "Cut";
    }
    return "New";
}

[[nodiscard]] std::string OutputToken(const ExtrudeOutputs& outputs)
{
    switch (PresetForOutputs(outputs)) {
    case ExtrudeOutputPreset::SolidOnly:     return "Solid";
    case ExtrudeOutputPreset::WiresOnly:     return "Wires";
    case ExtrudeOutputPreset::WiresAndSolid: return "Solid+Wires";
    case ExtrudeOutputPreset::EndWireOnly:   return "EndWire";
    case ExtrudeOutputPreset::Custom:        break;
    }
    return "Custom";
}

[[nodiscard]] std::string MethodToken(modeling::GuideSurfaceMethod method)
{
    switch (method) {
    case modeling::GuideSurfaceMethod::PlanarBoundary: return "Plane";
    case modeling::GuideSurfaceMethod::RuledSections:  return "Ruled";
    case modeling::GuideSurfaceMethod::LoftSections:   return "Loft";
    case modeling::GuideSurfaceMethod::GuidedLoft:     return "GuidedLoft";
    case modeling::GuideSurfaceMethod::GordonNetwork:  return "Gordon";
    case modeling::GuideSurfaceMethod::BoundaryFill:   return "BoundaryFill";
    case modeling::GuideSurfaceMethod::OffsetGuide:    return "Offset";
    case modeling::GuideSurfaceMethod::Revolve:        return "Revolve";
    case modeling::GuideSurfaceMethod::FourEdgePatch:  return "FourEdge";
    case modeling::GuideSurfaceMethod::CurveNetworkExact: return "GordonExact";
    }
    return "Loft";
}

//! 入力欄の桁まで表示し、整数にも従来の小数部を1桁残す。
[[nodiscard]] std::string Millimetres(double value)
{
    char buffer[64];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::fixed, 9);
    if (result.ec != std::errc{}) return "—";
    std::string text(buffer, result.ptr);
    while (text.size() > 2 && text.back() == '0' && text[text.size()-2] != '.') text.pop_back();
    if (text == "-0.0") text = "0.0";
    return text + "mm";
}

} // namespace

std::string ExtrudeFooterLine(const ExtrudeInputState& state, const std::string& targetName,
    const std::vector<std::string>& profileNames)
{
    std::string line = "押し出し: TARGET=";
    line += targetName.empty() ? std::string("(なし)") : targetName;
    line += " / PROFILE=";
    if (profileNames.empty()) {
        line += "(なし)";
    } else {
        for (std::size_t index = 0; index < profileNames.size(); ++index) {
            if (index > 0) {
                line += ",";
            }
            line += profileNames[index];
        }
    }
    line += " / " + Millimetres(state.distanceMm);
    line += " / " + BooleanToken(state.operation);
    line += " / OUTPUT=" + OutputToken(state.outputs);
    return line;
}

std::string SurfaceFooterLine(const SurfaceInputState& state, bool previewShown)
{
    std::string line = "面を作る: METHOD=" + MethodToken(state.method);
    line += " / SECTIONS=" + std::to_string(state.sections.size());
    line += " / GUIDES=" + std::to_string(state.guides.size());
    line += " / BOUNDARIES=" + std::to_string(state.boundaries.size());
    // **次のクリックがどの欄へ入るか**も、ここに出す(引継ぎ 2026-09-17 の 1)。
    line += " / NEXT=" + (state.autoRoles && !state.slotChosenByUser
                                 ? std::string("おまかせ")
                                 : std::string(SurfaceSlotNameJa(state.method, state.activeSlot)));
    // **まだ文書に入っていないことを、ここでも言う。**
    line += previewShown ? " / Preview only" : " / no preview";
    return line;
}

std::string ToolKeyHintJa()
{
    return ToolKeyHintJa(true);
}

std::string ToolKeyHintJa(bool confirmAvailable)
{
    // 全角の空きで区切る。正本の footer の右側と同じ。
    std::string hint = "Tab 候補切替　Ctrl 任意の複数選択　Esc 中止";
    if (confirmAvailable) hint += "　Enter 確定";
    return hint;
}

} // namespace kachakacha::v2::app
