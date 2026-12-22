#pragma once
#include "kachakacha/geometry/CurveSegment.h"
#include "kachakacha/modeling/WorkPlane.h"
#include <string>
#include <vector>

namespace kachakacha::v2::modeling {
struct SpurGearInput {
    double moduleMm = .5;
    int teeth = 20;
    double boreMm = 2;
    double widthMm = 2;
};
struct SpurGearProfile {
    std::vector<geometry::CurveSegment> outline, bore;
    double pitch = 0, base = 0, outside = 0, root = 0, toothThickness = 0;
    double maxErrorMm = 0, rmsErrorMm = 0;
    std::string error;
};
// Preferred modules supported here, JIS B 1701-2 tables 1 and 2.
inline constexpr double kSpurGearModules[]{.1, .2, .3, .4, .5, .6, .8, 1., 1.25, 1.5, 2., 2.5, 3., 4., 5.};
SpurGearProfile MakeSpurGear(const SpurGearInput& input, const WorkPlaneFrame& frame);
}
