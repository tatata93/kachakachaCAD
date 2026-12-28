#include "V2ExtrudeReferenceState.h"
#include "V2Calculation.h"
#include "V2FaceActions.h"
//! 形をつくるコマンド(V2MainWindow の一部)。押し出し・かご・足す引く・固定。
//!
//! 思想。**面が張れるかどうかを、面を張る前に判定する。**
//! だからここは必ず2段になる。まず core に調べさせ、通ったら kernel に作らせる。
//! 調べずに作らせると、失敗したときに「何が悪いのか」を言えない。
//!
//! もうひとつ。**出来た立体の形は文書に持たない。**
//! 持つと、入力を変えたのに形が古いまま、という食い違いが起きる。
//! 文書は「どう作ったか」だけを持ち、形は作り直す。

#include "V2MainWindow.h"
#include "V2GenerationThickness.h"
#include "kachakacha/app/ExtrudeHoleBoundaries.h"
#include "V2GeneratedBoundaryOutput.h"
#include "V2GeneratedBoundaryLinks.h"
#include "V2ParameterDock.h"
#include "V2ExtrudeInputDistance.h"
#include "V2ParameterDock.h"
#include "V2WireSource.h"
#include "kachakacha/kernel/OcctThicken.h"
#include "kachakacha/app/SolidOutputMode.h"
#include <QComboBox>

#include "kachakacha/app/ExplorerModel.h"
#include "kachakacha/app/ExtrudeOptions.h"

#include "kachakacha/app/SurfaceJig.h"
#include "kachakacha/modeling/GuideSurfaceTable.h"

#include "kachakacha/app/SceneBuilder.h"
#include "kachakacha/app/GroupTree.h"
#include "kachakacha/app/Selection.h"
#include "kachakacha/app/ProfileRegion.h"
#include "kachakacha/geometry/WireChain.h"
#include "kachakacha/document/Commands.h"
#include "kachakacha/kernel/OcctExtrude.h"
#include "kachakacha/kernel/OcctWireCage.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/modeling/ExtrudeInput.h"
#include "kachakacha/modeling/WireCage.h"

#include <QString>

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

using kachakacha::v2::base::EntityId;
using kachakacha::v2::geometry::CurveSegment;
using kachakacha::v2::modeling::ExtrudeDirectionMode;
using kachakacha::v2::modeling::SnapCurve;

QString ExtrudeExtentText(const kachakacha::v2::app::ExtrudeChoice& choice)
{
    using namespace kachakacha::v2::app;
    QString text = QString::fromStdString(std::string(ExtrudeExtentNameJa(choice.extent)));
    if (ExtentUsesDistance(choice.extent))
        text += QStringLiteral(" %1 mm").arg(choice.distanceMm);
    if (ExtentUsesSecondDistance(choice.extent))
        text += QStringLiteral(" と %1 mm").arg(choice.secondDistanceMm);
    return text;
}

//! 選んでいるワイヤーを、押し出しの輪郭にまとめる。
//! Entity ごとに1つの輪郭にする。選んだ順は保つ。
[[nodiscard]] std::vector<kachakacha::v2::modeling::ExtrudeProfile> ProfilesOfImpl(
    const std::vector<EntityId>& entityIds,
    const kachakacha::v2::modeling::SnapScene& scene,
    const kachakacha::v2::geometry::GeometryTolerance& tolerance,
    const std::vector<kachakacha::v2::geometry::Vector3>& seeds)
{
    auto regions = kachakacha::v2::app::DetectProfileRegions(
        scene, entityIds, tolerance);
    kachakacha::v2::app::FilterProfileRegions(regions, seeds, tolerance.modelLinearMm);
    if (!seeds.empty() && regions.empty()) return {};
    if (!regions.empty()) {
        std::vector<kachakacha::v2::modeling::ExtrudeProfile> profiles;
        const auto append = [&profiles](const kachakacha::v2::app::ProfileBoundary& boundary) {
            kachakacha::v2::modeling::ExtrudeProfile profile;
            profile.sourceEntityId = boundary.entityIds.empty()
                ? EntityId{} : boundary.entityIds.front();
            profile.segments = boundary.segments;
            profile.segmentIds = boundary.segmentIds;
            profile.closed = true;
            profiles.push_back(std::move(profile));
        };
        for (const auto& region : regions) {
            append(region.outer);
            for (const auto& hole : kachakacha::v2::app::detail::ExtrudeHoleBoundaries(region,tolerance)) {
                append(hole);
            }
        }
        return profiles;
    }

    // 閉領域にならない入力も、診断が「開いている」と説明できるよう残す。
    std::vector<kachakacha::v2::modeling::ExtrudeProfile> profiles;
    for (const EntityId& id : entityIds) {
        kachakacha::v2::modeling::ExtrudeProfile profile;
        profile.sourceEntityId = id;
        for (const SnapCurve& curve : scene.curves) {
            if (curve.entityId != id) {
                continue;
            }
            profile.segments.push_back(curve.segment);
            profile.segmentIds.push_back(curve.segmentId);
        }
        if (!profile.segments.empty()) {
            // 閉じているかを立てておく。立てないと、押し出しはいつまでも
            // 「開いた輪郭からは部品を作れません」と断る。実際にそうなった。
            profile.closed = kachakacha::v2::geometry::SegmentsFormClosedLoop(
                profile.segments, tolerance);
            profiles.push_back(std::move(profile));
        }
    }
    return profiles;
}

//! 新しい部品を N 個作るときの、部品ごとの輪郭(外周と穴)。作り方と同じ領域の読み方を
//! 通すので、部品の並び(外周の並び)と同じになる。数が合わなければ空(全部を持たせる)。
[[nodiscard]] std::vector<kachakacha::v2::app::ProfileRegion> ProfilesPerPart(
    const std::vector<EntityId>& profiles, std::size_t partCount,
    const kachakacha::v2::document::Document& document,
    const kachakacha::v2::modeling::SnapScene& source,
    const kachakacha::v2::geometry::GeometryTolerance& tolerance,
    const std::vector<kachakacha::v2::geometry::Vector3>& seeds)
{
    if (partCount < 2) return {};
    // Use the same source order and explicit regions as ExtrudeProfilesFor.
    kachakacha::v2::modeling::SnapScene scene;
    for(const auto id:profiles) {
        if(std::any_of(scene.curves.begin(),scene.curves.end(),[&](const auto& c){return c.entityId==id;}))continue;
        auto curves=v2ui::SourceWireCurves(document,source,id);
        scene.curves.insert(scene.curves.end(),curves.begin(),curves.end());
    }
    auto regions=kachakacha::v2::app::DetectProfileRegions(scene,profiles,tolerance);
    kachakacha::v2::app::FilterProfileRegions(regions,seeds,tolerance.modelLinearMm);
    if(regions.size()!=partCount)return {};
    return regions;
}

// IDs alone do not identify a region when several solids share a source wire.
[[nodiscard]] kachakacha::v2::domain::ExtrudeDefinition DefinitionForRegion(
    kachakacha::v2::domain::ExtrudeDefinition definition,
    const kachakacha::v2::app::ProfileRegion& region,
    const std::vector<kachakacha::v2::app::ProfileRegion>& regions)
{
    definition.profiles=kachakacha::v2::app::ProfileRegionEntityIds(region);
    const bool shared=std::any_of(regions.begin(),regions.end(),[&](const auto& other) {
        if(&other==&region)return false;
        const auto ids=kachakacha::v2::app::ProfileRegionEntityIds(other);
        return std::any_of(ids.begin(),ids.end(),[&](const auto id) {
            return std::find(definition.profiles.begin(),definition.profiles.end(),id)!=definition.profiles.end();
        });
    });
    // Independent outlines need no world-space selector: their source wire may
    // subsequently be moved. Keep the selector only for shared, ambiguous IDs.
    if(shared)definition.profileSeeds={kachakacha::v2::app::ProfileRegionInterior(region)};
    return definition;
}

//! 決めた組と輪郭から、カーネルへ渡す頼みを作る。確定と、平面ごとの確定が同じ道を通る。
//! カーネルには輪郭も側面も常に頼む(画面に出す辺と、型紙に要る「平らな1枚」がそこから
//! 取れる。文書のワイヤーにするかどうかは別で、利用者が選んだとおりにする)。
//! ソリッドを作らないなら演算そのものをしない。すると相手の立体がカーネルの中で切られる。
[[nodiscard]] kachakacha::v2::modeling::ExtrudeRequest RequestForChoice(
    const kachakacha::v2::app::ExtrudeChoice& choice,
    std::vector<kachakacha::v2::modeling::ExtrudeProfile> profiles,
    const kachakacha::v2::modeling::WorkPlaneFrame& workPlane,
    const std::optional<kachakacha::v2::modeling::WorkPlaneFrame>& targetPlane)
{
    auto request = kachakacha::v2::app::ToExtrudeRequest(choice, std::move(profiles), workPlane,
        targetPlane);
    request.outputs.endProfileWire = true;
    request.outputs.sideBoundaryWires = true;
    if (!choice.makePart) {
        request.booleanMode = kachakacha::v2::modeling::ExtrudeBooleanMode::NewPart;
    }
    return request;
}

