#include "kachakacha/kernel/OcctSurfaceRegion.h"
#include "kachakacha/geometry/CurveSampling.h"
#include "kachakacha/geometry/WireChain.h"
#include "kachakacha/geometry/WireEdit.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <optional>
#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctShapeTransfer.h"
#include "kachakacha/kernel/OcctLoftSurface.h"
#include "kachakacha/kernel/OcctCurveConversion.h"
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepLib.hxx>
#include <BRepTools.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepClass_FaceExplorer.hxx>
#include <ShapeFix_Edge.hxx>
#include <ShapeAnalysis_FreeBounds.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>
#include <Geom_BSplineCurve.hxx>
#include <NCollection_Array1.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRep_Tool.hxx>
#include <BRep_Builder.hxx>
#include <Bnd_Box.hxx>
#include <GeomProjLib.hxx>
#include <Geom_Plane.hxx>
#include <Geom_Curve.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Wire.hxx>
#include <TopoDS.hxx>
#include <TopExp_Explorer.hxx>
#include <TopExp.hxx>
#include <NCollection_List.hxx>
#include <NCollection_IndexedDataMap.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <gp_Trsf.hxx>
#include <gp_Pln.hxx>
#include <Standard_Failure.hxx>
#endif
namespace kachakacha::v2::kernel {
using Out=base::Result<modeling::KernelShapeHandle>;
#ifdef KACHACAD_V2_WITH_OCCT
namespace {
void Require(bool value,const char* message){if(!value)throw std::runtime_error(message);}
// Exact representation change for a generated planar polygon, never a fit.
// Degree one retains every corner and every interval. Keeping many tiny edges
// instead would create one extrusion wall per sampled interval. All original
// hole/self-intersection checks run before this optional compaction.
std::optional<TopoDS_Face> CompactPlanarPolygon(const TopoDS_Face& source,double tolerance)
{
    try {
    BRepAdaptor_Surface surface(source);
    if(surface.GetType()!=GeomAbs_Plane)return {};
    auto forward=source;forward.Orientation(TopAbs_FORWARD);
    const auto outer=BRepTools::OuterWire(forward);
    std::vector<TopoDS_Wire> wires{outer};
    for(TopExp_Explorer w(forward,TopAbs_WIRE);w.More();w.Next())
        if(!w.Current().IsSame(outer))wires.push_back(TopoDS::Wire(w.Current()));
    std::vector<std::vector<gp_Pnt>> loops;bool dense=false;
    for(const auto& wire:wires){std::vector<gp_Pnt> points;gp_Pnt previous;
        for(BRepTools_WireExplorer e(wire,forward);e.More();e.Next()){
            BRepAdaptor_Curve curve(e.Current());if(curve.GetType()!=GeomAbs_Line)return {};
            auto first=curve.Value(curve.FirstParameter()),last=curve.Value(curve.LastParameter());
            if(e.Current().Orientation()==TopAbs_REVERSED)std::swap(first,last);
            if(!points.empty()&&previous.Distance(first)>1e-12)return {};
            if(surface.Plane().Distance(first)>tolerance*.001)return {};
            points.push_back(first);previous=last;
        }
        if(points.size()<3||previous.Distance(points.front())>1e-12)return {};
        dense=dense||points.size()>=32;loops.push_back(std::move(points));
    }
    if(!dense)return {};
    std::vector<TopoDS_Wire> compact;
    for(const auto& points:loops){
        if(points.size()<32){BRepBuilderAPI_MakePolygon polygon;
            for(const auto& p:points)polygon.Add(p);polygon.Close();
            if(!polygon.IsDone())return {};compact.push_back(polygon.Wire());continue;}
        const int n=static_cast<int>(points.size()+1);
        NCollection_Array1<gp_Pnt> poles(1,n);NCollection_Array1<double> knots(1,n);NCollection_Array1<int> multiplicities(1,n);
        for(int i=1;i<=n;++i){poles.SetValue(i,points[(i-1)%points.size()]);knots.SetValue(i,i-1);
            multiplicities.SetValue(i,i==1||i==n?2:1);}
        occ::handle<Geom_BSplineCurve> curve=new Geom_BSplineCurve(poles,knots,multiplicities,1,false);
        BRepBuilderAPI_MakeEdge edge(curve);if(!edge.IsDone())return {};
        BRepBuilderAPI_MakeWire wire(edge.Edge());if(!wire.IsDone())return {};compact.push_back(wire.Wire());
    }
    BRepBuilderAPI_MakeFace made(surface.Plane(),compact.front(),true);
    for(std::size_t i=1;i<compact.size();++i)made.Add(compact[i]);if(!made.IsDone())return {};
    auto result=made.Face();result.Orientation(source.Orientation());
    if(!BRepCheck_Analyzer(result).IsValid())return {};
    GProp_GProps before,after;
    const auto a=BRepGProp::SurfaceProperties(source,before,1e-10,false);
    const auto b=BRepGProp::SurfaceProperties(result,after,1e-10,false);
    if(!std::isfinite(a)||!std::isfinite(b)||!std::isfinite(before.Mass())||!std::isfinite(after.Mass())
        ||a>1e-8||b>1e-8||before.Mass()<=0
        ||std::abs(before.Mass()-after.Mass())>std::max(1e-10,before.Mass()*1e-10))return {};
    return result;
    }catch(const Standard_Failure&){return {};}
}
std::vector<geometry::CurveSegment> OrderedLoop(const std::vector<geometry::CurveSegment>& curves,
    const geometry::GeometryTolerance& tolerance) {
    base::DeterministicIdGenerator ids;
    std::vector<geometry::ChainInput> inputs;
    for(const auto& curve:curves)inputs.push_back({{},ids.NextTyped<base::IdKind::Segment>(),curve});
    const auto chain=geometry::AnalyzeChain(inputs,tolerance);
    Require(chain.HasValue()&&chain.Value().order.closed,"輪郭が閉じていないか、分岐しています。");
    std::vector<geometry::CurveSegment> result;
    for(const auto& item:chain.Value().order.segments) {
        const auto found=std::find_if(inputs.begin(),inputs.end(),[&](const auto& c){return c.segmentId==item.segmentId;});
        Require(found!=inputs.end(),"輪郭の順序を復元できません。");
        if(item.reversed) {
            const auto reversed=geometry::ReverseCurve(found->segment);
            Require(reversed.HasValue(),"輪郭の向きを反転できません。");result.push_back(reversed.Value());
        } else result.push_back(found->segment);
    }
    return result;
}
TopoDS_Shape Cutter(const std::vector<geometry::CurveSegment>& loop,
    const geometry::PlaneFit& fit,double reach,const geometry::GeometryTolerance& tolerance) {
    Require(geometry::SegmentsFormClosedLoop(loop,tolerance),"輪郭が閉じていません。外周と穴を閉じてください。");
    occ::handle<Geom_Plane> plane=new Geom_Plane(gp_Pln(ToPoint(fit.origin),gp_Dir(ToVector(fit.normal))));
    BRepBuilderAPI_MakeWire wire;
    for(const auto& segment:loop) {
        if(segment.Kind()==geometry::CurveKind::Line) {
            const auto project=[&](geometry::Vector3 p){return p-fit.normal*geometry::Dot(p-fit.origin,fit.normal);};
            const auto a=project(segment.StartPoint()),b=project(segment.EndPoint());
            Require(geometry::Distance(a,b)>tolerance.modelLinearMm,"投影方向に潰れる区間があります。");
            BRepBuilderAPI_MakeEdge line(ToPoint(a),ToPoint(b));wire.Add(line.Edge());
            Require(wire.IsDone(),"輪郭の直線が連続していません。");continue;
        }
        const auto edge=ToEdge(segment);Require(edge.HasValue(),"輪郭の曲線を変換できません。");
        double first,last;const auto curve=BRep_Tool::Curve(edge.Value(),first,last);
        auto projected=GeomProjLib::ProjectOnPlane(curve,plane,gp_Dir(ToVector(fit.normal)),true);
        Require(!projected.IsNull(),"輪郭を領域として認識できません。視点方向に折り返しています。");
        BRepBuilderAPI_MakeEdge made(projected,first,last);
        Require(made.IsDone(),"輪郭に潰れた区間があります。支持面を分けて選んでください。");
        auto e=made.Edge();if(edge.Value().Orientation()==TopAbs_REVERSED)e.Reverse();
        BRep_Builder builder;
        for(TopExp_Explorer vertex(e,TopAbs_VERTEX);vertex.More();vertex.Next())
            builder.UpdateVertex(TopoDS::Vertex(vertex.Current()),tolerance.modelLinearMm);
        wire.Add(e);
        Require(wire.IsDone(),"輪郭が連続していません。");
    }
    BRepBuilderAPI_MakeFace face(wire.Wire(),true);
    Require(face.IsDone()&&BRepCheck_Analyzer(face.Face()).IsValid(),"輪郭が重なるか折り返しており、内側を一意に決められません。");
    gp_Trsf shift;shift.SetTranslation(ToVector(fit.normal*(-reach)));
    BRepPrimAPI_MakePrism prism(BRepBuilderAPI_Transform(face.Face(),shift,true).Shape(),ToVector(fit.normal*(2*reach)),true,true);
    Require(prism.IsDone(),"輪郭から切出し領域を作れません。");return prism.Shape();
}
std::optional<TopoDS_Shape> IsolatedSupport(modeling::KernelShapeHandle handle)
{
    TopoDS_Shape shape;if(!LookupShape(handle,shape))return {};
    // Sewing and failed boolean operations may still populate edge data.
    // Keep both topology and geometry separate from the cached source.
    BRepBuilderAPI_Copy copy(shape,true,false);
    return copy.IsDone()?std::optional<TopoDS_Shape>(copy.Shape()):std::nullopt;
}
std::optional<TopoDS_Shape> WholeSupportRegion(const std::vector<modeling::KernelShapeHandle>& handles,
    const std::vector<geometry::CurveSegment>& outer,const geometry::GeometryTolerance& tolerance)
{
    BRepBuilderAPI_Sewing sewing(tolerance.modelLinearMm);
    for(const auto handle:handles){
        const auto shape=IsolatedSupport(handle);if(!shape)return {};
        for(TopExp_Explorer face(*shape,TopAbs_FACE);face.More();face.Next())sewing.Add(face.Current());
    }
    sewing.Perform();const auto region=sewing.SewedShape();
    if(region.IsNull()||!BRepCheck_Analyzer(region).IsValid())return {};
    NCollection_IndexedDataMap<TopoDS_Shape,NCollection_List<TopoDS_Shape>,TopTools_ShapeMapHasher> ancestors;
    TopExp::MapShapesAndAncestors(region,TopAbs_EDGE,TopAbs_FACE,ancestors);
    BRep_Builder builder;TopoDS_Compound boundary;builder.MakeCompound(boundary);int count=0;
    for(int i=1;i<=ancestors.Extent();++i){
        if(ancestors.FindFromIndex(i).Extent()>2)return {};
        if(ancestors.FindFromIndex(i).Extent()==1){builder.Add(boundary,ancestors.FindKey(i));++count;}
    }
    if(!count)return {};
    const auto requested=ToWire(outer,tolerance.modelLinearMm);if(!requested.HasValue())return {};
    const double epsilon=tolerance.modelLinearMm*5;
    const auto withinTolerance=[&](const gp_Pnt& point,const TopoDS_Shape& target){
        BRepExtrema_DistShapeShape distance(BRepBuilderAPI_MakeVertex(point).Vertex(),target);
        return distance.IsDone()&&distance.Value()<=epsilon;
    };
    // Check both directions: a smaller selected region must still be trimmed.
    for(const auto& curve:outer)for(int i=0;i<=32;++i)
        if(!withinTolerance(ToPoint(curve.Evaluate(i/32.)),boundary))return {};
    for(TopExp_Explorer edge(boundary,TopAbs_EDGE);edge.More();edge.Next()){
        BRepAdaptor_Curve curve(TopoDS::Edge(edge.Current()));
        for(int i=0;i<=32;++i)
            if(!withinTolerance(curve.Value(curve.FirstParameter()+(curve.LastParameter()-curve.FirstParameter())*i/32.),requested.Value()))return {};
    }
    return region;
}

TopoDS_Shape CutWholeSupport(TopoDS_Shape region,const std::vector<std::vector<geometry::CurveSegment>>& loops,
    const geometry::PlaneFit& fit,double reach,const geometry::GeometryTolerance& tolerance)
{
    for(std::size_t i=1;i<loops.size();++i){
        BRepAlgoAPI_Cut cut;cut.SetNonDestructive(true);
        NCollection_List<TopoDS_Shape> args,tools;args.Append(region);tools.Append(Cutter(loops[i],fit,reach,tolerance));
        cut.SetArguments(args);cut.SetTools(tools);cut.Build();
        Require(cut.IsDone()&&!cut.HasErrors(),"支持面から開口を切り抜けません。");region=cut.Shape();
    }
    return region;
}

TopoDS_Shape ClipSupportFaces(const std::vector<modeling::KernelShapeHandle>& supports,
    const TopoDS_Shape& cutter,const geometry::GeometryTolerance& tolerance,bool accelerated,bool& usedAcceleration)
{
    BRepBuilderAPI_Sewing sewing(tolerance.modelLinearMm);int count=0;
    for(const auto handle:supports){
        const auto support=IsolatedSupport(handle);Require(support.has_value(),"支持面がありません。");
        for(TopExp_Explorer face(*support,TopAbs_FACE);face.More();face.Next()){
            BRepAlgoAPI_Common common;common.SetNonDestructive(true);
            if(accelerated){common.SetUseOBB(true);common.SetRunParallel(true);usedAcceleration=true;}
            NCollection_List<TopoDS_Shape> args,tools;args.Append(face.Current());tools.Append(cutter);
            common.SetArguments(args);common.SetTools(tools);common.Build();
            Require(common.IsDone()&&!common.HasErrors(),"支持面から輪郭の領域を切り出せません。");
            for(TopExp_Explorer patch(common.Shape(),TopAbs_FACE);patch.More();patch.Next()){sewing.Add(patch.Current());++count;}
        }
    }
    Require(count>0,"閉輪郭の内側に支持面がありません。");sewing.Perform();return sewing.SewedShape();
}

double CheckBoundary(const TopoDS_Shape& result,const std::vector<std::vector<geometry::CurveSegment>>& loops,double eps,double& rms) {
    double maximum=0,squared=0;std::size_t count=0;
    BRep_Builder builder;TopoDS_Compound edges;builder.MakeCompound(edges);
    for(TopExp_Explorer e(result,TopAbs_EDGE);e.More();e.Next())builder.Add(edges,e.Current());
    BRepExtrema_DistShapeShape distance;distance.LoadS2(edges);
    for(const auto& loop:loops)for(const auto& curve:loop)for(int i=0;i<=32;++i) {
        distance.LoadS1(BRepBuilderAPI_MakeVertex(ToPoint(curve.Evaluate(i/32.0))).Vertex());distance.Perform();
        Require(distance.IsDone(),"輪郭と支持面の距離を計算できません。");
        if(distance.Value()>eps)throw std::runtime_error(std::string(&loop==&loops.front()?"外周":"穴の輪郭")+"と支持面境界のずれ "+std::to_string(distance.Value())
            +" mm が許容差 "+std::to_string(eps)+" mm を超えています。投影先の面を確認してください。");
        maximum=std::max(maximum,distance.Value());
        squared+=distance.Value()*distance.Value();++count;
    }
    rms=count?std::sqrt(squared/count):0;
    return maximum;
}
std::optional<TopoDS_Shape> TryWholeSupportCut(const std::vector<modeling::KernelShapeHandle>& supports,
    const std::vector<std::vector<geometry::CurveSegment>>& loops,const geometry::PlaneFit& fit,
    double reach,const geometry::GeometryTolerance& tolerance,double boundaryTolerance)
{
    try{
        const auto whole=WholeSupportRegion(supports,loops.front(),tolerance);if(!whole)return {};
        const auto cut=CutWholeSupport(*whole,loops,fit,reach,tolerance);
        if(!BRepCheck_Analyzer(cut).IsValid())return {};
        double rms=0;CheckBoundary(cut,loops,boundaryTolerance,rms);return cut;
    }catch(const Standard_Failure&){return {};}
    catch(const std::exception&){return {};}
}
TopoDS_Shape BoundaryConnected(const TopoDS_Shape& shape,
    const std::vector<geometry::CurveSegment>& boundary,double eps) {
    // Sewing connects interior patches as well. Keep only components reached by
    // the specified outer boundary, never the opposite side of a closed support.
    BRep_Builder builder;TopoDS_Compound result;builder.MakeCompound(result);
    const auto append=[&](const TopoDS_Shape& component) {
        bool touches=false;
        for(const auto& curve:boundary)for(int i=0;i<=16&&!touches;++i) {
            BRepExtrema_DistShapeShape distance(BRepBuilderAPI_MakeVertex(ToPoint(curve.Evaluate(i/16.0))).Vertex(),component);
            touches=distance.IsDone()&&distance.Value()<=eps;
        }
        if(touches)builder.Add(result,component);
    };
    for(TopExp_Explorer shell(shape,TopAbs_SHELL);shell.More();shell.Next())append(shell.Current());
    for(TopExp_Explorer face(shape,TopAbs_FACE,TopAbs_SHELL);face.More();face.Next())append(face.Current());
    return result;
}

struct TrimSupportFaces {
    std::vector<modeling::KernelShapeHandle> owned;
    ~TrimSupportFaces() { for (const auto handle : owned) ReleaseShape(handle); }

