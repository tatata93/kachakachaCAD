#include "kachakacha/base/TestHarness.h"
#include "kachakacha/kernel/OcctContactStop.h"
#include "kachakacha/kernel/OcctContactStopDetail.h"
#include "kachakacha/kernel/OcctCorrectedThicken.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctSolidExport.h"
#include "kachakacha/kernel/OcctSurfaceExtrude.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepFilletAPI_MakeFillet.hxx>
#include <BRepGProp.hxx>
#include <BRepLib.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepPrimAPI_MakeSphere.hxx>
#include <BRepPrimAPI_MakeTorus.hxx>
#include <BRepTools.hxx>
#include <BRep_Tool.hxx>
#include <GeomConvert.hxx>
#include <Geom_BezierSurface.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Geom2d_TrimmedCurve.hxx>
#include <GCE2d_MakeSegment.hxx>
#include <GProp_GProps.hxx>
#include <IntCurvesFace_ShapeIntersector.hxx>
#include <NCollection_Array1.hxx>
#include <NCollection_Array2.hxx>
#include <NCollection_IndexedMap.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <gp_Ax2.hxx>
#include <gp_Cylinder.hxx>
#include <gp_Lin.hxx>
#include <gp_Pln.hxx>
#include <gp_Sphere.hxx>
#include <gp_Trsf.hxx>

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <numbers>
#include <span>

namespace {
using namespace kachakacha::v2;
using modeling::KernelShapeHandle;
using test::Require;
using test::RequireNear;

enum class ShapeKind { Plane, Curved };
enum class Operation { Extrusion, Thickness };

constexpr std::array kDefaultUs{.13,.27,.51,.74,.91};
constexpr std::array kDefaultVs{.12,.37,.61,.87};

struct RaySamples {
    double distanceMm = .30;
    std::span<const double> us = kDefaultUs;
    std::span<const double> vs = kDefaultVs;
};

TopoDS_Face TestFace(ShapeKind shape, double low, double high, double z)
{
    if (shape == ShapeKind::Plane)
        return BRepBuilderAPI_MakeFace(gp_Pln(gp_Pnt(0,0,z),gp_Dir(0,0,1)),
            low,high,low,high).Face();

    // Both partial and full faces have curvature in two directions.
    NCollection_Array2<gp_Pnt> poles(1,3,1,3);
    for (int u=0; u<3; ++u) for (int v=0; v<3; ++v)
        poles.SetValue(u+1,v+1,gp_Pnt(std::lerp(low,high,u/2.),std::lerp(low,high,v/2.),
            z + .025*(u==2) + .020*(v==2) + .012*(u==2 && v==2)));
    const Handle(Geom_BezierSurface) surface = new Geom_BezierSurface(poles);
    return BRepBuilderAPI_MakeFace(surface,0,1,0,1,1e-7).Face();
}

TopoDS_Face ShallowCurvedSource()
{
    NCollection_Array2<gp_Pnt> poles(1,3,1,3);
    for (int u=1; u<=3; ++u) for (int v=1; v<=3; ++v)
        poles.SetValue(u,v,gp_Pnt(5*(u-1),5*(v-1),.00003*(u==3)+.00002*(v==3)));
    const Handle(Geom_BezierSurface) patch = new Geom_BezierSurface(poles);
    return BRepBuilderAPI_MakeFace(patch,0,1,0,1,1e-7).Face();
}

std::pair<TopoDS_Face,TopoDS_Face> FiniteShallowStops(double side)
{
    const auto z = side*.10;
    BRepBuilderAPI_MakeFace nearWithOpening(gp_Pln(gp_Pnt(0,0,z),gp_Dir(0,0,1)),2,6,2,8);
    BRepBuilderAPI_MakePolygon opening(gp_Pnt(2.35,3.25,z),gp_Pnt(2.35,4.25,z),
        gp_Pnt(3.05,4.25,z),gp_Pnt(3.05,3.25,z),true);
    nearWithOpening.Add(opening.Wire());
    const auto far = BRepBuilderAPI_MakeFace(gp_Pln(gp_Pnt(0,0,side*.20),gp_Dir(0,0,1)),4,8,2,8).Face();
    return {nearWithOpening.Face(),far};
}

std::string FailureOf(const auto& result)
{
    return result.Diagnostics().empty() ? result.FirstSummaryJa()
        : result.FirstSummaryJa() + " " + result.Diagnostics().front().detailsJa;
}

base::Result<KernelShapeHandle> Run(Operation op, KernelShapeHandle source,
    const std::vector<kernel::ContactStopTarget>& targets, double distanceMm = .30)
{
    using Result = base::Result<KernelShapeHandle>;
    using namespace kernel;
    const geometry::GeometryTolerance tolerance;
    if (op == Operation::Thickness) {
        const auto thick = ThickenUntilContact(source,distanceMm,fabrication::ThicknessPlacement::Outside,
            targets,tolerance,false);
        return thick.HasValue() ? Result::Success(thick.Value().handle) : Result::Failure(thick.Diagnostics());
    }
    const auto nominal = BuildSurfaceExtrude(source,{0,0,1},0,distanceMm,tolerance);
    if (!nominal.HasValue()) return Result::Failure(nominal.Diagnostics());
    const auto clipped = StopExtrusionAtContacts(nominal.Value(),{0,0,1},distanceMm,targets,tolerance);
    for (const auto& part : nominal.Value().parts) ReleaseShape(part.handle);
    return clipped.HasValue()
        ? Result::Success(clipped.Value().parts.front().handle) : Result::Failure(clipped.Diagnostics());
}

void VerifyRays(const TopoDS_Face& source, const std::vector<TopoDS_Shape>& targets, KernelShapeHandle generated,
    Operation op, bool partial, RaySamples samples = {})
{
    TopoDS_Shape result;
    Require(kernel::LookupShape(generated,result),"native output geometry");
    const auto closed = kernel::CheckSolidForExport(generated,geometry::GeometryTolerance{}.modelLinearMm);
    Require(closed.HasValue() && closed.Value().Ok(),"valid closed output with positive volume");
    BRepAdaptor_Surface surface(source);
    double u0,u1,v0,v1;
    BRepTools::UVBounds(source,u0,u1,v0,v1);
    std::vector<std::unique_ptr<IntCurvesFace_ShapeIntersector>> stops;
    for (const auto& target : targets) {
        auto stop=std::make_unique<IntCurvesFace_ShapeIntersector>();
        stop->Load(target,1e-8);
        stops.push_back(std::move(stop));
    }
    IntCurvesFace_ShapeIntersector produced;
    produced.Load(result,1e-8);
    std::vector<int> closest(stops.size());
    int hit=0, untouched=0;
    double sumSquared=0, worst=0;
    for (double u : samples.us) for (double v : samples.vs) {
        gp_Pnt p;
        gp_Vec du,dv;
        surface.D1(std::lerp(u0,u1,u),std::lerp(v0,v1,v),p,du,dv);
        auto normal=du.Crossed(dv);
        if (source.Orientation()==TopAbs_REVERSED) normal.Reverse();
        const auto travel = op == Operation::Thickness ? gp_Dir(normal) : gp_Dir(0,0,1);
        const gp_Lin ray(p,travel);
        double expected=samples.distanceMm;
        std::size_t nearest=stops.size();
        for (std::size_t i=0;i<stops.size();++i) {
            auto& stop=*stops[i];
            stop.Perform(ray,1e-7,samples.distanceMm);
            if (stop.NbPnt()>0 && stop.WParameter(1)<expected) {
                expected=stop.WParameter(1);
                nearest=i;
            }
        }
        if (nearest<stops.size()) { ++hit; ++closest[nearest]; }
        else ++untouched;
        produced.Perform(ray,-1e-5,samples.distanceMm+1e-5);
        Require(produced.NbPnt()==2,"each retained ray has a start and just one end");
        const double error=std::max(std::abs(produced.WParameter(1)),std::abs(produced.WParameter(2)-expected));
        RequireNear(error,0,1e-6,"ray stays on its original surface and terminates at first actual contact");
        sumSquared+=error*error;
        worst=std::max(worst,error);
    }
    Require(hit>0 && (partial ? untouched>0 : untouched==0),"both contact and uncovered ranges counted");
    if (stops.size()>1)
        Require(std::all_of(closest.begin(),closest.end(),[](int n){return n>0;}),
            "each obstacle is the nearest catch in at least one region");
    std::cout<<"  "<<(op==Operation::Extrusion?"extrusion":"normal thickness")
        <<(partial?" partial":" full")<<" hit="<<hit<<" untouched="<<untouched
        <<" max_mm="<<worst<<" rms_mm="<<std::sqrt(sumSquared/(hit+untouched))<<'\n';
}

void Compare(ShapeKind sourceKind, ShapeKind targetKind, bool partial)
{
    const auto source = TestFace(sourceKind,0,10,0);
    const auto target = TestFace(targetKind,partial?2:-1,partial?8:11,.16);
    const auto sourceHandle = kernel::StoreShape(source);
    const auto targetHandle = kernel::StoreShape(target);
    for (const auto op : {Operation::Extrusion,Operation::Thickness}) {
        const auto output = Run(op,sourceHandle,{{targetHandle,{}}});
        if (partial && sourceKind == ShapeKind::Curved && op == Operation::Thickness) {
            Require(!output.HasValue(),"a floating stop patch alone cannot close the normal-thickness cut");
            std::cout<<"  normal thickness partial refused: "<<FailureOf(output)<<'\n';
            continue;
        }
        Require(output.HasValue(),FailureOf(output));
        VerifyRays(source,{target},output.Value(),op,partial);
    }
    kernel::ClearShapeCache();
}
} // namespace