//! 開始側の輪郭ワイヤーを作るなら、押す前の輪郭を控える。
//! **元の輪郭を作り変えるのではなく、新しい文書のワイヤーとして作る。**
[[nodiscard]] std::vector<std::vector<CurveSegment>> StartLoopsFor(
    const kachakacha::v2::app::ExtrudeChoice& choice,
    const std::vector<kachakacha::v2::modeling::ExtrudeProfile>& profiles)
{
    std::vector<std::vector<CurveSegment>> loops;
    if (!choice.makeStartProfileWire) {
        return loops;
    }
    for (const auto& profile : profiles) {
        if (!profile.segments.empty()) {
            loops.push_back(profile.segments);
        }
    }
    return loops;
}

//! 平面ごとの押し出しの 1 組(調べて作った形。文書へはまだ入れていない)。
struct ExtrudePiece {
    std::vector<EntityId> ids;
    kachakacha::v2::app::ExtrudeChoice choice;
    kachakacha::v2::modeling::ExtrudeAnalysis analysis;
    kachakacha::v2::kernel::ExtrudeBuildResult built;
    std::vector<std::vector<CurveSegment>> startLoops;
};

//! 領域の組が使う線(重なりなし、出てきた順)。
[[nodiscard]] std::vector<EntityId> GroupEntityIds(
    const std::vector<kachakacha::v2::app::ProfileRegion>& regions,
    const std::vector<std::size_t>& group)
{
    std::vector<EntityId> ids;
    for (const std::size_t index : group) {
        for (const EntityId& id : kachakacha::v2::app::ProfileRegionEntityIds(regions[index])) {
            if (std::find(ids.begin(), ids.end(), id) == ids.end()) {
                ids.push_back(id);
            }
        }
    }
    return ids;
}

//! 下見がその平面で最初に描いた輪郭。無ければ領域の外周。輪郭に垂直の向きはこれで解く
//! (下見の矢印と確定の向きを同じ輪郭から取る)。
[[nodiscard]] std::vector<kachakacha::v2::geometry::Vector3> OutlineShownOn(
    const std::vector<std::vector<kachakacha::v2::geometry::Vector3>>& shown,
    const kachakacha::v2::app::ProfileRegion& region, double limitMm)
{
    const auto& plane = region.plane;
    for (const auto& outline : shown) {
        if (!outline.empty() && std::all_of(outline.begin(), outline.end(),
                [&](const kachakacha::v2::geometry::Vector3& point) {
                    return std::abs(kachakacha::v2::geometry::Dot(point - plane.origin,
                               plane.normal)) <= limitMm;
                })) {
            return outline;
        }
    }
    return region.outer.sampled;
}

} // namespace

bool V2MainWindow::IsPartCommand(std::string_view id)
{
    return id == "part.extrude" || id == "part.thicken" || id == "part.thicken_to_plane"
        || id == "part.thickness_placement" || id == "part.surface_jig"
        || id == "part.from_wire_cage" || id == "part.boolean_add"
        || id == "part.boolean_cut" || id == "part.boolean_intersect";
}

void V2MainWindow::RunPartCommand(std::string_view id)
{
    if (id == "part.extrude") {
        RunExtrude();
        return;
    }
    if (id == "part.thicken") {
        RunThickenSurface();
        return;
    }
    if (id == "part.thicken_to_plane") {
        RunThickenSurfaceToPlane();
        return;
    }
    if (id == "part.surface_jig") {
        RunSurfaceJig();
        return;
    }
    if (id == "part.thickness_placement") {
        using kachakacha::v2::fabrication::ThicknessPlacement;
        // 外側 → 中央 → 内側 → 外側。次に厚みを付けるときに効く。
        thicknessPlacement_ = thicknessPlacement_ == ThicknessPlacement::Outside
            ? ThicknessPlacement::Centered
            : thicknessPlacement_ == ThicknessPlacement::Centered ? ThicknessPlacement::Inside
                                                                  : ThicknessPlacement::Outside;
        SetStatus(QStringLiteral("厚みの付け方: %1(次に面へ厚みを付けるときに効きます)")
                .arg(QString::fromUtf8(
                    kachakacha::v2::fabrication::ThicknessPlacementNameJa(thicknessPlacement_))));
        return;
    }
    if (id == "part.from_wire_cage") {
        RunWireCage();
        return;
    }
    // 足す・引く・交差は道具から始める(V2BooleanCommands.cpp)。ここへは来ない。
    RunBooleanTool(BooleanKindForCommand(id));
}

kachakacha::v2::app::ExtrudeFacts V2MainWindow::BuildExtrudeFacts(
    const std::vector<kachakacha::v2::modeling::ExtrudeProfile>& profiles) const
{
    kachakacha::v2::app::ExtrudeFacts facts;
    for (const auto& profile : profiles) {
        if (profile.closed) {
            ++facts.closedProfiles;
        } else {
            ++facts.openProfiles;
        }
    }
    for (const auto& id : viewport_->Selection().entityIds) {
        const auto* entity = session_->GetDocument().FindEntity(id);
        if (entity == nullptr) {
            continue;
        }
        if (entity->kind == kachakacha::v2::domain::EntityKind::Part) {
            ++facts.parts;
        } else if (entity->kind == kachakacha::v2::domain::EntityKind::WorkPlane) {
            ++facts.targetPlanes;
        }
    }
    return facts;
}

std::vector<ExtrudeTargetChoice> V2MainWindow::ExtrudeTargets() const
{
    // 「ある面まで」の相手。いまは作業平面を相手にできる。
    // 部品の1つの面はまだ選べないので、相手には出さない。
    // 出しておいて選べないと、選べるつもりで押して断られることになる。
    std::vector<ExtrudeTargetChoice> targets;
    for (const auto& entity : session_->GetDocument().Snapshot().entities) {
        if (entity.kind != kachakacha::v2::domain::EntityKind::WorkPlane) {
            continue;
        }
        targets.push_back(ExtrudeTargetChoice{entity.id,
            QString::fromStdString(entity.displayName.empty() ? std::string("作業平面")
                                                              : entity.displayName)});
    }
    return targets;
}

//! 押し出しの命令。窓を出す前に、まず画面で見せる。
//!
//! 「選ぶ → CADが読む → 下見 → 引くか打つ → Enter で確定」に揃える
//! (オーナー指示 2026-09-14 §2)。窓で全部決めてから作る道は、
//! 押す前に何ができるのか見えないので、初めての人には難しい。
void V2MainWindow::RunExtrude()
{
    if (HandleSurfaceExtrude(viewport_->ExtrudeHandleShown())) return;
    const auto opening = PlanExtrudeFromSelection();
    // 面を押すときは、押す面の縁を **その場限りの輪郭として** 取り出す。
    // 文書はまだ変えない。下見を出しただけで文書が変わってはいけない(R1 B2)。
    if (opening.kind == kachakacha::v2::app::ExtrudeInputKind::SolidAndFace
        && !viewport_->ExtrudeHandleShown()) {
        if (!PickFaceProfile()) {
            return;   // 理由はそちらで言っている。
        }
        facePushPull_ = true;
    }
    if (!opening.readyToPreview) {
        // 足りないものを言う。「不正な入力です」で終わらせない。
        SetStatus(QStringLiteral("押し出し\n%1").arg(ExtrudePlanTextJa()));
        return;
    }
    if (!viewport_->ExtrudeHandleShown()) {
        // まだ下見が出ていない。出して待つ。Enter で確定される。
        BeginExtrudePreview();
        return;
    }
    // すでに下見が出ている状態でもう一度押されたら、確定とみなす。
    ConfirmExtrude();
}

//! 足す・引くの相手の形。NewPart なら空の番号を返す。
//!
//! ここを渡していなかったので、立体に窓を開ける押し出しは一度も通っていなかった
//! (KER-E004 で断られていた)。面の押し引き(EX-02)を通したときに露見した。
std::optional<kachakacha::v2::modeling::KernelShapeHandle>
V2MainWindow::BooleanTargetShapeFor(const kachakacha::v2::app::ExtrudeChoice& choice,
    const kachakacha::v2::app::ExtrudePlan& plan)
{
    // ソリッドを作らないなら、足す・引く相手は要らない(オーナー指示)。
    if (!choice.makePart
        || choice.booleanMode == kachakacha::v2::modeling::ExtrudeBooleanMode::NewPart) {
        return kachakacha::v2::modeling::KernelShapeHandle{};
    }
    const auto found = partShapes_.find(plan.targetSolid.ToString());
    if (found == partShapes_.end()) {
        SetStatus(QStringLiteral("押し出し: 足す・引く相手の立体が見つかりません。"
                                 "加工する立体を選び直してください。"));
        return std::nullopt;
    }
    return found->second;
}

