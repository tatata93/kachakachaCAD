#include "kachakacha/kernel/OcctBoolean.h"
#include "kachakacha/kernel/OcctRuledCut.h"

#include <cmath>
#include <optional>
#include <algorithm>
#include <string>
#include <array>
#include <type_traits>
#include <vector>

#ifdef KACHACAD_V2_WITH_OCCT

#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctSolidExport.h"
#include "kachakacha/kernel/OcctSolidTopology.h"
#include "kachakacha/kernel/OcctGuideSurface.h"

#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepLib_CheckCurveOnSurface.hxx>
#include <BRep_Tool.hxx>
#include <BRepGProp.hxx>
#include "kachakacha/kernel/OcctMassProperties.h"
#include <GProp_GProps.hxx>
#include <Standard_Failure.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <TopTools_ListOfShape.hxx>
#include <BRepBndLib.hxx>
#include <Bnd_Box.hxx>
#include <TopExp_Explorer.hxx>
#include <TopExp.hxx>
#include <TopoDS.hxx>
#include <NCollection_IndexedMap.hxx>
#include <TopTools_ShapeMapHasher.hxx>

#endif

namespace kachakacha::v2::kernel {

using base::MakeError;
using base::Result;
using modeling::KernelShapeHandle;

#ifdef KACHACAD_V2_WITH_OCCT

namespace {

gp_Pnt VolumeReference(const TopoDS_Shape& shape)
{
    for(TopExp_Explorer e(shape,TopAbs_VERTEX);e.More();e.Next())
        return BRep_Tool::Pnt(TopoDS::Vertex(e.Current()));
    return {};
}

// A small common solid can be far from the first vertex of either input.
// The signed flux of imperfectly coincident trims then depends on the pick
// order and can even change sign. Centre each intersection measurement on
// its own vertices. Never take the absolute value of an inverted solid.
gp_Pnt IntersectionReference(const TopoDS_Shape& shape)
{
    Bnd_Box box;
    for (TopExp_Explorer e(shape, TopAbs_VERTEX); e.More(); e.Next())
        box.Add(BRep_Tool::Pnt(TopoDS::Vertex(e.Current())));
    if (box.IsVoid()) return {};
    return gp_Pnt((box.CornerMin().XYZ() + box.CornerMax().XYZ()) * .5);
}

[[nodiscard]] double VolumeOf(const TopoDS_Shape& shape,const gp_Pnt& reference)
{
    GProp_GProps properties;
    detail::VolumeProperties(shape, properties,false,&reference);
    return properties.Mass();
}

// A bounded contradiction check, never a replacement for Boolean geometry or
// an assertion that no overlap exists when no witness was found. In particular,
// nearly coincident curved solids can produce distinct images of their common
// cell and an empty native Common without an error flag.
enum class OverlapEvidence { DisjointBounds, Inconclusive, InteriorPoint };

OverlapEvidence CheckOverlap(const TopoDS_Shape& first,const TopoDS_Shape& second,double toleranceMm,
    gp_Pnt* witness = nullptr)
{
    Bnd_Box a,b;BRepBndLib::Add(first,a,false);BRepBndLib::Add(second,b,false);
    const double tolerance=std::max(toleranceMm,1e-7);
    a.Enlarge(tolerance);b.Enlarge(tolerance);
    if(a.IsOut(b))return OverlapEvidence::DisjointBounds;
    const auto left=BRepBuilderAPI_Copy(first,true,false).Shape();
    const auto right=BRepBuilderAPI_Copy(second,true,false).Shape();
    std::size_t remaining=512;
    for(const bool reverse:{false,true}) {
        const auto& source=reverse?right:left;
        const auto& other=reverse?left:right;
        const auto& otherBounds=reverse?a:b;
        BRepClass3d_SolidClassifier sourceClassifier(source),otherClassifier(other);
        NCollection_IndexedMap<TopoDS_Shape,TopTools_ShapeMapHasher> edges;
        TopExp::MapShapes(source,TopAbs_EDGE,edges);
        for(const auto& item:edges) {
            const auto edge=TopoDS::Edge(item);
            if(BRep_Tool::Degenerated(edge)||edge.Orientation()==TopAbs_INTERNAL)continue;
            const BRepAdaptor_Curve curve(edge);
            const double lo=curve.FirstParameter(),hi=curve.LastParameter();
            if(!std::isfinite(lo)||!std::isfinite(hi))continue;
            for(const double fraction:{.25,.5,.75}) {
                if(remaining==0)return OverlapEvidence::Inconclusive;
                --remaining;
                const auto point=curve.Value(std::lerp(lo,hi,fraction));
                if(otherBounds.IsOut(point))continue;
                otherClassifier.Perform(point,tolerance);
                if(otherClassifier.State()!=TopAbs_IN)continue;
                sourceClassifier.Perform(point,tolerance);
                if (sourceClassifier.State() == TopAbs_ON) {
                    if (witness) *witness = point;
                    return OverlapEvidence::InteriorPoint;
                }
            }
        }
    }
    return OverlapEvidence::Inconclusive;
}

bool PreservesCurvedTrim(const TopoDS_Shape& raw, const TopoDS_Shape& simplified)
{
    NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> rawFaces;
    TopExp::MapShapes(raw, TopAbs_FACE, rawFaces);
    std::vector<TopoDS_Face> changedFaces;
    bool changedCurvedFace = false;
    for (TopExp_Explorer faces(simplified, TopAbs_FACE); faces.More(); faces.Next()) {
        if (rawFaces.Contains(faces.Current())) continue;
        const auto face = TopoDS::Face(faces.Current());
        changedFaces.push_back(face);
        changedCurvedFace = changedCurvedFace || BRepAdaptor_Surface(face).GetType() != GeomAbs_Plane;
    }
    if (!changedCurvedFace) return true;

    // A face can gain a new pcurve even when its 3D edge comes from the raw result.
    for (const auto& face : changedFaces) {
        for (TopExp_Explorer edges(face, TopAbs_EDGE); edges.More(); edges.Next()) {
            const auto edge = TopoDS::Edge(edges.Current());
            if (BRep_Tool::Degenerated(edge)) continue;
            if (!BRep_Tool::SameRange(edge) || !BRep_Tool::SameParameter(edge)) return false;
            BRepLib_CheckCurveOnSurface check(edge, face);
            check.Perform();
            if (!check.IsDone() || !std::isfinite(check.MaxDistance())
                || check.MaxDistance() > BRep_Tool::Tolerance(edge)) return false;
        }
    }
    return true;
}

TopoDS_Shape SimplifiedCutResult(BRepAlgoAPI_Cut& operation)
{
    const auto raw = operation.Shape();
    operation.SimplifyResult(true, true);
    const auto simplified = operation.Shape();
    if (raw.IsNull() || simplified.IsNull() || simplified.IsSame(raw)) return simplified;
    try {
        if (PreservesCurvedTrim(raw, simplified)) return simplified;
    } catch (const Standard_Failure&) {
        // An unmeasurable trim gives no basis for choosing the simplified result.
    }
    return raw;
}

template<class Operation>
TopoDS_Shape NonDestructiveOperation(const TopoDS_Shape& base,const TopoDS_Shape& other,
    std::string& stoppedAt,const char* failure, bool parallel = false)
{
    // Native operations can lose an operand with a reversed solid inside a
    // container. Supply the same oriented solid and keep mixed shapes intact.
    constexpr bool isCut = std::is_same_v<Operation, BRepAlgoAPI_Cut>;
    auto target = detail::UnwrapSingleSolid(base);
    auto tool = detail::UnwrapSingleSolid(other);
    if constexpr (isCut || std::is_same_v<Operation, BRepAlgoAPI_Common>) {
        // SimplifyResult can attach pcurves and even an empty Common can
        // clear the Free flag of a caller-owned solid. Copy topology only.
        const bool sameOperand = target.IsEqual(tool);
        target = BRepBuilderAPI_Copy(target, false, false).Shape();
        tool = sameOperand ? target : BRepBuilderAPI_Copy(tool, false, false).Shape();
    }
    TopTools_ListOfShape arguments,tools;
    arguments.Append(target);
    tools.Append(tool);
    Operation operation;operation.SetArguments(arguments);operation.SetTools(tools);
    operation.SetNonDestructive(true);
    if constexpr (isCut) {
        if (parallel) operation.SetRunParallel(true);
    }
    operation.Build();
    if (!operation.IsDone()) {
        stoppedAt = failure;
        return {};
    }
    stoppedAt.clear();
    if constexpr (isCut) {
        return SimplifiedCutResult(operation);
    } else {
        operation.SimplifyResult(true, true);
        return operation.Shape();
    }
}

//! 演算ごとに OCCT の道具で形を作る。止まったら空の形と、どこで止まったかの一言。
[[nodiscard]] TopoDS_Shape RunOperation(BooleanOperation operation, const TopoDS_Shape& base,
    const TopoDS_Shape& other, std::string& stoppedAt, bool parallel)
{
    if (operation == BooleanOperation::Union) {
        return NonDestructiveOperation<BRepAlgoAPI_Fuse>(base,other,stoppedAt,"足すところで止まりました。");
    }
    if (operation == BooleanOperation::Difference) {
        return NonDestructiveOperation<BRepAlgoAPI_Cut>(base,other,stoppedAt,"引くところで止まりました。",parallel);
    }
    return NonDestructiveOperation<BRepAlgoAPI_Common>(base,other,stoppedAt,"共通部分を求めるところで止まりました。");
}

//! 何も残らなかったときの一言(引き切った / 重なっていない)。
[[nodiscard]] base::Diagnostic NothingLeft(BooleanOperation operation)
{
    if (operation == BooleanOperation::Intersection) {
        return MakeError(kBooleanNothingLeft, "2つの部品は重なっていないので、共通部分がありません。",
            "重なるように置いてから、もう一度ためしてください。");
    }
    return MakeError(kBooleanNothingLeft, "引き切って何も残りませんでした。",
        "相手が土台をすべて含んでいます。");
}

//! 何も変わらなかったときの一言。演算ごとに理由が違う(「触れていない」と一律に言わない)。
[[nodiscard]] base::Diagnostic NoChange(BooleanOperation operation, bool disjointBounds = false)
{
    if (operation == BooleanOperation::Union) {
        return MakeError(kBooleanNoChange, "相手は土台の中に収まっているので、足しても何も変わりません。",
            "土台からはみ出るように置いてから、もう一度ためしてください。");
    }
    if (operation == BooleanOperation::Difference) {
        if (!disjointBounds)
            return MakeError(kBooleanNoChange,
                "引いても土台の体積が変わらないため、変更しませんでした。",
                "相手が土台の表面に触れるだけの位置になっていないか確認してください。");
        return MakeError(kBooleanNoChange, "2つの部品は重なっていないので、引いても何も変わりません。",
            "重なるように置いてから、もう一度ためしてください。");
    }
    return MakeError(kBooleanNoChange, "相手が土台をすべて含んでいるので、共通部分は土台のままです。",
        "土台からはみ出る部分がある相手を選んでください。");
}

[[nodiscard]] bool ConnectedUnion(const TopoDS_Shape& shape)
{
    std::size_t count=0;for(TopExp_Explorer e(shape,TopAbs_SOLID);e.More();e.Next())++count;
    return count==1;
}

[[nodiscard]] base::Diagnostic DisconnectedAddition()
{
    return MakeError(kBooleanFailed,"足した結果が一つにつながらないため、変更しませんでした。",
        "接合する面どうしを重ねるか接する位置へ移してください。別部品として残す場合は足す操作は不要です。");
}

} // namespace

Result<std::vector<KernelShapeHandle>> BooleanSolidComponents(KernelShapeHandle result)
{
    using Out=Result<std::vector<KernelShapeHandle>>;
    TopoDS_Shape source;
    if(!LookupShape(result,source))return Out::Failure(MakeError(kBooleanTargetMissing,"結果の立体がありません。",{}));
    try {
        const auto single = detail::UnwrapSingleSolid(source);
        if (single.ShapeType() == TopAbs_SOLID) return Out::Success({StoreShape(single)});
        std::vector<std::pair<std::array<double,6>,TopoDS_Shape>> solids;
        for(TopExp_Explorer e(source,TopAbs_SOLID);e.More();e.Next()) {
            Bnd_Box box;BRepBndLib::AddOptimal(e.Current(),box,false,false);
            std::array<double,6> bounds{};box.Get(bounds[0],bounds[1],bounds[2],bounds[3],bounds[4],bounds[5]);
            solids.emplace_back(bounds,e.Current());
        }
        if(solids.empty())return Out::Failure(MakeError(kBooleanFailed,"結果に閉じた立体がありません。",{}));
        std::stable_sort(solids.begin(),solids.end(),[](const auto& a,const auto& b){return a.first<b.first;});
        std::vector<KernelShapeHandle> handles;handles.reserve(solids.size());
        for(const auto& solid:solids)handles.push_back(StoreShape(solid.second));
        return Out::Success(std::move(handles));
    } catch(const Standard_Failure& error) {
        return Out::Failure(MakeError(kBooleanFailed,"結果の立体を分けられませんでした。",error.what()));
    } catch(const std::exception& error) {
        return Out::Failure(MakeError(kBooleanFailed,"結果の立体を分けられませんでした。",error.what()));
    }
}

// The original operation must already have rejected a single cut. Recompute
// from the two untouched operands, never from a partly cut or invalid shape.
static std::optional<BooleanBuildResult> RecoverSeam(KernelShapeHandle target,
    KernelShapeHandle cutter, double toleranceMm)
{
    TopoDS_Shape stock, tool;
    if (!LookupShape(target, stock) || !LookupShape(cutter, tool)) return {};
    try {
        const auto reference = VolumeReference(stock);
        const double before = VolumeOf(stock, reference), available = VolumeOf(tool, reference);
        if (!(before > 0 && available > 0 && std::isfinite(before + available))
            || CheckOverlap(stock, tool, toleranceMm) != OverlapEvidence::InteriorPoint) return {};
        const double epsilon = std::max(std::pow(std::max(toleranceMm, 1.e-6), 3.), before * 1.e-7);
        const auto result = detail::RetrySeamCut(stock, tool, before, available, epsilon, toleranceMm);
        if (result.IsNull()) return {};
        const double kept = VolumeOf(result, reference);
        if (!(kept > epsilon && before - kept > epsilon && before - kept <= available + epsilon)
            || CheckOverlap(tool, result, toleranceMm) == OverlapEvidence::InteriorPoint) return {};
        const auto handle = StoreShape(result);
        const auto checked = CheckSolidForExport(handle, toleranceMm);
        if (!checked.HasValue() || !checked.Value().Ok()) {
            ReleaseShape(handle);
            return {};
        }
        return BooleanBuildResult{handle, kept, before};
    } catch (const Standard_Failure&) {
        return {};
    } catch (const std::exception&) {
        return {};
    }
}

struct PanelRecovery {
    bool parallel = false;
    bool used = false;
};

static Result<BooleanBuildResult> BuildSingle(BooleanOperation operation,
    KernelShapeHandle first, KernelShapeHandle second, double toleranceMm, PanelRecovery* recovery,
    bool* contradictoryCut = nullptr, bool* usedKnots = nullptr)
{
    using Out = Result<BooleanBuildResult>;
    TopoDS_Shape base;
    TopoDS_Shape other;
    if (!first.Valid() || !LookupShape(first, base)) {
        return Out::Failure(MakeError(kBooleanTargetMissing,
            "土台になる部品が見つかりません。", "1つ目に選んだ部品です。"));
    }
    if (!second.Valid() || !LookupShape(second, other)) {
        return Out::Failure(MakeError(kBooleanTargetMissing,
            "相手の部品が見つかりません。", "2つ目に選んだ部品です。"));
    }
    try {
        const bool common = operation == BooleanOperation::Intersection;
        const auto reference = common ? IntersectionReference(base) : VolumeReference(base);
        const double before = VolumeOf(base, reference);
        const double added = VolumeOf(other, common ? IntersectionReference(other) : reference);
        if (!std::isfinite(before) || !std::isfinite(added) || before <= 0 || added <= 0) {
            return Out::Failure(MakeError(kBooleanFailed,
                "足し引きの入力が正しい向きの立体ではありません。",
                "入力部品の閉じ方と法線を確認してください。"));
        }
        std::string stoppedAt;
        const bool parallel = recovery && recovery->parallel;
        auto made = RunOperation(operation, base, other, stoppedAt, parallel);
        if (!stoppedAt.empty() || made.IsNull()) {
            return Out::Failure(MakeError(kBooleanFailed, "足し引きを行えませんでした。",
                stoppedAt.empty() ? std::string("形が出来ませんでした。") : stoppedAt));
        }
        double after = VolumeOf(made, common ? IntersectionReference(made) : reference);
        const double volumeTolerance = std::max(std::pow(std::max(toleranceMm, 1e-6), 3.0),
            std::max(before, added) * 1e-7);
        if (!std::isfinite(after) || after < -volumeTolerance
            || (operation == BooleanOperation::Union
                && (after < std::max(before, added) - volumeTolerance
                    || after > before + added + volumeTolerance))
            || (operation == BooleanOperation::Difference && after > before + volumeTolerance)
            || (operation == BooleanOperation::Intersection
                && after > std::min(before, added) + volumeTolerance)) {
            return Out::Failure(MakeError(kBooleanFailed,
                "足し引きの結果の体積が入力と矛盾するため、変更しませんでした。",
                "接合部の隙間・重なり・自己交差を確認してください。"));
        }
        bool retried = false;
        if (after <= 0.0) {
            gp_Pnt witness;
            if (!common || CheckOverlap(base, other, toleranceMm, &witness) != OverlapEvidence::InteriorPoint)
                return Out::Failure(NothingLeft(operation));
            if (usedKnots && after == 0 && !TopExp_Explorer(made, TopAbs_SOLID).More()) {
                auto candidate = detail::RetryKnotCommon(base, other, witness, toleranceMm);
                if (!candidate.IsNull()) {
                    const double volume = VolumeOf(candidate, IntersectionReference(candidate));
                    if (volume > volumeTolerance && volume <= std::min(before, added) + volumeTolerance) {
                        made = candidate;
                        after = volume;
                        retried = true;
                    }
                }
            }
            if (!retried) return Out::Failure(MakeError(kBooleanFailed,
                "重なりの検査と演算結果が一致しないため、変更しませんでした。",
                "入力部品は保持しています。重なりがないと断定できないため、空の結果を採用しません。"));
        }
        if(operation==BooleanOperation::Union&&!ConnectedUnion(made))
            return Out::Failure(DisconnectedAddition());
        const double scale = before > 0.0 ? before : 1.0;
        const bool unchanged = std::abs(after - before) / scale <= 1.0e-9;
        if (operation != BooleanOperation::Difference && unchanged)
            return Out::Failure(NoChange(operation));
        // A near-unchanged cut may be a real shallow pocket. Check the actual
        // remainder before considering a retry. A batch skips NoChange tools,
        // so a contradictory cut must fail unless the retry is verified.
        if (operation == BooleanOperation::Difference && (unchanged || before - after <= volumeTolerance)) {
            if (!unchanged && after > before)
                return Out::Failure(MakeError(kBooleanFailed,
                    "引いた結果の体積が増えたため、変更しませんでした。",
                    "入力部品は保持しています。切りたい範囲を貫く別の立体を作り、引く相手に指定してください。"));
            const auto evidence = unchanged ? CheckOverlap(base, other, toleranceMm)
                                            : CheckOverlap(other, made, toleranceMm);
            if (evidence == OverlapEvidence::InteriorPoint) {
                if (contradictoryCut) *contradictoryCut = true;
                const auto retry = recovery
                    ? detail::RetryRuledCut(base, other, before, added, volumeTolerance, toleranceMm,
                        {}, 0, parallel)
                    : TopoDS_Shape{};
                const double measured = retry.IsNull() ? 0.0 : VolumeOf(retry, reference);
                if (!(std::isfinite(measured) && measured > 0 && before - measured > volumeTolerance
                    && before - measured <= added + volumeTolerance)
                    || CheckOverlap(other, retry, toleranceMm) == OverlapEvidence::InteriorPoint)
                    return Out::Failure(MakeError(kBooleanFailed,
                        unchanged ? "部品の重なりを検出しましたが、引いても土台の体積が減らないため、変更しませんでした。"
                                  : "引いた後も工具と材料の重なりを検出したため、変更しませんでした。",
                        "入力部品は保持しています。切りたい範囲を貫く別の立体を作り、引く相手に指定してください。"));
                made = retry;
                after = measured;
                if (recovery) recovery->used = true;
            } else if (unchanged) {
                return Out::Failure(NoChange(operation, evidence == OverlapEvidence::DisjointBounds));
            }
        }
        BooleanBuildResult built;
        built.handle = StoreShape(made);
        const auto checked = CheckSolidForExport(built.handle, toleranceMm);
        if (!checked.HasValue() || !checked.Value().Ok()) {
            ReleaseShape(built.handle);
            return Out::Failure(MakeError(kBooleanFailed,
                "足し引きの結果が閉じた正しい立体にならないため、変更しませんでした。",
                "接合部の隙間・重なり・自己交差を確認してください。"));
        }
        built.volumeMm3 = after;
        built.previousVolumeMm3 = before;
        if (usedKnots) *usedKnots = retried;
        return Out::Success(built);
    } catch (const Standard_Failure& failure) {
        return Out::Failure(MakeError(kBooleanFailed,
            "足し引きを行えませんでした。",
            std::string(failure.GetMessageString())));
    } catch (const std::exception& error) {
        return Out::Failure(MakeError(kBooleanFailed,
            "足し引きを行えませんでした。", error.what()));
    } catch (...) {
        return Out::Failure(MakeError(kBooleanFailed,
            "足し引きを行えませんでした。", "理由が分かりません。"));
    }
}

Result<BooleanBuildResult> BuildBoolean(BooleanOperation operation,
    KernelShapeHandle first, KernelShapeHandle second, double toleranceMm)
{
    return BuildSingle(operation, first, second, toleranceMm, nullptr);
}

// After the first recovered cut, the new faces no longer have the original
// panel representation. Retry only a contradictory second cut, from scratch.
static std::optional<BooleanBuildResult> CutBothEnds(KernelShapeHandle source,
    KernelShapeHandle left, KernelShapeHandle right, double toleranceMm, bool parallel)
{
    TopoDS_Shape stock, a, b;
    if (!LookupShape(source, stock) || !LookupShape(left, a) || !LookupShape(right, b)) return {};
    try {
        const auto reference = VolumeReference(stock);
        const double before = VolumeOf(stock, reference);
        const double va = VolumeOf(a, reference), vb = VolumeOf(b, reference);
        if (!(before > 0 && va > 0 && vb > 0 && std::isfinite(before + va + vb))) return {};
        const double epsilon = std::max(std::pow(std::max(toleranceMm, 1.e-6), 3.), before * 1.e-7);
        const auto cut = detail::RetryRuledCut(stock, a, before, va, epsilon, toleranceMm, b, vb, parallel);
        if (cut.IsNull()) return {};
        const double after = VolumeOf(cut, reference);
        if (!(after > 0 && before - after > epsilon && before - after <= va + vb + epsilon)
            || CheckOverlap(a, cut, toleranceMm) == OverlapEvidence::InteriorPoint
            || CheckOverlap(b, cut, toleranceMm) == OverlapEvidence::InteriorPoint) return {};
        const auto handle = StoreShape(cut);
        const auto checked = CheckSolidForExport(handle, toleranceMm);
        if (checked.HasValue() && checked.Value().Ok()) return BooleanBuildResult{handle, after, before};
        ReleaseShape(handle);
    } catch (const Standard_Failure&) {
        return {};
    } catch (const std::exception&) {
        return {};
    }
    return {};
}

static Result<BooleanBuildResult> BuildBatch(BooleanOperation operation,
    KernelShapeHandle first, const std::vector<KernelShapeHandle>& tools, double toleranceMm,
    PanelRecovery* recovery)
{
    using Out = Result<BooleanBuildResult>;
    if (tools.empty()) return Out::Failure(MakeError(kBooleanTargetMissing, "相手の部品がありません。", {}));
    if (tools.size() == 1) return BuildSingle(operation, first, tools.front(), toleranceMm, recovery);
    if (operation != BooleanOperation::Union) {
        auto current = first;
        double before = -1;
        BooleanBuildResult result;
        for (const auto tool : tools) {
            bool contradiction = false;
            const auto next = BuildSingle(operation, current, tool, toleranceMm, recovery, &contradiction);
            if (!next.HasValue()) {
                if(next.Diagnostics().size()==1&&next.Diagnostics().front().code==kBooleanNoChange)continue;
                if(current.value!=first.value) {
                    ReleaseShape(current);
                    if (recovery && recovery->used && contradiction && tools.size() == 2) {
                        const auto both = CutBothEnds(first, tools.front(), tools.back(), toleranceMm,
                            recovery->parallel);
                        if (both) return Out::Success(*both);
                    }
                }
                return next;
            }
            if (current.value != first.value) ReleaseShape(current);
            result = next.Value();
            if (before < 0) before = result.previousVolumeMm3;
            current = result.handle;
        }
        if(before<0)return Out::Failure(NoChange(operation));
        result.previousVolumeMm3 = before;
        return Out::Success(result);
    }
    try {
        TopoDS_Shape base;
        if (!LookupShape(first, base)) return Out::Failure(MakeError(kBooleanTargetMissing, "土台の部品がありません。", {}));
        const auto reference=VolumeReference(base);
        const double before = VolumeOf(base,reference);
        double sum = before, largest = before;
        if (!std::isfinite(before) || before <= 0) return Out::Failure(MakeError(kBooleanFailed, "土台の体積が不正です。", {}));
        TopTools_ListOfShape arguments, others;
        arguments.Append(detail::UnwrapSingleSolid(base));
        for (const auto handle : tools) {
            TopoDS_Shape shape;
            if (!LookupShape(handle, shape)) return Out::Failure(MakeError(kBooleanTargetMissing, "相手の部品がありません。", {}));
            const double volume = VolumeOf(shape,reference);
            if (!std::isfinite(volume) || volume <= 0) return Out::Failure(MakeError(kBooleanFailed, "相手の体積が不正です。", {}));
            sum += volume;
            largest = std::max(largest, volume);
            others.Append(detail::UnwrapSingleSolid(shape));
        }
        BRepAlgoAPI_Fuse fuse;
        fuse.SetArguments(arguments);
        fuse.SetTools(others);
        fuse.SetNonDestructive(true);
        fuse.Build();
        if (!fuse.IsDone()) return Out::Failure(MakeError(kBooleanFailed, "部品を足す処理に失敗しました。", {}));
        fuse.SimplifyResult(true, true);
        if(!ConnectedUnion(fuse.Shape()))return Out::Failure(DisconnectedAddition());
        const double after = VolumeOf(fuse.Shape(),reference);
        const double epsilon = std::max(std::pow(std::max(toleranceMm, 1e-6), 3.0), largest * 1e-7);
        if (!std::isfinite(after) || after < largest - epsilon || after > sum + epsilon)
            return Out::Failure(MakeError(kBooleanFailed, "結合後の体積が入力と矛盾します。", {}));
        if (std::abs(after - before) / before <= 1e-9) return Out::Failure(NoChange(operation));
        const auto handle = StoreShape(fuse.Shape());
        const auto checked = CheckSolidForExport(handle, toleranceMm);
        if (!checked.HasValue() || !checked.Value().Ok()) {
            ReleaseShape(handle);
            return Out::Failure(MakeError(kBooleanFailed, "結合後の閉鎖性・法線・自己交差の検査に失敗しました。", {}));
        }
        return Out::Success(BooleanBuildResult{handle, after, before});
    } catch (const Standard_Failure& error) {
        return Out::Failure(MakeError(kBooleanFailed, "部品を足す処理に失敗しました。", error.GetMessageString()));
    } catch (const std::exception& error) {
        return Out::Failure(MakeError(kBooleanFailed, "部品を足す処理に失敗しました。", error.what()));
    } catch (...) {
        return Out::Failure(MakeError(kBooleanFailed, "部品を足す処理に失敗しました。", {}));
    }
}

Result<BooleanBuildResult> BuildBooleans(BooleanOperation operation,
    KernelShapeHandle first, const std::vector<KernelShapeHandle>& tools, double toleranceMm)
{
    return BuildBatch(operation, first, tools, toleranceMm, nullptr);
}
#else

Result<std::vector<KernelShapeHandle>> BooleanSolidComponents(KernelShapeHandle)
{
    return Result<std::vector<KernelShapeHandle>>::Failure(MakeError(kBooleanUnsupported,
        "この実行ファイルには幾何カーネルが入っていません。",{}));
}

Result<BooleanBuildResult> BuildBoolean(BooleanOperation operation,
    KernelShapeHandle first, KernelShapeHandle second, double toleranceMm)
{
    (void)operation;
    (void)first;
    (void)second;
    (void)toleranceMm;
    return Result<BooleanBuildResult>::Failure(MakeError(kBooleanUnsupported,
        "この実行ファイルには幾何カーネルが入っていません。", {}));
}

Result<BooleanBuildResult> BuildBooleans(BooleanOperation operation,
    KernelShapeHandle first, const std::vector<KernelShapeHandle>& tools, double toleranceMm)
{
    return BuildBoolean(operation, first, tools.empty() ? KernelShapeHandle{} : tools.front(), toleranceMm);
}

#endif // KACHACAD_V2_WITH_OCCT

Result<BooleanBuildResult> detail::BuildPanelIntersection(KernelShapeHandle first,
    KernelShapeHandle second, double toleranceMm, bool& usedKnots)
{
    usedKnots = false;
#ifdef KACHACAD_V2_WITH_OCCT
    return BuildSingle(BooleanOperation::Intersection, first, second, toleranceMm, nullptr, nullptr, &usedKnots);
#else
    return BuildBoolean(BooleanOperation::Intersection, first, second, toleranceMm);
#endif
}

Result<BooleanBuildResult> detail::BuildPanelCuts(KernelShapeHandle stock,
    const std::vector<KernelShapeHandle>& tools, double toleranceMm, bool& usedRecovery, bool* usedSeam)
{
    usedRecovery = false;
    if (usedSeam) *usedSeam = false;
#ifdef KACHACAD_V2_WITH_OCCT
    // Limit concurrent intersections to the versioned panel case. Do not
    // change the global OCCT policy or save a parallel preview as a legacy
    // cut: old histories must replay the original operation exactly.
    TopoDS_Shape base;
    if (!tools.empty() && tools.size() <= 2 && LookupShape(stock, base)
        && std::all_of(tools.begin(), tools.end(), [&](const auto handle) {
            TopoDS_Shape tool;
            return LookupShape(handle, tool) && IsRuledCutPair(base, tool);
        })) {
        PanelRecovery trial{true};
        auto candidate = BuildBatch(BooleanOperation::Difference, stock, tools, toleranceMm, &trial);
        if (candidate.HasValue()) {
            if (trial.used) {
                usedRecovery = true;
                return candidate;
            }
            ReleaseShape(candidate.Value().handle);
        }
    }
    PanelRecovery serial;
    auto result = BuildBatch(BooleanOperation::Difference, stock, tools, toleranceMm, &serial);
    usedRecovery = result.HasValue() && serial.used;
    if (usedSeam && tools.size() == 1 && !result.HasValue()
        && result.Diagnostics().size() == 1 && result.Diagnostics().front().code == kBooleanFailed) {
        if (const auto cut = RecoverSeam(stock, tools.front(), toleranceMm)) {
            *usedSeam = true;
            return Result<BooleanBuildResult>::Success(*cut);
        }
    }
    return result;
#else
    return BuildBooleans(BooleanOperation::Difference, stock, tools, toleranceMm);
#endif
}

} // namespace kachakacha::v2::kernel
