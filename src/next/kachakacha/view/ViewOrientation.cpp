#include "kachakacha/view/ViewOrientation.h"

#include "kachakacha/geometry/Units.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace kachakacha::v2::view {
namespace {

using base::Diagnostic;
using base::MakeError;
using base::Result;

constexpr double kPi = 3.14159265358979323846;

[[nodiscard]] double DegreesToRadians(double degrees) noexcept
{
    return degrees * kPi / 180.0;
}

[[nodiscard]] Diagnostic NotFinite(std::string details)
{
    return MakeError("UI-V001", "視点の値に数値でないものが入っています。", std::move(details));
}

[[nodiscard]] Vector3 AxisVector(RotationAxis axis) noexcept
{
    switch (axis) {
    case RotationAxis::X: return {1.0, 0.0, 0.0};
    case RotationAxis::Y: return {0.0, 1.0, 0.0};
    case RotationAxis::Z: return {0.0, 0.0, 1.0};
    }
    return {0.0, 0.0, 1.0};
}

[[nodiscard]] std::string SignLabel(int value, std::string_view positive,
    std::string_view negative)
{
    if (value > 0) {
        return std::string(positive);
    }
    if (value < 0) {
        return std::string(negative);
    }
    return {};
}

} // namespace

double Quaternion::Norm() const noexcept
{
    return std::sqrt(w * w + x * x + y * y + z * z);
}

bool Quaternion::IsFinite() const noexcept
{
    return geometry::IsFinite(w) && geometry::IsFinite(x) && geometry::IsFinite(y)
        && geometry::IsFinite(z);
}

Quaternion Normalized(const Quaternion& value) noexcept
{
    const double norm = value.Norm();
    if (!geometry::IsFinite(norm) || norm <= 0.0) {
        return Quaternion{};
    }
    return Quaternion{value.w / norm, value.x / norm, value.y / norm, value.z / norm};
}

Quaternion Multiply(const Quaternion& left, const Quaternion& right) noexcept
{
    return Quaternion{
        right.w * left.w - right.x * left.x - right.y * left.y - right.z * left.z,
        right.w * left.x + right.x * left.w + right.y * left.z - right.z * left.y,
        right.w * left.y - right.x * left.z + right.y * left.w + right.z * left.x,
        right.w * left.z + right.x * left.y - right.y * left.x + right.z * left.w};
}

Quaternion Conjugate(const Quaternion& value) noexcept
{
    return Quaternion{value.w, -value.x, -value.y, -value.z};
}

Quaternion FromAxisAngle(const Vector3& axis, double angleRad) noexcept
{
    const double length = axis.Length();
    if (!geometry::IsFinite(length) || length <= 0.0 || !geometry::IsFinite(angleRad)) {
        return Quaternion{};
    }
    const double half = angleRad * 0.5;
    const double s = std::sin(half) / length;
    return Quaternion{std::cos(half), axis.x * s, axis.y * s, axis.z * s};
}

Vector3 Rotate(const Quaternion& rotation, const Vector3& value) noexcept
{
    const Quaternion unit = Normalized(rotation);
    const Vector3 u{unit.x, unit.y, unit.z};
    const double s = unit.w;
    const double dot = u.x * value.x + u.y * value.y + u.z * value.z;
    const Vector3 cross{u.y * value.z - u.z * value.y, u.z * value.x - u.x * value.z,
        u.x * value.y - u.y * value.x};
    return u * (2.0 * dot) + value * (s * s - u.LengthSquared()) + cross * (2.0 * s);
}

double AngleBetween(const Quaternion& from, const Quaternion& to) noexcept
{
    const Quaternion a = Normalized(from);
    const Quaternion b = Normalized(to);
    double dot = a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z;
    dot = std::clamp(std::abs(dot), 0.0, 1.0);
    return 2.0 * std::acos(dot);
}

Vector3 ForwardOf(const Quaternion& orientation) noexcept
{
    return Rotate(orientation, Vector3{0.0, 0.0, -1.0});
}

Vector3 UpOf(const Quaternion& orientation) noexcept
{
    return Rotate(orientation, Vector3{0.0, 1.0, 0.0});
}

Vector3 RightOf(const Quaternion& orientation) noexcept
{
    return Rotate(orientation, Vector3{1.0, 0.0, 0.0});
}

int ViewCubeZone::NonZeroCount() const noexcept
{
    return (x != 0 ? 1 : 0) + (y != 0 ? 1 : 0) + (z != 0 ? 1 : 0);
}

const std::vector<ViewCubeZone>& AllViewCubeZones()
{
    static const std::vector<ViewCubeZone> zones = [] {
        std::vector<ViewCubeZone> built;
        for (int x = -1; x <= 1; ++x) {
            for (int y = -1; y <= 1; ++y) {
                for (int z = -1; z <= 1; ++z) {
                    if (x == 0 && y == 0 && z == 0) {
                        continue;
                    }
                    built.push_back(ViewCubeZone{x, y, z});
                }
            }
        }
        return built;
    }();
    return zones;
}

