#include "kachakacha/kernel/OcctSweptMaterial.h"
#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctThickenSource.h"
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepOffsetAPI_MakeOffsetShape.hxx>
#include <BRepOffsetAPI_MakeThickSolid.hxx>
#include <BRepTools.hxx>
#include <BRep_Tool.hxx>
#include <BRep_Builder.hxx>
#include <GeomAPI_ProjectPointOnSurf.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopExp_Explorer.hxx>
#include <Standard_Failure.hxx>
#include <gp_Pnt2d.hxx>
#include <algorithm>

namespace kachakacha::v2::kernel::detail {
namespace {
bool NormalContains(const TopoDS_Shape& source,const gp_Pnt& point,double first,double last,double tolerance)
{
    for(TopExp_Explorer f(source,TopAbs_FACE);f.More();f.Next()) {
        const auto face=TopoDS::Face(f.Current());const auto support=BRep_Tool::Surface(face);
        double u0,u1,v0,v1;BRepTools::UVBounds(face,u0,u1,v0,v1);
        GeomAPI_ProjectPointOnSurf feet(point,support,u0,u1,v0,v1,std::min(tolerance*.01,1e-9));
        if(!feet.IsDone())continue;
        // Every normal foot is relevant. Using only the nearest foot erases
        // material where separate portions of a folded sweep overlap.
        for(int i=1;i<=feet.NbPoints();++i) {
            double u,v;feet.Parameters(i,u,v);
            if(BRepClass_FaceClassifier(face,gp_Pnt2d(u,v),tolerance).State()==TopAbs_OUT)continue;
            gp_Pnt base;gp_Vec du,dv;support->D1(u,v,base,du,dv);auto normal=du.Crossed(dv);
            if(normal.Magnitude()<=1e-15)continue;normal.Normalize();
            if(face.Orientation()==TopAbs_REVERSED)normal.Reverse();
            const gp_Vec delta(base,point);const double distance=delta.Dot(normal);
            if(distance>=std::min(first,last)-tolerance&&distance<=std::max(first,last)+tolerance
                &&delta.Crossed(normal).Magnitude()<=tolerance)return true;
        }
    }
    return false;
}
}

std::optional<TopoDS_Shape> NativeNormalMaterial(const TopoDS_Shape& source,
    double first,double last,double tolerance)
{
    try {
        if(const auto cylindrical=CylindricalNormalMaterial(source,first,last,tolerance))return cylindrical;
        if(FindSourceSurfaceFold(source))return {};
        BRepBuilderAPI_Copy copy(source,true,false);if(!copy.IsDone())return {};
        TopoDS_Compound boundary;BRep_Builder builder;builder.MakeCompound(boundary);
        for(TopExp_Explorer f(copy.Shape(),TopAbs_FACE);f.More();f.Next()) {
            if(const auto cylindrical=CylindricalNormalMaterial(f.Current(),first,last,tolerance)) {
                builder.Add(boundary,*cylindrical);continue;
            }
            auto start=f.Current();
            if(first!=0) {
                BRepOffsetAPI_MakeOffsetShape offset;offset.PerformBySimple(start,first);
                if(!offset.IsDone())return {};start=offset.Shape();
            }
            BRepOffsetAPI_MakeThickSolid wall;wall.MakeThickSolidBySimple(start,last-first);
            if(!wall.IsDone()||FindSourceSurfaceFold(wall.Shape()))return {};
            builder.Add(boundary,wall.Shape());
        }
        const auto canonical=CanonicalSweepPlanes(boundary,tolerance);if(canonical.IsNull())return {};
        return SweptMaterialCells(canonical,[&](const gp_Pnt& p){return NormalContains(source,p,first,last,tolerance);},tolerance);
    }catch(const Standard_Failure&){return {};}
}
}
#endif
