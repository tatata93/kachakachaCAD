#include "kachakacha/kernel/OcctContactStopDetail.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctCorrectedThicken.h"
#include "kachakacha/kernel/OcctFittedContactPaths.h"
#include "kachakacha/kernel/OcctMassProperties.h"
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctSolidExport.h"

#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepGProp.hxx>
#include <BRepTools.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <GProp_GProps.hxx>
#include <Precision.hxx>
#include <Standard_Failure.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Iterator.hxx>
#include <TopoDS_Shape.hxx>

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <tuple>

namespace kachakacha::v2::kernel::detail {
namespace {

struct Target {
    TopoDS_Shape shape;
    base::EntityId owner;
    std::optional<std::size_t> face;
};

std::optional<std::vector<Target>> ReadTargets(const std::vector<ContactStopTarget>& requested)
{
    std::vector<Target> result;
    for (const auto& target : requested) {
        TopoDS_Shape shape;
        if (!LookupShape(target.shape,shape)) return {};
        if (target.face) {
            ContactShapeSet faces;
            TopExp::MapShapes(shape,TopAbs_FACE,faces);
            if (*target.face >= static_cast<std::size_t>(faces.Extent())) return {};
            shape=faces(static_cast<int>(*target.face)+1);
        }
        if (shape.ShapeType()!=TopAbs_SOLID && TopExp_Explorer(shape,TopAbs_SOLID).More()) {
            // Frozen Boolean results can wrap a closed solid in a compound.
            // Preserve the stop boundary of the solid and reject extra sheets.
            const auto solid = OnlySolid(shape);
            if (!solid || TopExp_Explorer(shape,TopAbs_FACE,TopAbs_SOLID).More()) return {};
            shape = *solid;
        }
        result.push_back({shape,target.owner,target.face});
    }
    // Sequential Boolean cuts can partition the same boundary differently when their order changes.
    std::stable_sort(result.begin(), result.end(), [](const Target& a, const Target& b) {
        return std::tie(a.owner, a.face) < std::tie(b.owner, b.face);
    });
    return result;
}

double TrimArea(const TopoDS_Shape& shape)
{
    GProp_GProps properties;
    BRepGProp::SurfaceProperties(shape,properties,1e-8);
    return properties.Mass();
}

bool CheckedSolid(const TopoDS_Shape& shape, double tolerance)
{
    const ShapeGuard owned{StoreShape(shape)};
    const auto check=CheckSolidForExport(owned.handle,tolerance);
    return check.HasValue() && check.Value().Ok();
}

enum class Crossing { Entry, Exit, Uncertain };

Crossing ReadCrossing(const TopoDS_Face& patch, const TopoDS_Face& obstacle, const FittedContactPaths& paths)
{
    double u0,u1,v0,v1;
    BRepTools::UVBounds(patch,u0,u1,v0,v1);
    const BRepAdaptor_Surface surface(patch);
    std::optional<Crossing> crossing;
    constexpr int grid=12;
    for (int i=0;i<grid;++i) for (int j=0;j<grid;++j) {
        const gp_Pnt2d uv(std::lerp(u0,u1,(i+.5)/grid),std::lerp(v0,v1,(j+.5)/grid));
        if (BRepClass_FaceClassifier(patch,uv,1e-9).State()!=TopAbs_IN) continue;
        gp_Pnt point;
        gp_Vec du,dv;
        surface.D1(uv.X(),uv.Y(),point,du,dv);
        const auto position = paths.Invert(point,paths.bounds);
        auto normal = du.Crossed(dv);
        if (!position || position->depth<0. || position->depth>1.+1e-6
            || normal.SquareMagnitude()<1e-20) return Crossing::Uncertain;
        if (obstacle.Orientation()==TopAbs_REVERSED) normal.Reverse();
        const gp_Vec advance(paths.At({position->u,position->v,0.}),paths.At({position->u,position->v,1.}));
        if (advance.SquareMagnitude()<1e-20) return Crossing::Uncertain;
        const double signedNormal = gp_Dir(normal).Dot(gp_Dir(advance));
        if (std::abs(signedNormal)<=1e-6) return Crossing::Uncertain;
        const auto found = signedNormal>0. ? Crossing::Exit : Crossing::Entry;
        if (crossing && *crossing!=found) return Crossing::Uncertain;
        crossing=found;
    }
    return crossing.value_or(Crossing::Uncertain);
}

struct ContactPatch {
    TopoDS_Face target, region;
};

std::optional<std::vector<ContactPatch>> ContactRegions(const TopoDS_Shape& stock, const TopoDS_Shape& target)
{
    std::vector<ContactPatch> patches;
    ContactShapeSet faces;
    TopExp::MapShapes(target,TopAbs_FACE,faces);
    if (faces.IsEmpty()) return {};
    for (int i=1; i<=faces.Extent(); ++i) {
        const auto face = TopoDS::Face(faces(i));
        BRepAlgoAPI_Common common;
        if (!Perform(common,stock,face) || common.HasWarnings()) return {};
        for (TopExp_Explorer it(common.Shape(),TopAbs_FACE); it.More(); it.Next())
            patches.push_back({face,TopoDS::Face(it.Current())});
    }
    return patches;
}

using Cutters = NCollection_List<TopoDS_Shape>;

bool AppendSheetShadows(const TopoDS_Face& patch, const FittedContactPaths& paths,
    double tolerance, Cutters& cutters, double& error)
{
    double directError=0.;
    const auto direct=FittedContactShadow(patch,paths,tolerance,directError);
    if (direct && CheckedSolid(*direct,tolerance)) {
        cutters.Append(*direct);
        error=std::max(error,directError);
        return true;
    }
    // The same fitted path can intersect a conical target twice. Split the
    // target at the tangent curve before projecting each finite region.
    const auto regions = SplitFittedConeContact(patch,paths,tolerance);
    if (regions.size()<2) return false;
    const double area=TrimArea(patch);
    double covered=0.;
    for (const auto& region : regions) {
        const auto shadow=FittedContactShadow(region,paths,tolerance,error);
        if (!shadow || !CheckedSolid(*shadow,tolerance)) return false;
        cutters.Append(*shadow);
        covered+=TrimArea(region);
    }
    return area>0. && std::abs(covered-area)<=std::max(tolerance*.1,area*1e-7);
}

bool AppendSolidShadows(const TopoDS_Shape& obstacle, const std::vector<ContactPatch>& patches,
    const FittedContactPaths& paths, double tolerance, Cutters& cutters, double& error)
{
    // The obstacle itself removes its occupied interval. Remove the
    // downstream shadow of every exit so material cannot restart behind it.
    cutters.Append(obstacle);
    for (const auto& patch : patches) {
        const auto direction=ReadCrossing(patch.region,patch.target,paths);
        if (direction==Crossing::Uncertain) return false;
        if (direction==Crossing::Entry) continue;
        const auto shadow=FittedContactShadow(patch.region,paths,tolerance,error);
        if (!shadow || !CheckedSolid(*shadow,tolerance)) return false;
        cutters.Append(*shadow);
    }
    return true;
}

std::optional<TopoDS_Shape> CheckedCut(const TopoDS_Shape& stock, const Cutters& tools)
{
    Cutters arguments;
    arguments.Append(stock);
    BRepAlgoAPI_Cut cut;
    cut.SetArguments(arguments);
    cut.SetTools(tools);
    cut.SetNonDestructive(true);
    cut.SetRunParallel(true);
    cut.Build();
    if (!cut.IsDone() || cut.HasErrors() || cut.HasWarnings() || !BRepCheck_Analyzer(cut.Shape()).IsValid())
        return {};
    return cut.Shape();
}

std::optional<TopoDS_Shape> CutMaterial(const TopoDS_Shape& stock, const Cutters& tools)
{
    if (tools.IsEmpty()) return stock;
    if (auto combined=CheckedCut(stock,tools)) return combined;
    if (tools.Size()==1) return {};
    // The downstream tools can overlap near their artificial end caps.
    // Subtract the same union in successive operations if simultaneous
    // intersection leaves invalid topology or Boolean warnings.
    auto remaining=stock;
    for (const auto& tool : tools) {
        Cutters single;
        single.Append(tool);
        auto cut=CheckedCut(remaining,single);
        if (!cut) return {};
        remaining=std::move(*cut);
    }
    return remaining;
}

double RootedArea(const TopoDS_Shape& solid, const TopoDS_Face& start)
{
    TopLoc_Location location;
    const auto support=BRep_Tool::Surface(start,location);
    double area=0.;
    for (TopExp_Explorer it(solid,TopAbs_FACE);it.More();it.Next()) {
        const auto face=TopoDS::Face(it.Current());
        TopLoc_Location faceLocation;
        if (BRep_Tool::Surface(face,faceLocation)==support && faceLocation==location) area+=TrimArea(face);
    }
    return area;
}

enum class RootValidation { Tighten, KeepValid };

std::optional<TopoDS_Shape> RootedMaterial(const TopoDS_Shape& cut, const TopoDS_Shape& stock,
    const TopoDS_Face& start, double tolerance, RootValidation validation)
{
    const double startArea=RootedArea(stock,start);
    if (!(startArea>0.) || !std::isfinite(startArea)) return {};
    BRep_Builder builder;
    TopoDS_Compound kept;
    builder.MakeCompound(kept);
    double rootedArea=0.;
    for (TopExp_Explorer it(cut,TopAbs_SOLID);it.More();it.Next()) {
        const auto& piece=it.Current();
        const double expected=RootedArea(piece,start);
        // Detached fragments on the far side of the stops were never reached
        // by material travelling from the source.
        if (expected<=tolerance*tolerance) continue;
        BRepClass3d_SolidClassifier classifier(piece);
        classifier.PerformInfinitePoint(tolerance);
        if (classifier.State()==TopAbs_IN) {
            // A Boolean can return a reversed complement with a source
            // face. Confirm its unbounded interior and signed volume before
            // excluding it. The retained pieces must still cover the start.
            GProp_GProps signedMass;
            VolumeProperties(piece,signedMass);
            const double volume=signedMass.Mass();
            if (!std::isfinite(volume) || volume>=0.) return {};
            continue;
        }
        if (classifier.State()!=TopAbs_OUT) return {};
        // An already validated shadow cut can need its existing edge tolerances
        // at a near-tangent join. Use the same export check either way.
        const bool valid = validation == RootValidation::KeepValid && CheckedSolid(piece,tolerance);
        const auto checked = valid ? piece : TightenContactTolerances(BRepBuilderAPI_Copy(piece,true,false).Shape());
        BRepAlgoAPI_Common common;
        if (!Perform(common,checked,start) || common.HasWarnings() || (!valid && !CheckedSolid(checked,tolerance)))
            return {};
        const double reached=TrimArea(common.Shape());
        if (!(reached>0.) || std::abs(reached-expected)>tolerance*std::sqrt(expected)) return {};
        for (TopoDS_Iterator previous(kept);previous.More();previous.Next())
            if (OverlapsSolid(checked,previous.Value(),tolerance)) return {};
        rootedArea+=reached;
        builder.Add(kept,checked);
    }
    if (!(rootedArea>0.) || std::abs(rootedArea-startArea)>tolerance*std::sqrt(startArea)) return {};
    return kept;
}

void ReportFittedProjection(double error, std::string& correctionReport)
{
    std::ostringstream report;
    report<<"\n停止面の境界の投影誤差（標本最大 "<<std::scientific<<std::setprecision(2)<<error<<" mm）。";
    correctionReport+=report.str();
}

bool ParallelToFittedPaths(const TopoDS_Face& face, const FittedContactPaths& paths)
{
    const BRepAdaptor_Surface surface(face);
    if (surface.GetType() != GeomAbs_Plane) return false;
    const gp_Vec normal(surface.Plane().Axis().Direction());
    // Matching spline bases and weights make each path direction a weighted
    // combination of the pole displacements.
    for (int u = 1; u <= paths.start->NbUPoles(); ++u) {
        for (int v = 1; v <= paths.start->NbVPoles(); ++v) {
            const gp_Vec travel(paths.start->Pole(u,v), paths.opposite->Pole(u,v));
            if (std::abs(normal.Dot(travel)) > Precision::Angular() * travel.Magnitude()) return false;
        }
    }
    return true;
}
} // namespace

std::optional<StoppedShape> TryFittedThicknessContact(const TopoDS_Shape& nominal, const CorrectedFitBoundary& fit,
    const std::vector<ContactStopTarget>& requested, double tolerance, std::string& correctionReport)
try {
    const auto paths=MakeFittedContactPaths(fit);
    const auto targets=ReadTargets(requested);
    if (!paths || !targets) return {};
    TopoDS_Shape stock;
    const Target* occupied=nullptr;
    StoppedShape result;
    for (const auto& target : *targets) {
        if (target.shape.ShapeType()!=TopAbs_SOLID) continue;
        const auto trimmed=TrimOccupiedFittedStart(fit,TopoDS::Solid(target.shape),tolerance);
        if (!trimmed) continue;
        if (occupied) return {};
        occupied=&target;
        stock=*trimmed;
        AddContactOwner(result.contactOwners,target.owner);
    }
    if (!occupied) return {};

    Cutters cutters;
    double error=0.;
    for (const bool solid : {false,true}) {
        for (const auto& target : *targets) {
            if (&target==occupied || (target.shape.ShapeType()==TopAbs_SOLID)!=solid) continue;
            const auto patches=ContactRegions(stock,target.shape);
            if (!patches) return {};
            if (patches->empty()) continue;
            AddContactOwner(result.contactOwners,target.owner);
            if (solid) {
                if (!AppendSolidShadows(target.shape,*patches,*paths,tolerance,cutters,error)) return {};
                continue;
            }
            for (const auto& patch : *patches)
                if (!AppendSheetShadows(patch.region,*paths,tolerance,cutters,error)) return {};
        }
    }
    const auto cut=CutMaterial(stock,cutters);
    if (!cut) return {};
    const auto rooted=RootedMaterial(*cut,stock,fit.source,tolerance,RootValidation::Tighten);
    if (!rooted) return {};
    for (const auto& target : *targets)
        if (target.shape.ShapeType()==TopAbs_SOLID && OverlapsSolid(*rooted,target.shape,tolerance)) return {};
    result.shape=*rooted;
    result.changed=!result.shape.IsSame(nominal);
    ReportFittedProjection(error,correctionReport);
    return result;
} catch (const Standard_Failure&) {
    return {};
}

std::optional<StoppedShape> TryFittedContactAfterPartialStart(const TopoDS_Shape& stock, const TopoDS_Face& start,
    const CorrectedFitBoundary& fit, const std::vector<ContactStopTarget>& requested, double tolerance,
    std::string& correctionReport)
try {
    const auto paths = MakeFittedContactPaths(fit);
    const auto targets = ReadTargets(requested);
    if (!paths || !targets) return {};

    Cutters cutters;
    StoppedShape result;
    double error = 0.;
    for (const auto& target : *targets) {
        if (target.shape.ShapeType() == TopAbs_SOLID) {
            TopoDS_Shape occupied;
            // The first crossing of a closed obstacle is an entry if the
            // remaining material starts outside it. All later shadows are redundant.
            if (InsidePatch(target.shape, start, tolerance, occupied, true, false, true) != Contact::None)
                return {};
        }
        for (TopExp_Explorer faces(target.shape, TopAbs_FACE); faces.More(); faces.Next()) {
            const auto face = TopoDS::Face(faces.Current());
            if (ParallelToFittedPaths(face, *paths)) continue;
            TopoDS_Shape inside;
            const auto contact = InsidePatch(stock, face, tolerance, inside);
            if (contact == Contact::Failed) return {};
            if (contact == Contact::None) continue;
            AddContactOwner(result.contactOwners, target.owner);
            for (TopExp_Explorer patches(inside, TopAbs_FACE); patches.More(); patches.Next()) {
                if (!AppendSheetShadows(TopoDS::Face(patches.Current()), *paths, tolerance, cutters, error))
                    return {};
            }
        }
    }
    if (cutters.IsEmpty()) {
        result.shape = stock;
    } else {
        const auto cut = CutMaterial(stock, cutters);
        if (!cut) return {};
        const auto rooted = RootedMaterial(*cut, stock, start, tolerance, RootValidation::KeepValid);
        if (!rooted) return {};
        result.shape = *rooted;
        result.changed = true;
    }
    for (const auto& target : *targets) {
        if (target.shape.ShapeType() == TopAbs_SOLID && OverlapsSolid(result.shape, target.shape, tolerance))
            return {};
        if (!result.changed || target.shape.ShapeType() == TopAbs_SOLID) continue;
        for (TopExp_Explorer faces(target.shape, TopAbs_FACE); faces.More(); faces.Next()) {
            const auto face = TopoDS::Face(faces.Current());
            if (ParallelToFittedPaths(face, *paths)) continue;
            TopoDS_Shape inside;
            if (InsidePatch(result.shape, face, tolerance, inside) != Contact::None)
                return {};
        }
    }
    if (result.changed) ReportFittedProjection(error, correctionReport);
    return result;
} catch (const Standard_Failure&) {
    return {};
}
} // namespace kachakacha::v2::kernel::detail
#endif