KACHA_V2_TEST(kernel_contact_stop_matrix, OwnerBooleanFirstContactVolumes)
{
    const auto source = BRepBuilderAPI_MakeFace(gp_Pln(gp_Pnt(0,0,0),gp_Dir(0,0,1)),0,10,0,8).Face();
    const auto sourceHandle = kernel::StoreShape(source);
    const auto box = [](double x,double y,double z,double width,double height,double depth) {
        return BRepPrimAPI_MakeBox(gp_Pnt(x,y,z),width,height,depth).Shape();
    };
    const auto body = box(0,0,1,10,8,1);
    const auto behind = box(0,0,3,10,8,1);
    const auto partial = box(2,2,1,6,4,1);
    const auto overlapNear = box(0,0,1,6,8,.5);
    const auto overlapFar = box(4,0,3,6,8,.5);
    BRepBuilderAPI_MakeFace sheet(gp_Pln(gp_Pnt(0,0,1),gp_Dir(0,0,1)),2,8,2,6);
    BRepBuilderAPI_MakePolygon opening(gp_Pnt(4,3,1),gp_Pnt(4,5,1),gp_Pnt(6,5,1),gp_Pnt(6,3,1),true);
    sheet.Add(opening.Wire());
    const auto hole = BRepAlgoAPI_Cut(body,box(4,3,0,2,2,5)).Shape();
    const auto target = [](const TopoDS_Shape& shape) {
        return kernel::ContactStopTarget{kernel::StoreShape(shape),{},{}};
    };
    auto farFace = target(body);
    NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> faces;
    TopExp::MapShapes(body,TopAbs_FACE,faces);
    for (int i = 1; i <= faces.Extent(); ++i) {
        const BRepAdaptor_Surface surface(TopoDS::Face(faces(i)));
        const auto plane = surface.Plane();
        if (std::abs(plane.Axis().Direction().Z()) > .999 && plane.Location().Z() == 2)
            farFace.face = static_cast<std::size_t>(i-1);
    }
    Require(farFace.face.has_value(),"explicit far face of the same stop");
    struct Example {
        const char* name;
        std::vector<kernel::ContactStopTarget> stops;
        double volume;
    };
    const auto first = target(body);
    const auto second = target(behind);
    const auto left = target(overlapNear);
    const auto right = target(overlapFar);
    const std::vector<Example> examples{
        {"full thin box",{first},80},
        {"partial thin box",{target(partial)},304},
        {"two overlapping footprints",{left,right},144},
        {"reversed overlapping footprints",{right,left},144},
        {"finite sheet with an opening",{target(sheet.Face())},320},
        {"finite solid with an opening",{target(hole)},96},
        {"past the requested distance",{target(box(0,0,6,10,8,1))},400},
        {"touch at the requested end",{target(box(0,0,5,10,8,1))},400},
        {"selected rear face only",{farFace},160},
        {"spaced stop bodies",{first,second},80},
        {"reversed spaced stop bodies",{second,first},80},
        {"part of the start inside a solid",{target(box(2,2,-.2,6,4,1.2))},280},
        {"sphere tangent at a side",{target(BRepPrimAPI_MakeSphere(gp_Pnt(11,4,2.5),1).Shape())},400},
    };
    for (const auto& example : examples) for (const auto op : {Operation::Extrusion,Operation::Thickness}) {
        const auto result = Run(op,sourceHandle,example.stops,5);
        Require(result.HasValue(),std::string(example.name)+" "+FailureOf(result));
        RequireNear(kernel::ShapeVolume(result.Value()).Value(),example.volume,1e-6,example.name);
        const auto inspected = kernel::CheckSolidForExport(result.Value(),1e-6);
        Require(inspected.HasValue() && inspected.Value().Ok(),example.name);
        kernel::ReleaseShape(result.Value());
    }
    kernel::ClearShapeCache();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, OwnerBooleanOverlappingSolidStarts)
{
    const auto face = BRepBuilderAPI_MakeFace(gp_Pln(gp_Pnt(0,0,0),gp_Dir(0,0,1)),0,10,0,8).Face();
    const auto source = kernel::StoreShape(face);
    const auto box = [](const gp_Pnt& lo, const gp_Pnt& hi) {
        return kernel::ContactStopTarget{kernel::StoreShape(BRepPrimAPI_MakeBox(lo, hi).Shape()),{},{}};
    };
    const std::array stops{
        box(gp_Pnt(2,2,-1), gp_Pnt(6,6,1)),
        box(gp_Pnt(4,2,-1), gp_Pnt(8,6,2)),
        box(gp_Pnt(0,0,3), gp_Pnt(10,8,4)),
        box(gp_Pnt(0,0,1), gp_Pnt(2,8,2)),
    };
    const std::array orders{std::array{0,1,2,3}, std::array{3,2,1,0}, std::array{1,3,0,2}};
    for (const auto& order : orders) {
        const std::vector<kernel::ContactStopTarget> selected{
            stops[order[0]], stops[order[1]], stops[order[2]], stops[order[3]]};
        for (const auto op : {Operation::Extrusion, Operation::Thickness}) {
            const auto made = Run(op, source, selected, 5.);
            Require(made.HasValue(), FailureOf(made));
            const kernel::detail::ShapeGuard result{made.Value()};
            const auto checked = kernel::CheckSolidForExport(result.handle, 1e-6);
            Require(checked.HasValue() && checked.Value().Ok(), "overlapping starts leave one valid part");
            RequireNear(checked.Value().volumeMm3, 136., 1e-6, "occupied starts count once");

            TopoDS_Shape shape;
            Require(kernel::LookupShape(result.handle, shape), "read the final part");
            IntCurvesFace_ShapeIntersector intersection;
            intersection.Load(shape, 1e-8);
            for (int x=0; x<10; ++x) for (int y=0; y<8; ++y) {
                const gp_Lin ray(gp_Pnt(x+.5,y+.5,0), gp_Dir(0,0,1));
                intersection.Perform(ray, -1e-5, 5.00001);
                Require(intersection.IsDone(), "check material along each column");
                const bool occupied = x>=2 && x<8 && y>=2 && y<6;
                Require(intersection.NbPnt() == (occupied ? 0 : 2), "no material behind the occupied start");
                if (!occupied) {
                    RequireNear(intersection.WParameter(1), 0., 1e-6, "the original face remains");
                    RequireNear(intersection.WParameter(2), x<2 ? 1. : 3., 1e-6, "end at first contact");
                }
            }
            Require(kernel::OutputStl({result.handle}, .01).HasValue(), "closed STL for the same part");
        }
    }
    kernel::ClearShapeCache();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, FiniteCylinderCrossingTheStartUsesTheFirstForwardHit)
{
    constexpr double radius = 2.;
    constexpr double cylinderHeight = .5;
    constexpr double requested = 4.;
    const auto source = BRepBuilderAPI_MakeFace(
        gp_Pln(gp_Pnt(0, 0, 0), gp_Dir(0, 0, 1)), -3, 3, 0, 5).Face();
    const auto tube = BRepBuilderAPI_MakeFace(
        gp_Cylinder(gp_Ax3(gp_Pnt(0, 1, cylinderHeight), gp_Dir(0, 1, 0)), radius),
        0., 2. * std::numbers::pi, 0., 3.).Face();
    const auto rear = BRepBuilderAPI_MakeFace(
        gp_Pln(gp_Pnt(0, 0, 3.5), gp_Dir(0, 0, 1)), -3, 3, 0, 5).Face();
    const kernel::detail::ShapeGuard sourceId{kernel::StoreShape(source)};
    const kernel::detail::ShapeGuard tubeId{kernel::StoreShape(tube)};
    const kernel::detail::ShapeGuard rearId{kernel::StoreShape(rear)};
    const kernel::ContactStopTarget curved{tubeId.handle, {}, {}};
    const kernel::ContactStopTarget planar{rearId.handle, {}, {}};
    const std::vector<std::vector<kernel::ContactStopTarget>> plans{{curved}, {curved, planar}, {planar, curved}};

    const auto switchX = std::sqrt(radius * radius - cylinderHeight * cylinderHeight);
    const auto integralToSwitch = .5 * (switchX * cylinderHeight
        + radius * radius * std::asin(switchX / radius));
    // The closer root is behind the start for |x| < switchX.
    const auto tubeVolume = 3. * (4. * cylinderHeight + 4. * integralToSwitch
        - .5 * std::numbers::pi * radius * radius);
    for (const auto& stops : plans) {
        const double freeEnd = stops.size() == 1 ? requested : 3.5;
        for (const auto operation : {Operation::Extrusion, Operation::Thickness}) {
            const auto built = Run(operation, sourceId.handle, stops, requested);
            Require(built.HasValue(), FailureOf(built));
            const kernel::detail::ShapeGuard result{built.Value()};
            const auto check = kernel::CheckSolidForExport(result.handle, 1e-6);
            Require(check.HasValue() && check.Value().Ok(), "closed native part around the finite cylinder");
            const auto unrelievedVolume = 18. * freeEnd + tubeVolume;
            const auto reliefRadius = kernel::detail::kContactJunctionReliefMm;
            const auto maxRemovedVolume = 2. * std::numbers::pi * reliefRadius * reliefRadius * (3. + 20. * reliefRadius);
            Require(check.Value().volumeMm3 <= unrelievedVolume + 1e-6 &&
                check.Value().volumeMm3 >= unrelievedVolume - maxRemovedVolume - 1e-6,
                "the two small relief cuts only remove material near the cylindrical contact");
            const auto stl = kernel::OutputStl({result.handle}, .008);
            Require(stl.HasValue(),FailureOf(stl));

            TopoDS_Shape solid;
            Require(kernel::LookupShape(result.handle, solid), "read the contact result");
            BRepClass3d_SolidClassifier material(solid);
            for (double x : {-2.5, -2.05, -1.98, -1.935, -1.7, -.3, 0., .6, 1.79, 1.933, 1.978, 2.04, 2.4}) {
                for (double y : {.5, 1.4, 2.5, 3.6, 4.5}) {
                    double end = freeEnd;
                    if (y > 1. && y < 4. && std::abs(x) < radius) {
                        const double span = std::sqrt(radius * radius - x * x);
                        end = cylinderHeight + (std::abs(x) < switchX ? span : -span);
                    }
                    material.Perform(gp_Pnt(x, y, end * .75), 1e-7);
                    Require(material.State() == TopAbs_IN, "keep material before the stop and outside the finite ends");
                    material.Perform(gp_Pnt(x, y, (end + requested + 1e-5) * .5), 1e-7);
                    Require(material.State() == TopAbs_OUT, "remove all material past the first forward stop");
                }
            }
        }
    }
}

KACHA_V2_TEST(kernel_contact_stop_matrix, CertifiedBooleanCutRejectsRearMaterial)
{
    const auto source = TestFace(ShapeKind::Plane,0,10,0);
    const auto stock = BRepPrimAPI_MakePrism(source,gp_Vec(0,0,.3)).Shape();
    const auto cap = TestFace(ShapeKind::Curved,-1,11,.10);
    const auto stop = BRepPrimAPI_MakePrism(cap,gp_Vec(0,0,.04)).Shape();
    const auto fullStop = kernel::StoreShape(stop);
    const auto certified = kernel::detail::TryLinearSolidEntrances(stock,gp_Vec(0,0,.3),{{fullStop,{}}},1e-6);
    Require(certified.has_value(),"exact Boolean removes the detached solid beyond a curved stop");
    const auto result = kernel::StoreShape(certified->shape);
    VerifyRays(source,{stop},result,Operation::Extrusion,false);
    const auto pocket = BRepPrimAPI_MakeBox(gp_Pnt(2,2,.1),4,4,.02).Shape();
    const auto pocketStop = kernel::StoreShape(pocket);
    Require(!kernel::detail::TryLinearSolidEntrances(stock,gp_Vec(0,0,.3),{{pocketStop,{}}},1e-6),
        "a connected part can still contain material behind a thin stop");
    kernel::ClearShapeCache();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, NormalConeProvesInteriorWithDegenerateBoundary)
{
    const auto patch = [](bool folded) {
        NCollection_Array2<gp_Pnt> poles(1,3,1,3);
        for (int u = 0; u < 3; ++u) for (int v = 0; v < 3; ++v)
            poles.SetValue(u+1,v+1,gp_Pnt(folded && u == 2 ? 3. : 5.*u, v == 2 ? 8. : 0.,
                (u == 2 ? .24 : 0.) + (v == 2 ? .12 : 0.)));
        const Handle(Geom_BezierSurface) surface = new Geom_BezierSurface(poles);
        return BRepBuilderAPI_MakeFace(surface,0,1,0,1,1e-7).Face();
    };
    const auto bound = kernel::detail::ContactNormalConeSlope(patch(false),gp_Vec(0,0,1));
    Require(bound.has_value() && *bound > 0 && *bound < .1,"degenerate outer derivative does not reverse the regular interior");
    Require(!kernel::detail::ContactNormalConeSlope(patch(false),gp_Vec(0,0,-1)),
        "opposite direction is not certified");
    Require(!kernel::detail::ContactNormalConeSlope(patch(true),gp_Vec(0,0,1)),
        "a folded support cannot certify a unique exit direction");
}

