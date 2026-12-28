#include <QStringList>
//! 押し出しの下見と矢印ハンドル(オーナー指示 2026-09-14 §6・§7)。
//!
//! ここまでの押し出しは、命令を押すと窓が出て、そこで全部決めてから作る、
//! という道だった。押す前に何ができるのかが見えない。
//!
//! いまは、命令を押すと画面に矢印が出る。引くと距離が変わり、
//! 出来上がる形が破線で見える。数字は右の欄と常に同じ値になる。
//! Enter で確定、Esc でやめる。
//!
//! 出す破線は **本物の輪郭を押し出した形** である。作り物ではない。
//! 輪郭をそのまま距離ぶん動かした先と、角どうしをつないだ側面の線を出す。
//! 確定すると、この線のとおりの立体が出来る。

#include "V2MainWindow.h"

#include "V2ExtrudeDialog.h"
#include "V2ExtrudeDock.h"
#include "V2MaterialPreview.h"
#include "V2ContactStopInput.h"
#include "V2StockPanel.h"
#include "V2ExtrudeInputDistance.h"
#include "V2ExtrudeGapFeedback.h"
#include "V2ParameterDock.h"
#include "V2Viewport.h"

#include "kachakacha/app/ExtrudeDrag.h"
#include "kachakacha/app/ExtrudeInputState.h"
#include "kachakacha/app/ExtrudePreview.h"
#include "kachakacha/app/ToolFooter.h"
#include "kachakacha/app/ExtrudeOptions.h"
#include "kachakacha/app/ExtrudePlan.h"
#include "kachakacha/app/ProfileRegion.h"
#include "kachakacha/app/SceneBuilder.h"
#include "kachakacha/app/Selection.h"
#include "kachakacha/geometry/CurveSampling.h"

#include <QDialog>
#include <QString>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace {

using kachakacha::v2::geometry::CurveSegment;
using kachakacha::v2::geometry::Vector3;
using kachakacha::v2::modeling::ExtrudeDirectionMode;

//! 曲線1本を折れ線にする。破線で出すだけなので、細かすぎなくてよい。
constexpr int kSamplesPerCurve = 16;

[[nodiscard]] std::vector<Vector3> SampleChain(const std::vector<CurveSegment>& curves)
{
    std::vector<Vector3> points;
    for (const CurveSegment& curve : curves) {
        for (int index = 0; index <= kSamplesPerCurve; ++index) {
            const double t = static_cast<double>(index) / kSamplesPerCurve;
            points.push_back(curve.Evaluate(t));
        }
    }
    return points;
}

//! 下見の輪郭ごとの押す向き。同じ平面の輪郭(穴も)は、その平面で最初の輪郭の向きにそろえる。
//! 確定は平面ごとに 1 つの向きで押すので、穴だけ逆へ押す下見を出さない。
template<class DirectionOf>
[[nodiscard]] std::vector<Vector3> DirectionsPerOutline(
    const std::vector<std::vector<Vector3>>& outlines, double limitMm, DirectionOf&& directionOf)
{
    std::vector<Vector3> directions;
    std::vector<kachakacha::v2::geometry::PlaneFit> planes;
    for (const auto& outline : outlines) {
        const auto plane = kachakacha::v2::geometry::FitPlane(outline);
        std::size_t same = planes.size();
        for (std::size_t k = 0; k < planes.size() && plane.valid; ++k) {
            const auto& other = planes[k];
            if (other.valid
                && 1.0 - std::abs(kachakacha::v2::geometry::Dot(plane.normal, other.normal)) <= 1.0e-9
                && std::all_of(outline.begin(), outline.end(), [&](const Vector3& point) {
                       return std::abs(kachakacha::v2::geometry::Dot(point - other.origin,
                                  other.normal)) <= limitMm;
                   })) {
                same = k;
                break;
            }
        }
        directions.push_back(same < planes.size() ? directions[same] : directionOf(outline));
        planes.push_back(plane);
    }
    return directions;
}

struct ExtrudeStatusInput {
    kachakacha::v2::app::ExtrudeInputState state;
    std::string targetName;
    std::vector<std::string> profileNames;

    [[nodiscard]] QString Footer() const
    {
        return QString::fromStdString(kachakacha::v2::app::ExtrudeFooterLine(state, targetName, profileNames));
    }
};

[[nodiscard]] ExtrudeStatusInput ReadExtrudeStatus(const kachakacha::v2::document::Document& document,
    const V2ExtrudeDock& dock, const kachakacha::v2::app::ExtrudePlan& plan)
{
    ExtrudeStatusInput input;
    auto& [state, targetName, profileNames] = input;
    const auto nameOf = [&document](const kachakacha::v2::base::EntityId& id) {
        const auto* entity = document.FindEntity(id);
        return entity != nullptr && !entity->displayName.empty()
            ? entity->displayName
            : std::string("名前のないもの");
    };
    // 画面の欄をそのまま、core の入力スロットへ写して聞く。
    if (!plan.targetSolid.IsNil()) {
        state.target = plan.targetSolid;
    }
    state.profiles = plan.profiles;
    state.profileIsFace = plan.profileIsFace;
    state.operation = dock.BooleanMode();
    state.extent = dock.ExtentMode();
    state.direction = dock.DirectionMode();
    state.distanceMm = dock.DistanceMm();
    state.outputs = dock.Outputs();

    if (!plan.targetSolid.IsNil()) {
        targetName = nameOf(plan.targetSolid);
    }
    for (const auto& id : plan.profiles) {
        profileNames.push_back(nameOf(id));
    }
    return input;
}

} // namespace

