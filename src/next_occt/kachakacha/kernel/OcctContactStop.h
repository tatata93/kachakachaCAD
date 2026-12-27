#pragma once

#include "kachakacha/kernel/OcctThicken.h"
#include "kachakacha/kernel/OcctExtrude.h"

namespace kachakacha::v2::kernel {

inline constexpr char kContactStopFailure[] = "KER-E006";
inline constexpr char kContactStopSeparatedStart[] = "KER-E007";

struct ContactStopTarget {
    modeling::KernelShapeHandle shape;
    std::optional<std::size_t> face;
    base::EntityId owner;
};

//! Clip each sweep line at its first contact with the trimmed target geometry.
//! The result owns new handles. Input handles remain owned by the caller.
[[nodiscard]] base::Result<ExtrudeBuildResult> StopExtrusionAtContacts(
    const ExtrudeBuildResult& nominal, const geometry::Vector3& direction, double travelMm,
    const std::vector<ContactStopTarget>& targets, const geometry::GeometryTolerance& tolerance);

[[nodiscard]] base::Result<ThickenedSolid> ThickenUntilContact(
    modeling::KernelShapeHandle source, double thicknessMm, fabrication::ThicknessPlacement placement,
    const std::vector<ContactStopTarget>& targets, const geometry::GeometryTolerance& tolerance,
    bool correctOpposite, domain::ThickenSideMethod sideMethod = domain::ThickenSideMethod::Legacy);

struct ContactThicknessBuild {
    std::vector<ThickenedSolid> parts;
};

//! Linear translation of the trimmed source. A terminal face requires
//! full coverage. Contact targets instead bound the requested travel locally.
struct DirectedThickness {
    geometry::Vector3 direction;
    double distanceMm = 0;
    fabrication::ThicknessPlacement placement = fabrication::ThicknessPlacement::Outside;
    bool toFace = false;
    modeling::KernelShapeHandle target;
    std::optional<modeling::WorkPlaneFrame> plane;
    double offsetMm = 0;
};
[[nodiscard]] base::Result<ContactThicknessBuild> ThickenAlongDirection(
    modeling::KernelShapeHandle source, const DirectedThickness& request,
    const std::vector<ContactStopTarget>& contacts, const geometry::GeometryTolerance& tolerance);

//! Each surviving closed part owns a separate native handle.
[[nodiscard]] base::Result<ContactThicknessBuild> ThickenPartsUntilContact(
    modeling::KernelShapeHandle source, double thicknessMm, fabrication::ThicknessPlacement placement,
    const std::vector<ContactStopTarget>& targets, const geometry::GeometryTolerance& tolerance,
    bool correctOpposite, domain::ThickenSideMethod sideMethod = domain::ThickenSideMethod::Legacy);

} // namespace kachakacha::v2::kernel
