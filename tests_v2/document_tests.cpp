// WP-03 の受入。Document / Feature DAG / Command / Undo。
// 大事なのは「失敗したら文書が一切変わらない」ことと「壊れた参照を黙って直さない」こと。
#include "kachakacha/base/TestHarness.h"
#include "kachakacha/document/Commands.h"
#include "kachakacha/document/Document.h"

#include <algorithm>
#include <string>

using kachakacha::v2::base::DeterministicIdGenerator;
using kachakacha::v2::base::EntityId;
using kachakacha::v2::base::FeatureId;
using kachakacha::v2::base::GroupId;
using kachakacha::v2::base::IdKind;
using kachakacha::v2::document::AddFeatureCommand;
using kachakacha::v2::document::AddGroupCommand;
using kachakacha::v2::document::Document;
using kachakacha::v2::document::DocumentSnapshot;
using kachakacha::v2::document::Group;
using kachakacha::v2::document::MoveEntitiesToGroupCommand;
using kachakacha::v2::document::OutputGroup;
using kachakacha::v2::document::RemoveFeatureCommand;
using kachakacha::v2::document::RemoveGroupCommand;
using kachakacha::v2::document::RemovePolicy;
using kachakacha::v2::document::RenameEntityCommand;
using kachakacha::v2::document::SetActiveGroupCommand;
using kachakacha::v2::document::SetFeatureEnabledCommand;
using kachakacha::v2::document::SetVisibilityCommand;
using kachakacha::v2::document::UpdateFeatureDefinitionCommand;
using kachakacha::v2::domain::CreatePointDefinition;
using kachakacha::v2::domain::Entity;
using kachakacha::v2::domain::EntityKind;
using kachakacha::v2::domain::Feature;
using kachakacha::v2::domain::FeatureOutput;
using kachakacha::v2::domain::FeatureType;
using kachakacha::v2::domain::Visibility;
using kachakacha::v2::test::Require;
using kachakacha::v2::test::RequireEqual;

namespace {

//! 点を1つ作るFeatureと、その出力Entityを組にして返す試験用の道具。
struct Maker {
    DeterministicIdGenerator ids{1};

    struct Made {
        Feature feature;
        Entity entity;
    };

    [[nodiscard]] Made MakePoint(const std::string& name,
        std::vector<EntityId> inputs = {})
    {
        Made made;
        made.feature.id = ids.NextTyped<IdKind::Feature>();
        made.feature.type = FeatureType::CreatePoint;
        made.feature.displayName = name;
        made.feature.inputEntityIds = std::move(inputs);
        made.entity.id = ids.NextTyped<IdKind::Entity>();
        made.entity.kind = EntityKind::Point;
        made.entity.displayName = name;
        made.entity.createdBy = made.feature.id;
        made.feature.outputs.push_back(
            FeatureOutput{"point", made.entity.id, EntityKind::Point});
        return made;
    }
};

[[nodiscard]] Document NewDocument(DeterministicIdGenerator& ids)
{
    return Document(ids.NextTyped<IdKind::Document>());
}

} // namespace

// ---- 追加と検索 ----

KACHA_V2_TEST(document, adding_a_feature_adds_its_output_entity)
{
    DeterministicIdGenerator ids(100);
    Document document = NewDocument(ids);
    Maker maker;
    const auto made = maker.MakePoint("作図点1");
    const auto result = document.Run(
        AddFeatureCommand(made.feature, {made.entity}, "作図点を置く"));
    Require(result.committed, "the command commits");
    Require(document.FindEntity(made.entity.id) != nullptr, "the entity is there");
    Require(document.FindFeature(made.feature.id) != nullptr, "the feature is there");
    RequireEqual(document.FindEntity(made.entity.id)->displayName, "作図点1",
        "the display name is kept");
    Require(document.Revision() > 1, "the revision moved forward");
}

KACHA_V2_TEST(document, a_duplicate_id_is_refused_and_nothing_changes)
{
    DeterministicIdGenerator ids(101);
    Document document = NewDocument(ids);
    Maker maker;
    const auto made = maker.MakePoint("作図点1");
    (void)document.Run(AddFeatureCommand(made.feature, {made.entity}, "1回目"));
    const std::uint64_t before = document.Revision();

    const auto again = document.Run(AddFeatureCommand(made.feature, {made.entity}, "2回目"));
    Require(!again.committed, "adding the same ids twice is refused");
    Require(document.Revision() == before, "a refused command does not move the revision");
    Require(document.Snapshot().entities.size() == 1, "no half-applied entity is left");
    Require(document.Snapshot().features.size() == 1, "no half-applied feature is left");
}

KACHA_V2_TEST(document, a_missing_input_is_refused)
{
    DeterministicIdGenerator ids(102);
    Document document = NewDocument(ids);
    Maker maker;
    DeterministicIdGenerator strangers(999);
    const EntityId nowhere = strangers.NextTyped<IdKind::Entity>();
    const auto made = maker.MakePoint("ぶら下がり", {nowhere});
    const auto result = document.Run(AddFeatureCommand(made.feature, {made.entity}, "足す"));
    Require(!result.committed, "a feature whose input does not exist is refused");
    Require(document.Snapshot().entities.empty(), "nothing was added");
    Require(!result.diagnostics.empty(), "the refusal carries a diagnostic");
}