KACHA_V2_TEST(kernel_contact_stop_matrix, ReflectedPlanarThicknessUsesTheSameDirectionForMaterialAndContact)
{
    gp_Trsf reflection;
    reflection.SetMirror(gp_Ax2(gp_Pnt(0,0,0),gp_Dir(1,0,0)));
    const auto reflect = [&](const TopoDS_Face& face) {
        return TopoDS::Face(BRepBuilderAPI_Transform(face,reflection,true,false).Shape());
    };
    for (const bool reversed : {false,true}) {
        auto source = reflect(TestFace(ShapeKind::Plane,0,10,0));
        if (reversed) source.Reverse();
        Require(!BRepAdaptor_Surface(source).Plane().Position().Direct(),
            "the restored support has an indirect parameter basis");
        const auto stop = reflect(TestFace(ShapeKind::Plane,2,8,reversed ? .16 : -.16));
        const auto sourceHandle = kernel::StoreShape(source);
        const auto stopHandle = kernel::StoreShape(stop);
        const auto result = Run(Operation::Thickness,sourceHandle,{{stopHandle,{}}});
        Require(result.HasValue(),FailureOf(result));
        VerifyRays(source,{stop},result.Value(),Operation::Thickness,true);
        kernel::ClearShapeCache();
    }
}

KACHA_V2_TEST(kernel_contact_stop_matrix, SeparatedSplineGuidesStopPlanarThicknessInEitherOrder)
{
    const auto guide = [](bool right) {
        NCollection_Array1<double> uKnots(1,3), vKnots(1,2);
        uKnots.SetValue(1,0.);
        uKnots.SetValue(2,.5);
        uKnots.SetValue(3,1.);
        vKnots.SetValue(1,0.);
        vKnots.SetValue(2,1.);
        NCollection_Array1<int> uMultiplicity(1,3), vMultiplicity(1,2);
        uMultiplicity.Init(3);
        uMultiplicity.SetValue(2,1);
        vMultiplicity.Init(3);
        constexpr double x[]{-3., -.7, 2.8, 4.6};
        constexpr double z[]{-.15, .09, .17, .42};
        NCollection_Array2<gp_Pnt> poles(1,4,1,3);
        for (int i = 0; i < 4; ++i) {
            for (int j = 0; j < 3; ++j) {
                poles.SetValue(i+1,j+1,gp_Pnt(right ? 10.-x[i] : x[i], 1.+4.*j,
                    z[i] + (i == 1 && j == 1 ? .045 : 0.)));
            }
        }
        const Handle(Geom_BSplineSurface) surface = new Geom_BSplineSurface(poles,
            uKnots,vKnots,uMultiplicity,vMultiplicity,2,2);
        return BRepBuilderAPI_MakeFace(surface,0,1,0,1,1e-7).Face();
    };
    const auto source = TestFace(ShapeKind::Plane,0,10,0);
    const auto left = guide(false);
    const auto right = guide(true);
    const auto sourceHandle = kernel::StoreShape(source);
    const auto leftHandle = kernel::StoreShape(left);
    const auto rightHandle = kernel::StoreShape(right);
    for (const auto facesPicked : {0, 1, 2}) {
        std::vector<kernel::ContactStopTarget> stops{{leftHandle, {}}, {rightHandle, {}}};
        for (int i = 0; i < facesPicked; ++i) stops[i].face = 0;
        for (int order = 0; order < 2; ++order) {
            const auto result = Run(Operation::Thickness, sourceHandle, stops);
            Require(result.HasValue(), FailureOf(result));
            VerifyRays(source, {left, right}, result.Value(), Operation::Thickness, true);
            kernel::ReleaseShape(result.Value());
            std::reverse(stops.begin(), stops.end());
        }
    }
    const auto invalid = Run(Operation::Thickness, sourceHandle, {{leftHandle, 1}, {rightHandle, {}}});
    Require(!invalid.HasValue() && invalid.FirstDiagnostic().code == "KER-E006", FailureOf(invalid));

    const auto farPlane = kernel::StoreShape(TestFace(ShapeKind::Plane, -1, 11, 4.));
    const auto farPart = kernel::StoreShape(BRepPrimAPI_MakeBox(gp_Pnt(20, 0, 0), gp_Pnt(23,10,.4)).Solid());
    std::vector<kernel::ContactStopTarget> mixed{{farPart,{}}, {leftHandle,0}, {farPlane,{}}, {rightHandle,{}}};
    for (int order = 0; order < 2; ++order) {
        const auto result = Run(Operation::Thickness, sourceHandle, mixed);
        Require(result.HasValue(), FailureOf(result));
        VerifyRays(source, {left, right}, result.Value(), Operation::Thickness, true);
        kernel::ReleaseShape(result.Value());
        std::reverse(mixed.begin(), mixed.end());
    }
    kernel::ClearShapeCache();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, SelectedSolidEntranceStopsOnlyItsCoveredStartingRays)
{
    using namespace kachakacha::v2;
    const double length = .30;
    const auto source = TestFace(ShapeKind::Plane, 0, 10, 0);
    const auto sourceHandle = kernel::StoreShape(source);
    for (const double obstacleBase : {0., -1.}) {
        BRepPrimAPI_MakeBox box(gp_Pnt(-1,-1,obstacleBase),5,12,1);
        const TopoDS_Shape obstacle = box.Shape();
        const auto obstacleHandle = kernel::StoreShape(obstacle);
        const auto atStart = obstacleBase == 0 ? box.BottomFace() : box.TopFace();
        TopTools_IndexedMapOfShape faces;
        TopExp::MapShapes(obstacle, TopAbs_FACE, faces);
        const auto faceIndex = faces.FindIndex(atStart);
        Require(faceIndex > 0, "selected solid cap is in the indexed topology");
        const auto standalone = kernel::StoreShape(atStart);
        for (const auto op : {Operation::Extrusion, Operation::Thickness}) {
            const std::vector<kernel::ContactStopTarget> stops{
                {obstacleHandle, static_cast<std::size_t>(faceIndex - 1)}, {standalone, {}}, {obstacleHandle, {}}};
            for (const auto& stop : stops) {
                const auto built = Run(op, sourceHandle, {stop});
                Require(built.HasValue(), FailureOf(built));
                const auto checked = kernel::CheckSolidForExport(built.Value(), geometry::GeometryTolerance{}.modelLinearMm);
                Require(checked.HasValue() && checked.Value().Ok(), "closed solid remains");
                const bool entering = stop.shape.value == obstacleHandle.value && obstacleBase == 0;
                RequireNear(checked.Value().volumeMm3, (entering ? 60 : 100) * length, 1e-7, "material volume");
                TopoDS_Shape shape;
                Require(kernel::LookupShape(built.Value(), shape), "native geometry");
                IntCurvesFace_ShapeIntersector intersections;
                intersections.Load(shape, 1e-8);
                intersections.Perform(gp_Lin(gp_Pnt(2,5,0),gp_Dir(0,0,1)), -1e-6, length + 1e-6);
                Require(intersections.NbPnt() == (entering ? 0 : 2), "selected footprint only");
                intersections.Perform(gp_Lin(gp_Pnt(8,5,0),gp_Dir(0,0,1)), -1e-6, length + 1e-6);
                Require(intersections.NbPnt() == 2, "uncovered ray retains nominal material");
                RequireNear(intersections.WParameter(2), length, 1e-8, "nominal endpoint");
                kernel::ReleaseShape(built.Value());
            }
        }
        kernel::ReleaseShape(standalone);
        kernel::ReleaseShape(obstacleHandle);
    }
    kernel::ReleaseShape(sourceHandle);
}

KACHA_V2_TEST(kernel_contact_stop_matrix, SolidEntranceAndRaisedPartWithHole)
{
    using namespace kachakacha::v2;
    const auto source = kernel::StoreShape(TestFace(ShapeKind::Plane, 0, 10, 0));
    const auto entry = kernel::StoreShape(BRepPrimAPI_MakeBox(gp_Pnt(-1,-1,0),2,12,1).Shape());
    const TopoDS_Shape body = BRepPrimAPI_MakeBox(gp_Pnt(2,1,.1),5,8,1).Shape();
    const auto hole = BRepPrimAPI_MakeCylinder(gp_Ax2(gp_Pnt(4.5,5,-.1),gp_Dir(0,0,1)),1,1.5).Shape();
    BRepAlgoAPI_Cut cut(body, hole);
    Require(cut.IsDone() && !cut.HasErrors(), "raised part with a through hole");
    const auto other = kernel::StoreShape(cut.Shape());
    for (const auto op : {Operation::Extrusion, Operation::Thickness}) {
        const auto built = Run(op, source, {{entry, {}}, {other, {}}});
        Require(built.HasValue(), FailureOf(built));
        const auto checked = kernel::CheckSolidForExport(built.Value(), geometry::GeometryTolerance{}.modelLinearMm);
        Require(checked.HasValue() && checked.Value().Ok(), "closed solid remains after both stops");
        const double blockedArea = 40 - std::acos(-1.0);
        RequireNear(checked.Value().volumeMm3, 90 * .3 - blockedArea * .2, 1e-6, "uncovered hole and entry footprint");
        TopoDS_Shape shape;
        Require(kernel::LookupShape(built.Value(), shape), "native shape");
        IntCurvesFace_ShapeIntersector rays;
        rays.Load(shape, 1e-8);
        rays.Perform(gp_Lin(gp_Pnt(4.5,5,0),gp_Dir(0,0,1)), -1e-6,.300001);
        Require(rays.NbPnt() == 2, "material underneath opening uses the requested amount");
        RequireNear(rays.WParameter(2),.3,1e-8,"hole endpoint");
        rays.Perform(gp_Lin(gp_Pnt(4.5,7,0),gp_Dir(0,0,1)), -1e-6,.300001);
        Require(rays.NbPnt() == 2, "material underneath raised part stops at its entrance");
        RequireNear(rays.WParameter(2),.1,1e-8,"raised part endpoint");
        kernel::ReleaseShape(built.Value());
    }
    kernel::ReleaseShape(other);
    kernel::ReleaseShape(entry);
    kernel::ReleaseShape(source);
}

KACHA_V2_TEST(kernel_contact_stop_matrix, PlaneToPlane)
{
    Compare(ShapeKind::Plane,ShapeKind::Plane,false);
    Compare(ShapeKind::Plane,ShapeKind::Plane,true);
}

