#pragma once

#include "kachakacha/modeling/GuideSurfaceTable.h"

namespace v2ui {

bool SameTranslatedWire(const kachakacha::v2::modeling::GuideTableSelection& source,
    const kachakacha::v2::modeling::GuideTableSelection& target, kachakacha::v2::geometry::Vector3 delta,
    double tolerance);

bool AllWiresMatch(const std::vector<kachakacha::v2::modeling::GuideTableSelection>& source,
    const std::vector<kachakacha::v2::modeling::GuideTableSelection>& target,
    kachakacha::v2::geometry::Vector3 delta, double tolerance);

} // namespace v2ui