void V2MainWindow::BeginExtrudePreview()
{
    using kachakacha::v2::app::ExtrudeHandle;
    const auto plan = PlanExtrudeFromSelection();
    if (!plan.readyToPreview) {
        return;
    }
    viewport_->SetProfileRegionPicking(true);
    // **下見を出すときに、入力をそのまま留め置く**(オーナー指示 §9)。
    // 確定はこの写しから作る。選択を読み直さない。
    ExtrudeSnapshot snapshot;
    snapshot.profileSeeds = kachakacha::v2::app::SelectedProfileSeeds(viewport_->Selection());
    snapshot.plan = plan;
    snapshot.facePushPull = facePushPull_;
    snapshot.profiles = facePushPull_ ? FaceProfilesNow() : ExtrudeProfilesFor(plan.profiles, kachakacha::v2::app::SelectedProfileSeeds(viewport_->Selection()));
    if (snapshot.profiles.empty()) {
        SetStatus(QStringLiteral("押し出し: 押す輪郭が取れませんでした。"
                                 "閉じた輪郭か、立体の平らな面を選んでください。"));
        return;
    }
    extrudeSnapshot_ = std::move(snapshot);
    // 下見には **写しの輪郭を全部** 出す。先頭だけ出すと、見えていない輪郭まで作る(§9)。
    // 面の押し引きは、抱えている縁を使う。文書にはまだ入れていない(R1 B2)。
    // 写しは選んだ複数線を論理輪郭へ並べ直している。生の選択順を読み直すと、
    // 下見だけが線を飛び回り確定形状と食い違う。
    extrudeOutlines_.clear();
    if (facePushPull_) {
        for (const auto& loop : faceProfileLoops_) {
            extrudeOutlines_.push_back(SampleChain(loop));
        }
    } else {
        for (const auto& profile : extrudeSnapshot_->profiles) {
            extrudeOutlines_.push_back(SampleChain(profile.segments));
        }
    }
    extrudeOutlines_.erase(std::remove_if(extrudeOutlines_.begin(), extrudeOutlines_.end(),
                               [](const auto& loop) { return loop.empty(); }),
        extrudeOutlines_.end());
    if (extrudeOutlines_.empty()) {
        return;
    }
    const std::vector<Vector3> outline = extrudeOutlines_.front();
    // 矢印の根元は輪郭の重心。端に出すと、どの輪郭のものか分からない。
    Vector3 center{};
    for (const Vector3& point : outline) {
        center = center + point;
    }
    center = center * (1.0 / static_cast<double>(outline.size()));

    // 輪郭を先に覚える。向きは輪郭の平面から決めるので、
    // 覚える前に向きを聞くと、前の輪郭の平面で答えてしまう。
    extrudeOutline_ = outline;

    ExtrudeHandle handle;
    handle.origin = center;
    // 向きは1か所(ExtrudeDirectionNow)から取る。矢印・下見・確定を必ず揃える。
    handle.direction = ExtrudeDirectionNow();
    // Keep the requested distance, including thin parts, when a source is selected.
    handle.distanceMm = v2ui::ExtrudeInputDistance(*parameterDock_, *extrudeDock_, extrudeShelfShown_);
    viewport_->ShowExtrudeHandle(handle, ExtrudePreviewLoops(handle.distanceMm));
    viewport_->SetExtrudePreviewFaces(ExtrudePreviewFaces(handle.distanceMm),
        extrudeChoice_.extent==kachakacha::v2::modeling::ExtrudeExtentMode::SymmetricDistance ||
        extrudeChoice_.extent==kachakacha::v2::modeling::ExtrudeExtentMode::TwoDistances ?
        V2Viewport::ExtentHint::Both : V2Viewport::ExtentHint::Distance);
    // 右の棚に、CADが何をどう読んだかと、いま変えられるものを出す。
    ShowExtrudeShelf(plan);
    if (HandleContactStopExtrude(false)) return;
    if (!extrudeDock_->DirectionReady()) {
        RefreshExtrudeFromDock();
        return;
    }
    if (!extrudeDock_->CanConfirm()) return;
    // 違う平面の輪郭は平面ごとに別の押し出しになる。確定する前に言う(黙って分けない)。
    QString planes;
    if (!facePushPull_) {
        const auto& tolerance = session_->GetDocument().Snapshot().settings.tolerance;
        const auto groups = kachakacha::v2::app::GroupProfileRegionsByPlane(
            kachakacha::v2::app::DetectProfileRegions(session_->Scene(), plan.profiles, tolerance),
            std::max(tolerance.modelLinearMm * 10.0, 1.0e-5));
        if (groups.size() > 1) {
            planes = QStringLiteral("\n輪郭は %1 つの平面にあります。平面ごとに別の押し出しにします"
                                    "(1 回の元に戻すで全部消えます)。")
                         .arg(static_cast<int>(groups.size()));
        }
    }
    SetStatus(QStringLiteral("押し出し\n%1%2\n矢印を引くか、数の棚の「押し出し距離」で"
                             "決めてください。Enter で確定、Esc でやめます。")
            .arg(ExtrudePlanTextJa(), planes));
}

//! 押し出す向き。**ここだけが決める。**
//!
//! 矢印・下見・確定形状が、みな同じ向きでなければならない。
//! 下見だけ作業平面の法線を使っていたので、傾いた面を押し引きすると
//! 矢印と下見が別の方へ進んでいた(Codex P1-EXTRUDE-R1 B1)。
Vector3 V2MainWindow::ExtrudeDirectionNow() const
{
    Vector3 direction = ExtrudeBaseDirectionNow();
    if (extrudeChoice_.reversed) {
        direction = direction * -1.0;
    }
    return direction;
}

//! 反転を掛ける前の向き。反転は棚が持っているので、二重に掛けないために分ける。
//!
//! **向きの決め方は1か所(`extrudeChoice_.direction`)が持つ。**
//! 棚も、詳細の窓も、矢印も、下見も、確定も、保存する作り方も、全部ここを通る。
//! 棚に欄があるのに読んでいなかったので、選んでも何も変わらなかった
//! (Codex P1-EXTRUDE-R4 B1)。
Vector3 V2MainWindow::ExtrudeBaseDirectionNow() const
{
    // 面に垂直を選んだ場合だけ、フェイスの法線を使う。
    if (facePushPull_ && extrudeChoice_.direction == ExtrudeDirectionMode::ProfileNormal) {
        return faceNormal_;
    }
    return ExtrudeDirectionForMode(
        extrudeChoice_.direction, extrudeChoice_.customDirection);
}

