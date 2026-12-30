// 近似モデルの作り方から部材と曲げ状態を作る(app/FabricationEvaluate.h)。
//
// 作るときも開き直すときも同じ道を通すことと、V1 方式と V2 方式が同じ入力で
// 違う答え(断る / 切る)を返すことを押さえる。
#include "kachakacha/app/FabricationEvaluate.h"
#include "kachakacha/base/Ids.h"
#include "kachakacha/base/TestHarness.h"

#include <cmath>
#include <string>

using kachakacha::v2::app::AdaptConnectionWires;
using kachakacha::v2::app::EvaluateFabrication;
using kachakacha::v2::app::FabricationMethod;
using kachakacha::v2::app::FabricationMarkings;
using kachakacha::v2::app::FabricationSource;
using kachakacha::v2::app::FoldStateSummaryJa;
using kachakacha::v2::app::FoldedRailsOf;
using kachakacha::v2::app::ResolveFoldState;
using kachakacha::v2::domain::CreateFabricationModelDefinition;
using kachakacha::v2::fabrication::SurfacePatchSamples;
using kachakacha::v2::geometry::CurveSegment;
using kachakacha::v2::geometry::Vector3;
using kachakacha::v2::test::Require;
using kachakacha::v2::test::RequireEqual;

namespace {

constexpr double kPi = 3.14159265358979323846;

template<class Function>
[[nodiscard]] SurfacePatchSamples Grid(std::size_t rows, std::size_t columns, Function f)
{
    SurfacePatchSamples samples;
    samples.rowCount = rows;
    samples.columnCount = columns;
    for (std::size_t row = 0; row < rows; ++row) {
        for (std::size_t column = 0; column < columns; ++column) {
            samples.points.push_back(f(static_cast<double>(column) / (columns - 1),
                static_cast<double>(row) / (rows - 1)));
        }
    }
    return samples;
}

[[nodiscard]] FabricationSource Sphere()
{
    FabricationSource source;
    source.name = "球";
    source.samples = Grid(25, 25, [](double u, double v) {
        const double lon = (u - 0.5) * kPi / 2.0;
        const double lat = (v - 0.5) * kPi / 2.0;
        return Vector3{60.0 * std::cos(lat) * std::sin(lon), 60.0 * std::sin(lat),
            60.0 * std::cos(lat) * std::cos(lon)};
    });
    return source;
}

[[nodiscard]] FabricationSource Cylinder()
{
    FabricationSource source;
    source.name = "筒";
    source.samples = Grid(25, 9, [](double u, double v) {
        const double angle = v * kPi / 2.0;
        return Vector3{u * 80.0, 50.0 * std::cos(angle), 50.0 * std::sin(angle)};
    });
    return source;
}

[[nodiscard]] CreateFabricationModelDefinition Definition(int method)
{
    CreateFabricationModelDefinition definition;
    definition.method = method;
    definition.targetMaxDeviation.value = 0.5;
    return definition;
}

} // namespace

KACHA_V2_TEST(fabrication_evaluate, 二重曲面はV2方式が断りV1方式が切る)
{
    // ここが「両方できるようにしろ」の要。同じ球、同じ許容(0.1mm)で答えが違う。
    // この球を1枚で平らにすると 0.22mm ずれる。V2 方式はそれを見て断り、
    // V1 方式は帯へ切って許容に収める。
    auto tight0 = Definition(0);
    tight0.targetMaxDeviation.value = 0.1;
    const auto refused = EvaluateFabrication(tight0, {Sphere()}, FabricationMarkings{}, 0.01);
    Require(!refused.HasValue(), "V2 方式は断る");
    auto tight1 = Definition(1);
    tight1.targetMaxDeviation.value = 0.1;
    const auto cut = EvaluateFabrication(tight1, {Sphere()}, FabricationMarkings{}, 0.01);
    Require(cut.HasValue(), "V1 方式は切る");
    Require(cut.Value().method == FabricationMethod::BandApproximation, "方式");
    Require(cut.Value().panels.size() >= 2, "帯ごとに部材になる");
    Require(cut.Value().bandMesh.has_value(), "帯メッシュを持つ");
    Require(cut.Value().summaryJa.find("帯へ近似") != std::string::npos, "一文に出る");
}

