// 移動・複製・鏡映・回転が、置いた点から何を意味するか(v1-input-parity.md §3)。
//
// この4つは道具箱に並んでいたのに、点を集めるだけで何も起きなかった。
// 「置いた点 → 変換の中身」を決めるのはここなので、ここを試験で押さえる。
#include "kachakacha/base/TestHarness.h"
#include "kachakacha/modeling/TransformInput.h"

#include <cmath>
#include <limits>
#include <string>

using kachakacha::v2::geometry::GeometryTolerance;
using kachakacha::v2::geometry::Vector3;
using kachakacha::v2::modeling::DrawingTool;
using kachakacha::v2::modeling::PlanTransform;
using kachakacha::v2::modeling::ToolIsTransform;
using kachakacha::v2::modeling::TransformKind;
using kachakacha::v2::modeling::TransformPointCount;
using kachakacha::v2::test::Require;
using kachakacha::v2::test::RequireEqual;

namespace {

constexpr double kPi = 3.14159265358979323846;

[[nodiscard]] Vector3 UpNormal()
{
    return Vector3{0.0, 0.0, 1.0};
}

[[nodiscard]] GeometryTolerance Tolerance()
{
    return GeometryTolerance::Default();
}

[[nodiscard]] std::string FirstCode(
    const kachakacha::v2::base::Result<kachakacha::v2::modeling::TransformPlan>& result)
{
    return result.Diagnostics().empty() ? std::string() : result.Diagnostics().front().code;
}

} // namespace

KACHA_V2_TEST(transform_input, 変換の道具はこの5つだけ)
{
    Require(ToolIsTransform(DrawingTool::Move), "移動は変換");
    Require(ToolIsTransform(DrawingTool::Copy), "コピーは変換");
    Require(ToolIsTransform(DrawingTool::Mirror), "ミラーは変換");
    Require(ToolIsTransform(DrawingTool::Rotate), "回転は変換");
    Require(ToolIsTransform(DrawingTool::Scale), "スケールは変換(D-22)");
    Require(!ToolIsTransform(DrawingTool::Line), "直線は変換ではない");
    Require(!ToolIsTransform(DrawingTool::Trim), "トリムは変換ではない");
    Require(TransformPointCount(DrawingTool::Move) == 2, "移動は2点");
    Require(TransformPointCount(DrawingTool::Rotate) == 3, "回転は3点");
    Require(TransformPointCount(DrawingTool::Line) == 0, "変換でなければ0点");
}

KACHA_V2_TEST(transform_input, 移動は2点の差になる)
{
    const auto plan = PlanTransform(DrawingTool::Move,
        {Vector3{10.0, 5.0, 0.0}, Vector3{30.0, 5.0, 0.0}}, UpNormal(), Tolerance());
    Require(plan.HasValue(), "決まる");
    Require(plan.Value().kind == TransformKind::Move, "移動である");
    Require(std::abs(plan.Value().vectorArgument.x - 20.0) < 1e-9, "20mm 動く");
    Require(std::abs(plan.Value().vectorArgument.y) < 1e-9, "横へは動かない");
    Require(!plan.Value().keepsSource, "移動は元を残さない");
    Require(plan.Value().summaryJa.find("20") != std::string::npos, "帯に距離が出る");
}

KACHA_V2_TEST(transform_input, コピーは元を残す)
{
    const auto plan = PlanTransform(DrawingTool::Copy,
        {Vector3{0.0, 0.0, 0.0}, Vector3{0.0, 12.0, 0.0}}, UpNormal(), Tolerance());
    Require(plan.HasValue(), "決まる");
    Require(plan.Value().kind == TransformKind::Copy, "コピーである");
    Require(plan.Value().keepsSource, "コピーは元を残す");
    Require(std::abs(plan.Value().vectorArgument.y - 12.0) < 1e-9, "12mm 先へ置く");
}

KACHA_V2_TEST(transform_input, 同じ場所へは動かせない)
{
    const auto plan = PlanTransform(DrawingTool::Move,
        {Vector3{4.0, 4.0, 0.0}, Vector3{4.0, 4.0, 0.0}}, UpNormal(), Tolerance());
    Require(!plan.HasValue(), "断る");
    RequireEqual(FirstCode(plan), std::string("UI-X002"), "距離が無いと言う");
}