//! 決め方ひとつを、向きひとつに解く。**7通りすべてここで解く。**
//!
//! ここが2通りしか解いていなかったので、詳細の窓で「X方向」や「選んだ線の向き」を
//! 選んでも、矢印と下見だけは作業平面の法線へ進んでいた。作る形はカーネルが
//! 別に解いていたので、見えているものと出来るものが違っていた
//! (Codex P1-EXTRUDE-R6 B2)。
//!
//! 解き方はカーネル(modeling/ExtrudeInput.cpp の ResolveDirection)と同じにする。
//! 違うのは「輪郭に垂直」のときだけで、こちらは下見に出している折れ線から
//! 当てる。向きの符号を作業平面に合わせるのも、矢印が今までと同じ側を向くため。
Vector3 V2MainWindow::ExtrudeDirectionForMode(
    kachakacha::v2::modeling::ExtrudeDirectionMode mode,
    const Vector3& custom, const std::vector<Vector3>* outline) const
{
    using kachakacha::v2::modeling::ExtrudeDirectionMode;
    const Vector3 workPlaneNormal = viewport_->WorkPlane().normal;
    const auto usable = [&](const Vector3& value) {
        return value.IsFinite() && value.Length() > 1.0e-9;
    };
    // **長さ1で返す。** 距離は別に持っているので、向きが長さを持っていると
    // 二重に掛かる。`{0,0,7}` を選んで距離 4mm と打つと、矢印と下見だけが
    // 28mm 進み、出来る形は 4mm だった(Codex P1-EXTRUDE-R6 B2 の続き、R7 B2)。
    // カーネル(ResolveDirection)も同じところで単位にしている。
    const auto unit = [&](const Vector3& value) {
        return usable(value)
            ? kachakacha::v2::geometry::Normalized(value, 1.0e-12)
            : workPlaneNormal;
    };
    switch (mode) {
    case ExtrudeDirectionMode::WorkPlaneNormal:
        return unit(workPlaneNormal);
    case ExtrudeDirectionMode::WorldX:
        return Vector3{1.0, 0.0, 0.0};
    case ExtrudeDirectionMode::WorldY:
        return Vector3{0.0, 1.0, 0.0};
    case ExtrudeDirectionMode::WorldZ:
        return Vector3{0.0, 0.0, 1.0};
    case ExtrudeDirectionMode::SelectedVector:
    case ExtrudeDirectionMode::CustomXYZ:
        // 使えない値でも黙って別の向きへ倒さない。矢印だけは描けるように
        // 作業平面の法線を借りるが、断るのはカーネルの仕事である。
        return unit(custom);
    case ExtrudeDirectionMode::ProfileNormal:
        break;
    }
    // 輪郭が自分の平面を持っているなら、そちらの法線で押す。
    //
    // 作業平面の法線で押すと、別の平面に引いてある輪郭
    // (例えば前頭部の窓は x = 一定の面に載っている)を選んだときに、
    // 向きが輪郭の平面の中に寝てしまい「厚みが出ません」(EXT-007)で断られる。
    // 人は選んだ輪郭を押したいのであって、いま作図している面の向きへ
    // 押したいわけではない。
    //
    // 作業平面の上に引いた輪郭では、この法線は作業平面の法線と同じになる。
    // 向きは作業平面の法線に合わせておく。矢印の向きが今までと変わらない。
    // 輪郭が違う平面にあるときは、輪郭ごとに(平面ごとの押し出し)。ふだんは下見の先頭の輪郭。
    const auto plane =
        kachakacha::v2::geometry::FitPlane(outline != nullptr ? *outline : extrudeOutline_);
    if (plane.valid && usable(plane.normal)) {
        Vector3 fitted = plane.normal;
        if (kachakacha::v2::geometry::Dot(fitted, workPlaneNormal) < 0.0) {
            fitted = fitted * -1.0;
        }
        return unit(fitted);
    }
    return unit(workPlaneNormal);
}