KACHA_V2_TEST(fabrication_evaluate, 展開できる面はどちらの方式でも通る)
{
    const auto classified = EvaluateFabrication(Definition(0), {Cylinder()}, FabricationMarkings{}, 0.01);
    Require(classified.HasValue(), "V2 方式で通る");
    Require(classified.Value().panels.size() == 1, "1枚のまま");
    Require(!classified.Value().bandMesh.has_value(), "帯メッシュは持たない");
    const auto banded = EvaluateFabrication(Definition(1), {Cylinder()}, FabricationMarkings{}, 0.01);
    Require(banded.HasValue(), "V1 方式でも通る");
    Require(banded.Value().panels.size() >= 2, "帯へ切る");
    // 帯の部材には折り線が付く(最後の帯を除く)。
    Require(!banded.Value().panels.front().folds.empty(), "折り線がある");
    Require(banded.Value().panels.back().folds.empty(), "最後の帯には無い");
}

KACHA_V2_TEST(fabrication_evaluate, complete_material_rectangle_keeps_the_original_band_path)
{
    auto source=Cylinder();
    auto explicitRegion=source;
    explicitRegion.materialRegionsUv.push_back({{{{0,0},{1,0},{1,1},{0,1}}}});
    explicitRegion.boundarySamplingDeviationMm=.0003;
    auto definition=Definition(1);definition.equalPartCount=3;definition.maximumPartCount=6;
    definition.splitAtCorners=false;
    const auto original=EvaluateFabrication(definition,{source},{},.01);
    const auto rectangular=EvaluateFabrication(definition,{explicitRegion},{},.01);
    Require(original.HasValue(),original.FirstMessageJa());
    Require(rectangular.HasValue(),rectangular.FirstMessageJa());
    Require(rectangular.Value().materialPanels.empty(),"a validated full rectangle needs no trim rebuild in explicit band mode");
    Require(rectangular.Value().panels.size()==original.Value().panels.size(),"same panel count");
    kachakacha::v2::test::RequireNear(rectangular.Value().maximumDeviationMm,
        original.Value().maximumDeviationMm,1e-12,"same measured deviation");
    for(std::size_t i=0;i<original.Value().panels.size();++i){
        const auto& a=original.Value().panels[i];const auto& b=rectangular.Value().panels[i];
        Require(a.outline.size()==b.outline.size(),"same exact cut point count");
        Require(a.openings.size()==b.openings.size(),"same openings");
        for(std::size_t j=0;j<a.outline.size();++j){
            kachakacha::v2::test::RequireNear(a.outline[j].u,b.outline[j].u,1e-10,"same cut u");
            kachakacha::v2::test::RequireNear(a.outline[j].v,b.outline[j].v,1e-10,"same cut v");
        }
    }
    for(const double progress:{0.,37.,100.}){
        definition.masterPercent=progress;
        const auto a=FoldedRailsOf(definition,original.Value(),0),b=FoldedRailsOf(definition,rectangular.Value(),0);
        Require(a.size()==b.size(),"same number of folded rails");
        for(std::size_t i=0;i<a.size();++i){Require(a[i].size()==b[i].size(),"same rail stations");
            for(std::size_t j=0;j<a[i].size();++j)kachakacha::v2::test::RequireNear(
                kachakacha::v2::geometry::Distance(a[i][j],b[i][j]),0,1e-10,"same actual pose");}
    }
    Require(explicitRegion.materialRegionsUv.size()==1,"the caller's source boundary is unchanged");
}

KACHA_V2_TEST(fabrication_evaluate, rectangle_fast_path_never_discards_holes_or_invalid_edges)
{
    auto source=Cylinder();
    source.materialRegionsUv.push_back({{{{0,0},{1,0},{1,1},{0,1}},{{.4,.4},{.6,.4},{.6,.6},{.4,.6}}}});
    auto definition=Definition(1);definition.equalPartCount=definition.maximumPartCount=1;
    definition.splitAtCorners=false;
    const auto holed=EvaluateFabrication(definition,{source},{},.01);
    Require(holed.HasValue(),holed.FirstMessageJa());
    Require(!holed.Value().materialPanels.empty(),"actual holes still need material mapping");
    Require(holed.Value().panels.size()==1,"one cut sheet");
    Require(holed.Value().panels[0].openings.size()==1,"one hole is retained");
    source.materialRegionsUv={{{{{0,0},{1,0},{.5,0},{1,0},{1,1},{0,1}}}}};
    const auto invalid=EvaluateFabrication(definition,{source},{},.01);
    Require(!invalid.HasValue(),"overlapping backtracking edges must be rejected before rectangular optimization");
}