KACHA_V2_TEST(kernel_contact_stop_matrix, FinitePlanesStopSlightlyCurvedThickness)
{
    const auto source = ShallowCurvedSource();
    for (const double side : {1.,-1.}) {
        auto start = source;
        if (side < 0) start.Reverse();
        const auto [near, far] = FiniteShallowStops(side);
        const auto input = kernel::StoreShape(start);
        std::vector<kernel::ContactStopTarget> stops{{kernel::StoreShape(far),{}},{kernel::StoreShape(near),{}}};
        for (int order = 0; order < 2; ++order) {
            const auto result = kernel::ThickenUntilContact(input,.30,fabrication::ThicknessPlacement::Outside,
                stops,geometry::GeometryTolerance{},false);
            Require(result.HasValue(),FailureOf(result));
            Require(result.FirstSummaryJa().find("位置ずれ上限") != std::string::npos,
                "the fallback reports its limit at the finite edge");
            VerifyRays(start,{near,far},result.Value().handle,Operation::Thickness,true);
            std::reverse(stops.begin(),stops.end());
        }
    }
    kernel::ClearShapeCache();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, TrimmedPlaneMakesSolidUnreachable)
{
    const auto source = ShallowCurvedSource();
    const auto [near, far] = FiniteShallowStops(1.0);
    const auto behind = BRepPrimAPI_MakeSphere(gp_Pnt(5.1,6.1,.28),.12).Shape();
    const auto earlier = BRepPrimAPI_MakeBox(gp_Pnt(5,6,.05),.20,.20,.30).Shape();
    const auto distant = TestFace(ShapeKind::Curved,11,12,.12);
    const auto input = kernel::StoreShape(source);
    const kernel::ContactStopTarget nearSheet{kernel::StoreShape(near),{},{}}, farSheet{kernel::StoreShape(far),{},{}},
        afterSheet{kernel::StoreShape(behind),{},{}}, beforeSheet{kernel::StoreShape(earlier),{},{}},
        distantSheet{kernel::StoreShape(distant),{},{}};
    const auto baseline = Run(Operation::Thickness,input,{nearSheet,farSheet});
    Require(baseline.HasValue(),FailureOf(baseline));
    const auto volume = kernel::ShapeVolume(baseline.Value());
    Require(volume.HasValue(),FailureOf(volume));
    const auto nativeSource = kernel::CaptureOutputShape(input);
    Require(nativeSource.HasValue(),FailureOf(nativeSource));
    for (const auto& stops : {std::vector{nearSheet,farSheet,afterSheet},
             std::vector{distantSheet,afterSheet,farSheet,nearSheet}}) {
        const auto result = Run(Operation::Thickness,input,stops);
        Require(result.HasValue(),FailureOf(result));
        RequireNear(kernel::ShapeVolume(result.Value()).Value(),volume.Value(),1e-8,
            "the sphere does not remove any material once the finite plane has stopped the sweep");
        VerifyRays(source,{near,far},result.Value(),Operation::Thickness,true);
        kernel::ReleaseShape(result.Value());
    }
    for (const auto& stops : {std::vector{nearSheet,farSheet,beforeSheet},
             std::vector{beforeSheet,farSheet,nearSheet}}) {
        const auto crossed = Run(Operation::Thickness,input,stops);
        Require(crossed.HasValue(),FailureOf(crossed));
        Require(kernel::ShapeVolume(crossed.Value()).Value() < volume.Value() - 1e-8,
            "the box ahead of the plane must remove material");
        VerifyRays(source,{near,far,earlier},crossed.Value(),Operation::Thickness,true);
        kernel::ReleaseShape(crossed.Value());
    }
    const auto actualSource = kernel::CaptureOutputShape(input);
    Require(actualSource.HasValue(),FailureOf(actualSource));
    Require(actualSource.Value() == nativeSource.Value(),
        "both the clear and obstructed paths preserve the source surface");
    kernel::ClearShapeCache();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, PlanarThicknessWithALineOnlyJunction)
{
    const auto source = TestFace(ShapeKind::Plane,0,10,0);
    BRepBuilderAPI_MakePolygon triangle(gp_Pnt(10,5,0), gp_Pnt(8,8,0), gp_Pnt(9,6,.2), true);
    const auto stop = BRepBuilderAPI_MakeFace(triangle.Wire(),true).Face();
    const auto result = kernel::ThickenUntilContact(kernel::StoreShape(source),.3,
        fabrication::ThicknessPlacement::Outside,{{kernel::StoreShape(stop),{}}},
        geometry::GeometryTolerance{},false);
    Require(result.HasValue(),FailureOf(result));
    Require(result.FirstSummaryJa().find("逃げ") != std::string::npos, "local contact relief is reported");
    const auto handle = result.Value().handle;
    VerifyRays(source,{stop},handle,Operation::Thickness,true);
    const auto step = kernel::BuildStepText(handle,1e-6);
    const auto stl = kernel::BuildBinaryStl(handle,.02);
    Require(step.HasValue(),FailureOf(step));
    Require(stl.HasValue(),FailureOf(stl));
    kernel::ClearShapeCache();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, PlaneToCurved)
{
    Compare(ShapeKind::Plane,ShapeKind::Curved,false);
    Compare(ShapeKind::Plane,ShapeKind::Curved,true);
}

KACHA_V2_TEST(kernel_contact_stop_matrix, CurvedToPlane)
{
    Compare(ShapeKind::Curved,ShapeKind::Plane,false);
    Compare(ShapeKind::Curved,ShapeKind::Plane,true);
}

KACHA_V2_TEST(kernel_contact_stop_matrix, CurvedToCurved)
{
    Compare(ShapeKind::Curved,ShapeKind::Curved,false);
    Compare(ShapeKind::Curved,ShapeKind::Curved,true);
}

KACHA_V2_TEST(kernel_contact_stop_matrix, CurvedSourceAlreadyBoundsTheTargetSolid)
{
    const auto source = kernel::StoreShape(TestFace(ShapeKind::Curved,0,10,0));
    const geometry::GeometryTolerance tolerance;
    const auto extrusion = kernel::BuildSurfaceExtrude(source,{0,0,1},0,.30,tolerance);
    Require(extrusion.HasValue(), FailureOf(extrusion));
    const auto frozen = kernel::CaptureOutputShape(extrusion.Value().parts.front().handle);
    Require(frozen.HasValue(), FailureOf(frozen));
    const auto obstacle = kernel::RestoreOutputShape(frozen.Value());
    Require(obstacle.HasValue(), FailureOf(obstacle));
    using fabrication::ThicknessPlacement;
    const auto occupied = kernel::ThickenUntilContact(source,.3,ThicknessPlacement::Outside,
        {{obstacle.Value(),{}}},tolerance,false);
    Require(!occupied.HasValue() && FailureOf(occupied).find("残る部分がありません")!=std::string::npos,
        "the entire starting face points into an existing solid");
    const auto opposite = kernel::ThickenUntilContact(source,.3,ThicknessPlacement::Inside,
        {{obstacle.Value(),{}}},tolerance,false);
    Require(opposite.HasValue(), FailureOf(opposite));
    const auto coincidentGuide = kernel::ThickenUntilContact(source,.3,ThicknessPlacement::Outside,
        {{source,{}}},tolerance,false);
    Require(coincidentGuide.HasValue(), FailureOf(coincidentGuide));
    kernel::ClearShapeCache();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, CenteredThicknessKeepsTheUnoccupiedHalf)
{
    using fabrication::ThicknessPlacement;
    const geometry::GeometryTolerance tolerance;
    base::DeterministicIdGenerator ids;
    for (const auto kind : {ShapeKind::Plane, ShapeKind::Curved}) {
        const auto face = TestFace(kind, 0, 10, 0);
        const auto source = kernel::StoreShape(face);
        const auto blocker = [&](double height) {
            const kernel::detail::ShapeGuard native{kernel::StoreShape(BRepPrimAPI_MakePrism(face, gp_Vec(0, 0, height)).Shape())};
            const auto frozen = kernel::CaptureOutputShape(native.handle);
            Require(frozen.HasValue(), FailureOf(frozen));
            const auto restored = kernel::RestoreOutputShape(frozen.Value());
            Require(restored.HasValue(), FailureOf(restored));
            return kernel::ContactStopTarget{restored.Value(), {}, ids.NextTyped<base::IdKind::Entity>()};
        };
        const std::vector occupied{blocker(.30), blocker(-.30)};
        for (const auto opposite : {ThicknessPlacement::Inside, ThicknessPlacement::Outside}) {
            const std::vector target{occupied[opposite == ThicknessPlacement::Inside ? 0 : 1]};
            const auto expected = kernel::ThickenUntilContact(source, .15, opposite, target, tolerance, false);
            Require(expected.HasValue(), FailureOf(expected));
            const auto centered = kernel::ThickenPartsUntilContact(source, .30, ThicknessPlacement::Centered, target, tolerance, false);
            Require(centered.HasValue(), "an occupied half must leave the other half: " + FailureOf(centered));
            Require(centered.Value().parts.size() == 1, "the unoccupied half is one closed part");
            const auto& part = centered.Value().parts.front();
            RequireNear(part.volumeMm3, expected.Value().volumeMm3, 1e-7, "the remaining half keeps its specified thickness");
            const auto actual = kernel::CaptureOutputShape(part.handle);
            const auto reference = kernel::CaptureOutputShape(expected.Value().handle);
            Require(actual.HasValue() && reference.HasValue() && actual.Value() == reference.Value(),
                "the surviving solid is the same as the corresponding one-sided thickness");
            Require(kernel::BuildStepForSelection({part.handle}, 1e-6).HasValue(), "the surviving half exports to STEP");
            Require(kernel::BuildBinaryStlForSelection({part.handle}, .02).HasValue(), "the surviving half exports to closed STL");
        }
        const auto fullyOccupied = kernel::ThickenPartsUntilContact(source, .30, ThicknessPlacement::Centered,
            occupied, tolerance, false);
        const std::array owners{occupied[0].owner, occupied[1].owner};
        Require(!fullyOccupied.HasValue() && std::ranges::is_permutation(fullyOccupied.FirstDiagnostic().entityIds, owners),
            "an occupied start on both sides rejects the operation and identifies both solids");

        if (kind == ShapeKind::Plane) {
            const auto cap = kernel::StoreShape(TestFace(ShapeKind::Plane, -1, 11, -.06));
            const auto clipped = kernel::ThickenPartsUntilContact(source, .30, ThicknessPlacement::Centered,
                {occupied.front(), {cap, {}}}, tolerance, false);
            Require(clipped.HasValue() && clipped.Value().parts.size() == 1, FailureOf(clipped));
            RequireNear(clipped.Value().parts.front().volumeMm3, 6., 1e-7, "the remaining side also stops at its first boundary");
        }
        kernel::ClearShapeCache();
    }
}

