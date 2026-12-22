#include "kachakacha/modeling/SpurGear.h"
#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

namespace kachakacha::v2::modeling {
namespace {
using geometry::Vector3;
using geometry::CurveSegment;
constexpr double pi = 3.14159265358979323846;
constexpr double alpha = pi / 9;
Vector3 Turn(Vector3 p, double angle)
{
    const double c = std::cos(angle), s = std::sin(angle);
    return {p.x*c - p.y*s, p.x*s + p.y*c, 0};
}
struct Sample { Vector3 point, tangent; };
struct Tooth {
    double r, rho, x0, y0, rb, offset;
    Sample Root(double u) const
    {
        // Rounded rack cutter rolling without slip. u is the tangent
        // of the cutter-tip angle. Envelope condition Y = (x-r)*u.
        const double h = std::sqrt(1 + u*u);
        const double x = x0 - rho/h, y = (x-r)*u;
        const double rate = (x0-r)/r, angle = rate*u-y0/r;
        const double dx = rho*u/(h*h*h);
        return {Turn({x, y, 0}, -angle), Turn({dx + rate*y, x-r + u*dx - rate*x, 0}, -angle)};
    }
    Sample Flank(double t) const
    {
        // Involute, t = tan(pressure angle at the evaluation point).
        return {Turn({rb, rb*t, 0}, offset-t), Turn({rb*t, 0, 0}, offset-t)};
    }
};
struct Fit {
    std::vector<std::vector<Vector3>> controls;
    double limit, maximum = 0, squares = 0;
    int count = 0;
    template<class Fn>
    bool Append(Fn fn, double a, double b, int depth = 0)
    {
        const auto start = fn(a), end = fn(b);
        std::vector<Vector3> p{start.point, start.point + start.tangent*((b-a)/3),
            end.point - end.tangent*((b-a)/3), end.point};
        const auto made = CurveSegment::MakeCubicBezier(p);
        if (!made.HasValue()) return false;
        double peak = 0, sum = 0;
        for (int n = 1; n < 32; ++n) {
            const double t = n / 32.;
            const double e = geometry::Distance(made.Value().Evaluate(t), fn(a+(b-a)*t).point);
            peak = std::max(peak, e);
            sum += e*e;
        }
        if (peak > limit * .8) {
            const double mid = (a+b)/2;
            return depth < 12 && Append(fn, a, mid, depth+1) && Append(fn, mid, b, depth+1);
        }
        maximum = std::max(maximum, peak);
        squares += sum;
        count += 31;
        controls.push_back(std::move(p));
        return true;
    }
};

bool RepeatTooth(SpurGearProfile& result, const WorkPlaneFrame& plane, int teeth,
    const Fit& fit, double halfRoot, double halfTip)
{
    auto add = [&](auto curve) {
        if (curve.HasValue()) result.outline.push_back(curve.Value());
        return curve.HasValue();
    };
    const double pitch = 2*pi/teeth;
    for (int n = 0; n < teeth; ++n) {
        const double angle = pitch*n;
        auto side = [&](std::vector<Vector3> points, bool reflect) {
            if (!reflect) std::reverse(points.begin(), points.end());
            for (auto& p : points) {
                if (reflect) p.y = -p.y;
                const auto rotated = Turn(p, angle);
                p = plane.PointAt(rotated.x, rotated.y);
            }
            return add(CurveSegment::MakeCubicBezier(std::move(points)));
        };
        for (const auto& span : fit.controls) if (!side(span, true)) return false;
        if (!add(CurveSegment::MakeCircularArc(plane.origin, plane.normal, plane.uAxis,
                result.outside/2, angle-halfTip, 2*halfTip))) return false;
        for (auto it = fit.controls.rbegin(); it != fit.controls.rend(); ++it)
            if (!side(*it, false)) return false;
        if (!add(CurveSegment::MakeCircularArc(plane.origin, plane.normal, plane.uAxis,
                result.root/2, angle+halfRoot, pitch-2*halfRoot))) return false;
    }
    return true;
}
}

SpurGearProfile MakeSpurGear(const SpurGearInput& in, const WorkPlaneFrame& plane)
{
    SpurGearProfile out;
    auto refuse = [](const char* why) { SpurGearProfile failed; failed.error = why; return failed; };
    const double m = in.moduleMm;
    if (std::find(std::begin(kSpurGearModules), std::end(kSpurGearModules), m) == std::end(kSpurGearModules))
        return refuse("対応モジュールは JIS B 1701-2 の I 系列で 0.1〜5 mm です。");
    if (in.teeth < 18 || in.teeth > 100)
        return refuse("無転位での切下げを避けるため18歯以上、現在の対応上限は100歯です。");
    if (!std::isfinite(in.widthMm) || !(in.widthMm > 0)) return refuse("正の歯幅を指定してください。");
    const double r = in.teeth*m/2, rb = r*std::cos(alpha), ra = r+m;
    out.pitch = 2*r;
    out.base = 2*rb;
    out.outside = 2*ra;
    out.root = 2*r-2.5*m;
    out.toothThickness = pi*m/2;
    if (!std::isfinite(in.boreMm) || in.boreMm < 0 || in.boreMm >= out.root - .00001)
        return refuse("穴径が歯底径以上、または歯底の肉厚が不足しています。");
    const double rho = .38*m, x0 = out.root/2+rho;
    const double y0 = pi*m/4 - (x0-r)*std::tan(alpha) + rho/std::cos(alpha);
    const Tooth tooth{r, rho, x0, y0, rb, pi/(2*in.teeth)+std::tan(alpha)-alpha};
    const double last = 1/std::tan(alpha);
    const auto join = tooth.Root(last);
    const double begin = (x0-rho*std::sin(alpha)-r*std::cos(alpha)*std::cos(alpha)) /
        (r*std::sin(alpha)*std::cos(alpha));
    const double end = std::sqrt(ra*ra/(rb*rb)-1.);
    const auto tip = tooth.Flank(end).point;
    if (begin <= 0 || begin >= end || tip.y <= 0 || y0/r >= pi/in.teeth ||
        geometry::Distance(join.point, tooth.Flank(begin).point) > 1.e-9)
        return refuse("歯元とインボリュートが連続しません。切下げまたは歯先の干渉を確認してください。");
    Fit fit{{}, std::min(.0001, m*.0002)};
    if (!fit.Append([&](double u) { return tooth.Root(u); }, 0, last) ||
        !fit.Append([&](double t) { return tooth.Flank(t); }, begin, end) ||
        !RepeatTooth(out, plane, in.teeth, fit, y0/r, std::atan2(tip.y, tip.x)))
        return refuse("歯形を指定精度内で構成できません。");
    out.maxErrorMm = fit.maximum;
    out.rmsErrorMm = std::sqrt(fit.squares/fit.count);
    if (in.boreMm > 0) {
        const auto bore = CurveSegment::MakeCircle(plane.origin, plane.normal, plane.uAxis, in.boreMm/2);
        if (!bore.HasValue()) return refuse("軸穴を作れません。");
        out.bore.push_back(bore.Value());
    }
    return out;
}
}