KACHA_V2_TEST(fabrication_evaluate, 面の範囲を狭めると標本が範囲の中だけになり壊れた範囲は断る)
{
    // V1 の板材の「範囲」。u 0.5〜1.0 だけを使うと、筒の半分だけが近似される。
    const auto whole = EvaluateFabrication(Definition(1), {Cylinder()}, FabricationMarkings{}, 0.01);
    Require(whole.HasValue(), "全体で通る");
    auto half = Definition(1);
    half.rangeUMin = 0.5;
    const auto cropped = EvaluateFabrication(half, {Cylinder()}, FabricationMarkings{}, 0.01);
    Require(cropped.HasValue(), "半分でも通る");
    Require(cropped.Value().panels.size() <= whole.Value().panels.size(), "帯は増えない");
    // 標本そのものも範囲の中だけ。(一時オブジェクトの中身を参照で持たない。PC で落ちた。)
    const FabricationSource cylinder = Cylinder();
    const auto& original = *cylinder.samples;
    const auto samples = kachakacha::v2::fabrication::CropSamples(original, 0.5, 1.0, 0.0, 1.0);
    Require(samples.HasValue(), "切り出せる");
    Require(samples.Value().rowCount == original.rowCount
            && samples.Value().columnCount == original.columnCount,
        "格子の数は同じ");
    const auto first = samples.Value().At(0, 0);
    const auto middle = original.At(0, (original.columnCount - 1) / 2);
    Require((first - middle).Length() < 1.0e-6, "左端が元の真ん中になる");
    const auto last = samples.Value().At(0, samples.Value().columnCount - 1);
    Require((last - original.At(0, original.columnCount - 1)).Length() < 1.0e-9, "右端は同じ");
    // 壊れた範囲は断る。
    auto broken = Definition(1);
    broken.rangeUMin = 0.8;
    broken.rangeUMax = 0.2;
    RequireEqual(EvaluateFabrication(broken, {Cylinder()}, FabricationMarkings{}, 0.01)
                     .Diagnostics().front().code,
        std::string("FAB-M004"), "最小 > 最大は FAB-M004");
}

KACHA_V2_TEST(fabrication_evaluate, 切れ目は平らな部材に入り閉じた線は断る)
{
    // V1 の plate_relief_cut。平らな部材の上の開いた線が、型紙の切れ目になる。
    FabricationSource flat;
    flat.name = "板";
    const auto line = [](Vector3 a, Vector3 b) {
        return CurveSegment::MakeLine(a, b).Value();
    };
    flat.flatBoundary = std::vector<CurveSegment>{line({0, 0, 0}, {100, 0, 0}),
        line({100, 0, 0}, {100, 60, 0}), line({100, 60, 0}, {0, 60, 0}), line({0, 60, 0}, {0, 0, 0})};
    FabricationMarkings markings;
    markings.reliefCuts.push_back({line({50, 0, 0}, {50, 25, 0})});
    const auto made = EvaluateFabrication(Definition(0), {flat}, markings, 0.01);
    Require(made.HasValue(), "切れ目つきで通る");
    Require(made.Value().panels.size() == 1 && made.Value().panels.front().reliefCuts.size() == 1,
        "切れ目が 1 本入る");
    FabricationMarkings closed;
    closed.reliefCuts.push_back({line({20, 20, 0}, {40, 20, 0}), line({40, 20, 0}, {40, 40, 0}),
        line({40, 40, 0}, {20, 40, 0}), line({20, 40, 0}, {20, 20, 0})});
    const auto refused = EvaluateFabrication(Definition(0), {flat}, closed, 0.01);
    Require(!refused.HasValue(), "閉じた線は断る");
    RequireEqual(refused.Diagnostics().front().code, std::string("FAB-M005"), "FAB-M005");
    FabricationMarkings off;
    off.reliefCuts.push_back({line({50, 0, 30}, {50, 25, 30})});
    RequireEqual(EvaluateFabrication(Definition(0), {flat}, off, 0.01).Diagnostics().front().code,
        std::string("FAB-M003"), "載っていなければ FAB-M003");
}

