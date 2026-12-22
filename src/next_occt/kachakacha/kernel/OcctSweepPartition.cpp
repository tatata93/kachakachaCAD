#include "kachakacha/kernel/OcctSweptMaterial.h"
#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctThickenSource.h"
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include "kachakacha/kernel/OcctExtrudeWires.h"
#include <BRepTools.hxx>
#include <BRepAlgoAPI_Splitter.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepPrimAPI_MakeHalfSpace.hxx>
#include <BRepLib.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <gp_Pln.hxx>
#include <gp_Ax3.hxx>
#include <gp_Trsf.hxx>
#include <gp_Pnt2d.hxx>
#include <gp_Dir2d.hxx>
#include <gp_Vec2d.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Face.hxx>
#include <BRepGProp.hxx>
#include <BRepBndLib.hxx>
#include <Bnd_Box.hxx>
#include <GProp_GProps.hxx>
#include <Geom2dAPI_Interpolate.hxx>
#include <Geom2d_BSplineCurve.hxx>
#include <Geom2d_Line.hxx>
#include <Geom2d_TrimmedCurve.hxx>
#include <NCollection_HArray1.hxx>
#include <TopoDS_Solid.hxx>
#include <numeric>
#include <BRep_Tool.hxx>
#include <BRep_Builder.hxx>
#include <Geom_BezierCurve.hxx>
#include <Geom_BezierSurface.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Geom_RectangularTrimmedSurface.hxx>
#include <Geom_SurfaceOfLinearExtrusion.hxx>
#include <Geom_TrimmedCurve.hxx>
#include <Geom_Plane.hxx>
#include <GeomConvert_BSplineCurveToBezierCurve.hxx>
#include <IntCurvesFace_ShapeIntersector.hxx>
#include <Standard_Failure.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <gp_Lin.hxx>
#include <algorithm>
#include <cmath>
#include <vector>