// ---- 依存と削除 ----

KACHA_V2_TEST(document, downstream_features_are_found)
{
    DeterministicIdGenerator ids(103);
    Document document = NewDocument(ids);
    Maker maker;
    const auto base = maker.MakePoint("元");
    (void)document.Run(AddFeatureCommand(base.feature, {base.entity}, "元"));
    const auto child = maker.MakePoint("子", {base.entity.id});
    (void)document.Run(AddFeatureCommand(child.feature, {child.entity}, "子"));
    const auto grandchild = maker.MakePoint("孫", {child.entity.id});
    (void)document.Run(AddFeatureCommand(grandchild.feature, {grandchild.entity}, "孫"));

    const auto downstream = document.DownstreamFeatures(base.entity.id);
    Require(downstream.size() == 2, "both the child and the grandchild are downstream");
}

KACHA_V2_TEST(document, removing_something_in_use_is_refused_by_default)
{
    DeterministicIdGenerator ids(104);
    Document document = NewDocument(ids);
    Maker maker;
    const auto base = maker.MakePoint("元");
    (void)document.Run(AddFeatureCommand(base.feature, {base.entity}, "元"));
    const auto child = maker.MakePoint("子", {base.entity.id});
    (void)document.Run(AddFeatureCommand(child.feature, {child.entity}, "子"));

    const auto refused = document.Run(
        RemoveFeatureCommand(base.feature.id, RemovePolicy::RefuseIfUsed, "消す"));
    Require(!refused.committed, "removing something still in use is refused");
    Require(document.Snapshot().entities.size() == 2, "nothing was removed");
    Require(refused.diagnostics.front().detailsJa.find("子") != std::string::npos,
        "the message names what is still using it");
}

KACHA_V2_TEST(document, cascade_removal_takes_the_downstream_with_it)
{
    DeterministicIdGenerator ids(105);
    Document document = NewDocument(ids);
    Maker maker;
    const auto base = maker.MakePoint("元");
    (void)document.Run(AddFeatureCommand(base.feature, {base.entity}, "元"));
    const auto child = maker.MakePoint("子", {base.entity.id});
    (void)document.Run(AddFeatureCommand(child.feature, {child.entity}, "子"));

    const auto removed = document.Run(
        RemoveFeatureCommand(base.feature.id, RemovePolicy::Cascade, "まとめて消す"));
    Require(removed.committed, "cascade removal commits");
    Require(document.Snapshot().entities.empty(), "both entities are gone");
    Require(document.Snapshot().features.empty(), "both features are gone");
    Require(!removed.diagnostics.empty(), "it warns that it took the downstream too");
}

// ---- Undo / Redo ----

KACHA_V2_TEST(document, undo_and_redo_restore_exactly)
{
    DeterministicIdGenerator ids(106);
    Document document = NewDocument(ids);
    Maker maker;
    const auto first = maker.MakePoint("1つ目");
    const auto second = maker.MakePoint("2つ目");
    (void)document.Run(AddFeatureCommand(first.feature, {first.entity}, "1つ目を置く"));
    (void)document.Run(AddFeatureCommand(second.feature, {second.entity}, "2つ目を置く"));
    Require(document.Snapshot().entities.size() == 2, "two entities exist");
    RequireEqual(document.UndoLabel(), "2つ目を置く", "the undo label names the last action");

    Require(document.Undo(), "undo works");
    Require(document.Snapshot().entities.size() == 1, "one entity is left");
    Require(document.Undo(), "undo again");
    Require(document.Snapshot().entities.empty(), "the document is empty again");
    Require(!document.CanUndo(), "there is nothing left to undo");

    Require(document.Redo(), "redo works");
    Require(document.Snapshot().entities.size() == 1, "the first is back");
    Require(document.Redo(), "redo again");
    Require(document.Snapshot().entities.size() == 2, "both are back");
    RequireEqual(document.Snapshot().entities.back().displayName, "2つ目",
        "the restored entity is identical");
}

KACHA_V2_TEST(document, a_new_action_clears_the_redo_stack)
{
    DeterministicIdGenerator ids(107);
    Document document = NewDocument(ids);
    Maker maker;
    const auto first = maker.MakePoint("1つ目");
    (void)document.Run(AddFeatureCommand(first.feature, {first.entity}, "1つ目"));
    Require(document.Undo(), "undo");
    Require(document.CanRedo(), "redo is available");
    const auto second = maker.MakePoint("別の物");
    (void)document.Run(AddFeatureCommand(second.feature, {second.entity}, "別の物"));
    Require(!document.CanRedo(), "a new action drops the redo history");
}

KACHA_V2_TEST(document, a_refused_command_does_not_touch_the_undo_history)
{
    DeterministicIdGenerator ids(108);
    Document document = NewDocument(ids);
    Maker maker;
    const auto made = maker.MakePoint("作図点1");
    (void)document.Run(AddFeatureCommand(made.feature, {made.entity}, "置く"));
    (void)document.Run(AddFeatureCommand(made.feature, {made.entity}, "二重に置く"));
    Require(document.Undo(), "one undo returns to empty");
    Require(document.Snapshot().entities.empty(),
        "the refused command left no entry in the history");
}