KACHA_V2_TEST(fabrication_evaluate, 千切れる切れ目は型紙にしない)
{
    // ここまで、利用者が引いた切れ目は一度も検査されずに型紙へ載っていた。
    // 深すぎる切れ目は、切った瞬間に部材が千切れる。切ってから分かるのでは遅い。
    FabricationSource flat;
    flat.name = "板";
    const auto line = [](Vector3 a, Vector3 b) {
        return CurveSegment::MakeLine(a, b).Value();
    };
    flat.flatBoundary = std::vector<CurveSegment>{line({0, 0, 0}, {100, 0, 0}),
        line({100, 0, 0}, {100, 60, 0}), line({100, 60, 0}, {0, 60, 0}),
        line({0, 60, 0}, {0, 0, 0})};

    // 縦 60mm の板を、下の縁から 59.8mm まで切る。残りは 0.2mm しかない。
    FabricationMarkings tearing;
    tearing.reliefCuts.push_back({line({50, 0, 0}, {50, 59.8, 0})});
    const auto refused = EvaluateFabrication(Definition(0), {flat}, tearing, 0.01);
    Require(!refused.HasValue(), "断る");
    const std::string code = refused.Diagnostics().front().code;
    Require(code == "FAB-C002" || code == "FAB-C005",
        "深すぎるか、残りが足りないと言う (実際 " + code + ")");

    // 25mm までなら通る。上の試験と同じ切れ目である。
    FabricationMarkings safe;
    safe.reliefCuts.push_back({line({50, 0, 0}, {50, 25, 0})});
    Require(EvaluateFabrication(Definition(0), {flat}, safe, 0.01).HasValue(),
        "無理のない切れ目は通る");
}

KACHA_V2_TEST(fabrication_evaluate, 元が無ければ断る)
{
    const auto made = EvaluateFabrication(Definition(1), {}, FabricationMarkings{}, 0.01);
    Require(!made.HasValue(), "断る");
    RequireEqual(made.Diagnostics().front().code, std::string("FAB-M001"), "FAB-M001");
    auto bad = Definition(1);
    bad.targetMaxDeviation.value = 0.0;
    RequireEqual(EvaluateFabrication(bad, {Cylinder()}, FabricationMarkings{}, 0.01).Diagnostics().front().code,
        std::string("FAB-M002"), "許容0は FAB-M002");
}

KACHA_V2_TEST(fabrication_evaluate, 曲げ状態は帯数に合わせて解ける)
{
    const auto made = EvaluateFabrication(Definition(1), {Cylinder()}, FabricationMarkings{}, 0.01);
    const auto& mesh = *made.Value().bandMesh;
    auto definition = Definition(1);
    definition.masterPercent = 50.0;
    const auto state = ResolveFoldState(definition, mesh);
    Require(std::abs(state.masterProgress - 0.5) < 1e-12, "50% は 0.5");
    Require(state.creaseProgress.size() == static_cast<std::size_t>(mesh.CreaseCount()),
        "折り線の数");
    Require(state.bandProgress.size() == static_cast<std::size_t>(mesh.BandCount()), "帯の数");
    for (const double value : state.bandProgress) {
        Require(std::abs(value - 0.5) < 1e-12, "個別値が無ければ master");
    }
    // 数が合わない個別値は master で埋め直す(古い文書でも開ける)。
    definition.bandProgress = {1.0};
    const auto refilled = ResolveFoldState(definition, mesh);
    if (mesh.BandCount() != 1) {
        Require(std::abs(refilled.bandProgress.front() - 0.5) < 1e-12, "合わなければ master");
    }
}