std::vector<std::vector<Vector3>> V2MainWindow::ExtrudePreviewLoops(double distanceMm) const
{
    std::vector<std::vector<Vector3>> loops;
    const auto& outlines = extrudeOutlines_.empty()
        ? std::vector<std::vector<Vector3>>{extrudeOutline_}
        : extrudeOutlines_;
    if (outlines.empty() || outlines.front().empty()) {
        return loops;
    }
    // 輪郭ごとの向き。輪郭に垂直のときは平面ごとに違う(違う平面の輪郭は平面ごとに押す)。
    const auto& tolerance = session_->GetDocument().Snapshot().settings.tolerance;
    const auto directions = DirectionsPerOutline(outlines,
        std::max(tolerance.modelLinearMm * 10.0, 1.0e-5), [this](const std::vector<Vector3>& outline) {
            if (facePushPull_ || extrudeChoice_.direction != ExtrudeDirectionMode::ProfileNormal) {
                return ExtrudeDirectionNow();
            }
            const Vector3 base = ExtrudeDirectionForMode(
                extrudeChoice_.direction, extrudeChoice_.customDirection, &outline);
            return extrudeChoice_.reversed ? base * -1.0 : base;
        });
    // **下見は「選んだ出力」を映す**(オーナー指示)。
    // 「押し出し先ワイヤーのみ」で側面まで描くと、作られないものが見える。
    //
    // ただし元の輪郭と押し出し先の輪郭は、何を選んでいても必ず出す。
    // 出さないと、どこからどこまで押しているのかが読めない
    // (オーナー指示 §8「元輪郭 / 終端輪郭 / 方向 / 距離 が一目で区別できること」)。
    // 並びは輪郭ごとに「元の輪郭・押し出した先・側面の線」(先頭の 2 本は先頭の輪郭)。
    const bool showSides = extrudeChoice_.makePart || extrudeChoice_.makeSideBoundaryWires;
    for (std::size_t k = 0; k < outlines.size(); ++k) {
        const auto& outline = outlines[k];
        using kachakacha::v2::modeling::ExtrudeExtentMode;
        const double start = extrudeChoice_.extent == ExtrudeExtentMode::SymmetricDistance
            ? -0.5 * distanceMm : (extrudeChoice_.extent == ExtrudeExtentMode::TwoDistances
                ? (distanceMm < 0. ? 1. : -1.) * extrudeChoice_.secondDistanceMm : 0.0);
        const double end = extrudeChoice_.extent == ExtrudeExtentMode::SymmetricDistance
            ? 0.5 * distanceMm : distanceMm;
        const Vector3 offset = directions[k] * end;
        std::vector<Vector3> first;
        for (const Vector3& point : outline) first.push_back(point + directions[k] * start);
        std::vector<Vector3> moved;
        moved.reserve(outline.size());
        for (const Vector3& point : outline) {
            moved.push_back(point + offset);
        }
        loops.push_back(first);
        loops.push_back(std::move(moved));
        // 側面の線。ソリッドを作るか、側面ワイヤーを頼まれたときだけ出す。
        // 全部の点に出すと真っ黒になるので、間引いて出す。
        if (!showSides) {
            continue;
        }
        const std::size_t step = std::max<std::size_t>(1, outline.size() / 12);
        for (std::size_t index = 0; index < outline.size(); index += step) {
            loops.push_back({first[index], outline[index] + offset});
        }
    }
    return loops;
}

//! ソリッドの下見。両端面と側面を同じ深度で描く。
//! ワイヤーしか作らないのに面が見えると、作られないものが見えることになる。
std::vector<std::vector<Vector3>> V2MainWindow::ExtrudePreviewFaces(double distanceMm) const
{
    if (extrudeOutline_.empty() || !extrudeChoice_.makePart) {
        return {};
    }
    // 押した先の輪郭(下見の線の 2 本目ごと)から、輪郭ごとの押し量を取り直す。
    // 向きの決め方を 2 か所に書かない。
    const auto loops = ExtrudePreviewLoops(distanceMm);
    const auto& outlines = extrudeOutlines_.empty()
        ? std::vector<std::vector<Vector3>>{extrudeOutline_}
        : extrudeOutlines_;
    std::vector<std::vector<Vector3>> faces;
    v2preview::Paths starts, ends;
    std::size_t at = 0;
    for (std::size_t index = 0; index < outlines.size(); ++index) {
        if (at + 1 >= loops.size() || loops[at].empty() || loops[at + 1].empty()) {
            break;
        }
        const Vector3 offset = loops[at + 1].front() - loops[at].front();
        auto swept = kachakacha::v2::app::ExtrudeSweptFaces(loops[at], offset);
        if (!swept.empty()) {
            starts.push_back(loops[at]);
            ends.push_back(std::move(swept.back()));
            swept.pop_back();
            for (auto& side : swept) faces.push_back(std::move(side));
        }
        // 次の輪郭の元の線まで進む(元・先の 2 本のあとは、2 点だけの側面の線)。
        // 輪郭の折れ線は 1 本の曲線でも 17 点あるので、側面の線と取り違えない。
        at += 2;
        while (at < loops.size() && loops[at].size() == 2) {
            ++at;
        }
    }
    v2preview::AppendCaps(starts, faces);
    v2preview::AppendCaps(ends, faces);
    return faces;
}

void V2MainWindow::UpdateExtrudePreview(double distanceMm)
{
    // 右の欄も同じ値にする。片方だけ動くと、どちらが本当か分からなくなる。
    extrudeDock_->SetDistanceMm(distanceMm);
    // 数値入力・ドラッグは全スロットの更新を通らない。ツールの再計画をせず表示だけ同期。
    if (extrudeSnapshot_) {
        ShowToolFooter(ReadExtrudeStatus(session_->GetDocument(), *extrudeDock_, extrudeSnapshot_->plan).Footer());
    }
    // Extrusion length is independent of fabrication stock thickness. The
    // signed live distance stays in the tool; the number shelf stores its
    // magnitude only when it fits that shelf's positive-length range.
    const auto id = kachakacha::v2::app::ParameterId::ExtrudeLengthMm;
    const auto* definition = kachakacha::v2::app::FindParameter(id);
    const double length = std::abs(distanceMm);
    if (definition && length >= definition->minimum && length <= definition->maximum
        && kachakacha::v2::app::ParameterValueOf(parameterDock_->Values(), id) != length)
        parameterDock_->Apply(id, QString::number(length, 'f', 3));
    if (!viewport_->ExtrudeHandleShown()) return;
    kachakacha::v2::app::ExtrudeHandle handle;
    handle.origin = viewport_->ExtrudeHandleOrigin();
    handle.direction = viewport_->ExtrudeHandleDirection();
    handle.distanceMm = distanceMm;
    viewport_->ShowExtrudeHandle(handle, ExtrudePreviewLoops(distanceMm));
    viewport_->SetExtrudePreviewFaces(ExtrudePreviewFaces(distanceMm),
        extrudeChoice_.extent==kachakacha::v2::modeling::ExtrudeExtentMode::SymmetricDistance ||
        extrudeChoice_.extent==kachakacha::v2::modeling::ExtrudeExtentMode::TwoDistances ?
        V2Viewport::ExtentHint::Both : V2Viewport::ExtentHint::Distance);
    if (!HandleSurfaceExtrude(false)) (void)HandleTargetExtrude(false);
}