KACHA_V2_TEST(document, a_drag_becomes_a_single_undo_step)
{
    DeterministicIdGenerator ids(109);
    Document document = NewDocument(ids);
    Maker maker;
    document.BeginCompound("ドラッグで動かす");
    for (int index = 0; index < 5; ++index) {
        const auto made = maker.MakePoint("途中" + std::to_string(index));
        (void)document.Run(AddFeatureCommand(made.feature, {made.entity}, "途中"));
    }
    document.EndCompound();
    Require(document.Snapshot().entities.size() == 5, "all five steps applied");
    RequireEqual(document.UndoLabel(), "ドラッグで動かす",
        "the compound carries the drag label");
    Require(document.Undo(), "one undo");
    Require(document.Snapshot().entities.empty(),
        "a single undo removes the whole drag, not one step of it");
}

KACHA_V2_TEST(document, opening_a_file_is_a_history_boundary)
{
    DeterministicIdGenerator ids(110);
    Document document = NewDocument(ids);
    Maker maker;
    const auto made = maker.MakePoint("作図点1");
    (void)document.Run(AddFeatureCommand(made.feature, {made.entity}, "置く"));
    Require(document.CanUndo(), "there is history");
    document.MarkHistoryBoundary();
    Require(!document.CanUndo(), "opening a file clears the history");
    Require(!document.CanRedo(), "and the redo side too");
}

// ---- 名前・表示・有効 ----

KACHA_V2_TEST(document, names_are_display_only_and_may_repeat)
{
    DeterministicIdGenerator ids(111);
    Document document = NewDocument(ids);
    Maker maker;
    const auto first = maker.MakePoint("前面");
    const auto second = maker.MakePoint("別の名前");
    (void)document.Run(AddFeatureCommand(first.feature, {first.entity}, "1"));
    (void)document.Run(AddFeatureCommand(second.feature, {second.entity}, "2"));

    const auto renamed = document.Run(RenameEntityCommand(second.entity.id, "前面"));
    Require(renamed.committed, "two objects may share a display name");
    RequireEqual(document.FindEntity(second.entity.id)->displayName, "前面",
        "the rename applied");
    Require(document.FindEntity(first.entity.id)->id != document.FindEntity(second.entity.id)->id,
        "they are still different objects");

    Require(!document.Run(RenameEntityCommand(second.entity.id, "")).committed,
        "an empty name is refused");
}

KACHA_V2_TEST(document, visibility_has_three_states)
{
    DeterministicIdGenerator ids(112);
    Document document = NewDocument(ids);
    Maker maker;
    const auto made = maker.MakePoint("作図点1");
    (void)document.Run(AddFeatureCommand(made.feature, {made.entity}, "置く"));
    for (const Visibility state :
        {Visibility::Hidden, Visibility::Reference, Visibility::Visible}) {
        Require(document.Run(SetVisibilityCommand({made.entity.id}, state)).committed,
            "the visibility change commits");
        Require(document.FindEntity(made.entity.id)->visibility == state,
            "the state is stored");
    }
}

KACHA_V2_TEST(document, a_feature_can_be_disabled_without_deleting_it)
{
    DeterministicIdGenerator ids(113);
    Document document = NewDocument(ids);
    Maker maker;
    const auto made = maker.MakePoint("作図点1");
    (void)document.Run(AddFeatureCommand(made.feature, {made.entity}, "置く"));
    Require(document.Run(SetFeatureEnabledCommand(made.feature.id, false)).committed,
        "disabling commits");
    Require(!document.FindFeature(made.feature.id)->enabled, "it is disabled");
    Require(document.FindFeature(made.feature.id) != nullptr, "but it still exists");
}