KACHA_V2_TEST(kernel_contact_stop_matrix, SeveralFacesAndPartsAtDifferentDepths)
{
    const auto source=TestFace(ShapeKind::Plane,0,10,0);
    BRepBuilderAPI_MakeFace plate(gp_Pln(gp_Pnt(0,0,.09),gp_Dir(0,0,1)),0,7,0,9);
    BRepBuilderAPI_MakePolygon hole;
    for (const auto& point : {gp_Pnt(2,2,.09),gp_Pnt(2,6,.09),gp_Pnt(5,6,.09),gp_Pnt(5,2,.09)})
        hole.Add(point);
    hole.Close();
    plate.Add(hole.Wire());
    const std::vector<TopoDS_Shape> targets{plate.Face(),TestFace(ShapeKind::Curved,1,9,.16),
        BRepPrimAPI_MakeBox(gp_Pnt(6,0,.12),gp_Pnt(8,6,.24)).Solid(),
        BRepPrimAPI_MakeBox(gp_Pnt(8.8,0,.15),gp_Pnt(10,5,.28)).Solid()};
    const auto input=kernel::StoreShape(source);
    std::vector<kernel::ContactStopTarget> picks;
    for (const auto& target : targets) picks.push_back({kernel::StoreShape(target),{}});
    for (const auto op : {Operation::Extrusion,Operation::Thickness}) {
        for (int order=0;order<2;++order) {
            const auto result=Run(op,input,picks);
            Require(result.HasValue(),FailureOf(result));
            VerifyRays(source,targets,result.Value(),op,true);
            std::reverse(picks.begin(),picks.end());
        }
    }
    kernel::ClearShapeCache();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, ClosedSphereWithoutPhysicalBoundaryAndSolidSphere)
{
    const auto face=TestFace(ShapeKind::Plane,4.6,5.4,0);
    const auto input=kernel::StoreShape(face);
    const gp_Pnt center(5,5,.17);
    const gp_Sphere sphere(gp_Ax3(center,gp_Dir(0,0,1)),.125);
    const std::vector<TopoDS_Shape> stops{BRepBuilderAPI_MakeFace(sphere).Face(),
        BRepPrimAPI_MakeSphere(center,.125).Solid()};
    for (const auto& target : stops) {
        const auto stop=kernel::StoreShape(target);
        for (const auto op : {Operation::Extrusion,Operation::Thickness}) {
            const auto result=Run(op,input,{{stop,{}}});
            Require(result.HasValue(),FailureOf(result));
            VerifyRays(face,{target},result.Value(),op,true);
        }
    }
    kernel::ClearShapeCache();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, PeriodicSolidShadowAcrossEquatorInBothOrders)
{
    const auto face = BRepBuilderAPI_MakeFace(gp_Pln(gp_Pnt(), gp_Dir(0,0,1)), -5,5,-4,4).Face();
    const auto ring = BRepPrimAPI_MakeTorus(gp_Ax2(gp_Pnt(.1,.15,.31),gp_Dir(0,0,1)),1.5,.22).Shape();
    const auto cylinder = BRepPrimAPI_MakeCylinder(gp_Ax2(gp_Pnt(1.1,0,.16),gp_Dir(0,0,1)),1.4,.4).Shape();
    BRepFilletAPI_MakeFillet fillet(cylinder);
    for (TopExp_Explorer edges(cylinder,TopAbs_EDGE); edges.More(); edges.Next()) {
        const auto edge=TopoDS::Edge(edges.Current());
        if (BRepAdaptor_Curve(edge).GetType()==GeomAbs_Circle) fillet.Add(.04,edge);
    }
    fillet.Build();
    Require(fillet.IsDone(),"rounded solid available for the periodic shadow comparison");
    const std::vector<TopoDS_Shape> stops{ring,fillet.Shape()};
    const auto source = kernel::StoreShape(face);
    std::vector<kernel::ContactStopTarget> targets;
    for (const auto& stop : stops) targets.push_back({kernel::StoreShape(stop),{}});

    std::array<double,29> us{};
    std::array<double,23> vs{};
    for (std::size_t i=0; i<us.size(); ++i) us[i]=(i+.37)/us.size();
    for (std::size_t i=0; i<vs.size(); ++i) vs[i]=(i+.61)/vs.size();
    const RaySamples samples{.5,us,vs};
    for (const auto op : {Operation::Extrusion,Operation::Thickness}) {
        for (int order=0; order<2; ++order) {
            const auto result = Run(op,source,targets,samples.distanceMm);
            Require(result.HasValue(),FailureOf(result));
            VerifyRays(face,stops,result.Value(),op,true,samples);
            TopoDS_Shape output;
            Require(kernel::LookupShape(result.Value(),output),"trimmed stock remains present");
            for (const auto& stop : stops) {
                BRepAlgoAPI_Common common(output,stop);
                Require(common.IsDone() && !common.HasErrors(),"intersection with each stop remains measurable");
                GProp_GProps amount;
                BRepGProp::VolumeProperties(common.Shape(),amount);
                RequireNear(amount.Mass(),0,1e-8,"no shared volume with either rounded solid");
            }
            kernel::ReleaseShape(result.Value());
            std::reverse(targets.begin(),targets.end());
        }
    }
    kernel::ClearShapeCache();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, ConvexAndConcaveCylindersAgainstPlane)
{
    const gp_Cylinder cylinder(gp_Ax3(gp_Pnt(),gp_Dir(0,0,1)),5);
    for (bool inside : {false,true}) {
        auto face=BRepBuilderAPI_MakeFace(cylinder,-.4,.4,-2,2).Face();
        if (inside) face.Reverse();
        const gp_Pln plane(gp_Pnt(inside?4.55:5.16,0,0),gp_Dir(1,0,0));
        const auto target=BRepBuilderAPI_MakeFace(plane,-4,4,-4,4).Face();
        const auto result=Run(Operation::Thickness,kernel::StoreShape(face),{{kernel::StoreShape(target),{}}});
        Require(result.HasValue(),FailureOf(result));
        VerifyRays(face,{target},result.Value(),Operation::Thickness,true);
    }
    auto interior=BRepBuilderAPI_MakeFace(cylinder,-.4,.4,-2,2).Face();
    interior.Reverse();
    const auto crossing=BRepBuilderAPI_MakeFace(
        gp_Pln(gp_Pnt(4.82,0,0),gp_Dir(1,0,0)),-4,4,-4,4).Face();
    const auto disconnected=Run(Operation::Thickness,kernel::StoreShape(interior),
        {{kernel::StoreShape(crossing),{}}});
    Require(!disconnected.HasValue(),"zero-width joins cannot connect separate closed sections into one part");
    std::cout<<"  zero-width join refused: "<<FailureOf(disconnected)<<'\n';
    kernel::ClearShapeCache();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, CylindricalThicknessAtFinitePlanesInBothOrders)
{
    constexpr double rad = std::numbers::pi / 180.;
    const gp_Ax3 axes(gp_Pnt(), gp_Dir(0,0,1), gp_Dir(1,0,0));
    const auto face = BRepBuilderAPI_MakeFace(gp_Cylinder(axes,12.),-25.*rad,25.*rad,0.,28.).Face();
    const auto finitePlane = [](double distance, double angle, double bottom, double top) {
        const gp_Dir normal(std::cos(angle),std::sin(angle),0.);
        const gp_Dir tangent(-normal.Y(),normal.X(),0.);
        const gp_Ax3 frame(gp_Pnt(distance*normal.X(),distance*normal.Y(),0.),normal,tangent);
        return BRepBuilderAPI_MakeFace(gp_Pln(frame),-7.,7.,bottom,top).Face();
    };
    const std::array planes{finitePlane(12.35,0.,0.,16.),finitePlane(12.62,12.*rad,8.,28.)};
    const auto source = kernel::StoreShape(face);
    const std::array stops{kernel::StoreShape(planes[0]),kernel::StoreShape(planes[1])};
    const std::array<std::vector<int>,4> orders{{{0},{1},{0,1},{1,0}}};
    const std::array expectedVolume{248.856761209,273.818850119,225.826132688,225.826132688};
    std::array<double,101> around{};
    for (std::size_t i=0;i<around.size();++i) around[i]=(.17+i*.495)/50.;
    const std::array heights{1.13/28.,4.27/28.,7.58/28.,8.23/28.,12.1/28.,15.4/28.,16.67/28.,20.2/28.,24.46/28.,27.3/28.};
    const RaySamples samples{1.,around,heights};
    for (std::size_t i=0;i<orders.size();++i) {
        std::vector<kernel::ContactStopTarget> targets;
        std::vector<TopoDS_Shape> shapes;
        for (const int index : orders[i]) {
            targets.push_back({stops[index],{}});
            shapes.push_back(planes[index]);
        }
        const auto result = kernel::ThickenUntilContact(source,1.,fabrication::ThicknessPlacement::Outside,
            targets,geometry::GeometryTolerance{},false);
        Require(result.HasValue(),FailureOf(result));
        VerifyRays(face,shapes,result.Value().handle,Operation::Thickness,true,samples);
        RequireNear(result.Value().volumeMm3,expectedVolume[i],1.e-4,"volume of the retained cylindrical ring sector");
        kernel::ReleaseShape(result.Value().handle);
    }
    kernel::ClearShapeCache();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, CuttingColumnsOnlyWhereThePlanarStartIsInsideAWholeSolid)
{
    const auto face = TestFace(ShapeKind::Plane,0,10,0);
    const auto source = kernel::StoreShape(face);
    const auto nominal = Run(Operation::Thickness,source,{},.50);
    Require(nominal.HasValue(),FailureOf(nominal));
    TopoDS_Shape stock;
    Require(kernel::LookupShape(nominal.Value(),stock),"nominal planar stock available");
    const auto box = [](const gp_Pnt& low,const gp_Pnt& high) {
        return kernel::StoreShape(BRepPrimAPI_MakeBox(low,high).Solid());
    };
    base::DeterministicIdGenerator ids;
    const auto first=ids.NextTyped<base::IdKind::Entity>();
    const auto second=ids.NextTyped<base::IdKind::Entity>();
    const std::vector<kernel::ContactStopTarget> controls{
        {box({6.,1.,-.20},{7.,9.,0.}),{}},
        {box({5.1,2.,0.},{5.8,4.,.10}),{}},
        {box({8.,1.,-.20},{9.,9.,.10}),0},
        {box({8.,0.,.20},{9.,.9,.40}),{}}};
    const geometry::GeometryTolerance tolerance;
    const gp_Vec travel(0,0,.50);
    Require(!kernel::detail::TrimOccupiedPlanarStart(stock,face,travel,controls,tolerance.modelLinearMm),
        "coincident caps, a selected individual face and a later contact do not remove starting columns");
    auto targets=controls;
    targets.push_back({box({1.,1.,-.20},{3.,7.,.10}),{},first});
    targets.push_back({box({4.,2.,-.10},{5.,6.,.20}),{},second});
    const auto result=kernel::detail::TrimOccupiedPlanarStart(stock,face,travel,targets,tolerance.modelLinearMm);
    Require(result && result->changed && result->contactOwners==std::vector{first,second},
        "only the parts already surrounding the start are recorded");
    const auto handle=kernel::StoreShape(result->shape);
    const auto quality=kernel::CheckSolidForExport(handle,tolerance.modelLinearMm);
    Require(quality.HasValue() && quality.Value().Ok(),"stock with the occupied columns removed is closed");
    RequireNear(quality.Value().volumeMm3,42.,1.e-7,"two bounded columns removed through the full nominal thickness");
    BRepClass3d_SolidClassifier classifier(result->shape);
    for (const auto& point : {gp_Pnt(2.,4.,.25),gp_Pnt(4.5,3.,.25)}) {
        classifier.Perform(point,tolerance.modelLinearMm);
        Require(classifier.State()==TopAbs_OUT,"no material behind an already occupied starting point");
    }
    for (const auto& point : {gp_Pnt(6.5,4.,.25),gp_Pnt(5.5,3.,.25),gp_Pnt(8.5,5.,.25),gp_Pnt(8.5,.5,.25)}) {
        classifier.Perform(point,tolerance.modelLinearMm);
        Require(classifier.State()==TopAbs_IN,"no published stop semantics change on the remaining stock");
    }
    kernel::ClearShapeCache();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, PlanarStartSeparationNeedsSurvivingMaterialOnBothSides)
{
    const auto face=TestFace(ShapeKind::Plane,0,10,0);
    const auto source=kernel::StoreShape(face);
    base::DeterministicIdGenerator ids;
    std::vector<kernel::ContactStopTarget> strips;
    for (int i=0; i<8; ++i) {
        const auto y=-.20+i*1.30;
        const auto section=BRepPrimAPI_MakeBox(gp_Pnt(4,y,-.2),2,1.6,.4).Solid();
        strips.push_back({kernel::StoreShape(section),{},ids.NextTyped<base::IdKind::Entity>()});
    }
    const auto disconnected=Run(Operation::Thickness,source,strips,.50);
    Require(!disconnected.HasValue() && disconnected.FirstDiagnostic().code == kernel::kContactStopSeparatedStart
            && FailureOf(disconnected).find("残る材料が離れる")!=std::string::npos,
        "the occupied strip separates two regions with retained material");

    // The lid starts at the plane, so it leaves that side in the planar partition
    // while stopping its actual material at distance zero.
    const auto lid=BRepPrimAPI_MakeBox(gp_Pnt(5.75,-1,0),5.25,12,.60).Solid();
    strips.push_back({kernel::StoreShape(lid),{},ids.NextTyped<base::IdKind::Entity>()});
    const auto single=Run(Operation::Thickness,source,strips,.50);
    Require(single.HasValue(),FailureOf(single));
    const auto checked=kernel::CheckSolidForExport(single.Value(),geometry::GeometryTolerance{}.modelLinearMm);
    Require(checked.HasValue() && checked.Value().Ok(),"the isolated region that survives is a valid solid");
    RequireNear(checked.Value().volumeMm3,20.,1.e-7,"the whole remaining region keeps its requested thickness");
    kernel::ClearShapeCache();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, PlanarStartBoundsRespectSeparationClearance)
{
    const auto face=TestFace(ShapeKind::Plane,0,10,0);
    const geometry::GeometryTolerance tolerance;
    using kernel::detail::kContactJunctionReliefMm;
    for (const double width : {kContactJunctionReliefMm,4*kContactJunctionReliefMm}) {
        base::DeterministicIdGenerator ids;
        std::vector<kernel::ContactStopTarget> strips;
        for (int i=0; i<8; ++i) {
            const auto y=-.20+i*1.30;
            const auto section=BRepPrimAPI_MakeBox(gp_Pnt(5,y,-.2),width,1.6,.4).Solid();
            strips.push_back({kernel::StoreShape(section),{},ids.NextTyped<base::IdKind::Entity>()});
        }
        // Both regions have room for probes. A narrow gap is still treated
        // as potentially connected until the regular contact calculation.
        const auto separated=kernel::detail::FindDisconnectedPlanarStart(
            face,strips,tolerance.modelLinearMm,[](const TopoDS_Face&) { return true; });
        Require(separated.has_value()==(width>2*kContactJunctionReliefMm),
            "the bounding boxes use the same clearance as the distance check");
        if (separated) Require(separated->size()==strips.size(),"all occupying targets are retained");
    }
    kernel::ClearShapeCache();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, StartingInsideOnePartKeepsItsNotchInBothThicknessDirections)
{
    const auto face = TestFace(ShapeKind::Plane,0,10,0);
    const auto source = kernel::StoreShape(face);
    const auto block = BRepPrimAPI_MakeBox(gp_Pnt(2,1,-.1),4,8,.2).Shape();
    const auto bore = BRepPrimAPI_MakeCylinder(gp_Ax2(gp_Pnt(2,5,-.2),gp_Dir(0,0,1)),.5,.4).Shape();
    BRepAlgoAPI_Cut cut(block,bore);
    Require(cut.IsDone() && !cut.HasErrors(), "whole target with an open notch across the starting plane");
    const auto target = kernel::StoreShape(cut.Shape());
    const geometry::GeometryTolerance tolerance;
    for (const auto placement : {fabrication::ThicknessPlacement::Outside, fabrication::ThicknessPlacement::Inside}) {
        const auto result = kernel::ThickenUntilContact(source,.5,placement,{{target,{}}},tolerance,false);
        Require(result.HasValue(),FailureOf(result));
        RequireNear(result.Value().volumeMm3,.5*(68+std::numbers::pi*.125),1e-7,
            "only occupied starting columns are removed");
        TopoDS_Shape shape;
        Require(kernel::LookupShape(result.Value().handle,shape),"retained native thickness exists");
        BRepAlgoAPI_Common overlap(shape,cut.Shape());
        Require(overlap.IsDone() && !overlap.HasErrors(),"overlap with input part can be checked");
        GProp_GProps volume;
        BRepGProp::VolumeProperties(overlap.Shape(),volume,true);
        RequireNear(volume.Mass(),0.,1e-10,"retained thickness does not penetrate its target");
        BRepClass3d_SolidClassifier material(shape);
        const double z = placement == fabrication::ThicknessPlacement::Outside ? .25 : -.25;
        for (const auto& point : {gp_Pnt(2.25,5,z),gp_Pnt(8,5,z)}) {
            material.Perform(point,tolerance.modelLinearMm);
            Require(material.State() == TopAbs_IN,"notch and uncovered ranges keep their thickness");
        }
        material.Perform(gp_Pnt(3,5,z),tolerance.modelLinearMm);
        Require(material.State() == TopAbs_OUT,"material behind an occupied entry is clipped");
        kernel::ReleaseShape(result.Value().handle);
    }
    const auto innerBore = BRepPrimAPI_MakeCylinder(gp_Ax2(gp_Pnt(4,5,-.2),gp_Dir(0,0,1)),.5,.4).Shape();
    BRepAlgoAPI_Cut surrounding(block,innerBore);
    Require(surrounding.IsDone() && !surrounding.HasErrors(), "whole target with an enclosed hole");
    const auto surroundingTarget = kernel::StoreShape(surrounding.Shape());
    const auto split = kernel::ThickenUntilContact(source,.5,fabrication::ThicknessPlacement::Outside,
        {{surroundingTarget,{}}},tolerance,false);
    Require(!split.HasValue(),"isolated material inside the hole cannot be accepted as one closed part");
    kernel::ReleaseShape(surroundingTarget);
    kernel::ReleaseShape(target);
    kernel::ReleaseShape(source);
}