void V2MainWindow::EndExtrudePreview(bool keepTool)
{
    extrudeDock_->CancelTargetDelay();
    if(extrudeDock_) V2StockPanel::Of(*extrudeDock_).Reset();
    V2ClearExtrudeGaps(*viewport_);
    viewport_->setProperty("explicitProfilePicking",false);
    viewport_->CancelBoxSelect();
    extrudeDock_->activeInput.reset();
    viewport_->CancelReferencePick();
    if (auto* contact = extrudeDock_->ContactStop()) {
        if (keepTool) contact->SetDisplaySources({});
        else contact->Reset();
    }
    extrudeOutline_.clear();
    extrudeOutlines_.clear();
    // 留め置いた写しも捨てる。次の押し出しが前の入力で作られないように。
    extrudeSnapshot_.reset();
    // 拾い方もふだんへ戻す。道具が終われば、特別な並べ替えはしない。
    viewport_->SetPickSlot(kachakacha::v2::app::ExtrudeSlot::None);
    viewport_->SetToolPickActive(keepTool);
    viewport_->SetProfileRegionPicking(keepTool);
    // 面の押し引きは1回きりの状態である。残すと、次のふつうの押し出しが
    // 前の面の向きへ押される。
    facePushPull_ = false;
    // 抱えていた縁も捨てる。**文書には入れていない** ので、
    // やめれば文書は始める前とまったく同じである(R1 B2)。
    ForgetFaceProfile();
    viewport_->HideExtrudeHandle();
    viewport_->HideToolRoleLabels();
    viewport_->SetExtrudePreviewFaces({});
    ShowToolFooter(QString());
    // 棚も片付ける。前の操作の欄が残ると、いま何をしているのか読めなくなる。
    extrudeShelfShown_ = keepTool;
    if (keepTool) {
        viewport_->SetSelection(kachakacha::v2::app::SelectionSet{});
        pendingCommandId_ = "part.extrude";
        viewport_->SetPickSlot(kachakacha::v2::app::ExtrudeSlot::Profile);
        ShowExtrudeShelf(PlanExtrudeFromSelection());
        viewport_->HideToolRoleLabels();
        ShowToolFooter(QString());
    }
    RefreshRightShelves();
}

//! 押し出しの棚を出して、読み取りを映す。
void V2MainWindow::ShowExtrudeShelf(const kachakacha::v2::app::ExtrudePlan& plan)
{
    extrudeDock_->chooseSurfaceThickness = [this] { SwitchExtrusionDirectionMode(); };
    // Every preview path finishes by updating the result and confirm button.
    // Use that state for all three instruction areas, including refusals.
    extrudeDock_->showOperationHint = [this](const QString& hint) {
        if (extrudeShelfShown_ && extrudeSnapshot_ && viewport_->ExtrudeHandleShown()
            && !viewport_->ReferencePickPending() && !viewport_->PickPending()) {
            SetStatus(hint);
        }
    };
    viewport_->setProperty("explicitProfilePicking",extrudeDock_->activeInput.has_value()&&!*extrudeDock_->activeInput);
    extrudeDock_->armInput = [this](bool target) {
        viewport_->setProperty("explicitProfilePicking",!target);
        extrudeDock_->activeInput = target;
        extrudeDock_->SetActiveInput(target);
        viewport_->CancelReferencePick();
        viewport_->SetPickSlot(target ? kachakacha::v2::app::ExtrudeSlot::Target
                                     : kachakacha::v2::app::ExtrudeSlot::Profile);
        viewport_->SetToolPickActive(true); viewport_->SetProfileRegionPicking(true);
        SetStatus(target ? QStringLiteral("足す／引く相手を選択中。輪郭と設定は保持します。")
                         : QStringLiteral("押す面／輪郭を選択中。方向と終端は保持します。"));
    };
    extrudeDock_->removeProfile = [this](int index) {
        const auto current = PlanExtrudeFromSelection();
        if (index < 0 || index >= static_cast<int>(current.profiles.size())) return;
        if (facePushPull_) { ReselectExtrudeInput(false); return; }
        viewport_->SetSelection(kachakacha::v2::app::SelectionWithout(viewport_->Selection(),
            {current.profiles[static_cast<std::size_t>(index)]}));
    };
    extrudeDock_->SetStopPickHandler([this] { BeginExtrudeStopPick(); });
    extrudeDock_->SetDirectionPickHandler([this] {
        if (viewport_->ReferencePickPending()) { viewport_->CancelReferencePick(); return; }
        extrudeDock_->SetDirectionPicking(true);
        viewport_->BeginReferencePick(extrudeDock_->DirectionReferenceIds(), [this](auto id) {
            extrudeDock_->SetDirectionPicking(false);
            if (id) extrudeDock_->ChooseDirectionReference(*id);
            SetStatus(id ? QStringLiteral("押し出し: 方向の直線を設定しました。元の面・輪郭は保持しています。")
                         : QStringLiteral("押し出し: 方向線の選択をやめました。"));
        });
        SetStatus(QStringLiteral("押し出し: 方向に使う直線をクリックしてください。Escで方向選択だけを取消。"));
    });

    const auto& document = session_->GetDocument();
    const auto nameOf = [&document](const kachakacha::v2::base::EntityId& id) {
        const auto* entity = document.FindEntity(id);
        return entity != nullptr && !entity->displayName.empty()
            ? QString::fromStdString(entity->displayName)
            : QStringLiteral("名前のないもの");
    };
    QString target;
    if (!plan.targetSolid.IsNil()) {
        target = nameOf(plan.targetSolid);
    }
    QString profiles;
    for (const auto& id : plan.profiles) {
        if (!profiles.isEmpty()) {
            profiles += QStringLiteral("、");
        }
        profiles += nameOf(id);
    }
    if (!plan.profileIsFace && plan.profiles.size() > 1) {
        profiles = QStringLiteral("%1本の線（1つの閉じた輪郭）")
                       .arg(static_cast<int>(plan.profiles.size()));
    }
    std::vector<ExtrudeTargetChoice> directions;
    for (const auto& curve : session_->Scene().curves) {
        if (curve.segment.Kind() == kachakacha::v2::geometry::CurveKind::Line
            && std::count_if(session_->Scene().curves.begin(), session_->Scene().curves.end(),
                [&](const auto& other) { return other.entityId == curve.entityId; }) == 1) {
            directions.push_back({curve.entityId, nameOf(curve.entityId),
                curve.segment.Evaluate(1.0) - curve.segment.Evaluate(0.0)});
        }
    }
    extrudeDock_->SetDirectionReferences(directions);
    extrudeDock_->ShowPlan(plan, target, profiles);
    QStringList profileItems;
    for (const auto& id : plan.profiles) profileItems.push_back(nameOf(id));
    extrudeDock_->SetProfileItems(profileItems);
    // 棚に、いま効いている向きの決め方を映す。**見えているものが本当に効く。**
    // 映さないでおくと、棚の初期表示と手に持っている値が食い違ったまま動き出す。
    // 棚のふだんの2つで表せない決め方も、棚が3つ目に名前で出す。
    extrudeDock_->ChooseDirection(extrudeChoice_.direction);
    extrudeDock_->SetDistanceMm(viewport_->ExtrudeHandleShown()
        ? viewport_->ExtrudeHandleDistanceMm()
        : v2ui::ExtrudeInputDistance(*parameterDock_, *extrudeDock_, extrudeShelfShown_));
    // 出力の欄に、いま作ろうとしているものを映す。
    kachakacha::v2::app::ExtrudeOutputs outputs;
    outputs.body = extrudeChoice_.makePart;
    outputs.startWire = extrudeChoice_.makeStartProfileWire;
    outputs.endWire = extrudeChoice_.makeEndProfileWire;
    outputs.sideWires = extrudeChoice_.makeSideBoundaryWires;
    extrudeDock_->ShowOutputs(outputs);
    extrudeShelfShown_ = true;
    RefreshRightShelves();
    RefreshExtrudeStatus(plan);
}