KACHA_V2_TEST(transform_input, 鏡の法線は引いた線と直角になる)
{
    // X軸に沿って引いた線が鏡なら、法線はY方向。作業平面の中に寝ている。
    const auto plan = PlanTransform(DrawingTool::Mirror,
        {Vector3{0.0, 0.0, 0.0}, Vector3{50.0, 0.0, 0.0}}, UpNormal(), Tolerance());
    Require(plan.HasValue(), "決まる");
    Require(plan.Value().kind == TransformKind::Mirror, "ミラーである");
    const Vector3 normal = plan.Value().vectorArgument;
    Require(std::abs(std::abs(normal.y) - 1.0) < 1e-9, "法線はY方向");
    Require(std::abs(normal.z) < 1e-9, "作業平面から立ち上がらない");
    Require(std::abs(normal.Length() - 1.0) < 1e-9, "長さ1にそろえてある");
    Require(plan.Value().keepsSource, "ミラーは元を残す");
    Require(std::abs(plan.Value().pointArgument.x) < 1e-9, "面上の点は1点目");
}

KACHA_V2_TEST(transform_input, つぶれた鏡は断る)
{
    const auto plan = PlanTransform(DrawingTool::Mirror,
        {Vector3{1.0, 1.0, 0.0}, Vector3{1.0, 1.0, 0.0}}, UpNormal(), Tolerance());
    Require(!plan.HasValue(), "断る");
    RequireEqual(FirstCode(plan), std::string("UI-X003"), "鏡が決まらないと言う");
}

KACHA_V2_TEST(transform_input, 作業平面に垂直な鏡の線は断る)
{
    // 作業平面が水平(法線はZ)のとき、Z方向へ引いた線は鏡にならない。
    const auto plan = PlanTransform(DrawingTool::Mirror,
        {Vector3{0.0, 0.0, 0.0}, Vector3{0.0, 0.0, 20.0}}, UpNormal(), Tolerance());
    Require(!plan.HasValue(), "断る");
    RequireEqual(FirstCode(plan), std::string("UI-X003"), "鏡が決まらないと言う");
}

KACHA_V2_TEST(transform_input, 回転は向き付きで測る)
{
    // 中心(0,0)、X方向から Y方向へ。作業平面の法線から見て反時計回りの90度。
    const auto plan = PlanTransform(DrawingTool::Rotate,
        {Vector3{0.0, 0.0, 0.0}, Vector3{10.0, 0.0, 0.0}, Vector3{0.0, 10.0, 0.0}},
        UpNormal(), Tolerance());
    Require(plan.HasValue(), "決まる");
    Require(plan.Value().kind == TransformKind::Rotate, "回転である");
    Require(std::abs(plan.Value().angleRad - kPi / 2.0) < 1e-9, "+90度");
    Require(std::abs(plan.Value().vectorArgument.z - 1.0) < 1e-9, "軸は作業平面の法線");
    Require(!plan.Value().keepsSource, "回転は元を残さない");
}

KACHA_V2_TEST(transform_input, 逆回りは負の角になる)
{
    // acos だけで測ると、どちら回りかが消えて、いつも同じ向きへ回ってしまう。
    const auto plan = PlanTransform(DrawingTool::Rotate,
        {Vector3{0.0, 0.0, 0.0}, Vector3{0.0, 10.0, 0.0}, Vector3{10.0, 0.0, 0.0}},
        UpNormal(), Tolerance());
    Require(plan.HasValue(), "決まる");
    Require(std::abs(plan.Value().angleRad + kPi / 2.0) < 1e-9, "-90度");
}

KACHA_V2_TEST(transform_input, 回さない指定は断る)
{
    const auto plan = PlanTransform(DrawingTool::Rotate,
        {Vector3{0.0, 0.0, 0.0}, Vector3{10.0, 0.0, 0.0}, Vector3{20.0, 0.0, 0.0}},
        UpNormal(), Tolerance());
    Require(!plan.HasValue(), "断る");
    RequireEqual(FirstCode(plan), std::string("UI-X004"), "角度が決まらないと言う");
}

KACHA_V2_TEST(transform_input, 中心と重なった点は断る)
{
    const auto plan = PlanTransform(DrawingTool::Rotate,
        {Vector3{0.0, 0.0, 0.0}, Vector3{0.0, 0.0, 0.0}, Vector3{10.0, 0.0, 0.0}},
        UpNormal(), Tolerance());
    Require(!plan.HasValue(), "断る");
    RequireEqual(FirstCode(plan), std::string("UI-X004"), "角度が決まらないと言う");
}

KACHA_V2_TEST(transform_input, 点の数が足りなければ断る)
{
    const auto plan = PlanTransform(DrawingTool::Rotate,
        {Vector3{0.0, 0.0, 0.0}, Vector3{10.0, 0.0, 0.0}}, UpNormal(), Tolerance());
    Require(!plan.HasValue(), "断る");
    RequireEqual(FirstCode(plan), std::string("UI-T001"), "点が足りないと言う");
}

