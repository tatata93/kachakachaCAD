#pragma once
#include "kachakacha/geometry/CurveSegment.h"
#include <bit>
#include <cstdint>
#include <vector>

// Exact source values, including every control point. IDs or endpoints alone are insufficient.
inline std::vector<std::uint64_t> V2CurveDisplayKey(const kachakacha::v2::geometry::CurveSegment& curve) {
    std::vector<std::uint64_t> key{std::uint64_t(curve.Kind())};
    key.reserve(13+3*curve.ControlPoints().size());
    const auto number=[&](double value){key.push_back(std::bit_cast<std::uint64_t>(value));};
    const auto point=[&](const auto& p){number(p.x);number(p.y);number(p.z);};
    point(curve.Center());point(curve.Normal());point(curve.ReferenceDirection());
    number(curve.Radius());number(curve.StartAngleRad());number(curve.SweepAngleRad());
    for(const auto& p:curve.ControlPoints())point(p);
    return key;
}