KACHA_V2_TEST(fabrication_evaluate, 曲げ状態の姿勢は0で平ら100で完成形)
{
    const auto made = EvaluateFabrication(Definition(1), {Cylinder()}, FabricationMarkings{}, 0.01);
    const auto& mesh = *made.Value().bandMesh;
    auto definition = Definition(1);
    definition.masterPercent = 100.0;
    const auto full = FoldedRailsOf(definition, made.Value(), 5.0);
    Require(full.size() == static_cast<std::size_t>(mesh.BandCount() * 2), "2×帯数");
    Require((full[0][0] - mesh.world[0][0]).Length() < 1e-6, "100% は完成形");
    definition.masterPercent = 0.0;
    const auto flat = FoldedRailsOf(definition, made.Value(), 5.0);
    Require(flat.size() == full.size(), "本数は同じ");
    // 0% では持ち上げがあるので完成形とは離れる。長さは保つ。
    double lengthFull = 0.0, lengthFlat = 0.0;
    for (std::size_t index = 1; index < full[0].size(); ++index) {
        lengthFull += (full[0][index] - full[0][index - 1]).Length();
        lengthFlat += (flat[0][index] - flat[0][index - 1]).Length();
    }
    Require(std::abs(lengthFull - lengthFlat) < 1e-6, "0% でも長さは保つ");
    const auto none = FoldedRailsOf(definition, EvaluateFabrication(Definition(0),
        {Cylinder()}, FabricationMarkings{}, 0.01).Value(), 5.0);
    Require(none.empty(), "V2 方式には曲げ状態の姿勢が無い");
}

KACHA_V2_TEST(fabrication_evaluate, 接続スコープの線は近似の形へ寄り離れた点は残る)
{
    // V1 の接続スコープ(合意13)。元の線は変えず、寄せた「_接続」の線を別に作る。
    const auto made = EvaluateFabrication(Definition(1), {Cylinder()}, FabricationMarkings{},
        0.01);
    const auto& mesh = *made.Value().bandMesh;
    // 円筒の上に載っている線(角度 45 度の母線)と、遠く離れた線。
    const double angle = kPi / 4.0;
    const auto onSurface = kachakacha::v2::geometry::CurveSegment::MakeLine(
        Vector3{0.0, 50.0 * std::cos(angle), 50.0 * std::sin(angle)},
        Vector3{80.0, 50.0 * std::cos(angle), 50.0 * std::sin(angle)});
    const auto farAway = kachakacha::v2::geometry::CurveSegment::MakeLine(
        Vector3{0.0, 200.0, 200.0}, Vector3{80.0, 200.0, 200.0});
    const auto adapted = AdaptConnectionWires(mesh, mesh.world,
        {{"母線", {onSurface.Value()}}, {"遠い線", {farAway.Value()}}}, 0.6, 8);
    Require(adapted.size() == 2, "2本");
    RequireEqual(adapted[0].name, std::string("母線_接続"), "名前に _接続 が付く");
    Require(adapted[0].snappedPoints == 9, "載っている線は全点が寄る");
    Require(adapted[1].snappedPoints == 0, "離れた線は1点も寄らない");
    Require((adapted[1].points.front() - Vector3{0.0, 200.0, 200.0}).Length() < 1e-9,
        "離れた点は元のまま");
    // 寄せた点は近似メッシュの上(ルールド面)に載る。円筒そのものではなく、
    // 近似した角ばった形へ寄るのが要。
    const auto onMesh = kachakacha::v2::fabrication::MapPointToBandState(mesh, mesh.world,
        adapted[0].points[4]);
    Require(onMesh.HasValue() && onMesh.Value().distanceMm < 1e-6, "寄せた点はメッシュ上");
}

KACHA_V2_TEST(fabrication_evaluate, 曲げ状態の一文)
{
    auto definition = Definition(1);
    definition.masterPercent = 42.0;
    Require(FoldStateSummaryJa(definition).find("42%") != std::string::npos, "率が出る");
    definition.bandProgress = {1.0, 0.0};
    Require(FoldStateSummaryJa(definition).find("帯ごと") != std::string::npos,
        "個別指定が出る");
}

