#include "kachakacha/app/ProfileRegion.h"
#include "kachakacha/app/ExtrudeHoleBoundaries.h"
#include "kachakacha/app/SceneBuilder.h"
#include "kachakacha/base/TestHarness.h"
#include "kachakacha/io/DocumentFile.h"
#include "kachakacha/kernel/OcctExtrude.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctSolidExport.h"
#include "kachakacha/kernel/OcctShapeTransfer.h"
#include "kachakacha/modeling/ExtrudeInput.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/geometry/Units.h"
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctSurfaceExtrude.h"
#include <BRepBuilderAPI_MakeFace.hxx>
#include <IntCurvesFace_ShapeIntersector.hxx>
#include <TopoDS_Shape.hxx>
#include <gp_Lin.hxx>
#include <gp_Pln.hxx>
#endif

#include <algorithm>
#include <cmath>
#include <string>
#include <cstdlib>
#include <fstream>
#include <iterator>

using namespace kachakacha::v2;
using test::Require;

void OwnerProjectedRegion()
{
    const auto* path = std::getenv("KACHACAD_EXTRUDE_OWNER_JSON");
    const auto* group = std::getenv("KACHACAD_EXTRUDE_OWNER_GROUP");
    if (!path || !group) return;
    std::ifstream file(path, std::ios::binary);
    const std::string data{std::istreambuf_iterator<char>(file), {}};
    const auto loaded = io::ReadDocumentJson(data);
    Require(loaded.HasValue(), "Read owner document copy");
    const auto& snapshot = loaded.Value().snapshot;
    base::DeterministicIdGenerator ids{1000000};
    auto scene = app::BuildSceneFromDocument(snapshot, ids);
    std::vector<base::EntityId> selected;
    for (const auto& entity : snapshot.entities)
        if (entity.kind == domain::EntityKind::Wire && entity.groupId
            && entity.groupId->ToString() == group) selected.push_back(entity.id);
    auto regions = app::DetectProfileRegions(scene, selected, snapshot.settings.tolerance);
    Require(!regions.empty(), "Detect projected planar regions");
    selected = app::ProfileRegionEntityIds(*std::max_element(regions.begin(), regions.end(),
        [](const auto& a, const auto& b) { return a.areaMm2 < b.areaMm2; }));
    modeling::SnapScene reordered;
    for (const auto id : selected) for (const auto& curve : scene.curves)
        if (curve.entityId == id) reordered.curves.push_back(curve);
    scene = std::move(reordered);
    regions = app::DetectProfileRegions(scene, selected, snapshot.settings.tolerance);
    const auto& region = *std::max_element(regions.begin(), regions.end(),
        [](const auto& a, const auto& b) { return a.areaMm2 < b.areaMm2; });
    modeling::ExtrudeRequest request;
    request.distanceMm = .3;
    request.outputs = {true, true, true};
    const auto append = [&](const app::ProfileBoundary& boundary) {
        modeling::ExtrudeProfile profile;
        profile.closed = true;
        profile.segments = boundary.segments;
        profile.segmentIds = boundary.segmentIds;
        request.profiles.push_back(std::move(profile));

    };
    append(region.outer);
    const auto holes=app::detail::ExtrudeHoleBoundaries(region,snapshot.settings.tolerance);
    std::cout<<"merged holes="<<holes.size()<<std::endl;
    for (const auto& hole : holes) append(hole);
    for (const auto& other : regions) if (&other != &region) {
        append(other.outer);
        for (const auto& hole : app::detail::ExtrudeHoleBoundaries(other,snapshot.settings.tolerance)) append(hole);
    }
    const auto analysis = modeling::AnalyzeExtrudeRequest(request, snapshot.settings.tolerance);
    Require(analysis.HasValue(), "Analyze projected region");
    std::cout << "regions=" << regions.size() << " selected=" << app::ProfileRegionEntityIds(region).size()
        << " holes=" << region.holes.size() << " predictedFaces=" << analysis.Value().predictedFaceCount << std::endl;
    std::cout << "expectedParts=" << analysis.Value().expectedPartCount << std::endl;
    const auto built = kernel::BuildExtrude(request, analysis.Value(), snapshot.settings.tolerance);
    for (const auto& diagnostic : built.Diagnostics()) std::cout << diagnostic.summaryJa << ' ' << diagnostic.detailsJa << std::endl;
    Require(built.HasValue(), "Projected region must produce the promised solid");
    for(const auto& part:built.Value().parts) {
        const auto checked=kernel::CheckSolidForExport(part.handle,snapshot.settings.tolerance.modelLinearMm);
        for(const auto& diagnostic:checked.Diagnostics())std::cout<<diagnostic.summaryJa<<' '<<diagnostic.detailsJa<<std::endl;
        Require(checked.HasValue()&&checked.Value().Ok(),"Owner part is closed, positive and self-intersection free");
        const auto stl=kernel::BuildBinaryStl(part.handle,.02);
        for(const auto& diagnostic:stl.Diagnostics())std::cout<<diagnostic.summaryJa<<' '<<diagnostic.detailsJa<<std::endl;
        Require(stl.HasValue(),"Owner part exports closed STL");
    }
}