KACHA_V2_TEST(kernel_contact_stop_matrix, WholeSolidVersusAFaceOfThatSolid)
{
    BRepPrimAPI_MakeBox seed(gp_Pnt(0,0,-.3),gp_Pnt(10,10,0));
    BRepPrimAPI_MakeBox barrier(gp_Pnt(-1,-1,.08),gp_Pnt(11,11,.18));
    const auto input=seed.TopFace();
    const auto whole=barrier.Solid();
    const auto upper=barrier.TopFace();
    TopTools_IndexedMapOfShape faces;
    TopExp::MapShapes(whole,TopAbs_FACE,faces);
    const auto index=faces.FindIndex(upper);
    Require(index>0,"the reference is an actual solid face index");
    const auto source=kernel::StoreShape(input);
    const auto stop=kernel::StoreShape(whole);
    for (const auto op : {Operation::Extrusion,Operation::Thickness}) {
        const auto part=Run(op,source,{{stop,{}}});
        Require(part.HasValue(),FailureOf(part));
        VerifyRays(input,{whole},part.Value(),op,false);
        const auto face=Run(op,source,{{stop,std::size_t(index-1)}});
        Require(face.HasValue(),FailureOf(face));
        VerifyRays(input,{upper},face.Value(),op,false);
    }
    kernel::ClearShapeCache();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, TwistedRationalSurfaceWithTwoTrimOpenings)
{
    NCollection_Array2<gp_Pnt> poles(1,4,1,4);
    NCollection_Array2<double> weights(1,4,1,4);
    const double relief[4][4]{{.05,.10,.04,.11},{.13,.08,.11,.12},
        {.04,.14,.07,.05},{.15,.03,.14,.07}};
    for (int u=0;u<4;++u) for(int v=0;v<4;++v) {
        poles.SetValue(u+1,v+1,gp_Pnt(10*u/3.,10*v/3.,.06+relief[u][v]));
        weights.SetValue(u+1,v+1,.9+.04*((3*u+v)%5));
    }
    const Handle(Geom_BezierSurface) support = new Geom_BezierSurface(poles,weights);
    BRepBuilderAPI_MakeFace full(support,.07,.94,.08,.96,1e-7);
    for (double left : {.2,.6}) {
        const gp_Pnt2d vertices[]{gp_Pnt2d(left,.25),gp_Pnt2d(left,.76),
            gp_Pnt2d(left+.16,.76),gp_Pnt2d(left+.16,.25)};
        BRepBuilderAPI_MakeWire hole;
        for (int i=0;i<4;++i) {
            const auto edge=BRepBuilderAPI_MakeEdge(
                GCE2d_MakeSegment(vertices[i], vertices[(i+1)%4]).Value(),support).Edge();
            hole.Add(edge);
        }
        Require(hole.IsDone(),"closed trim in surface coordinates");
        Require(BRepLib::BuildCurves3d(hole.Wire()),"matching 3D boundary curves");
        full.Add(hole.Wire());
    }
    const auto target=full.Face();
    Require(BRepCheck_Analyzer(target).IsValid(),"the two-hole target is a valid native face");
    const auto face=TestFace(ShapeKind::Plane,0,10,0);
    const auto input=kernel::StoreShape(face);
    const auto stop=kernel::StoreShape(target);
    for (const auto op : {Operation::Extrusion,Operation::Thickness}) {
        const auto result=Run(op,input,{{stop,{}}});
        if (result.HasValue()) {
            VerifyRays(face,{target},result.Value(),op,true);
        } else {
            const auto& diagnostics=result.Diagnostics();
            Require(!diagnostics.empty() && diagnostics.front().code=="KER-E006"
                && diagnostics.front().detailsJa.find("閉鎖性")!=std::string::npos,
                FailureOf(result));
            std::cout<<"  "<<(op==Operation::Extrusion?"extrusion":"normal thickness")
                <<" two openings refused: "<<FailureOf(result)<<'\n';
        }
    }
    kernel::ClearShapeCache();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, PlanarThicknessWithTwoEdgeOnlyJunctions)
{
    const auto face = TestFace(ShapeKind::Plane, 0, 10, 0);
    const auto source = kernel::StoreShape(face);
    std::vector<kernel::ContactStopTarget> stops;
    // Three diagonal openings touch at two corners. The remaining material
    // connects around the openings, but four walls meet along each corner.
    for (double low : {2.,4.,6.}) {
        const auto obstacle = BRepPrimAPI_MakeBox(gp_Pnt(low,low,-.1),gp_Pnt(low+2,low+2,.4)).Solid();
        stops.push_back({kernel::StoreShape(obstacle), {}});
    }
    for (int order = 0; order < 2; ++order) {
        const auto result = Run(Operation::Thickness, source, stops);
        Require(result.HasValue(), FailureOf(result));
        TopoDS_Shape shape;
        Require(kernel::LookupShape(result.Value(), shape), "closed result available for section check");
        const auto check = kernel::CheckSolidForExport(result.Value(), geometry::GeometryTolerance{}.modelLinearMm);
        Require(check.HasValue() && check.Value().Ok(), "both edge junctions must be closed and non-self-intersecting");
        IntCurvesFace_ShapeIntersector section;
        section.Load(shape, 1e-8);
        for (double corner : {4.,6.}) {
            for (double offset : {.0005,.002}) {
                const gp_Lin ray(gp_Pnt(corner-offset,corner+offset,0),gp_Dir(0,0,1));
                section.Perform(ray, -1e-5, .30001);
                Require(section.NbPnt() == (offset < .001 ? 0 : 2), "only the bounded relief removes the free column");
                if (offset > .001) {
                    RequireNear(section.WParameter(1),0,1e-8,"the untouched start lies on the original face");
                    RequireNear(section.WParameter(2),.3,1e-8,"the untouched end retains the requested thickness");
                }
            }
        }
        kernel::ReleaseShape(result.Value());
        std::reverse(stops.begin(),stops.end());
    }
    kernel::ClearShapeCache();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, CurvedThicknessAtJoinedSolidEntrances)
{
    const auto face = TestFace(ShapeKind::Curved, 0, 10, 0);
    const auto source = kernel::StoreShape(face);
    const auto thin = BRepPrimAPI_MakeBox(gp_Pnt(-1,-1,.32), gp_Pnt(11,11,.33)).Solid();
    const auto rear = BRepPrimAPI_MakeBox(gp_Pnt(-1,-1,.33), gp_Pnt(11,11,.50)).Solid();
    std::vector<kernel::ContactStopTarget> targets{{kernel::StoreShape(thin), {}}, {kernel::StoreShape(rear), {}}};
    for (int order = 0; order < 2; ++order) {
        const auto result = Run(Operation::Thickness, source, targets);
        Require(result.HasValue(), FailureOf(result));
        VerifyRays(face, {thin}, result.Value(), Operation::Thickness, true);
        kernel::ReleaseShape(result.Value());
        std::reverse(targets.begin(), targets.end());
    }

    TopTools_IndexedMapOfShape faces;
    TopExp::MapShapes(thin, TopAbs_FACE, faces);
    for (int i = 1; i <= faces.Extent(); ++i) {
        const BRepAdaptor_Surface surface(TopoDS::Face(faces(i)));
        if (surface.GetType() == GeomAbs_Plane && std::abs(surface.Plane().Location().Z() - .32) < 1e-9
            && std::abs(surface.Plane().Axis().Direction().Z()) > .999)
            targets.front().face = static_cast<std::size_t>(i - 1);
    }
    Require(targets.front().face.has_value(), "the thin obstacle's entering face is selectable");
    const auto mixed = Run(Operation::Thickness, source, targets);
    Require(mixed.HasValue(), FailureOf(mixed));
    VerifyRays(face, {thin}, mixed.Value(), Operation::Thickness, true);
    kernel::ReleaseShape(mixed.Value());
    targets.front().face.reset();

    // The first entrance of the boxes cannot replace a separate, nearer sheet.
    const auto nearerSheet = TestFace(ShapeKind::Plane, -1, 11, .18);
    auto withSheet = targets;
    withSheet.push_back({kernel::StoreShape(nearerSheet), {}});
    const auto againstSheet = Run(Operation::Thickness, source, withSheet);
    Require(againstSheet.HasValue(), FailureOf(againstSheet));
    VerifyRays(face, {nearerSheet}, againstSheet.Value(), Operation::Thickness, false);
    kernel::ReleaseShape(againstSheet.Value());

    // Removing the thin stock alone would leave a second interval on some
    // normals. A successful result must still end at the first entrance.
    const auto thinOnly = Run(Operation::Thickness, source, {targets.front()});
    if (thinOnly.HasValue()) {
        VerifyRays(face, {thin}, thinOnly.Value(), Operation::Thickness, true);
        kernel::ReleaseShape(thinOnly.Value());
    } else {
        Require(!thinOnly.Diagnostics().empty() && thinOnly.Diagnostics().front().code == "KER-E006",
            FailureOf(thinOnly));
    }
    kernel::ClearShapeCache();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, FittedThicknessRemovesTheFullOccupiedStart)
{
    const auto source = GeomConvert::SurfaceToBSplineSurface(BRep_Tool::Surface(TestFace(ShapeKind::Curved, 0, 10, 0)));
    const auto face = BRepBuilderAPI_MakeFace(source, 0, 1, 0, 1, 1e-7).Face();
    const auto obstacle = BRepPrimAPI_MakeBox(gp_Pnt(-1, -1, -.2), gp_Pnt(4, 11, .25)).Solid();
    for (const double direction : {-1., 1.}) {
        const auto opposite = occ::handle<Geom_BSplineSurface>::DownCast(source->Translated(gp_Vec(0, 0, direction)));
        const kernel::detail::CorrectedFitBoundary fit{face, opposite};
        const auto cropped = kernel::detail::TrimOccupiedFittedStart(fit, obstacle, 1e-6);
        Require(cropped.has_value(), "a closed wall remains beside the occupied part");
        GProp_GProps mass;
        BRepGProp::VolumeProperties(*cropped, mass);
        RequireNear(mass.Mass(), 60., 1e-5, "the untouched columns retain the entire wall thickness");

        BRepClass3d_SolidClassifier material(*cropped);
        for (const double depth : {.1, .8}) {
            const gp_Vec advance(0, 0, direction * depth);
            material.Perform(source->Value(.2, .5).Translated(advance), 1e-7);
            Require(material.State() == TopAbs_OUT, "the occupied column stops at its start");
            material.Perform(source->Value(.7, .5).Translated(advance), 1e-7);
            Require(material.State() == TopAbs_IN, "the neighboring column is intact");
        }
    }

    const auto opposite = occ::handle<Geom_BSplineSurface>::DownCast(source->Translated(gp_Vec(0, 0, 1)));
    const kernel::detail::CorrectedFitBoundary fit{face, opposite};
    const auto across = BRepPrimAPI_MakeBox(gp_Pnt(4, -1, -.2), gp_Pnt(6, 11, .25)).Solid();
    Require(!kernel::detail::TrimOccupiedFittedStart(fit, across, 1e-6),
        "the remaining disconnected columns cannot become one part");
    const auto extension = BRepPrimAPI_MakeBox(gp_Pnt(3, -1, .2), gp_Pnt(6, 11, .55)).Solid();
    BRepAlgoAPI_Fuse fuse(obstacle, extension);
    const auto overhang = fuse.IsDone() ? kernel::detail::OnlySolid(fuse.Shape()) : std::nullopt;
    Require(overhang.has_value(), "the obstacle has an overhang past the occupied start");
    Require(!kernel::detail::TrimOccupiedFittedStart(fit, *overhang, 1e-6),
        "an obstacle that still intersects the rest of the wall must use the regular stop path");
}

