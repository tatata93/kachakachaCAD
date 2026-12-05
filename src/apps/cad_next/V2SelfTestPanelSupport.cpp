// Concave body outlines must trim the native skin, not dent its interior.
// Fixtures use document APIs; tool entry/confirm/history use the real Qt routes.
#include "V2SelfTest.h"
#include "V2SelfTestDeleteDialog.h"
#include "V2MainWindow.h"
#include "V2Viewport.h"
#include "V2Ribbon.h"
#include "V2LoopFacesTool.h"
#include "V2LoopFacesDock.h"
#include "V2ThickenDock.h"
#include "V2FabricationDock.h"
#include "V2ParameterDock.h"
#include "V2OutputTool.h"
#include "kachakacha/app/GuideTableBuild.h"
#include "kachakacha/app/FabricationEvaluate.h"
#include "kachakacha/document/Commands.h"
#include "kachakacha/geometry/WireEdit.h"
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctTessellate.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/modeling/MeshPick.h"
#include <QApplication>
#include <QString>
#include <QDoubleSpinBox>
#include <QComboBox>
#include <QLabel>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QByteArray>
#include <QIODevice>
#include <QPixmap>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <numbers>
#ifdef KACHACAD_V2_WITH_OCCT
#include <BRep_Tool.hxx>
#include <BRepTools.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <GeomAPI_ProjectPointOnSurf.hxx>
#include <Geom_Surface.hxx>
#include <TopoDS.hxx>
#include <TopExp_Explorer.hxx>
#endif