//! 決めごと(距離・向き・演算)を整える。やめたら値を返さない。
//!
//! ConfirmExtrude から切り出したのは、1関数100行の門を越えたためである。
//! 切る場所は「決める」と「作る」の境目にした。
std::optional<V2MainWindow::PreparedExtrudeChoice> V2MainWindow::PrepareExtrudeChoice(
    const kachakacha::v2::app::ExtrudePlan& plan,
    const std::vector<kachakacha::v2::modeling::ExtrudeProfile>& profiles)
{
    const auto facts = BuildExtrudeFacts(profiles);
    // いまの選択をどう読んだかを、決める前に見せる。
    SetStatus(QStringLiteral("押し出し\n%1").arg(ExtrudePlanTextJa()));
    kachakacha::v2::app::ExtrudeChoice choice = extrudeChoice_;
    // 向きも矢印が持っている値を使う。矢印・下見・確定を1か所から取る。
    // ここを作業平面の法線のままにすると、矢印は輪郭の平面へ向いているのに
    // 作る形だけ別の向きへ進む。別の平面に引いた輪郭では
    // 「この向きでは厚みが出ません」(EXT-007)で断られる。
    if (extrudeShelfShown_) {
        // 棚が出ているなら、そこに出ている向きの決め方がそのまま作る形になる。
        // 棚は7通りすべてを名前で出せるので、詳細の窓で選んだ向きも
        // 棚を通って戻ってくる(Codex P1-EXTRUDE-R4 B1、R5 B1、R6 B2)。
        choice.direction = extrudeDock_->DirectionMode();
        extrudeChoice_.direction = choice.direction;
    }
    // 向きの畳み込みは **ここではやらない。** 窓で選び直される前に畳むと、
    // 人が選んだ決め方が失われる(Codex P1-EXTRUDE-R6 B2)。
    // 畳むのは、窓の答えまで決まった後、作る形を作る直前だけである。
    // 距離は矢印が持っている値を使う。引いた結果と作る形を必ず一致させる。
    choice.distanceMm = viewport_->ExtrudeHandleShown()
        ? viewport_->ExtrudeHandleDistanceMm()
        : v2ui::ExtrudeInputDistance(*parameterDock_, *extrudeDock_, extrudeShelfShown_);
    choice.hasSelectedPart = facts.parts > 0;
    if (extrudeShelfShown_) {
        // 棚が出ているなら、そこに出ている値がそのまま作る形になる。
        // 範囲は 5 通り、逆側の距離と相手の面も棚から(指示書 P-02)。
        choice.reversed = extrudeDock_->Reversed();
        choice.extent = extrudeDock_->ExtentMode();
        choice.secondDistanceMm = extrudeDock_->SecondDistanceMm();
        if (kachakacha::v2::app::ExtentUsesTarget(choice.extent)) {
            extrudeDock_->ReadStop(choice);
        }
        if ((choice.direction == ExtrudeDirectionMode::CustomXYZ
                || choice.direction == ExtrudeDirectionMode::SelectedVector)) {
            choice.customDirection = extrudeDock_->CustomDirection();
            extrudeChoice_.customDirection = choice.customDirection;
        }
    }
    // 既定の操作を当てるのは **入力を最初に読んだときだけ** である(R1 B4)。
    // 確定のたびに当て直すと、棚で選んだ「足す/引く/新しい部品」が
    // 表示はそのままに、実行だけ別の演算になる。
    if (extrudeShelfShown_) {
        choice.booleanMode = extrudeDock_->BooleanMode();
        v2ui::ApplyExtrudeOutputs(choice, extrudeDock_->Outputs());
    } else if (plan.kind == kachakacha::v2::app::ExtrudeInputKind::SolidAndProfile) {
        choice.booleanMode = plan.defaultOperation;
    }
    // 面の押し引きは向きを面の法線へ畳む。覚えている決め方は退避しておく。
    const auto rememberedDirection = extrudeChoice_.direction;
    const auto rememberedCustom = extrudeChoice_.customDirection;
    if (facePushPull_ && !ApplyFacePushPull(choice)) {
        return std::nullopt;
    }
    // 決めごとを外から差し替える口。ふだんは空である。
    // 「詳細...」の窓はここを通らない。窓は決めたことを棚と矢印へ映して戻り、
    // 作るのは確定である(Codex P1-EXTRUDE-R7 B1)。ここを使うのは、
    // 画面を出さない自己試験だけになった。あれば従う。
    if (extrudeChooser_) {
        const auto answered = extrudeChooser_(choice, facts);
        if (!answered.has_value()) {
            SetStatus(QStringLiteral("押し出し: やめました。"));
            return std::nullopt;
        }
        choice = *answered;
    }
    const auto remembered = choice;
    // A face push/pull has already consumed the sign when deciding add/cut.
    if (!facePushPull_ && extrudeShelfShown_) {
        v2ui::ResolveSignedDistance(choice);
    }
    const auto checked = kachakacha::v2::app::ValidateExtrudeChoice(choice, facts);
    if (!checked.HasValue()) {
        ReportDiagnostics(checked.Diagnostics());
        return std::nullopt;
    }
    PreparedExtrudeChoice prepared;
    prepared.remembered = remembered;
    prepared.resolved = choice;
    if (facePushPull_) {
        // 面の押し引きが決めた向きは、その面だけのものである。覚えると、
        // 次にふつうの押し出しをしたとき、その面の法線を引きずる。
        prepared.remembered.direction = rememberedDirection;
        prepared.remembered.customDirection = rememberedCustom;
    } else if (choice.direction
        == kachakacha::v2::modeling::ExtrudeDirectionMode::ProfileNormal) {
        // 「輪郭に垂直」だけは、こちらとカーネルで当て方が違う。
        // こちらは下見に出している折れ線から当て、カーネルは輪郭そのものから
        // 当てるので、符号が食い違う余地が残る。**矢印で見えている向きを渡す。**
        // 残る5通りはこちらとカーネルの解き方が同じなので、畳まずに渡す。
        // 畳まなければ、向きが使えない値のときカーネルが理由を言える。
        prepared.resolved.direction
            = kachakacha::v2::modeling::ExtrudeDirectionMode::CustomXYZ;
        prepared.resolved.customDirection = ExtrudeDirectionForMode(
            choice.direction, choice.customDirection);
    }
    return prepared;
}

//! 出ている下見のとおりに作る。
void V2MainWindow::ConfirmExtrude()
{
    if (extrudeDock_->TargetPreviewPending()) {
        extrudeDock_->CancelTargetDelay();
        RefreshExtrudeFromDock();
        if (!extrudeDock_->CanConfirm()) return;
    }
    if (extrudeShelfShown_ && !extrudeDock_->DirectionReady()) {
        RefreshExtrudeFromDock(); return;
    }
    if (HandleSurfaceExtrude(true) || HandleTargetExtrude(true)) return;
    using kachakacha::v2::modeling::AnalyzeExtrudeRequest;
    using kachakacha::v2::modeling::ExtrudeRequest;

    // **下見を出した瞬間の写しから作る。選択を読み直さない**(オーナー指示 §9)。
    //
    // これまではここで `PlanExtrudeFromSelection()` を呼んでいた。
    // 下見を出したあとに選択が変わると、画面に出ているものと作られるものが
    // 別になる。「Previewに見えていない入力でCommitしない」を守れない。
    if (!extrudeSnapshot_.has_value()) {
        // 写しが無い = 下見を出していない。何が足りないかを言って終わる。
        SetStatus(QStringLiteral("押し出し\n%1").arg(ExtrudePlanTextJa()));
        return;
    }
    const auto plan = extrudeSnapshot_->plan;
    if (!plan.readyToPreview) {
        SetStatus(QStringLiteral("押し出し\n%1").arg(ExtrudePlanTextJa()));
        return;
    }
    // 輪郭も写しから取る。**読み取りが輪郭と決めたものだけ。** 選んだもの全部ではない。
    auto profiles = extrudeSnapshot_->profiles;
    if (profiles.empty()) {
        SetStatus(QStringLiteral("押し出し: 押す輪郭が取れませんでした。"
                                 "閉じた輪郭か、立体の平らな面を選んでください。"));
        return;
    }
    // 何を作るか、どこまで押すかを選ばせる。core は7通りの向きと5通りの終端を
    // 持っているのに、画面が1通りに固定していた。工程の案内はそれを前提に
    // 書いてあるので、案内と実物が食い違っていた。
    const auto preparedOrNone = PrepareExtrudeChoice(plan, profiles);
    if (!preparedOrNone.has_value()) {
        return;   // やめたか、断った。理由はそちらで言っている。
    }
    // 作る形はこちら。向きは解いてある。
    const kachakacha::v2::app::ExtrudeChoice choice = preparedOrNone->resolved;
    // 覚えるのはこちら。人が選んだ決め方のまま持つ。窓で「X方向」や
    // 「選んだ線の向き」を選んでも、次に棚と窓へそのまま出る
    // (Codex P1-EXTRUDE-R5 B1、R6 B2)。
    extrudeChoice_ = preparedOrNone->remembered;
    // 輪郭が違う平面にあるなら、平面ごとに別の押し出しにする。向きは平面ごとに解くので、
    // 解く前の決め方を渡す。
    auto byPlane = preparedOrNone->remembered;
    byPlane.distanceMm = choice.distanceMm;
    byPlane.reversed = choice.reversed;
    if (ConfirmExtrudeByPlanes(byPlane, plan)) {
        return;
    }
    std::optional<kachakacha::v2::modeling::WorkPlaneFrame> targetPlane;
    if (choice.targetEntityId.has_value()) {
        targetPlane = ExtrudeStopPlane(*choice.targetEntityId, ExtrudeDirectionNow(), choice.targetParameter);
    }
    std::vector<std::vector<CurveSegment>> startLoops = StartLoopsFor(choice, profiles);
    ExtrudeRequest request =
        RequestForChoice(choice, std::move(profiles), viewport_->WorkPlane(), targetPlane);

    const auto& tolerance = session_->GetDocument().Snapshot().settings.tolerance;
    // まず調べる。通らないものは作らせない。作らせてから断ると理由を言えない。
    const auto analysis = AnalyzeExtrudeRequest(request, tolerance);
    if (!analysis.HasValue()) {
        ReportDiagnostics(analysis.Diagnostics());
        return;
    }
    // 足す・引くには相手の形が要る。渡さないと KER-E004 で断られる。
    const auto booleanTarget = BooleanTargetShapeFor(choice, plan);
    if (!booleanTarget.has_value()) {
        return;   // 理由はそちらで言っている。
    }
    const auto built = V2Calculation::Call(nullptr, "押し出しを計算しています…",
        [](const auto&... values) { return kachakacha::v2::kernel::BuildExtrude(values...); }, request, analysis.Value(),
        tolerance, *booleanTarget);
    if (!built.HasValue()) {
        ReportDiagnostics(built.Diagnostics());
        return;
    }
    if (built.Value().parts.empty() && choice.makePart) {
        SetStatus(QStringLiteral("押し出し: 立体になりませんでした。"));
        return;
    }
    extrudeStartLoops_ = std::move(startLoops);
    CommitExtrude(choice, plan, analysis.Value(), built.Value());
    extrudeStartLoops_.clear();
}

