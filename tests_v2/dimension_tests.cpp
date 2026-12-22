#include "kachakacha/base/TestHarness.h"
#include "kachakacha/app/SelectionEdit.h"
#include "kachakacha/document/Dimension.h"
#include "kachakacha/document/Commands.h"
#include "kachakacha/io/DocumentFile.h"
#include <cmath>
using namespace kachakacha::v2;
using test::Require;
using test::RequireNear;
namespace {
struct Fixture {
    base::DeterministicIdGenerator ids{976};
    document::Document doc{ids.NextTyped<base::IdKind::Document>()};
    domain::SegmentRef Add(geometry::CurveSegment curve) {
        domain::Feature feature;feature.id=ids.NextTyped<base::IdKind::Feature>();feature.type=domain::FeatureType::CreateWire;
        domain::Entity entity;entity.id=ids.NextTyped<base::IdKind::Entity>();entity.createdBy=feature.id;entity.kind=domain::EntityKind::Wire;
        const auto segment=ids.NextTyped<base::IdKind::Segment>();
        domain::CreateWireDefinition wire;wire.segments={curve};wire.segmentIds={segment};feature.definition=wire;
        feature.outputs.push_back({"wire",entity.id,domain::EntityKind::Wire});
        Require(doc.Run(document::AddFeatureCommand(feature,{entity},"wire")).committed,"wire added");
        return {entity.id,segment};
    }
    domain::SegmentRef Line(geometry::Vector3 a,geometry::Vector3 b){return Add(geometry::CurveSegment::MakeLine(a,b).Value());}
    document::ReferenceDimension Dim(std::string kind,std::vector<domain::SegmentRef> refs,double value,bool driving=true) {
        document::ReferenceDimension d;d.id=ids.NextTyped<base::IdKind::Dimension>();d.kind=kind;d.label="寸法";d.segments=refs;
        for(const auto& ref:refs)d.targets.push_back(ref.entityId);
        d.recordedValue=value;d.driving=driving;d.unit=kind=="dim_angle" ? "rad" : "mm";d.labelPosition=geometry::Vector3{2,3,4};return d;
    }
    void Set(const document::ReferenceDimension& d) {
        const auto result=doc.Run(document::SetDimensionCommand(d));
        std::string error;for(const auto& problem:result.diagnostics)error+=problem.summaryJa;
        Require(result.committed,"dimension committed: "+error);
    }
    double Value(const document::ReferenceDimension& d){const auto value=document::EvaluateDimension(doc.Snapshot(),d);Require(value.HasValue(),"evaluated");return value.Value().value;}
};
}
KACHA_V2_TEST(dimension, drives_length_and_preserves_undo)
{
    Fixture f;const auto line=f.Line({0,0,0},{10,0,0});const auto dim=f.Dim("dim_length",{line},20);
    f.Set(dim);RequireNear(f.Value(dim),20,1e-5,"driven length");
    Require(f.doc.Undo(),"undo");RequireNear(f.Value(dim),10,1e-8,"undo geometry and constraint");
    Require(f.doc.Redo(),"redo");RequireNear(f.Value(dim),20,1e-5,"redo");
}
KACHA_V2_TEST(dimension, rectangle_connections_and_existing_height_survive_width_edit)
{
    Fixture f;const auto a=f.Line({0,0,0},{10,0,0});const auto b=f.Line({10,0,0},{10,5,0});
    const auto c=f.Line({10,5,0},{0,5,0});const auto d=f.Line({0,5,0},{0,0,0});
    auto height=f.Dim("dim_length",{b},5);f.Set(height);
    auto width=f.Dim("dim_length",{a},20);f.Set(width);
    RequireNear(f.Value(height),5,1e-5,"existing height preserved");
    RequireNear(f.Value(f.Dim("dim_length",{c},0,false)),20,1e-5,"opposite side follows");
    RequireNear(f.Value(f.Dim("dim_length",{d},0,false)),5,1e-5,"connected side follows");
    width.recordedValue=25;f.Set(width);RequireNear(f.Value(width),25,1e-5,"edit existing");
}
KACHA_V2_TEST(dimension, contradictory_constraints_do_not_partially_change_document)
{
    Fixture f;const auto line=f.Line({0,0,0},{10,0,0});const auto first=f.Dim("dim_length",{line},20);f.Set(first);
    const auto revision=f.doc.Revision();const auto conflict=f.Dim("dim_length",{line},30);
    Require(!f.doc.Run(document::SetDimensionCommand(conflict)).committed,"conflicting value rejected");
    Require(f.doc.Revision()==revision,"no partial edit");RequireNear(f.Value(first),20,1e-5,"old value intact");
    auto reference=conflict;reference.driving=false;f.Set(reference);
    RequireNear(f.Value(reference),20,1e-5,"reference does not drive");
}
KACHA_V2_TEST(dimension, radius_diameter_angle_and_projected_lengths)
{
    Fixture f;const auto circle=f.Add(geometry::CurveSegment::MakeCircle({0,0,0},{0,0,1},{1,0,0},4).Value());
    auto diameter=f.Dim("dim_diameter",{circle},12);f.Set(diameter);RequireNear(f.Value(diameter),12,1e-5,"diameter");
    auto radius=f.Dim("dim_radius",{circle},6,false);f.Set(radius);RequireNear(f.Value(radius),6,1e-5,"radius");
    Fixture a;const auto first=a.Line({0,0,0},{10,0,0});const auto second=a.Line({0,0,0},{0,10,0});
    auto angle=a.Dim("dim_angle",{first,second},3.141592653589793/3);a.Set(angle);RequireNear(a.Value(angle),angle.recordedValue,1e-6,"angle");
    Fixture b;const auto diagonal=b.Line({0,0,0},{3,4,5});auto horizontal=b.Dim("dim_horizontal",{diagonal},6);b.Set(horizontal);
    RequireNear(b.Value(horizontal),6,1e-5,"horizontal dimension");
}
KACHA_V2_TEST(dimension, save_reload_retains_constraints_and_placement)
{
    Fixture f;auto dim=f.Dim("dim_length",{f.Line({0,0,0},{10,0,0})},15);f.Set(dim);
    io::DocumentFile file;file.snapshot=f.doc.Snapshot();const auto saved=io::SaveDocument(file);Require(saved.HasValue(),"save");
    const auto loaded=io::LoadDocument(saved.Value());Require(loaded.HasValue(),"load: "+loaded.FirstSummaryJa());
    const auto& restored=loaded.Value().snapshot.referenceDimensions.front();
    Require(restored.driving && restored.segments.size()==1 && restored.labelPosition==dim.labelPosition,"roundtrip fields");
    RequireNear(document::EvaluateDimension(loaded.Value().snapshot,restored).Value().value,15,1e-5,"restored value");
}
KACHA_V2_TEST(dimension, spatial_length_and_arc_connections)
{
    Fixture f;auto line=f.Line({1,2,3},{4,6,15});auto length=f.Dim("dim_length",{line},26);f.Set(length);
    RequireNear(f.Value(length),26,1e-5,"3D length");
    const auto anchors=document::EvaluateDimension(f.doc.Snapshot(),length).Value().anchors;
    RequireNear(geometry::Distance(anchors[0],{1,2,3}),0,1e-5,"first point fixed");
    Fixture a;const auto arc=a.Add(geometry::CurveSegment::MakeCircularArc({0,0,0},{0,0,1},{1,0,0},5,0,1.5707963267948966).Value());
    const auto attached=a.Line({5,0,0},{10,0,0});auto radius=a.Dim("dim_radius",{arc},7);a.Set(radius);
    const auto lineEnds=document::EvaluateDimension(a.doc.Snapshot(),a.Dim("dim_length",{attached},0,false)).Value().anchors;
    RequireNear(geometry::Distance(lineEnds[0],{7,0,0}),0,1e-5,"arc endpoint stays connected");
}
KACHA_V2_TEST(dimension, independent_edit_cannot_break_constraint)
{
    Fixture f;const auto ref=f.Line({0,0,0},{10,0,0});const auto d=f.Dim("dim_length",{ref},10);f.Set(d);
    const auto feature=f.doc.Snapshot().features.front();auto wire=std::get<domain::CreateWireDefinition>(feature.definition);
    wire.segments[0]=geometry::CurveSegment::MakeLine({0,0,0},{20,0,0}).Value();
    Require(!f.doc.Run(document::UpdateFeatureDefinitionCommand(feature.id,wire,{},"edit")).committed,"other edits respect constraint");
    auto reference=d;reference.driving=false;f.Set(reference);
    Require(f.doc.Run(document::UpdateFeatureDefinitionCommand(feature.id,wire,{},"edit")).committed,"reference releases constraint");
    RequireNear(f.Value(reference),20,1e-5,"reference follows geometry");
}
namespace {
app::SelectionRef Edge(domain::SegmentRef edge,int end=-1)
{
    app::SelectionRef r;r.entityId=edge.entityId;r.segmentId=edge.segmentId;
    r.kind=end<0?app::SelectionElementKind::Edge:app::SelectionElementKind::Vertex;
    if(end>=0)r.curveParameter=end;
    return r;
}
app::SelectionRef Point(Fixture& f,geometry::Vector3 p)
{
    domain::Feature feature;feature.id=f.ids.NextTyped<base::IdKind::Feature>();feature.type=domain::FeatureType::CreatePoint;
    domain::Entity entity;entity.id=f.ids.NextTyped<base::IdKind::Entity>();entity.createdBy=feature.id;entity.kind=domain::EntityKind::Point;
    domain::CreatePointDefinition point;point.positionMm=p;
    point.xExpression={"",p.x,geometry::QuantityKind::Length};
    point.yExpression={"",p.y,geometry::QuantityKind::Length};
    point.zExpression={"",p.z,geometry::QuantityKind::Length};
    feature.definition=point;feature.outputs.push_back({"point",entity.id,entity.kind});
    Require(f.doc.Run(document::AddFeatureCommand(feature,{entity},"point")).committed,"add point");
    app::SelectionRef ref;ref.entityId=entity.id;return ref;
}
void Change(Fixture& f,const app::SelectionEdit& edit,double value)
{
    const auto current=app::PlanSelectionEdit(f.doc.Snapshot(),edit);
    Require(current.HasValue(),current.FirstSummaryJa());
    const auto result=f.doc.Run(app::SetSelectionValue(edit,value));
    Require(result.committed,result.diagnostics.empty()?"edit committed":result.diagnostics.front().summaryJa);
    Require(f.doc.Undo(),"undo");
    RequireNear(app::PlanSelectionEdit(f.doc.Snapshot(),edit).Value().current,current.Value().current,1.e-7,"undo value");
    Require(f.doc.Redo(),"redo");
    io::DocumentFile file;file.snapshot=f.doc.Snapshot();
    const auto saved=io::SaveDocument(file);Require(saved.HasValue(),"save");
    const auto loaded=io::LoadDocument(saved.Value());Require(loaded.HasValue(),loaded.FirstSummaryJa());
    RequireNear(app::PlanSelectionEdit(loaded.Value().snapshot,edit).Value().current,value,1.e-6,"measured after reopen");
}
}
KACHA_V2_TEST(dimension, ordered_distance_translates_segment_and_keeps_join)
{
    Fixture f;auto a=f.Line({0,0,1},{10,0,1}),b=f.Line({2,3,5},{8,3,5});
    auto join=f.Line({8,3,5},{12,7,7}),unrelated=f.Line({45,6,7},{46,7,8});
    app::SelectionEdit edit;edit.refs={Edge(a),Edge(b)};
    RequireNear(app::PlanSelectionEdit(f.doc.Snapshot(),edit).Value().current,5,1.e-8,"spatial distance");
    Change(f,edit,10);
    auto ends=[&](domain::SegmentRef s){return document::EvaluateDimension(f.doc.Snapshot(),f.Dim("dim_length",{s},0,false)).Value().anchors;};
    RequireNear(geometry::Distance(ends(b)[0],{2,6,9}),0,1.e-8,"rigid shift");
    RequireNear(geometry::Distance(ends(b)[1],ends(join)[0]),0,1.e-8,"join preserved");
    RequireNear(geometry::Distance(ends(join)[1],{12,7,7}),0,1.e-8,"distant end fixed");
    RequireNear(geometry::Distance(ends(unrelated)[0],{45,6,7}),0,1.e-8,"unrelated stable");
    edit.refs={Edge(b,0),Edge(b,1)};Change(f,edit,4);
    RequireNear(geometry::Distance(ends(b)[0],{2,6,9}),0,1.e-8,"endpoint not whole");
    Require(!f.doc.Run(app::SetSelectionValue(edit,0)).committed,"zero length refused");
    f.Set(f.Dim("dim_length",{b},4));
    Require(!f.doc.Run(app::SetSelectionValue(edit,3)).committed,"existing driving dimension protected");
}
KACHA_V2_TEST(dimension, direct_point_segment_crossing_and_three_points)
{
    Fixture f;const auto a=Point(f,{1,0,1}),pivot=Point(f,{0,0,1}),b=Point(f,{0,1,1});
    app::SelectionEdit edit;edit.refs={a,b};
    Change(f,edit,3);
    edit.kind=app::SelectionEditKind::ThreePointAngle;edit.refs={a,pivot,b};Change(f,edit,45);
    auto edge=Edge(f.Line({-5,0,1},{5,0,1}));
    edit.kind=app::SelectionEditKind::Distance;edit.refs={edge,b};Change(f,edit,2.5);
    edit.refs={pivot,edge};edit.opposite=true;Change(f,edit,2);
    auto crossing=Edge(f.Line({0,-4,1},{0,4,1}));edit.refs={edge,crossing};
    Change(f,edit,1.25);
    edit.refs={a,Point(f,{1,0,1})};edit.direction={0,0,1};Change(f,edit,.01);
}
KACHA_V2_TEST(dimension, direct_rotation_keeps_shared_pivot_length_and_reference)
{
    Fixture f;const auto a=f.Line({0,0,0},{4,0,0}),b=f.Line({0,0,0},{0,3,4});
    app::SelectionEdit edit;edit.kind=app::SelectionEditKind::LineAngle;edit.refs={Edge(a),Edge(b)};
    Change(f,edit,30);
    const auto dim=f.Dim("dim_length",{b},0,false);
    RequireNear(f.Value(dim),5,1.e-8,"rotation preserves length");
    const auto endpoints=document::EvaluateDimension(f.doc.Snapshot(),dim).Value().anchors;
    RequireNear(geometry::Distance(endpoints[0],{}),0,1.e-9,"shared pivot");
    RequireNear(endpoints[1].z,2,1.e-8,"3D rotation in original plane");
    Change(f,edit,180);edit.direction={0,0,1};edit.opposite=true;Change(f,edit,60);
    Require(document::EvaluateDimension(f.doc.Snapshot(),dim).Value().anchors[1].z<0,"opposite turn");
    Change(f,edit,0);
    auto parallel=f.Line({4,2,3},{10,2,3});
    edit.refs={Edge(a),Edge(parallel)};edit.pivotEnd=true;Change(f,edit,90);
    auto p=document::EvaluateDimension(f.doc.Snapshot(),f.Dim("dim_length",{parallel},0,false)).Value().anchors;
    RequireNear(geometry::Distance(p[1],{10,2,3}),0,1.e-8,"chosen pivot");
}
KACHA_V2_TEST_MAIN("dimension_tests")