KACHA_V2_TEST(kernel_contact_stop_matrix, FittedThicknessKeepsFirstContactWithSeveralFiniteTargets)
{
    const auto source = GeomConvert::SurfaceToBSplineSurface(BRep_Tool::Surface(TestFace(ShapeKind::Curved, 0, 10, 0)));
    const auto face = BRepBuilderAPI_MakeFace(source,0,1,0,1,1e-7).Face();
    const auto opposite = occ::handle<Geom_BSplineSurface>::DownCast(source->Translated(gp_Vec(0,0,1)));
    const kernel::detail::CorrectedFitBoundary fit{face,opposite};
    const auto nominal = BRepPrimAPI_MakePrism(face,gp_Vec(0,0,1)).Shape();
    const auto occupied = BRepPrimAPI_MakeBox(gp_Pnt(-1,-1,-.2),gp_Pnt(4,11,.25)).Solid();
    const auto farSlab = BRepPrimAPI_MakeBox(gp_Pnt(-1,-1,.65),gp_Pnt(11,11,.75)).Solid();
    const auto nearPatch = TestFace(ShapeKind::Plane,5,7,.35);
    const auto middlePatch = TestFace(ShapeKind::Plane,6.5,7.75,.45);
    const auto missed = TestFace(ShapeKind::Plane,5,7,1.4);
    base::DeterministicIdGenerator ids;
    const base::EntityId occupiedId{ids.Next()}, farId{ids.Next()}, nearId{ids.Next()}, middleId{ids.Next()}, missedId{ids.Next()};
    const std::vector expectedContacts{occupiedId, nearId, middleId, farId};
    std::vector<kernel::ContactStopTarget> targets;
    for (const auto& [shape, owner] : std::array<std::pair<TopoDS_Shape, base::EntityId>, 5>{{
             {occupied, occupiedId}, {farSlab, farId}, {nearPatch, nearId}, {middlePatch, middleId}, {missed, missedId}}})
        targets.push_back({kernel::StoreShape(shape), {}, owner});

    std::string frozen;
    for (int order=0;order<2;++order) {
        std::string report;
        const auto stopped=kernel::detail::TryFittedThicknessContact(nominal,fit,targets,1e-6,report);
        Require(stopped.has_value() && stopped->changed,"the fitted wall is closed and both stops are applied");
        Require(stopped->contactOwners == expectedContacts, "the same contacts are applied in the same order");
        const auto components = kernel::detail::ContactPieces(stopped->shape,true);
        Require(components.size()==1,"the local cuts leave one connected part");
        const kernel::detail::ShapeGuard result{kernel::StoreShape(components.front())};
        const auto saved = kernel::CaptureOutputShape(result.handle);
        Require(saved.HasValue(), FailureOf(saved));
        if (order == 0) frozen = saved.Value();
        else Require(saved.Value() == frozen, "selecting the same stops in reverse gives the same native solid");
        Require(kernel::BuildStepForSelection({result.handle},1e-6).HasValue(),"the fitted result exports to STEP");
        Require(kernel::BuildBinaryStlForSelection({result.handle},.02).HasValue(),"the fitted result exports to closed STL");
        BRepClass3d_SolidClassifier piece(components.front());
        const auto verify = [&](double x, double y, double z, TopAbs_State wanted) {
            piece.Perform(gp_Pnt(x,y,z),1e-7);
            Require(piece.State()==wanted,"material ends at the first finite stop on the tested path");
        };
        verify(2,5,.1,TopAbs_OUT);
        verify(2,5,.9,TopAbs_OUT);
        verify(6,6,.2,TopAbs_IN);
        verify(6,6,.5,TopAbs_OUT);
        verify(7.5,7.2,.4,TopAbs_IN);
        verify(7.5,7.2,.5,TopAbs_OUT);
        verify(8,6,.5,TopAbs_IN);
        verify(8,6,.7,TopAbs_OUT);
        verify(8,6,.9,TopAbs_OUT);
        std::reverse(targets.begin(),targets.end());
    }
    kernel::ClearShapeCache();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, RefusedContactsIdentifyTheRelevantTarget)
{
    base::DeterministicIdGenerator ids;
    const auto owner = ids.NextTyped<base::IdKind::Entity>();
    const auto other = ids.NextTyped<base::IdKind::Entity>();
    const auto far = kernel::StoreShape(TestFace(ShapeKind::Plane, -1, 11, 2));
    const auto curved = kernel::StoreShape(TestFace(ShapeKind::Curved, 0, 10, 0));
    const auto patch = kernel::StoreShape(TestFace(ShapeKind::Curved, 2, 8, .16));
    const auto plane = kernel::StoreShape(TestFace(ShapeKind::Plane, 0, 10, 0));
    const auto occupied = kernel::StoreShape(BRepPrimAPI_MakeBox(gp_Pnt(-1,-1,0), gp_Pnt(11,11,.5)).Solid());

    const auto thickness = Run(Operation::Thickness, curved, {{far,{},other}, {patch,{},owner}});
    Require(!thickness.HasValue() && thickness.FirstDiagnostic().code == "KER-E006", FailureOf(thickness));
    Require(thickness.FirstDiagnostic().entityIds == std::vector{owner}, "only the intersecting partial face is named");
    const auto extrusion = Run(Operation::Extrusion, plane, {{occupied,{},owner}, {far,{},other}});
    Require(!extrusion.HasValue() && extrusion.FirstDiagnostic().code == "KER-E006", FailureOf(extrusion));
    Require(extrusion.FirstDiagnostic().entityIds == std::vector{owner}, "only the part occupying the start is named");
    kernel::ClearShapeCache();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, ExtrusionRetainsBothSeparatedContactPieces)
{
    const auto source = kernel::StoreShape(TestFace(ShapeKind::Plane, 0, 10, 0));
    const auto separator = kernel::StoreShape(
        BRepPrimAPI_MakeBox(gp_Pnt(4, -1, -.1), gp_Pnt(6, 11, .25)).Solid());
    const auto cap = kernel::StoreShape(
        BRepBuilderAPI_MakeFace(gp_Pln(gp_Pnt(0, 0, 2), gp_Dir(0, 0, 1)), -1, 4, -1, 11).Face());
    const auto nominal = kernel::BuildSurfaceExtrude(source, {0, 0, 1}, 0, 5, {});
    Require(nominal.HasValue() && nominal.Value().parts.size() == 1, FailureOf(nominal));
    const auto original = kernel::CaptureOutputShape(nominal.Value().parts.front().handle);
    Require(original.HasValue(), FailureOf(original));
    std::vector<kernel::ContactStopTarget> stops{{separator, {}}, {cap, {}}};
    for (int order = 0; order < 2; ++order) {
        const auto stopped = kernel::StopExtrusionAtContacts(nominal.Value(), {0, 0, 1}, 5, stops, {});
        Require(stopped.HasValue(), FailureOf(stopped));
        Require(stopped.Value().parts.size() == 2, "the occupied strip divides the extrusion into two parts");
        RequireNear(stopped.Value().totalVolumeMm3, 280., 1e-6, "the two surviving regions");
        std::vector<double> volumes;
        std::vector<KernelShapeHandle> handles;
        std::vector<TopoDS_Shape> shapes;
        for (const auto& part : stopped.Value().parts) {
            TopoDS_Shape native;
            Require(kernel::LookupShape(part.handle, native), "each result has its own native geometry");
            volumes.push_back(part.volumeMm3);
            handles.push_back(part.handle);
            shapes.push_back(native);
        }
        std::sort(volumes.begin(), volumes.end());
        RequireNear(volumes[0], 80., 1e-6, "left piece stops at the cap");
        RequireNear(volumes[1], 200., 1e-6, "right piece keeps the full extrusion");
        const auto mesh = kernel::BuildBinaryStlForSelection(handles, .02);
        Require(mesh.HasValue() && mesh.Value().componentCount == 2, FailureOf(mesh));

        for (const double x : {1., 3., 5., 7., 9.})
            for (const double y : {1., 9.})
                for (const double z : {.5, 2.5, 4.5}) {
                    std::size_t occupied = 0;
                    for (const auto& native : shapes) {
                        BRepClass3d_SolidClassifier sample(native, gp_Pnt(x, y, z), 1e-7);
                        if (sample.State() == TopAbs_IN) ++occupied;
                    }
                    const bool expected = (x < 4 && z < 2) || x > 6;
                    Require(occupied == (expected ? 1 : 0), "material follows the first contact on each side");
                }
        for (const auto handle : handles) kernel::ReleaseShape(handle);
        std::reverse(stops.begin(), stops.end());
    }
    const auto after = kernel::CaptureOutputShape(nominal.Value().parts.front().handle);
    Require(after.HasValue() && after.Value() == original.Value(), "the original extrusion is unchanged");
    kernel::ClearShapeCache();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, RetainedContactPreviewPreservesNativeGeometryDuringHandleRelease)
{
    const auto initialHandles = kernel::CachedShapeCount();
    const auto source = kernel::StoreShape(TestFace(ShapeKind::Plane, 0, 10, 0));
    const auto curved = kernel::StoreShape(TestFace(ShapeKind::Curved, -1, 11, .16));
    const auto preview = Run(Operation::Thickness, source, {{curved, {}}});
    Require(preview.HasValue(), FailureOf(preview));
    const auto before = kernel::CaptureOutputShape(preview.Value());
    Require(before.HasValue(), FailureOf(before));

    const auto retained = kernel::RetainShape(preview.Value());
    Require(retained.Valid() && retained.value != preview.Value().value, "independent retained handle");
    Require(kernel::ReleaseShape(preview.Value()), "discard first displayed preview");
    Require(!kernel::RetainShape(preview.Value()).Valid(), "released handles cannot be retained again");
    const auto restored = kernel::RetainShape(retained);
    Require(restored.Valid() && restored.value != retained.value, "independent replacement preview handle");
    Require(kernel::ReleaseShape(retained), "discard cached reference");

    const auto after = kernel::CaptureOutputShape(restored);
    Require(after.HasValue() && after.Value() == before.Value(), "the same native geometry survived both releases");
    Require(kernel::ReleaseShape(restored), "discard replacement preview");
    Require(kernel::ReleaseShape(curved) && kernel::ReleaseShape(source), "discard source and contact guides");
    Require(kernel::CachedShapeCount() == initialHandles, "preview references do not leak");
}