//! 出来た形を文書へ入れる。**1回の操作は1回の取り消しで戻る**(R1 B3)。
//!
//! 面の縁のワイヤー、押し出しの Feature とその出力、足し引きの相手の非表示 ──
//! これらは1つの操作である。ばらばらに入れると、1回取り消しても
//! 元の立体が出てくるだけで加工後の立体が残る、という中途半端な形になる。
void V2MainWindow::CommitExtrude(const kachakacha::v2::app::ExtrudeChoice& choice,
    const kachakacha::v2::app::ExtrudePlan& plan,
    const kachakacha::v2::modeling::ExtrudeAnalysis& analysis,
    const kachakacha::v2::kernel::ExtrudeBuildResult& built)
{
    // Document adoption notifies selection listeners. It must not start a new
    // extrusion while this transaction is committing the already validated one.
    viewport_->HideExtrudeHandle();
    const bool kept = CommitExtrudeAtomically(choice, plan, analysis, built);
    ForgetFaceProfile();
    // Successful adoption already owns the validated native shapes. Rebuilding
    // every unrelated feature here is both redundant and very expensive.
    // A rolled-back transaction still requires a complete cache reconciliation.
    AdoptCurrentDocument();
    if (!kept) RebuildKernelShapes();
    else RefreshPartEdges();
    if (kept) EndExtrudePreview(true);
    if (!kept) {
        SetStatus(QStringLiteral("押し出し: 途中で作れなかったので、"
                                 "押す前の状態へ戻しました。"));
    }
}

//! 文書を変えるところだけ。ここを抜けた時点で、まとめは閉じているか戻っている。
//!
//! 呼ぶ側が必ず後始末(場面と覚えている形の作り直し)をするので、
//! ここでは早く抜けてよい。
bool V2MainWindow::CommitExtrudeAtomically(const kachakacha::v2::app::ExtrudeChoice& choice,
    const kachakacha::v2::app::ExtrudePlan& plan,
    const kachakacha::v2::modeling::ExtrudeAnalysis& analysis,
    const kachakacha::v2::kernel::ExtrudeBuildResult& built)
{
    // まとめの係。`Commit()` を呼ばずに抜けたら、始める前へ戻り履歴も増えない。
    // 「一度入れてから取り消す」方式だと、押す前にやっていた別の操作を
    // 取り消してしまう(Codex P1-EXTRUDE-R2 B1)。
    kachakacha::v2::document::Document::Transaction transaction(session_->GetDocument(),
        "押し出し");
    std::vector<kachakacha::v2::base::EntityId> faceWires;
    if (facePushPull_ && !CommitFaceProfileWires(faceWires)) {
        // 途中で入らなかった。まとめごと無かったことにする。外周だけ残さない。
        return false;
    }
    kachakacha::v2::domain::ExtrudeDefinition definition;
    // 面の押し引きは、いま作った縁のワイヤーが押し出しの元になる。
    // 記録する輪郭も、読み取りが輪郭と決めたものだけ。選択を読み直さない。
    // 読み直すと、足す・引くの相手の立体まで輪郭として記録され、
    // 開き直したときに違うものを押そうとする。
    definition.profiles = facePushPull_ ? faceWires : plan.profiles;
    if (!facePushPull_) definition.profileSeeds = kachakacha::v2::app::SelectedProfileSeeds(viewport_->Selection());
    // 向きは実際に押した向きを持つ。作業平面の法線を書き写すと、
    // 別の向きで押したときに、開き直すと違う向きへ押されてしまう。
    definition.direction = analysis.direction;
    definition.distance.value = choice.distanceMm;
    definition.distance.kind = kachakacha::v2::geometry::QuantityKind::Length;
    definition.extentMode = static_cast<int>(choice.extent);
    definition.secondDistanceMm = choice.secondDistanceMm;
    StoreExtrudeReference(definition, choice);
    definition.booleanMode = static_cast<int>(choice.booleanMode);
    // 足す・引くの相手は「加工する立体」である。開き直したときも同じ相手へ当てる。
    // **ソリッドを作らないなら、足す・引くは起きない**(オーナー指示)。
    // 起きない演算で相手を隠すと、押していない立体が画面から消える。
    const bool boolean = choice.makePart
        && choice.booleanMode != kachakacha::v2::modeling::ExtrudeBooleanMode::NewPart;
    if (boolean && !plan.targetSolid.IsNil()) {
        definition.targets.push_back(plan.targetSolid);
    } else if (definition.extentTarget.has_value()) {
        // 「ある面まで」の相手(作業平面)。足し引きの相手とは別物である。
        definition.targets.push_back(*choice.targetEntityId);
    }
    std::vector<CurveSegment> edges;
    for (const auto& wire : built.endProfileWires) {
        edges.insert(edges.end(), wire.begin(), wire.end());
    }
    for (const auto& wire : built.sideBoundaryWires) {
        edges.insert(edges.end(), wire.begin(), wire.end());
    }
    // 押し出しが何に依っているかを明示して渡す。画面の選択を読み直させない。
    // 読み直すと、記録が指す番号と依存の番号が食い違い、
    // 元を編集しても作り直されない(R2 B2)。
    std::vector<kachakacha::v2::base::EntityId> inputs = definition.profiles;
    if (boolean && !plan.targetSolid.IsNil()) {
        inputs.push_back(plan.targetSolid);
    }
    if (definition.extentTarget.has_value()) inputs.push_back(*definition.extentTarget);
    if (!AdoptExtrudeResult(choice, definition, built, edges, inputs)) {
        return false;   // まとめごと無かったことにする。途中の形を残さない。
    }
    // 使い切った元の立体は隠す。出したままだと加工前と加工後が2つ並んで見える。
    // 消さないのは、作り方をたどれなくしないためである(足し引きと同じ扱い)。
    if (boolean && !plan.targetSolid.IsNil()) {
        const auto hidden = session_->GetDocument().Run(
            kachakacha::v2::document::SetVisibilityCommand({plan.targetSolid},
                kachakacha::v2::domain::Visibility::Hidden));
        if (!hidden.committed) {
            ReportDiagnostics(hidden.diagnostics);
            return false;
        }
    }
    return transaction.Commit();
}

