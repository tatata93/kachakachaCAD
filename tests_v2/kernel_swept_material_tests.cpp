// AT-EXT-009: native swept-material exterior; UI/persistence checks are separate.
#include "kachakacha/base/TestHarness.h"
#include "kachakacha/kernel/OcctSweptMaterial.h"
#include "kachakacha/kernel/OcctContactStop.h"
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
#include <BRepAdaptor_Surface.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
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
#include <Geom_SphericalSurface.hxx>
#include <Geom_ToroidalSurface.hxx>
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
#include <gp_Ax2.hxx>
#include <algorithm>
#include <array>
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

KACHA_V2_TEST(swept_material, centered_thickness_stops_on_coincident_cylinders_with_independent_frames)
{
    using fabrication::ThicknessPlacement;
    const double angle = std::acos(-1.) / 2.;
    constexpr double radius = 5., height = 10., half = .15;
    const geometry::GeometryTolerance tolerance;
    const occ::handle<Geom_Surface> support = new Geom_CylindricalSurface(gp_Ax3(), radius);
    const auto face = BRepBuilderAPI_MakeFace(support, 0, angle, 0, height, 1e-7).Face();
    const auto source = kernel::StoreShape(face);
    const gp_Ax2 first({0, 0, -1}, {0, 0, 1}, {1, 0, 0});
    const gp_Ax2 second({0, 0, height + 1}, {0, 0, -1}, {0, 1, 0});
    base::DeterministicIdGenerator ids;
    const auto stop = [&](const gp_Ax2& axis, double inner, double outer, double width) {
        const auto stock = BRepPrimAPI_MakeCylinder(axis, outer, height + 2, width).Shape();
        const auto bore = BRepPrimAPI_MakeCylinder(axis, inner, height + 2, width).Shape();
        BRepAlgoAPI_Cut cut(stock, bore);
        Require(cut.IsDone() && !cut.HasErrors() && BRepCheck_Analyzer(cut.Shape()).IsValid(), "valid sector of an annular solid");
        const auto handle = kernel::StoreShape(cut.Shape());
        const auto frozen = kernel::CaptureOutputShape(handle);
        kernel::ReleaseShape(handle);
        Require(frozen.HasValue(), frozen.FirstMessageJa());
        const auto restored = kernel::RestoreOutputShape(frozen.Value());
        Require(restored.HasValue(), restored.FirstMessageJa());
        return kernel::ContactStopTarget{restored.Value(), {}, ids.NextTyped<base::IdKind::Entity>()};
    };
    const auto volume = [&](double inner, double outer) { return angle * height * (outer * outer - inner * inner) / 2.; };
    for (const bool coverOutside : {true, false}) {
        const double inner = coverOutside ? radius : radius - 2 * half;
        const double outer = coverOutside ? radius + 2 * half : radius;
        const std::vector stops{stop(first, inner, outer, angle / 2.), stop(second, inner, outer, angle / 2.)};
        const auto centered = kernel::ThickenPartsUntilContact(source, 2 * half, ThicknessPlacement::Centered,
            stops, tolerance, false);
        Require(centered.HasValue() && centered.Value().parts.size() == 1,
            "independently defined cylinders cover one half and leave the other: " + centered.FirstDiagnostic().detailsJa);
        const auto& part = centered.Value().parts.front();
        TopoDS_Shape shape;
        Require(kernel::LookupShape(part.handle, shape), "closed material is stored");
        CheckVolumeAndExports(shape, coverOutside ? volume(radius - half, radius) : volume(radius, radius + half));
        const auto covered = kernel::ThickenPartsUntilContact(source, half,
            coverOutside ? ThicknessPlacement::Outside : ThicknessPlacement::Inside, stops, tolerance, false);
        const std::array owners{stops[0].owner, stops[1].owner};
        Require(!covered.HasValue() && std::ranges::is_permutation(covered.FirstDiagnostic().entityIds, owners),
            "the covered side identifies both stops, regardless of radial direction");
        for (const auto& target : stops) kernel::ReleaseShape(target.shape);
        kernel::ReleaseShape(part.handle);
    }
    const auto later = stop(first, radius + .06, radius + .30, angle);
    const auto clipped = kernel::ThickenPartsUntilContact(source, half, ThicknessPlacement::Outside,
        {later}, tolerance, false);
    Require(clipped.HasValue() && clipped.Value().parts.size() == 1, clipped.FirstDiagnostic().detailsJa);
    const auto& part = clipped.Value().parts.front();
    TopoDS_Shape shape;
    Require(kernel::LookupShape(part.handle, shape), "material before the later contact is stored");
    CheckVolumeAndExports(shape, volume(radius, radius + .06));
    kernel::ReleaseShape(part.handle);
    kernel::ReleaseShape(later.shape);
    kernel::ReleaseShape(source);
}