namespace {
void VerifyCutHistory(kachakacha::v2::domain::CutMethod method)
{
    using namespace kachakacha::v2;
    using Method = domain::CutMethod;
    DeterministicIdGenerator ids(195);
    Document document = NewDocument(ids);
    Maker maker;
    auto base = maker.MakePoint("母材"), tool = maker.MakePoint("工具");
    for (auto* input : {&base, &tool}) {
        input->feature.type = FeatureType::ThickenSurface;
        input->entity.kind = EntityKind::Part;
        input->feature.definition = domain::ThickenSurfaceDefinition{};
        input->feature.outputs = {{"part", input->entity.id, EntityKind::Part}};
        Require(document.Run(AddFeatureCommand(input->feature, {input->entity}, "材料")).committed,
            "input added");
    }
    auto part = maker.MakePoint("切削", {base.entity.id, tool.entity.id});
    part.feature.type = FeatureType::Boolean;
    part.entity.kind = EntityKind::Part;
    part.feature.outputs = {{"part", part.entity.id, part.entity.kind}};
    domain::BooleanDefinition def;
    Require(def.cutMethod == Method::Legacy, "unchanged meaning of old history");
    def.mode = method == Method::KnotIntersectionV1 ? 2 : 1;
    def.cutMethod = method;
    def.targets = {base.entity.id};
    def.tools = {tool.entity.id};
    part.feature.definition = def;
    Require(document.Run(AddFeatureCommand(part.feature, {part.entity}, "切削")).committed,
        "verified Boolean feature added");
    Require(document.Run(SetFeatureEnabledCommand(part.feature.id, false)).committed,
        "disable cut");
    Require(document.Run(RemoveFeatureCommand(part.feature.id, RemovePolicy::RefuseIfUsed,
        "削除")).committed, "remove cut");
    for (int cycle = 0; cycle < 20; ++cycle) {
        Require(document.Undo(), "restore cut");
        const auto* f = document.FindFeature(part.feature.id);
        Require(f && !f->enabled && std::get<domain::BooleanDefinition>(f->definition).cutMethod
            == method, "history keeps the calculation method");
        if (cycle < 19) Require(document.Redo(), "remove cut again");
    }
    for (int i = 0; i < 8; ++i) {
        auto bad = def;
        switch (i) {
        case 0: bad.mode = 0; break;
        case 1: bad.mode = def.mode == 2 ? 1 : 2; break;
        case 2: bad.fragmentIndex = 0; break;
        case 3: bad.cutMethod = static_cast<Method>(77); break;
        case 4: bad.tools.clear(); break;
        case 5: bad.targets.clear(); break;
        case 6: std::swap(bad.targets, bad.tools); break;
        case 7: bad.contactRemovals = {1}; break;
        }
        auto copy = document.Snapshot();
        copy.features.back().definition = bad;
        Require(!Document::Validate(copy).empty(), "invalid disabled cut rejected");
    }
    if (method == Method::TangentSeamV1 || method == Method::KnotIntersectionV1) {
        auto copy = document.Snapshot();
        auto& edit = copy.features.back();
        std::get<domain::BooleanDefinition>(edit.definition).tools.push_back(tool.entity.id);
        edit.inputEntityIds.push_back(tool.entity.id);
        Require(!Document::Validate(copy).empty(), "a single second operand is required");
    }
}
}

KACHA_V2_TEST(document, panel_cut_method_preserves_history_and_rejects_conflicting_operands)
{
    using Method = kachakacha::v2::domain::CutMethod;
    VerifyCutHistory(Method::RuledV1);
    VerifyCutHistory(Method::TangentSeamV1);
    VerifyCutHistory(Method::KnotIntersectionV1);
}

KACHA_V2_TEST(document, folded_band_side_method_survives_history_and_rejects_invalid_modes)
{
    using namespace kachakacha::v2;
    using Method = domain::ThickenSideMethod;
    DeterministicIdGenerator ids(119);
    Document document = NewDocument(ids);
    Maker maker;
    auto guide = maker.MakePoint("元面");
    guide.feature.type = FeatureType::CreateGuideSurface;
    guide.feature.definition = domain::CreateGuideSurfaceDefinition{};
    guide.entity.kind = EntityKind::GuideSurface;
    guide.feature.outputs = {{"surface", guide.entity.id, guide.entity.kind}};
    Require(document.Run(AddFeatureCommand(guide.feature, {guide.entity}, "面")).committed,
        "source added");
    auto part = maker.MakePoint("板", {guide.entity.id});
    part.feature.type = FeatureType::ThickenSurface;
    part.entity.kind = EntityKind::Part;
    part.feature.outputs = {{"solid", part.entity.id, part.entity.kind}};
    domain::ThickenSurfaceDefinition definition;
    Require(definition.sideMethod == Method::Legacy, "absent method preserves old geometry");
    definition.surface = guide.entity.id;
    definition.thickness = {"0.6", 0.6, geometry::QuantityKind::Length};
    definition.sideMethod = Method::RuledV1;
    part.feature.definition = definition;
    Require(document.Run(AddFeatureCommand(part.feature, {part.entity}, "厚み")).committed,
        "ruled band added");
    Require(document.Run(SetFeatureEnabledCommand(part.feature.id, false)).committed,
        "disable the feature");
    const auto current = [&] {
        return std::get<domain::ThickenSurfaceDefinition>(
            document.FindFeature(part.feature.id)->definition).sideMethod;
    };
    Require(current() == Method::RuledV1, "disabling preserves the method");
    Require(document.Run(RemoveFeatureCommand(part.feature.id, RemovePolicy::RefuseIfUsed,
        "削除")).committed, "remove the last band");
    for (int cycle = 0; cycle < 100; ++cycle) {
        Require(document.Undo() && current() == Method::RuledV1, "restore the exact definition");
        Require(document.Redo() && !document.FindFeature(part.feature.id), "remove again");
    }
    Require(document.Undo(), "restore for validation");
    const auto revision = document.Revision();
    for (int placement = 0; placement < 3; ++placement) {
        for (int invalid = 0; invalid < 7; ++invalid) {
            auto bad = definition;
            bad.placement = placement;
            switch (invalid) {
            case 0: bad.sideMethod = static_cast<Method>(37); break;
            case 1: bad.correctOpposite = true; break;
            case 2: bad.targetPlane = guide.entity.id; break;
            case 3: bad.targetFaceBrep = "face"; break;
            case 4: bad.targetOffsetMm = 0.1; break;
            case 5: bad.placement = -1; break;
            case 6: bad.placement = 3; break;
            }
            const auto result = document.Run(UpdateFeatureDefinitionCommand(
                part.feature.id, bad, {guide.entity.id}, "入力を検査"));
            Require(!result.committed && current() == Method::RuledV1
                && document.Revision() == revision, "invalid input cannot alter disabled history");
        }
    }
}