//! 拾う候補の並べ替えを、**いま足りないスロット**に合わせる(§6)。
//!
//! 構えて待っている間にも要る。輪郭を拾ったあと「輪郭」に留めておくと、
//! 次に相手の立体を押したときにその面が輪郭として拾われ、
//! 「面と輪郭の両方が選ばれています」で止まってしまう。
void V2MainWindow::RefreshExtrudePickSlot()
{
    if (viewport_ == nullptr) {
        return;
    }
    const auto plan = PlanExtrudeFromSelection();
    kachakacha::v2::app::ExtrudeInputState state;
    if (!plan.targetSolid.IsNil()) {
        state.target = plan.targetSolid;
    }
    state.profiles = plan.profiles;
    state.profileIsFace = plan.profileIsFace;
    if (extrudeDock_ != nullptr) {
        state.operation = extrudeDock_->BooleanMode();
    }
    // **並べ替えだけを動かす。**「道具が動いているか」はここでは触らない。
    // 触ると、構えて待っている間に足せなくなる。
    viewport_->SetPickSlot(extrudeDock_->activeInput.has_value()
        ? (*extrudeDock_->activeInput ? kachakacha::v2::app::ExtrudeSlot::Target : kachakacha::v2::app::ExtrudeSlot::Profile)
        : kachakacha::v2::app::NextNeededSlot(state));
}

//! 下見を出している間に選択が変わった。**写しを作り直して、下見も出し直す。**
//!
//! 黙って読み直す道(確定のときに選択を読む)は塞いだ(オーナー指示 §9)。
//! 代わりに、選択が変わったことを入力へ明示に映して、見えているものを合わせる。
//! こうすれば「画面に出ていないもので作る」が起きない。
void V2MainWindow::RefreshExtrudeForSelectionChange()
{
    if (!viewport_->ExtrudeHandleShown()) return;
    const bool surface = extrudeSnapshot_.has_value() && !extrudeSnapshot_->plan.profiles.empty()
        && guideShapes_.find(extrudeSnapshot_->plan.profiles.front().ToString()) != guideShapes_.end();
    if (facePushPull_ && !surface) return;
    const auto plan = PlanExtrudeFromSelection();
    if (!plan.readyToPreview) {
        // 押せない選択になった。下見は出したままにせず、片付けて理由を言う。
        EndExtrudePreview();
        pendingCommandId_ = "part.extrude";
        viewport_->SetToolPickActive(true);
        viewport_->SetProfileRegionPicking(true);
        ShowExtrudeShelf(plan);
        SetStatus(QStringLiteral("押し出し\n%1").arg(ExtrudePlanTextJa()));
        return;
    }
    if (extrudeSnapshot_.has_value() && extrudeSnapshot_->plan.profiles == plan.profiles
        && extrudeSnapshot_->profileSeeds == kachakacha::v2::app::SelectedProfileSeeds(viewport_->Selection())
        && extrudeSnapshot_->plan.targetSolid == plan.targetSolid) {
        RefreshExtrudeFromDock();
        return;   // 入力は同じでも、現在の条件の可否を維持する。
    }
    // 入力が変わった。始めからやり直す(写し・輪郭・矢印・下見・棚)。
    const double keepDistance = viewport_->ExtrudeHandleDistanceMm();
    viewport_->HideExtrudeHandle();
    extrudeSnapshot_.reset();
    facePushPull_ = false;
    RunExtrude();
    if (viewport_->ExtrudeHandleShown()) {
        UpdateExtrudePreview(keepDistance);
    }
}