namespace kachakacha::v2::selftest {
namespace {
using geometry::CurveSegment;
using geometry::Vector3;
using base::EntityId;
using domain::EntityKind;
using modeling::ChainRole;

const domain::CreateGuideSurfaceDefinition* Definition(V2MainWindow& w,EntityId id)
{
    const auto* entity=w.Session().GetDocument().FindEntity(id);
    const auto* f=entity?w.Session().GetDocument().FindFeature(entity->createdBy):nullptr;
    return f?std::get_if<domain::CreateGuideSurfaceDefinition>(&f->definition):nullptr;
}

bool OnOriginalSkin(modeling::KernelShapeHandle result,modeling::KernelShapeHandle source)
{
#ifdef KACHACAD_V2_WITH_OCCT
    TopoDS_Shape made,original;
    if(!kernel::LookupShape(result,made)||!kernel::LookupShape(source,original))return false;
    std::vector<occ::handle<Geom_Surface>> originals;
    for(TopExp_Explorer f(original,TopAbs_FACE);f.More();f.Next())originals.push_back(BRep_Tool::Surface(TopoDS::Face(f.Current())));
    double maximum=0;int checked=0;
    for(TopExp_Explorer f(made,TopAbs_FACE);f.More();f.Next()) {
        const auto face=TopoDS::Face(f.Current());const auto surface=BRep_Tool::Surface(face);
        double u0,u1,v0,v1;BRepTools::UVBounds(face,u0,u1,v0,v1);
        for(int u=1;u<12;++u)for(int v=1;v<12;++v) {
            const gp_Pnt2d uv(u0+(u1-u0)*u/12.,v0+(v1-v0)*v/12.);
            BRepClass_FaceClassifier classified(face,uv,1e-6);if(classified.State()!=TopAbs_IN)continue;
            double distance=1e99;const auto p=surface->Value(uv.X(),uv.Y());
            for(const auto& originalSurface:originals) {
                GeomAPI_ProjectPointOnSurf projected(p,originalSurface);
                if(projected.NbPoints())distance=std::min(distance,projected.LowerDistance());
            }
            maximum=std::max(maximum,distance);++checked;
        }
    }
    std::cout<<"interior samples="<<checked<<" maximum skin deviation="<<maximum<<" mm"<<std::endl;
    return checked>=20&&maximum<1e-6;
#else
    return false;
#endif
}

bool CheckStoredSkin(V2MainWindow& w,EntityId made,EntityId source)
{
    const auto* definition=Definition(w,made);const auto* original=Definition(w,source);
    if(!definition||!original)return false;
    const auto sourceRole=static_cast<int>(ChainRole::SourceSurface);
    if(!Explain("native skin UUID is saved as an explicit source",std::find(definition->roles.begin(),definition->roles.end(),sourceRole)!=definition->roles.end()))return false;
    auto a=app::GuideTableFromDefinition(w.Session().GetDocument(),w.Session().Scene(),*definition);
    auto b=app::GuideTableFromDefinition(w.Session().GetDocument(),w.Session().Scene(),*original);
    if(!a.HasValue()||!b.HasValue())return false;
    auto result=w.BuildSurfaceFromTable(a.Value(),false);auto support=w.BuildSurfaceFromTable(b.Value(),false);
    if(!result||!support)return false;
    const bool ok=OnOriginalSkin(result->handle,support->handle);
    const auto output=qEnvironmentVariable("KACHACAD_PANEL_OWNER_OUTPUT");
    bool stored=true;
    if(ok&&!output.isEmpty()) {
        const auto native=kernel::CaptureOutputShape(result->handle);QFile file(output+"/native-body-source.brep");
        const auto bytes=native.HasValue()?QByteArray::fromStdString(native.Value()):QByteArray{};
        stored=native.HasValue()&&file.open(QIODevice::WriteOnly)&&file.write(bytes)==bytes.size();
    }
    kernel::ReleaseShape(result->handle);kernel::ReleaseShape(support->handle);
    return Explain("interior geometry stays on original skin including the corner",ok&&stored);
}

bool Confirm(V2MainWindow& w,const app::SelectionSet& selected,EntityId& made,bool first)
{
    w.Viewport().SetSelection({});
    if(first) {
        w.RunCommand("surface.from_lines");w.Viewport().SetSelection(selected);
    } else {
        w.Viewport().SetSelection(selected);
        if(!w.Ribbon().ClickCategory(QStringLiteral("面作成"))||!w.Ribbon().ClickTool(QStringLiteral("面にする")))return false;
    }
    QApplication::processEvents();auto& tool=w.LoopFacesTool();
    std::cout<<"plan faces="<<(tool.Plan()?tool.Plan()->faces.size():0)<<" preview="<<w.Viewport().ToolPreviewFaceCount()<<"\n"<<tool.Dock()->SummaryTextJa().toStdString()<<std::endl;
    for(int i=0;i<tool.Dock()->FaceRowCount();++i)std::cout<<tool.Dock()->FaceRowTextJa(i).toStdString()<<std::endl;
    if(!Explain("one native-skinned perimeter is previewed",tool.Plan()&&tool.Plan()->faces.size()==1
        &&w.Viewport().ToolPreviewFaceCount()>0&&tool.Dock()->SummaryTextJa().contains(QStringLiteral("の形を保持"))))return false;
    if(!Explain("boundary deviation is labelled and irrelevant refill style is unavailable",
        tool.Dock()->FaceRowTextJa(0).contains(QStringLiteral("境界の最大ずれ"))&&!tool.Dock()->ChooseStyle(0,1)))return false;
    const int before=CountOfKind(w,EntityKind::GuideSurface);
    if(!tool.Dock()->ClickConfirm()||CountOfKind(w,EntityKind::GuideSurface)!=before+1)return false;
    made=w.Session().GetDocument().Snapshot().entities.back().id;
    return w.RebuildProblems().isEmpty();
}

bool Fixture(V2MainWindow& w,bool hidden,bool first)
{
    w.RunCommand("file.new");
    const auto cross=[](double y){return CurveSegment::MakeCubicBezier({{0,y,0},{0,y,3},{2,y,7},{2,y,10}}).Value();};
    const auto line=[](Vector3 a,Vector3 b){return CurveSegment::MakeLine(a,b).Value();};
    modeling::GuideTable table;table.method=modeling::GuideSurfaceMethod::RuledSections;
    app::SelectionSet selected;
    const auto add=[&](std::vector<CurveSegment> curves,const char* name){
        const auto wire=w.Session().AddWire(curves,false,name);if(!wire.committed)return EntityId{};
        const auto id=wire.createdEntityIds.front();selected.entityIds.push_back(id);return id;
    };
    for(double y:{0.,20.}) {
        const auto curve=cross(y);const auto id=add({curve},"車体の断面");if(id.IsNil())return false;
        modeling::GuideTableRow row;row.role=ChainRole::Section;row.segments={curve};row.sourceWireIds={id};row.sourceLabels={"車体の断面"};table.rows.push_back(row);
    }
    if(!w.SaveAndReopen("skin-fixture-wires.kcd2"))return false;
    const auto built=w.BuildSurfaceFromTable(table,false);if(!built)return false;
    const auto source=w.AdoptGuideSurface(table,*built,selected.entityIds,"元の裾絞り面");if(source.IsNil())return false;
    if(hidden) {
        w.Viewport().SetSelection(app::SelectionSet{{source}});w.RunCommand("view.hide_selected");
        if(!Explain("fixture source is hidden",w.Session().GetDocument().FindEntity(source)->visibility==domain::Visibility::Hidden))return false;
    }
    std::vector<CurveSegment> border{line({0,0,0},{0,20,0}),line({2,0,10},{2,7,10}),
        *cross(7).Split(.55).Value().second,line(cross(7).Evaluate(.55),cross(13).Evaluate(.55)),
        *cross(13).Split(.55).Value().second,line({2,13,10},{2,20,10})};
    if(add(border,"扉の切り欠き付き外周").IsNil()||!w.SaveAndReopen("skin-fixture.kcd2"))return false;
    EntityId made;if(!Confirm(w,selected,made,first)||!CheckStoredSkin(w,made,source))return false;
    const int count=CountOfKind(w,EntityKind::GuideSurface);w.RunCommand("edit.undo");
    if(CountOfKind(w,EntityKind::GuideSurface)!=count-1)return false;
    w.RunCommand("edit.redo");
    return Explain("trimmed skin survives undo redo and native reopen",w.SaveAndReopen("skin-fixture-result.kcd2")
        &&w.RebuildProblems().isEmpty()&&CheckStoredSkin(w,made,source));
}

// Adjacent straight source intervals must keep their separate UUID references.
// The notch solver used to merge them for preview, then fail only on adoption.
bool SplitStraightNotch(V2MainWindow& w,bool seamOnBoundary=false)
{
    QJsonArray checks;
    const auto check=[&](const char* stage,bool ok){
        checks.append(QJsonObject{{"stage",stage},{"ok",ok},{"status",w.StatusText()},
            {"faces",CountOfKind(w,EntityKind::GuideSurface)},{"summary",w.LoopFacesTool().Dock()->SummaryTextJa()}});
        const auto path=qEnvironmentVariable("KACHACAD_VERIFICATION_RUN_DIR");
        if(!path.isEmpty()){QFile file(path+"/split-notch-checks.json");
            if(file.open(QIODevice::WriteOnly))file.write(QJsonDocument(checks).toJson());}
        return Explain(stage,ok);
    };
    w.RunCommand("file.new");app::SelectionSet selected;
    const auto line=[](Vector3 a,Vector3 b){return CurveSegment::MakeLine(a,b).Value();};
    const std::vector<CurveSegment> outline{line({0,0,0},{3,0,0}),line({3,0,0},{10,0,0}),
        line({10,0,0},{10,10,0}),line({10,10,0},{0,10,0}),line({0,10,0},{0,0,0}),
        CurveSegment::MakeCircle({7,0,0},{0,0,1},seamOnBoundary?Vector3{1,0,0}:Vector3{0,1,0},1).Value()};
    for(const auto& curve:outline){
        const auto added=w.Session().AddWire({curve},false,"境界の元線");
        if(!added.committed)return false;selected.entityIds.push_back(added.createdEntityIds.front());
    }
    if(!check("fixture reopens",w.SaveAndReopen("split-straight-notch-input.kcd2")))return false;
    const auto original=w.Session().Scene().curves;
    w.Viewport().SetSelection(selected);w.RunCommand("surface.from_lines");QApplication::processEvents();
    if(!check("a boundary-touching circle is previewed on a split straight perimeter",
        w.LoopFacesTool().Dock()->ConfirmEnabled()&&w.Viewport().ToolPreviewFaceCount()>0))return false;
    if(!w.LoopFacesTool().Dock()->ClickConfirm()
        ||!check("preview can be adopted without merging source intervals",CountOfKind(w,EntityKind::GuideSurface)==1))return false;
    const auto made=w.Session().GetDocument().Snapshot().entities.back().id;
    const auto* definition=Definition(w,made);if(!definition)return false;
    for(const auto id:{selected.entityIds[0],selected.entityIds[1]}){
        bool referenced=false;for(const auto& chain:definition->chains)for(const auto& ref:chain.segments)
            referenced=referenced||ref.entityId==id;
        if(!check("both collinear source wire UUIDs are retained",referenced))return false;
    }
    for(const auto& curve:original){
        const auto& now=w.Session().Scene().curves;
        const auto found=std::find_if(now.begin(),now.end(),[&](const auto& c){return c.entityId==curve.entityId&&c.segmentId==curve.segmentId;});
        if(found==now.end())return false;
        for(double t:{0.,.25,.5,.75,1.})if(geometry::Distance(found->segment.Evaluate(t),curve.segment.Evaluate(t))>1e-12)return false;
    }
    w.RunCommand("edit.undo");if(CountOfKind(w,EntityKind::GuideSurface)!=0)return false;
    w.RunCommand("edit.redo");
    if(!check("result reopens",w.SaveAndReopen("split-straight-notch.kcd2")&&w.RebuildProblems().isEmpty()))return false;
    for(const auto& shape:w.Viewport().ShapeViews())if(shape.entityId==made){
        const auto hit=[&](Vector3 p){return std::any_of(shape.mesh.triangles.begin(),shape.mesh.triangles.end(),
            [&](const auto& t){return modeling::RayHitsTriangle(p,{0,0,-1},t);});};
        return check("reopened notch stays empty and surrounding material stays present",
            !hit({7,.4,1})&&hit({3,5,1}));
    }
    return false;
}

// Many disconnected holes must not consume the bounded contact-graph budget.
// Each notch crosses a flat skin and continues onto a different lower skin.
bool ManyHolesAndNotches(V2MainWindow& w)
{
    w.RunCommand("file.new");app::SelectionSet selected;
    const auto add=[&](const std::vector<Vector3>& points){
        std::vector<CurveSegment> curves;
        for(std::size_t i=0;i<points.size();++i)
            curves.push_back(CurveSegment::MakeLine(points[i],points[(i+1)%points.size()]).Value());
        const auto made=w.Session().AddWire(curves,false,"複数の穴と境界接触の輪郭");
        if(!made.committed)return false;selected.entityIds.push_back(made.createdEntityIds.front());return true;
    };
    if(!add({{0,0,0},{0,200,0},{0,200,20},{0,0,20}}))return false;
    for(int i=0;i<15;++i){
        const double y=6+12*i;
        if(!add({{0,y-3,10},{0,y,10},{0,y+3,10},{0,y+3,13.5},
            {0,y+3,17},{0,y,17},{0,y-3,17},{0,y-3,13.5}}))return false;
    }
    for(const double y:{20.,85.,150.})
        if(!add({{.4,y-3,-5},{.4,y+3,-5},{0,y+3,0},{0,y+3,5},{0,y-3,5},{0,y-3,0}}))return false;
    if(!w.SaveAndReopen("many-holes-notch-input.kcd2"))return false;
    const auto original=w.Session().Scene().curves;
    w.Viewport().SetSelection(selected);w.RunCommand("surface.from_lines");QApplication::processEvents();
    const auto& tool=w.LoopFacesTool();
    if(!Explain("142 selected intervals resolve to one skin with 15 holes and 3 notches",
        original.size()==142&&tool.Plan()&&tool.Plan()->faces.size()==1&&tool.Dock()->ConfirmEnabled()))return false;
    if(!tool.Dock()->ClickConfirm()||CountOfKind(w,EntityKind::GuideSurface)!=1)return false;
    const auto made=w.Session().GetDocument().Snapshot().entities.back().id;
    for(const auto& curve:original){
        const auto& now=w.Session().Scene().curves;
        const auto found=std::find_if(now.begin(),now.end(),[&](const auto& c){return c.entityId==curve.entityId&&c.segmentId==curve.segmentId;});
        if(found==now.end())return false;
        for(double t:{0.,.25,.5,.75,1.})if(geometry::Distance(found->segment.Evaluate(t),curve.segment.Evaluate(t))>1e-12)return false;
    }
    w.RunCommand("edit.undo");if(CountOfKind(w,EntityKind::GuideSurface)!=0)return false;
    w.RunCommand("edit.redo");if(!w.SaveAndReopen("many-holes-notch-result.kcd2")||!w.RebuildProblems().isEmpty())return false;
    for(const auto& shape:w.Viewport().ShapeViews())if(shape.entityId==made){
        const auto hit=[&](double y,double z){return std::any_of(shape.mesh.triangles.begin(),shape.mesh.triangles.end(),
            [&](const auto& t){return modeling::RayHitsTriangle({10,y,z},{-1,0,0},t);});};
        for(int i=0;i<15;++i)if(hit(6+12*i,13.5))return false;
        for(const double y:{20.,85.,150.})if(hit(y,2)||!hit(y,8))return false;
        return Explain("every hole remains empty and the web above each notch remains material",hit(1,8));
    }
    return false;
}

bool Owner(V2MainWindow& w)
{
    if(!w.OpenDocumentFile(qEnvironmentVariable("KACHACAD_PANEL_OWNER_INPUT")))return false;
    const auto source=*base::EntityId::Parse("00000000-0000-4000-8000-000000000439");
    app::SelectionSet selected;
    for(const char* suffix:{"0070","01a2","0431","0327","1a55","1a58","16d5"})
        for(const auto& entity:w.Session().GetDocument().Snapshot().entities)if(entity.id.ShortSuffix()==suffix)selected.entityIds.push_back(entity.id);
    if(selected.entityIds.size()!=7)return false;
    for(const auto id:selected.entityIds) {
        app::SelectionRef ref;ref.entityId=id;
        if(id.ShortSuffix()!="16d5")selected.ordered.push_back(ref);
        else {
            const auto* entity=w.Session().GetDocument().FindEntity(id);
            const auto* feature=w.Session().GetDocument().FindFeature(entity->createdBy);
            const auto& wire=std::get<domain::CreateWireDefinition>(feature->definition);
            for(const std::size_t at:{0u,4u,5u}) {ref.kind=app::SelectionElementKind::Edge;ref.segmentId=wire.segmentIds[at];selected.ordered.push_back(ref);}
        }
    }
    const auto original=w.Session().Scene().curves;
    w.resize(1600,1000);w.ApplyTheme(UiTheme::Windows95);w.Viewport().SetViewDirection(ViewDirection::Isometric);
    auto settings=w.Viewport().DisplaySettingsNow();settings.gridVisible=false;w.Viewport().SetDisplaySettings(settings);
    w.Viewport().SetSelection(selected);w.RunCommand("view.fit_selection");
    const auto output=qEnvironmentVariable("KACHACAD_PANEL_OWNER_OUTPUT");QDir().mkpath(output);
    EntityId made;if(!Confirm(w,selected,made,true)||!CheckStoredSkin(w,made,source))return false;
    app::SelectionSet face;face.entityIds={made};w.Viewport().SetSelection(face);w.Viewport().IsolateSelection();w.RunCommand("view.fit_selection");
    QApplication::processEvents();w.grab().save(output+"/01-body-skin.png");
    w.SetPathChooser([output](bool){return output+"/body-with-door-notch.kcd2";});w.RunCommand("file.save_as");w.SetPathChooser({});
    for(const auto& curve:original) {
        const auto& now=w.Session().Scene().curves;
        const auto at=std::find_if(now.begin(),now.end(),[&](const auto& c){return c.entityId==curve.entityId&&c.segmentId==curve.segmentId;});
        if(at==now.end()||at->segment.Kind()!=curve.segment.Kind())return false;
        for(double t:{0.,.25,.5,.75,1.})if(geometry::Distance(at->segment.Evaluate(t),curve.segment.Evaluate(t))>1e-12)return false;
    }
    w.RunCommand("edit.undo");w.RunCommand("edit.redo");
    if(!w.SaveAndReopen("owner-body-skin-result.kcd2")||!CheckStoredSkin(w,made,source))return false;
    face.entityIds={made};w.Viewport().SetSelection(face);w.RunCommand("part.thicken");
    auto* amount=w.findChild<QDoubleSpinBox*>("thickenAmount");if(!amount)return false;amount->setValue(.5);
    if(!w.ThickenDock().ClickConfirm()) {Note(w.StatusText().toUtf8().constData());return false;}
    const auto part=w.Session().GetDocument().Snapshot().entities.back().id;
    face.entityIds={part};w.Viewport().SetSelection(face);w.Viewport().IsolateSelection();w.RunCommand("view.fit_selection");
    QApplication::processEvents();w.grab().save(output+"/02-body-solid.png");
    w.SetPathChooser([output](bool){return output+"/body-solid.kcd2";});w.RunCommand("file.save_as");w.SetPathChooser({});
    if(!w.OpenDocumentFile(output+"/body-solid.kcd2")||!w.RebuildProblems().isEmpty())return false;
    face.entityIds={part};w.Viewport().SetSelection(face);
    auto* exporter=V2OutputTool::Open(w,0);
    const bool stl=exporter->SaveTo(output+"/body-solid.stl");exporter->ChooseFormat(1);
    const auto stepPath=output+"/body-solid.step";
    // This carrier has genuine normal creases. The smooth parameter-span
    // repair must not bridge them or weaken the strict STEP read-back gate.
    const bool step=exporter->SaveTo(stepPath);QString problem;
    for(const auto* label:exporter->findChildren<QLabel*>())problem+=label->text()+"\n";
    const bool complete=!step&&!QFileInfo::exists(stepPath)&&problem.contains(QStringLiteral("EXP-P003"));
    if(!step)Note(problem.toUtf8().constData());
    exporter->ChooseFormat(2);const bool native=exporter->SaveTo(output+"/body-solid-independent.kcd2");
    exporter->close();
    if(!Explain("reopened creased body retains native/STL geometry and refuses a changed STEP",stl&&native&&complete))return false;
    if(!w.OpenDocumentFile(output+"/body-with-door-notch.kcd2"))return false;
    w.Viewport().ClearIsolation();face.entityIds={made};w.Viewport().SetSelection(face);w.Viewport().IsolateSelection();
    auto* automatic=w.findChild<QComboBox*>("fabricationAutomaticGeneration");if(!automatic)return false;automatic->setCurrentIndex(0);
    w.RunCommand("fabrication.create");w.Viewport().SetSelection(face);
    auto& dock=w.FabricationDock();dock.SetEqualPartCount(1);dock.SetSplitAxisIndex(2);
    if(!w.ParameterDock().Apply(app::ParameterId::MaxDeviationMm,QStringLiteral("0.1"))||!dock.ClickCandidate(1))return false;
    const auto& previews=w.ApproxEvaluations();
    if(!Explain("body skin with concave door cutout supports fabrication approximation",previews.size()>1&&previews[1]&& !previews[1]->panels.empty()))return false;
    QApplication::processEvents();w.grab().save(output+"/03-approximation.png");
    return true;
}
bool StoredNetwork(V2MainWindow& w)
{
    w.RunCommand("file.new");
    app::SelectionSet translated;
    const auto add=[&](const CurveSegment& curve, app::SelectionSet& into) {
        const auto wire=w.Session().AddWire({curve},false,"区画の境界");
        if (!wire.committed) return false;
        into.entityIds.push_back(wire.createdEntityIds.front());
        return true;
    };
    const Vector3 delta{100,15,6};
    for (int part=0; part<7; ++part) {
        const double x=part*15.;
        const std::vector<Vector3> ends{{x,0,0},{x+8,0,0},{x+8,8,0},{x,8,0}};
        std::vector<CurveSegment> curves;
        for (std::size_t i=0; i<ends.size(); ++i)
            curves.push_back(CurveSegment::MakeLine(ends[i],ends[(i+1)%ends.size()]).Value());
        if (part==0) curves.push_back(CurveSegment::MakeCircle({4,4,0},{0,0,1},{1,0,0},1).Value());
        app::SelectionSet region;
        for (const auto& curve : curves) {
            if (!add(curve,region) || !add(geometry::TranslateCurve(curve,delta),translated)) return false;
        }
        if (!w.SaveAndReopen("stored-network-fixture.kcd2")) return false;
        w.Viewport().SetSelection(region);
        w.RunCommand("surface.from_lines");
        if (!w.HandleToolKey(Qt::Key_Return,nullptr) || CountOfKind(w,EntityKind::GuideSurface)!=part+1) return false;
    }
    auto incomplete=translated;
    incomplete.entityIds.erase(incomplete.entityIds.begin()+4);
    w.Viewport().SetSelection(incomplete);
    w.RunCommand("surface.from_lines");
    QApplication::processEvents();
    if (!Explain("a missing opening contour does not match the stored boundary set",
        !w.LoopFacesTool().Dock()->SummaryTextJa().contains(QStringLiteral("一致した既存の輪郭区間"))
        && CountOfKind(w,EntityKind::GuideSurface)==7)) return false;
    w.RunCommand("selection.activate");
    w.Viewport().SetSelection(translated);
    w.RunCommand("surface.from_lines");
    QApplication::processEvents();
    auto& tool=w.LoopFacesTool();
    if (!Explain("29 copied wires preview all seven regions and keep the opening",tool.Plan()
        && tool.Plan()->faces.size()==7 && tool.Dock()->ConfirmEnabled()
        && tool.Dock()->SummaryTextJa().contains(QStringLiteral("穴 1個"))
        && tool.Dock()->SummaryTextJa().contains(QStringLiteral("一致した既存の輪郭区間")))) return false;
    const auto before=w.Session().GetDocument().Snapshot().entities;
    if (!tool.Dock()->ClickConfirm() || CountOfKind(w,EntityKind::GuideSurface)!=14) return false;
    w.RunCommand("edit.undo");
    if (CountOfKind(w,EntityKind::GuideSurface)!=7) return false;
    w.RunCommand("edit.redo");
    if (!w.SaveAndReopen("stored-network-result.kcd2") || !w.RebuildProblems().isEmpty()) return false;
    unsigned openings=0;
    for (const auto& entity : w.Session().GetDocument().Snapshot().entities) {
        if (entity.kind!=EntityKind::GuideSurface || std::any_of(before.begin(),before.end(),
            [&](const auto& old) { return old.id==entity.id; })) continue;
        const auto* definition=Definition(w,entity.id);
        if (!definition) return false;
        openings+=static_cast<unsigned>(std::count(definition->roles.begin(),definition->roles.end(),
            static_cast<int>(ChainRole::HoleBoundary)));
        for (const auto& chain : definition->chains) for (const auto& ref : chain.segments)
            if (!app::IsSelected(translated,ref.entityId)) return false;
    }
    return Explain("all committed segment references point to copies after reopen",
        openings==1 && CountOfKind(w,EntityKind::GuideSurface)==14 && CountOfKind(w,EntityKind::Wire)==58);
}
bool GeneratedSolidBoundaries(V2MainWindow& w)
{
    w.RunCommand("file.new");
    constexpr int sides=10, nativeFaces=sides+3;
    std::vector<Vector3> points;
    for (int i=0; i<sides; ++i) {
        const double angle=2*std::numbers::pi*i/sides;
        points.push_back({32+18*std::cos(angle),32+18*std::sin(angle),0});
    }
    std::vector<CurveSegment> outline;
    for (int i=0; i<sides; ++i)
        outline.push_back(CurveSegment::MakeLine(points[i],points[(i+1)%sides]).Value());
    const auto outer=w.Session().AddWire(outline,true,"十角形の外周");
    const auto hole=w.Session().AddWire({CurveSegment::MakeCircle({32,32,0},{0,0,1},{1,0,0},4).Value()},true,"貫通穴");
    if (!outer.committed || !hole.committed || !w.SaveAndReopen("solid-boundary-profile.kcd2")) return false;
    w.Viewport().SetSelection(app::SelectionSet{{outer.createdEntityIds.front(),hole.createdEntityIds.front()}});
    w.RunCommand("surface.from_lines");
    if (!w.HandleToolKey(Qt::Key_Return,nullptr) || CountOfKind(w,EntityKind::GuideSurface)!=1) return false;
    w.SetMode(app::UiMode::Part);
    w.Viewport().SetSelection(app::SelectAllOfKind(w.Session().GetDocument().Snapshot(),EntityKind::GuideSurface));
    w.RunCommand("part.thicken");
    auto* output=w.findChild<QComboBox*>("thickenOutput");
    if (!output) return false;
    output->setCurrentIndex(2);
    if (!w.ThickenDock().ClickConfirm() || CountOfKind(w,EntityKind::Part)!=1) return false;
    app::SelectionSet boundaries;
    for (const auto& entity : w.Session().GetDocument().Snapshot().entities)
        if (entity.kind==EntityKind::Wire && entity.generatedFrom) boundaries.entityIds.push_back(entity.id);
    if (!Explain("the pierced solid produces more than 24 boundary runs",boundaries.entityIds.size()>24)) return false;
    w.SetMode(app::UiMode::Drawing);
    const auto show=[&](const app::SelectionSet& selected) {
        w.RunCommand("selection.activate");
        w.Viewport().SetSelection(selected);
        w.RunCommand("surface.from_lines");
        QApplication::processEvents();
        return w.LoopFacesTool().Dock()->SummaryTextJa().contains(QStringLiteral("の全境界に一致"));
    };
    auto incomplete=boundaries;
    incomplete.entityIds.pop_back();
    if (!Explain("one missing boundary prevents recovery of the part faces",!show(incomplete))) return false;
    auto& tool=w.LoopFacesTool();
    if (!Explain("all native faces preview before modifying the document",show(boundaries) && tool.Plan()
        && tool.Plan()->faces.size()==nativeFaces && tool.Dock()->ConfirmEnabled()
        && CountOfKind(w,EntityKind::GuideSurface)==1)) return false;
    if (!tool.Dock()->ClickConfirm() || CountOfKind(w,EntityKind::GuideSurface)!=1+nativeFaces) return false;
    w.RunCommand("edit.undo");
    if (CountOfKind(w,EntityKind::GuideSurface)!=1) return false;
    w.RunCommand("edit.redo");
    if (!w.SaveAndReopen("solid-boundary-fixed-faces.kcd2") || !w.RebuildProblems().isEmpty()) return false;
    w.RunCommand("selection.activate");
    w.Viewport().SetSelection(app::SelectAllOfKind(w.Session().GetDocument().Snapshot(),EntityKind::Part));
    if (!Explain("deleting the source solid keeps the faces and source wires",
        DeleteWithConfirmation(w,true) && CountOfKind(w,EntityKind::Part)==0
        && CountOfKind(w,EntityKind::Wire)==static_cast<int>(boundaries.entityIds.size())+2
        && w.SaveAndReopen("solid-boundary-faces-without-part.kcd2") && w.RebuildProblems().isEmpty())) return false;
    int fixedFaces=0;
    const auto& document=w.Session().GetDocument();
    for (const auto& entity : document.Snapshot().entities) {
        if (entity.kind!=EntityKind::GuideSurface || entity.editPolicy!=domain::EditPolicy::Frozen
            || entity.visibility!=domain::Visibility::Visible) continue;
        const auto* feature=document.FindFeature(entity.createdBy);
        if (!feature || !feature->inputEntityIds.empty()
            || !std::holds_alternative<domain::FreezeDerivedDefinition>(feature->definition)) return false;
        ++fixedFaces;
    }
    return Explain("the reopened faces are visible and independent",fixedFaces==nativeFaces);
}
}

std::vector<SelfTestCase> PanelSupportCases()
{
    std::vector<SelfTestCase> cases{
        {"HP-SKIN-01 隠した裾絞り面の切り欠きを保持",[](V2MainWindow& w){return Fixture(w,true,true);}},
        {"HP-SKIN-02 選択後の帯ボタンでも元面の形を保持",[](V2MainWindow& w){return Fixture(w,false,false);}},
        {"HP-SKIN-03 同一直線上の別ワイヤーを保持して切欠き面を確定",[](V2MainWindow& w){return SplitStraightNotch(w);}},
        {"HP-SKIN-04 円の継ぎ目が境界上でも切欠き面を確定",[](V2MainWindow& w){return SplitStraightNotch(w,true);}},
        {"HP-SKIN-05 多数の離れた穴と複数面を横切る切欠き",ManyHolesAndNotches},
        {"HP-SKIN-06 29本の複製輪郭を面にして開口と複製への参照を保持",StoredNetwork},
        {"HP-SKIN-07 立体の全境界から穴を保持した独立面を取り出す",GeneratedSolidBoundaries}
    };
    if(qEnvironmentVariableIsSet("KACHACAD_PANEL_OWNER_INPUT"))cases.push_back({"HP-SKIN-115 添付13辺の車体面・厚み・近似",Owner});
    return cases;
}
}
