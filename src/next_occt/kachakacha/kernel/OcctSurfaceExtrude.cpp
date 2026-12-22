#include "kachakacha/kernel/OcctSurfaceExtrude.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctSolidExport.h"
#include <cmath>
#include <utility>
#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctCurveConversion.h"
#include "kachakacha/kernel/OcctExtrudeWires.h"
#include "kachakacha/kernel/OcctThickenSource.h"
#include "kachakacha/kernel/OcctSweptMaterial.h"
#include <BRepAdaptor_Surface.hxx>
#include <gp_Pln.hxx>
#include <sstream>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepLib.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <Standard_Failure.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_MapOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Solid.hxx>
#include <TopoDS_Shape.hxx>
#include <gp_Trsf.hxx>
#endif

namespace kachakacha::v2::kernel {
using base::Result;
using base::MakeError;
using modeling::KernelShapeHandle;
using geometry::Vector3;
using geometry::GeometryTolerance;

#ifdef KACHACAD_V2_WITH_OCCT
namespace {
Result<ExtrudeBuildResult> CheckedParts(const TopoDS_Shape& combined,
    const TopTools_MapOfShape& starts,const TopTools_MapOfShape& ends,
    const GeometryTolerance& tolerance,bool regularized,double maximum=-1,double rms=0)
{
    using Out=Result<ExtrudeBuildResult>;
    struct PendingParts {
        ExtrudeBuildResult result;
        ~PendingParts() {
            for (const auto& part : result.parts) ReleaseShape(part.handle);
        }
    } pending;
    auto& result = pending.result;
    for (TopExp_Explorer solids(combined, TopAbs_SOLID); solids.More(); solids.Next()) {
        auto solid = TopoDS::Solid(solids.Current());
        if (!BRepLib::OrientClosedSolid(solid)) {
            return Out::Failure(MakeError("EXT-008", "押し出し結果が閉じていません。", {}));
        }
        auto& part = result.parts.emplace_back();
        part.handle = StoreShape(solid);
        const auto checked = CheckSolidForExport(part.handle, tolerance.modelLinearMm);
        if (!checked.HasValue()) {
            return Out::Failure(checked.Diagnostics());
        }
        const auto& facts = checked.Value();
        if (!facts.closed || !facts.selfIntersectionFree) {
            return Out::Failure(MakeError("EXT-008", "この方向では安全な立体を作れません。",
                "押し出した面の接続または自己交差の検査に失敗しました。元の面の折返しと押し出し方向を確認してください。"));
        }
        if (!facts.positiveVolume) {
            return Out::Failure(MakeError("EXT-007", "この方向では正の体積を持つ立体を作れません。", {}));
        }
        // Curved faces can fold back even when OCCT can close and orient
        // their prism. Boundary wires refer only to a checked solid.
        const auto wires = detail::ExtrudeWires(solid, starts, ends, tolerance.modelLinearMm, part, result);
        if (!wires.HasValue()) return Out::Failure(wires.Diagnostics());
        part.volumeMm3 = facts.volumeMm3;
        for (TopExp_Explorer face(solid, TopAbs_FACE); face.More(); face.Next()) ++part.faceCount;
        result.totalVolumeMm3 += part.volumeMm3;
        result.totalFaceCount += part.faceCount;
    }
    if (result.parts.empty()) return Out::Failure(MakeError("EXT-008", "立体を作れませんでした。", {}));
    std::vector<base::Diagnostic> notes;
    if(regularized)notes.push_back(detail::SweptMaterialWarning());
    if(regularized && maximum>=0) {
        std::ostringstream text;
        text<<" 折返し線の区間中点での誤差は最大 "<<maximum<<" mm、RMS "<<rms<<" mmです。";
        notes.front().detailsJa+=text.str();
    }
    return Out::Success(std::exchange(result, ExtrudeBuildResult{}),std::move(notes));
}
}
Result<ExtrudeBuildResult> detail::CheckCornerMaterial(const SurfaceSweepMaterial& material,
    const GeometryTolerance& tolerance,double maximum,double rms)
{
    return CheckedParts(material.shape,material.starts,material.ends,tolerance,true,maximum,rms);
}
#endif

Result<ExtrudeBuildResult> BuildSurfaceExtrude(KernelShapeHandle source,
    const Vector3& direction, double startMm, double endMm, const GeometryTolerance& tolerance)
{
    using Out = Result<ExtrudeBuildResult>;
#ifdef KACHACAD_V2_WITH_OCCT
    if (!direction.IsFinite() || direction.Length() < 1.0e-9
        || !std::isfinite(startMm) || !std::isfinite(endMm)
        || std::abs(endMm - startMm) <= tolerance.modelLinearMm) {
        return Out::Failure(MakeError("EXT-007", "押し出し方向と距離を指定してください。", {}));
    }
    TopoDS_Shape shape;
    if (!LookupShape(source, shape) || shape.IsNull()) {
        return Out::Failure(MakeError("EXT-008", "押し出す面の実形状がありません。", {}));
    }
    try {
        // A fold within one cap can escape intersection checks that compare
        // distinct faces of the resulting solid.
        const Vector3 unit = geometry::Normalized(direction, 1.0e-12);
        const auto travel=ToVector(unit*(endMm-startMm));
        TopExp_Explorer only(shape,TopAbs_FACE);
        if(only.More()) {
            const BRepAdaptor_Surface surface(TopoDS::Face(only.Current()));only.Next();
            if(!only.More() && surface.GetType()==GeomAbs_Plane &&
               std::abs(travel.Dot(gp_Vec(surface.Plane().Axis().Direction())))<=tolerance.modelLinearMm)
                return Out::Failure(MakeError("EXT-007","面に沿う向きのため厚みがありません。",
                    "面に垂直な成分を含む方向または距離を指定してください。"));
        }
        const bool fold=detail::FindSourceSurfaceFold(shape).has_value()
            ||detail::SurfaceSweepNeedsPartition(shape,travel);
        gp_Trsf shift;
        shift.SetTranslation(ToVector(unit * startMm));
        std::optional<detail::SurfaceSweepMaterial> material;
        if(fold)material=detail::PartitionSurfaceSweep(BRepBuilderAPI_Transform(shape,shift,true).Shape(),travel,tolerance.modelLinearMm);
        if (fold&&!material) {
            return Out::Failure(MakeError("EXT-008", "元の面が折り返しているため、押し出せません。",
                "交差後の材料外形を閉じた立体として再構成できませんでした。元の面とワイヤーは保持しています。"));
        }
        TopoDS_Shape combined;
        TopTools_MapOfShape starts, ends;
        if(material){combined=material->shape;starts=material->starts;ends=material->ends;}
        for (TopExp_Explorer faces(material?TopoDS_Shape():shape, TopAbs_FACE); faces.More(); faces.Next()) {
            const TopoDS_Shape first = BRepBuilderAPI_Transform(faces.Current(), shift, true).Shape();
            BRepPrimAPI_MakePrism prism(first, ToVector(unit * (endMm - startMm)), true, true);
            if (!prism.IsDone()) return Out::Failure(MakeError("EXT-008", "面を押し出せませんでした。", {}));
            starts.Add(prism.FirstShape());
            ends.Add(prism.LastShape());
            if (combined.IsNull()) combined = prism.Shape();
            else {
                BRepAlgoAPI_Fuse fuse(combined, prism.Shape());
                if (!fuse.IsDone()) return Out::Failure(MakeError("EXT-008", "面の継ぎ目を接合できません。", {}));
                starts = detail::FollowFaces(fuse, starts);
                ends = detail::FollowFaces(fuse, ends);
                combined = fuse.Shape();
            }
        }
        auto nominal = combined.IsNull() || !BRepCheck_Analyzer(combined).IsValid()
            ? Out::Failure(MakeError("EXT-008", "この方向では閉じた立体を作れません。",
                "面と押し出した面が交差する場合は、向きまたは距離を変更してください。"))
            : CheckedParts(combined,starts,ends,tolerance,material.has_value());
        if(nominal.HasValue() || material)return nominal;
        double maximum=-1,rms=0;
        const auto corner=detail::RecoverCornerSweep(BRepBuilderAPI_Transform(shape,shift,true).Shape(),
            travel,tolerance.modelLinearMm,maximum,rms);
        if(corner)return detail::CheckCornerMaterial(*corner,tolerance,maximum,rms);
        if(maximum>=0)return Out::Failure(MakeError("EXT-008","折返し部の材料を一体化できませんでした。",
            "この向きでは面の一部が重なります。向きや距離を変えるか、面を分けてください。"));
        return nominal;
    } catch (const Standard_Failure& error) {
        return Out::Failure(MakeError("EXT-008", "面の押し出しに失敗しました。", error.GetMessageString()));
    } catch (...) {
        return Out::Failure(MakeError("EXT-008", "面の押し出しに失敗しました。", {}));
    }
#else
    (void)source; (void)direction; (void)startMm; (void)endMm; (void)tolerance;
    return Out::Failure(MakeError("KER-E005", "幾何カーネルが必要です。", {}));
#endif
}
} // namespace kachakacha::v2::kernel