//! 「状態」欄を書き直す(UI の正本「3. 状態」、オーナー指示 §15)。
//!
//! 診断コードだけに頼らない。**通った道も言う。**
//! 「✓ 対象: 部品1」「✓ 入力は有効です」「確定すると 部品1 に「引く」で適用します」。
void V2MainWindow::RefreshExtrudeStatus(const kachakacha::v2::app::ExtrudePlan& plan)
{
    if (extrudeDock_ == nullptr) {
        return;
    }
    const auto& document = session_->GetDocument();
    const auto input = ReadExtrudeStatus(document, *extrudeDock_, plan);
    const auto& [state, targetName, profileNames] = input;
    std::vector<QString> lines;
    for (const std::string& line : kachakacha::v2::app::ExtrudeStatusLinesJa(state,
             targetName, profileNames, viewport_->ExtrudeHandleShown())) {
        lines.push_back(QString::fromStdString(line));
    }
    // 作るものが1つも無いなら確定させない。理由は上の行に出ている。
    if (!extrudeDock_->DirectionReady())
        lines.push_back(QStringLiteral("方向の直線を選択するか、0ではない方向を指定してください。"));
    const auto gapCount=extrudeSnapshot_
        ? V2ShowExtrudeGaps(*viewport_,extrudeSnapshot_->profiles,document.Snapshot().settings.tolerance) : 0;
    if (!extrudeSnapshot_) V2ClearExtrudeGaps(*viewport_);
    if (gapCount) {
        std::erase_if(lines,[](const QString& line){return line.contains(QStringLiteral("入力は有効"));});
        lines.push_back(QStringLiteral("切れ目が %1 か所あります。赤い印か距離表示をクリックすると拡大します。")
            .arg(gapCount));
    }
    extrudeDock_->ShowStatusLines(lines, plan.readyToPreview && state.outputs.Any() && extrudeDock_->DirectionReady());
    // 「選んだ面まで」の相手(作業平面)は文書から。棚だけで全部決められるように。
    extrudeDock_->SetTargets(ExtrudeStopChoices());
    // 3D の中にも、いまの役割を出す(§7)。棚の名前だけでは、
    // **画面のどの線がその役割なのかが分からない。**
    RefreshExtrudeRoleLabels(state);
    // 一番下の一行(正本の footer)。棚を閉じていても、いまの入力が読める。
    ShowToolFooter(input.Footer());
    // 拾う候補の並べ替えは、**いま足りないスロット**に合わせる(§6)。
    // ずっと「輪郭」に留めておくと、輪郭が入ったあとに相手の立体を押しても
    // その面が輪郭として拾われ、「面と輪郭の両方が選ばれています」で止まる。
    // 足りているなら None。ふだんの拾い方へ戻す。**候補は捨てない。**
    viewport_->SetPickSlot(extrudeDock_->activeInput.has_value()
        ? (*extrudeDock_->activeInput ? kachakacha::v2::app::ExtrudeSlot::Target : kachakacha::v2::app::ExtrudeSlot::Profile)
        : kachakacha::v2::app::NextNeededSlot(state));
    // 下見が出ている間は、まだ入力を集めている(§5)。
    // 素のクリックで、役割の違うものを足せるままにする。
    viewport_->SetToolPickActive(true);
    viewport_->SetProfileRegionPicking(true);
}

//! 読み取った入力の片方を外して選び直す(EX-07)。
//!
//! 選択を丸ごと捨てない。外したいほうだけ外す。
//! 「対象を選び直す」で輪郭まで消えたら、二度手間になる。
void V2MainWindow::ReselectExtrudeInput(bool target)
{
    viewport_->CancelReferencePick();
    const auto plan = PlanExtrudeFromSelection();
    std::vector<kachakacha::v2::base::EntityId> removed;
    if (target) {
        if (!plan.targetSolid.IsNil()) removed.push_back(plan.targetSolid);
    } else {
        removed = plan.profiles;
    }
    // 下見は前の入力で作ったものである。入力が変わるので必ず消す。
    if (viewport_->ExtrudeHandleShown()) {
        viewport_->HideExtrudeHandle();
        extrudeOutline_.clear();
    }
    extrudeSnapshot_.reset();
    if (!target) { facePushPull_ = false; ForgetFaceProfile(); }
    viewport_->SetSelection(
        kachakacha::v2::app::SelectionWithout(viewport_->Selection(), removed));
    pendingCommandId_ = "part.extrude";
    viewport_->SetToolPickActive(true);
    viewport_->SetProfileRegionPicking(true);
    // 外したあとの読み取りをそのまま映す。棚は出したままにする。
    // 消すと、いま何を選び直しているのかが画面から消える。
    const auto after = PlanExtrudeFromSelection();
    ShowExtrudeShelf(after);
    viewport_->SetPickSlot(target ? kachakacha::v2::app::ExtrudeSlot::Target
                                 : kachakacha::v2::app::ExtrudeSlot::Profile);
    const auto cleared = removed.empty() ? QString() : QStringLiteral("選択を外しました。");
    SetStatus(cleared + (target ? QStringLiteral("押し出し: 足す／引く相手の立体を選んでください。")
                     : QStringLiteral("押し出し: 押す面または閉じた輪郭を選んでください。")));
}