KACHA_V2_TEST(fabrication_evaluate, 3Dで押した物体から部材番号が引ける)
{
    // F-05/06/07: 3D で押した物体(と面番号)を、どの部材かへ変える。
    // 立体を面ごとに分けた(splitSolidFaces)想定で、同じ物体の別の面が
    // 別の部材になることを確かめる。
    kachakacha::v2::base::DeterministicIdGenerator ids;
    const auto boxId = ids.NextTyped<kachakacha::v2::base::IdKind::Entity>();
    const auto otherId = ids.NextTyped<kachakacha::v2::base::IdKind::Entity>();
    const auto line = [](Vector3 a, Vector3 b) {
        return CurveSegment::MakeLine(a, b).Value();
    };
    const auto square = [&](double z) {
        return std::vector<CurveSegment>{
            line({0, 0, z}, {50, 0, z}), line({50, 0, z}, {50, 50, z}),
            line({50, 50, z}, {0, 50, z}), line({0, 50, z}, {0, 0, z})};
    };
    FabricationSource faceA;
    faceA.entityId = boxId;
    faceA.faceIndex = 2;
    faceA.name = "面3";
    faceA.flatBoundary = square(0.0);
    FabricationSource faceB;
    faceB.entityId = boxId;
    faceB.faceIndex = 5;
    faceB.name = "面6";
    faceB.flatBoundary = square(30.0);
    FabricationSource other;
    other.entityId = otherId;
    other.name = "別の物体";
    other.flatBoundary = square(60.0);
    auto bandMode = Definition(1);
    bandMode.adaptiveSpacing = true;
    const auto flat = EvaluateFabrication(bandMode, {faceA, faceB, other}, {}, 0.01);
    Require(flat.HasValue(), flat.FirstMessageJa());
    Require(flat.Value().bandPanelCount == 0
        && flat.Value().summaryJa.find("平面パネル 3 枚の部材") != std::string::npos
        && flat.Value().summaryJa.find("帯") == std::string::npos
        && flat.Value().summaryJa.find("自動調整") == std::string::npos, "平面だけの内訳");
    const auto mixed = EvaluateFabrication(bandMode, {faceA, Cylinder(), other}, {}, 0.01);
    Require(mixed.HasValue(), mixed.FirstMessageJa());
    const auto bands = mixed.Value().bandPanelCount;
    Require(bands > 0 && mixed.Value().panels.size() == bands + 2
        && mixed.Value().summaryJa.find("帯 " + std::to_string(bands) + " 枚と平面パネル 2 枚")
            != std::string::npos
        && mixed.Value().summaryJa.find("計 " + std::to_string(bands + 2) + " 枚の部材")
            != std::string::npos
        && mixed.Value().summaryJa.find("自動調整") != std::string::npos, "帯と平面を分けて集計");
    const auto made = EvaluateFabrication(Definition(0), {faceA, faceB, other},
        FabricationMarkings{}, 0.01);
    Require(made.HasValue(), "作れる");
    Require(made.Value().panels.size() == made.Value().panelOrigins.size(),
        "部材と出どころは同じ数");
    Require(made.Value().panels.size() == 3, "3枚");
    const auto indexA = kachakacha::v2::app::PanelIndexForPick(made.Value(), boxId, 2);
    const auto indexB = kachakacha::v2::app::PanelIndexForPick(made.Value(), boxId, 5);
    Require(indexA.has_value() && indexB.has_value(), "両方見つかる");
    Require(*indexA != *indexB, "面番号が違えば別の部材");
    Require(*indexA == 0, "面3は部材1(0始まり0)");
    Require(*indexB == 1, "面6は部材2(0始まり1)");
    // 面ごとに分けていない物体は、面番号を渡さなくても物体だけで決まる。
    const auto indexOther = kachakacha::v2::app::PanelIndexForPick(made.Value(), otherId,
        std::nullopt);
    Require(indexOther.has_value() && *indexOther == 2, "分けていない物体は物体だけで決まる");
    // 面番号が合わなければ見つからない。取り違えを黙って許さない。
    Require(!kachakacha::v2::app::PanelIndexForPick(made.Value(), boxId, 9).has_value(),
        "違う面番号は見つからない");
    // 知らない物体は見つからない。
    Require(!kachakacha::v2::app::PanelIndexForPick(made.Value(),
        ids.NextTyped<kachakacha::v2::base::IdKind::Entity>(), std::nullopt).has_value(),
        "知らない物体は見つからない");
}