KACHA_V2_TEST(swept_material, centered_thickness_joins_material_across_a_split_half)
{
    using fabrication::ThicknessPlacement;
    constexpr double amount = .30, sampleHeight = .075;
    const auto face = BRepBuilderAPI_MakeFace(gp_Pln(gp_Pnt(), gp_Dir(0, 0, 1)), 0, 10, 0, 10).Face();
    const auto source = kernel::StoreShape(face);
    base::DeterministicIdGenerator ids;
    const auto band = [&](double bottom, double top) {
        return kernel::ContactStopTarget{kernel::StoreShape(BRepPrimAPI_MakeBox({4, -1, bottom}, {6, 11, top}).Solid()),
            {}, ids.NextTyped<base::IdKind::Entity>()};
    };
    const auto contains = [](const TopoDS_Shape& solid, double x, double z) {
        return BRepClass3d_SolidClassifier(solid, gp_Pnt(x, 5, z), 1e-7).State() == TopAbs_IN;
    };
    for (const double side : {1., -1.}) {
        const auto stop = band(std::min(0., side), std::max(0., side));
        const auto built = kernel::ThickenUntilContact(source, amount, ThicknessPlacement::Centered, {stop}, {}, false);
        Require(built.HasValue(), "the complete half connects the pieces on the stopped half: " + built.FirstDiagnostic().detailsJa);
        TopoDS_Shape shape;
        Require(kernel::LookupShape(built.Value().handle, shape), "the joined part is stored");
        CheckVolumeAndExports(shape, 27.);
        Require(!contains(shape, 5, side * sampleHeight) && contains(shape, 5, -side * sampleHeight),
            "the band stops only the material on the occupied side");
        for (const double x : {2., 8.})
            Require(contains(shape, x, sampleHeight) && contains(shape, x, -sampleHeight),
                "both ends have the requested centered thickness");
        kernel::ReleaseShape(built.Value().handle);
        kernel::ReleaseShape(stop.shape);
    }

    const auto through = band(-1., 1.);
    const auto pieces = kernel::ThickenPartsUntilContact(source, amount, ThicknessPlacement::Centered, {through}, {}, false);
    Require(pieces.HasValue() && pieces.Value().parts.size() == 2,
        "a band through both halves leaves two separate closed parts: " + pieces.FirstDiagnostic().detailsJa);
    bool hasLeft = false, hasRight = false;
    for (const auto& part : pieces.Value().parts) {
        TopoDS_Shape shape;
        Require(kernel::LookupShape(part.handle, shape), "the separate part is stored");
        CheckVolumeAndExports(shape, 12.);
        const bool left = contains(shape, 2, sampleHeight) && contains(shape, 2, -sampleHeight);
        const bool right = contains(shape, 8, sampleHeight) && contains(shape, 8, -sampleHeight);
        Require(left != right && !contains(shape, 5, sampleHeight) && !contains(shape, 5, -sampleHeight),
            "each part spans both sides of the source with no material in the stop band");
        hasLeft |= left;
        hasRight |= right;
        kernel::ReleaseShape(part.handle);
    }
    Require(hasLeft && hasRight, "both sides of the through band survive");
    const auto single = kernel::ThickenUntilContact(source, amount, ThicknessPlacement::Centered, {through}, {}, false);
    Require(!single.HasValue(), "single-part callers reject material disconnected after both halves are combined");
    kernel::ReleaseShape(through.shape);
    kernel::ReleaseShape(source);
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
KACHA_V2_TEST(swept_material, spherical_normal_material_crosses_the_center_without_inventing_a_cavity)
{
    const double pi=std::acos(-1.);
    const occ::handle<Geom_Surface> support=new Geom_SphericalSurface(gp_Ax3(),2.);
    const auto face=BRepBuilderAPI_MakeFace(support,0,2*pi,-pi/2,pi/2,1e-7).Face();
    for(bool reverse:{false,true})for(double amount:{.5,2.,2.5,5.}) {
        auto oriented=face;if(reverse)oriented.Reverse();
        const auto made=kernel::detail::RadialNormalMaterial(oriented,0,reverse?amount:-amount,1e-6);
        Require(made.has_value(),"complete sphere normal material including the focal center");
        const double inner=amount<2?2-amount:0.,outer=std::max(2.,std::abs(2-amount));
        CheckVolumeAndExports(*made,4*pi/3*(outer*outer*outer-inner*inner*inner));
        Require(BRepClass3d_SolidClassifier(*made,gp_Pnt(0,0,0),1e-7).State()==(amount<2?TopAbs_OUT:TopAbs_IN),
            "spherical cavity closes only when the normal interval reaches the center");
    }
    const auto h=kernel::StoreShape(face);
    const auto made=kernel::ThickenSurface(h,2.5,fabrication::ThicknessPlacement::Inside,{});
    Require(made.HasValue(),made.FirstMessageJa());
    Require(made.Value().thicknessMm==2.5&&!made.Diagnostics().empty(),"public spherical fallback keeps travel and warning");
    kernel::ReleaseShape(made.Value().handle);kernel::ReleaseShape(h);
}
KACHA_V2_TEST(swept_material, torus_inside_normal_image_has_correct_volume_before_and_after_both_axes)
{
    const double pi=std::acos(-1.),major=2.;
    const occ::handle<Geom_Surface> support=new Geom_ToroidalSurface(gp_Ax3(),major,1.);
    const auto face=BRepBuilderAPI_MakeFace(support,0,2*pi,0,2*pi,1e-7).Face();
    std::ostringstream before,after;BRepTools::Write(face,before);
    for(double amount:{.5,1.,1.5,2.9,3.,3.1,5.,7.}) {
        const auto made=kernel::detail::RadialNormalMaterial(face,0,-amount,1e-6);
        Require(made.has_value(),"complete torus normal image is an exportable solid");
        const double inner=amount<1?1-amount:0.,outer=std::max(1.,std::abs(1-amount));
        double expected=2*pi*pi*major*(outer*outer-inner*inner);
        if(outer>major) {
            const double h=std::sqrt(outer*outer-major*major);
            const double area=outer*outer*(pi/2+std::asin(major/outer))+major*h;
            expected=2*pi*(major*area+2./3*h*h*h);
        }
        CheckVolumeAndExports(*made,expected);
        int wrong=0;
        for(int x=0;x<12;++x)for(int y=0;y<12;++y)for(int z=0;z<15;++z) {
            const gp_Pnt p((x+.237)/12*2*(major+outer)-(major+outer),
                (y+.371)/12*2*(major+outer)-(major+outer),(z+.127)/15*2*outer-outer);
            const double rho=std::hypot(p.X(),p.Y());
            const double near=std::hypot(rho-major,p.Z()),far=std::hypot(rho+major,p.Z());
            const bool material=(near>=inner&&near<=outer)||(far>=inner&&far<=outer);
            const auto state=BRepClass3d_SolidClassifier(*made,p,1e-7).State();
            if(state!=TopAbs_ON&&(state==TopAbs_IN)!=material)++wrong;
        }
        Require(wrong==0,"2160 independent toroidal normal-segment material points");
    }
    BRepTools::Write(face,after);Require(before.str()==after.str(),"torus source BRep is unchanged");
}
KACHA_V2_TEST(swept_material, radial_optimizations_never_complete_trimmed_spheres_or_tori)
{
    const double pi=std::acos(-1.);
    const occ::handle<Geom_Surface> sphere=new Geom_SphericalSurface(gp_Ax3(),2.);
    const occ::handle<Geom_Surface> torus=new Geom_ToroidalSurface(gp_Ax3(),2.,1.);
    const auto a=BRepBuilderAPI_MakeFace(sphere,0,2*pi,-pi/2,pi/3,1e-7).Face();
    const auto b=BRepBuilderAPI_MakeFace(torus,0,2*pi,0,1.5*pi,1e-7).Face();
    Require(!kernel::detail::RadialNormalMaterial(a,0,-3.,1e-6),"partial sphere must not become a full ball");
    Require(!kernel::detail::RadialNormalMaterial(b,0,-3.,1e-6),"partial torus must not become a full torus");
    BRepBuilderAPI_MakeFace cut(BRepBuilderAPI_MakeFace(torus,0,2*pi,0,2*pi,1e-7).Face());
    BRepBuilderAPI_MakeWire hole;
    const gp_Pnt2d uv[]={{.2,.3},{.2,.7},{.8,.7},{.8,.3}};
    for(int i=0;i<4;++i)hole.Add(BRepBuilderAPI_MakeEdge(GCE2d_MakeSegment(uv[i],uv[(i+1)%4]).Value(),torus).Edge());
    cut.Add(hole.Wire());auto trimmed=cut.Face();BRepLib::BuildCurves3d(trimmed);
    Require(BRepCheck_Analyzer(trimmed).IsValid(),"valid native torus cutout");
    Require(!kernel::detail::RadialNormalMaterial(trimmed,0,-3.,1e-6),"a torus hole is never completed by radial optimization");
}
KACHA_V2_TEST(swept_material, torus_outside_centered_and_mirrored_intervals_keep_their_material_image)
{
    const double pi=std::acos(-1.);
    const occ::handle<Geom_Surface> support=new Geom_ToroidalSurface(gp_Ax3(),2.,1.);
    const auto face=BRepBuilderAPI_MakeFace(support,0,2*pi,0,2*pi,1e-7).Face();
    gp_Trsf rotation;rotation.SetRotation(gp_Ax1({},gp_Dir(1,2,3)),.71);rotation.SetTranslationPart({13,-17,4});
    gp_Trsf mirror;mirror.SetMirror(gp_Ax2({},gp_Dir(1,0,0)));
    for(const auto& transform:{rotation,mirror})for(bool reverse:{false,true})
    for(const auto interval:{std::pair{0.,3.},std::pair{-2.5,2.5}}) {
        auto moved=BRepBuilderAPI_Transform(face,transform,true).Shape();if(reverse)moved.Reverse();
        const auto made=kernel::detail::RadialNormalMaterial(moved,interval.first,interval.second,1e-6);
        Require(made.has_value(),"outside and centered material after placement and orientation reversal");
        // A reflected standalone face keeps its topological FORWARD flag, but
        // its parametric normal reverses. Derive the independent expectation
        // from actual D1, rather than assuming physical outward is always +UV.
        BRepAdaptor_Surface movedSupport(TopoDS::Face(moved));
        gp_Pnt point;gp_Vec du,dv;movedSupport.D1(.37,.61,point,du,dv);
        auto normal=du.Crossed(dv);if(reverse)normal.Reverse();normal.Normalize();
        const auto localPoint=point.Transformed(transform.Inverted());
        gp_Vec radial(localPoint.X(),localPoint.Y(),0);radial.Normalize();
        auto outward=gp_Vec(localPoint.X()-2*radial.X(),localPoint.Y()-2*radial.Y(),localPoint.Z()).Transformed(transform);
        outward.Normalize();const double sense=normal.Dot(outward);
        Require(std::abs(sense)>1-1e-10,"reference normal is radial on a regular ring torus");
        const double sign=sense<0?-1:1;
        const double a=1+sign*interval.first,b=1+sign*interval.second;
        const double inner=a*b<=0?0:std::min(std::abs(a),std::abs(b)),outer=std::max(std::abs(a),std::abs(b));
        int wrong=0;
        for(int x=0;x<10;++x)for(int y=0;y<10;++y)for(int z=0;z<12;++z) {
            const gp_Pnt local((x+.23)/10*2*(2+outer)-(2+outer),(y+.37)/10*2*(2+outer)-(2+outer),(z+.13)/12*2*outer-outer);
            const double rho=std::hypot(local.X(),local.Y());
            const double near=std::hypot(rho-2,local.Z()),far=std::hypot(rho+2,local.Z());
            const bool material=(near>=inner&&near<=outer)||(far>=inner&&far<=outer);
            const auto state=BRepClass3d_SolidClassifier(*made,local.Transformed(transform),1e-7).State();
            if(state!=TopAbs_ON&&(state==TopAbs_IN)!=material)++wrong;
        }
        std::ostringstream context;
        context<<"1200 independent local material points: wrong="<<wrong<<" reflected="<<transform.IsNegative()
            <<" reversed="<<reverse<<" first="<<interval.first<<" last="<<interval.second
            <<" direct="<<movedSupport.Torus().Position().Direct()<<" orientation="<<moved.Orientation();
        Require(wrong==0,context.str());
    }
    const auto source=kernel::StoreShape(face);
    const auto made=kernel::ThickenSurface(source,3.,fabrication::ThicknessPlacement::Outside,{});
    Require(made.HasValue(),made.FirstMessageJa());
    Require(made.Value().thicknessMm==3&&!made.Diagnostics().empty(),"public torus outside fold is warned");
    kernel::ReleaseShape(made.Value().handle);kernel::ReleaseShape(source);
}
KACHA_V2_TEST(swept_material, intersecting_radial_materials_preserve_their_common_cavity_and_reject_partial_members)
{
    const double pi=std::acos(-1.);
    const occ::handle<Geom_Surface> sphere=new Geom_SphericalSurface(gp_Ax3(),2.5);
    const occ::handle<Geom_Surface> torus=new Geom_ToroidalSurface(gp_Ax3(),2.,1.);
    const auto a=BRepBuilderAPI_MakeFace(sphere,0,2*pi,-pi/2,pi/2,1e-7).Face();
    const auto b=BRepBuilderAPI_MakeFace(torus,0,2*pi,0,2*pi,1e-7).Face();
    TopoDS_Compound source;BRep_Builder builder;builder.MakeCompound(source);builder.Add(source,a);builder.Add(source,b);
    const auto aa=kernel::detail::RadialNormalMaterial(a,0,-.5,1e-6),bb=kernel::detail::RadialNormalMaterial(b,0,-.5,1e-6);
    Require(aa&&bb,"independent sphere and torus material");
    const auto expected=BRepAlgoAPI_Fuse(*aa,*bb).Shape();GProp_GProps mass;BRepGProp::VolumeProperties(expected,mass);
    const auto made=kernel::detail::RadialNormalMaterial(source,0,-.5,1e-6);
    Require(made.has_value(),"intersecting curved material domains form one exterior");
    CheckVolumeAndExports(*made,mass.Mass());
    Require(BRepClass3d_SolidClassifier(*made,gp_Pnt(0,0,0),1e-7).State()==TopAbs_OUT,"real common cavity remains empty");
    for(const auto& delta:{BRepAlgoAPI_Cut(expected,*made).Shape(),BRepAlgoAPI_Cut(*made,expected).Shape()}) {
        GProp_GProps difference;BRepGProp::VolumeProperties(delta,difference);
        Require(std::abs(difference.Mass())<1e-6,"both directions of native material difference are zero");
    }
    const auto partial=BRepBuilderAPI_MakeFace(torus,0,pi,0,2*pi,1e-7).Face();
    TopoDS_Compound unsupported;builder.MakeCompound(unsupported);builder.Add(unsupported,a);builder.Add(unsupported,partial);
    Require(!kernel::detail::RadialNormalMaterial(unsupported,0,-3.,1e-6),"unsupported members are never silently omitted");
}
KACHA_V2_TEST(swept_material, sub_tolerance_radial_cavities_are_refused_instead_of_filled)
{
    const double pi=std::acos(-1.);
    const occ::handle<Geom_Surface> cylinder=new Geom_CylindricalSurface(gp_Ax3(),2.);
    const occ::handle<Geom_Surface> sphere=new Geom_SphericalSurface(gp_Ax3(),2.);
    const occ::handle<Geom_Surface> torus=new Geom_ToroidalSurface(gp_Ax3(),2.,1.);
    const auto a=BRepBuilderAPI_MakeFace(cylinder,0,2*pi,0,4,1e-7).Face();
    const auto b=BRepBuilderAPI_MakeFace(sphere,0,2*pi,-pi/2,pi/2,1e-7).Face();
    const auto c=BRepBuilderAPI_MakeFace(torus,0,2*pi,0,2*pi,1e-7).Face();
    for(const auto& face:{a,b})
        Require(!kernel::detail::RadialNormalMaterial(face,0,-(2-5e-7),1e-6),"unresolved radial cavity cannot be erased");
    Require(!kernel::detail::RadialNormalMaterial(c,0,-(1-5e-7),1e-6),"unresolved toroidal cavity cannot be erased");
}
KACHA_V2_TEST(swept_material, unsupported_single_warped_panel_preserves_its_original_refusal_and_source)
{
    static const char* brep=
#include "fixtures/warped-panel-source.inc"
    ;
    TopoDS_Shape shape;BRep_Builder builder;std::istringstream input(brep);BRepTools::Read(shape,input,builder);
    Require(BRepCheck_Analyzer(shape).IsValid(),"saved warped source is a valid guide face");
    std::ostringstream before,after;BRepTools::Write(shape,before);
    const auto source=kernel::StoreShape(shape);
    const auto made=kernel::ThickenSurface(source,.8,fabrication::ThicknessPlacement::Inside,{});
    Require(!made.HasValue(),"single C0 warped support has no proven finite material-cell boundary");
    kernel::ReleaseShape(source);
    BRepTools::Write(shape,after);Require(before.str()==after.str(),"unsupported recovery leaves the source unchanged");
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