namespace kachakacha::v2::kernel::detail {
namespace {
struct LinearBasis {
    occ::handle<Geom_Curve> curve;
    gp_Vec axis;
    bool alongU=true;
};

template<class Surface>
std::optional<LinearBasis> SplineBasis(const occ::handle<Surface>& s)
{
    if(s.IsNull()||s->IsURational()||s->IsVRational())return {};
    // A constant translation between every pair of control poles proves a
    // linear extrusion over the whole domain, not just at sampled points.
    for(bool alongU:{true,false}) {
        const int cross=alongU?s->NbVPoles():s->NbUPoles();
        const int degree=alongU?s->VDegree():s->UDegree();
        if(cross!=2||degree!=1)continue;
        const int count=alongU?s->NbUPoles():s->NbVPoles();
        const auto pole=[&](int i,int j){return alongU?s->Pole(i,j):s->Pole(j,i);};
        const gp_Vec axis(pole(1,1),pole(1,2));
        if(axis.Magnitude()<=1e-12)continue;
        bool linear=true;
        for(int i=2;i<=count;++i)
            if((gp_Vec(pole(i,1),pole(i,2))-axis).Magnitude()>1e-12*axis.Magnitude())linear=false;
        if(!linear)continue;
        double u0,u1,v0,v1;s->Bounds(u0,u1,v0,v1);
        return LinearBasis{alongU?s->VIso(v0):s->UIso(u0),axis,alongU};
    }
    return {};
}

std::optional<LinearBasis> Basis(occ::handle<Geom_Surface> surface)
{
    while(const auto trim=occ::handle<Geom_RectangularTrimmedSurface>::DownCast(surface))surface=trim->BasisSurface();
    if(const auto s=occ::handle<Geom_SurfaceOfLinearExtrusion>::DownCast(surface))
        return LinearBasis{s->BasisCurve(),gp_Vec(s->Direction()),true};
    if(const auto s=occ::handle<Geom_BezierSurface>::DownCast(surface))return SplineBasis(s);
    if(const auto s=occ::handle<Geom_BSplineSurface>::DownCast(surface))return SplineBasis(s);
    return {};
}

void BezierRoots(const occ::handle<Geom_BezierCurve>& curve,const gp_Vec& projection,
    double first,double last,std::vector<double>& roots)
{
    // Quadratic derivative in the Bernstein basis (degree <= 3). Roots are
    // mapped back to the ORIGINAL parameter range, without fitting curves.
    const int degree=curve->Degree();
    double d[3]{};
    for(int i=0;i<degree;++i)d[i]=gp_Vec(curve->Pole(i+1),curve->Pole(i+2)).Dot(projection)*degree;
    double a=0,b=0,c=d[0];
    if(degree==2)b=d[1]-d[0];
    if(degree==3){a=d[0]-2*d[1]+d[2];b=2*(d[1]-d[0]);}
    const double epsilon=std::max({std::abs(a),std::abs(b),std::abs(c)})*1e-14;
    const auto add=[&](double t){if(t>1e-12&&t<1-1e-12)roots.push_back(std::lerp(first,last,t));};
    if(std::abs(a)<=epsilon){if(std::abs(b)>epsilon)add(-c/b);return;}
    const double discriminant=b*b-4*a*c;if(discriminant<0)return;
    const double q=-.5*(b+std::copysign(std::sqrt(discriminant),b));
    if(q!=0){add(q/a);add(c/q);}else add(-b/(2*a));
}

std::optional<std::vector<double>> CriticalParameters(occ::handle<Geom_Curve> curve,
    const gp_Vec& projection,double first,double last)
{
    while(const auto trim=occ::handle<Geom_TrimmedCurve>::DownCast(curve))curve=trim->BasisCurve();
    std::vector<double> roots;
    if(const auto bezier=occ::handle<Geom_BezierCurve>::DownCast(curve)) {
        if(bezier->IsRational()||bezier->Degree()>3)return {};
        BezierRoots(bezier,projection,0,1,roots);
    } else if(const auto spline=occ::handle<Geom_BSplineCurve>::DownCast(curve)) {
        if(spline->IsRational()||spline->Degree()>3)return {};
        GeomConvert_BSplineCurveToBezierCurve convert(spline,first,last,1e-12);
        NCollection_Array1<double> knots(1,convert.NbArcs()+1);convert.Knots(knots);
        for(int i=1;i<=convert.NbArcs();++i) {
            BezierRoots(convert.Arc(i),projection,knots(i),knots(i+1),roots);
            if(i>1)roots.push_back(knots(i));
        }
    } else return {};
    roots.erase(std::remove_if(roots.begin(),roots.end(),[&](double u){return u<=first+1e-12||u>=last-1e-12;}),roots.end());
    std::sort(roots.begin(),roots.end());
    roots.erase(std::unique(roots.begin(),roots.end(),[](double a,double b){return std::abs(a-b)<=1e-12;}),roots.end());
    return roots;
}

// An apparent contour may run between two adjacent edges of a freeform
// patch. Trace n(u,v).travel = 0 on the original support. This is used only
// after an ordinary prism failed. Do not infer material from display facets.
struct CornerContour {
    occ::handle<Geom_Surface> support;
    gp_Vec axis;
    gp_Pnt2d corner;
    double du, dv;

    double Slope(double u,double v) const
    {
        gp_Pnt point;
        gp_Vec a,b;
        support->D1(u,v,point,a,b);
        return a.Crossed(b).Dot(axis);
    }

    // Find the first sign change measured from the corner. Zero at the
    // corner alone or a tangent without a change of side is not a fold.
    std::optional<double> Crossing(double dx,double dy,double last) const
    {
        const auto value=[&](double t){return Slope(corner.X()+t*dx,corner.Y()+t*dy);};
        const double start=value(0);
        if (!std::isfinite(start) || std::abs(start)<=1.e-12) return {};
        double low=0;
        for (int i=1;i<=64;++i) {
            double high=last*i/64.;
            if (value(high)*start>=0) {low=high;continue;}
            for (int j=0;j<54;++j) {
                const auto mid=std::midpoint(low,high);
                if (value(mid)*start>0) low=mid;
                else high=mid;
            }
            return std::midpoint(low,high);
        }
        return {};
    }