KACHA_V2_TEST(transform_input, 変換でない道具は断る)
{
    const auto plan = PlanTransform(DrawingTool::Line,
        {Vector3{0.0, 0.0, 0.0}, Vector3{10.0, 0.0, 0.0}}, UpNormal(), Tolerance());
    Require(!plan.HasValue(), "断る");
    RequireEqual(FirstCode(plan), std::string("UI-T003"), "その道具ではないと言う");
}

KACHA_V2_TEST(transform_input, 作業平面の向きが無ければ断る)
{
    const auto plan = PlanTransform(DrawingTool::Mirror,
        {Vector3{0.0, 0.0, 0.0}, Vector3{10.0, 0.0, 0.0}}, Vector3{0.0, 0.0, 0.0},
        Tolerance());
    Require(!plan.HasValue(), "断る");
    RequireEqual(FirstCode(plan), std::string("UI-X001"), "平面が無いと言う");
}

KACHA_V2_TEST(transform_input, 数値でない点は断る)
{
    const auto plan = PlanTransform(DrawingTool::Move,
        {Vector3{0.0, 0.0, 0.0},
            Vector3{std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0}},
        UpNormal(), Tolerance());
    Require(!plan.HasValue(), "断る");
    RequireEqual(FirstCode(plan), std::string("UI-G004"), "数でないと言う");
}

KACHA_V2_TEST(transform_input, スケールは中心と倍率か中心と基準の2点で決まる)
{
    kachakacha::v2::modeling::ToolSettings settings;
    Require(TransformPointCount(DrawingTool::Scale, settings) == 1, "倍率で決めるなら中心の 1 点");
    settings.scaleMode = kachakacha::v2::modeling::ScaleMode::Reference;
    Require(TransformPointCount(DrawingTool::Scale, settings) == 3, "基準で決めるなら 3 点");
    // 倍率で: 中心 (10,0) を 1 点、倍率 2.5。
    const auto typed = PlanTransform(DrawingTool::Scale, {Vector3{10.0, 0.0, 0.0}}, UpNormal(),
        Tolerance(), 2.5);
    Require(typed.HasValue() && typed.Value().kind == TransformKind::Scale, "スケールになる");
    Require(std::abs(typed.Value().factor - 2.5) < 1e-12 && typed.Value().pointArgument.x == 10.0,
        "倍率と中心が入る");
    Require(!typed.Value().keepsSource, "元は残さない(大きさを変える)");
    // 基準の2点で: 中心 (0,0)、基準 (10,0)、行き先 (0,15) → ×1.5(向きは問わない)。
    const auto reference = PlanTransform(DrawingTool::Scale,
        {Vector3{0.0, 0.0, 0.0}, Vector3{10.0, 0.0, 0.0}, Vector3{0.0, 15.0, 0.0}}, UpNormal(),
        Tolerance());
    Require(reference.HasValue() && std::abs(reference.Value().factor - 1.5) < 1e-12,
        "倍率 = 中心から行き先 ÷ 中心から基準");
    // 断る: 倍率 1、0 以下、中心と重なる基準。
    RequireEqual(FirstCode(PlanTransform(DrawingTool::Scale, {Vector3{}}, UpNormal(), Tolerance(), 1.0)),
        std::string("UI-X005"), "倍率 1 は断る");
    RequireEqual(FirstCode(PlanTransform(DrawingTool::Scale, {Vector3{}}, UpNormal(), Tolerance(), 0.0)),
        std::string("UI-X005"), "倍率 0 は断る");
    RequireEqual(FirstCode(PlanTransform(DrawingTool::Scale,
                     {Vector3{}, Vector3{}, Vector3{5.0, 0.0, 0.0}}, UpNormal(), Tolerance())),
        std::string("UI-X005"), "中心と重なる基準は断る");
}

KACHA_V2_TEST(transform_input, sub_hundredth_travel_is_preserved_in_move_and_copy_summaries)
{
    for (const auto tool : {DrawingTool::Move, DrawingTool::Copy}) {
        const double sign = tool == DrawingTool::Move ? -1. : 1.;
        for (const std::string value : {"0.001", "0.0025", "0.01", "0.015", "0.025", "0.035",
                 "0.075", "0.125", "0.225", "0.505", "0.805", "1.125"}) {
            const double dy = sign * std::stod(value);
            const auto plan = PlanTransform(tool, {{22, 18, 34.6}, {22, 18 + dy, 34.6}}, UpNormal(), Tolerance());
            Require(plan.HasValue(), "two distinct endpoints");
            Require(std::abs(plan.Value().vectorArgument.y - dy) < 1.e-12, "displacement is unchanged");
            Require(plan.Value().summaryJa.ends_with(" " + value + "mm"), plan.Value().summaryJa);
        }
    }
}

KACHA_V2_TEST_MAIN("transform_input_tests")