KACHA_V2_TEST(document, editing_a_definition_keeps_the_output_id)
{
    DeterministicIdGenerator ids(114);
    Document document = NewDocument(ids);
    Maker maker;
    const auto made = maker.MakePoint("作図点1");
    (void)document.Run(AddFeatureCommand(made.feature, {made.entity}, "置く"));
    CreatePointDefinition definition;
    definition.positionMm = {10, 20, 30};
    const auto updated = document.Run(UpdateFeatureDefinitionCommand(made.feature.id,
        definition, {}, "位置を変える"));
    Require(updated.committed, "the definition update commits");
    RequireEqual(document.FindFeature(made.feature.id)->outputs.front().entityId.ToString(),
        made.entity.id.ToString(),
        "the output keeps its id so downstream references stay valid");
}

// ---- グループ ----

KACHA_V2_TEST(document, generated_output_uses_active_group_and_replacement_stays_at_root)
{
    DeterministicIdGenerator ids(177);
    Document document = NewDocument(ids);
    Maker maker;
    const Group parent{ids.NextTyped<IdKind::Group>(), "作業先", std::nullopt};
    const Group child{ids.NextTyped<IdKind::Group>(), "作業先", parent.id};
    Require(document.Run(AddGroupCommand(parent)).committed, "parent group added");
    Require(document.Run(AddGroupCommand(child)).committed, "child group added");
    const auto original=maker.MakePoint("元");
    Require(document.Run(AddFeatureCommand(original.feature,{original.entity},"元")).committed,"root source added");
    Require(document.Run(SetActiveGroupCommand(child.id)).committed,"nested destination activated by ID");
    const auto replacement=maker.MakePoint("置換");
    Require(document.Run(AddFeatureCommand(replacement.feature,{replacement.entity},"置換",
        OutputGroup::PreserveExplicit)).committed,"replacement added");
    const auto copy=maker.MakePoint("複製",{original.entity.id});
    Require(document.Run(AddFeatureCommand(copy.feature,{copy.entity},"複製")).committed,"generated copy added");
    Require(!document.FindEntity(original.entity.id)->groupId.has_value(),"original remains at root");
    Require(!document.FindEntity(replacement.entity.id)->groupId.has_value(),"replacement remains at root");
    Require(document.FindEntity(copy.entity.id)->groupId==child.id,"copy uses active group ID");
    Require(document.FindFeature(copy.feature.id)->inputEntityIds==std::vector{original.entity.id},
        "input provenance still refers to original");
}

KACHA_V2_TEST(document, removing_a_group_moves_its_contents_to_the_parent)
{
    DeterministicIdGenerator ids(115);
    Document document = NewDocument(ids);
    Maker maker;
    Group parent{ids.NextTyped<IdKind::Group>(), "親", std::nullopt};
    Group child{ids.NextTyped<IdKind::Group>(), "子", parent.id};
    Require(document.Run(AddGroupCommand(parent)).committed, "the parent group is added");
    Require(document.Run(AddGroupCommand(child)).committed, "the child group is added");

    const auto made = maker.MakePoint("作図点1");
    (void)document.Run(AddFeatureCommand(made.feature, {made.entity}, "置く"));
    Require(document.Run(MoveEntitiesToGroupCommand({made.entity.id}, child.id)).committed,
        "the entity moves into the child group");

    Require(document.Run(RemoveGroupCommand(child.id)).committed, "the child group is removed");
    Require(document.FindEntity(made.entity.id) != nullptr,
        "removing a group does not delete its contents");
    Require(document.FindEntity(made.entity.id)->groupId.has_value()
            && *document.FindEntity(made.entity.id)->groupId == parent.id,
        "the contents moved up to the parent group");
}

KACHA_V2_TEST(document, moving_into_a_group_that_does_not_exist_is_refused)
{
    DeterministicIdGenerator ids(116);
    Document document = NewDocument(ids);
    Maker maker;
    const auto made = maker.MakePoint("作図点1");
    (void)document.Run(AddFeatureCommand(made.feature, {made.entity}, "置く"));
    DeterministicIdGenerator strangers(888);
    const GroupId nowhere = strangers.NextTyped<IdKind::Group>();
    Require(!document.Run(MoveEntitiesToGroupCommand({made.entity.id}, nowhere)).committed,
        "moving into a missing group is refused");
    Require(!document.FindEntity(made.entity.id)->groupId.has_value(),
        "the entity was not touched");
}

// ---- 評価順 ----