namespace {
app::ProfileBoundary Rectangle(double x0,double y0,double x1,double y1) {
    app::ProfileBoundary b;
    const std::vector<geometry::Vector3> points{{x0,y0,0},{x1,y0,0},{x1,y1,0},{x0,y1,0}};
    for(std::size_t i=0;i<points.size();++i)
        b.segments.push_back(geometry::CurveSegment::MakeLine(points[i],points[(i+1)%points.size()]).Value());
    return b;
}
void Append(modeling::ExtrudeRequest& request,const app::ProfileBoundary& boundary) {
    modeling::ExtrudeProfile p;p.closed=true;p.segments=boundary.segments;p.segmentIds=boundary.segmentIds;
    request.profiles.push_back(std::move(p));
}
void ClosedOutput(const modeling::ExtrudeRequest& request) {
    const auto tolerance=geometry::GeometryTolerance::Default();
    const auto analysis=modeling::AnalyzeExtrudeRequest(request,tolerance);
    Require(analysis.HasValue(),"Input analysis succeeds");
    Require(analysis.Value().expectedPartCount==1,"One connected material region");
    std::size_t holes=0,assigned=0;
    for(const auto& loop:analysis.Value().loops){holes+=loop.isHole;assigned+=loop.holes.size();}
    Require(holes==assigned,"Every hole has exactly one material parent");
    const auto built=kernel::BuildExtrude(request,analysis.Value(),tolerance);
    Require(built.HasValue(),built.FirstSummaryJa());
    for(const auto& part:built.Value().parts) {
        const auto check=kernel::CheckSolidForExport(part.handle,tolerance.modelLinearMm);
        Require(check.HasValue()&&check.Value().Ok(),"Closed positive self-intersection-free solid");
        const auto captured=kernel::CaptureTransferShape(part.handle);
        Require(captured.HasValue(),"Every successful extrusion passes document worker capture");
        const auto restored=kernel::RestoreTransferShape(captured.Value());
        Require(restored.HasValue(),"Captured solid restores for document opening");
        kernel::ReleaseShape(restored.Value());
        const auto stl=kernel::BuildBinaryStl(part.handle,.02);
        Require(stl.HasValue(),stl.FirstSummaryJa());
    }
}
const bool ownerRegistered=[] {
    if(std::getenv("KACHACAD_EXTRUDE_OWNER_JSON")&&std::getenv("KACHACAD_EXTRUDE_OWNER_GROUP"))
        test::Registry::Instance().Add("extrude_topology","private owner projected region",OwnerProjectedRegion);
    return true;
}();
}
KACHA_V2_TEST(extrude_topology, shared_first_vertex_is_not_containment) {
    modeling::ExtrudeRequest request;request.distanceMm=.3;request.outputs.part=true;
    auto a=Rectangle(2,2,8,8),b=Rectangle(8,8,10,10);
    std::rotate(a.segments.begin(),a.segments.begin()+2,a.segments.end());
    Append(request,Rectangle(0,0,20,20));Append(request,a);Append(request,b);
    const auto result=modeling::AnalyzeExtrudeRequest(request,geometry::GeometryTolerance::Default());
    Require(result.HasValue(),"Classify touching boundaries before native validation");
    Require(result.Value().expectedPartCount==1,"A neighboring smaller loop cannot contain the larger hole");
    Require(result.Value().loops.front().holes.size()==2,"Neither hole becomes orphaned");
}
KACHA_V2_TEST(extrude_topology, duplicate_and_adjacent_opening_cells_form_one_hole) {
    app::ProfileRegion region;region.outer=Rectangle(0,0,20,16);
    region.holes={Rectangle(2,2,10,10),Rectangle(10,4,14,8),Rectangle(2,2,10,10)};
    const auto tolerance=geometry::GeometryTolerance::Default();
    const auto holes=app::detail::ExtrudeHoleBoundaries(region,tolerance);
    Require(holes.size()==1,"Duplicate cell is counted once and partial shared edges cancel");
    modeling::ExtrudeRequest request;request.distanceMm=.3;request.outputs.part=true;
    Append(request,region.outer);for(const auto& hole:holes)Append(request,hole);
    const auto analysis=modeling::AnalyzeExtrudeRequest(request,tolerance);
    Require(analysis.HasValue(),"Analyze normalized opening");
    test::RequireNear(analysis.Value().predictedVolumeMm3,72,1e-8,"Opening union preserves material area");
    ClosedOutput(request);
}
KACHA_V2_TEST(extrude_topology, separated_holes_keep_their_original_curves) {
    app::ProfileRegion region;region.outer=Rectangle(0,0,20,16);
    region.holes={Rectangle(2,2,6,6),Rectangle(8,2,12,6)};
    const auto tolerance=geometry::GeometryTolerance::Default();
    const auto holes=app::detail::ExtrudeHoleBoundaries(region,tolerance);
    Require(holes.size()==2&&holes.front().segments.size()==4,"Separate openings stay separate");
    modeling::ExtrudeRequest request;request.distanceMm=.3;request.outputs.part=true;
    Append(request,region.outer);for(const auto& hole:holes)Append(request,hole);
    ClosedOutput(request);
}
KACHA_V2_TEST(extrude_topology, near_endpoint_junction_does_not_restore_duplicate_holes) {
    // A projected side window is partitioned into a thin cell and its neighbor.
    // The sloping top ends 0.000022 mm from the adjacent vertex, within the
    // existing 0.0001 mm join allowance; the source curves must not be moved.
    app::ProfileRegion region;region.outer=Rectangle(0,0,20,12);
    auto left=Rectangle(2,2,2.023,7.438506),right=Rectangle(2.023,2,13.9,7.45);
    left.segments[3]=geometry::CurveSegment::MakeLine({2,7.438484,0},{2,2,0}).Value();
    left.segments[2]=geometry::CurveSegment::MakeLine({2.023,7.438506,0},{2,7.438484,0}).Value();
    right.segments[2]=geometry::CurveSegment::MakeLine(
        {13.9000000215,7.4499777826,0},{2.023,7.438484,0}).Value();
    right.segments[3]=geometry::CurveSegment::MakeLine({2.023,7.438506,0},{2.023,2,0}).Value();
    region.holes={left,right,left};
    const auto tolerance=geometry::GeometryTolerance::Default();
    const auto holes=app::detail::ExtrudeHoleBoundaries(region,tolerance);
    Require(holes.size()==1,"Adjacent cells become one opening without duplicate boundaries");
    test::RequireNear(geometry::Distance(region.holes[1].segments[2].StartPoint(),
        right.segments[2].StartPoint()),0,0,"Source projected line is unchanged");
    modeling::ExtrudeRequest request;request.distanceMm=.3;request.outputs.part=true;
    Append(request,region.outer);for(const auto& hole:holes)Append(request,hole);
    ClosedOutput(request);
}
KACHA_V2_TEST(extrude_topology, intersecting_cap_wires_are_rejected_before_registration) {
    modeling::ExtrudeRequest request;request.distanceMm=.3;request.outputs.part=true;
    Append(request,Rectangle(0,0,20,16));Append(request,Rectangle(2,2,10,10));
    Append(request,Rectangle(10,4,14,8));
    const auto tolerance=geometry::GeometryTolerance::Default();
    const auto plan=modeling::AnalyzeExtrudeRequest(request,tolerance);
    Require(plan.HasValue(),"Area/count analysis alone cannot detect native cap wire intersection");
    const auto built=kernel::BuildExtrude(request,plan.Value(),tolerance);
    Require(!built.HasValue()&&built.FirstDiagnostic().code=="EXT-008",
        "Invalid native cap cannot become a part that later prevents document opening");
}
KACHA_V2_TEST(extrude_topology, coincident_samples_do_not_delete_a_distinct_spline_opening) {
    app::ProfileRegion region;region.outer=Rectangle(-2,-2,33,12);
    auto a=Rectangle(1,0,30,10),b=a;
    std::vector<geometry::Vector3> points;
    for(int i=0;i<32;++i)points.push_back({double(i),0,0});
    a.segments.front()=geometry::CurveSegment::MakeCubicBSpline(points).Value();
    points[3].y=1;
    b.segments.front()=geometry::CurveSegment::MakeCubicBSpline(points).Value();
    for(double t:{0.,.25,.5,.75,1.})test::RequireNear(geometry::Distance(
        a.segments.front().Evaluate(t),b.segments.front().Evaluate(t)),0,1e-12,
        "Five samples coincide despite the intervening spline bulge");
    region.holes={a,b};
    const auto holes=app::detail::ExtrudeHoleBoundaries(region,geometry::GeometryTolerance::Default());
    Require(holes.size()==2,"Distinct curved boundaries must not be deduplicated from samples");
    Require(geometry::Distance(holes[0].segments.front().Evaluate(.05),
        holes[1].segments.front().Evaluate(.05))>.01,"Actual curved boundary remains intact");
}