namespace {
std::vector<FabricationSource> WindowBank(double turn, double gap = 0.)
{
    using namespace kachakacha::v2;
    base::DeterministicIdGenerator ids;
    std::vector<FabricationSource> faces;
    Vector3 at{};
    for (int i=0;i<7;++i) {
        const double width=i==3?1.:4.;
        const Vector3 top{0,0,8};
        const Vector3 dir{std::cos(turn*(i-3)),std::sin(turn*(i-3)),0};
        if (i==4) at=at+dir*gap;
        const auto next=at+dir*width;
        FabricationSource part;
        part.entityId=ids.NextTyped<base::IdKind::Entity>();
        auto& loop=part.flatBoundary.emplace();
        std::vector<Vector3> points{at,next,next+top,at+top};
        if (i%2==1) std::reverse(points.begin(),points.end());
        for (int k=0;k<4;++k) loop.push_back(CurveSegment::MakeLine(points[k],points[(k+1)%4]).Value());
        if (i!=3) part.flatOpenings.push_back({CurveSegment::MakeCircle(at+dir*2.+top*.5,
            Cross(dir,top),dir,1.5).Value()});
        faces.push_back(std::move(part));
        at=next;
    }
    return faces;
}
} // namespace

KACHA_V2_TEST(fabrication_evaluate, joined_sheet_keeps_windows_and_omits_shared_cuts)
{
    using namespace kachakacha::v2;
    for (int i=0;i<24;++i) {
        const double turn=(i%2?1.:-1.)*(.08+i*.009);
        auto input=WindowBank(turn);
        auto permuted=input;
        std::rotate(permuted.begin(),permuted.begin()+(i%6)+1,permuted.end());
        if (i%2) std::reverse(permuted.begin(),permuted.end());
        const auto one=EvaluateFabrication(Definition(3),input,{},.01);
        const auto two=EvaluateFabrication(Definition(3),permuted,{},.01);
        Require(one.HasValue(),one.FirstMessageJa());
        Require(two.HasValue(),two.FirstMessageJa());
        const auto& panel=one.Value().panels.front();
        Require(one.Value().panels.size()==1 && panel.openings.size()==6 && panel.folds.size()==6,"one cut and six holes");
        Require(std::abs(std::abs(geometry::SignedArea(panel.outline))-200.)<1.e-7,"no overlap or loss of pillar");
        Require(one.Value().maximumDeviationMm<1.e-7,"assembly matches the seven original faces");
        for (const auto& fold:panel.folds)
            Require(std::abs(std::abs(fold.angleRad)-std::abs(turn))<1.e-8,"actual fold angle");
        for (double progress:{0.,.25,.5,.75,1.}) {
            const auto a=app::SheetPaths(one.Value(),progress),b=app::SheetPaths(two.Value(),progress);
            Require(a.size()==13 && b.size()==13 && a.front().size()==16,"shared edges not double cut");
            for (std::size_t j=0;j<a.size();++j) {
                Require(a[j].size()==b[j].size(),"stable order");
                if (j>0 && j<7) Require(a[j].front().Kind()==geometry::CurveKind::Circle,"keep circular cut");
                for (std::size_t k=0;k<a[j].size();++k) {
                    Require(Distance(a[j][k].StartPoint(),b[j][k].StartPoint())<1.e-8,"same placement");
                    if (j<7) Require(Distance(a[j][k].EndPoint(),a[j][(k+1)%a[j].size()].StartPoint())<1.e-7,"closed");
                }
            }
        }
        Require(!EvaluateFabrication(Definition(3),WindowBank(turn,.00001*(i+1)),{},.01).HasValue(),
            "joining must not bridge gaps even below the approximation allowance");
    }
    const auto flat=EvaluateFabrication(Definition(3),WindowBank(0.),{},.01);
    Require(flat.HasValue() && flat.Value().panels[0].folds.empty(),"omit zero angles");
    auto duplicate=WindowBank(.1);
    duplicate.push_back(duplicate[3]);
    Require(!EvaluateFabrication(Definition(3),duplicate,{},.01).HasValue(),"ambiguous shared edges");
    auto tooWide=WindowBank(.1);
    tooWide[0].flatOpenings.push_back(tooWide[0].flatOpenings.front());
    Require(!EvaluateFabrication(Definition(3),tooWide,{},.01).HasValue(),"overlapping holes");
    // Two wings each extend past the top of the web. They are on different
    // planes in the assembly but occupy the same paper above the web.
    auto wings=WindowBank(.1);
    wings.resize(3);
    auto outline=[&](int i,std::vector<Vector3> points) {
        wings[i].flatOpenings.clear();
        auto& border=wings[i].flatBoundary.emplace();
        for (std::size_t j=0;j<points.size();++j)
            border.push_back(CurveSegment::MakeLine(points[j],points[(j+1)%points.size()]).Value());
    };
    outline(0,{{0,0,0},{1,0,0},{1,1,0},{0,1,0}});
    outline(1,{{0,0,0},{0,0,2},{0,4,2},{0,4,-2},{0,2,-2},{0,2,0},{0,1,0}});
    outline(2,{{1,0,0},{1,0,2},{1,3,2},{1,3,0},{1,1,0}});
    Require(!EvaluateFabrication(Definition(3),wings,{},.01).HasValue(),"unfolded wings overlap");
    wings.pop_back();
    Require(EvaluateFabrication(Definition(3),wings,{},.01).HasValue(),"each wing alone is usable");
}

