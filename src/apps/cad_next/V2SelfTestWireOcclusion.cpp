#include "V2SelfTest.h"
#include "V2MainWindow.h"
#include "V2Viewport.h"
#include "V2WireOcclusion.h"
#include "V2WorkPlaneCrossingCache.h"
#include "V2WireDepth.h"
#include "kachakacha/view/SurfaceRaster.h"
#include <QApplication>
#include <QString>
#include <map>
#include <algorithm>
#include <array>
#include <QToolButton>
#include <QTemporaryDir>
#include <QImage>
#ifdef KACHACAD_NATIVE_VIEWPORT
#include <QOpenGLWidget>
#endif
#include <cmath>
#include <random>
#include "kachakacha/document/Commands.h"
#include "kachakacha/app/SceneBuilder.h"

namespace kachakacha::v2::selftest {
bool WireDepthMatchesSurfaceRaster(V2MainWindow& w) {
    auto& v=w.Viewport();
    std::mt19937 random(19251);
    std::uniform_real_distribution<double> coordinate(-35,35);
    for(const bool closed:{false,true})for(const auto direction:{ViewDirection::Top,ViewDirection::Bottom,ViewDirection::Isometric}) {
        v.resize(143,109);v.SetViewDirection(direction);v.SetViewCenter({0,0,0});v.SetVisibleWidthMm(50);
        view::SurfaceRaster reference(v.width(),v.height());
        V2WireDepth depth(v.width(),v.height());
        for(int i=0;i<72;++i) {
            modeling::MeshTriangle t;
            for(auto& p:t.points)p={coordinate(random),coordinate(random),coordinate(random)};
            t.normal=geometry::Normalized(geometry::Cross(t.points[1]-t.points[0],t.points[2]-t.points[0]));
            if(i%9==0)t.normal={}; // The same invalid/degenerate triangles stay excluded.
            if(i%13==0)t.points[1]=t.points[0];
            if(i%7==0)t.points[2]=t.points[0]+(t.points[1]-t.points[0])*.3+geometry::Vector3{1e-8,1e-8,0};
            const auto forward=view::ForwardOf(v.Orientation());
            reference.Draw(t,v.Mapping(),forward,closed,0x91bed9);
            depth.Draw(t,v.Mapping(),forward,closed);
        }
        if(!Explain("depth-only raster exactly preserves covered pixels and all depths",reference.Depths()==depth.Depths()))return false;
    }
    v.resize(143,109);v.SetViewDirection(ViewDirection::Isometric);
    v.SetViewCenter({0,0,0});v.SetVisibleWidthMm(50);
    const auto forward=view::ForwardOf(v.Orientation());
    V2WireDepth serial(v.width(),v.height()), batched(v.width(),v.height());
    modeling::ShapeMesh open, closed;
    closed.closed=true;
    for(int i=0;i<12000;++i) {
        const geometry::Vector3 p{coordinate(random),coordinate(random),coordinate(random)};
        const geometry::Vector3 a{coordinate(random)*.08,coordinate(random)*.08,coordinate(random)*.08};
        const geometry::Vector3 b{coordinate(random)*.08,coordinate(random)*.08,coordinate(random)*.08};
        const modeling::MeshTriangle triangle{{p,p+a,p+b},geometry::Normalized(geometry::Cross(a,b))};
        (i%2?open:closed).triangles.push_back(triangle);
    }
    const std::array<const modeling::ShapeMesh*,2> meshes{&open,&closed};
    for(const auto* mesh:meshes)
        for(const auto& triangle:mesh->triangles)serial.Draw(triangle,v.Mapping(),forward,mesh->closed);
    batched.DrawMeshes(meshes,v.Mapping(),forward);
    if(!Explain("batched meshes preserve every serial depth across row boundaries",batched.Depths()==serial.Depths()))return false;
    V2WireDepth empty(0,0);
    return Explain("empty occlusion viewport has no pixels",empty.Depths().empty());
}

bool WorkPlaneCrossingReuse(V2MainWindow& w) {
    auto& v=w.Viewport();modeling::SnapWorkPlane plane;plane.active=true;
    auto tolerance=geometry::GeometryTolerance::Default();
    const auto curve=geometry::CurveSegment::MakeLine({0,0,-1},{0,0,1}).Value();
    V2BeginPlaneCrossings(v,1,plane,tolerance);
    auto points=V2CachedPlaneCrossings(v,curve);
    if(!Explain("existing plane intersection is retained",points.size()==1&&points.front().Length()<1e-12))return false;
    auto count=[&]{return v.property("planeCrossingBuilds").toULongLong();};
    auto builds=count();v.OrbitByPixels(5,3);v.SetVisibleWidthMm(50);
    V2BeginPlaneCrossings(v,1,plane,tolerance);
    if(!Explain("cursor and camera changes reuse world intersections",V2CachedPlaneCrossings(v,curve)==points&&count()==builds))return false;
    plane.origin.z=.5;V2BeginPlaneCrossings(v,1,plane,tolerance);points=V2CachedPlaneCrossings(v,curve);
    if(!Explain("moving the work plane changes the intersection",count()>builds&&points.size()==1&&std::abs(points[0].z-.5)<1e-12))return false;
    builds=count();const auto moved=geometry::CurveSegment::MakeLine({3,0,-1},{3,0,1}).Value();
    points=V2CachedPlaneCrossings(v,moved);
    if(!Explain("changed source geometry does not reuse an old intersection",count()>builds&&points[0].x==3))return false;
    builds=count();tolerance.modelLinearMm*=2;V2BeginPlaneCrossings(v,1,plane,tolerance);V2CachedPlaneCrossings(v,curve);
    if(!Explain("document tolerances invalidate intersection answers",count()>builds))return false;
    builds=count();V2BeginPlaneCrossings(v,2,plane,tolerance);V2CachedPlaneCrossings(v,curve);
    return Explain("document edits expire the crossing cache",count()>builds);
}

bool WirePaintLayerReuse(V2MainWindow& w) {
    auto& v=w.Viewport();v.SetViewDirection(ViewDirection::Top);v.SetViewCenter({0,0,0});v.SetVisibleWidthMm(60);
    base::RandomIdGenerator ids;auto scene=w.Session().Scene();
    for(int i=0;i<80;++i) {
        const auto curve=geometry::CurveSegment::MakeLine({-25.,i*.5-20,0},{25.,20-i*.5,0}).Value();
        scene.curves.push_back({ids.NextTyped<base::IdKind::Entity>(),ids.NextTyped<base::IdKind::Segment>(),curve});
    }
    w.Session().SetScene(scene);
#ifdef KACHACAD_NATIVE_VIEWPORT
    QApplication::processEvents();
    auto* native=v.findChild<QOpenGLWidget*>("nativeViewportCanvas");
    if(native&&native->isVisible()&&native->property("nativeReady").toBool()) {
        v.setProperty("wireLayerCacheDisabled",true);
        const auto original=native->grabFramebuffer();
        v.setProperty("wireLayerCacheDisabled",false);
        const auto batched=native->grabFramebuffer();
        if(!Explain("native batching preserves crossing solid strokes pixel for pixel",
            !original.isNull()&&original==batched))return false;
    }
#endif
    const auto frame=[&]{QImage image(v.size(),QImage::Format_ARGB32);image.fill(Qt::transparent);v.render(&image);return image;};
    v.setProperty("wireLayerCacheDisabled",true);const auto reference=frame();
    v.setProperty("wireLayerCacheDisabled",false);const auto cached=frame();
    int maximum=0;
    for(int y=0;y<reference.height();++y)for(int x=0;x<reference.width();++x) {
        const auto a=reference.pixelColor(x,y),b=cached.pixelColor(x,y);
        maximum=std::max({maximum,std::abs(a.red()-b.red()),std::abs(a.green()-b.green()),std::abs(a.blue()-b.blue())});
    }
    if(!Explain("cached wire layer preserves stroke coverage within alpha rounding",maximum<=3))return false;
    const auto count=[&]{return v.property("wireLayerBuilds").toULongLong();};
    const bool gpu=v.property("wireLayerGpuFrames").toULongLong()>0;
    auto builds=count();
    w.SelectTool(modeling::DrawingTool::Line);
    v.HoverAt({v.width()*.95,v.height()*.9});const auto drawing=frame();builds=count();
    v.HoverAt({v.width()*.94,v.height()*.89});frame();
    if(!Explain("moving a drawing cursor does not rebuild CPU wire pixels",count()==builds))return false;
    auto settings=v.DisplaySettingsNow();settings.wireWidthPx+=.5;v.SetDisplaySettings(settings);
    const auto refreshed=[&](auto previous){return gpu?count()==previous:count()>previous;};
    if(!Explain("line width refreshes wire pixels",frame()!=drawing&&refreshed(builds)))return false;
    builds=count();v.SetSelection(app::SelectionSet{{scene.curves.back().entityId}});frame();
    if(!Explain("selection highlighting refreshes the drawing layer",refreshed(builds)))return false;
    builds=count();v.SetVisibleWidthMm(55);frame();
    if(!Explain("camera changes refresh wire pixels without CPU raster on GPU",refreshed(builds)))return false;
    builds=count();scene.curves.back().segment=geometry::CurveSegment::MakeLine({-25,0,0},{0,25,0}).Value();
    w.Session().SetScene(scene);frame();
    if(!Explain("source replacement with the same identifiers refreshes wire pixels",refreshed(builds)))return false;
    builds=count();scene.curves.clear();w.Session().SetScene(scene);frame();
    return Explain("removed wires clear the drawing layer",refreshed(builds));
}

bool WireOcclusionControls(V2MainWindow& w) {
    auto& v=w.Viewport();
    auto* button=w.findChild<QToolButton*>("quickWireThrough");
    if(!Explain("wire transparency button starts with existing through display",button&&button->isCheckable()
        &&button->isChecked()&&V2WireThroughEnabled(v)))return false;
    const auto revision=w.Session().GetDocument().Revision();
    v.SetViewDirection(ViewDirection::Top);v.SetViewCenter({0,0,0});v.SetVisibleWidthMm(50);
    V2Viewport::ShapeView surface;
    const auto quad=[&](double x0,double y0,double x1,double y1) {
        modeling::MeshTriangle a,b;
        a.points={geometry::Vector3{x0,y0,1},{x1,y0,1},{x1,y1,1}};
        b.points={geometry::Vector3{x0,y0,1},{x1,y1,1},{x0,y1,1}};
        a.normal=b.normal={0,0,1};surface.mesh.triangles.push_back(a);surface.mesh.triangles.push_back(b);
    };
    quad(-10,-10,-2,10);quad(2,-10,10,10);quad(-2,-10,2,-2);quad(-2,2,2,10);
    surface.surface=true;v.SetShapeViews({surface});QApplication::processEvents();
    const auto line=[](double z){return geometry::CurveSegment::MakeLine({-20,0,z},{20,0,z}).Value();};
    const auto length=[](const auto& intervals){double sum=0;for(const auto& p:intervals)sum+=p.second-p.first;return sum;};
    button->click();
    const auto hidden=V2VisibleWireIntervals(v,line(0));
    if(!Explain("face hides the middle of a rear wire and preserves its real opening",hidden.size()==3
        &&std::abs(length(hidden)-.6)<.02))return false;
    if(!Explain("front and coincident wires remain visible",length(V2VisibleWireIntervals(v,line(2)))>.99
        &&length(V2VisibleWireIntervals(v,line(1)))>.99))return false;
    surface.surface=false;surface.mesh.closed=true;v.SetShapeViews({surface});
    if(!Explain("solid shading also hides rear wires",std::abs(length(V2VisibleWireIntervals(v,line(0)))-.6)<.02))return false;
    v.SetViewDirection(ViewDirection::Bottom);
    if(!Explain("camera rotation invalidates cached depths",length(V2VisibleWireIntervals(v,line(0)))>.99))return false;
    v.SetViewDirection(ViewDirection::Top);v.SetShapeViews({});
    if(!Explain("removed shapes invalidate cached depths",length(V2VisibleWireIntervals(v,line(0)))>.99))return false;
    v.SetShapeViews({surface});button->click();
    if(!Explain("button restores through display without editing geometry",V2WireThroughEnabled(v)
        &&length(V2VisibleWireIntervals(v,line(0)))==1&&w.Session().GetDocument().Revision()==revision))return false;
    QTemporaryDir files;if(!files.isValid())return false;
    const auto saved=files.filePath("wire-visibility.kcd2");
    w.SetPathChooser([&](bool saving){return saving?saved:QString();});
    button->click();w.RunCommand("file.save_as");
    V2MainWindow reopened;
    if(!Explain("wire transparency setting reopens with the document",reopened.OpenDocumentFile(saved)
        &&!V2WireThroughEnabled(reopened.Viewport())))return false;
    w.SetPathChooser({});v.SetShapeViews({});button->setChecked(true);
    return true;
}

bool WireOcclusionReuse(V2MainWindow& w) {
    auto& v=w.Viewport();
    const auto revision=w.Session().GetDocument().Revision();
    v.SetViewDirection(ViewDirection::Top);v.SetViewCenter({0,0,0});v.SetVisibleWidthMm(50);
    base::RandomIdGenerator ids;
    const auto wire=ids.NextTyped<base::IdKind::Entity>();
    auto scene=w.Session().Scene();
    const auto rear=geometry::CurveSegment::MakeLine({-20,0,0},{20,0,0}).Value();
    scene.curves.push_back({wire,ids.NextTyped<base::IdKind::Segment>(),rear});
    w.Session().SetScene(scene);
    V2Viewport::ShapeView face;face.entityId=ids.NextTyped<base::IdKind::Entity>();face.surface=true;
    modeling::MeshTriangle a,b;
    a.points={geometry::Vector3{-10,-10,1},{10,-10,1},{10,10,1}};
    b.points={geometry::Vector3{-10,-10,1},{10,10,1},{-10,10,1}};
    a.normal=b.normal={0,0,1};face.mesh.triangles={a,b};v.SetShapeViews({face});
    V2SetWireThrough(v,false);QApplication::processEvents();
    const auto frame=[&]{QImage image(v.size(),QImage::Format_ARGB32);image.fill(Qt::transparent);v.render(&image);return image;};
    const auto count=[&](const char* name){return v.property(name).toULongLong();};
    const auto first=frame();
    const auto depths=count("wireOcclusionDepthBuilds"),curves=count("wireOcclusionCurveBuilds"),paths=count("wireOcclusionPathBuilds");
    if(!Explain("rear wire is clipped in a real viewport frame",paths>0&&V2VisibleWireIntervals(v,rear).size()==2))return false;
    for(int i=0;i<4;++i)if(frame()!=first)return false;
    v.SetSelection(app::SelectionSet{{wire}});const auto selected=frame();
    if(!Explain("repaint and selection reuse depths intervals and paths while updating ink",selected!=first
        &&depths==count("wireOcclusionDepthBuilds")&&curves==count("wireOcclusionCurveBuilds")
        &&paths==count("wireOcclusionPathBuilds")))return false;
    v.SetSelection({});v.SetVisibleWidthMm(45);frame();
    if(!Explain("zoom rebuilds the cached wire projection",count("wireOcclusionDepthBuilds")>depths
        &&count("wireOcclusionPathBuilds")>paths))return false;
    const auto zoom=frame();const auto zoomBuilds=count("wireOcclusionPathBuilds");
    v.SetViewDirection(ViewDirection::Bottom);const auto bottom=frame();
    if(!Explain("orbit never reuses a projection from the opposite side",bottom!=zoom
        &&V2VisibleWireIntervals(v,rear).size()==1&&count("wireOcclusionPathBuilds")>zoomBuilds))return false;
    v.SetViewDirection(ViewDirection::Top);frame();
    auto display=v.DisplaySettingsNow();display.selectionOnly=true;v.SetSelection(app::SelectionSet{{wire}});v.SetDisplaySettings(display);
    frame();
    if(!Explain("selection-only visibility removes the old occluding depth",V2VisibleWireIntervals(v,rear)==V2WireIntervals{{0,1}}))return false;
    display.selectionOnly=false;v.SetDisplaySettings(display);v.SetSelection({});frame();
    const auto previousPaths=count("wireOcclusionPathBuilds");
    scene.curves.back().segment=geometry::CurveSegment::MakeLine({-20,0,2},{20,0,2}).Value();
    w.Session().SetScene(scene);const auto changed=frame();
    if(!Explain("same IDs with changed source geometry rebuild the path",count("wireOcclusionPathBuilds")>previousPaths
        &&V2VisibleWireIntervals(v,scene.curves.back().segment)==V2WireIntervals{{0,1}}&&changed!=zoom))return false;
    const auto flat=geometry::CurveSegment::MakeCubicBezier({{-20,0,0},{-6,0,0},{6,0,0},{20,0,0}}).Value();
    const auto raised=geometry::CurveSegment::MakeCubicBezier({{-20,0,0},{-6,0,4},{6,0,4},{20,0,0}}).Value();
    if(!Explain("curves with equal endpoints keep independent interior occlusion",V2VisibleWireIntervals(v,flat)!=V2VisibleWireIntervals(v,raised)))return false;
    v.resize(v.width()+30,v.height()+20);const auto resized=frame();
    if(!Explain("resize invalidates viewport-dependent paths",resized.size()==v.size()&&resized.size()!=first.size()))return false;
    v.SetShapeViews({});frame();
    if(!Explain("removing the occluder preserves the complete wire",V2VisibleWireIntervals(v,rear)==V2WireIntervals{{0,1}}))return false;
    V2SetWireThrough(v,true);frame();V2SetWireThrough(v,false);frame();
    return Explain("display cache leaves document revision and input curves unchanged",revision==w.Session().GetDocument().Revision()
        &&scene.curves.back().segment.ControlPoints()==w.Session().Scene().curves.back().segment.ControlPoints());
}
}