//! 違う平面の輪郭を、平面ごとに別の押し出しにする(入力の数: 押し出しの輪郭は何個でも)。
//!
//! 1 回の押し出しは 1 つの平面の輪郭だけを押す(輪郭の平面が向きと厚みを決める)。人の側は
//! 違う平面の輪郭をまとめて選んでよい。平面ごとに調べて作り、1 回の元に戻すで全部消える。
//! 足す・引くは、前の平面の結果を次の平面の相手にしてつなぐ。1 つでも作れなければ全部やめる。
bool V2MainWindow::ConfirmExtrudeByPlanes(const kachakacha::v2::app::ExtrudeChoice& choice,
    const kachakacha::v2::app::ExtrudePlan& plan)
{
    const auto& tolerance = session_->GetDocument().Snapshot().settings.tolerance;
    const double limit = std::max(tolerance.modelLinearMm * 10.0, 1.0e-5);   // EXT-001 と同じ幅
    auto regions =
        kachakacha::v2::app::DetectProfileRegions(session_->Scene(), plan.profiles, tolerance);
    kachakacha::v2::app::FilterProfileRegions(regions,
        kachakacha::v2::app::SelectedProfileSeeds(viewport_->Selection()), limit);
    const auto groups = kachakacha::v2::app::GroupProfileRegionsByPlane(regions, limit);
    if (facePushPull_ || groups.size() < 2) {
        return false;
    }
    const bool boolean = choice.makePart
        && choice.booleanMode != kachakacha::v2::modeling::ExtrudeBooleanMode::NewPart;
    auto target = BooleanTargetShapeFor(choice, plan);
    if (!target.has_value()) {
        return true;   // 理由はそちらで言っている。
    }
    std::optional<kachakacha::v2::modeling::WorkPlaneFrame> targetPlane;
    if (choice.targetEntityId.has_value()) {
        targetPlane = ExtrudeStopPlane(*choice.targetEntityId, ExtrudeDirectionNow(), choice.targetParameter);
    }
    std::vector<ExtrudePiece> pieces;
    for (const auto& group : groups) {
        ExtrudePiece piece;
        piece.ids = GroupEntityIds(regions, group);
        piece.choice = choice;
        // 輪郭に垂直は平面ごとに解く。下見がその平面で最初に描いた輪郭で解く(矢印と同じ向き)。
        if (choice.direction == ExtrudeDirectionMode::ProfileNormal) {
            const auto outline = OutlineShownOn(extrudeOutlines_, regions[group.front()], limit);
            piece.choice.direction = ExtrudeDirectionMode::CustomXYZ;
            piece.choice.customDirection =
                ExtrudeDirectionForMode(choice.direction, choice.customDirection, &outline);
        }
        auto profiles = ExtrudeProfilesFor(piece.ids, kachakacha::v2::app::SelectedProfileSeeds(viewport_->Selection()));
        piece.startLoops = StartLoopsFor(piece.choice, profiles);
        const auto request = RequestForChoice(piece.choice, std::move(profiles),
            viewport_->WorkPlane(), targetPlane);
        const auto analysis = kachakacha::v2::modeling::AnalyzeExtrudeRequest(request, tolerance);
        const auto built = analysis.HasValue()
            ? V2Calculation::Call(nullptr, "押し出しを計算しています…",
        [](const auto&... values) { return kachakacha::v2::kernel::BuildExtrude(values...); }, request, analysis.Value(), tolerance, *target)
            : kachakacha::v2::base::Result<kachakacha::v2::kernel::ExtrudeBuildResult>::Failure(
                  analysis.Diagnostics());
        if (!built.HasValue()) {
            ReportDiagnostics(built.Diagnostics());
            return true;
        }
        if (choice.makePart && (built.Value().parts.empty()
                || (boolean && built.Value().parts.size() != 1))) {
            // 足す・引くの結果が分かれると、次の平面の相手が決まらない。黙って 1 つを選ばない。
            SetStatus(QStringLiteral("押し出し: 平面ごとに押すと、途中の形が %1 個になりました。"
                                     "続きの平面を当てる相手が決まらないので作りません。"
                                     "平面ごとに分けて押してください。")
                    .arg(static_cast<int>(built.Value().parts.size())));
            return true;
        }
        if (boolean) {
            target = built.Value().parts.front().handle;   // 次の平面は、この結果を相手にする
        }
        piece.analysis = analysis.Value();
        piece.built = built.Value();
        pieces.push_back(std::move(piece));
    }
    // 文書へ。平面の数だけの押し出しを 1 回のまとめにする(1 回の元に戻すで全部消える)。
    bool kept = true;
    std::size_t parts = 0;
    {
        kachakacha::v2::document::Document::Transaction transaction(session_->GetDocument(),
            "押し出し(平面ごと)");
        EntityId previous = plan.targetSolid;
        for (const ExtrudePiece& piece : pieces) {
            auto piecePlan = plan;
            piecePlan.profiles = piece.ids;
            piecePlan.targetSolid = boolean ? previous : plan.targetSolid;
            extrudeStartLoops_ = piece.startLoops;
            kept = CommitExtrudeAtomically(piece.choice, piecePlan, piece.analysis, piece.built)
                && (!boolean || !adoptedExtrudeParts_.empty());
            if (!kept) {
                break;
            }
            parts += adoptedExtrudeParts_.size();
            previous = boolean ? adoptedExtrudeParts_.front() : previous;
        }
        kept = kept && transaction.Commit();
    }
    extrudeStartLoops_.clear();
    AdoptCurrentDocument();
    RebuildKernelShapes();
    if (kept) EndExtrudePreview(true);
    SetStatus(!kept ? QStringLiteral("押し出し: 途中で作れなかったので、押す前の状態へ戻しました。")
            : QStringLiteral("押し出し: 違う平面の輪郭を、平面 %1 組に分けて押し出しました(%2)。"
                             "1 回の元に戻すで全部消えます。")
                  .arg(static_cast<int>(pieces.size()))
                  .arg(boolean ? QStringLiteral("順に足し引き")
                               : QStringLiteral("部品 %1 個").arg(static_cast<int>(parts))));
    return true;
}

//! 抱えている面の縁を、押し出しの輪郭にする。文書へは入れない。
std::vector<kachakacha::v2::modeling::ExtrudeProfile> V2MainWindow::FaceProfilesNow() const
{
    std::vector<kachakacha::v2::modeling::ExtrudeProfile> profiles;
    const auto& tolerance = session_->GetDocument().Snapshot().settings.tolerance;
    for (const auto& loop : faceProfileLoops_) {
        kachakacha::v2::modeling::ExtrudeProfile profile;
        profile.segments = loop;
        profile.closed = kachakacha::v2::geometry::SegmentsFormClosedLoop(loop, tolerance);
        profiles.push_back(std::move(profile));
    }
    return profiles;
}

bool V2MainWindow::AdoptExtrudeResult(const kachakacha::v2::app::ExtrudeChoice& choice,
    const kachakacha::v2::domain::ExtrudeDefinition& definition,
    const kachakacha::v2::kernel::ExtrudeBuildResult& built,
    const std::vector<CurveSegment>& edges,
    const std::vector<kachakacha::v2::base::EntityId>& inputs)
{
    // 出来た立体を全部残す。先頭の1つだけを覚えていたので、
    // 穴あきの輪郭などで2つ以上出来たときに、残りが消えていた。
    //
    // ただし「ワイヤーだけ作る」と言われたら、立体は作らない。
    // カーネルは outputs によらず内部で立体を作るので、
    // 返ってきたからといって文書へ入れてはいけない。
    kachakacha::v2::base::EntityId partId;
    adoptedExtrudeParts_.clear();
    const std::size_t partCount = choice.makePart ? built.parts.size() : 0;
    // 新しい部品を N 個作るなら、部品ごとに自分の輪郭だけを持たせる。全部を持たせると、
    // 開き直したときにどれがどの輪郭か分からず、1 つの輪郭を消すと全部が作り直せなくなる。
    const bool newParts = !facePushPull_
        && choice.booleanMode == kachakacha::v2::modeling::ExtrudeBooleanMode::NewPart;
    const auto perPart = newParts
        ? ProfilesPerPart(definition.profiles, partCount, session_->GetDocument(), session_->Scene(),
              session_->GetDocument().Snapshot().settings.tolerance, definition.profileSeeds)
        : std::vector<kachakacha::v2::app::ProfileRegion>{};
    for (std::size_t index = 0; index < partCount; ++index) {
        if (extrudeSnapshot_) {
            const auto mesh = extrudeSnapshot_->nativePreviewMeshes.find(built.parts[index].handle.value);
            if (mesh != extrudeSnapshot_->nativePreviewMeshes.end()) shapeMeshes_[mesh->first] = mesh->second;
        }
        auto copy = definition;
        std::vector<EntityId> partInputs = inputs;
        if (perPart.size() == partCount) {
            copy = DefinitionForRegion(std::move(copy), perPart[index], perPart);
            partInputs = copy.profiles;
            if (definition.extentTarget.has_value()) partInputs.push_back(*definition.extentTarget);
        }
        const std::string label = built.parts.size() > 1
            ? "押し出し " + std::to_string(index + 1)
            : std::string("押し出し");
        const auto made = AddPartFeature(kachakacha::v2::domain::FeatureType::Extrude,
            std::move(copy), built.parts[index].handle,
            index == 0 ? edges : std::vector<CurveSegment>{}, label.c_str(), partInputs);
        if (made.IsNil()) {
            return false;   // 1つでも入らなければ、全体を無かったことにする。
        }
        adoptedExtrudeParts_.push_back(made);
        if (built.endProfileWires.size() == partCount)
            partFlatBoundary_[made.ToString()] = built.endProfileWires[index];
        if (index == 0) {
            partId = made;
        }
    }
    // 型紙にするときは「平らな1枚」が要る。押し出しの端の輪郭がそれである。
    // 立体の辺を全部渡すと、厚みのぶんだけ平面から外れて FAB-P004 で断られる。
    if (!partId.IsNil() && !built.endProfileWires.empty()) {
        partFlatBoundary_[partId.ToString()] = built.endProfileWires.front();
    }
    // 頼まれたワイヤーは、画面に出すだけの辺ではなく **文書のワイヤー** にする。
    // 辺のままだと、選ぶことも、次の押し出しの輪郭にすることもできない。
    int wires = 0;
    v2ui::BoundaryLinks boundaries;
    // 開始側の輪郭。**押す前の輪郭を写した、新しいワイヤーである。**
    // 元のワイヤーを作り変えて代用しない(オーナー指示)。
    if (choice.makeStartProfileWire) {
        for (const auto& loop : built.startProfileWires.empty() ? extrudeStartLoops_ : built.startProfileWires) {
            if (!boundaries.Add(AddPlainWire(loop, "押し出し元の輪郭"))) {
                return false;
            }
            ++wires;
        }
    }
    if (choice.makeEndProfileWire) {
        for (const auto& wire : built.endProfileWires) {
            if (!boundaries.Add(AddPlainWire(wire, "押し出し先の輪郭"))) {
                return false;
            }
            ++wires;
        }
    }
    if (choice.makeSideBoundaryWires) {
        for (const auto& wire : built.sideBoundaryWires) {
            if (!boundaries.Add(AddPlainWire(wire, "側面の境界"))) {
                return false;
            }
            ++wires;
        }
    }
    // A split result can have shared input loops, and the flat wire arrays do
    // not identify their individual owners. Never associate those by order.
    if(partCount==1&&!boundaries.Attach(session_->GetDocument(),partId))return false;
    const auto extentText = ExtrudeExtentText(choice);
    // 作り終えたら下見と矢印を片付ける。残すと、もう作られない形が画面に残る。
    EndExtrudePreview();
    if (partCount == 0) {
        SetStatus(QStringLiteral("押し出し: ワイヤーを %1 本作りました(立体は作っていません)。")
                .arg(wires));
        return true;
    }
    SetStatus(QStringLiteral("押し出し（%1）で部品を %2 個"
                             "、ワイヤーを %3 本作りました(体積 %4 mm3)。")
            .arg(extentText)
            .arg(static_cast<int>(partCount))
            .arg(wires)
            .arg(built.totalVolumeMm3));
    return true;
}

