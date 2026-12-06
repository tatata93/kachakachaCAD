#include "kachakacha/kernel/OcctSweptMaterial.h"
#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctSolidExport.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctExtrudeWires.h"
#include <BOPAlgo_MakerVolume.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepGProp.hxx>
#include <BRepLib.hxx>
#include <BRepLib_CheckCurveOnSurface.hxx>
#include <BRepTools.hxx>
#include <BRepTools_ReShape.hxx>
#include <BRep_Tool.hxx>
#include <GProp_GProps.hxx>
#include <GeomLib_IsPlanarSurface.hxx>
#include <Geom_Plane.hxx>
#include <ShapeFix_Face.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Solid.hxx>
#include <TopoDS_Wire.hxx>
#include <NCollection_List.hxx>
#include <Standard_Failure.hxx>
#include <gp_Pnt2d.hxx>
#include <algorithm>
#include <cmath>
#include <vector>

namespace kachakacha::v2::kernel::detail {
namespace {
std::optional<gp_Pnt> InteriorPoint(const TopoDS_Shape& solid, double tolerance)
{
    const auto inside=[&](const gp_Pnt& p) {
        return BRepClass3d_SolidClassifier(solid,p,tolerance).State()==TopAbs_IN;
    };
    GProp_GProps properties;BRepGProp::VolumeProperties(solid,properties);
    if(inside(properties.CentreOfMass()))return properties.CentreOfMass();
    for(TopExp_Explorer f(solid,TopAbs_FACE);f.More();f.Next()) {
        const auto face=TopoDS::Face(f.Current());
        double u0,u1,v0,v1;BRepTools::UVBounds(face,u0,u1,v0,v1);
        BRepAdaptor_Surface surface(face);
        for(double a:{.37,.61,.13,.83})for(double b:{.41,.67,.17,.89}) {
            const double u=std::lerp(u0,u1,a),v=std::lerp(v0,v1,b);
            if(BRepClass_FaceClassifier(face,gp_Pnt2d(u,v),tolerance).State()!=TopAbs_IN)continue;
            gp_Pnt point;gp_Vec du,dv;surface.D1(u,v,point,du,dv);auto normal=du.Crossed(dv);
            if(normal.Magnitude()<=1e-15)continue;normal.Normalize();
            for(double scale:{8.,32.,128.,512.})for(double sign:{-1.,1.}) {
                const auto p=point.Translated(normal*(tolerance*scale*sign));
                if(inside(p))return p;
            }
        }
    }
    return {};
}

}

bool ExportableMaterial(const TopoDS_Shape& shape,double tolerance)
{
    struct Owned {
        std::vector<modeling::KernelShapeHandle> handles;
        ~Owned(){for(auto h:handles)ReleaseShape(h);}
    } owned;
    for(TopExp_Explorer e(shape,TopAbs_SOLID);e.More();e.Next()) {
        auto solid=TopoDS::Solid(e.Current());if(!BRepLib::OrientClosedSolid(solid))return false;
        owned.handles.push_back(StoreShape(solid));
        const auto checked=CheckSolidForExport(owned.handles.back(),tolerance);
        if(!checked.HasValue()||!checked.Value().Ok())return false;
    }
    if(owned.handles.empty())return false;
    // Native closedness alone does not prove a usable output: STEP can expose
    // a bad pcurve and STL can expose a folded single surface. Check both.
    return OutputStep(owned.handles).HasValue()&&OutputStl(owned.handles,.02).HasValue();
}

TopoDS_Shape CanonicalSweepPlanes(const TopoDS_Shape& boundary,double tolerance,
    SweepFaceSet* starts,SweepFaceSet* ends)
{
    // Work only on a private copy: planar pcurve construction mutates edges.
    BRepBuilderAPI_Copy copy(boundary,true,false);if(!copy.IsDone())return {};
    const auto source=copy.Shape();
    const auto copied=[&](SweepFaceSet* map) {
        if(!map)return;
        SweepFaceSet after;
        for(SweepFaceSet::Iterator i(*map);i.More();i.Next())after.Add(copy.ModifiedShape(i.Key()));
        *map=std::move(after);
    };
    copied(starts);copied(ends);
    occ::handle<BRepTools_ReShape> replace=new BRepTools_ReShape;
    for(TopExp_Explorer f(source,TopAbs_FACE);f.More();f.Next()) {
        const auto face=TopoDS::Face(f.Current());const auto support=BRep_Tool::Surface(face);
        if(!occ::handle<Geom_Plane>::DownCast(support).IsNull())continue;
        const double limit=std::min(tolerance*.01,1e-9);
        GeomLib_IsPlanarSurface test(support,limit);if(!test.IsPlanar())continue;
        const auto outer=BRepTools::OuterWire(face);if(outer.IsNull())return {};
        BRepBuilderAPI_MakeFace make(test.Plan(),outer,true);if(!make.IsDone())return {};
        for(TopExp_Explorer w(face,TopAbs_WIRE);w.More();w.Next())
            if(!w.Current().IsSame(outer))make.Add(TopoDS::Wire(w.Current()));
        ShapeFix_Face fix(make.Face());fix.SetPrecision(tolerance);fix.SetMaxTolerance(tolerance);fix.Perform();
        auto made=fix.Face();
        double u0,u1,v0,v1;BRepTools::UVBounds(face,u0,u1,v0,v1);
        gp_Pnt p;gp_Vec du,dv;support->D1((u0+u1)*.5,(v0+v1)*.5,p,du,dv);
        auto orientation=face.Orientation();
        if(du.Crossed(dv).Dot(gp_Vec(test.Plan().Axis().Direction()))<0)
            orientation=TopAbs::Reverse(orientation);
        made.Orientation(orientation);
        for(TopExp_Explorer e(made,TopAbs_EDGE);e.More();e.Next()) {
            const auto edge=TopoDS::Edge(e.Current());
            if(BRep_Tool::Degenerated(edge))continue;
            BRepLib_CheckCurveOnSurface check(edge,made);check.Perform();
            if(!check.IsDone()||!std::isfinite(check.MaxDistance())||check.MaxDistance()>tolerance)return {};
        }
        replace->Replace(face,made);
    }
    const auto replaced=[&](SweepFaceSet* map) {
        if(!map)return;
        SweepFaceSet after;
        for(SweepFaceSet::Iterator i(*map);i.More();i.Next())after.Add(replace->Apply(i.Key()));
        *map=std::move(after);
    };
    replaced(starts);replaced(ends);
    return replace->Apply(source);
}

std::optional<TopoDS_Shape> SweptMaterialCells(const TopoDS_Shape& boundary,
    const SweptMaterialPredicate& material,double tolerance,
    SweepFaceSet* starts,SweepFaceSet* ends)
{
    try {
        BOPAlgo_MakerVolume make;make.SetNonDestructive(true);make.SetIntersect(true);
        make.SetAvoidInternalShapes(true);
        for(TopExp_Explorer f(boundary,TopAbs_FACE);f.More();f.Next())make.AddArgument(f.Current());
        make.Perform();if(make.HasErrors())return {};
        if(starts)*starts=FollowFaces(make,*starts);
        if(ends)*ends=FollowFaces(make,*ends);
        std::vector<TopoDS_Shape> keep;
        for(TopExp_Explorer s(make.Shape(),TopAbs_SOLID);s.More();s.Next()) {
            const auto point=InteriorPoint(s.Current(),tolerance);if(!point)return {};
            if(material(*point))keep.push_back(s.Current());
        }
        if(keep.empty())return {};
        auto result=keep.front();
        for(std::size_t i=1;i<keep.size();++i) {
            BRepAlgoAPI_Fuse fuse;fuse.SetNonDestructive(true);
            NCollection_List<TopoDS_Shape> a,b;a.Append(result);b.Append(keep[i]);fuse.SetArguments(a);fuse.SetTools(b);fuse.Build();
            if(!fuse.IsDone()||fuse.HasErrors())return {};result=fuse.Shape();
            if(starts)*starts=FollowFaces(fuse,*starts);
            if(ends)*ends=FollowFaces(fuse,*ends);
        }
        if(!ExportableMaterial(result,tolerance))return {};
        return result;
    } catch(const Standard_Failure&) { return {}; }
}

base::Diagnostic SweptMaterialWarning()
{
    return base::MakeWarning("THK-010","自己交差・折返し後の材料外形を立体にしました。",
        "指定した掃引の重なりを結合し、内部の重複面を除きました。元の面とワイヤーは保持しています。"
        "重なり部分の均一な板厚は保証しません。製作前に外観と穴・実肉厚を確認してください。");
}
}
#endif
