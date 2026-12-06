// AT-EXT-009: native swept-material exterior; UI/persistence checks are separate.
#include "kachakacha/base/TestHarness.h"
#include "kachakacha/kernel/OcctSweptMaterial.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctThicken.h"
#include "kachakacha/kernel/OcctSurfaceExtrude.h"
#ifdef KACHACAD_V2_WITH_OCCT
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRep_Builder.hxx>
#include <BRepTools.hxx>
#include <Geom_BezierCurve.hxx>
#include <Geom_SurfaceOfLinearExtrusion.hxx>
#include <Geom_CylindricalSurface.hxx>
#include <GCE2d_MakeSegment.hxx>
#include <BRep_Tool.hxx>
#include <BRepLib.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <GProp_GProps.hxx>
#include <BRepGProp.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopExp_Explorer.hxx>
#include <IntCurvesFace_ShapeIntersector.hxx>
#include <gp_Lin.hxx>
#include <gp_Pln.hxx>
#include <gp_Circ.hxx>
#include <sstream>
#include <cmath>
using namespace kachakacha::v2;
using test::Require;
namespace {
TopoDS_Face Curved()
{
    NCollection_Array1<gp_Pnt> poles(1,4);
    poles(1)={0,0,0};poles(2)={6,0,2};poles(3)={-3,0,4};poles(4)={3,0,6};
    const occ::handle<Geom_Surface> surface=new Geom_SurfaceOfLinearExtrusion(
        new Geom_BezierCurve(poles),gp_Dir(0,1,0));
    return BRepBuilderAPI_MakeFace(surface,0,1,0,4,1e-7).Face();
}
void CheckVolumeAndExports(const TopoDS_Shape& shape,double expected)
{
    GProp_GProps mass;BRepGProp::VolumeProperties(shape,mass);
    Require(std::abs(mass.Mass()-expected)<=std::max(1e-6,expected*1e-8),"analytic material volume");
    std::vector<modeling::KernelShapeHandle> handles;
    for(TopExp_Explorer s(shape,TopAbs_SOLID);s.More();s.Next())handles.push_back(kernel::StoreShape(s.Current()));
    const auto step=kernel::OutputStep(handles),stl=kernel::OutputStl(handles,.02);
    for(auto h:handles)kernel::ReleaseShape(h);
    Require(step.HasValue(),"regularized material STEP");Require(stl.HasValue(),"regularized material closed STL");
}
}
KACHA_V2_TEST(swept_material, projection_critical_parameters_recover_a_folded_curved_sweep)
{
    const auto source=Curved();const gp_Vec travel(0,0,8);
    std::ostringstream before,after;BRepTools::Write(source,before);
    const auto made=kernel::detail::PartitionSurfaceSweep(source,travel,1e-6);
    Require(made.has_value(),"exact split construction");
    CheckVolumeAndExports(made->shape,120.30);
    int mismatches=0;
    for(int x=0;x<20;++x)for(int z=0;z<90;++z) {
        const gp_Pnt p((x+.371)*.15,1.234,(z+.417)*14./90);
        IntCurvesFace_ShapeIntersector hit;hit.Load(source,1e-7);
        hit.Perform(gp_Lin(p.Translated(-travel),gp_Dir(travel)),0,8);
        const auto state=BRepClass3d_SolidClassifier(made->shape,p,1e-7).State();
        if(state!=TopAbs_ON&&(state==TopAbs_IN)!=(hit.IsDone()&&hit.NbPnt()>0))++mismatches;
    }
    Require(mismatches==0,"independent material occupancy at 1800 points");
    Require(!made->starts.IsEmpty()&&!made->ends.IsEmpty(),"cap provenance retained");
    BRepTools::Write(source,after);Require(before.str()==after.str(),"source remains byte-identical");
}
KACHA_V2_TEST(swept_material, cylindrical_normal_segments_fill_only_the_requested_radial_material)
{
    const occ::handle<Geom_Surface> support=new Geom_CylindricalSurface(gp_Ax3(),2.);
    const auto face=BRepBuilderAPI_MakeFace(support,0,2*std::acos(-1.),0,4,1e-7).Face();
    for(double amount:{.5,1.5,2.,2.5,4.5,10.}) {
        const auto made=kernel::detail::CylindricalNormalMaterial(face,0,-amount,1e-6);
        Require(made.has_value(),"normal material before/at/beyond focal axis");
        const double r=std::max(2.,std::abs(2.-amount)),inner=amount<2?2-amount:0.;
        CheckVolumeAndExports(*made,std::acos(-1.)*(r*r-inner*inner)*4);
        const auto axis=BRepClass3d_SolidClassifier(*made,gp_Pnt(0,0,2),1e-7).State();
        Require(axis==(amount<2?TopAbs_OUT:TopAbs_IN),"a hole closes only when the requested sweep reaches it");
    }
}
KACHA_V2_TEST(swept_material, full_cylinder_optimization_never_completes_a_partial_trim)
{
    const occ::handle<Geom_Surface> support=new Geom_CylindricalSurface(gp_Ax3(),2.);
    const auto partial=BRepBuilderAPI_MakeFace(support,0,1.5,0,4,1e-7).Face();
    Require(!kernel::detail::CylindricalNormalMaterial(partial,0,-3,1e-6),"partial cylinder must not become a full cylinder");
}
KACHA_V2_TEST(swept_material, public_extrude_returns_material_and_an_explicit_warning)
{
    const auto source=kernel::StoreShape(Curved());
    const auto made=kernel::BuildSurfaceExtrude(source,{0,0,1},0,8,{});
    Require(made.HasValue(),made.FirstMessageJa());
    Require(made.Value().parts.size()==1,"one connected material component");
    Require(made.Diagnostics().size()==1&&made.Diagnostics().front().code=="THK-010"
        &&made.Diagnostics().front().severity==base::Severity::Warning,"intersection warning reaches caller");
    Require(!made.Value().startProfileWires.empty()&&!made.Value().endProfileWires.empty(),"real exterior cap wires");
    TopoDS_Shape solid;Require(kernel::LookupShape(made.Value().parts.front().handle,solid),"stored checked material");
    CheckVolumeAndExports(solid,120.30);
    for(const auto& part:made.Value().parts)kernel::ReleaseShape(part.handle);kernel::ReleaseShape(source);
}
KACHA_V2_TEST(swept_material, public_thicken_preserves_requested_travel_and_warns_after_focal_fold)
{
    const occ::handle<Geom_Surface> support=new Geom_CylindricalSurface(gp_Ax3(),2.);
    const auto face=BRepBuilderAPI_MakeFace(support,0,2*std::acos(-1.),0,4,1e-7).Face();
    for(bool reverse:{false,true})for(double amount:{.5,2.,2.5,4.5}) {
        auto oriented=face;if(reverse)oriented.Reverse();
        const auto source=kernel::StoreShape(oriented);
        const auto made=kernel::ThickenSurface(source,amount,reverse?fabrication::ThicknessPlacement::Outside:
            fabrication::ThicknessPlacement::Inside,{});
        Require(made.HasValue(),made.FirstMessageJa());
        Require(made.Value().thicknessMm==amount,"requested normal travel is unchanged");
        bool warning=false;for(const auto& d:made.Diagnostics())warning=warning||d.code=="THK-010";
        Require(warning==(amount>=2),"fold warned; ordinary wall unchanged");
        TopoDS_Shape solid;Require(kernel::LookupShape(made.Value().handle,solid),"material stored");
        const double r=std::max(2.,std::abs(2.-amount)),inner=amount<2?2-amount:0.;
        CheckVolumeAndExports(solid,std::acos(-1.)*(r*r-inner*inner)*4);
        kernel::ReleaseShape(made.Value().handle);kernel::ReleaseShape(source);
    }
}
KACHA_V2_TEST(swept_material, rigid_transforms_and_start_offsets_preserve_the_material)
{
    gp_Trsf transform;transform.SetRotation(gp_Ax1({0,0,0},gp_Dir(1,2,3)),.71);
    transform.SetTranslationPart({13.2,-17.1,4.7});
    const auto face=BRepBuilderAPI_Transform(Curved(),transform,true).Shape();
    const auto direction=gp_Vec(0,0,1).Transformed(transform);
    const auto source=kernel::StoreShape(face);
    const auto made=kernel::BuildSurfaceExtrude(source,{direction.X(),direction.Y(),direction.Z()},-2,6,{});
    Require(made.HasValue(),made.FirstMessageJa());
    Require(made.Diagnostics().size()==1,"translated crossing has warning");
    TopoDS_Shape solid;Require(kernel::LookupShape(made.Value().parts.front().handle,solid),"transformed material");
    CheckVolumeAndExports(solid,120.30);
    for(const auto& part:made.Value().parts)kernel::ReleaseShape(part.handle);kernel::ReleaseShape(source);
}
KACHA_V2_TEST(swept_material, overlapping_normal_walls_preserve_real_cavities)
{
    const double pi=std::acos(-1.);
    const occ::handle<Geom_Surface> a=new Geom_CylindricalSurface(gp_Ax3({0,0,-3},gp_Dir(0,0,1)),2.);
    const occ::handle<Geom_Surface> b=new Geom_CylindricalSurface(gp_Ax3({-3,0,0},gp_Dir(1,0,0)),2.);
    const auto fa=BRepBuilderAPI_MakeFace(a,0,2*pi,0,6,1e-7).Face();
    const auto fb=BRepBuilderAPI_MakeFace(b,0,2*pi,0,6,1e-7).Face();
    TopoDS_Compound source;BRep_Builder builder;builder.MakeCompound(source);builder.Add(source,fa);builder.Add(source,fb);
    const auto aa=kernel::detail::CylindricalNormalMaterial(fa,0,-.5,1e-6);
    const auto bb=kernel::detail::CylindricalNormalMaterial(fb,0,-.5,1e-6);
    Require(aa&&bb,"two independent analytic annular walls");
    const auto intended=BRepAlgoAPI_Fuse(*aa,*bb).Shape();GProp_GProps mass;BRepGProp::VolumeProperties(intended,mass);
    const auto made=kernel::detail::NativeNormalMaterial(source,0,-.5,1e-6);
    Require(made.has_value(),"intersecting curved normal sweeps");
    CheckVolumeAndExports(*made,mass.Mass());
    Require(BRepClass3d_SolidClassifier(*made,gp_Pnt(0,0,0),1e-7).State()==TopAbs_OUT,"intersection cavity not filled");
    const auto missing=BRepAlgoAPI_Cut(intended,*made).Shape(),extra=BRepAlgoAPI_Cut(*made,intended).Shape();
    GProp_GProps m,e;BRepGProp::VolumeProperties(missing,m);BRepGProp::VolumeProperties(extra,e);
    Require(std::abs(m.Mass())<1e-6&&std::abs(e.Mass())<1e-6,"exact Boolean material difference is zero");
}
KACHA_V2_TEST(swept_material, a_trimmed_folded_sweep_uses_holes_as_material_boundaries)
{
    const auto source=Curved();const auto support=BRep_Tool::Surface(source);
    BRepBuilderAPI_MakeFace face(source);
    for(double v:{.5,2.5}) {
        const gp_Pnt2d uv[]={{.12,v},{.12,v+.6},{.20,v+.6},{.20,v}};
        BRepBuilderAPI_MakeWire hole;
        for(int i=0;i<4;++i)hole.Add(BRepBuilderAPI_MakeEdge(GCE2d_MakeSegment(uv[i],uv[(i+1)%4]).Value(),support).Edge());
        face.Add(hole.Wire());
    }
    Require(face.IsDone(),"native trim with two holes");
    auto trimmed=face.Face();BRepLib::BuildCurves3d(trimmed);
    Require(BRepCheck_Analyzer(trimmed).IsValid(),"valid original trim including holes");
    const auto made=kernel::detail::PartitionSurfaceSweep(trimmed,{0,0,8},1e-6);
    Require(made.has_value(),"trim-preserving critical split");
    int mismatches=0;
    for(int x=0;x<16;++x)for(int y=0;y<15;++y)for(int z=0;z<22;++z) {
        const gp_Pnt p((x+.371)*3./16,(y+.217)*4./15,(z+.417)*14./22);
        IntCurvesFace_ShapeIntersector hit;hit.Load(trimmed,1e-7);
        hit.Perform(gp_Lin(p.Translated({0,0,-8}),gp_Dir(0,0,1)),0,8);
        const auto state=BRepClass3d_SolidClassifier(made->shape,p,1e-7).State();
        if(state!=TopAbs_ON&&(state==TopAbs_IN)!=(hit.IsDone()&&hit.NbPnt()>0))++mismatches;
    }
    Require(mismatches==0,"5280 independent occupancy checks include hole positions");
}
#else
KACHA_V2_TEST(swept_material, unavailable_kernel_does_not_create_a_solid)
{
    const auto made=kachakacha::v2::kernel::ThickenSurface({},.5,
        kachakacha::v2::fabrication::ThicknessPlacement::Inside,{});
    kachakacha::v2::test::Require(!made.HasValue(),"missing native kernel is explicit");
}
#endif
KACHA_V2_TEST_MAIN("kernel_swept_material_tests")