KACHA_V2_TEST(document, the_evaluation_order_puts_inputs_before_outputs)
{
    DeterministicIdGenerator ids(117);
    Document document = NewDocument(ids);
    Maker maker;
    const auto base = maker.MakePoint("元");
    (void)document.Run(AddFeatureCommand(base.feature, {base.entity}, "元"));
    const auto child = maker.MakePoint("子", {base.entity.id});
    (void)document.Run(AddFeatureCommand(child.feature, {child.entity}, "子"));

    const auto& order = document.Snapshot().evaluationOrder;
    Require(order.size() == 2, "both features are in the order");
    RequireEqual(order.front().ToString(), base.feature.id.ToString(),
        "the upstream feature is evaluated first");
}

KACHA_V2_TEST(document, the_evaluation_order_is_the_same_every_time)
{
    // 同じ文書を2回組み立てて、評価順が一致すること(DOC-013 / DOC-014)。
    const auto build = [] {
        DeterministicIdGenerator ids(118);
        Document document = NewDocument(ids);
        Maker maker;
        const auto a = maker.MakePoint("A");
        const auto b = maker.MakePoint("B");
        const auto c = maker.MakePoint("C", {a.entity.id});
        (void)document.Run(AddFeatureCommand(a.feature, {a.entity}, "A"));
        (void)document.Run(AddFeatureCommand(b.feature, {b.entity}, "B"));
        (void)document.Run(AddFeatureCommand(c.feature, {c.entity}, "C"));
        std::string joined;
        for (const auto& id : document.Snapshot().evaluationOrder) {
            joined += id.ToString() + ";";
        }
        return joined;
    };
    RequireEqual(build(), build(), "the evaluation order is deterministic");
}

// ---- 検証 ----

KACHA_V2_TEST(document, shared_inputs_keep_the_same_order_through_rejection_and_undo)
{
    DeterministicIdGenerator ids(1181);
    Document document = NewDocument(ids);
    Maker maker;
    const auto a = maker.MakePoint("A");
    const auto b = maker.MakePoint("B", {a.entity.id, a.entity.id});
    const auto c = maker.MakePoint("C", {a.entity.id, b.entity.id});
    Require(document.Run(AddFeatureCommand(a.feature, {a.entity}, "A")).committed, "add A");
    Require(document.Run(AddFeatureCommand(b.feature, {b.entity}, "B")).committed, "add B");
    const auto before = document.Snapshot().evaluationOrder;
    Require(document.Run(AddFeatureCommand(c.feature, {c.entity}, "C")).committed, "add C");
    const std::vector<FeatureId> expected{a.feature.id, b.feature.id, c.feature.id};
    Require(document.Snapshot().evaluationOrder == expected, "shared and repeated inputs are ordered");
    auto invalid = maker.MakePoint("invalid", {ids.NextTyped<IdKind::Entity>()});
    Require(!document.Run(AddFeatureCommand(invalid.feature, {invalid.entity}, "invalid")).committed,
        "a missing input is refused");
    Require(document.Snapshot().evaluationOrder == expected, "rejection preserves the live order");
    Require(document.Undo(), "undo C");
    Require(document.Snapshot().evaluationOrder == before, "undo restores the previous order");
    Require(document.Redo(), "redo C");
    Require(document.Snapshot().evaluationOrder == expected, "redo restores the committed order");
    auto reversed = document.Snapshot();
    std::reverse(reversed.features.begin(), reversed.features.end());
    Require(Document::TopologicalOrder(reversed) == expected, "storage order does not affect evaluation");
}

KACHA_V2_TEST(document, validation_catches_a_cycle)
{
    // Commandを通さず、わざと循環した断面を作って検証だけを試す。
    DeterministicIdGenerator ids(119);
    DocumentSnapshot snapshot;
    snapshot.id = ids.NextTyped<IdKind::Document>();
    Maker maker;
    auto first = maker.MakePoint("A");
    auto second = maker.MakePoint("B");
    first.feature.inputEntityIds = {second.entity.id};
    second.feature.inputEntityIds = {first.entity.id};
    snapshot.features = {first.feature, second.feature};
    snapshot.entities = {first.entity, second.entity};

    const auto diagnostics = Document::Validate(snapshot);
    bool sawCycle = false;
    for (const auto& diagnostic : diagnostics) {
        sawCycle = sawCycle || diagnostic.code == "DOC-V004";
    }
    Require(sawCycle, "a cycle in the feature graph is reported");
}

KACHA_V2_TEST(document, validation_catches_an_orphan_entity)
{
    DeterministicIdGenerator ids(120);
    DocumentSnapshot snapshot;
    snapshot.id = ids.NextTyped<IdKind::Document>();
    Entity orphan;
    orphan.id = ids.NextTyped<IdKind::Entity>();
    orphan.displayName = "誰も作っていない";
    snapshot.entities = {orphan};
    const auto diagnostics = Document::Validate(snapshot);
    bool sawOrphan = false;
    for (const auto& diagnostic : diagnostics) {
        sawOrphan = sawOrphan || diagnostic.code == "DOC-V005";
    }
    Require(sawOrphan, "an entity with no creating feature is reported");
}

