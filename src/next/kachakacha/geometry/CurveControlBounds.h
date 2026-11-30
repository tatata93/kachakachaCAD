#pragma once

#include "kachakacha/geometry/CurveSegment.h"

namespace kachakacha::v2::geometry::detail {

// Broad-phase rejection must enclose the entire curve, including extrema between
// display samples. Polynomial Bezier/B-spline curves stay in their control hull;
// a complete circle's sphere also conservatively encloses any circular arc.
[[nodiscard]] inline Bounds3 CurveControlBounds(const CurveSegment& curve)
{
    Bounds3 result;
    if (curve.Kind() == CurveKind::CircularArc || curve.Kind() == CurveKind::Circle) {
        const double r = curve.Radius();
        const auto u = curve.ReferenceDirection();
        const auto v = Cross(curve.Normal(), u);
        const Vector3 extent{r * std::hypot(u.x, v.x),
                            r * std::hypot(u.y, v.y),
                            r * std::hypot(u.z, v.z)};
        result.Add(curve.Center() - extent);
        result.Add(curve.Center() + extent);
    } else {
        for (const auto& point : curve.ControlPoints()) result.Add(point);
    }
    return result;
}

[[nodiscard]] inline bool BoundsMayTouch(const Bounds3& a, const Bounds3& b, double tolerance)
{
    if (a.empty || b.empty) return true;
    return a.minimum.x <= b.maximum.x + tolerance && b.minimum.x <= a.maximum.x + tolerance
        && a.minimum.y <= b.maximum.y + tolerance && b.minimum.y <= a.maximum.y + tolerance
        && a.minimum.z <= b.maximum.z + tolerance && b.minimum.z <= a.maximum.z + tolerance;
}

} // namespace kachakacha::v2::geometry::detail