KACHA_V2_TEST(extrude_topology, separate_vertices_of_short_profile_edges_survive_extrusion)
{
    const std::vector<geometry::Vector3> points{
        {0,0,0}, {10,0,0}, {10,4,0}, {10-4.5e-5,4,0},
        {10-4.5e-5,6,0}, {10-4.5e-5-1.2e-6,6,0}, {10-4.5e-5-1.2e-6,7,0}, {0,7,0}};
    modeling::ExtrudeProfile profile;
    profile.closed = true;
    for (std::size_t i = 0; i < points.size(); ++i) {
        const auto edge = geometry::CurveSegment::MakeLine(points[i], points[(i+1) % points.size()]);
        Require(edge.HasValue(), "Each short line is longer than the model tolerance");
        profile.segments.push_back(edge.Value());
    }
    const auto tolerance = geometry::GeometryTolerance::Default();
    modeling::ExtrudeRequest request;
    request.profiles = {profile};
    request.directionMode = modeling::ExtrudeDirectionMode::WorldZ;
    request.outputs.part = true;
    for (const double distance : {1., .3}) {
        request.distanceMm = distance;
        const auto analysis = modeling::AnalyzeExtrudeRequest(request, tolerance);
        Require(analysis.HasValue(), "The stepped profile has a closed planar outline");
        const auto result = kernel::BuildExtrude(request, analysis.Value(), tolerance);
        Require(result.HasValue() && result.Value().parts.size() == 1, "Both distances produce a closed solid");
        const auto& part = result.Value().parts.front();
        Require(part.faceCount == points.size()+2, "Each original segment generates its own side face");
        test::RequireNear(part.volumeMm3, (70. - 3.*4.5e-5 - 1.2e-6)*distance, 1e-8,
            "The short steps retain their original dimensions");
        kernel::ReleaseShape(part.handle);
    }
}

