#include "kachakacha/app/BooleanInputState.h"

#include <algorithm>
#include <cstdlib>

namespace kachakacha::v2::app {

namespace {

[[nodiscard]] std::string Cubic4(double value)
{
    // mm3 を小数4桁で。既存の状態文と同じ桁(RunBoolean の文言)。
    const long long scaled =
        static_cast<long long>(value * 10000.0 + (value < 0 ? -0.5 : 0.5));
    const long long whole = scaled / 10000;
    const long long rest = std::llabs(scaled % 10000);
    std::string tail = std::to_string(rest);
    while (tail.size() < 4) {
        tail = "0" + tail;
    }
    return std::to_string(whole) + "." + tail + " mm3";
}

} // namespace

std::string_view BooleanSlotKey(BooleanSlot slot) noexcept
{
    return slot == BooleanSlot::Target ? "TARGET" : "TOOL";
}

std::string_view BooleanSlotNameJa(BooleanSlot slot) noexcept
{
    return slot == BooleanSlot::Target ? "土台" : "相手";
}

std::string_view BooleanOperationLabelJa(BooleanKind kind) noexcept
{
    switch (kind) {
    case BooleanKind::Add:       return "足す";
    case BooleanKind::Cut:       return "引く";
    case BooleanKind::Intersect: return "交差";
    case BooleanKind::ContactWire: return "交わりにワイヤー";
    case BooleanKind::TrimOverlap: return "めり込みを削る";
    case BooleanKind::SplitOverlap: return "交わりで分割";
    }
    return "足す";
}

int BooleanModeOf(BooleanKind kind) noexcept
{
    switch (kind) {
    case BooleanKind::Add:       return 0;
    case BooleanKind::Cut:       return 1;
    case BooleanKind::Intersect: return 2;
    case BooleanKind::TrimOverlap: return 1;
    case BooleanKind::ContactWire:
    case BooleanKind::SplitOverlap: return 0;
    }
    return 0;
}

BooleanKind BooleanKindOfMode(int mode) noexcept
{
    return mode == 1 ? BooleanKind::Cut : mode == 2 ? BooleanKind::Intersect : BooleanKind::Add;
}

BooleanSlot NextBooleanSlot(const BooleanInputState& state) noexcept
{
    if (state.activeSlot.has_value()) {
        return *state.activeSlot;
    }
    return state.target.IsNil() ? BooleanSlot::Target : BooleanSlot::Tool;
}

BooleanInputState WithBooleanPick(const BooleanInputState& state, const base::EntityId& id)
{
    BooleanInputState next = state;
    if (id.IsNil()) {
        return next;
    }
    // 入っているものを押せば外れる。どちらの欄でも同じ。
    if (next.target == id) {
        next.target = base::EntityId{};
        next.activeSlot = BooleanSlot::Target;
        return next;
    }
    if (const auto found = std::find(next.tools.begin(), next.tools.end(), id);
        found != next.tools.end()) {
        next.tools.erase(found);
        next.activeSlot = BooleanSlot::Tool;
        return next;
    }
    const BooleanSlot slot = NextBooleanSlot(next);
    if (slot == BooleanSlot::Target) {
        next.target = id;
    } else {
        next.tools.push_back(id);   // 相手は何個でも
    }
    next.activeSlot.reset();   // 明示した欄は満たされた。次は空いている欄へ。
    return next;
}

BooleanInputState WithoutBooleanEntries(const BooleanInputState& state,
    const std::vector<base::EntityId>& ids)
{
    BooleanInputState next = state;
    for (const base::EntityId& id : ids) {
        if (next.target == id) {
            next.target = base::EntityId{};
        }
        next.tools.erase(std::remove(next.tools.begin(), next.tools.end(), id), next.tools.end());
    }
    return next;
}

BooleanInputState WithBooleanSlotCleared(const BooleanInputState& state, BooleanSlot slot)
{
    BooleanInputState next = state;
    if (slot == BooleanSlot::Target) {
        next.target = base::EntityId{};
    } else {
        next.tools.clear();
    }
    next.activeSlot = slot;
    return next;
}

BooleanInputState WithActiveBooleanSlot(const BooleanInputState& state, BooleanSlot slot)
{
    BooleanInputState next = state;
    next.activeSlot = slot;
    return next;
}

std::vector<base::EntityId> BooleanEntries(const BooleanInputState& state)
{
    std::vector<base::EntityId> entries;
    if (!state.target.IsNil()) {
        entries.push_back(state.target);
    }
    entries.insert(entries.end(), state.tools.begin(), state.tools.end());
    return entries;
}

bool BooleanReady(const BooleanInputState& state) noexcept
{
    return !state.target.IsNil() && !state.tools.empty()
        && std::find(state.tools.begin(), state.tools.end(), state.target) == state.tools.end();
}

std::string BooleanHintJa(const BooleanInputState& state)
{
    if (BooleanReady(state) && !state.activeSlot.has_value()) {
        return "Enter で確定(3D で押し直すと外れます)";
    }
    return std::string("次のクリック → ") + std::string(BooleanSlotNameJa(NextBooleanSlot(state)));
}

std::vector<std::string> BooleanStatusLinesJa(const BooleanInputState& state,
    const BooleanPreviewOutcome& outcome, bool previewShown)
{
    std::vector<std::string> lines;
    if (BooleanReady(state) && !state.activeSlot && !outcome.available) {
        lines.push_back(outcome.evaluated ? "▶ 確定できません。土台や相手を選び直してください。"
                                         : "▶ 下見の結果を待っています。");
    } else {
        lines.push_back("▶ " + BooleanHintJa(state));
    }
    lines.push_back(std::string("土台: ") + (state.target.IsNil() ? "× まだ" : "✓ 入っている"));
    lines.push_back(std::string("相手: ")
        + (state.tools.empty() ? std::string("× まだ")
                : state.tools.size() == 1 ? std::string("✓ 入っている")
                : "✓ " + std::to_string(state.tools.size()) + " 個(順に"
                    + std::string(BooleanOperationLabelJa(state.kind)) + ")"));
    if (!BooleanReady(state)) {
        lines.push_back("× 土台と相手(1 個以上。何個でも)を入れると下見が出ます");
        return lines;
    }
    if (!outcome.evaluated) {
        return lines;
    }
    if (!outcome.available) {
        lines.push_back("× " + (outcome.refusalJa.empty() ? std::string("作れません")
                                                           : outcome.refusalJa));
        return lines;
    }
    lines.push_back("✓ 生成可能: 体積 " + Cubic4(outcome.previousVolumeMm3) + " → "
        + Cubic4(outcome.volumeMm3));
    lines.push_back(previewShown ? "✓ 下見を表示中(まだ文書へ保存していません)"
                                 : "× 下見が作れませんでした");
    return lines;
}

std::string BooleanFooterLine(const BooleanInputState& state, const std::string& targetName,
    const std::string& toolName, const BooleanPreviewOutcome& outcome, bool previewShown)
{
    std::string line = std::string(BooleanOperationLabelJa(state.kind)) + ": ";
    line += "TARGET=" + (state.target.IsNil() ? std::string("(なし)") : targetName);
    line += " / TOOL=" + (state.tools.empty() ? std::string("(なし)") : toolName);
    if (!BooleanReady(state) || state.activeSlot.has_value()) {
        line += " / NEXT=" + std::string(BooleanSlotKey(NextBooleanSlot(state)));
    }
    if (outcome.evaluated && outcome.available) {
        line += " / VOLUME=" + Cubic4(outcome.volumeMm3);
    }
    line += previewShown ? " / Preview only" : " / no preview";
    return line;
}

} // namespace kachakacha::v2::app