void V2MainWindow::RunWireCage()
{
    using kachakacha::v2::modeling::AnalyzeWireCage;
    using kachakacha::v2::modeling::CageEdgeInput;
    using kachakacha::v2::modeling::PlanWireCageParts;

    const auto& selection = viewport_->Selection();
    std::vector<CageEdgeInput> inputs;
    for (const auto& curve : session_->Scene().curves) {
        if (!kachakacha::v2::app::IsSelected(selection, curve.entityId)) {
            continue;
        }
        inputs.push_back(CageEdgeInput{curve.entityId, curve.segmentId, curve.segment});
    }
    if (inputs.size() < 3) {
        SetStatus(QStringLiteral(
            "ワイヤー群から部品: 閉じたかごになる線を3本以上選んでください。"));
        return;
    }
    const auto& tolerance = session_->GetDocument().Snapshot().settings.tolerance;
    // まず調べる。閉じていないかごは、ここで断る。
    const auto analysis = AnalyzeWireCage(inputs, tolerance);
    if (!analysis.HasValue()) {
        ReportDiagnostics(analysis.Diagnostics());
        return;
    }
    // 出来たシェルを全部部品にする。1シェル=1部品。まとめない。
    std::vector<std::size_t> shells;
    for (std::size_t index = 0; index < analysis.Value().shells.size(); ++index) {
        shells.push_back(index);
    }
    const auto planned = PlanWireCageParts(analysis.Value(), shells);
    if (!planned.HasValue()) {
        ReportDiagnostics(planned.Diagnostics());
        return;
    }
    const auto built = V2Calculation::Call(nullptr, "輪郭から立体を計算しています…",
        [](const auto&... values) { return kachakacha::v2::kernel::BuildWireCageParts(values...); }, inputs, analysis.Value(),
        planned.Value(), tolerance);
    if (!built.HasValue()) {
        ReportDiagnostics(built.Diagnostics());
        return;
    }
    if (built.Value().empty()) {
        SetStatus(QStringLiteral("ワイヤー群から部品: 立体になりませんでした。"));
        return;
    }
    // 1 シェル = 1 部品。部品ごとに、そのシェルを囲む線だけを記録する(先頭だけを部品にして
    // 「N 個作りました」と言っていた)。N 個を 1 回の元に戻すで消せるようにまとめる。
    kachakacha::v2::document::Document::Transaction transaction(session_->GetDocument(),
        "かごから部品");
    const std::size_t count = std::min(built.Value().size(), planned.Value().size());
    for (std::size_t index = 0; index < count; ++index) {
        const auto& shell = analysis.Value().shells[planned.Value()[index].shellIndex];
        kachakacha::v2::domain::CreatePartFromWireCageDefinition definition;
        definition.wires = kachakacha::v2::modeling::WireCageShellWires(inputs, shell);
        std::vector<CurveSegment> edges;
        for (const auto& input : inputs) {
            if (std::find(definition.wires.begin(), definition.wires.end(), input.entityId)
                != definition.wires.end()) {
                edges.push_back(input.segment);
            }
        }
        const auto wires = definition.wires;
        const std::string label = count > 1 ? "かごから部品 " + std::to_string(index + 1)
                                            : std::string("かごから部品");
        if (AddPartFeature(kachakacha::v2::domain::FeatureType::CreatePartFromWireCage,
                std::move(definition), built.Value()[index].handle, edges, label.c_str(), wires)
                .IsNil()) {
            return;   // 1 つでも入らなければ、まとめごと無かったことにする。
        }
    }
    if (!transaction.Commit()) {
        return;
    }
    SetStatus(QStringLiteral("ワイヤー群から部品: %1個の部品を作りました(1 回の元に戻すで消えます)。")
            .arg(static_cast<int>(count)));
}

// 足す・引く(RunBoolean)は V2BooleanCommands.cpp の道具へ移した(引継ぎ 2026-09-17 の 4)。

kachakacha::v2::base::EntityId V2MainWindow::AddPartFeature(
    kachakacha::v2::domain::FeatureType type,
    kachakacha::v2::domain::FeatureDefinition definition,
    kachakacha::v2::modeling::KernelShapeHandle handle,
    const std::vector<kachakacha::v2::geometry::CurveSegment>& edges,
    const char* labelJa, const std::vector<kachakacha::v2::base::EntityId>& inputs,
    PartSceneUpdate sceneUpdate)
{
    using kachakacha::v2::document::AddFeatureCommand;
    using kachakacha::v2::domain::Entity;
    using kachakacha::v2::domain::EntityKind;
    using kachakacha::v2::domain::Feature;
    using kachakacha::v2::domain::FeatureOutput;

    Feature feature;
    feature.id = ids_->NextTyped<kachakacha::v2::base::IdKind::Feature>();
    feature.type = type;
    feature.displayName = labelJa;
    // 何に依っているかは **呼ぶ側が渡す。** 画面の選択を読み直すと、
    // 記録が指す番号と依存の番号が食い違い、元を編集しても作り直されない(R2 B2)。
    feature.inputEntityIds = inputs.empty() ? viewport_->Selection().entityIds : inputs;
    feature.definition = std::move(definition);

    Entity entity;
    entity.id = ids_->NextTyped<kachakacha::v2::base::IdKind::Entity>();
    entity.kind = EntityKind::Part;
    // 同じ名前を並べない(「押し出し」「押し出し 2」)。欄と一覧で見分けるため。
    entity.displayName = kachakacha::v2::app::UniqueDisplayName(
        session_->GetDocument().Snapshot(), EntityKind::Part, labelJa);
    entity.createdBy = feature.id;
    feature.outputs.push_back(FeatureOutput{"part", entity.id, EntityKind::Part});

    const auto added = session_->GetDocument().Run(
        AddFeatureCommand(feature, {entity}, labelJa));
    if (!added.committed) {
        ReportDiagnostics(added.diagnostics);
        return kachakacha::v2::base::EntityId{};
    }
    // 形そのものは文書に持たない。持つと入力と食い違う。
    // 出来た形の handle と、見せるための辺だけを画面側で覚えておく。
    partShapes_[entity.id.ToString()] = handle;
    partEdges_[entity.id.ToString()] = edges;
    if (sceneUpdate == PartSceneUpdate::Immediately) {
        AdoptCurrentDocument();
        RefreshPartEdges();
    }
    return entity.id;
}

