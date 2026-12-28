#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctTrimmedExtents.h"
#include "kachakacha/kernel/OcctTessellate.h"
#include "kachakacha/kernel/OcctSolidExport.h"
#include <sstream>
#include <cstdint>
#include <cstring>
#include <limits>
#include <algorithm>
#include <cmath>
#include <array>
#include <functional>
#include <iomanip>
#include <unordered_map>
#include <deque>
#include <mutex>
#include <optional>
#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctCurveConversion.h"
#include "kachakacha/kernel/OcctBoundaryCurves.h"
#include "kachakacha/kernel/OcctStlPlanarTips.h"
#include "kachakacha/kernel/OcctStepRoundTrip.h"
#include <set>
#include <BRepTools.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <TopoDS_Vertex.hxx>
#include <BRep_Builder.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <ShapeUpgrade_ShapeDivideClosed.hxx>
#include <ShapeUpgrade_ShapeDivideContinuity.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepCheck_Shell.hxx>
#include <BRep_Tool.hxx>
#include <GeomAPI_ProjectPointOnSurf.hxx>
#include <Geom_OffsetSurface.hxx>
#include <Geom_Surface.hxx>
#include <Precision.hxx>
#include <STEPControl_Writer.hxx>
#include <STEPControl_Reader.hxx>
#include <HeaderSection_FileDescription.hxx>
#include <TCollection_HAsciiString.hxx>
#include <string_view>
#include <StepData_Protocol.hxx>
#include <StepData_StepModel.hxx>
#include <StepData_StepWriter.hxx>
#include <XSControl_WorkSession.hxx>
#include <ShapeAnalysis_ShapeTolerance.hxx>
#include <ShapeFix_ShapeTolerance.hxx>
#include <Standard_Failure.hxx>
#include <BRepGProp.hxx>
#include <BRepLib.hxx>
#include "kachakacha/kernel/OcctMassProperties.h"
#include <GProp_GProps.hxx>
#include <BRepBndLib.hxx>
#include <Bnd_Box.hxx>
#include <IFSelect_ReturnStatus.hxx>
#include <Interface_Static.hxx>
#include <TopExp_Explorer.hxx>
#include <TopExp.hxx>
#include <TopLoc_Location.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Iterator.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Shape.hxx>
#include <gp_Ax3.hxx>
#include <gp_Dir.hxx>
#include <gp_Vec.hxx>
#include <gp_Pnt.hxx>
#include <gp_Trsf.hxx>
#endif
namespace kachakacha::v2::kernel {
using namespace geometry;
using modeling::KernelShapeHandle;
using base::Result;
Result<std::vector<std::vector<CurveSegment>>> OutputBoundaryWires(KernelShapeHandle handle, double tolerance) {
    using Out = Result<std::vector<std::vector<CurveSegment>>>;
#ifdef KACHACAD_V2_WITH_OCCT
    try {
        TopoDS_Shape shape;
        if (!LookupShape(handle, shape) || shape.IsNull())
            return Out::Failure(base::MakeError("EXP-P001", "出力する実形状がありません。", {}));
        TopTools_IndexedMapOfShape edges;
        TopExp::MapShapes(shape, TopAbs_EDGE, edges);
        std::vector<std::vector<CurveSegment>> curves;
        double bound=0,squared=0;std::size_t samples=0;
        for (int i = 1; i <= edges.Extent(); ++i) {
            const auto edge = TopoDS::Edge(edges(i));
            if (BRep_Tool::Degenerated(edge)) continue;
            const auto curve = detail::BoundaryCurves(edge, tolerance);
            if (!curve.HasValue()) return Out::Failure(curve.Diagnostics());
            curves.push_back(curve.Value().curves);
            bound=std::max(bound,curve.Value().maxDeviationBoundMm);
            squared+=curve.Value().squaredDeviationMm;samples+=curve.Value().samples;
        }
        if (!curves.empty()) {
            std::vector<base::Diagnostic> diagnostics;
            if(samples) {
                std::ostringstream text;text<<std::setprecision(6)<<"境界ワイヤー：位置偏差の上限 "<<bound
                    <<" mm / RMS（標本） "<<std::sqrt(squared/samples)<<" mm";
                diagnostics.push_back(base::MakeInformation("EXP-I002",text.str()));
            }
            return Out::Success(std::move(curves),std::move(diagnostics));
        }
    } catch (...) {}
#else
    (void)handle; (void)tolerance;
#endif
    return Out::Failure(base::MakeError("EXP-P001", "全ての辺をワイヤーに変換できません。", {}));
}
Result<std::vector<CurveSegment>> OutputEdges(KernelShapeHandle handle,double tolerance) {
    using Out=Result<std::vector<CurveSegment>>;
    const auto wires=OutputBoundaryWires(handle,tolerance);if(!wires.HasValue())return Out::Failure(wires.Diagnostics());
    std::vector<CurveSegment> curves;for(const auto& wire:wires.Value())curves.insert(curves.end(),wire.begin(),wire.end());
    return Out::Success(std::move(curves),wires.Diagnostics());
}
namespace {
template<class T> Result<T> Failed() {return Result<T>::Failure(base::MakeError("EXP-P001","出力形状を作れません。","入力形状または配置基準を確認してください。"));}
using StlTriangle=std::array<Vector3,3>;
Vector3 StlPoint(Vector3 p) {
    return {static_cast<float>(p.x),static_cast<float>(p.y),static_cast<float>(p.z)};
}
bool Collapsed(const StlTriangle& t) {
    const double scale=std::max((t[1]-t[0]).LengthSquared(),(t[2]-t[0]).LengthSquared());
    return Cross(t[1]-t[0],t[2]-t[0]).LengthSquared()<=1e-24*scale*scale;
}
std::vector<StlTriangle> StlTriangles(const modeling::ShapeMesh& mesh,
    const std::vector<std::size_t>& internalFaces) {
    std::vector<StlTriangle> result,splits;
    for(const auto& t:mesh.triangles) {
        if (std::binary_search(internalFaces.begin(), internalFaces.end(), t.faceIndex)) continue;
        StlTriangle p{StlPoint(t.points[0]),StlPoint(t.points[1]),StlPoint(t.points[2])};
        if(!Collapsed(p)){result.push_back(p);continue;}
        if(p[0]==p[1]||p[1]==p[2]||p[2]==p[0])continue;
        std::size_t longest=0;
        for(std::size_t i=1;i<3;++i)
            if(Distance(p[i],p[(i+1)%3])>Distance(p[longest],p[(longest+1)%3]))longest=i;
        splits.push_back({p[longest],p[(longest+1)%3],p[(longest+2)%3]});
    }
    // A collinear triangle A-M-B can bridge an edge A-B to A-M/M-B.
    // Removing it alone creates a T-junction. Split its neighbour at the existing
    // point M, retaining orientation and geometry without filling any opening.
    for(const auto& split:splits) {
        const auto count=result.size();
        for(std::size_t index=0;index<count;++index) {
            const auto t=result[index];
            for(std::size_t i=0;i<3;++i) {
                const auto a=t[i],b=t[(i+1)%3],c=t[(i+2)%3];
                if(!((a==split[0]&&b==split[1])||(a==split[1]&&b==split[0])))continue;
                result[index]={a,split[2],c};result.push_back({split[2],b,c});break;
            }
        }
    }
    return result;
}
struct StlKeyHash {
    template<class Value, std::size_t Size>
    std::size_t operator()(const std::array<Value, Size>& key) const
    {
        std::size_t hash = 0;
        for (const auto value : key)
            hash ^= std::hash<Value>{}(value) + static_cast<std::size_t>(0x9e3779b97f4a7c15ULL)
                + (hash << 6) + (hash >> 2);
        return hash;
    }
};

using StlVertices = std::unordered_map<std::array<double,3>,std::size_t,StlKeyHash>;

std::string ClosedStlProblem(const std::vector<StlTriangle>& triangles,
    StlVertices* closedVertices = nullptr) {
    // Check exact coordinates per part, normally the floats to be serialized.
    // B-Rep validity alone can miss a boundary pinched along a coincident edge.
    StlVertices vertices;
    vertices.reserve(triangles.size()/2);
    struct Use {int count=0;int orientation=0;};
    std::unordered_map<std::array<std::size_t,2>,Use,StlKeyHash> edges;
    edges.reserve(triangles.size()+triangles.size()/2);
    double volume=0;
    for(const auto& triangle:triangles) {
        std::array<std::size_t,3> ids;
        for(std::size_t i=0;i<3;++i) {
            const auto p=triangle[i];
            if(!p.IsFinite())return "non-finite coordinate";
            ids[i]=vertices.emplace(std::array{p.x,p.y,p.z},vertices.size()).first->second;
        }
        volume+=Dot(triangle[0],Cross(triangle[1],triangle[2]))/6.0;
        for(std::size_t i=0;i<3;++i) {
            const auto a=ids[i],b=ids[(i+1)%3];
            if(a==b)return "collapsed edge";
            auto& use=edges[std::array{std::min(a,b),std::max(a,b)}];
            ++use.count;use.orientation+=a<b?1:-1;
        }
    }
    std::size_t open=0,nonmanifold=0,orientation=0;
    for(const auto& [edge,use]:edges) {
        if(use.count==1)++open;
        else if(use.count!=2)++nonmanifold;
        else if(use.orientation!=0)++orientation;
    }
    if(open||nonmanifold||orientation||!(volume>0))
        return "open="+std::to_string(open)+" nonmanifold="+std::to_string(nonmanifold)
            +" winding="+std::to_string(orientation)+" volume="+std::to_string(volume);
    if (closedVertices) *closedVertices = std::move(vertices);
    return {};
}

// Only diagnose a failed export. Never use the pre-rounding mesh to accept a file.
std::string StlClosureAdvice(const modeling::ShapeMesh& mesh,
    const std::vector<std::size_t>& internalFaces)
{
    constexpr auto fallback = "辺だけで接する部品や接合方向を確認してください。";
    std::vector<StlTriangle> original;
    original.reserve(mesh.triangles.size());
    for (const auto& triangle : mesh.triangles) {
        if (std::binary_search(internalFaces.begin(), internalFaces.end(), triangle.faceIndex)) continue;
        if (Collapsed(triangle.points)) return fallback;
        original.push_back(triangle.points);
    }
    if (!ClosedStlProblem(original).empty()) return fallback;

    std::unordered_map<std::array<double,3>,Vector3,StlKeyHash> first;
    first.reserve(original.size() / 2);
    for (const auto& triangle : original) {
        for (const auto& point : triangle) {
            const auto rounded = StlPoint(point);
            if (!rounded.IsFinite()) return fallback;
            const auto [it, inserted] = first.emplace(std::array{rounded.x, rounded.y, rounded.z}, point);
            if (inserted || it->second == point) continue;
            const double gap = Distance(it->second, point);
            if (!(gap > 0) || !std::isfinite(gap)) return fallback;
            std::ostringstream message;
            message << "STLの座標に丸めると、" << std::setprecision(6) << gap
                    << " mm 離れた2頂点が重なります。「基準点を面へ配置」で出力位置を原点付近に移して再試行してください。";
            return message.str();
        }
    }
    return fallback;
}
#ifdef KACHACAD_V2_WITH_OCCT
std::vector<std::size_t> StlInternalFaces(const TopoDS_Shape& shape)
{
    // Use the same face order as CollectTriangles. Internal splitter faces
    // are part of the native topology but do not bound any material.
    std::vector<std::size_t> indices;
    std::size_t index = 0;
    for (TopExp_Explorer faces(shape, TopAbs_FACE); faces.More(); faces.Next(), ++index) {
        const auto orientation = faces.Current().Orientation();
        if (orientation == TopAbs_INTERNAL || orientation == TopAbs_EXTERNAL) indices.push_back(index);
    }
    return indices;
}

std::vector<StlTriangle> RetryClosedStl(KernelShapeHandle handle, double deflection,
    const std::vector<std::size_t>& internalFaces) {
    auto triangles = StlTriangles(detail::BuildStlPlanarTipMesh(handle, deflection), internalFaces);
    if (ClosedStlProblem(triangles).empty()) return triangles;
    if (deflection <= 0.) return {};
    // A finer tessellation can use matching nodes along a trimmed edge.
    // A split with an internal face can leave short, nearly tangent edges.
    for (const double factor : {.8, .6, .4}) {
        const auto refined = BuildShapeMesh(handle, deflection * factor);
        if (refined.HasValue()) {
            triangles = StlTriangles(refined.Value(), internalFaces);
            if (ClosedStlProblem(triangles).empty()) return triangles;
        }
    }
    return {};
}

std::vector<StlTriangle> ClosedStlFromLocalCoordinates(const TopoDS_Shape& shape, double deflection,
    const std::vector<std::size_t>& internalFaces) {
    if (shape.Location().IsIdentity()) return {};
    const gp_Trsf transform = shape.Location().Transformation();
    if (transform.IsNegative() || std::abs(transform.ScaleFactor() - 1.) > 1e-12) return {};

    struct LocalShape {
        KernelShapeHandle handle;
        ~LocalShape() { ReleaseShape(handle); }
    };
    const LocalShape local{StoreShape(shape.Located(TopLoc_Location{}))};
    const auto mesh = BuildShapeMesh(local.handle, deflection);
    if (!mesh.HasValue()) return {};
    auto triangles = StlTriangles(mesh.Value(), internalFaces);
    if (!ClosedStlProblem(triangles).empty()) triangles = RetryClosedStl(local.handle, deflection, internalFaces);
    if (triangles.empty()) return {};

    // Meshing in the assembly coordinates can change the nodes at a seam.
    // Move a checked mesh rigidly and validate the coordinates as stored in STL.
    for (auto& triangle : triangles) {
        for (auto& point : triangle) point = StlPoint(FromPoint(ToPoint(point).Transformed(transform)));
        if (Collapsed(triangle)) return {};
    }
    if (!ClosedStlProblem(triangles).empty()) return {};
    return triangles;
}

bool ValidOutputShape(const TopoDS_Shape& shape)
{
    const bool parallel = TopExp_Explorer(shape, TopAbs_SOLID).More();
    return BRepCheck_Analyzer(shape, true, parallel).IsValid();
}

struct ValidatedStl {
    std::string key;
    std::string content;
    std::vector<base::Diagnostic> warnings;
    double volumeMm3;
    std::size_t shapeCount;
    double deflection;
};

constexpr std::size_t stlKeyLimit = 8 * 1024 * 1024;
constexpr std::size_t stlCacheLimit = 16 * 1024 * 1024;

struct StlCacheState {
    std::mutex mutex;
    std::optional<ValidatedStl> lastExport;
};

StlCacheState& StlCache()
{
    static StlCacheState state;
    return state;
}

bool HasStlCandidate(std::size_t shapeCount, double deflection)
{
    auto& cache = StlCache();
    std::lock_guard lock(cache.mutex);
    return cache.lastExport && cache.lastExport->shapeCount == shapeCount
        && cache.lastExport->deflection == deflection;
}

std::string StlKeyPrefix(double deflection)
{
    return std::isfinite(deflection)
        ? std::string(reinterpret_cast<const char*>(&deflection), sizeof(deflection)) : std::string{};
}

std::string OutputNativeBytes(const TopoDS_Shape& shape)
{
    if (shape.IsNull()) return {};
    std::ostringstream stream;
    BRepTools::Write(shape, stream, false, false, TopTools_FormatVersion_CURRENT);
    return stream ? std::move(stream).str() : std::string{};
}

struct PlacedOutputChecks {
    std::mutex mutex;
    std::deque<std::string> validated;
    std::size_t bytes = 0;
};

bool ValidPlacedOutputShape(const TopoDS_Shape& shape)
{
    // A placed result is still an independent native copy. Only reuse its
    // validation when the complete, oriented BRep matches a checked result.
    constexpr std::size_t limit = 8 * 1024 * 1024;
    static PlacedOutputChecks checks;
    std::string key;
    try {
        key = OutputNativeBytes(shape);
    } catch (...) {
        return ValidOutputShape(shape);
    }
    if (key.empty() || key.size() > limit) return ValidOutputShape(shape);
    {
        std::lock_guard lock(checks.mutex);
        if (std::ranges::find(checks.validated, key) != checks.validated.end()) return true;
    }
    if (!ValidOutputShape(shape)) return false;
    std::lock_guard lock(checks.mutex);
    if (std::ranges::find(checks.validated, key) != checks.validated.end()) return true;
    while (!checks.validated.empty() && (checks.validated.size() >= 8 || checks.bytes + key.size() > limit)) {
        checks.bytes -= checks.validated.front().size();
        checks.validated.pop_front();
    }
    try {
        checks.validated.push_back(std::move(key));
        checks.bytes += checks.validated.back().size();
    } catch (...) {
        // The completed validation remains usable if the cache cannot grow.
    }
    return true;
}

void AppendStlKey(std::string& key, const std::string& bytes)
{
    key += std::to_string(bytes.size()) + ":";
    if (bytes.empty() || key.size() > stlKeyLimit || bytes.size() > stlKeyLimit - key.size()) {
        key.clear();
        return;
    }
    key += bytes;
}

std::string StlKey(const std::vector<KernelShapeHandle>& handles, double deflection)
{
    try {
        auto key = StlKeyPrefix(deflection);
        for (const auto handle : handles) {
            TopoDS_Shape shape;
            if (key.empty() || !LookupShape(handle, shape)) return {};
            AppendStlKey(key, OutputNativeBytes(shape));
        }
        return key;
    } catch (...) {
        return {};
    }
}

std::optional<Result<std::string>> CachedStl(const std::string& key, double* volume)
{
    if (key.empty()) return std::nullopt;
    auto& cache = StlCache();
    std::lock_guard lock(cache.mutex);
    if (!cache.lastExport || cache.lastExport->key != key) return std::nullopt;
    if (volume) *volume = cache.lastExport->volumeMm3;
    return Result<std::string>::Success(cache.lastExport->content, cache.lastExport->warnings);
}

void CacheStl(ValidatedStl entry)
{
    auto& cache = StlCache();
    std::lock_guard lock(cache.mutex);
    cache.lastExport = std::move(entry);
}

struct StepSolidFacts {
    int count=0;
    int firstInvalidSolid=0;
    double volume=0;
    mutable Bnd_Box bounds;
    std::vector<TopoDS_Shape> solids;
    bool valid=true;
    void Add(const TopoDS_Shape& shape, const SolidExportCheck* checked=nullptr,
        const std::function<std::optional<double>(const TopoDS_Shape&)>& recoverVolume={}) {
        const auto first=solids.size();
        for(TopExp_Explorer e(shape,TopAbs_SOLID);e.More();e.Next()) {
            ++count;
            // A broken imported pcurve can make integration take minutes.
            // Reject invalid topology before attempting any mass/extrema work.
            if(!checked&&!ValidOutputShape(e.Current())) {
                valid=false;
                firstInvalidSolid=count;
                for(e.Next();e.More();e.Next()) ++count;
                return;
            }
            solids.push_back(e.Current());
        }
        if(checked) { volume+=checked->volumeMm3; valid=valid&&checked->Ok(); return; }
        for(std::size_t i=first;i<solids.size();++i) {
            double component=0.;
            try {
                GProp_GProps props;detail::VolumeProperties(solids[i],props);
                component=props.Mass();
            } catch (const Standard_Failure&) {
                const auto measured = recoverVolume ? recoverVolume(solids[i]) : std::nullopt;
                if (!measured) throw;
                component=*measured;
            }
            volume+=component;valid=valid&&component>0;
        }
    }
    void MeasureBounds() const {
        if(!bounds.IsVoid()) return;
        for(const auto& solid:solids) BRepBndLib::AddOptimal(solid,bounds,false,false);
    }
};
struct ValidatedStep { std::string key, content; };
std::deque<ValidatedStep>& StepCache() { static std::deque<ValidatedStep> entries; return entries; }
std::mutex& StepCacheMutex() { static std::mutex mutex; return mutex; }
std::string StepKey(const std::vector<KernelShapeHandle>& handles) {
    std::string key = "checked-step-v1:" + std::to_string(handles.size());
    for (const auto name : {"write.step.schema", "write.step.unit", "write.step.assembly",
            "write.step.product.name", "write.surfacecurve.mode", "write.precision.mode",
            "write.precision.val", "read.surfacecurve.mode", "read.precision.mode",
            "read.precision.val", "read.maxprecision.mode", "read.maxprecision.val"}) {
        const auto value = Interface_Static::CVal(name);
        const std::string option = value ? value : "";
        key += ":" + std::to_string(option.size()) + ":" + option;
    }
    for (const auto handle : handles) {
        TopoDS_Shape shape; if (!LookupShape(handle, shape)) return {};
        std::ostringstream stream; BRepTools::Write(shape, stream); const auto bytes = stream.str();
        key += ":" + std::to_string(bytes.size()) + ":" + bytes;
    }
    return key;
}
std::optional<std::string> CachedStep(const std::string& key) {
    std::lock_guard<std::mutex> lock(StepCacheMutex());
    for (const auto& entry : StepCache()) if (entry.key == key) return entry.content;
    return std::nullopt;
}
void CacheStep(const std::string& key, const std::string& content) {
    constexpr std::size_t limit = 16 * 1024 * 1024;
    std::size_t total = key.size() + content.size();
    if (key.empty() || total > limit) return;
    std::lock_guard<std::mutex> lock(StepCacheMutex()); auto& entries = StepCache();
    for (const auto& entry : entries) total += entry.key.size() + entry.content.size();
    while (!entries.empty() && (entries.size() >= 4 || total > limit)) {
        total -= entries.front().key.size() + entries.front().content.size(); entries.pop_front();
    }
    entries.push_back({key, content});
}
bool StepVolumesAgree(double sourceVolume, double restoredVolume)
{
    return std::abs(restoredVolume-sourceVolume)<=std::max(.001,sourceVolume*1e-5);
}

bool StepBoundsAgree(const StepSolidFacts& source, const StepSolidFacts& restored, std::string& reason)
{
    source.MeasureBounds();restored.MeasureBounds();
    double a[6],b[6];source.bounds.Get(a[0],a[1],a[2],a[3],a[4],a[5]);
    restored.bounds.Get(b[0],b[1],b[2],b[3],b[4],b[5]);
    for(int i=0;i<6;++i)if(std::abs(a[i]-b[i])>1e-4){
        // Native support rectangles can change when STEP reparameterizes a
        // trimmed spline. Compare material extents before calling that a change
        // of shape. Keep the same threshold and reject unmeasurable geometry.
        const auto extent=[i](const std::vector<TopoDS_Shape>& solids)->std::optional<double> {
            std::optional<double> value;
            for(const auto& solid:solids) {
                const auto measured=detail::TrimmedCoordinateExtent(solid,i);
                if(!measured)return std::nullopt;
                value=!value?*measured:(i<3?std::min(*value,*measured):std::max(*value,*measured));
            }
            return value;
        };
        const auto actualSource=extent(source.solids),actualRestored=extent(restored.solids);
        if(!actualSource||!actualRestored
            ||std::abs(*actualSource-*actualRestored)+2*detail::kTrimmedExtentPrecisionMm>1e-4) {
            reason+=" bound["+std::to_string(i)+"]="+std::to_string(a[i])+"/"+std::to_string(b[i]);return false;
        }
    }
    return true;
}

bool StepComponentsAgree(const StepSolidFacts& source, const StepSolidFacts& restored, std::string& reason)
{
    for (std::size_t i=0; i<source.solids.size(); ++i) {
        TopoDS_Iterator shells(restored.solids[i]);
        if (!shells.More()) return false;
        for (; shells.More(); shells.Next()) {
            if (shells.Value().ShapeType()!=TopAbs_SHELL
                || BRepCheck_Shell(TopoDS::Shell(shells.Value())).Closed(false)!=BRepCheck_NoError) {
                reason+=" open shell in solid "+std::to_string(i+1);
                return false;
            }
        }
        // The compound is visited in transfer order. Require each occurrence
        // to pass independently so opposite volume changes cannot cancel.
        if (source.solids.size()==1) return true;
        StepSolidFacts before, after;
        before.Add(source.solids[i]);
        after.Add(restored.solids[i]);
        std::string boundsReason;
        if (!before.valid || !after.valid || !StepVolumesAgree(before.volume,after.volume)
            || !StepBoundsAgree(before,after,boundsReason)) {
            reason+=" solid "+std::to_string(i+1)+" volume="+std::to_string(before.volume)
                +"/"+std::to_string(after.volume)+boundsReason;
            return false;
        }
    }
    return true;
}

enum class StepRealPrecision { Default, RoundTrip };

struct StepReadback {
    std::string reason;
    std::vector<TopoDS_Shape> solids;
};

bool StepRetainsSolids(const std::string& content, const StepSolidFacts& source,
    STEPControl_Writer& writer, const std::vector<detail::StepSourceEdge>& edges, StepReadback& readback,
    StepRealPrecision precision, bool verifyBoundaries) {
    auto& reason = readback.reason;
    readback.solids.clear();
    try {
    if(!source.count)return true; // Explicit surface/curve exports remain supported.
    STEPControl_Reader reader;std::istringstream in(content);
    if(reader.ReadStream("output-validation.step",in)!=IFSelect_RetDone||!reader.TransferRoots())return false;
    std::optional<detail::StepSourceEdges> originalEdges;
    std::set<int> remeasuredGroups;
    auto recoverVolume = [&](const TopoDS_Shape& solid) -> std::optional<double> {
        if (verifyBoundaries || edges.empty()) return std::nullopt;
        if (!originalEdges) originalEdges = detail::IndexWrittenStepEdges(writer, edges);
        return detail::MeasureCertifiedStepVolume(reader, solid, *originalEdges, remeasuredGroups);
    };
    const auto imported = reader.OneShape();
    StepSolidFacts restored;
    restored.Add(imported, nullptr, recoverVolume);
    reason="valid="+std::to_string(restored.valid)+" solids="+std::to_string(source.count)+"/"+std::to_string(restored.count);
    if (restored.firstInvalidSolid) {
        reason+=" 再読込した"+std::to_string(restored.firstInvalidSolid)+"番目の立体が形状検査を通りません。";
        return false;
    }
    reason+=" volume="+std::to_string(source.volume)+"/"+std::to_string(restored.volume);
    const bool retained = restored.valid && restored.count==source.count && StepVolumesAgree(source.volume,restored.volume)
        && StepBoundsAgree(source,restored,reason)
        && ((!verifyBoundaries && precision==StepRealPrecision::Default) || StepComponentsAgree(source,restored,reason));
    if (!retained) return false;
    if (verifyBoundaries) {
        if (!originalEdges) originalEdges = detail::IndexWrittenStepEdges(writer, edges);
        if (!detail::VerifyStepBoundaryEdges(reader, imported, *originalEdges)) {
            reason += " 元の境界と再読込後の境界の一致を確認できません。";
            return false;
        }
    }
    readback.solids = std::move(restored.solids);
    return true;
    }catch(const Standard_Failure& failure){reason=failure.GetMessageString();return false;}
}

bool WriteStepText(STEPControl_Writer& writer, std::ostream& out, StepRealPrecision precision)
{
    if (precision==StepRealPrecision::Default) return writer.WriteStream(out)==IFSelect_RetDone;
    const auto protocol=occ::down_cast<StepData_Protocol>(writer.WS()->Protocol());
    if (protocol.IsNull()) return false;
    StepData_StepWriter precise(writer.Model());
    // A double needs up to seventeen significant digits to survive the
    // decimal transfer. Keep the library's default format on the normal path.
    precise.FloatWriter().SetFormat("%.16E");
    precise.SendModel(protocol);
    return precise.Print(out) && out.good();
}

std::optional<std::string> CheckedStepText(const std::vector<TopoDS_Shape>& shapes, bool divide,
    const StepSolidFacts& source, StepReadback& readback, StepRealPrecision precision=StepRealPrecision::Default,
    std::optional<double> nativeUncertainty=std::nullopt, bool verifyAllEdges=false) {
    STEPControl_Writer writer;
    if (nativeUncertainty) writer.SetTolerance(*nativeUncertainty);
    BRep_Builder builder;TopoDS_Compound selection;builder.MakeCompound(selection);
    TopoDS_Shape single;
    for(auto shape:shapes) {
        BRepBuilderAPI_Copy exportCopy(shape,true,false);shape=exportCopy.Shape();
        bool composite=false;
        if(divide)for(TopExp_Explorer e(shape,TopAbs_FACE);e.More()&&!composite;e.Next()) {
            BRepAdaptor_Surface surface(TopoDS::Face(e.Current()));
            composite=surface.NbUIntervals(GeomAbs_C3)>1||surface.NbVIntervals(GeomAbs_C3)>1;
        }
        if(composite) {
            // Exact subdivision of an export copy preserves spline continuity
            // spans explicitly so STEP read-back can integrate them accurately.
            BRepBuilderAPI_Copy copy(shape,true,false);
            ShapeUpgrade_ShapeDivideContinuity split(copy.Shape());
            split.SetSurfaceCriterion(GeomAbs_C3);split.SetBoundaryCriterion(GeomAbs_C3);
            split.SetPCurveCriterion(GeomAbs_C3);split.SetTolerance(1e-7);
            split.SetSurfaceSegmentMode(true);split.Perform();
            if(split.Result().IsNull()||!ValidOutputShape(split.Result()))return std::nullopt;
            shape=split.Result();
        }
        single=shape;builder.Add(selection,shape);
    }
    // Transfer the complete forest once. Repeated Transfer calls reprocess an
    // ever-growing STEP model; a compound keeps separate solids without fusing.
    const auto forest = shapes.size() == 1 ? single : TopoDS_Shape(selection);
    const auto edges = divide ? std::vector<detail::StepSourceEdge>{} : detail::CollectStepSourceEdges(forest);
    if (writer.Transfer(forest, STEPControl_AsIs) != IFSelect_RetDone) return std::nullopt;
    std::ostringstream out;
    if (!WriteStepText(writer,out,precision)) return std::nullopt;
    auto content = std::move(out).str();
    if (!StepRetainsSolids(content, source, writer, edges, readback, precision, verifyAllEdges || nativeUncertainty.has_value()))
        return std::string{};
    return content;
}

std::optional<double> NativeOffsetStepUncertainty(const TopoDS_Shape& solid)
{
    double uncertainty = Precision::Confusion();
    for (TopExp_Explorer faces(solid, TopAbs_FACE); faces.More(); faces.Next()) {
        const auto face = TopoDS::Face(faces.Current());
        const auto offset = occ::down_cast<Geom_OffsetSurface>(BRep_Tool::Surface(face));
        if (offset.IsNull()) continue;
        if (offset->BasisSurface()->Continuity() == GeomAbs_C0
            || offset->IsUClosed() || offset->IsVClosed()) return std::nullopt;
        for (TopExp_Explorer edges(face, TopAbs_EDGE); edges.More(); edges.Next()) {
            const double tolerance = BRep_Tool::Tolerance(TopoDS::Edge(edges.Current()));
            if (!std::isfinite(tolerance)) return std::nullopt;
            uncertainty = std::max(uncertainty, tolerance);
        }
    }
    if (uncertainty > Precision::Confusion()) return uncertainty;
    return std::nullopt;
}

std::vector<TopoDS_Shape> ReparameterizeStepBoundaries(const std::vector<TopoDS_Shape>& shapes)
{
    auto candidates = shapes;
    ShapeAnalysis_ShapeTolerance tolerances;
    bool changed = false;
    for (auto& candidate : candidates) {
        if (!TopExp_Explorer(candidate, TopAbs_SOLID).More()) continue;
        const double allowed = std::max(1.e-7, tolerances.Tolerance(candidate, 1));
        BRepBuilderAPI_Copy copy(candidate, true, false);
        auto repaired = copy.Shape();
        BRepLib::SameParameter(repaired, 1.e-7, true);
        if (tolerances.Tolerance(repaired, 1) > allowed || !BRepCheck_Analyzer(repaired).IsValid()) continue;
        candidate = std::move(repaired);
        changed = true;
    }
    return changed ? candidates : std::vector<TopoDS_Shape>{};
}

bool CheckTrimCopy(const TopoDS_Shape& original, const TopoDS_Shape& copy)
{
    // SameParameter may change the surface-space representation. Do not
    // accept new tolerances or a change of the spatial boundary with it.
    const auto edges = detail::CollectStepSourceEdges(original);
    const auto aligned = detail::CollectStepSourceEdges(copy);
    if (edges.empty() || edges.size() != aligned.size()) return false;
    for (std::size_t i = 0; i < edges.size(); ++i) {
        if (!(aligned[i].toleranceMm <= edges[i].toleranceMm)
            || !detail::StepEdgeDistanceBound(edges[i].locatedEdge, aligned[i].locatedEdge,
                std::min(Precision::Confusion(), edges[i].toleranceMm))) return false;
    }
    const auto tolerance = [](const TopoDS_Shape& s) {
        return s.ShapeType() == TopAbs_FACE ? BRep_Tool::Tolerance(TopoDS::Face(s))
                                            : BRep_Tool::Tolerance(TopoDS::Vertex(s));
    };
    for (auto type : {TopAbs_FACE, TopAbs_VERTEX}) {
        TopExp_Explorer a(original, type), b(copy, type);
        while (a.More() && b.More()) {
            const double limit = tolerance(a.Current());
            const double value = tolerance(b.Current());
            // SameParameter can round 1e-7 up by two representable steps.
            // Restore that vertex on the private copy, then check the
            // exact original limit and validate the complete copy anew.
            if (type == TopAbs_VERTEX && value > limit
                && value <= std::nextafter(std::nextafter(limit, value), value)) {
                ShapeFix_ShapeTolerance().LimitTolerance(b.Current(), limit, limit, TopAbs_VERTEX);
            }
            if (!(tolerance(b.Current()) <= limit)) return false;
            a.Next();
            b.Next();
        }
        if (a.More() || b.More()) return false;
    }
    return true;
}

std::optional<std::string> RetryStepTrim(const std::vector<TopoDS_Shape>& shapes, const StepSolidFacts& source,
    bool cylinderOnly)
{
    // Only a single strictly valid native solid can qualify. A failed
    // transfer must not conceal an existing trim fault or a mixed batch.
    if (shapes.size() != 1 || shapes.front().ShapeType() != TopAbs_SOLID) return std::nullopt;
    try {
        if (!BRepCheck_Analyzer(shapes.front(), true, true, true).IsValid()) return std::nullopt;
        const auto aligned = cylinderOnly
            ? std::vector<TopoDS_Shape>{detail::CylinderStepCopy(shapes.front())}
            : ReparameterizeStepBoundaries(shapes);
        if (aligned.empty() || aligned.front().IsNull() || !CheckTrimCopy(shapes.front(), aligned.front())
            || !BRepCheck_Analyzer(aligned.front(), true, true, true).IsValid()) return std::nullopt;
        StepReadback checked;
        auto bytes = CheckedStepText(aligned, false, source, checked,
            StepRealPrecision::RoundTrip, std::nullopt, true);
        if (!bytes || bytes->empty() || checked.solids.size() != 1 || detail::StepTrimProblem(checked.solids))
            return std::nullopt;
        return bytes;
    } catch (const Standard_Failure&) {
        return std::nullopt;
    }
}

bool HasPeriodicFaceSeam(const TopoDS_Shape& shape)
{
    for (TopExp_Explorer faces(shape, TopAbs_FACE); faces.More(); faces.Next()) {
        const auto& face = TopoDS::Face(faces.Current());
        const BRepAdaptor_Surface surface(face);
        if (!surface.IsUPeriodic() && !surface.IsVPeriodic()) continue;
        for (TopExp_Explorer edges(face, TopAbs_EDGE); edges.More(); edges.Next()) {
            if (BRep_Tool::IsClosed(TopoDS::Edge(edges.Current()), face)) return true;
        }
    }
    return false;
}

std::vector<TopoDS_Shape> DivideClosedStepFaces(const std::vector<TopoDS_Shape>& shapes)
{
    auto candidates = shapes;
    ShapeAnalysis_ShapeTolerance tolerances;
    bool changed = false;
    for (auto& candidate : candidates) {
        if (!TopExp_Explorer(candidate, TopAbs_SOLID).More() || !HasPeriodicFaceSeam(candidate)) continue;
        const double allowed = std::max(1.e-7, tolerances.Tolerance(candidate, 1));
        BRepBuilderAPI_Copy copy(candidate, true, false);
        ShapeUpgrade_ShapeDivideClosed split(copy.Shape());
        split.SetNbSplitPoints(1);
        split.SetPrecision(1.e-7);
        split.SetMaxTolerance(allowed);
        if (!split.Perform()) continue;
        const auto result = split.Result();
        if (result.IsNull() || tolerances.Tolerance(result, 1) > allowed
            || !ValidOutputShape(result)) continue;
        candidate = result;
        changed = true;
    }
    return changed ? candidates : std::vector<TopoDS_Shape>{};
}

gp_Trsf Placement(const OutputPlacement& placement) {
    gp_Trsf trsf;
    if(!placement.keepPosition) {
        const auto frame=[](const OutputFrame& f){return gp_Ax3(ToPoint(f.origin),gp_Dir(ToVector(f.normal)),gp_Dir(ToVector(f.xDirection)));};
        trsf.SetDisplacement(frame(placement.source),frame(placement.destination));
    }
    return trsf;
}
#endif
}
Result<std::string> CaptureOutputShape(KernelShapeHandle handle) {
#ifdef KACHACAD_V2_WITH_OCCT
    try {
        TopoDS_Shape shape;if(!LookupShape(handle,shape)||shape.IsNull()||!ValidOutputShape(shape))return Failed<std::string>();
        std::ostringstream out;BRepTools::Write(shape,out);return Result<std::string>::Success(out.str());
    }catch(...){return Failed<std::string>();}
#else
    (void)handle;return Failed<std::string>();
#endif
}
Result<KernelShapeHandle> RestoreOutputShape(const std::string& brep) {
#ifdef KACHACAD_V2_WITH_OCCT
    try {
        std::istringstream in(brep);TopoDS_Shape shape;BRep_Builder builder;BRepTools::Read(shape,in,builder);
        if(shape.IsNull()||!ValidOutputShape(shape))return Failed<KernelShapeHandle>();
        return Result<KernelShapeHandle>::Success(StoreShape(shape));
    }catch(...){return Failed<KernelShapeHandle>();}
#else
    (void)brep;return Failed<KernelShapeHandle>();
#endif
}
Result<KernelShapeHandle> PlaceOutputShape(KernelShapeHandle handle,const OutputPlacement& placement) {
#ifdef KACHACAD_V2_WITH_OCCT
    try {
        if(!placement.Valid())return Failed<KernelShapeHandle>();
        TopoDS_Shape shape;if(!LookupShape(handle,shape))return Failed<KernelShapeHandle>();
        if(placement.keepPosition)return Result<KernelShapeHandle>::Success(handle);
        // A frame placement is a proper rigid motion. Keep the private native
        // geometry in its original coordinates and move its location, rather
        // than rewriting every supporting surface and pcurve.
        BRepBuilderAPI_Copy copy(shape,true,false);
        if(!copy.IsDone())return Failed<KernelShapeHandle>();
        BRepBuilderAPI_Transform moved(copy.Shape(),Placement(placement),false);
        if(!moved.IsDone()||!ValidPlacedOutputShape(moved.Shape()))return Failed<KernelShapeHandle>();
        return Result<KernelShapeHandle>::Success(StoreShape(moved.Shape()));
    }catch(...){return Failed<KernelShapeHandle>();}
#else
    (void)handle;(void)placement;return Failed<KernelShapeHandle>();
#endif
}
Result<std::vector<CurveSegment>> PlaceOutputCurves(const std::vector<CurveSegment>& curves,const OutputPlacement& placement,double tolerance) {
    using Curves=std::vector<CurveSegment>;
#ifdef KACHACAD_V2_WITH_OCCT
    try {
        if(!placement.Valid())return Failed<Curves>();
        if(placement.keepPosition)return Result<Curves>::Success(curves);
        Curves result;
        for(const auto& curve:curves) {
            const auto edge=ToEdge(curve);if(!edge.HasValue())return Result<Curves>::Failure(edge.Diagnostics());
            BRepBuilderAPI_Transform moved(edge.Value(),Placement(placement),true);
            if(!moved.IsDone())return Failed<Curves>();
            const auto value=FromEdge(TopoDS::Edge(moved.Shape()),tolerance);
            if(!value.HasValue())return Result<Curves>::Failure(value.Diagnostics());
            result.push_back(value.Value());
        }
        return Result<Curves>::Success(std::move(result));
    }catch(...){return Failed<Curves>();}
#else
    (void)curves;(void)placement;(void)tolerance;return Failed<Curves>();
#endif
}
Result<KernelShapeHandle> OutputCurveShape(const std::vector<CurveSegment>& curves) {
#ifdef KACHACAD_V2_WITH_OCCT
    try {
        if(curves.empty())return Failed<KernelShapeHandle>();
        BRep_Builder builder;TopoDS_Compound shape;builder.MakeCompound(shape);
        for(const auto& curve:curves){const auto edge=ToEdge(curve);if(!edge.HasValue())return Result<KernelShapeHandle>::Failure(edge.Diagnostics());builder.Add(shape,edge.Value());}
        return Result<KernelShapeHandle>::Success(StoreShape(shape));
    }catch(...){return Failed<KernelShapeHandle>();}
#else
    (void)curves;return Failed<KernelShapeHandle>();
#endif
}
Result<OutputFrame> OutputSurfaceFrame(KernelShapeHandle handle,const Vector3& point) {
#ifdef KACHACAD_V2_WITH_OCCT
    try {
        TopoDS_Shape shape;if(!LookupShape(handle,shape)||!point.IsFinite())return Failed<OutputFrame>();
        OutputFrame result;double nearest=std::numeric_limits<double>::max();
        for(TopExp_Explorer e(shape,TopAbs_FACE);e.More();e.Next()) {
            const auto face=TopoDS::Face(e.Current());const auto surface=BRep_Tool::Surface(face);
            GeomAPI_ProjectPointOnSurf project(ToPoint(point),surface);
            if(project.NbPoints()==0||project.LowerDistance()>=nearest)continue;
            double u=0,v=0;project.LowerDistanceParameters(u,v);gp_Pnt p;gp_Vec du,dv;surface->D1(u,v,p,du,dv);
            auto normal=du.Crossed(dv);if(face.Orientation()==TopAbs_REVERSED)normal.Reverse();
            OutputFrame candidate{FromPoint(p),{normal.X(),normal.Y(),normal.Z()},{du.X(),du.Y(),du.Z()}};
            if(!candidate.Valid())continue;
            result=candidate;nearest=project.LowerDistance();
        }
        return nearest<std::numeric_limits<double>::max() ? Result<OutputFrame>::Success(result):Failed<OutputFrame>();
    }catch(...){return Failed<OutputFrame>();}
#else
    (void)handle;(void)point;return Failed<OutputFrame>();
#endif
}
Result<KernelShapeHandle> OutputFace(KernelShapeHandle handle,std::size_t faceIndex) {
#ifdef KACHACAD_V2_WITH_OCCT
    try {TopoDS_Shape shape;if(!LookupShape(handle,shape))return Failed<KernelShapeHandle>();
        std::size_t at=0;for(TopExp_Explorer e(shape,TopAbs_FACE);e.More();e.Next(),++at)if(at==faceIndex)return Result<KernelShapeHandle>::Success(StoreShape(e.Current()));
    }catch(...){}
#else
    (void)handle;(void)faceIndex;
#endif
    return Failed<KernelShapeHandle>();
}
Result<CurveSegment> OutputEdge(KernelShapeHandle handle,const Vector3& point) {
#ifdef KACHACAD_V2_WITH_OCCT
    try {TopoDS_Shape shape;if(!LookupShape(handle,shape))return Failed<CurveSegment>();
        const auto vertex=BRepBuilderAPI_MakeVertex(ToPoint(point)).Vertex();TopoDS_Edge chosen;double nearest=std::numeric_limits<double>::max();
        for(TopExp_Explorer e(shape,TopAbs_EDGE);e.More();e.Next()){BRepExtrema_DistShapeShape distance(vertex,e.Current());
            if(distance.IsDone()&&distance.Value()<nearest){nearest=distance.Value();chosen=TopoDS::Edge(e.Current());}}
        if(!chosen.IsNull())return FromEdge(chosen,1e-7);
    }catch(...){}
#else
    (void)handle;(void)point;
#endif
    return Failed<CurveSegment>();
}
#ifdef KACHACAD_V2_WITH_OCCT
namespace {
enum class StepUse { File, RebuildProbe };

// Only edit the header of our own OCCT output. Rewriting the model after
// validation would round coordinates in the already checked DATA section.
bool MarkReferenceStep(std::string& content)
{
    constexpr std::string_view prefix = "FILE_DESCRIPTION((";
    constexpr std::string_view warning = "REFERENCE ONLY - DO NOT MANUFACTURE (EXP-W003)";
    const auto header = content.find("HEADER;");
    const auto description = content.find(prefix, header);
    const auto end = content.find("ENDSEC;", header);
    if (header == std::string::npos || end == std::string::npos || description >= end)
        return false;
    content.insert(description + prefix.size(), "'" + std::string(warning) + "',\n  ");

    STEPControl_Reader reader;
    std::istringstream marked(content);
    if (reader.ReadStream("reference.step", marked) != IFSelect_RetDone || reader.StepModel().IsNull())
        return false;
    const auto field = occ::down_cast<HeaderSection_FileDescription>(
        reader.StepModel()->HeaderEntity(STANDARD_TYPE(HeaderSection_FileDescription)));
    if (field.IsNull() || field->NbDescription() < 1) return false;
    const auto first = field->DescriptionValue(1);
    return !first.IsNull() && warning == first->ToCString();
}

Result<std::string> StepCandidate(const std::vector<KernelShapeHandle>& handles, StepUse use) {
    std::string stage="元の形の検証";
    try {
        STEPControl_Writer initializeParameters;
        auto key = StepKey(handles);
        if (use == StepUse::RebuildProbe && !key.empty()) key.insert(0, "rebuild:");
        if (!key.empty()) if (const auto cached = CachedStep(key)) return Result<std::string>::Success(*cached);
        if(handles.empty())return Failed<std::string>();
        StepSolidFacts source;std::vector<TopoDS_Shape> shapes;
        for(const auto handle:handles){TopoDS_Shape shape;if(!LookupShape(handle,shape)||shape.IsNull()||!ValidOutputShape(shape))return Failed<std::string>();
            std::optional<SolidExportCheck> checked;
            if(TopExp_Explorer(shape,TopAbs_SOLID).More()) {
                const auto check=CheckSolidForExport(handle,1e-6);
                if(!check.HasValue()||!check.Value().Ok())return Result<std::string>::Failure(base::MakeError("EXP-P001","不正な立体は書き出せません。","閉鎖性・内外の向き・自己交差を確認してください。"));
                checked=check.Value();
            }
            source.Add(shape,checked?&*checked:nullptr);shapes.push_back(shape);}
        stage="STEPの再読込検証";
        StepReadback readback;
        auto content = CheckedStepText(shapes, false, source, readback);
        if (!content) return Failed<std::string>();
        if (content->empty()) {
            content = CheckedStepText(shapes, true, source, readback);
            if (!content || content->empty()) {
                // A Boolean can leave curve parameters that work in the document but fail after
                // STEP translation. Reconcile them on an export copy and keep the original checks.
                const auto repaired = ReparameterizeStepBoundaries(shapes);
                if (!repaired.empty()) content = CheckedStepText(repaired, false, source, readback);
                if (!content || content->empty()) {
                    const auto& candidates = repaired.empty() ? shapes : repaired;
                    content = CheckedStepText(candidates, false, source, readback, StepRealPrecision::RoundTrip);
                }
            }
            if (!content || content->empty()) {
                // Write a periodic seam as separate exact face patches when read-back
                // cannot orient the adjoining cap. Validate against the original solids.
                const auto divided = DivideClosedStepFaces(shapes);
                if (!divided.empty()) {
                    content = CheckedStepText(divided, false, source, readback, StepRealPrecision::RoundTrip);
                }
            }
            if ((!content || content->empty()) && shapes.size()==1 && source.count==1) {
                // The STEP reader can replace offset trims when the file declares less
                // uncertainty than the native boundary already records. Use the saved
                // tolerance for this solid only and verify its read-back edges independently.
                if (const auto uncertainty = NativeOffsetStepUncertainty(source.solids.front()))
                    content = CheckedStepText(shapes, false, source, readback, StepRealPrecision::Default, uncertainty);
            }
            if (!content || content->empty()) {
                auto& reason = readback.reason;
                for (std::size_t i=0; i<source.solids.size(); ++i) {
                    const auto gap = detail::MeasureNativeOffsetSeamGap(source.solids[i]);
                    if (!gap) continue;
                    reason += " " + std::to_string(i+1) + "番目の立体の厚み面で、継ぎ目に約"
                        + std::to_string(*gap) + " mmの隙間を測定しました。";
                    break;
                }
                return Result<std::string>::Failure(base::MakeError(
                    "EXP-P003","STEPを再読込すると立体の形または閉鎖性が変わります。",
                    "このSTEPは保存しません。元のKCDを保ち、形状を整理するかSTLを選んでください。 "+reason));
            }
        }
        // Inspect the accepted representation before caching it. Do not let a
        // failed trim check trigger a different subdivision or looser tolerance.
        if (use == StepUse::File) {
            stage = "STEP再読込後の辺と面の照合";
            bool cylinderOnly = false;
            if (auto problem = detail::StepTrimProblem(readback.solids, &cylinderOnly)) {
                if (problem->IsError() || cylinderOnly) {
                    if (auto retry = RetryStepTrim(shapes, source, cylinderOnly)) {
                        CacheStep(key, *retry);
                        return Result<std::string>::Success(std::move(*retry));
                    }
                    if (problem->IsError()) return Result<std::string>::Failure(std::move(*problem));
                }
                if (problem->code == "EXP-W003" && !MarkReferenceStep(*content))
                    return Result<std::string>::Failure(base::MakeError("EXP-P003",
                        "参考専用の表示をSTEPに記録できないため保存しませんでした。"));
                // A repeated export must never turn a warning into a clean cache hit.
                return Result<std::string>::Success(std::move(*content), {std::move(*problem)});
            }
        }
        CacheStep(key, *content);
        return Result<std::string>::Success(std::move(*content));
    }catch(const Standard_Failure& failure){return Result<std::string>::Failure(base::MakeError(
        "EXP-P003","STEPの形状を確認できなかったため、保存しませんでした。",stage+": "+failure.GetMessageString()));}
    catch(const std::exception& failure){return Result<std::string>::Failure(base::MakeError(
        "EXP-P003","STEPの形状を確認できなかったため、保存しませんでした。",stage+": "+failure.what()));}
    catch(...){return Failed<std::string>();}
}
}

bool detail::ProbeStepForRebuild(const std::vector<KernelShapeHandle>& handles, double toleranceMm)
{
    for (const auto handle : handles) {
        const auto check = CheckSolidForExport(handle, toleranceMm);
        if (!check.HasValue() || !check.Value().Ok()) return false;
    }
    return StepCandidate(handles, StepUse::RebuildProbe).HasValue();
}
#endif

Result<std::string> OutputStep(const std::vector<KernelShapeHandle>& handles) {
#ifdef KACHACAD_V2_WITH_OCCT
    return StepCandidate(handles, StepUse::File);
#else
    (void)handles;return Failed<std::string>();
#endif
}
namespace {
Result<std::string> WriteStl(const std::vector<KernelShapeHandle>& handles, double deflection,
    double* volumeMm3) {
    if(handles.empty())return Failed<std::string>();
#ifdef KACHACAD_V2_WITH_OCCT
    const auto mightReuse = HasStlCandidate(handles.size(), deflection);
    auto key = mightReuse ? StlKey(handles, deflection) : StlKeyPrefix(deflection);
    if (mightReuse) {
        if (auto cached = CachedStl(key, volumeMm3))
            return std::move(*cached);
    }
#endif
    std::string bytes(84,'\0');std::uint32_t count=0;
    const auto append=[&](float f){std::uint32_t bits;std::memcpy(&bits,&f,4);for(int i=0;i<4;++i)bytes.push_back(static_cast<char>(bits>>(8*i)));};
    std::size_t outputIndex=0;
    double volume=0.0;
    StlVertices fileVertices;
    std::vector<base::Diagnostic> warnings;
    for(const auto handle:handles) {
        ++outputIndex;
        bool requireClosed=false;
        std::vector<std::size_t> internalFaces;
#ifdef KACHACAD_V2_WITH_OCCT
        TopoDS_Shape shape;
        if(!LookupShape(handle,shape))return Failed<std::string>();
        requireClosed=TopExp_Explorer(shape,TopAbs_SOLID).More();
        std::string nativeBytes;
        if(requireClosed) {
            const auto check = !mightReuse && !key.empty() ? detail::CheckSolidForStl(handle, 1e-6, nativeBytes)
                                                           : CheckSolidForExport(handle, 1e-6);
            if(!check.HasValue()||!check.Value().Ok())return Result<std::string>::Failure(base::MakeError("EXP-P001",
                "不正な立体はSTLにできません。対象 " + std::to_string(outputIndex)
                + (check.HasValue() ? " / volume="+std::to_string(check.Value().volumeMm3)
                    + " / closed="+std::to_string(check.Value().closed)
                    + " / intersectionFree="+std::to_string(check.Value().selfIntersectionFree) : ""),
                "閉鎖性・内外の向き・自己交差を確認してください。"));
            volume += std::abs(check.Value().volumeMm3);
            internalFaces = StlInternalFaces(shape);
        }
        if (!mightReuse && !key.empty()) {
            try {
                AppendStlKey(key, requireClosed ? nativeBytes : OutputNativeBytes(shape));
            } catch (...) {
                // Key construction is optional; the ordinary export can proceed.
                key.clear();
            }
        }
#endif
        const auto mesh=BuildShapeMesh(handle,deflection);
        if(!mesh.HasValue())return Result<std::string>::Failure(mesh.Diagnostics());
        if(mesh.Value().triangles.empty())return Result<std::string>::Failure(base::MakeError("EXP-P002","線や点はSTLにできません。","STEPかKCDを選ぶか、対象を外してください。"));
        std::vector<StlTriangle> triangles;
#ifdef KACHACAD_V2_WITH_OCCT
        if (requireClosed) {
            const auto refined = detail::RefineStlTorusChords(shape, mesh.Value(), deflection, internalFaces);
            if (!refined.triangles.empty()) triangles = StlTriangles(refined, internalFaces);
        }
#endif
        const bool usedRefinement = !triangles.empty();
        if (!usedRefinement) triangles = StlTriangles(mesh.Value(), internalFaces);
        const bool collectContacts = requireClosed && handles.size() > 1 && warnings.empty();
        StlVertices partVertices;
        auto problem=requireClosed?ClosedStlProblem(triangles, collectContacts ? &partVertices : nullptr):std::string();
        if (usedRefinement && !problem.empty()) {
            triangles = StlTriangles(mesh.Value(), internalFaces);
            problem = ClosedStlProblem(triangles, collectContacts ? &partVertices : nullptr);
        }
#ifdef KACHACAD_V2_WITH_OCCT
        if(!problem.empty()) {
            auto candidate = RetryClosedStl(handle, deflection, internalFaces);
            if (candidate.empty()) candidate = ClosedStlFromLocalCoordinates(shape, deflection, internalFaces);
            if (candidate.empty()) {
                const auto repaired = detail::RepairStlCurvedDiagonals(shape, mesh.Value(), deflection, internalFaces);
                auto repairedTriangles = StlTriangles(repaired, internalFaces);
                if (!repairedTriangles.empty() && ClosedStlProblem(repairedTriangles).empty())
                    candidate = std::move(repairedTriangles);
            }
            if (!candidate.empty()) {
                triangles = std::move(candidate);
                problem.clear();
            }
        }
#endif
        if(!problem.empty())return Result<std::string>::Failure(base::MakeError("EXP-P001",
            "STLの三角形が閉じた立体を表していません。対象 "+std::to_string(outputIndex),
            StlClosureAdvice(mesh.Value(), internalFaces)+" / "+problem));
        if (collectContacts) {
            // A repaired mesh may have different vertices from the first attempt.
            if (partVertices.empty()) (void) ClosedStlProblem(triangles, &partVertices);
            // Moving nodes leaves only vertices already written by an earlier solid.
            fileVertices.merge(partVertices);
            if (!partVertices.empty()) {
                warnings.push_back(base::MakeWarning("EXP-STL-CONTACT",
                    "STL内で部品が接しています。個別出力には「部品ごとのSTL（ZIP）」を選べます。",
                    "出力対象 " + std::to_string(outputIndex) + " は、他の部品とSTL上で頂点を共有しています。"));
                fileVertices.clear();
            }
        }
        for(const auto& t:triangles){
            const auto n=Normalized(Cross(t[1]-t[0],t[2]-t[0]),0.0);
            for(const auto p:{n,t[0],t[1],t[2]}){append(static_cast<float>(p.x));append(static_cast<float>(p.y));append(static_cast<float>(p.z));}
            bytes.append(2,'\0');++count;}
    }
    if(count==0)return Failed<std::string>();
    for(int i=0;i<4;++i)bytes[80+i]=static_cast<char>(count>>(8*i));
    if (volumeMm3) *volumeMm3=volume;
#ifdef KACHACAD_V2_WITH_OCCT
    try {
        if (!key.empty() && bytes.size() <= stlCacheLimit - key.size())
            CacheStl({std::move(key), bytes, warnings, volume, handles.size(), deflection});
    } catch (...) {
        // Failure to cache never makes a verified export fail.
    }
#endif
    return Result<std::string>::Success(std::move(bytes), std::move(warnings));
}
}

Result<std::string> OutputStl(const std::vector<KernelShapeHandle>& handles, double deflection) {
    return WriteStl(handles, deflection, nullptr);
}

Result<std::string> detail::OutputStlWithVolume(
    const std::vector<KernelShapeHandle>& handles, double deflection, double& volumeMm3) {
    return WriteStl(handles, deflection, &volumeMm3);
}
}