KACHA_V2_TEST(document, 補助線にできる)
{
    // V1の「補助線として作図」「補助線化」。幾何は変えない。
    Maker maker;
    Document document(kachakacha::v2::base::DocumentId{});
    Maker::Made wire = maker.MakePoint("線");
    wire.entity.kind = EntityKind::Wire;
    Require(document.Run(AddFeatureCommand(wire.feature, {wire.entity}, "線")).committed,
        "足せること");

    Require(document.Run(kachakacha::v2::document::SetConstructionCommand(
                             {wire.entity.id}, true))
                .committed,
        "補助線にできること");
    Require(document.FindEntity(wire.entity.id)->construction, "補助線であること");

    Require(document.Run(kachakacha::v2::document::SetConstructionCommand(
                             {wire.entity.id}, false))
                .committed,
        "戻せること");
    Require(!document.FindEntity(wire.entity.id)->construction, "戻ったこと");

    // Undo で戻せること。
    Require(document.Undo(), "取り消せること");
    Require(document.FindEntity(wire.entity.id)->construction, "補助線に戻ること");
}

KACHA_V2_TEST(document, 部品は補助線にできない)
{
    Maker maker;
    Document document(kachakacha::v2::base::DocumentId{});
    Maker::Made part = maker.MakePoint("部品");
    part.entity.kind = EntityKind::Part;
    Require(document.Run(AddFeatureCommand(part.feature, {part.entity}, "部品")).committed,
        "足せること");
    const auto result = document.Run(
        kachakacha::v2::document::SetConstructionCommand({part.entity.id}, true));
    Require(!result.committed, "断ること");
    RequireEqual(result.diagnostics.front().code, std::string("DOC-C005"), "診断コード");
}

KACHA_V2_TEST(document, 材料と積層は部品に付き線には付かない)
{
    // V1 の板材の「材料」「積層」。V2 は Entity の製作の属性に持つ。
    Maker maker;
    Document document(kachakacha::v2::base::DocumentId{});
    Maker::Made part = maker.MakePoint("板");
    part.entity.kind = EntityKind::Part;
    Require(document.Run(AddFeatureCommand(part.feature, {part.entity}, "板")).committed,
        "足せること");
    kachakacha::v2::domain::ManufacturingProperties properties;
    properties.materialName = "プラ板";
    properties.nominalThicknessMm = 0.5;
    properties.layerCount = 2;
    Require(document.Run(kachakacha::v2::document::SetManufacturingCommand(
                             {part.entity.id}, properties))
                .committed,
        "付けられること");
    const auto* stored = document.FindEntity(part.entity.id);
    Require(stored->manufacturing.has_value() && stored->manufacturing->materialName == "プラ板"
            && stored->manufacturing->layerCount == 2,
        "材料と積層が残ること");
    Require(document.Undo() && !document.FindEntity(part.entity.id)->manufacturing.has_value(),
        "戻せること");

    Maker::Made wire = maker.MakePoint("線");
    wire.entity.kind = EntityKind::Wire;
    Require(document.Run(AddFeatureCommand(wire.feature, {wire.entity}, "線")).committed,
        "足せること");
    const auto refused = document.Run(
        kachakacha::v2::document::SetManufacturingCommand({wire.entity.id}, properties));
    Require(!refused.committed, "線には付かないこと");
    RequireEqual(refused.diagnostics.front().code, std::string("DOC-C010"), "診断コード");
    properties.layerCount = 0;
    Require(!document.Run(kachakacha::v2::document::SetManufacturingCommand(
                              {part.entity.id}, properties))
                 .committed,
        "積層 0 は断ること");
}

KACHA_V2_TEST(document, 基準線にできる)
{
    // V1の「基準線に設定」「基準解除」。
    Maker maker;
    Document document(kachakacha::v2::base::DocumentId{});
    Maker::Made wire = maker.MakePoint("線");
    wire.entity.kind = EntityKind::Wire;
    Require(document.Run(AddFeatureCommand(wire.feature, {wire.entity}, "線")).committed,
        "足せること");
    Require(
        document.Run(kachakacha::v2::document::SetDatumCommand({wire.entity.id}, true))
            .committed,
        "基準にできること");
    Require(document.FindEntity(wire.entity.id)->datum, "基準であること");
    Require(
        document.Run(kachakacha::v2::document::SetDatumCommand({wire.entity.id}, false))
            .committed,
        "解除できること");
    Require(!document.FindEntity(wire.entity.id)->datum, "解除されたこと");
}