//! 棚の欄が変わった。向きと距離を取り直して、下見を作り直す。
void V2MainWindow::RefreshExtrudeFromDock()
{
    if (extrudeDock_->TargetPreviewPending()) {
        if (viewport_->ExtrudeHandleShown()) {
            viewport_->ShowExtrudeHandle({viewport_->ExtrudeHandleOrigin(), ExtrudeDirectionNow(),
                extrudeDock_->DistanceMm()}, {});
        }
        extrudeDock_->ShowStatusLines({QStringLiteral("終端を選択中です。選択が止まると下見を更新します。")}, false);
        return;
    }
    extrudeChoice_.endCap = extrudeDock_->EndCap();
    extrudeChoice_.reversed = extrudeDock_->Reversed();
    // 範囲は棚の 5 通りをそのまま。逆側の距離と相手の面も棚から(指示書 P-02)。
    extrudeChoice_.extent = extrudeDock_->ExtentMode();
    extrudeChoice_.secondDistanceMm = extrudeDock_->SecondDistanceMm();
    if (kachakacha::v2::app::ExtentUsesTarget(extrudeChoice_.extent)) {
        extrudeChoice_.targetEntityId = extrudeDock_->TargetEntityId();
        extrudeChoice_.targetParameter = extrudeDock_->TargetParameter();
        extrudeChoice_.targetOffsetMm = extrudeDock_->TargetOffsetMm();
        extrudeChoice_.targetFaceBrep = extrudeDock_->TargetFaceBrep();
    }
    extrudeChoice_.booleanMode = extrudeDock_->BooleanMode();
    // 向きの欄も読む。読まないと、選んでも何も変わらない。
    if (extrudeShelfShown_) {
        extrudeChoice_.direction = extrudeDock_->DirectionMode();
        if (extrudeChoice_.direction == ExtrudeDirectionMode::CustomXYZ
            || extrudeChoice_.direction == ExtrudeDirectionMode::SelectedVector) {
            extrudeChoice_.customDirection = extrudeDock_->CustomDirection();
        }
    }
    // 出力の欄も読む。**選んだとおりの物を作る。**
    v2ui::ApplyExtrudeOutputs(extrudeChoice_, extrudeDock_->Outputs());
    if (!viewport_->ExtrudeHandleShown()) {
        RefreshExtrudeStatus(PlanExtrudeFromSelection());
        return;
    }
    if (!extrudeDock_->DirectionReady()) {
        kachakacha::v2::app::ExtrudeHandle handle{viewport_->ExtrudeHandleOrigin(), {}, extrudeDock_->DistanceMm()};
        viewport_->ShowExtrudeHandle(handle, {});
        viewport_->SetExtrudePreviewFaces({});
        extrudeDock_->ShowStatusLines({QStringLiteral("方向の直線を選択するか、0ではない方向を指定してください。")}, false);
        return;
    }
    RefreshExtrudeStatus(extrudeSnapshot_ ? extrudeSnapshot_->plan : PlanExtrudeFromSelection());
    if (HandleSurfaceExtrude(false) || HandleTargetExtrude(false)) return;
    // 向きが変わったら矢印も向き直す。数字はそのまま。
    kachakacha::v2::app::ExtrudeHandle handle;
    handle.origin = viewport_->ExtrudeHandleOrigin();
    handle.direction = ExtrudeDirectionNow();
    handle.distanceMm = extrudeDock_->DistanceMm();
    viewport_->ShowExtrudeHandle(handle, ExtrudePreviewLoops(handle.distanceMm));
    viewport_->SetExtrudePreviewFaces(ExtrudePreviewFaces(handle.distanceMm),
        extrudeChoice_.extent==kachakacha::v2::modeling::ExtrudeExtentMode::SymmetricDistance ||
        extrudeChoice_.extent==kachakacha::v2::modeling::ExtrudeExtentMode::TwoDistances ?
        V2Viewport::ExtentHint::Both : V2Viewport::ExtentHint::Distance);
}

//! 「詳細...」。細かい設定は今までの窓で決める。
//!
//! 窓で決めても、**そこでは作らない。**決めたことを棚と矢印と下見へ映して戻す。
//! 作るのは「確定」である。棚のほかの欄と同じ扱いにする。
//!
//! 窓が答えたその足で作っていたので、画面に出ている矢印と下見は窓を開く前の
//! ままだった。見ながら決めることができず、「見えているものが本当に効く」も
//! 守れていなかった(Codex P1-EXTRUDE-R7 B1)。
//!
//! 窓はここで据え付けて、終わったら外す。据え付けたままにすると、
//! ふだんの確定でも窓が出て、「見ながら決める」ができなくなる。
void V2MainWindow::EditExtrudeWithDialog()
{
    if (!viewport_->ExtrudeHandleShown()) {
        SetStatus(QStringLiteral("押し出し: 先に押し出しを始めてください。"));
        return;
    }
    const auto plan = PlanExtrudeFromSelection();
    auto profiles = facePushPull_ ? FaceProfilesNow() : ExtrudeProfilesFor(plan.profiles, kachakacha::v2::app::SelectedProfileSeeds(viewport_->Selection()));
    const auto facts = BuildExtrudeFacts(profiles);
    V2ExtrudeDialog dialog(extrudeChoice_, facts, ExtrudeStopChoices(), this);
    if (dialog.exec() != QDialog::Accepted) {
        SetStatus(QStringLiteral("押し出し: 詳細をやめました。"));
        return;
    }
    auto chosen=dialog.Choice(); chosen.endCap=extrudeChoice_.endCap;
    ApplyExtrudeChoice(chosen);
}

//! 窓が答えたひと組を、棚と矢印と下見へ映す。**作らない。**
void V2MainWindow::ApplyExtrudeChoice(const kachakacha::v2::app::ExtrudeChoice& choice)
{
    extrudeChoice_ = choice;
    extrudeDock_->SetReversed(choice.reversed);
    // 棚は7通りの向きと5通りの終端をすべて名前で出せる。決めたとおりを映す。
    extrudeDock_->ChooseDirection(extrudeChoice_.direction);
    extrudeDock_->SetCustomDirection(extrudeChoice_.customDirection);
    extrudeDock_->ChooseExtent(extrudeChoice_.extent);
    extrudeDock_->SetSecondDistanceMm(extrudeChoice_.secondDistanceMm);
    extrudeDock_->SetTargets(ExtrudeStopChoices());
    extrudeDock_->RestoreStop(extrudeChoice_);
    extrudeDock_->ChooseBoolean(extrudeChoice_.booleanMode);
    extrudeDock_->SetDistanceMm(extrudeChoice_.distanceMm);
    // 終端や曲面を含め、通常の設定変更と同じ下見経路を使う。
    RefreshExtrudeFromDock();
    if (!extrudeDock_->CanConfirm()) return;
    SetStatus(QStringLiteral("押し出し\n%1\nこのとおりでよければ Enter で確定します。")
            .arg(QString::fromStdString(
                kachakacha::v2::app::ExtrudeSummaryJa(extrudeChoice_))));
}