KACHA_V2_TEST(dimension, spatial_distance_and_angle_value_table)
{
    for (int i = 0; i < 24; ++i) {
        Fixture f;
        const double h = (i%3 == 0) ? 0. : (i - 8)*.13;
        auto line = f.Line({0,0,1}, {10,0,1});
        auto moved = f.Line({2,3,1+h}, {7,3,1+h});
        app::SelectionEdit edit;
        if (i%4 == 0) edit.refs = {Edge(line), Edge(moved)};
        if (i%4 == 1) edit.refs = {Edge(line,1), Edge(moved,0)};
        if (i%4 == 2) edit.refs = {Edge(line), Point(f,{5,3,1+h})};
        if (i%4 == 3) edit.refs = {Point(f,{5,1,1}), Edge(moved)};
        Change(f, edit, 1.25 + .23*i);
        edit.kind = app::SelectionEditKind::LineAngle;
        if (i%2 == 0) {
            auto pivot = f.Line({0,0,1}, {2,6,1+h});
            edit.refs = {Edge(line), Edge(pivot)};
        } else {
            edit.kind = app::SelectionEditKind::ThreePointAngle;
            edit.refs = {Point(f,{30,20,1}), Point(f,{22,20,1}), Point(f,{25,23,1+h})};
        }
        Change(f, edit, 7. + i*7.);
    }
}