KACHA_V2_TEST(kernel_contact_stop_matrix, ThicknessCanReturnTwoSeparatedContactPieces)
{
    using fabrication::ThicknessPlacement;
    const auto source = kernel::StoreShape(TestFace(ShapeKind::Plane, 0, 10, 0));
    const auto stopper = kernel::StoreShape(
        BRepPrimAPI_MakeBox(gp_Pnt(4, -1, -.1), gp_Pnt(6, 11, .1)).Solid());
    const auto cap = kernel::StoreShape(
        BRepBuilderAPI_MakeFace(gp_Pln(gp_Pnt(0, 0, .20), gp_Dir(0, 0, 1)), -1, 4, -1, 11).Face());
    const auto original = kernel::CaptureOutputShape(source);
    Require(original.HasValue(), FailureOf(original));
    std::vector<kernel::ContactStopTarget> stops{{stopper, {}}, {cap, {}}};
    for (int order = 0; order < 2; ++order) {
        const auto result = kernel::ThickenPartsUntilContact(source, .50, ThicknessPlacement::Outside, stops, {}, false);
        Require(result.HasValue(), FailureOf(result));
        Require(result.Value().parts.size() == 2, "both sides of the occupied strip must remain");
        std::array<double, 2> volumes{};
        std::vector<KernelShapeHandle> handles;
        std::vector<TopoDS_Shape> solids;
        for (std::size_t index = 0; index < result.Value().parts.size(); ++index) {
            const auto& part = result.Value().parts[index];
            volumes[index] = part.volumeMm3;
            Require(!part.edges.empty(), "each side has its own boundaries");
            handles.push_back(part.handle);
            TopoDS_Shape shape;
            Require(kernel::LookupShape(part.handle, shape), "native thickness piece");
            solids.push_back(shape);
        }
        std::sort(volumes.begin(), volumes.end());
        RequireNear(volumes[0], 8., 1e-6, "left fits the finite cap");
        RequireNear(volumes[1], 20., 1e-6, "right retains the specified thickness");
        const auto stl = kernel::BuildBinaryStlForSelection(handles, .02);
        Require(stl.HasValue() && stl.Value().componentCount == 2, FailureOf(stl));
        for (const double x : {1., 3., 5., 7., 9.})
            for (const double y : {1., 9.})
                for (const double z : {.1, .3, .45}) {
                    std::size_t occupied = 0;
                    for (const auto& solid : solids)
                        occupied += BRepClass3d_SolidClassifier(solid, gp_Pnt(x, y, z), 1e-7).State() == TopAbs_IN;
                    Require(occupied == ((x < 4 && z < .20) || x > 6 ? 1 : 0), "each line stops at its first contact");
                }
        for (const auto handle : handles) kernel::ReleaseShape(handle);
        std::reverse(stops.begin(), stops.end());
    }
    const auto restored = kernel::CaptureOutputShape(source);
    Require(restored.HasValue() && restored.Value() == original.Value(), "the input face is unchanged");
    kernel::ClearShapeCache();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, CurvedThicknessRetainsCertifiedSeparatedPieces)
{
    using fabrication::ThicknessPlacement;
    const auto source = TestFace(ShapeKind::Curved, 0, 10, 0);
    const auto input = kernel::StoreShape(source);
    const auto wedge = [](double roof) {
        const auto loop = BRepBuilderAPI_MakePolygon(gp_Pnt(4.5, -1, -1), gp_Pnt(5.5, -1, -1),
            gp_Pnt(6 + roof * .5, -1, roof), gp_Pnt(4 - roof * .5, -1, roof), true).Wire();
        return BRepPrimAPI_MakePrism(BRepBuilderAPI_MakeFace(loop).Face(), gp_Vec(0, 12, 0), true).Shape();
    };
    const auto obstacle = wedge(1.);
    const auto target = kernel::StoreShape(obstacle);
    const auto result = kernel::ThickenPartsUntilContact(input, .50, ThicknessPlacement::Outside,
        {{target, {}}}, {}, false);
    Require(result.HasValue(), FailureOf(result));
    Require(result.Value().parts.size() == 2, "the wedge separates a doubly curved material layer");
    std::vector<KernelShapeHandle> handles;
    std::vector<std::unique_ptr<IntCurvesFace_ShapeIntersector>> produced;
    for (const auto& part : result.Value().parts) {
        TopoDS_Shape solid;
        Require(kernel::LookupShape(part.handle, solid) && !part.edges.empty(), "separate native part and boundaries");
        auto hit = std::make_unique<IntCurvesFace_ShapeIntersector>();
        hit->Load(solid, 1e-8);
        produced.push_back(std::move(hit));
        handles.push_back(part.handle);
    }
    const auto stl = kernel::BuildBinaryStlForSelection(handles, .02);
    Require(stl.HasValue() && stl.Value().componentCount == 2, FailureOf(stl));
    const BRepAdaptor_Surface face(source);
    IntCurvesFace_ShapeIntersector stops;
    stops.Load(obstacle, 1e-8);
    std::size_t zero = 0, partial = 0, full = 0;
    for (int u = 0; u < 81; ++u) for (int v = 0; v < 9; ++v) {
        gp_Pnt point;
        gp_Vec du, dv;
        face.D1((u + .43) / 81, (v + .57) / 9, point, du, dv);
        const gp_Lin ray(point, gp_Dir(du.Crossed(dv)));
        BRepClass3d_SolidClassifier entrance(obstacle, point, 1e-8);
        stops.Perform(ray, 1e-7, .50);
        const bool occupied = entrance.State() == TopAbs_IN;
        const double expected = stops.NbPnt() ? stops.WParameter(1) : .50;
        if (occupied) ++zero;
        else if (expected < .50) ++partial;
        else ++full;
        int intersections = 0;
        for (const auto& part : produced) {
            part->Perform(ray, -1e-5, .50 + 1e-5);
            if (!part->NbPnt()) continue;
            intersections += part->NbPnt();
            Require(part->NbPnt() == 2, "closed start and end on the same piece");
            RequireNear(part->WParameter(1), 0., 1e-6, "start stays on the original curved face");
            RequireNear(part->WParameter(2), expected, 1e-6, "normal thickness reaches first contact");
        }
        Require(intersections == (occupied ? 0 : 2), "no material beyond a first hit or an occupied start");
    }
    Require(zero > 0 && partial > 0 && full > 0, "occupied, shortened and full-thickness lines all tested");
    for (const auto handle : handles) kernel::ReleaseShape(handle);
    const auto shallow = kernel::StoreShape(wedge(.15));
    const auto unsafe = kernel::ThickenPartsUntilContact(input, .50, ThicknessPlacement::Outside,
        {{shallow, {}}}, {}, false);
    Require(!unsafe.HasValue(), "a short wedge could leave material behind the obstacle and must fail certification");
    kernel::ClearShapeCache();
}
#endif

KACHA_V2_TEST_MAIN("kernel_contact_stop_matrix_tests")
