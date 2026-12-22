#pragma once
#include "kachakacha/app/Selection.h"
#include <utility>

namespace kachakacha::v2::app {
enum class SelectionEditKind { Distance, LineAngle, ThreePointAngle };
struct SelectionEdit {
    SelectionEditKind kind = SelectionEditKind::Distance;
    std::vector<SelectionRef> refs;
    geometry::Vector3 planeNormal{0,0,1};
    // When nonzero, the preferred direction of separation or bending.
    geometry::Vector3 direction{};
    bool opposite = false;
    bool pivotEnd = false;
};
struct SelectionMotion {
    double current = 0;  // mm or degrees
    geometry::Vector3 first, pivot, last, destination, axis;
    std::vector<geometry::Vector3> anchors;
};
[[nodiscard]] base::Result<SelectionMotion> PlanSelectionEdit(const document::DocumentSnapshot&,
    const SelectionEdit&, std::optional<double> requested = std::nullopt);

class SetSelectionValue final : public document::DocumentCommand {
public:
    SetSelectionValue(SelectionEdit edit,double value):edit_(std::move(edit)),value_(value){}
    std::string Label() const override;
    std::vector<base::Diagnostic> Apply(document::DocumentSnapshot&) const override;
private:
    SelectionEdit edit_;
    double value_;
};
}
