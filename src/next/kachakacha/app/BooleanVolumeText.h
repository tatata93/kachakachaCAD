#pragma once

#include <charconv>
#include <cmath>
#include <string>

namespace kachakacha::v2::app::detail {

// Share one value and unit between the panel, footer and completion message.
// Keep the normal four decimal places, but never round a tiny solid to zero.
[[nodiscard]] inline std::string BooleanVolumeText(double value)
{
    if (!std::isfinite(value)) return "— mm3";
    const double magnitude = std::abs(value);
    const bool compact = (magnitude > 0 && magnitude < .01) || magnitude >= 1.e12;
    char buffer[64];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value == 0. ? 0. : value,
        compact ? std::chars_format::general : std::chars_format::fixed,
        magnitude >= 1.e12 ? 12 : 4);
    if (result.ec != std::errc{}) return "— mm3";
    return std::string(buffer, result.ptr) + " mm3";
}

} // namespace kachakacha::v2::app::detail
