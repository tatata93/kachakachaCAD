#pragma once

#include "kachakacha/document/Document.h"
#include "kachakacha/domain/Feature.h"
#include "kachakacha/modeling/SnapEngine.h"

#include <unordered_set>
#include <variant>
#include <vector>

namespace v2ui {

//! 面の欄で明示した線だけを読む。表示用の場面は非表示の線を持たない。
//! 選択やスナップに隠した線が混ざらないよう、面の判定内だけで使う。
[[nodiscard]] inline kachakacha::v2::modeling::SnapScene SurfaceInputCurves(
    const kachakacha::v2::document::Document& document,
    const kachakacha::v2::modeling::SnapScene& visible,
    const std::vector<kachakacha::v2::base::EntityId>& ids)
{
    using namespace kachakacha::v2;
    modeling::SnapScene selected;
    if (ids.empty()) return selected;
    const std::unordered_set<base::EntityId> wanted(ids.begin(), ids.end());
    std::unordered_set<base::EntityId> present;
    for (const auto& curve : visible.curves) {
        if (wanted.count(curve.entityId) == 0) continue;
        selected.curves.push_back(curve);
        present.insert(curve.entityId);
    }
    for (const auto id : ids) {
        if (!present.insert(id).second) continue;
        const auto* entity = document.FindEntity(id);
        if (!entity || entity->kind != domain::EntityKind::Wire
            || entity->visibility == domain::Visibility::Reference) continue;
        const auto* feature = document.FindFeature(entity->createdBy);
        if (!feature || !feature->enabled) continue;
        const auto* wire = std::get_if<domain::CreateWireDefinition>(&feature->definition);
        if (!wire || wire->segments.size() != wire->segmentIds.size()) continue;
        for (std::size_t i = 0; i < wire->segments.size(); ++i) {
            selected.curves.push_back({id, wire->segmentIds[i], wire->segments[i],
                wire->construction, entity->datum});
        }
    }
    return selected;
}

} // namespace v2ui
