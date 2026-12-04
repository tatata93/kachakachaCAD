#include "kachakacha/app/Selection.h"

#include "kachakacha/app/PlaneFocus.h"
#include "kachakacha/geometry/CurveIntersection.h"
#include "kachakacha/geometry/CurveSampling.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>
#include <unordered_map>

namespace kachakacha::v2::app {
namespace {

using geometry::ScreenPoint;
using geometry::Vector3;

//! 矩形選択と認める最小の移動量(logical px)。
//! GrabToMove の 4px とは別の門である。片方を直したつもりで両方が動くと、
//! 「掴んだ」と「囲んだ」の境目が勝手に入れ替わる。
constexpr double kBoxSelectMinimumDragPx = 5.0;

[[nodiscard]] bool SameTarget(const SelectionRef& first, const SelectionRef& second)
{
    if (first.entityId != second.entityId || first.kind != second.kind
        || first.segmentId != second.segmentId || first.profileSeed != second.profileSeed) {
        return false;
    }
    if (first.subshapeKey.has_value() != second.subshapeKey.has_value()) {
        return false;
    }
    // Native picks without a semantic key identify a face only in the current
    // displayed shape. Keep those transient faces distinct without persisting
    // their indices or overriding an available semantic identity.
    if (!first.subshapeKey && first.kind == SelectionElementKind::Face
        && first.pickedFaceIndex != second.pickedFaceIndex) {
        return false;
    }
    if (first.kind == SelectionElementKind::Vertex && first.segmentId) {
        if (first.curveParameter.has_value() != second.curveParameter.has_value()) return false;
        if (first.curveParameter && std::abs(*first.curveParameter - *second.curveParameter) > 1e-9)
            return false;
    }
    return !first.subshapeKey.has_value()
        || first.subshapeKey->ToString() == second.subshapeKey->ToString();
}

//! その選択参照が、この線分を覆っているか。
//!
//! 物体を選んだ参照は全線分を覆い、線分を選んだ参照はその線分だけを覆う。
//! 点・面・制御点・作業平面の参照は線を覆わない。
[[nodiscard]] bool RefCoversCurve(const SelectionRef& ref, base::EntityId entityId,
    base::SegmentId segmentId)
{
    if (ref.entityId != entityId) {
        return false;
    }
    if (ref.kind != SelectionElementKind::Object && ref.kind != SelectionElementKind::Edge) {
        return false;
    }
    return !(ref.kind == SelectionElementKind::Edge && ref.segmentId.has_value()
        && *ref.segmentId != segmentId);
}

[[nodiscard]] std::vector<SelectionRef> EffectiveRefs(const SelectionSet& selection)
{
    std::vector<SelectionRef> refs = selection.ordered;
    std::unordered_set<base::EntityId> represented;
    represented.reserve(refs.size()+selection.entityIds.size());
    for(const auto& ref:refs)represented.insert(ref.entityId);
    for (const base::EntityId id : selection.entityIds) {
        if (represented.insert(id).second) {
            SelectionRef ref;
            ref.entityId = id;
            refs.push_back(ref);
        }
    }
    return refs;
}

[[nodiscard]] SelectionSet SelectionFromRefs(std::vector<SelectionRef> refs)
{
    SelectionSet selection;
    selection.ordered = std::move(refs);
    std::unordered_set<base::EntityId> represented;
    represented.reserve(selection.ordered.size());
    for (const auto& ref : selection.ordered) {
        if (represented.insert(ref.entityId).second) {
            selection.entityIds.push_back(ref.entityId);
        }
    }
    return selection;
}

[[nodiscard]] SelectionRef RefFromCandidate(const PickCandidate& candidate)
{
    SelectionRef ref;
    ref.entityId = candidate.entityId;
    ref.kind = candidate.kind;
    if (!candidate.segmentId.IsNil()) {
        ref.segmentId = candidate.segmentId;
    }
    ref.subshapeKey = candidate.subshapeKey;
    ref.pickedFaceIndex = candidate.pickedFaceIndex;
    ref.curveParameter = candidate.curveParameter;
    ref.hitPoint = candidate.hitPoint;
    ref.screenDistancePx = candidate.distancePx;
    ref.profileSeed = candidate.profileSeed;
    return ref;
}

[[nodiscard]] bool HasEntity(const document::DocumentSnapshot& snapshot, base::EntityId id)
{
    return std::any_of(snapshot.entities.begin(), snapshot.entities.end(),
        [id](const auto& entity) { return entity.id == id; });
}

[[nodiscard]] std::vector<PickCandidate> CollectCurvePicks(
    const modeling::SnapScene& scene, const geometry::ScreenMapping& mapping,
    const ScreenPoint& pointer, const geometry::GeometryTolerance& tolerance,
    const PickFocus& focus)
{
    std::vector<PickCandidate> candidates;
    for (const auto& curve : scene.curves) {
        if (!PickableOffPlaneCurve(focus.drawing, focus.dimOffPlane,
                CurveLiesOnPlane(curve.segment, focus.plane))) {
            continue;
        }
        const auto approach = geometry::ApproachToCurveOnScreen(curve.segment, mapping, pointer,
            tolerance.edgePickPx);
        if (!approach.has_value()) {
            continue;
        }
        PickCandidate candidate;
        candidate.entityId = curve.entityId;
        candidate.segmentId = curve.segmentId;
        candidate.kind = SelectionElementKind::Edge;
        candidate.curveParameter = approach->parameter;
        candidate.hitPoint = approach->point;
        candidate.distancePx = approach->distancePx;
        candidates.push_back(candidate);
    }
    std::stable_sort(candidates.begin(), candidates.end(), [](const auto& first,
                                                        const auto& second) {
        return first.distancePx < second.distancePx;
    });
    return candidates;
}

[[nodiscard]] std::vector<PickCandidate> CollectPointPicks(
    const modeling::SnapScene& scene, const geometry::ScreenMapping& mapping,
    const ScreenPoint& pointer, const geometry::GeometryTolerance& tolerance)
{
    std::vector<PickCandidate> candidates;
    for (const auto& point : scene.points) {
        const auto screen = mapping.Project(point.position);
        if (!screen.has_value()) {
            continue;
        }
        const double distance = std::hypot(screen->x - pointer.x, screen->y - pointer.y);
        if (distance > tolerance.displayPickPx) {
            continue;
        }
        PickCandidate candidate;
        candidate.entityId = point.entityId;
        candidate.kind = SelectionElementKind::Vertex;
        candidate.hitPoint = point.position;
        candidate.distancePx = distance;
        candidates.push_back(candidate);
    }
    std::stable_sort(candidates.begin(), candidates.end(), [](const auto& first,
                                                        const auto& second) {
        return first.distancePx < second.distancePx;
    });
    return candidates;
}

//! 矩形選択の途中集計。物体1つ分。
struct BoxEntityState {
    base::EntityId entityId;
    BoxReach reach;
};

//! その物体の集計欄。無ければ場面の順で足す。
//! 返した参照は、次に足すまでのあいだだけ使う。
[[nodiscard]] BoxEntityState& BoxStateFor(std::vector<BoxEntityState>& states,
    base::EntityId entityId)
{
    for (auto& state : states) {
        if (state.entityId == entityId) {
            return state;
        }
    }
    states.push_back(BoxEntityState{entityId, BoxReach{}});
    return states.back();
}

} // namespace

bool ScreenBox::Contains(const geometry::ScreenPoint& point) const noexcept
{
    return point.x >= minX && point.x <= maxX && point.y >= minY && point.y <= maxY;
}

double BoxSelectionMinimumDragPx() noexcept
{
    return kBoxSelectMinimumDragPx;
}

bool BoxSelectionIsMeaningful(const geometry::ScreenPoint& start,
    const geometry::ScreenPoint& end) noexcept
{
    return std::hypot(end.x - start.x, end.y - start.y) >= kBoxSelectMinimumDragPx;
}

BoxSelection MakeBoxSelection(const geometry::ScreenPoint& start,
    const geometry::ScreenPoint& end) noexcept
{
    BoxSelection made;
    made.box.minX = std::min(start.x, end.x);
    made.box.maxX = std::max(start.x, end.x);
    made.box.minY = std::min(start.y, end.y);
    made.box.maxY = std::max(start.y, end.y);
    // 取り方は横向きだけで決める(§4.2)。上下どちらへ引いても意味は変わらない。
    made.kind = end.x >= start.x ? BoxSelectionKind::Contained : BoxSelectionKind::Crossing;
    return made;
}

bool BoxTouchesSegment(const ScreenBox& box, const geometry::ScreenPoint& start,
    const geometry::ScreenPoint& end) noexcept
{
    if (box.Contains(start) || box.Contains(end)) {
        return true;
    }
    // Liang–Barsky。矩形の中に残る区間があれば触れている。
    const double dx = end.x - start.x;
    const double dy = end.y - start.y;
    double enter = 0.0;
    double leave = 1.0;
    // denominator が厳密に0のときだけ「枠と平行」である。近似の0を許容差で丸めると、
    // わずかに傾いた線が平行扱いになって、触れているのに落ちる。
    // 傾きが小さいだけなら t が大きくなり、下の判定がそのまま外へ弾く。
    const auto clip = [&enter, &leave](double denominator, double numerator) {
        if (denominator == 0.0) {
            return numerator >= 0.0;
        }
        const double t = numerator / denominator;
        if (denominator < 0.0) {
            if (t > leave) {
                return false;
            }
            if (t > enter) {
                enter = t;
            }
            return true;
        }
        if (t < enter) {
            return false;
        }
        if (t < leave) {
            leave = t;
        }
        return true;
    };
    return clip(-dx, start.x - box.minX) && clip(dx, box.maxX - start.x)
        && clip(-dy, start.y - box.minY) && clip(dy, box.maxY - start.y);
}

bool BoxReach::Taken(BoxSelectionKind kind) const noexcept
{
    if (!projectable) {
        // 画面に1点も出ていないものは、囲んでも触れてもいない。
        return false;
    }
    return kind == BoxSelectionKind::Crossing ? touched : fullyInside;
}

void AccumulateBoxReach(BoxReach& reach, const ScreenBox& box,
    const geometry::ScreenMapping& mapping, const std::vector<geometry::Vector3>& polyline)
{
    std::optional<geometry::ScreenPoint> previous;
    for (const geometry::Vector3& world : polyline) {
        const auto screen = mapping.Project(world);
        if (!screen.has_value()) {
            // 画面へ写せない点がある。「完全に入った」とは言えない。
            reach.fullyInside = false;
            previous.reset();
            continue;
        }
        reach.projectable = true;
        const bool inside = box.Contains(*screen);
        if (!inside) {
            reach.fullyInside = false;
        }
        // 折れ線が枠を横切るだけでも触れている。細い矩形を線が跨ぐとき、
        // 点だけを見ていると取りこぼす。
        const bool crosses = previous.has_value()
            && BoxTouchesSegment(box, *previous, *screen);
        if (inside || crosses) {
            reach.touched = true;
            if (!reach.hitPoint.has_value()) {
                reach.hitPoint = world;
            }
        }
        previous = *screen;
    }
}

void AccumulateBoxCurve(BoxReach& reach, const ScreenBox& box,
    const geometry::ScreenMapping& mapping, const geometry::CurveSegment& segment,
    const geometry::GeometryTolerance& tolerance)
{
    const auto samples = geometry::SampleCurve(segment, tolerance.interactiveJoinMm);
    std::vector<geometry::Vector3> positions;
    positions.reserve(samples.size());
    for (const auto& sample : samples) {
        positions.push_back(sample.position);
    }
    AccumulateBoxReach(reach, box, mapping, positions);
}

void AccumulateBoxPoint(BoxReach& reach, const ScreenBox& box,
    const geometry::ScreenMapping& mapping, const geometry::Vector3& point)
{
    AccumulateBoxReach(reach, box, mapping, std::vector<geometry::Vector3>{point});
}

std::vector<PickCandidate> CollectBoxPickCandidates(const modeling::SnapScene& scene,
    const geometry::ScreenMapping& mapping, const BoxSelection& request,
    const geometry::GeometryTolerance& tolerance, const PickFocus& focus)
{
    std::vector<BoxEntityState> states;
    for (const auto& curve : scene.curves) {
        // 薄くして掴めなくしている線は、矩形でも掴まない。
        // 判断はクリックと同じ一箇所(app/PlaneFocus)から出す。
        if (!PickableOffPlaneCurve(focus.drawing, focus.dimOffPlane,
                CurveLiesOnPlane(curve.segment, focus.plane))) {
            continue;
        }
        AccumulateBoxCurve(BoxStateFor(states, curve.entityId).reach, request.box, mapping,
            curve.segment, tolerance);
    }
    for (const auto& point : scene.points) {
        AccumulateBoxPoint(BoxStateFor(states, point.entityId).reach, request.box, mapping,
            point.position);
    }
    std::vector<PickCandidate> candidates;
    for (const auto& state : states) {
        if (!state.reach.Taken(request.kind)) {
            continue;
        }
        PickCandidate candidate;
        candidate.entityId = state.entityId;
        // 矩形で選ぶのは対象そのもの。線分IDは付けない。
        candidate.kind = SelectionElementKind::Object;
        if (state.reach.hitPoint.has_value()) {
            candidate.hitPoint = *state.reach.hitPoint;
        }
        candidates.push_back(candidate);
    }
    return candidates;
}

std::vector<PickCandidate> CollectPickCandidates(const modeling::SnapScene& scene,
    const geometry::ScreenMapping& mapping, const geometry::ScreenPoint& pointer,
    const geometry::GeometryTolerance& tolerance, const PickFocus& focus)
{
    std::vector<PickCandidate> candidates = CollectPointPicks(scene, mapping, pointer,
        tolerance);
    auto curves = CollectCurvePicks(scene, mapping, pointer, tolerance, focus);
    candidates.insert(candidates.end(), curves.begin(), curves.end());
    return candidates;
}

std::optional<PickCandidate> PickCurve(const modeling::SnapScene& scene,
    const geometry::ScreenMapping& mapping, const geometry::ScreenPoint& pointer,
    const geometry::GeometryTolerance& tolerance, const PickFocus& focus)
{
    const auto candidates = CollectCurvePicks(scene, mapping, pointer, tolerance, focus);
    return candidates.empty() ? std::nullopt
                              : std::optional<PickCandidate>{candidates.front()};
}

std::optional<PickCandidate> PickPoint(const modeling::SnapScene& scene,
    const geometry::ScreenMapping& mapping, const geometry::ScreenPoint& pointer,
    const geometry::GeometryTolerance& tolerance)
{
    const auto candidates = CollectPointPicks(scene, mapping, pointer, tolerance);
    return candidates.empty() ? std::nullopt
                              : std::optional<PickCandidate>{candidates.front()};
}

std::optional<PickCandidate> PickEntity(const modeling::SnapScene& scene,
    const geometry::ScreenMapping& mapping, const geometry::ScreenPoint& pointer,
    const geometry::GeometryTolerance& tolerance, const PickFocus& focus)
{
    const auto candidates = CollectPickCandidates(scene, mapping, pointer, tolerance, focus);
    return candidates.empty() ? std::nullopt
                              : std::optional<PickCandidate>{candidates.front()};
}

SelectionSet ApplySelection(const SelectionSet& current,
    const std::optional<PickCandidate>& picked, SelectionMode mode)
{
    if (!picked.has_value()) {
        // 何も無いところを押した。素で押したときだけ空にする。
        return mode == SelectionMode::Replace ? SelectionSet{}
                                              : SelectionFromRefs(EffectiveRefs(current));
    }
    const SelectionRef target = RefFromCandidate(*picked);
    std::vector<SelectionRef> refs = EffectiveRefs(current);
    auto found = std::find_if(refs.begin(), refs.end(), [&](const auto& ref) {
        return SameTarget(ref, target);
    });
    // 外す(Subtract / Toggle)ときは、同じ物が別の形(欄の印 = 番号だけの参照、別の線分)で
    // 選ばれていても外す。欄の印には種類も線分も無いので、SameTarget では見つからず、
    // 「もう一度押しても外れない」になっていた(PC 自己試験 HP-SF-06 / HP-AP-01 / HP-BO-01 2026-09-19)。
    // 物全体の参照(番号だけ)だけが相手。辺や面の部分選択は SameTarget のまま(同じ線の別の辺を
    // Ctrl で足す道を壊さない)。
    if (found == refs.end() && (mode == SelectionMode::Subtract || mode == SelectionMode::Toggle)) {
        found = std::find_if(refs.begin(), refs.end(), [&](const auto& ref) {
            return ref.entityId == target.entityId && ref.kind == SelectionElementKind::Object
                  && !ref.segmentId.has_value() && !ref.subshapeKey.has_value()
                  && !ref.profileSeed.has_value();
        });
    }
    switch (mode) {
    case SelectionMode::Replace:
        return SelectionFromRefs({target});
    case SelectionMode::Add:
        if (found == refs.end()) {
            refs.push_back(target);
        }
        return SelectionFromRefs(std::move(refs));
    case SelectionMode::Toggle:
        if (found != refs.end()) {
            refs.erase(found);
        } else {
            refs.push_back(target);
        }
        return SelectionFromRefs(std::move(refs));
    case SelectionMode::Subtract:
        if (found != refs.end()) {
            refs.erase(found);
        }
        return SelectionFromRefs(std::move(refs));
    }
    return SelectionFromRefs(std::move(refs));
}

SelectionSet ApplyBoxSelection(const SelectionSet& current,
    const std::vector<PickCandidate>& candidates, SelectionMode mode)
{
    // 同じ物体を線と塗った形の両方から拾うことがある。先に1つへまとめる。
    // まとめないと、Replace で件数が物の数と合わず、Toggle は2回当たって元へ戻る。
    std::vector<PickCandidate> unique;
    unique.reserve(candidates.size());
    for (const auto& candidate : candidates) {
        const bool seen = std::any_of(unique.begin(), unique.end(), [&](const auto& kept) {
            return kept.entityId == candidate.entityId;
        });
        if (!seen) {
            unique.push_back(candidate);
        }
    }
    if (mode == SelectionMode::Replace) {
        // 矩形は「これで選び直す」。1件ずつ Replace を重ねると最後の1件しか残らない。
        std::vector<SelectionRef> refs;
        refs.reserve(unique.size());
        for (const auto& candidate : unique) {
            refs.push_back(RefFromCandidate(candidate));
        }
        return SelectionFromRefs(std::move(refs));
    }
    std::vector<SelectionRef> refs = EffectiveRefs(current);
    for (const auto& candidate : unique) {
        // 照合は物体単位で行う。矩形で選ぶのは対象そのものだからである。
        // 部分要素ごとに見ると、線分を1つ選んでいるワイヤーを Ctrl+矩形で囲ったときに
        // 「物体」と「線分」が二重に入り、選択件数が物の数と合わなくなる。
        const bool already = std::any_of(refs.begin(), refs.end(), [&](const auto& ref) {
            return ref.entityId == candidate.entityId;
        });
        if (mode == SelectionMode::Subtract || (mode == SelectionMode::Toggle && already)) {
            refs.erase(std::remove_if(refs.begin(), refs.end(), [&](const auto& ref) {
                return ref.entityId == candidate.entityId;
            }), refs.end());
            continue;
        }
        if (!already) {
            refs.push_back(RefFromCandidate(candidate));
        }
    }
    return SelectionFromRefs(std::move(refs));
}

bool IsSelected(const SelectionSet& selection, base::EntityId entityId)
{
    return std::find(selection.entityIds.begin(),selection.entityIds.end(),entityId)!=selection.entityIds.end()
        ||std::any_of(selection.ordered.begin(), selection.ordered.end(), [entityId](const auto& ref) {
        return ref.entityId == entityId;
    });
}

bool IsSelected(const SelectionSet& selection, const SelectionRef& target)
{
    if(std::any_of(selection.ordered.begin(), selection.ordered.end(), [&](const auto& ref) {
        return SameTarget(ref, target);
    }))return true;
    // Compatibility IDs imply a whole Object only when no ordered reference
    // represents that entity. A picked Face must never turn into all its edges.
    if(std::any_of(selection.ordered.begin(),selection.ordered.end(),[&](const auto& ref){return ref.entityId==target.entityId;}))return false;
    SelectionRef object;object.entityId=target.entityId;
    return SameTarget(object,target)&&std::find(selection.entityIds.begin(),selection.entityIds.end(),target.entityId)!=selection.entityIds.end();
}

bool IsCurveSelected(const SelectionSet& selection, base::EntityId entityId,
    base::SegmentId segmentId)
{
    if(std::any_of(selection.ordered.begin(), selection.ordered.end(), [&](const auto& ref) {
        return RefCoversCurve(ref, entityId, segmentId);
    }))return true;
    if(std::any_of(selection.ordered.begin(),selection.ordered.end(),[&](const auto& ref){return ref.entityId==entityId;}))return false;
    return std::find(selection.entityIds.begin(),selection.entityIds.end(),entityId)!=selection.entityIds.end();
}

std::size_t SelectionItemCount(const SelectionSet& selection)
{
    return EffectiveRefs(selection).size();
}

int SelectedCountOfKind(const SelectionSet& selection,
    const document::DocumentSnapshot& snapshot, domain::EntityKind kind)
{
    const SelectionSet normalized = SelectionFromRefs(EffectiveRefs(selection));
    int count = 0;
    for (const base::EntityId id : normalized.entityIds) {
        for (const auto& entity : snapshot.entities) {
            if (entity.id == id && entity.kind == kind) {
                ++count;
                break;
            }
        }
    }
    return count;
}

SelectionSet SelectAllOfKind(const document::DocumentSnapshot& snapshot,
    domain::EntityKind kind)
{
    SelectionSet selection;
    for (const auto& entity : snapshot.entities) {
        // 隠したものは選ばない。隠したのに次の操作へ巻き込まれると、
        // 画面に出ていないものが動いて、なぜ変わったのか分からなくなる。
        if (entity.kind == kind && entity.visibility == domain::Visibility::Visible) {
            SelectionRef ref;
            ref.entityId = entity.id;
            selection.ordered.push_back(ref);
        }
    }
    return SelectionFromRefs(std::move(selection.ordered));
}

SelectionSet PruneSelection(const SelectionSet& selection,
    const document::DocumentSnapshot& snapshot)
{
    std::vector<SelectionRef> kept;
    for (const auto& ref : EffectiveRefs(selection)) {
        if (HasEntity(snapshot, ref.entityId)) {
            const auto entity=std::find_if(snapshot.entities.begin(),snapshot.entities.end(),[&](const auto& e){return e.id==ref.entityId;});
            const auto feature=std::find_if(snapshot.features.begin(),snapshot.features.end(),[&](const auto& f){return f.id==entity->createdBy;});
            if(ref.segmentId&&feature!=snapshot.features.end()) {
                if(const auto* wire=std::get_if<domain::CreateWireDefinition>(&feature->definition);wire&&!wire->segmentIds.empty()
                    &&std::find(wire->segmentIds.begin(),wire->segmentIds.end(),*ref.segmentId)==wire->segmentIds.end())continue;
            }
            kept.push_back(ref);
        }
    }
    return SelectionFromRefs(std::move(kept));
}

SelectionSet SelectionWithout(const SelectionSet& selection,
    const std::vector<base::EntityId>& removed)
{
    std::vector<SelectionRef> kept;
    for (const auto& ref : EffectiveRefs(selection)) {
        if (std::find(removed.begin(), removed.end(), ref.entityId) == removed.end()) {
            kept.push_back(ref);
        }
    }
    return SelectionFromRefs(std::move(kept));
}

namespace {
template<class Item, class Project>
std::vector<Item> CollectSelectedCurves(const SelectionSet& selection,
    const modeling::SnapScene& scene, Project project)
{
    std::vector<Item> curves;
    if(selection.entityIds.empty()&&selection.ordered.empty())return curves;
    std::unordered_map<base::EntityId,std::vector<const modeling::SnapCurve*>> byEntity;
    for(const auto& curve:scene.curves)byEntity[curve.entityId].push_back(&curve);
    std::unordered_map<base::EntityId,std::unordered_set<base::SegmentId>> added;
    for (const auto& ref : EffectiveRefs(selection)) {
        if(ref.kind!=SelectionElementKind::Object&&ref.kind!=SelectionElementKind::Edge)continue;
        const auto found=byEntity.find(ref.entityId);if(found==byEntity.end())continue;
        for (const auto* curve : found->second) {
            if (!RefCoversCurve(ref, curve->entityId, curve->segmentId)) {
                continue;
            }
            if (added[curve->entityId].insert(curve->segmentId).second) {
                curves.push_back(project(*curve));
            }
        }
    }
    return curves;
}
} // namespace

std::vector<geometry::CurveSegment> SelectedCurves(const SelectionSet& selection,
    const modeling::SnapScene& scene)
{
    return CollectSelectedCurves<geometry::CurveSegment>(selection, scene,
        [](const modeling::SnapCurve& curve) -> const geometry::CurveSegment& { return curve.segment; });
}

std::vector<const modeling::SnapCurve*> SelectedCurveSpans(const SelectionSet& selection,
    const modeling::SnapScene& scene)
{
    return CollectSelectedCurves<const modeling::SnapCurve*>(selection, scene,
        [](const modeling::SnapCurve& curve) { return &curve; });
}

std::vector<geometry::CurveSegment> SelectedWholeCurves(const SelectionSet& selection,
    const modeling::SnapScene& scene)
{
    std::vector<geometry::CurveSegment> curves;
    if(selection.entityIds.empty())return curves;
    std::unordered_map<base::EntityId,std::vector<const modeling::SnapCurve*>> byEntity;
    for(const auto& curve:scene.curves)byEntity[curve.entityId].push_back(&curve);
    for (const base::EntityId& id : selection.entityIds) {
        const auto found=byEntity.find(id);if(found==byEntity.end())continue;
        for(const auto* curve:found->second)curves.push_back(curve->segment);
    }
    return curves;
}

std::vector<Vector3> SelectedProfileSeeds(const SelectionSet& selection)
{
    std::vector<Vector3> result;
    for (const auto& ref : selection.ordered) {
        if (ref.profileSeed && std::find(result.begin(), result.end(), *ref.profileSeed) == result.end())
            result.push_back(*ref.profileSeed);
    }
    return result;
}

} // namespace kachakacha::v2::app