KACHA_V2_TEST_MAIN("fabrication_evaluate_tests")

KACHA_V2_TEST(fabrication_evaluate, planar_trim_keeps_native_openings_in_both_methods)
{
    const auto loop=[](const std::vector<Vector3>& points){
        std::vector<CurveSegment> lines;
        for(std::size_t i=0;i<points.size();++i)
            lines.push_back(CurveSegment::MakeLine(points[i],points[(i+1)%points.size()]).Value());
        return lines;
    };
    FabricationSource source;source.name="台形と穴";
    source.flatBoundary=loop({{0,0,0},{10,0,0},{8,8,0},{2,8,0}});
    source.flatOpenings={loop({{4,2,0},{4,4,0},{6,4,0},{6,2,0}})};
    for(int method:{0,1}) {
        const auto result=EvaluateFabrication(Definition(method),{source},{},.01);
        Require(result.HasValue(),result.FirstMessageJa());
        Require(result.Value().panels.size()==1 && result.Value().panels.front().openings.size()==1,
            "unnecessary splits and filled holes are avoided");
    }
}

KACHA_V2_TEST(fabrication_evaluate, untrimmed_single_band_parallelization_respects_the_same_error_budget)
{
    FabricationSource source;
    source.name="untrimmed nearly extruded sheet";
    source.evaluate=[](double u,double v){const double angle=v*kPi*.5;
        return Vector3{30*std::cos(angle)+(u-.5)*.004*std::sin(angle),
            30*std::sin(angle)+(u-.5)*.004*std::cos(angle),u*10};};
    source.samples=Grid(17,17,source.evaluate);
    auto definition=Definition(1);definition.equalPartCount=definition.maximumPartCount=1;
    definition.splitAxis=0;definition.splitAtCorners=false;definition.targetMaxDeviation.value=.05;
    const auto made=EvaluateFabrication(definition,{source},{},.001);
    Require(made.HasValue(),made.FirstMessageJa());
    Require(made.Value().panels.size()==1 && made.Value().bandMesh.has_value(),"untrimmed one-piece path");
    Require(made.Value().reachedTolerance && made.Value().maximumDeviationMm>.0001
        && made.Value().maximumDeviationMm<.05,"actual generator adjustment is charged to the requested budget");
    const auto& rails=made.Value().bandMesh->world;
    const auto direction=kachakacha::v2::geometry::Normalized(rails[1][0]-rails[0][0]);
    for(std::size_t i=0;i<rails[0].size();++i)
        kachakacha::v2::test::RequireNear(kachakacha::v2::geometry::Cross(direction,rails[1][i]-rails[0][i]).Length(),0,1e-10,"common generators");
    source.evaluate=[](double u,double v){return Vector3{v*30,(u-.5)*.004*v,u*10};};
    source.samples=Grid(17,17,source.evaluate);definition.targetMaxDeviation.value=1e-5;
    const auto tight=EvaluateFabrication(definition,{source},{},.001);Require(tight.HasValue(),tight.FirstMessageJa());
    for(std::size_t i=0;i<tight.Value().bandMesh->world[0].size();++i)
        kachakacha::v2::test::RequireNear(kachakacha::v2::geometry::Distance(tight.Value().bandMesh->world[0][i],
            source.evaluate(0,tight.Value().bandMesh->longitudinalParameters[i])),0,1e-10,"insufficient budget preserves original geometry");
}