#ifdef KACHACAD_V2_WITH_OCCT
KACHA_V2_TEST(extrude_topology, finite_face_preserves_both_holes_for_all_loop_windings)
{
    using namespace kernel;
    const auto tolerance = geometry::GeometryTolerance::Default();
    // Two independently drawn openings. The plane inferred for the outer loop
    // can flip even when neither circle has been edited.
    for (int winding = 0; winding < 8; ++winding) {
        for (const double height : {0.10, -0.60, 3.60}) {
            ClearShapeCache();
            modeling::ExtrudeRequest request;
            request.outputs.part = true;
            Append(request, (winding & 1) ? Rectangle(6, -3, -6, 3) : Rectangle(-6, -3, 6, 3));
            const auto addHole = [&](int bit, double x, double radius) {
                app::ProfileBoundary opening;
                const double normal = (winding & bit) ? -1. : 1.;
                opening.segments = {geometry::CurveSegment::MakeCircle({x, 0, 0},
                    {0, 0, normal}, {1, 0, 0}, radius).Value()};
                Append(request, opening);
            };
            addHole(2, -2, 1.32);
            addHole(4, 2, 1.48);
            request.directionMode = modeling::ExtrudeDirectionMode::CustomXYZ;
            request.customDirection = {height == 3.60 ? .25 : 0., 0., 1.};
            request.reversed = height < 0;
            request.extent = modeling::ExtrudeExtentMode::ToTarget;
            const auto stop = StoreShape(BRepBuilderAPI_MakeFace(
                gp_Pln(gp_Pnt(0, 0, height), gp_Dir(0, 0, 1)), -9, 9, -4, 4).Face());
            const auto made = BuildExtrudeToFace(request, {}, stop, tolerance);
            Require(made.HasValue(), "winding " + std::to_string(winding) + ", height "
                + std::to_string(height) + ": " + made.FirstSummaryJa());
            Require(made.Value().parts.size() == 1, "Only one body, both holes open");
            const double area = 72.0 - geometry::kPi * (1.32 * 1.32 + 1.48 * 1.48);
            test::RequireNear(made.Value().totalVolumeMm3, area * std::abs(height), 1e-5,
                "Volume must exclude both holes even for oblique travel");
            const auto handle = made.Value().parts.front().handle;
            const auto valid = CheckSolidForExport(handle, tolerance.modelLinearMm);
            Require(valid.HasValue() && valid.Value().Ok(), "Closed solid for export");
            TopoDS_Shape shape;
            Require(LookupShape(handle, shape), "Output handle retained");
            IntCurvesFace_ShapeIntersector hits;
            hits.Load(shape, 1e-7);
            for (double x : {-2., 0., 2.}) {
                hits.Perform(gp_Lin(gp_Pnt(x, 0, 0), gp_Dir(height == 3.60 ? .25 : 0., 0., 1.)), -8, 8);
                Require(hits.IsDone() && hits.NbPnt() == (x == 0 ? 2 : 0),
                    "The web remains between two clear bores");
            }
        }
    }
    ClearShapeCache();
}
#endif

KACHA_V2_TEST_MAIN("kernel_extrude_topology_tests")