    std::optional<gp_Pnt2d> Point(double t) const
    {
        const double dx=(1.-t)*du, dy=t*dv;
        const auto h=Crossing(dx,dy,2.);
        if (!h) return {};
        return gp_Pnt2d(corner.X()+dx*(*h),corner.Y()+dy*(*h));
    }

    occ::handle<Geom2d_Curve> Trace(double tolerance,int count,double& maximum,double& rms) const
    {
        occ::handle<NCollection_HArray1<gp_Pnt2d>> points=new NCollection_HArray1<gp_Pnt2d>(1,count);
        occ::handle<NCollection_HArray1<double>> parameters=new NCollection_HArray1<double>(1,count);
        for(int i=1;i<=count;++i) {
            const double t=(i-1.)/(count-1);
            const auto p=Point(t);
            if (!p) return {};
            points->SetValue(i,*p);
            parameters->SetValue(i,t);
        }
        const auto a=points->Value(1),b=points->Value(count);
        const double length=a.Distance(b);
        if(length<=1.e-12)return {};
        occ::handle<Geom2d_Curve> curve;
        if(std::all_of(points->begin(),points->end(),[&](const gp_Pnt2d& p){
            return std::abs(gp_Vec2d(a,p).Crossed(gp_Vec2d(a,b)))<1.e-13*length*length;
        })) {
            const occ::handle<Geom2d_Line> line=new Geom2d_Line(a,gp_Dir2d(b.X()-a.X(),b.Y()-a.Y()));
            curve=new Geom2d_TrimmedCurve(line,0,length);
        } else {
            Geom2dAPI_Interpolate fit(points,parameters,false,1.e-12);
            fit.Perform();
            if (!fit.IsDone()) return {};
            curve=fit.Curve();
        }
        maximum=0;
        rms=0;
        for(int i=1;i<count;++i) {
            const double t=(i-.5)/(count-1);
            const auto root=Point(t);
            if (!root) return {};
            const auto p=curve->Value(t*curve->LastParameter());
            const auto gap=support->Value(p.X(),p.Y()).Distance(support->Value(root->X(),root->Y()));
            if (!std::isfinite(gap) || gap>tolerance*.25) return {};
            maximum=std::max(maximum,gap);
            rms+=gap*gap;
        }
        rms=std::sqrt(rms/(count-1));
        return curve;
    }
};

std::optional<TopoDS_Shape> SplitCorner(const TopoDS_Face& face,const gp_Vec& travel,
    double tolerance,double& maximum,double& rms)
{
    double u0,u1,v0,v1;
    BRepTools::UVBounds(face,u0,u1,v0,v1);
    if (!std::isfinite(u0+u1+v0+v1) || u1<=u0 || v1<=v0) return {};
    const auto surface=BRep_Tool::Surface(face);
    for(double u:{u0,u1}) for(double v:{v0,v1}) {
        CornerContour contour{surface,travel.Normalized(),{u,v},u==u0?u1-u0:u0-u1,v==v0?v1-v0:v0-v1};
        if (BRepClass_FaceClassifier(face,contour.corner,1.e-9).State()==TopAbs_OUT) continue;
        const auto a=contour.Crossing(contour.du,0,1.);
        if(!a || *a>.5) continue;
        const auto b=contour.Crossing(0,contour.dv,1.);
        if(!b || *b>.5) continue;
        contour.du*=*a;
        contour.dv*=*b;
        for(int n:{65,129,257}) {
            const auto divider=contour.Trace(tolerance,n,maximum,rms);
            if (divider.IsNull()) continue;
            BRepBuilderAPI_MakeEdge edge(divider,surface);
            if (!edge.IsDone() || !BRepLib::BuildCurve3d(edge.Edge(),1.e-9)) continue;
            BRepAlgoAPI_Splitter split;
            NCollection_List<TopoDS_Shape> stock,tools;
            stock.Append(face);
            tools.Append(edge.Edge());
            split.SetArguments(stock);
            split.SetTools(tools);
            split.SetNonDestructive(true);
            split.Build();
            if(!split.IsDone() || split.HasErrors() || !BRepCheck_Analyzer(split.Shape()).IsValid()) continue;
            int faces=0;
            for (TopExp_Explorer f(split.Shape(),TopAbs_FACE);f.More();f.Next()) ++faces;
            if(faces==2) return split.Shape();
        }
    }
    return {};
}

std::optional<TopoDS_Shape> Split(const TopoDS_Face& face,const gp_Vec& travel,double tolerance)
{
    auto support=BRep_Tool::Surface(face);
    if(!occ::handle<Geom_Plane>::DownCast(support).IsNull())return face;
    const auto basis=Basis(support);if(!basis)return {};
    const auto projection=basis->axis.Crossed(travel);
    if(projection.Magnitude()<=1e-12*basis->axis.Magnitude()*travel.Magnitude())return {};
    double u0,u1,v0,v1;BRepTools::UVBounds(face,u0,u1,v0,v1);
    const auto cuts=CriticalParameters(basis->curve,projection,basis->alongU?u0:v0,basis->alongU?u1:v1);
    if(!cuts)return {};if(cuts->empty())return face;
    {
        TopoDS_Compound pieces;BRep_Builder builder;builder.MakeCompound(pieces);
        const bool rectangular=IsCompleteRectangularFace(face);
        auto values=*cuts;values.insert(values.begin(),basis->alongU?u0:v0);values.push_back(basis->alongU?u1:v1);
        for(std::size_t i=1;i<values.size();++i) {
            BRepBuilderAPI_MakeFace make(support,basis->alongU?values[i-1]:u0,basis->alongU?values[i]:u1,
                basis->alongU?v0:values[i-1],basis->alongU?v1:values[i],tolerance);
            if(!make.IsDone())return {};auto patch=make.Face();patch.Orientation(face.Orientation());
            if(rectangular)builder.Add(pieces,patch);
            else {
                // Intersect native faces on the SAME support. This preserves
                // trim curves and holes, including holes crossing a cut line.
                BRepAlgoAPI_Common common;common.SetNonDestructive(true);
                NCollection_List<TopoDS_Shape> args,tools;args.Append(face);tools.Append(patch);
                common.SetArguments(args);common.SetTools(tools);common.Build();
                if(!common.IsDone()||common.HasErrors())return {};
                for(TopExp_Explorer f(common.Shape(),TopAbs_FACE);f.More();f.Next())builder.Add(pieces,f.Current());
            }
        }
        // These intervals form an exact cover of the original UV domain and
        // every nonrectangular patch is intersected with its original trim.
        // Do not use a whole-face area integral as this proof: OCCT 8.0.1
        // underintegrates the unsplit cubic fixture by .0043 mm² while
        // reporting zero error. Independent curve integration agrees with
        // the split faces. No geometric tolerance is widened here.
        if(!BRepCheck_Analyzer(pieces).IsValid())return {};
        return pieces;
    }
}
}

// A long, narrow secondary sweep may lose its entire starting cap in a
// Boolean against its neighbour. Introduce a transverse seam beyond the
// depth of the fold. Both intervals are kept, including the far end.
std::optional<SurfaceSweepMaterial> RecoverCornerSweep(const TopoDS_Shape& source,
    const gp_Vec& travel,double tolerance,double& maximum,double& rms,const TopoDS_Face* plane)
{
    try {
        TopExp_Explorer f(source,TopAbs_FACE);
        if(!f.More())return {};
        auto face=TopoDS::Face(f.Current());f.Next();
        if(f.More())return {};
        const auto owned=BRepBuilderAPI_Copy(face,true,false).Shape();
        const auto split=SplitCorner(TopoDS::Face(owned),travel,tolerance,maximum,rms);
        if(!split)return {};
        std::vector<TopoDS_Shape> patches;
        for(TopExp_Explorer p(*split,TopAbs_FACE);p.More();p.Next())patches.push_back(p.Current());
        GProp_GProps a,b;
        BRepGProp::SurfaceProperties(patches[0],a);
        BRepGProp::SurfaceProperties(patches[1],b);
        if(a.Mass()<b.Mass())std::swap(patches[0],patches[1]);
        TopoDS_Shape half;
        if(plane) {
            BRepPrimAPI_MakeHalfSpace limit(*plane,a.CentreOfMass());
            if(!limit.IsDone())return {};
            half=limit.Solid();
        }
        SurfaceSweepMaterial result;
        TopoDS_Compound boundary;BRep_Builder builder;builder.MakeCompound(boundary);
        const auto append=[&](const TopoDS_Shape& fragment,const gp_Vec& delta,bool first,bool last){
            BRepPrimAPI_MakePrism prism(fragment,delta,true,true);
            if(!prism.IsDone() || prism.Shape().ShapeType()!=TopAbs_SOLID)return false;
            auto solid=TopoDS::Solid(prism.Shape());
            if(!BRepLib::OrientClosedSolid(solid))return false;
            if(first)result.starts.Add(prism.FirstShape());
            if(plane && last) {
                BRepAlgoAPI_Common cut(solid,half);
                if(!cut.IsDone() || cut.HasErrors() || !BRepCheck_Analyzer(cut.Shape()).IsValid())return false;
                SweepFaceSet cap;
                for(TopExp_Explorer e(half,TopAbs_FACE);e.More();e.Next())cap.Add(e.Current());
                result.ends.Unite(FollowFaces(cut,cap));
                if(first)result.starts.Unite(FollowFaces(cut,result.starts));
                builder.Add(boundary,cut.Shape());
            } else {
                if(last)result.ends.Add(prism.LastShape());
                builder.Add(boundary,solid);
            }
            return true;
        };
        if(!append(patches.front(),travel,true,true))return {};
        if(plane) {
            gp_Trsf local; local.SetTransformation(gp_Ax3(gp_Pnt(),gp_Dir(travel)));
            Bnd_Box bounds;
            BRepBndLib::AddOptimal(BRepBuilderAPI_Transform(patches.back(),local,true).Shape(),bounds,false,false);
            if(bounds.IsVoid() || bounds.IsOpen())return {};
            const double depth=bounds.CornerMax().Z()-bounds.CornerMin().Z();
            if(depth<=tolerance || depth*2>=travel.Magnitude())return {};
            const auto shift=travel.Normalized()*(depth*2);
            gp_Trsf move;move.SetTranslation(shift);
            // The near interval must stay entirely on the source side.
            const auto stop=BRepAdaptor_Surface(*plane).Plane();
            gp_Trsf frame;frame.SetTransformation(stop.Position());
            Bnd_Box nearBounds;
            const auto moved=BRepBuilderAPI_Transform(patches.back(),move,true).Shape();
            BRepBndLib::AddOptimal(BRepBuilderAPI_Transform(moved,frame,true).Shape(),nearBounds,false,false);
            if(nearBounds.IsVoid() || nearBounds.IsOpen())return {};
            const double sign=travel.Dot(gp_Vec(stop.Axis().Direction()));
            if(sign>0 ? nearBounds.CornerMax().Z()>=-tolerance : nearBounds.CornerMin().Z()<=tolerance)return {};
            if(!append(patches.back(),shift,true,false) ||
               !append(moved,travel-shift,false,true))return {};
        } else if(!append(patches.back(),travel,true,true))return {};
        const auto occupied=[&](const gp_Pnt& p){
            IntCurvesFace_ShapeIntersector hits; hits.Load(source,tolerance);
            hits.Perform(gp_Lin(p.Translated(-travel),gp_Dir(travel)),0,travel.Magnitude());
            return hits.IsDone() && hits.NbPnt()>0;
        };
        auto starts=result.starts, ends=result.ends;
        auto made=SweptMaterialCells(boundary,occupied,tolerance,&result.starts,&result.ends);
        if(!made && !plane) {
            const auto fixed=CanonicalSweepPlanes(boundary,tolerance,&starts,&ends);
            if(fixed.IsNull())return {};
            made=SweptMaterialCells(fixed,occupied,tolerance,&starts,&ends);
            result.starts=std::move(starts);result.ends=std::move(ends);
        }
        if(!made)return {};
        result.shape=*made;
        return result;
    }catch(const Standard_Failure&){return {};}
}

bool SurfaceSweepNeedsPartition(const TopoDS_Shape& source,const gp_Vec& travel)
{
    try {
        for(TopExp_Explorer f(source,TopAbs_FACE);f.More();f.Next()) {
            const auto face=TopoDS::Face(f.Current());const auto basis=Basis(BRep_Tool::Surface(face));
            if(!basis)continue;
            const auto projection=basis->axis.Crossed(travel);
            double u0,u1,v0,v1;BRepTools::UVBounds(face,u0,u1,v0,v1);
            const double first=basis->alongU?u0:v0,last=basis->alongU?u1:v1;
            auto cuts=CriticalParameters(basis->curve,projection,first,last);if(!cuts)continue;
            cuts->insert(cuts->begin(),first);cuts->push_back(last);double previous=0;
            for(std::size_t i=1;i<cuts->size();++i) {
                gp_Pnt p;gp_Vec tangent;basis->curve->D1(((*cuts)[i-1]+(*cuts)[i])*.5,p,tangent);
                const double value=tangent.Dot(projection);
                if(value*previous<0)return true;
                if(value!=0)previous=value;
            }
        }
    }catch(const Standard_Failure&){}
    return false;
}

std::optional<SurfaceSweepMaterial> PartitionSurfaceSweep(const TopoDS_Shape& source,
    const gp_Vec& travel,double tolerance)
{
    try {
        BRepBuilderAPI_Copy copy(source,true,false);if(!copy.IsDone())return {};
        SurfaceSweepMaterial result;TopoDS_Compound boundary;BRep_Builder builder;builder.MakeCompound(boundary);
        for(TopExp_Explorer f(copy.Shape(),TopAbs_FACE);f.More();f.Next()) {
            const auto split=Split(TopoDS::Face(f.Current()),travel,tolerance);if(!split)return {};
            for(TopExp_Explorer p(*split,TopAbs_FACE);p.More();p.Next()) {
                BRepPrimAPI_MakePrism prism(p.Current(),travel,true,true);if(!prism.IsDone())return {};
                builder.Add(boundary,prism.Shape());result.starts.Add(prism.FirstShape());result.ends.Add(prism.LastShape());
            }
        }
        const auto canonical=CanonicalSweepPlanes(boundary,tolerance,&result.starts,&result.ends);
        if(canonical.IsNull())return {};
        const auto occupied=[&](const gp_Pnt& p) {
            IntCurvesFace_ShapeIntersector hits;hits.Load(source,tolerance);
            hits.Perform(gp_Lin(p.Translated(-travel),gp_Dir(travel)),0,travel.Magnitude());
            return hits.IsDone()&&hits.NbPnt()>0;
        };
        const auto made=SweptMaterialCells(canonical,occupied,tolerance,&result.starts,&result.ends);
        if(!made)return {};result.shape=*made;return result;
    }catch(const Standard_Failure&){return {};}
}
}
#endif