std::string ViewCubeZoneLabelJa(const ViewCubeZone& zone)
{
    // 模型は +Y を奥、+Z を上として置く。前は -Y。
    // 面は1文字にする。キューブは一辺44pxしかないので、2文字だと重なって読めない。
    // V1(ADR 0023)も1文字で、前面は「正」ではなく「前」だった。
    std::string label;
    label += SignLabel(zone.z, "上", "下");
    label += SignLabel(zone.y, "後", "前");
    label += SignLabel(zone.x, "右", "左");
    if (label.empty()) {
        return "前";
    }
    return label;
}

Result<ViewCubeZone> ViewCubeZoneAt(const Vector3& cubeLocalPoint, double edgeBandRatio)
{
    if (!cubeLocalPoint.IsFinite()) {
        return Result<ViewCubeZone>::Failure(NotFinite("キューブ上の位置です。"));
    }
    if (!geometry::IsFinite(edgeBandRatio) || edgeBandRatio <= 0.0 || edgeBandRatio >= 0.5) {
        return Result<ViewCubeZone>::Failure(MakeError("UI-V002",
            "ビューキューブの辺の帯幅が範囲外です。", "0 より大きく 0.5 より小さい値です。"));
    }
    const std::array<double, 3> values{cubeLocalPoint.x, cubeLocalPoint.y, cubeLocalPoint.z};
    double maxAbs = 0.0;
    for (double value : values) {
        maxAbs = std::max(maxAbs, std::abs(value));
    }
    if (maxAbs < 1.0 - 1e-9) {
        return Result<ViewCubeZone>::Failure(MakeError("UI-V003",
            "ビューキューブの表面ではない場所を指しています。",
            "立方体の面に載っていません。"));
    }
    const double threshold = 1.0 - edgeBandRatio;
    ViewCubeZone zone{0, 0, 0};
    std::array<int*, 3> zoneSlots{&zone.x, &zone.y, &zone.z};
    for (std::size_t index = 0; index < values.size(); ++index) {
        if (std::abs(values[index]) >= threshold) {
            *zoneSlots[index] = values[index] >= 0.0 ? 1 : -1;
        }
    }
    if (zone.NonZeroCount() == 0) {
        return Result<ViewCubeZone>::Failure(MakeError("UI-V003",
            "ビューキューブの表面ではない場所を指しています。",
            "どの面にも届いていません。"));
    }
    return Result<ViewCubeZone>::Success(zone);
}

