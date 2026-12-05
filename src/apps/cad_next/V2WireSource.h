#pragma once

#include "kachakacha/document/Document.h"
#include "kachakacha/modeling/SnapEngine.h"
#include <algorithm>
#include <utility>
#include <vector>
#include <variant>

namespace v2ui {
class ReplaceTransformedWire final : public kachakacha::v2::document::DocumentCommand {
public:
    ReplaceTransformedWire(kachakacha::v2::base::EntityId entity,
        kachakacha::v2::domain::CreateWireDefinition wire, std::string label)
        : entity_(entity), wire_(std::move(wire)), label_(std::move(label)) {}

    std::string Label() const override { return label_; }

    std::vector<kachakacha::v2::base::Diagnostic> Apply(
        kachakacha::v2::document::DocumentSnapshot& snapshot) const override
    {
        using namespace kachakacha::v2;
        const auto entity = std::find_if(snapshot.entities.begin(), snapshot.entities.end(),
            [&](const auto& row) { return row.id == entity_; });
        if (entity == snapshot.entities.end() || entity->kind != domain::EntityKind::Wire)
            return {base::MakeError("DOC-C001", "変換するワイヤーが見つかりません。")};
        const auto feature = std::find_if(snapshot.features.begin(), snapshot.features.end(),
            [&](const auto& row) { return row.id == entity->createdBy; });
        if (feature == snapshot.features.end() || !feature->enabled || feature->outputs.size() != 1
            || feature->outputs.front().entityId != entity_)
            return {base::MakeError("DOC-C001", "共有出力の他の形を保つため、選んだワイヤーを置き換えられません。")};
        feature->type = domain::FeatureType::CreateWire;
        feature->definition = wire_;
        feature->inputEntityIds.clear();
        ++feature->revision;
        entity->editPolicy = domain::EditPolicy::Source;
        entity->generatedFrom.reset();
        ++entity->revision;
        return {};
    }

private:
    kachakacha::v2::base::EntityId entity_;
    kachakacha::v2::domain::CreateWireDefinition wire_;
    std::string label_;
};

// Display visibility must not remove an input from a saved feature's definition.
// Preserve source segment IDs, and never insert hidden inputs into the pick scene.
inline std::vector<kachakacha::v2::modeling::SnapCurve> SourceWireCurves(
    const kachakacha::v2::document::Document& document,
    const kachakacha::v2::modeling::SnapScene& scene,
    const kachakacha::v2::base::EntityId& id) {
    using namespace kachakacha::v2;
    std::vector<modeling::SnapCurve> curves;
    for(const auto& curve:scene.curves)if(curve.entityId==id)curves.push_back(curve);
    if(!curves.empty())return curves;
    const auto* entity=document.FindEntity(id);
    const auto* feature=entity&&entity->kind==domain::EntityKind::Wire?document.FindFeature(entity->createdBy):nullptr;
    if(!feature||!feature->enabled)return curves;
    const auto* wire=std::get_if<domain::CreateWireDefinition>(&feature->definition);
    if(!wire)return curves;
    for(std::size_t i=0;i<wire->segments.size();++i)
        curves.push_back({id,i<wire->segmentIds.size()?wire->segmentIds[i]:base::SegmentId{},
            wire->segments[i],wire->construction,entity->datum});
    return curves;
}
}