    std::vector<modeling::KernelShapeHandle> WithoutOpenings(const std::vector<modeling::KernelShapeHandle>& input)
    {
        std::vector<modeling::KernelShapeHandle> supports;
        for (const auto handle : input) {
            TopoDS_Shape shape;
            Require(LookupShape(handle,shape),"元の支持面を読み取れません。");
            BRep_Builder builder;
            TopoDS_Compound faces;
            builder.MakeCompound(faces);
            bool changed=false;
            for (TopExp_Explorer f(shape,TopAbs_FACE); f.More(); f.Next()) {
                auto face=TopoDS::Face(f.Current());
                const auto location=face.Location();
                const auto orientation=face.Orientation();
                face.Location(TopLoc_Location{});
                face.Orientation(TopAbs_FORWARD);
                const auto outer=BRepTools::OuterWire(face);
                if (!outer.IsNull()) {
                    TopExp_Explorer wires(face,TopAbs_WIRE);
                    if (wires.More()) wires.Next();
                    if (wires.More()) {
                        face=TopoDS::Face(face.EmptyCopied());
                        builder.Add(face,outer);
                        changed=true;
                    }
                }
                face.Location(location);
                face.Orientation(orientation);
                builder.Add(faces,face);
            }
            if (changed) {
                owned.push_back(StoreShape(faces));
                supports.push_back(owned.back());
            } else {
                supports.push_back(handle);
            }
        }
        return supports;
    }
};

bool HasSelectedBoundaryCount(const TopoDS_Shape& shape, std::size_t expected, double tolerance)
{
    TopExp_Explorer faces(shape,TopAbs_FACE);
    if (!faces.More()) return false;
    const auto first=faces.Current();
    faces.Next();
    if (!faces.More()) {
        std::size_t closed=0;
        for (TopExp_Explorer w(first,TopAbs_WIRE); w.More(); w.Next()) ++closed;
        return closed==expected;
    }
    ShapeAnalysis_FreeBounds bounds(shape,tolerance,false,true);
    if (TopExp_Explorer(bounds.GetOpenWires(),TopAbs_WIRE).More()) return false;
    std::size_t closed=0;
    for (TopExp_Explorer w(bounds.GetClosedWires(),TopAbs_WIRE); w.More(); w.Next()) ++closed;
    return closed==expected;
}

bool BoundaryMayReachSupports(const std::vector<modeling::KernelShapeHandle>& supports,
    const std::vector<std::vector<geometry::CurveSegment>>& loops, double clearance)
{
    try {
        std::vector<Bnd_Box> bounds;
        bounds.reserve(supports.size());
        for (const auto handle : supports) {
            TopoDS_Shape shape;
            if (!LookupShape(handle, shape) || shape.IsNull()) return true;
            // Use the native curves and surfaces, including their tolerances.
            // A triangulation may understate the extent of a curved support.
            Bnd_Box box;
            BRepBndLib::Add(shape, box, false);
            if (box.IsVoid() || box.IsOpen()) return true;
            box.Enlarge(clearance);
            bounds.push_back(box);
        }
        // The final boundary check includes both endpoints and the midpoint.
        // A point outside every box cannot pass that check on a clipped support.
        for (const auto& loop : loops) for (const auto& curve : loop) {
            for (const double t : {0.0, 0.5, 1.0}) {
                const auto point = ToPoint(curve.Evaluate(t));
                if (std::all_of(bounds.begin(), bounds.end(), [&](const auto& box) { return box.IsOut(point); })) return false;
            }
        }
    } catch (const Standard_Failure&) {
        return true;
    }
    return true;
}

// Support selection and preview request the same verified cut on different threads.
struct RecentRegionCut {
    std::string key;
    std::vector<std::string> sources;
    std::string result;
    std::vector<base::Diagnostic> diagnostics;
    double deviation = 0;
    double rms = 0;
};
std::mutex recentRegionMutex;
std::deque<RecentRegionCut> recentRegionCuts;
constexpr std::size_t recentRegionBytes = 2 * 1024 * 1024;

std::string RegionCutKey(const std::vector<modeling::KernelShapeHandle>& supports,
    const std::vector<std::vector<geometry::CurveSegment>>& loops,
    const geometry::GeometryTolerance& tolerance, double allowance, bool parallel)
{
    std::string key;
    const auto add = [&](const auto& value) {
        key.append(reinterpret_cast<const char*>(&value), sizeof(value));
    };
    const auto point = [&](geometry::Vector3 p) { add(p.x); add(p.y); add(p.z); };
    add(parallel); add(allowance); add(tolerance.modelLinearMm); add(tolerance.interactiveJoinMm);
    add(tolerance.modelAngularRad); add(tolerance.numericEpsilon);
    add(supports.size());
    for (const auto support : supports) add(support.value);
    add(loops.size());
    for (const auto& loop : loops) {
        add(loop.size());
        for (const auto& curve : loop) {
            add(curve.Kind()); add(curve.ControlPoints().size());
            for (const auto& pole : curve.ControlPoints()) point(pole);
            if (curve.Kind() == geometry::CurveKind::Circle || curve.Kind() == geometry::CurveKind::CircularArc) {
                point(curve.Center()); point(curve.Normal()); point(curve.ReferenceDirection());
                add(curve.Radius()); add(curve.StartAngleRad()); add(curve.SweepAngleRad());
            }
        }
    }
    return key;
}

std::vector<std::string> RegionSupportBytes(const std::vector<modeling::KernelShapeHandle>& supports)
{
    std::vector<std::string> bytes;
    std::size_t total = 0;
    for (const auto support : supports) {
        const auto transfer = CaptureTransferShape(support);
        if (!transfer.HasValue() || transfer.Value().size() > recentRegionBytes - total) return {};
        total += transfer.Value().size();
        bytes.push_back(transfer.Value());
    }
    return bytes;
}
}
#endif
static Out TrimSurfaceRegionWork(const std::vector<modeling::KernelShapeHandle>& inputSupports,
    const std::vector<std::vector<geometry::CurveSegment>>& inputLoops,const geometry::GeometryTolerance& tolerance,
    double boundaryApproximationMm,double* maximumDeviationMm,double* rmsDeviationMm,
    bool accelerated,bool& usedAcceleration,SupportOpenings openings) {
#ifdef KACHACAD_V2_WITH_OCCT
    try {
        auto checkpoint=std::chrono::steady_clock::now();
        const auto trace=[&](const char* stage) {
            const auto now=std::chrono::steady_clock::now();
            if(const auto* path=std::getenv("KACHACAD_SURFACE_PERF")) {
                std::ofstream out(path,std::ios::app);
                out<<static_cast<int>(modeling::GuideSurfaceMethod::BoundaryFill)<<","<<stage<<","
                    <<std::chrono::duration<double,std::milli>(now-checkpoint).count()<<"\n";
            }
            checkpoint=now;
        };
        Require(!inputSupports.empty()&&!inputLoops.empty(),"閉輪郭と支持する面が必要です。");
        Require(std::isfinite(boundaryApproximationMm)&&boundaryApproximationMm>=0,"境界近似の許容差が不正です。");
        const double boundaryTolerance=std::max(boundaryApproximationMm,tolerance.modelLinearMm*5);
        Require(BoundaryMayReachSupports(inputSupports, inputLoops, boundaryTolerance + tolerance.modelLinearMm * 2),
            "輪郭が支持面の範囲から外れています。投影先の面を確認してください。");
        TrimSupportFaces supportFaces;
        const auto supports=openings==SupportOpenings::SelectedOnly
            ? supportFaces.WithoutOpenings(inputSupports) : inputSupports;
        std::vector<std::vector<geometry::CurveSegment>> loops;
        for(const auto& loop:inputLoops)loops.push_back(OrderedLoop(loop,tolerance));
        const auto points=geometry::SampleChain(loops.front(),std::max(tolerance.modelLinearMm,1e-4));
        auto fit=geometry::FitPlane(points);Require(fit.valid,"輪郭の内側を判定できません。");
        // The least-squares normal of a narrow wraparound window can point along
        // its height, collapsing the window. Its oriented area points out of it.
        geometry::Vector3 area{};
        for(std::size_t i=0;i<points.size();++i)
            area=area+geometry::Cross(points[i]-fit.origin,points[(i+1)%points.size()]-fit.origin);
        Require(area.Length()>tolerance.modelLinearMm*tolerance.modelLinearMm,"輪郭の内側を一意に判定できません。");
        fit.normal=geometry::Normalized(area);
        double reach=1;for(const auto& p:points)reach=std::max(reach,geometry::Distance(p,fit.origin)*4);
        TopoDS_Shape clipped;
        if(const auto whole=TryWholeSupportCut(supports,loops,fit,reach,tolerance,boundaryTolerance)){
            // A projected prism can shave a tangent curved rim. An already
            // matching native boundary needs only its inner openings cut out.
            clipped=*whole;
        }else{
            auto cutter=Cutter(loops.front(),fit,reach,tolerance);
            if (accelerated && loops.size() > 2) {
                // Subtract the same projected holes together and let the
                // caller retry the sequential path if this result fails validation.
                usedAcceleration = true;
                NCollection_List<TopoDS_Shape> arguments, holes;
                arguments.Append(cutter);
                for (std::size_t i = 1; i < loops.size(); ++i) {
                    holes.Append(Cutter(loops[i], fit, reach, tolerance));
                }
                BRepAlgoAPI_Cut cut;
                cut.SetNonDestructive(true);
                cut.SetRunParallel(true);
                cut.SetArguments(arguments);
                cut.SetTools(holes);
                cut.Build();
                Require(cut.IsDone() && !cut.HasErrors(), "穴の輪郭を切り抜けません。");
                cutter = cut.Shape();
            } else {
                for(std::size_t i=1;i<loops.size();++i){
                    BRepAlgoAPI_Cut cut(cutter,Cutter(loops[i],fit,reach,tolerance));
                    Require(cut.IsDone(),"穴の輪郭を切り抜けません。");cutter=cut.Shape();
                }
            }
            trace("trim-cutter");
            clipped=ClipSupportFaces(supports,cutter,tolerance,accelerated,usedAcceleration);
        }
        trace("trim-common-and-sew");
        const auto result=BoundaryConnected(clipped,loops.front(),boundaryTolerance);
        Require(BRepCheck_Analyzer(result).IsValid(),"切り出した面が重複または不正です。");
        if (openings==SupportOpenings::SelectedOnly) {
            Require(HasSelectedBoundaryCount(result,loops.size(),tolerance.modelLinearMm),
                "選んだ輪郭だけで支持面を切り出せません。残っている開口や輪郭のつながりを確認してください。");
        }
        trace("trim-component-and-validate");
        double rms=0;
        const double deviation=CheckBoundary(result,loops,boundaryTolerance,rms);
        trace("trim-boundary-distance");
        if(maximumDeviationMm)*maximumDeviationMm=deviation;
        if(rmsDeviationMm)*rmsDeviationMm=rms;
        std::vector<base::Diagnostic> notes;
        if(deviation>tolerance.modelLinearMm)notes.push_back(base::MakeWarning("EXT-009",
            "支持面に合わせて境界を切り出しました。最大標本ずれ "+std::to_string(deviation)+" mm。",
            "指定した境界近似許容差 "+std::to_string(boundaryTolerance)+" mm 内。元のワイヤーは変更しません。"));
        return Out::Success(StoreShape(result),std::move(notes));
    }catch(const Standard_Failure& e){return Out::Failure(base::MakeError("EXT-008","面上の輪郭を切り出せません。",e.what()));}
    catch(const std::exception& e){return Out::Failure(base::MakeError("EXT-008","面上の輪郭を切り出せません。",e.what()));}
#else
    (void)inputSupports;(void)openings;(void)inputLoops;(void)tolerance;(void)boundaryApproximationMm;(void)maximumDeviationMm;(void)rmsDeviationMm;
    (void)accelerated;(void)usedAcceleration;
    return Out::Failure(base::MakeError("KER-E005","幾何カーネルが必要です。",{}));
#endif
}
Out TrimSurfaceRegion(const std::vector<modeling::KernelShapeHandle>& supports,
    const std::vector<std::vector<geometry::CurveSegment>>& inputLoops,const geometry::GeometryTolerance& tolerance,
    double boundaryApproximationMm,double* maximumDeviationMm,double* rmsDeviationMm,SupportOpenings openings) {
    const bool parallel = !std::getenv("KACHACAD_REGION_COMMON_SERIAL");
#ifdef KACHACAD_V2_WITH_OCCT
    const bool remember = std::isfinite(boundaryApproximationMm) && boundaryApproximationMm > 0
        && !supports.empty() && supports.size() <= 2 && BoundaryMayReachSupports(supports, inputLoops,
            std::max(boundaryApproximationMm,tolerance.modelLinearMm*5) + tolerance.modelLinearMm*2);
    auto key = remember ? RegionCutKey(supports, inputLoops, tolerance, boundaryApproximationMm, parallel) : std::string{};
    if (remember) key.push_back(static_cast<char>(openings));
    auto sources = remember && key.size() <= recentRegionBytes ? RegionSupportBytes(supports) : std::vector<std::string>{};
    std::optional<RecentRegionCut> previous;
    if (!sources.empty()) {
        std::lock_guard lock(recentRegionMutex);
        for (const auto& entry : recentRegionCuts) if (entry.key == key) { previous = entry; break; }
    }
    if (previous && sources == previous->sources) {
        const auto restored = RestoreTransferShape(previous->result);
        if (restored.HasValue()) {
            if (maximumDeviationMm) *maximumDeviationMm = previous->deviation;
            if (rmsDeviationMm) *rmsDeviationMm = previous->rms;
            return Out::Success(restored.Value(), std::move(previous->diagnostics));
        }
    }
#endif
    double deviation = 0, rms = 0;
    bool accelerated=false;
    auto result=TrimSurfaceRegionWork(supports,inputLoops,tolerance,boundaryApproximationMm,
        &deviation,&rms,parallel,accelerated,openings);
    // Preserve the established result/diagnostic when a native parallel
    // intersection or its subsequent full validation cannot be completed.
    if (!result.HasValue() && accelerated) result=TrimSurfaceRegionWork(supports,inputLoops,tolerance,
        boundaryApproximationMm,&deviation,&rms,false,accelerated,openings);
    if (!result.HasValue()) return result;
    if (maximumDeviationMm) *maximumDeviationMm = deviation;
    if (rmsDeviationMm) *rmsDeviationMm = rms;
#ifdef KACHACAD_V2_WITH_OCCT
    if (!sources.empty() && sources == RegionSupportBytes(supports)) {
        const auto transfer = CaptureTransferShape(result.Value());
        if (transfer.HasValue() && transfer.Value().size() <= recentRegionBytes) {
            std::lock_guard lock(recentRegionMutex);
            std::erase_if(recentRegionCuts, [&](const auto& entry) { return entry.key == key; });
            if (recentRegionCuts.size() == 2) recentRegionCuts.pop_back();
            recentRegionCuts.push_front({key,std::move(sources),transfer.Value(),result.Diagnostics(),deviation,rms});
        }
    }
#endif
    return result;
}
Out TrimFabricationFace(modeling::KernelShapeHandle support,
    const std::vector<std::vector<geometry::CurveSegment>>& loops,const geometry::GeometryTolerance& tolerance) {
#ifdef KACHACAD_V2_WITH_OCCT
    try {
        TopoDS_Shape shape;Require(LookupShape(support,shape),"製作の支持面がありません。");
        TopExp_Explorer faces(shape,TopAbs_FACE);Require(faces.More(),"製作の支持面がありません。");
        auto face=TopoDS::Face(faces.Current());faces.Next();Require(!faces.More(),"製作境界の直接生成には1枚の支持面を指定してください。");
        const auto orientation=face.Orientation();face.Orientation(TopAbs_FORWARD);
        const auto surface=BRep_Tool::Surface(face);Require(!surface.IsNull()&&!loops.empty(),"製作の支持曲面と外周が必要です。");
        std::vector<TopoDS_Wire> wires;
        auto exact=tolerance;exact.interactiveJoinMm=exact.modelLinearMm;
        for(std::size_t loop=0;loop<loops.size();++loop){
            const auto ordered=OrderedLoop(loops[loop],exact);BRepBuilderAPI_MakeWire wire;double area=0;
            for(const auto& curve:ordered){
                const auto converted=ToEdge(curve);Require(converted.HasValue(),"製作境界の辺を変換できません。");
                auto edge=converted.Value();ShapeFix_Edge fix;
                (void)fix.FixAddPCurve(edge,face,false,tolerance.modelLinearMm);
                double first,last;const auto pc=BRep_Tool::CurveOnSurface(edge,face,first,last);
                Require(!pc.IsNull(),"製作境界を支持曲面へ対応付けできません。");
                auto previous=pc->Value(first);
                for(int i=1;i<=16;++i){const auto p=pc->Value(first+(last-first)*i/16.);area+=(edge.Orientation()==TopAbs_REVERSED?-1:1)*(previous.X()*p.Y()-p.X()*previous.Y());previous=p;}
                wire.Add(edge);Require(wire.IsDone(),"製作境界の辺がつながりません。");
            }
            auto made=wire.Wire();Require(made.Closed(),"製作境界が閉じていません。");
            if((area>0)!=(loop==0))made.Reverse();wires.push_back(made);
        }
        BRepBuilderAPI_MakeFace made(surface,wires.front(),true);Require(made.IsDone(),"製作外周から面を作れません。");
        for(std::size_t i=1;i<wires.size();++i){
            // Reuse the current face's UV edge bounds across all samples of
            // this opening. OCCT still classifies against the original p-curves.
            BRepClass_FaceExplorer boundary(made.Face());
            boundary.SetMaxTolerance(0.1);
            boundary.SetUseBndBox(true);
            for(BRepTools_WireExplorer edges(wires[i],face);edges.More();edges.Next()){
                double first,last;const auto pc=BRep_Tool::CurveOnSurface(edges.Current(),face,first,last);
                Require(!pc.IsNull(),"窓の面上境界がありません。");
                for(int k=0;k<=8;++k){BRepClass_FaceClassifier classified(boundary,pc->Value(first+(last-first)*k/8.),tolerance.modelLinearMm);
                    Require(classified.State()==TopAbs_IN,"窓が外周や他の窓と交わるか、材料の外にあります。");}
            }
            made.Add(wires[i]);
        }
        Require(made.IsDone(),"製作の穴を追加できません。");auto result=made.Face();result.Orientation(orientation);
        BRepLib::SameParameter(result,tolerance.modelLinearMm,true);
        Require(BRepCheck_Analyzer(result).IsValid(),"製作境界から作った面が不正です。自己交差や面から離れた辺を確認してください。");
        if(const auto compact=CompactPlanarPolygon(result,tolerance.modelLinearMm))result=*compact;
        return Out::Success(StoreShape(result));
    }catch(const Standard_Failure& e){return Out::Failure(base::MakeError("FAB-O003","製作境界から面を生成できません。",e.what()));}
    catch(const std::exception& e){return Out::Failure(base::MakeError("FAB-O003","製作境界から面を生成できません。",e.what()));}
#else
    (void)support;(void)loops;(void)tolerance;
    return Out::Failure(base::MakeError("KER-E005","幾何カーネルが必要です。",{}));
#endif
}
base::Result<modeling::GuideSurfaceResult> BuildSurfaceWithHoles(
    const modeling::GuideSurfaceRequest& request,const geometry::GeometryTolerance& tolerance) {
    using Result=base::Result<modeling::GuideSurfaceResult>;
    auto outer=request;
    outer.chains.erase(std::remove_if(outer.chains.begin(),outer.chains.end(),[](const auto& c){return c.role==modeling::ChainRole::HoleBoundary||c.role==modeling::ChainRole::SourceSurface;}),outer.chains.end());
    const auto analysis=modeling::AnalyzeGuideSurfaceRequest(outer,tolerance);
    if(!analysis.HasValue())return Result::Failure(analysis.Diagnostics());
    std::vector<modeling::KernelShapeHandle> supports;
    for(const auto& chain:request.chains)if(chain.role==modeling::ChainRole::SourceSurface&&!chain.supportShapeHandle)
        return Result::Failure(base::MakeError("EXT-008","指定した支持面の形状を取得できません。",
            "別の曲面へ置き換えず、元の支持面を再構築してください。"));
    for(const auto& chain:request.chains)if(chain.role==modeling::ChainRole::SourceSurface&&chain.supportShapeHandle) {
        supports.push_back({chain.supportShapeHandle});
    }
    const bool owned=supports.empty();
    std::vector<base::Diagnostic> warnings;
    if(owned) {
        auto constrained=outer;
        for(auto chain:request.chains)if(chain.role==modeling::ChainRole::HoleBoundary){
            chain.role=modeling::ChainRole::GuideU;constrained.chains.push_back(std::move(chain));
        }
        const auto fitting=modeling::AnalyzeGuideSurfaceRequest(constrained,tolerance);
        if(!fitting.HasValue())return Result::Failure(fitting.Diagnostics());
        const auto source=BuildGuideSurface(constrained,fitting.Value(),tolerance);
        if(!source.HasValue())return source;
        supports.push_back(source.Value().handle);
        warnings=source.Diagnostics();
    }
    std::vector<std::vector<geometry::CurveSegment>> loops(1);
    for(const auto& c:outer.chains)if(c.role==modeling::ChainRole::BoundarySide)
        loops.front().insert(loops.front().end(),c.segments.begin(),c.segments.end());
    for(const auto& c:request.chains)if(c.role==modeling::ChainRole::HoleBoundary)loops.push_back(c.segments);
    double deviation=0,rms=0;
    const auto mode = !owned && request.selectedOpeningsOnly ? SupportOpenings::SelectedOnly : SupportOpenings::Preserve;
    const auto trimmed=TrimSurfaceRegion(supports,loops,tolerance,tolerance.interactiveJoinMm,&deviation,&rms,mode);
    if(owned)ReleaseShape(supports.front());
    if(!trimmed.HasValue())return Result::Failure(trimmed.Diagnostics());
    warnings.insert(warnings.end(),trimmed.Diagnostics().begin(),trimmed.Diagnostics().end());
#ifdef KACHACAD_V2_WITH_OCCT
    TopoDS_Shape shape;
    if(!LookupShape(trimmed.Value(),shape)){
        ReleaseShape(trimmed.Value());
        return Result::Failure(base::MakeError("EXT-008","切り出した面を取得できません。",{}));
    }
    auto result=detail::FinishSurfaceResult(shape,tolerance);ReleaseShape(trimmed.Value());
    if(!result.HasValue())return result;
    warnings.insert(warnings.end(),result.Diagnostics().begin(),result.Diagnostics().end());
    auto value=result.Value();value.maximumDeviationMm=std::max(value.maximumDeviationMm,deviation);value.rmsDeviationMm=rms;
    return Result::Success(std::move(value),std::move(warnings));
#else
    return Result::Failure(base::MakeError("KER-E005","幾何カーネルが必要です。",{}));
#endif
}
}