namespace kachakacha::v2::selftest {
bool SharedWireRegionsReopen(V2MainWindow& w) {
    base::RandomIdGenerator ids;
    domain::Feature feature;feature.id=ids.NextTyped<base::IdKind::Feature>();
    feature.type=domain::FeatureType::CreateWire;
    domain::CreateWireDefinition wire;
    const auto rectangle=[&](double x0,double x1) {
        const std::vector<geometry::Vector3> p{{x0,0,0},{x1,0,0},{x1,10,0},{x0,10,0}};
        for(std::size_t i=0;i<4;++i) {
            wire.segments.push_back(geometry::CurveSegment::MakeLine(p[i],p[(i+1)%4]).Value());
            wire.segmentIds.push_back(ids.NextTyped<base::IdKind::Segment>());
        }
    };
    rectangle(0,20);rectangle(30,34);
    feature.definition=wire;
    domain::Entity source;source.id=ids.NextTyped<base::IdKind::Entity>();
    source.kind=domain::EntityKind::Wire;source.createdBy=feature.id;
    feature.outputs={{"wire",source.id,source.kind}};
    if(!w.Session().GetDocument().Run(document::AddFeatureCommand(feature,{source},"shared source")).committed)return false;
    w.Session().SetScene(app::RebuildSceneKeepingView(w.Session().Scene(),w.Session().GetDocument().Snapshot(),ids));
    w.Viewport().SetSelection(app::SelectionSet{{source.id}});
    w.RunCommand("part.extrude");w.RunCommand("part.extrude");
    if(!Explain("one source wire creates two independently retained solids",CountOfKind(w,domain::EntityKind::Part)==2))return false;
    const auto bounds=[&] {
        std::map<base::EntityId,std::pair<double,double>> result;
        for(const auto& shape:w.Viewport().ShapeViews())if(!shape.surface) {
            double low=1e100,high=-1e100;
            for(const auto& triangle:shape.mesh.triangles)for(const auto& p:triangle.points) {
                low=std::min(low,p.x);high=std::max(high,p.x);
            }
            result[shape.entityId]={low,high};
        }
        return result;
    };
    const auto before=bounds();
    if(!Explain("both source regions are present before saving",before.size()==2
        &&std::any_of(before.begin(),before.end(),[](const auto& p){return p.second.first==30;})))return false;
    if(!w.SaveAndReopen(QStringLiteral("kacha_shared_source_regions.kcd2")))return false;
    const auto after=bounds();
    if(after.size()!=before.size())return false;
    for(const auto& [id,range]:before)if(!after.contains(id)
        ||std::abs(after.at(id).first-range.first)>1e-6||std::abs(after.at(id).second-range.second)>1e-6)return false;
    return Explain("each solid retains its own region after serialized rebuild",true);
}
}
