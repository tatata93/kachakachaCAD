#include "kachakacha/kernel/OcctSweptMaterial.h"
#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctThickenSource.h"
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepPrimAPI_MakeRevol.hxx>
#include <BRepPrimAPI_MakeSphere.hxx>
#include <BRepTools.hxx>
#include <BRepLib.hxx>
#include <BRep_Builder.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Solid.hxx>
#include <TopExp_Explorer.hxx>
#include <Standard_Failure.hxx>
#include <gp_Circ.hxx>
#include <gp_Sphere.hxx>
#include <gp_Torus.hxx>
#include <gp_Ax2.hxx>
#include <gp_Ax1.hxx>
#include <gp_Ax3.hxx>
#include <gp_Trsf.hxx>
#include <algorithm>
#include <cmath>
#include <utility>

namespace kachakacha::v2::kernel::detail {
namespace {
constexpr double Pi=3.14159265358979323846;
std::pair<double,double> RadialRange(double radius,double first,double last,double sign)
{
    const double a=radius+sign*first,b=radius+sign*last;
    return {a*b<=0?0:std::min(std::abs(a),std::abs(b)),std::max(std::abs(a),std::abs(b))};
}
TopoDS_Shape OrientMaterial(const TopoDS_Shape& shape)
{
    TopoDS_Compound all;BRep_Builder builder;builder.MakeCompound(all);
    TopoDS_Solid single;int count=0;
    for(TopExp_Explorer item(shape,TopAbs_SOLID);item.More();item.Next()) {
        auto solid=TopoDS::Solid(item.Current());if(!BRepLib::OrientClosedSolid(solid))return {};
        builder.Add(all,solid);single=solid;++count;
    }
    if(count==0)return {};
    return count==1?TopoDS_Shape(single):TopoDS_Shape(all);
}
TopoDS_Shape CheckedBoolean(const TopoDS_Shape& a,const TopoDS_Shape& b,int operation)
{
    // All operands here are private native constructions, never document shapes.
    if(operation==0){BRepAlgoAPI_Common op(a,b);return op.IsDone()&&!op.HasErrors()?op.Shape():TopoDS_Shape{};}
    if(operation==1){BRepAlgoAPI_Cut op(a,b);return op.IsDone()&&!op.HasErrors()?op.Shape():TopoDS_Shape{};}
    BRepAlgoAPI_Fuse op(a,b);return op.IsDone()&&!op.HasErrors()?op.Shape():TopoDS_Shape{};
}
TopoDS_Face Disk(double center,double radius)
{
    const auto edge=BRepBuilderAPI_MakeEdge(gp_Circ(gp_Ax2({center,0,0},gp_Dir(0,1,0)),radius)).Edge();
    return BRepBuilderAPI_MakeFace(BRepBuilderAPI_MakeWire(edge).Wire()).Face();
}
TopoDS_Shape TorusSection(double major,double inner,double outer,double tolerance)
{
    TopoDS_Shape annulus=Disk(major,outer);
    if(inner>tolerance)annulus=CheckedBoolean(annulus,Disk(major,inner),1);
    if(annulus.IsNull())return {};
    // Negative minor radius reaches the opposite meridian. Its reflected
    // annulus must be included: only retaining the positive side loses material.
    gp_Trsf mirror;mirror.SetMirror(gp_Ax2({},gp_Dir(1,0,0)));
    const auto reflected=BRepBuilderAPI_Transform(annulus,mirror,true).Shape();
    const double bound=major+outer+std::max(1.,outer);if(!std::isfinite(bound))return {};
    BRepBuilderAPI_MakePolygon border;
    for(const auto p:{gp_Pnt(0,0,-bound),gp_Pnt(bound,0,-bound),gp_Pnt(bound,0,bound),gp_Pnt(0,0,bound)})border.Add(p);
    border.Close();const auto half=BRepBuilderAPI_MakeFace(border.Wire()).Face();
    const auto a=CheckedBoolean(annulus,half,0),b=CheckedBoolean(reflected,half,0);
    return a.IsNull()||b.IsNull()?TopoDS_Shape{}:CheckedBoolean(a,b,2);
}
TopoDS_Shape RevolveSection(const TopoDS_Shape& section)
{
    // A full-turn toroidal pcurve at the axis fails STEP round-trip. Two exact
    // half-turns retain the same material with nonperiodic trimming on each face.
    TopoDS_Shape solid;
    for(TopExp_Explorer f(section,TopAbs_FACE);f.More();f.Next()) {
        const auto first=BRepPrimAPI_MakeRevol(f.Current(),gp_Ax1({},gp_Dir(0,0,1)),Pi,true).Shape();
        gp_Trsf rotate;rotate.SetRotation(gp_Ax1({},gp_Dir(0,0,1)),Pi);
        const auto second=BRepBuilderAPI_Transform(first,rotate,true).Shape();
        const auto pair=CheckedBoolean(first,second,2);if(pair.IsNull())return {};
        solid=solid.IsNull()?pair:CheckedBoolean(solid,pair,2);if(solid.IsNull())return {};
    }
    return solid;
}
std::optional<TopoDS_Shape> Spherical(const TopoDS_Face& face,const gp_Sphere& sphere,
    double first,double last,double tolerance)
{
    double u0,u1,v0,v1;BRepTools::UVBounds(face,u0,u1,v0,v1);
    // The collapsed polar edges still have to cover their complete affine UV
    // sides. Bounds or sampled area alone never prove the absence of a cutout.
    if(std::abs(u1-u0-2*Pi)>1e-10||std::abs(v0+Pi/2)>1e-10||std::abs(v1-Pi/2)>1e-10
        ||!IsCompleteRectangularFace(face,true))return {};
    const double sign=(face.Orientation()==TopAbs_REVERSED?-1.:1.)*(sphere.Position().Direct()?1.:-1.);
    const auto [inner,outer]=RadialRange(sphere.Radius(),first,last,sign);
    if(!(outer-inner>tolerance)||!std::isfinite(outer)||(inner>0&&inner<=tolerance))return {};
    TopoDS_Shape solid=BRepPrimAPI_MakeSphere(sphere.Location(),outer).Shape();
    if(inner>tolerance)solid=CheckedBoolean(solid,BRepPrimAPI_MakeSphere(sphere.Location(),inner).Shape(),1);
    if(solid.IsNull()||!ExportableMaterial(solid,tolerance))return {};
    return solid;
}
std::optional<TopoDS_Shape> Toroidal(const TopoDS_Face& face,const gp_Torus& torus,
    double first,double last,double tolerance)
{
    double u0,u1,v0,v1;BRepTools::UVBounds(face,u0,u1,v0,v1);
    if(std::abs(u1-u0-2*Pi)>1e-10||std::abs(v1-v0-2*Pi)>1e-10
        ||!IsCompleteRectangularFace(face)||torus.MajorRadius()<=torus.MinorRadius())return {};
    const double sign=(face.Orientation()==TopAbs_REVERSED?-1.:1.)*(torus.Position().Direct()?1.:-1.);
    const auto [inner,outer]=RadialRange(torus.MinorRadius(),first,last,sign);
    if(!(outer-inner>tolerance)||!std::isfinite(outer)||(inner>0&&inner<=tolerance))return {};
    const auto section=TorusSection(torus.MajorRadius(),inner,outer,tolerance);
    if(section.IsNull())return {};
    const auto local=RevolveSection(section);if(local.IsNull())return {};
    gp_Trsf placement;placement.SetTransformation(torus.Position(),gp_Ax3());
    // A negative placement can reverse the containing shape. Normalize the
    // RETURNED solids too, not only temporary handles used by export checks.
    const auto solid=OrientMaterial(BRepBuilderAPI_Transform(local,placement,true).Shape());
    if(solid.IsNull()||!ExportableMaterial(solid,tolerance))return {};
    return solid;
}
}
std::optional<TopoDS_Shape> RadialNormalMaterial(const TopoDS_Shape& source,
    double first,double last,double tolerance)
{
    try {
        if(!std::isfinite(first)||!std::isfinite(last)||!(tolerance>0))return {};
        TopoDS_Shape united;int count=0;
        for(TopExp_Explorer faces(source,TopAbs_FACE);faces.More();faces.Next()) {
            const auto face=TopoDS::Face(faces.Current());BRepAdaptor_Surface support(face);
            std::optional<TopoDS_Shape> made;
            switch(support.GetType()) {
            case GeomAbs_Cylinder:made=CylindricalNormalMaterial(face,first,last,tolerance);break;
            case GeomAbs_Sphere:made=Spherical(face,support.Sphere(),first,last,tolerance);break;
            case GeomAbs_Torus:made=Toroidal(face,support.Torus(),first,last,tolerance);break;
            default:return {};
            }
            // Never keep only the supported members of a mixed face set.
            if(!made)return {};
            united=count++==0?*made:CheckedBoolean(united,*made,2);if(united.IsNull())return {};
        }
        if(count==0||(count>1&&!ExportableMaterial(united,tolerance)))return {};
        return united;
    }catch(const Standard_Failure&){return {};}
}
}
#endif
