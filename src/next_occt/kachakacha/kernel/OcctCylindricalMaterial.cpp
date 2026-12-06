#include "kachakacha/kernel/OcctSweptMaterial.h"
#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctThickenSource.h"
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctSolidExport.h"
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepTools.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Shape.hxx>
#include <TopExp_Explorer.hxx>
#include <gp_Ax2.hxx>
#include <Standard_Failure.hxx>
#include <algorithm>
#include <cmath>

namespace kachakacha::v2::kernel::detail {
std::optional<TopoDS_Shape> CylindricalNormalMaterial(const TopoDS_Shape& source,
    double first,double last,double tolerance)
{
    try {
        TopExp_Explorer faces(source,TopAbs_FACE);if(!faces.More())return {};
        const auto face=TopoDS::Face(faces.Current());faces.Next();if(faces.More())return {};
        BRepAdaptor_Surface surface(face);if(surface.GetType()!=GeomAbs_Cylinder)return {};
        double u0,u1,v0,v1;BRepTools::UVBounds(face,u0,u1,v0,v1);
        if(std::abs(u1-u0-2*std::acos(-1.))>1e-10||!IsCompleteRectangularFace(face))return {};
        const auto cylinder=surface.Cylinder();
        const double sign=(face.Orientation()==TopAbs_REVERSED?-1.:1.)*(cylinder.Position().Direct()?1.:-1.);
        const double a=cylinder.Radius()+sign*first,b=cylinder.Radius()+sign*last;
        // Past the focal axis the radial image reverses. The material is the
        // union of ALL signed normal segments, including the disk at zero.
        const double outer=std::max(std::abs(a),std::abs(b));
        const double inner=a*b<=0?0:std::min(std::abs(a),std::abs(b));
        if(inner>0&&inner<=tolerance)return {}; // Do not silently fill a sub-tolerance cavity.
        if(!(outer-inner>tolerance)||!(v1-v0>tolerance))return {};
        const gp_Ax2 axis(cylinder.Location().Translated(gp_Vec(cylinder.Axis().Direction())*v0),
            cylinder.Axis().Direction(),cylinder.XAxis().Direction());
        TopoDS_Shape solid=BRepPrimAPI_MakeCylinder(axis,outer,v1-v0).Shape();
        if(inner>tolerance) {
            BRepAlgoAPI_Cut cut(solid,BRepPrimAPI_MakeCylinder(axis,inner,v1-v0).Shape());
            if(!cut.IsDone()||cut.HasErrors())return {};solid=cut.Shape();
        }
        if(!ExportableMaterial(solid,tolerance))return {};
        return solid;
    }catch(const Standard_Failure&){return {};}
}
}
#endif