void V2MainWindow::RefreshPartEdges()
{
    // 部品の辺を場面へ足す。立体そのものはまだ描かないので、輪郭で見せる。
    // 描いていないものを「描いた」と言わないため、辺は補助線として出す。
    const auto& previous=session_->Scene();
    std::map<EntityId,std::vector<const SnapCurve*>> previousCurves;
    for(const auto& curve:previous.curves)previousCurves[curve.entityId].push_back(&curve);
    const auto& snapshot=session_->GetDocument().Snapshot();
    auto scene=kachakacha::v2::app::RebuildSceneKeepingView(previous,snapshot,*ids_);
    std::map<EntityId,const kachakacha::v2::domain::Entity*> entities;
    for(const auto& entity:snapshot.entities)entities.emplace(entity.id,&entity);
    std::map<kachakacha::v2::base::FeatureId,const kachakacha::v2::domain::Feature*> features;
    for(const auto& feature:snapshot.features)features.emplace(feature.id,&feature);
    const auto same=[](const CurveSegment& a,const CurveSegment& b){return a.Kind()==b.Kind()
        &&a.ControlPoints()==b.ControlPoints()&&a.Center()==b.Center()&&a.Normal()==b.Normal()
        &&a.ReferenceDirection()==b.ReferenceDirection()&&a.Radius()==b.Radius()
        &&a.StartAngleRad()==b.StartAngleRad()&&a.SweepAngleRad()==b.SweepAngleRad();};
    const auto append = [&](const std::map<std::string,
                             std::vector<CurveSegment>>& edges) {
        for (const auto& entry : edges) {
            const auto id = kachakacha::v2::base::EntityId::Parse(entry.first);
            if (!id.has_value()) {
                continue;
            }
            const auto found=entities.find(*id);
            const auto* entity=found==entities.end()?nullptr:found->second;
            const auto featureAt=entity?features.find(entity->createdBy):features.end();
            const auto* feature=featureAt==features.end()?nullptr:featureAt->second;
            if(!entity||!feature||!feature->enabled||!kachakacha::v2::app::EntityEffectivelyVisible(snapshot,*entity)
                ||(entity->kind!=kachakacha::v2::domain::EntityKind::Part
                    &&entity->kind!=kachakacha::v2::domain::EntityKind::GuideSurface))continue;
            const auto& old=previousCurves[*id];
            std::size_t index=0;
            for (const auto& segment : entry.second) {
                const auto segmentId=index<old.size()&&same(old[index]->segment,segment)?old[index]->segmentId
                    :ids_->NextTyped<kachakacha::v2::base::IdKind::Segment>();++index;
                scene.curves.push_back(kachakacha::v2::modeling::SnapCurve{*id,
                    segmentId, segment,
                    false});
            }
        }
    };
    append(partEdges_);
    // 形状ガイドの境界も同じように出す。出さないと、作ったのに何も見えない。
    append(guideEdges_);
    V2FaceActions::AppendDrawingSupportEdges(*this, scene);
    session_->SetScene(std::move(scene));
    viewport_->update();
}

std::vector<kachakacha::v2::modeling::ExtrudeProfile> V2MainWindow::ExtrudeProfilesFor(
    const std::vector<kachakacha::v2::base::EntityId>& entityIds,
    const std::vector<kachakacha::v2::geometry::Vector3>& seeds) const
{
    // 押し出しと、開き直しの作り直しで、同じ輪郭の作り方を通す。
    // 道を分けると、開いたときだけ違う形が出来る。
    kachakacha::v2::modeling::SnapScene scene;
    // 表示を消した元輪郭も履歴の入力として有効。表示用 Scene だけでは
    // 保存後に非表示のワイヤから作った押し出しが消えてしまう。
    for (const auto& id : entityIds) {
        if(std::any_of(scene.curves.begin(),scene.curves.end(),[&](const auto& c){return c.entityId==id;}))continue;
        auto curves=v2ui::SourceWireCurves(session_->GetDocument(),session_->Scene(),id);
        scene.curves.insert(scene.curves.end(),curves.begin(),curves.end());
    }
    return ProfilesOfImpl(entityIds, scene,
        session_->GetDocument().Snapshot().settings.tolerance, seeds);
}

void V2MainWindow::SetExtrudeChooser(
    std::function<std::optional<kachakacha::v2::app::ExtrudeChoice>(
        const kachakacha::v2::app::ExtrudeChoice&,
        const kachakacha::v2::app::ExtrudeFacts&)>
        chooser)
{
    extrudeChooser_ = std::move(chooser);
}

std::optional<kachakacha::v2::modeling::WorkPlaneFrame> V2MainWindow::WorkPlaneFrameOf(
    const kachakacha::v2::base::EntityId& entityId) const
{
    const auto* entity = session_->GetDocument().FindEntity(entityId);
    if (entity == nullptr) {
        return std::nullopt;
    }
    const auto* feature = session_->GetDocument().FindFeature(entity->createdBy);
    if (feature == nullptr) {
        return std::nullopt;
    }
    const auto* definition =
        std::get_if<kachakacha::v2::domain::CreateWorkPlaneDefinition>(
            &feature->definition);
    if (definition == nullptr) {
        return std::nullopt;
    }
    kachakacha::v2::modeling::WorkPlaneFrame frame;
    frame.origin = definition->origin;
    frame.normal = definition->normal;
    frame.uAxis = definition->uDirection;
    frame.vAxis = Cross(definition->normal, definition->uDirection);
    return frame;
}

void V2MainWindow::RunThickenSurface(double thicknessOverrideMm)
{
    using kachakacha::v2::fabrication::ThicknessPlacement;

    // 面に厚みを付けて立体にする。オーナーの手順の「面を各種距離でソリッド化する」。
    // ここが無かったので、断面から面までは作れるのに、その面から立体へ戻れなかった。
    std::vector<kachakacha::v2::base::EntityId> surfaces;
    for (const auto& id : viewport_->Selection().entityIds) {
        const auto* entity = session_->GetDocument().FindEntity(id);
        if (entity != nullptr
            && entity->kind == kachakacha::v2::domain::EntityKind::GuideSurface) {
            surfaces.push_back(id);
        }
    }
    if (surfaces.empty()) {
        SetStatus(QStringLiteral("面に厚みを付ける: 先に形状ガイドの面を選んでください。"));
        return;
    }
    const double thickness = thicknessOverrideMm > 0 ? thicknessOverrideMm : ExtrudeDistanceMm();
    auto* generation = thicknessOverrideMm > 0.
        ? v2ui::GenerationThickness::Active(this) : nullptr;
    const ThicknessPlacement placement = generation ? generation->Side(thicknessPlacement_) : thicknessPlacement_;
    const bool correct = generation && generation->Correct();
    using SideMethod = kachakacha::v2::domain::ThickenSideMethod;
    const auto sideMethod = generation && generation->RuledBand() ? SideMethod::RuledV1 : SideMethod::Legacy;
    const auto& tolerance = session_->GetDocument().Snapshot().settings.tolerance;
    int made = 0;
    for (const auto& id : surfaces) {
        const auto found = guideShapes_.find(id.ToString());
        if (found == guideShapes_.end()) {
            SetStatus(QStringLiteral("面に厚みを付ける: 選んだ面の形がまだありません。"));
            return;
        }
        const auto built = V2Calculation::Call(nullptr, "厚みを計算しています…",
        [](const auto&... values) { return kachakacha::v2::kernel::ThickenSurface(values...); }, found->second,
            thickness, placement, tolerance, correct, sideMethod);
        if (!built.HasValue()) {
            ReportDiagnostics(built.Diagnostics());
            return;
        }
        // 作り方は押し出しとは別の枠で持つ。入力が面であって輪郭ではないので、
        // 押し出しの作り直しの道を通すと「輪郭が無い」と言われて作り直せない。
        kachakacha::v2::domain::ThickenSurfaceDefinition definition;
        definition.surface = id;
        definition.thickness.value = thickness;
        definition.thickness.kind = kachakacha::v2::geometry::QuantityKind::Length;
        definition.placement = static_cast<int>(placement);
        definition.correctOpposite = correct;
        definition.sideMethod = sideMethod;
        if (generation) generation->Record(built.Value());
        const auto partId = AddPartFeature(
            kachakacha::v2::domain::FeatureType::ThickenSurface, std::move(definition),
            built.Value().handle, built.Value().edges, "面に厚み");
        if (partId.IsNil()) {
            return;
        }
        ++made;
    }
    SetStatus(QStringLiteral("面に厚みを付ける: %1枚の面から厚み %2 mm(%3)の部品を作りました。")
            .arg(made)
            .arg(thickness)
            .arg(QString::fromUtf8(kachakacha::v2::fabrication::ThicknessPlacementNameJa(placement))));
}

kachakacha::v2::base::EntityId V2MainWindow::JigContactSurface(
    kachakacha::v2::base::EntityId sourceId, const kachakacha::v2::app::SurfaceJigPlan& plan)
{
    if (!plan.NeedsOffsetSurface()) {
        return sourceId;   // すき間 0。元の面にぴったり当てる。
    }
    // すき間だけ離した面。作り方は「離した面」なので、元の面を直せば治具も付いてくる。
    kachakacha::v2::modeling::GuideTable table;
    table.method = kachakacha::v2::modeling::GuideSurfaceMethod::OffsetGuide;
    table.offsetDistanceMm = plan.offsetDistanceMm;
    const auto* entity = session_->GetDocument().FindEntity(sourceId);
    const auto added = kachakacha::v2::modeling::AddSourceSurfaceRow(table, sourceId,
        entity != nullptr ? entity->displayName : std::string("面"));
    if (!added.HasValue()) {
        ReportDiagnostics(added.Diagnostics());
        return kachakacha::v2::base::EntityId{};
    }
    const auto built = BuildSurfaceFromTable(added.Value(), true);
    if (!built.has_value()) {
        return kachakacha::v2::base::EntityId{};
    }
    return AdoptGuideSurface(added.Value(), *built, {sourceId}, "治具の当たり面");
}