KACHA_V2_TEST(document, 生成物の由来は近似モデルにだけ付けられ依存にはならない)
{
    // F-15: 製作の「生成」で作ったものが、どの近似モデルから作ったかを持つ。
    Maker maker;
    Document document(kachakacha::v2::base::DocumentId{});
    Maker::Made model = maker.MakePoint("近似モデル");
    model.entity.kind = EntityKind::FabricationModel;
    Maker::Made wire = maker.MakePoint("生成した線");
    wire.entity.kind = EntityKind::Wire;
    Maker::Made other = maker.MakePoint("ふつうの線");
    other.entity.kind = EntityKind::Wire;
    for (auto* made : {&model, &wire, &other}) {
        Require(document.Run(AddFeatureCommand(made->feature, {made->entity}, "足す")).committed,
            "足せること");
    }
    const auto set = document.Run(
        kachakacha::v2::document::SetGeneratedFromCommand({wire.entity.id}, model.entity.id));
    Require(set.committed, "近似モデルを由来にできる");
    Require(document.FindEntity(wire.entity.id)->generatedFrom == model.entity.id, "由来が付く");
    Require(!document.FindEntity(other.entity.id)->generatedFrom.has_value(), "ほかは付かない");
    // 近似モデルでないものは由来にならない。近似モデル自身にも付けない。
    Require(!document.Run(kachakacha::v2::document::SetGeneratedFromCommand(
                              {other.entity.id}, wire.entity.id))
                 .committed,
        "線は由来にならない");
    Require(!document.Run(kachakacha::v2::document::SetGeneratedFromCommand(
                              {model.entity.id}, model.entity.id))
                 .committed,
        "近似モデル自身には付けない");
    // 依存ではない: 近似モデルを消しても生成物は残る(由来は指す先が無くなるだけ)。
    const auto removed = document.Run(kachakacha::v2::document::RemoveFeatureCommand(
        model.feature.id, kachakacha::v2::document::RemovePolicy::RefuseIfUsed, "消す"));
    Require(removed.committed, "近似モデルは生成物に止められずに消せる");
    Require(document.FindEntity(wire.entity.id) != nullptr, "生成物は残る");
    // 取り消すと由来も戻る(1 回ずつの操作)。
    document.Undo();
    Require(document.FindEntity(model.entity.id) != nullptr, "近似モデルが戻る");
    document.Undo();
    Require(!document.FindEntity(wire.entity.id)->generatedFrom.has_value(),
        "由来を付ける前へ戻る");
}

KACHA_V2_TEST(document, 無いものを補助線にしようとしたら断る)
{
    Document document(kachakacha::v2::base::DocumentId{});
    kachakacha::v2::base::DeterministicIdGenerator ids{99};
    const EntityId missing = ids.NextTyped<kachakacha::v2::base::IdKind::Entity>();
    const auto result =
        document.Run(kachakacha::v2::document::SetConstructionCommand({missing}, true));
    Require(!result.committed, "断ること");
    RequireEqual(result.diagnostics.front().code, std::string("DOC-C001"), "診断コード");
}

KACHA_V2_TEST(document, 測った結果を文書へ残せる)
{
    // V1の「残した参照寸法」。その場限りの表示で終わらせない。
    Maker maker;
    Document document(kachakacha::v2::base::DocumentId{});
    Maker::Made first = maker.MakePoint("A");
    Maker::Made second = maker.MakePoint("B");
    Require(document.Run(AddFeatureCommand(first.feature, {first.entity}, "A")).committed,
        "A を足せること");
    Require(document.Run(AddFeatureCommand(second.feature, {second.entity}, "B")).committed,
        "B を足せること");

    kachakacha::v2::base::DeterministicIdGenerator ids{55};
    kachakacha::v2::document::ReferenceDimension dimension;
    dimension.id = ids.NextTyped<kachakacha::v2::base::IdKind::Dimension>();
    dimension.label = "側板の幅";
    dimension.kind = "two_points";
    dimension.targets = {first.entity.id, second.entity.id};
    dimension.recordedValue = 123.5;
    dimension.unit = "mm";
    dimension.noteJa = "屋根の合わせに使う";

    Require(document.Run(
                    kachakacha::v2::document::AddReferenceDimensionCommand(dimension))
                .committed,
        "残せること");
    RequireEqual(std::to_string(document.Snapshot().referenceDimensions.size()),
        std::string("1"), "残っていること");
    RequireEqual(document.Snapshot().referenceDimensions.front().label,
        std::string("側板の幅"), "名前");

    // 消せること。
    Require(document.Run(kachakacha::v2::document::RemoveReferenceDimensionCommand(
                             dimension.id))
                .committed,
        "消せること");
    Require(document.Snapshot().referenceDimensions.empty(), "消えたこと");

    // Undo で戻ること。
    Require(document.Undo(), "取り消せること");
    RequireEqual(std::to_string(document.Snapshot().referenceDimensions.size()),
        std::string("1"), "戻ったこと");
}

KACHA_V2_TEST(document, 無いものを指す寸法は残せない)
{
    Document document(kachakacha::v2::base::DocumentId{});
    kachakacha::v2::base::DeterministicIdGenerator ids{56};
    kachakacha::v2::document::ReferenceDimension dimension;
    dimension.id = ids.NextTyped<kachakacha::v2::base::IdKind::Dimension>();
    dimension.targets = {ids.NextTyped<kachakacha::v2::base::IdKind::Entity>()};
    const auto result = document.Run(
        kachakacha::v2::document::AddReferenceDimensionCommand(dimension));
    Require(!result.committed, "断ること");
    RequireEqual(result.diagnostics.front().code, std::string("DOC-C001"), "診断コード");

    // 何を測ったかが空でも断る。
    kachakacha::v2::document::ReferenceDimension empty;
    empty.id = ids.NextTyped<kachakacha::v2::base::IdKind::Dimension>();
    Require(!document.Run(
                     kachakacha::v2::document::AddReferenceDimensionCommand(empty))
                 .committed,
        "相手が無ければ断ること");
}

KACHA_V2_TEST_MAIN("document_tests")