namespace {

//! 見る向きと上の見当から姿勢を作る。ここだけが回転行列を四元数へ直す。
//! 2か所に書くと、片方だけ直したときに正対と正対がずれる。
[[nodiscard]] Result<Quaternion> FromForwardAndUpHint(const Vector3& forward,
    const Vector3& upHint)
{
    const double along = forward.x * upHint.x + forward.y * upHint.y + forward.z * upHint.z;
    Vector3 up = upHint - forward * along;
    const double upLength = up.Length();
    if (upLength <= 0.0) {
        return Result<Quaternion>::Failure(MakeError("UI-V004",
            "その向きへは正対できません。", "上向きを決められません。"));
    }
    up = up * (1.0 / upLength);
    // 右手系にする。right = forward x up。逆にすると鏡になり、四元数へ直せない。
    const Vector3 right{forward.y * up.z - forward.z * up.y,
        forward.z * up.x - forward.x * up.z, forward.x * up.y - forward.y * up.x};

    // 列が right / up / -forward の回転行列を四元数へ。
    const double m00 = right.x;
    const double m10 = right.y;
    const double m20 = right.z;
    const double m01 = up.x;
    const double m11 = up.y;
    const double m21 = up.z;
    const double m02 = -forward.x;
    const double m12 = -forward.y;
    const double m22 = -forward.z;
    const double trace = m00 + m11 + m22;
    Quaternion result;
    if (trace > 0.0) {
        const double s = std::sqrt(trace + 1.0) * 2.0;
        result = Quaternion{0.25 * s, (m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s};
    } else if (m00 > m11 && m00 > m22) {
        const double s = std::sqrt(1.0 + m00 - m11 - m22) * 2.0;
        result = Quaternion{(m21 - m12) / s, 0.25 * s, (m01 + m10) / s, (m02 + m20) / s};
    } else if (m11 > m22) {
        const double s = std::sqrt(1.0 + m11 - m00 - m22) * 2.0;
        result = Quaternion{(m02 - m20) / s, (m01 + m10) / s, 0.25 * s, (m12 + m21) / s};
    } else {
        const double s = std::sqrt(1.0 + m22 - m00 - m11) * 2.0;
        result = Quaternion{(m10 - m01) / s, (m02 + m20) / s, (m12 + m21) / s, 0.25 * s};
    }
    return Result<Quaternion>::Success(Normalized(result));
}

} // namespace

Result<Quaternion> OrientationForZone(const ViewCubeZone& zone)
{
    if (zone.NonZeroCount() == 0) {
        return Result<Quaternion>::Failure(MakeError("UI-V004",
            "その向きへは正対できません。", "面も辺も角も指していません。"));
    }
    // 目からモデルへ向かう向き。区画の外向きの逆。
    const Vector3 outward{static_cast<double>(zone.x), static_cast<double>(zone.y),
        static_cast<double>(zone.z)};
    const double outwardLength = outward.Length();
    const Vector3 forward = outward * (-1.0 / outwardLength);

    // 上向きは世界Zを使う。真上・真下だけは世界Zが使えないので、-Y を上にする。
    Vector3 upHint{0.0, 0.0, 1.0};
    if (zone.x == 0 && zone.y == 0) {
        // V1 と同じで、上から見たときは奥(+Y)が画面の上になる。
        upHint = Vector3{0.0, static_cast<double>(zone.z), 0.0};
    }
    return FromForwardAndUpHint(forward, upHint);
}

Result<Quaternion> OrientationFacing(const Vector3& normal, const Vector3& preferredUp)
{
    if (!geometry::IsFinite(normal.x) || !geometry::IsFinite(normal.y)
        || !geometry::IsFinite(normal.z)) {
        return Result<Quaternion>::Failure(NotFinite("面の法線です。"));
    }
    const double length = normal.Length();
    if (length <= 0.0) {
        // 0 を勝手に上向きへ丸めない。丸めると、押すたびに違う向きになったように見える。
        return Result<Quaternion>::Failure(MakeError("UI-V004",
            "その向きへは正対できません。", "面の法線の長さが0です。"));
    }
    // 目からモデルへ向かう向きは、法線の逆。面を表から見る。
    const Vector3 forward = normal * (-1.0 / length);
    Vector3 upHint = preferredUp;
    const double upLength = upHint.Length();
    if (upLength <= 0.0) {
        upHint = Vector3{0.0, 0.0, 1.0};
    } else {
        upHint = upHint * (1.0 / upLength);
    }
    // 上の見当が法線と平行だと上向きが決まらない。決まった順で逃がす。
    const double along = forward.x * upHint.x + forward.y * upHint.y + forward.z * upHint.z;
    if (std::abs(along) > 1.0 - 1e-9) {
        const Vector3 fallbacks[]{{0.0, 1.0, 0.0}, {1.0, 0.0, 0.0}, {0.0, 0.0, 1.0}};
        for (const Vector3& candidate : fallbacks) {
            const double dot = forward.x * candidate.x + forward.y * candidate.y
                + forward.z * candidate.z;
            if (std::abs(dot) <= 1.0 - 1e-9) {
                upHint = candidate;
                break;
            }
        }
    }
    return FromForwardAndUpHint(forward, upHint);
}

Result<ViewCubeDrag> BeginViewCubeDrag(const Quaternion& orientation)
{
    if (!orientation.IsFinite() || orientation.Norm() <= 0.0) {
        return Result<ViewCubeDrag>::Failure(NotFinite("いまの姿勢です。"));
    }
    ViewCubeDrag drag;
    drag.active = true;
    drag.orientationAtPress = Normalized(orientation);
    return Result<ViewCubeDrag>::Success(drag);
}

Result<Quaternion> UpdateViewCubeDrag(ViewCubeDrag& drag, double totalDxPx, double totalDyPx,
    double degreesPerPixel)
{
    if (!drag.active) {
        return Result<Quaternion>::Failure(MakeError("UI-V005",
            "ビューキューブを押していません。", "押してから動かしてください。"));
    }
    if (!geometry::IsFinite(totalDxPx) || !geometry::IsFinite(totalDyPx)) {
        return Result<Quaternion>::Failure(NotFinite("ドラッグの移動量です。"));
    }
    if (!geometry::IsFinite(degreesPerPixel) || degreesPerPixel <= 0.0) {
        return Result<Quaternion>::Failure(MakeError("UI-V006",
            "回す速さが正の数ではありません。", "1px あたりの角度です。"));
    }
    drag.totalDxPx = totalDxPx;
    drag.totalDyPx = totalDyPx;
    // 横は画面の上向き、縦は画面の右向きのまわり。押した瞬間の姿勢から積む。
    const Quaternion base = drag.orientationAtPress;
    const Quaternion yaw = FromAxisAngle(UpOf(base), DegreesToRadians(-totalDxPx * degreesPerPixel));
    const Quaternion pitch =
        FromAxisAngle(RightOf(base), DegreesToRadians(-totalDyPx * degreesPerPixel));
    return Result<Quaternion>::Success(Normalized(Multiply(base, Multiply(pitch, yaw))));
}

Result<Quaternion> EndViewCubeDrag(ViewCubeDrag& drag, const Quaternion& orientationAtRelease)
{
    if (!drag.active) {
        return Result<Quaternion>::Failure(MakeError("UI-V005",
            "ビューキューブを押していません。", "押していないので離せません。"));
    }
    if (!orientationAtRelease.IsFinite() || orientationAtRelease.Norm() <= 0.0) {
        return Result<Quaternion>::Failure(NotFinite("離した瞬間の姿勢です。"));
    }
    drag.active = false;
    drag.totalDxPx = 0.0;
    drag.totalDyPx = 0.0;
    // 吸着も慣性もしない。離した姿勢を、そのまま返す。
    return Result<Quaternion>::Success(Normalized(orientationAtRelease));
}

Quaternion SettleAfterRelease(const Quaternion& orientation, double elapsedSeconds) noexcept
{
    (void)elapsedSeconds;
    return Normalized(orientation);
}

double AxisArrowDegreesPerPixel(AxisArrowModifier modifier) noexcept
{
    switch (modifier) {
    case AxisArrowModifier::None:   return kAxisArrowDegreesPerPixel;
    case AxisArrowModifier::Fine:   return kAxisArrowDegreesPerPixelFine;
    case AxisArrowModifier::Coarse: return kAxisArrowDegreesPerPixelCoarse;
    }
    return kAxisArrowDegreesPerPixel;
}

Result<Vector3> ResolveRotationAxis(const AxisArrowRequest& request)
{
    if (!request.orientation.IsFinite() || request.orientation.Norm() <= 0.0) {
        return Result<Vector3>::Failure(NotFinite("いまの姿勢です。"));
    }
    const Vector3 local = AxisVector(request.axis);
    if (request.mode == RotationAxisMode::World) {
        return Result<Vector3>::Success(local);
    }
    if (!request.hasSelectionFrame) {
        return Result<Vector3>::Failure(MakeError("UI-V007",
            "相対軸で回すには、部品を1つ選んでください。",
            "選んだ部品のローカル軸を使うためです。"));
    }
    if (!request.selectionFrame.IsFinite() || request.selectionFrame.Norm() <= 0.0) {
        return Result<Vector3>::Failure(NotFinite("選んだ部品の姿勢です。"));
    }
    return Result<Vector3>::Success(Rotate(request.selectionFrame, local));
}

Result<Quaternion> RotateByAxisAngle(const AxisArrowRequest& request, double degrees)
{
    if (!geometry::IsFinite(degrees)) {
        return Result<Quaternion>::Failure(NotFinite("回す角度です。"));
    }
    const Result<Vector3> axis = ResolveRotationAxis(request);
    if (!axis.HasValue()) {
        return Result<Quaternion>::Failure(axis.Diagnostics());
    }
    const Quaternion delta = FromAxisAngle(axis.Value(), DegreesToRadians(degrees));
    return Result<Quaternion>::Success(
        Normalized(Multiply(Normalized(request.orientation), delta)));
}

Result<Quaternion> RotateByAxisArrowDrag(const AxisArrowRequest& request, double dragPx)
{
    if (!geometry::IsFinite(dragPx)) {
        return Result<Quaternion>::Failure(NotFinite("ドラッグの移動量です。"));
    }
    return RotateByAxisAngle(request, dragPx * AxisArrowDegreesPerPixel(request.modifier));
}

Result<Quaternion> RotateByAxisArrowClick(const AxisArrowRequest& request, bool reverse)
{
    const double degrees = reverse ? -kAxisArrowClickDegrees : kAxisArrowClickDegrees;
    return RotateByAxisAngle(request, degrees);
}

std::string_view RotationAxisName(RotationAxis axis) noexcept
{
    switch (axis) {
    case RotationAxis::X: return "X";
    case RotationAxis::Y: return "Y";
    case RotationAxis::Z: return "Z";
    }
    return "?";
}

std::string_view RotationAxisModeNameJa(RotationAxisMode mode) noexcept
{
    switch (mode) {
    case RotationAxisMode::World:    return "絶対";
    case RotationAxisMode::Relative: return "相対";
    }
    return "不明";
}

std::string AxisArrowTooltipJa(const AxisArrowButton& button)
{
    return std::string(RotationAxisModeNameJa(button.mode)) + " "
        + std::string(RotationAxisName(button.axis)) + "軸まわりに"
        + (button.positive ? "進める" : "戻す")
        + "(押すと15度、引きずると連続。Shiftで細かく、Ctrlで粗く)";
}

namespace {

//! 矢印1つの一辺。帯の幅から、間を引いて6等分する。
[[nodiscard]] double AxisArrowSizePx(double cubeSizePx) noexcept
{
    const double gap = cubeSizePx * kAxisArrowGapRatio;
    const double width = AxisArrowBlockWidthPx(cubeSizePx);
    return (width - gap * static_cast<double>(kAxisArrowColumns - 1))
        / static_cast<double>(kAxisArrowColumns);
}

} // namespace

double AxisArrowBlockWidthPx(double cubeSizePx) noexcept
{
    return cubeSizePx * kAxisArrowBlockWidthRatio;
}

double AxisArrowBlockHeightPx(double cubeSizePx) noexcept
{
    const double gap = cubeSizePx * kAxisArrowGapRatio;
    // 2段ぶん。段と段のあいだにも同じ間を空ける。
    return AxisArrowSizePx(cubeSizePx) * 2.0 + gap * 3.0;
}

std::vector<AxisArrowButton> BuildAxisArrowButtons(double cubeLeftPx, double cubeBottomPx,
    double cubeSizePx)
{
    std::vector<AxisArrowButton> buttons;
    if (!(cubeSizePx > 0.0)) {
        return buttons;
    }
    const double size = AxisArrowSizePx(cubeSizePx);
    const double gap = cubeSizePx * kAxisArrowGapRatio;
    // 帯はキューブの右端にそろえて、左へ伸ばす。
    const double blockLeft = cubeLeftPx + cubeSizePx - AxisArrowBlockWidthPx(cubeSizePx);
    const RotationAxis axes[] = {RotationAxis::X, RotationAxis::Y, RotationAxis::Z};
    const RotationAxisMode modes[] = {RotationAxisMode::World, RotationAxisMode::Relative};
    // 1段に「軸3つ x 向き2つ」を並べる。幅はキューブに収める。
    const double stride = size + gap;
    buttons.reserve(12);
    for (std::size_t row = 0; row < std::size(modes); ++row) {
        const double top = cubeBottomPx + gap + static_cast<double>(row) * (size + gap);
        std::size_t column = 0;
        for (const RotationAxis axis : axes) {
            for (const bool positive : {false, true}) {
                AxisArrowButton button;
                button.axis = axis;
                button.mode = modes[row];
                button.positive = positive;
                button.xPx = blockLeft + stride * static_cast<double>(column);
                button.yPx = top;
                button.widthPx = size;
                button.heightPx = size;
                buttons.push_back(button);
                ++column;
            }
        }
    }
    return buttons;
}

std::optional<std::size_t> AxisArrowAtScreen(const std::vector<AxisArrowButton>& buttons,
    double xPx, double yPx)
{
    for (std::size_t index = 0; index < buttons.size(); ++index) {
        const AxisArrowButton& button = buttons[index];
        if (xPx >= button.xPx && xPx <= button.xPx + button.widthPx && yPx >= button.yPx
            && yPx <= button.yPx + button.heightPx) {
            return index;
        }
    }
    return std::nullopt;
}

// ---- 視点の操作板(V1 の cbc8fbe / ADR 0023 と同じ作り)----
namespace {

// The projected positive half-axes may coincide. In that case extend the
// same line through the cube to its opposite side. Only a face-on axis has
// no projected line. Place its circular control opposite the other two.
struct ProjectedAxis {
    RotationAxis axis;
    double x, y, depth;
};

std::array<ProjectedAxis, 3> NavigatorAxes(const Quaternion& orientation)
{
    const auto right = RightOf(orientation), up = UpOf(orientation), forward = ForwardOf(orientation);
    std::array<ProjectedAxis, 3> axes{{
        {RotationAxis::X, -right.x, up.x, -forward.x},
        {RotationAxis::Y, right.y, -up.y, -forward.y},
        {RotationAxis::Z, right.z, -up.z, -forward.z}}};
    for (auto& a : axes) {
        const double radius = std::hypot(a.x, a.y);
        if (radius > 1.e-7) { a.x /= radius; a.y /= radius; }
        else a.x = a.y = 0;
    }
    for (int i = 0; i < 3; ++i) {
        auto& a = axes[i];
        if (a.x || a.y) continue;
        const auto& b = axes[(i + 1) % 3];
        const auto& c = axes[(i + 2) % 3];
        const double length = std::hypot(b.x + c.x, b.y + c.y);
        a.x = -(b.x + c.x) / length;
        a.y = -(b.y + c.y) / length;
    }
    for (int i = 0; i < 3; ++i) {
        auto& a = axes[i];
        auto& b = axes[(i + 1) % 3];
        if (a.x*b.x + a.y*b.y < .57) continue;
        const auto& c = axes[(i + 2) % 3];
        auto& flip = (a.x-b.x)*c.x + (a.y-b.y)*c.y > 0 ? a : b;
        flip.x = -flip.x;
        flip.y = -flip.y;
    }
    return axes;
}

//! その点での進む向き。となりの点との差から取る。長さは1に均す。
[[nodiscard]] geometry::ScreenPoint TangentAt(
    const std::vector<geometry::ScreenPoint>& points, std::size_t index) noexcept
{
    if (points.size() < 2) {
        return geometry::ScreenPoint{1.0, 0.0};
    }
    const std::size_t next = std::min(index + 1, points.size() - 1);
    const std::size_t previous = index > 0 ? index - 1 : 0;
    const double dx = points[next].x - points[previous].x;
    const double dy = points[next].y - points[previous].y;
    const double length = std::sqrt(dx * dx + dy * dy);
    if (!(length > 0.0)) {
        return geometry::ScreenPoint{1.0, 0.0};
    }
    return geometry::ScreenPoint{dx / length, dy / length};
}

//! 点と線分の距離。輪の線を掴めるようにするために使う。
[[nodiscard]] double DistanceToSegmentPx(double px, double py, double ax, double ay,
    double bx, double by) noexcept
{
    const double dx = bx - ax;
    const double dy = by - ay;
    const double lengthSquared = dx * dx + dy * dy;
    double t = 0.0;
    if (lengthSquared > 1.0e-12) {
        t = ((px - ax) * dx + (py - ay) * dy) / lengthSquared;
        t = std::max(0.0, std::min(1.0, t));
    }
    const double cx = ax + t * dx;
    const double cy = ay + t * dy;
    return std::sqrt((px - cx) * (px - cx) + (py - cy) * (py - cy));
}

//! 四角を1つ足す。左上と大きさで置く。
void AddGadget(std::vector<ViewGadget>& gadgets, ViewGadgetKind kind,
    ViewGadgetDirection direction, RotationAxis axis, double xPx, double yPx,
    double widthPx, double heightPx)
{
    ViewGadget gadget;
    gadget.kind = kind;
    gadget.direction = direction;
    gadget.axis = axis;
    gadget.xPx = xPx;
    gadget.yPx = yPx;
    gadget.widthPx = widthPx;
    gadget.heightPx = heightPx;
    gadgets.push_back(gadget);
}

} // namespace

std::string_view ViewGadgetDirectionNameJa(ViewGadgetDirection direction) noexcept
{
    switch (direction) {
    case ViewGadgetDirection::Positive: return "進める";
    case ViewGadgetDirection::Negative: return "戻す";
    case ViewGadgetDirection::Up:       return "上へ";
    case ViewGadgetDirection::Down:     return "下へ";
    case ViewGadgetDirection::Left:     return "左へ";
    case ViewGadgetDirection::Right:    return "右へ";
    }
    return "不明";
}

std::string ViewGadgetTooltipJa(const ViewGadget& gadget)
{
    switch (gadget.kind) {
    case ViewGadgetKind::Home:
        return "等角ビューへ戻す";
    case ViewGadgetKind::Roll:
        return std::string("画面のまま回す(")
            + (gadget.direction == ViewGadgetDirection::Positive ? "左回り" : "右回り")
            + ")";
    case ViewGadgetKind::Orbit:
        return std::string("視点を")
            + std::string(ViewGadgetDirectionNameJa(gadget.direction))
            + "回す(画面基準。位置は変わりません)";
    case ViewGadgetKind::AxisRing:
        return std::string("モデルの ") + std::string(RotationAxisName(gadget.axis))
            + "軸まわりに" + std::string(ViewGadgetDirectionNameJa(gadget.direction))
            + "(輪の線のどこを押しても効きます。押すと15度、引きずると連続)";
    case ViewGadgetKind::AlignHorizontal:
        return "水平線: 3Dビューで始点と終点を指し、結んだ方向が水平になるように画面を回す";
    case ViewGadgetKind::AlignSelection:
        return gadget.direction == ViewGadgetDirection::Negative
            ? "逆対：選んだものを今と反対側から見る"
            : "選択に正対：選んだものを今見ている側から見る";
    }
    return {};
}

ViewGadgetLayout BuildViewGadgets(double centerXPx, double centerYPx, double scalePx,
    const Quaternion& orientation)
{
    ViewGadgetLayout layout;
    if (!(scalePx > 0.0) || !orientation.IsFinite() || orientation.Norm() <= 0.0) {
        return layout;
    }
    // Project a semicircle perpendicular to the axis. Its transverse
    // radius is unchanged, its radial radius is scaled by the view cosine.
    // Its heads stay one full diameter apart even for an edge-on view.
    // Keep the innermost point outside the 88 px cube even at 45 degrees.
    const double reach = scalePx + 52.;
    static const auto samples = [] {
        std::array<geometry::ScreenPoint, kViewRingSampleCount> arc{};
        for (int index = 0; index < kViewRingSampleCount; ++index) {
            const double angle = kPi * (double(index) / (kViewRingSampleCount - 1) - .5);
            arc[index] = {std::cos(angle), std::sin(angle)};
        }
        return arc;
    }();
    constexpr double radius = 19.;
    for (const auto& a : NavigatorAxes(Normalized(orientation))) {
        ViewAxisRing ring;
        ring.axis = a.axis;
        ring.points.reserve(kViewRingSampleCount);
        const double sign = a.depth < -1.e-8 ? -1. : 1.;
        for (const auto& sample : samples) {
            const double radial = reach - radius * std::abs(a.depth) * sample.x;
            const double tangent = radius * sign * sample.y;
            ring.points.push_back({centerXPx + radial * a.x + tangent * a.y,
                centerYPx + radial * a.y - tangent * a.x});
        }
        const std::size_t first = 0;
        const std::size_t last = ring.points.size() - 1;
        ring.negativeHead = ring.points[first];
        ring.negativeTangent = TangentAt(ring.points, first);
        ring.negativeTangent.x *= -1.0;
        ring.negativeTangent.y *= -1.0;
        ring.positiveHead = ring.points[last];
        ring.positiveTangent = TangentAt(ring.points, last);
        layout.rings.push_back(std::move(ring));
    }
    for (const ViewAxisRing& ring : layout.rings) {
        const double half = kViewRingHeadSizePx * 0.5;
        AddGadget(layout.gadgets, ViewGadgetKind::AxisRing, ViewGadgetDirection::Positive,
            ring.axis, ring.positiveHead.x - half, ring.positiveHead.y - half,
            kViewRingHeadSizePx, kViewRingHeadSizePx);
        AddGadget(layout.gadgets, ViewGadgetKind::AxisRing, ViewGadgetDirection::Negative,
            ring.axis, ring.negativeHead.x - half, ring.negativeHead.y - half,
            kViewRingHeadSizePx, kViewRingHeadSizePx);
    }

    // 画面基準の矢印(位置固定)。下=左右回し、右=上下回し、上=ロール。
    //
    // どのボタンも短い辺を kViewButtonMinimumPx 以上にする。
    // これより小さいと、狙って外れる。狙って外れる的は、無いのと同じである。
    // 置き場所はキューブ(半径 scalePx)の外側。重ねると、どちらを押したのか決まらない。
    AddGadget(layout.gadgets, ViewGadgetKind::Orbit, ViewGadgetDirection::Left,
        RotationAxis::Y, centerXPx - 65.0, centerYPx + 97.0, 52.0, 30.0);
    AddGadget(layout.gadgets, ViewGadgetKind::Orbit, ViewGadgetDirection::Right,
        RotationAxis::Y, centerXPx + 13.0, centerYPx + 97.0, 52.0, 30.0);
    AddGadget(layout.gadgets, ViewGadgetKind::Orbit, ViewGadgetDirection::Up,
        RotationAxis::X, centerXPx + 97.0, centerYPx - 63.0, 30.0, 52.0);
    AddGadget(layout.gadgets, ViewGadgetKind::Orbit, ViewGadgetDirection::Down,
        RotationAxis::X, centerXPx + 97.0, centerYPx + 11.0, 30.0, 52.0);
    AddGadget(layout.gadgets, ViewGadgetKind::Roll, ViewGadgetDirection::Positive,
        RotationAxis::Z, centerXPx - 45.0, centerYPx - 124.0, 30.0, 28.0);
    AddGadget(layout.gadgets, ViewGadgetKind::Roll, ViewGadgetDirection::Negative,
        RotationAxis::Z, centerXPx + 15.0, centerYPx - 124.0, 30.0, 28.0);
    AddGadget(layout.gadgets, ViewGadgetKind::Home, ViewGadgetDirection::Positive,
        RotationAxis::X, centerXPx - 128.0, centerYPx - 124.0, 36.0, 32.0);
    AddGadget(layout.gadgets, ViewGadgetKind::AlignSelection, ViewGadgetDirection::Positive,
        RotationAxis::X, centerXPx - 88.0, centerYPx + 139.0, 92.0, 32.0);
    AddGadget(layout.gadgets, ViewGadgetKind::AlignSelection, ViewGadgetDirection::Negative,
        RotationAxis::X, centerXPx + 8.0, centerYPx + 139.0, 42.0, 32.0);
    AddGadget(layout.gadgets, ViewGadgetKind::AlignHorizontal, ViewGadgetDirection::Positive,
        RotationAxis::X, centerXPx + 54.0, centerYPx + 139.0, 60.0, 32.0);

    // キューブも同じ入れ物へ入れる。別に持つと、寄せたときにずれる。
    layout.cubeSizePx = scalePx * 2.0;
    layout.cubeXPx = centerXPx - scalePx;
    layout.cubeYPx = centerYPx - scalePx;

    double minX = layout.gadgets.front().xPx;
    double minY = layout.gadgets.front().yPx;
    double maxX = minX;
    double maxY = minY;
    for (const ViewGadget& gadget : layout.gadgets) {
        minX = std::min(minX, gadget.xPx);
        minY = std::min(minY, gadget.yPx);
        maxX = std::max(maxX, gadget.xPx + gadget.widthPx);
        maxY = std::max(maxY, gadget.yPx + gadget.heightPx);
    }
    for (const ViewAxisRing& ring : layout.rings) {
        for (const geometry::ScreenPoint& point : ring.points) {
            minX = std::min(minX, point.x);
            minY = std::min(minY, point.y);
            maxX = std::max(maxX, point.x);
            maxY = std::max(maxY, point.y);
        }
    }
    minX = std::min(minX, layout.cubeXPx);
    minY = std::min(minY, layout.cubeYPx);
    maxX = std::max(maxX, layout.cubeXPx + layout.cubeSizePx);
    maxY = std::max(maxY, layout.cubeYPx + layout.cubeSizePx);
    layout.xPx = minX;
    layout.yPx = minY;
    layout.widthPx = maxX - minX;
    layout.heightPx = maxY - minY;
    return layout;
}

bool FitViewGadgetsIntoScreen(ViewGadgetLayout& layout, double widthPx, double heightPx)
{
    if (layout.gadgets.empty() || !(widthPx > 0.0) || !(heightPx > 0.0)) {
        return false;
    }
    if (layout.widthPx > widthPx || layout.heightPx > heightPx) {
        return false; // 動かしても入らない。
    }
    double dx = 0.0;
    double dy = 0.0;
    if (layout.xPx < 0.0) {
        dx = -layout.xPx;
    } else if (layout.xPx + layout.widthPx > widthPx) {
        dx = widthPx - (layout.xPx + layout.widthPx);
    }
    if (layout.yPx < 0.0) {
        dy = -layout.yPx;
    } else if (layout.yPx + layout.heightPx > heightPx) {
        dy = heightPx - (layout.yPx + layout.heightPx);
    }
    if (dx == 0.0 && dy == 0.0) {
        return true;
    }
    for (ViewGadget& gadget : layout.gadgets) {
        gadget.xPx += dx;
        gadget.yPx += dy;
    }
    for (ViewAxisRing& ring : layout.rings) {
        for (geometry::ScreenPoint& point : ring.points) {
            point.x += dx;
            point.y += dy;
        }
        ring.positiveHead.x += dx;
        ring.positiveHead.y += dy;
        ring.negativeHead.x += dx;
        ring.negativeHead.y += dy;
    }
    layout.cubeXPx += dx;
    layout.cubeYPx += dy;
    layout.xPx += dx;
    layout.yPx += dy;
    return true;
}

bool ViewCubeAtScreen(const ViewGadgetLayout& layout, double xPx, double yPx) noexcept
{
    if (!(layout.cubeSizePx > 0.0)) {
        return false;
    }
    return xPx >= layout.cubeXPx && xPx <= layout.cubeXPx + layout.cubeSizePx
        && yPx >= layout.cubeYPx && yPx <= layout.cubeYPx + layout.cubeSizePx;
}

std::optional<std::size_t> ViewButtonAtScreen(const ViewGadgetLayout& layout, double xPx,
    double yPx)
{
    for (std::size_t index = 0; index < layout.gadgets.size(); ++index) {
        const ViewGadget& gadget = layout.gadgets[index];
        if (gadget.kind == ViewGadgetKind::AxisRing) {
            continue;
        }
        if (xPx >= gadget.xPx && xPx <= gadget.xPx + gadget.widthPx && yPx >= gadget.yPx
            && yPx <= gadget.yPx + gadget.heightPx) {
            return index;
        }
    }
    return std::nullopt;
}

std::optional<std::size_t> ViewRingAtScreen(const ViewGadgetLayout& layout, double xPx,
    double yPx)
{
    // まず矢じりの四角。狙って押したときは、そのまま効く。
    for (std::size_t index = 0; index < layout.gadgets.size(); ++index) {
        const ViewGadget& gadget = layout.gadgets[index];
        if (gadget.kind != ViewGadgetKind::AxisRing) {
            continue;
        }
        if (xPx >= gadget.xPx && xPx <= gadget.xPx + gadget.widthPx && yPx >= gadget.yPx
            && yPx <= gadget.yPx + gadget.heightPx) {
            return index;
        }
    }
    // 次に輪の線そのもの。ここが掴みやすさの肝である。
    // 矢じりだけを的にすると、視点によっては潰れて狙えなくなる。
    for (const ViewAxisRing& ring : layout.rings) {
        double nearest = 1.0e18;
        for (std::size_t index = 0; index + 1 < ring.points.size(); ++index) {
            const geometry::ScreenPoint& a = ring.points[index];
            const geometry::ScreenPoint& b = ring.points[index + 1];
            nearest = std::min(nearest, DistanceToSegmentPx(xPx, yPx, a.x, a.y, b.x, b.y));
        }
        if (nearest > kViewRingGrabPx) {
            continue;
        }
        // 近いほうの矢じりの向きへ回す。
        const double toPositive = std::sqrt(
            (xPx - ring.positiveHead.x) * (xPx - ring.positiveHead.x)
            + (yPx - ring.positiveHead.y) * (yPx - ring.positiveHead.y));
        const double toNegative = std::sqrt(
            (xPx - ring.negativeHead.x) * (xPx - ring.negativeHead.x)
            + (yPx - ring.negativeHead.y) * (yPx - ring.negativeHead.y));
        const ViewGadgetDirection wanted = toPositive <= toNegative
            ? ViewGadgetDirection::Positive
            : ViewGadgetDirection::Negative;
        for (std::size_t index = 0; index < layout.gadgets.size(); ++index) {
            const ViewGadget& gadget = layout.gadgets[index];
            if (gadget.kind == ViewGadgetKind::AxisRing && gadget.axis == ring.axis
                && gadget.direction == wanted) {
                return index;
            }
        }
    }
    return std::nullopt;
}

std::optional<std::size_t> ViewGadgetAtScreen(const ViewGadgetLayout& layout, double xPx,
    double yPx)
{
    const auto button = ViewButtonAtScreen(layout, xPx, yPx);
    if (button.has_value()) {
        return button;
    }
    if (ViewCubeAtScreen(layout, xPx, yPx)) {
        // キューブの上では輪を返さない。押したときはキューブが勝つので、
        // ここで輪を返すと、光る場所と実際に動く物が食い違う。
        return std::nullopt;
    }
    return ViewRingAtScreen(layout, xPx, yPx);
}

Result<Quaternion> RotateByScreenAxis(const Quaternion& orientation,
    ViewGadgetDirection direction, double degrees)
{
    if (!orientation.IsFinite() || orientation.Norm() <= 0.0) {
        return Result<Quaternion>::Failure(NotFinite("いまの姿勢です。"));
    }
    if (!geometry::IsFinite(degrees)) {
        return Result<Quaternion>::Failure(NotFinite("回す角度です。"));
    }
    // 画面の軸で回す。カメラの姿勢から取るので、世界のどこを向いていても同じ操作感になる。
    const Quaternion unit = Normalized(orientation);
    Vector3 axis{};
    double sign = 1.0;
    switch (direction) {
    case ViewGadgetDirection::Up:       axis = RightOf(unit);   sign = 1.0;  break;
    case ViewGadgetDirection::Down:     axis = RightOf(unit);   sign = -1.0; break;
    case ViewGadgetDirection::Left:     axis = UpOf(unit);      sign = 1.0;  break;
    case ViewGadgetDirection::Right:    axis = UpOf(unit);      sign = -1.0; break;
    case ViewGadgetDirection::Positive: axis = ForwardOf(unit); sign = 1.0;  break;
    case ViewGadgetDirection::Negative: axis = ForwardOf(unit); sign = -1.0; break;
    }
    const Quaternion delta = FromAxisAngle(axis, DegreesToRadians(degrees * sign));
    return Result<Quaternion>::Success(Normalized(Multiply(unit, delta)));
}

} // namespace kachakacha::v2::view