bool V2MainWindow::AddJigSolid(kachakacha::v2::base::EntityId contactId,
    const kachakacha::v2::app::SurfaceJigPlan& plan)
{
    const auto found = guideShapes_.find(contactId.ToString());
    if (found == guideShapes_.end()) {
        SetStatus(QStringLiteral("治具: 当たり面の形がまだありません。"));
        return false;
    }
    const auto& tolerance = session_->GetDocument().Snapshot().settings.tolerance;
    const auto solid = V2Calculation::Call(nullptr, "厚みを計算しています…",
        [](const auto&... values) { return kachakacha::v2::kernel::ThickenSurface(values...); }, found->second,
        plan.thicknessMm, plan.placement, tolerance);
    if (!solid.HasValue()) {
        ReportDiagnostics(solid.Diagnostics());
        return false;
    }
    kachakacha::v2::domain::ThickenSurfaceDefinition definition;
    definition.surface = contactId;
    definition.thickness.value = plan.thicknessMm;
    definition.thickness.kind = kachakacha::v2::geometry::QuantityKind::Length;
    definition.placement = static_cast<int>(plan.placement);
    const auto* output=findChild<QComboBox*>("jigOutput");
    const auto mode=output?static_cast<kachakacha::v2::app::SolidOutputMode>(output->currentIndex())
        : kachakacha::v2::app::SolidOutputMode::SolidOnly;
    v2ui::BoundaryLinks boundaries;
    if(kachakacha::v2::app::IncludesWires(mode)) {
        const auto wires=V2GeneratedShapeBoundaries(solid.Value().handle,tolerance.modelLinearMm);
        if(!wires.HasValue()){ReportDiagnostics(wires.Diagnostics());kachakacha::v2::kernel::ReleaseShape(solid.Value().handle);return false;}
        if(!wires.Diagnostics().empty())ReportDiagnostics(wires.Diagnostics());
        for(const auto& wire:wires.Value())if(!boundaries.Add(AddPlainWire(wire,"治具の境界"))) {
            kachakacha::v2::kernel::ReleaseShape(solid.Value().handle);return false;
        }
    }
    if(kachakacha::v2::app::IncludesSolid(mode)) {
        const auto part=AddPartFeature(kachakacha::v2::domain::FeatureType::ThickenSurface,
            std::move(definition),solid.Value().handle,solid.Value().edges,"治具");
        return !part.IsNil()&&boundaries.Attach(session_->GetDocument(),part);
    }
    kachakacha::v2::kernel::ReleaseShape(solid.Value().handle);return true;
}

void V2MainWindow::RunSurfaceJig()
{
    // 治具(V1 の body_surface_jig)。専用の立体は作らず、V2 の二手で同じものを出す:
    // 「離した面」で接触面を作り、その面に厚みを付けて当て板にする。
    // 二手をひとまとまりにするので、元に戻すのは一度で済む。
    std::vector<kachakacha::v2::base::EntityId> surfaces;
    for (const auto& id : viewport_->Selection().entityIds) {
        const auto* entity = session_->GetDocument().FindEntity(id);
        if (entity != nullptr
            && entity->kind == kachakacha::v2::domain::EntityKind::GuideSurface) {
            surfaces.push_back(id);
        }
    }
    const auto& values = parameterDock_->Values();
    const auto plan = kachakacha::v2::app::PlanSurfaceJig(
        kachakacha::v2::app::ParameterValueOf(values,
            kachakacha::v2::app::ParameterId::JigClearanceMm),
        kachakacha::v2::app::ParameterValueOf(values,
            kachakacha::v2::app::ParameterId::JigThicknessMm),
        surfaces.size());
    if (!plan.HasValue()) {
        ReportDiagnostics(plan.Diagnostics());
        return;
    }
    const auto revisionBefore = session_->GetDocument().Revision();
    session_->GetDocument().BeginCompound("治具を作る");
    // 選んだ面ごとに 1 組(当たり面 + 当て板)。1 つでも作れなければ全部戻す。
    bool ok = true;
    for (const auto& surface : surfaces) {
        const auto contact = JigContactSurface(surface, plan.Value());
        ok = !contact.IsNil() && AddJigSolid(contact, plan.Value());
        if (!ok) {
            break;
        }
    }
    session_->GetDocument().EndCompound();
    if (!ok) {
        // 途中まで入ったものを戻す。半端な当たり面だけを残さない。
        if (session_->GetDocument().Revision() != revisionBefore) {
            (void)session_->Undo();
            AdoptCurrentDocument();
        }
        return;
    }
    SetStatus(QStringLiteral("治具: すき間 %1 mm、厚み %2 mm(%3)の当て板を %4 組作りました"
                             "(1 回の元に戻すで消えます)。")
            .arg(std::abs(plan.Value().offsetDistanceMm), 0, 'f', 3)
            .arg(plan.Value().thicknessMm, 0, 'f', 3)
            .arg(QString::fromUtf8(kachakacha::v2::fabrication::ThicknessPlacementNameJa(
                plan.Value().placement)))
            .arg(static_cast<int>(surfaces.size())));
}

void V2MainWindow::RunThickenSurfaceToPlane()
{
    // 「面を任意の面まで立体化」。面と作業平面の間を埋める。
    // 厚みを数で決めるのではなく、相手で決める。面は何枚でも(1 枚ごとに 1 部品、1 回で戻る)。
    std::vector<kachakacha::v2::base::EntityId> surfaceIds;
    kachakacha::v2::base::EntityId planeId;
    int planes = 0;
    for (const auto& id : viewport_->Selection().entityIds) {
        const auto* entity = session_->GetDocument().FindEntity(id);
        if (entity == nullptr) {
            continue;
        }
        if (entity->kind == kachakacha::v2::domain::EntityKind::GuideSurface
            && guideShapes_.count(id.ToString()) != 0) {
            surfaceIds.push_back(id);
        } else if (entity->kind == kachakacha::v2::domain::EntityKind::WorkPlane) {
            planeId = id;
            ++planes;
        }
    }
    const auto frame = planeId.IsNil() ? std::nullopt : WorkPlaneFrameOf(planeId);
    if (surfaceIds.empty() || planes != 1 || !frame.has_value()) {
        SetStatus(QStringLiteral("面を平面まで立体に: 形状ガイドの面を1つ以上と、"
                                 "相手の作業平面をちょうど1つ選んでください。"));
        return;
    }
    const auto& tolerance = session_->GetDocument().Snapshot().settings.tolerance;
    double thickest = 0.0;
    double volume = 0.0;
    bool committed = false;
    {
        kachakacha::v2::document::Document::Transaction transaction(session_->GetDocument(),
            "面を平面まで");
        bool ok = true;
        for (const auto& surfaceId : surfaceIds) {
            const auto shape = guideShapes_.find(surfaceId.ToString());
            if (shape == guideShapes_.end()) {
                ok = false;   // 面の形が無い(作り直せていない)。全部やめる。
                break;
            }
            const auto built = V2Calculation::Call(nullptr, "指定平面までの厚みを計算しています…",
        [](const auto&... values) { return kachakacha::v2::kernel::ThickenSurfaceToPlane(values...); },
                shape->second, frame->origin, frame->normal, tolerance);
            if (!built.HasValue()) {
                ReportDiagnostics(built.Diagnostics());
                ok = false;
                break;
            }
            kachakacha::v2::domain::ThickenSurfaceDefinition definition;
            definition.surface = surfaceId;
            definition.targetPlane = planeId;
            definition.thickness.value = built.Value().thicknessMm;
            definition.thickness.kind = kachakacha::v2::geometry::QuantityKind::Length;
            if (AddPartFeature(kachakacha::v2::domain::FeatureType::ThickenSurface,
                    std::move(definition), built.Value().handle, built.Value().edges,
                    "面を平面まで", {surfaceId, planeId})
                    .IsNil()) {
                ok = false;
                break;
            }
            thickest = std::max(thickest, built.Value().thicknessMm);
            volume += built.Value().volumeMm3;
        }
        committed = ok && transaction.Commit();
    }
    if (!committed) {
        AdoptCurrentDocument();
        RebuildKernelShapes();
        return;
    }
    SetStatus(QStringLiteral(
        "面を平面まで立体に: 面 %1 枚と平面の間(最大 %2 mm)を埋めて、部品 %1 個"
        "(体積の合計 %3 mm3)にしました。")
            .arg(static_cast<int>(surfaceIds.size()))
            .arg(thickest, 0, 'f', 3)
            .arg(volume, 0, 'f', 3));
}
