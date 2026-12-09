#include "V2SelfTest.h"
#include "V2MainWindow.h"
#include "V2Viewport.h"
#include "V2WireOcclusion.h"
#include <QApplication>
#include <QString>
#include <map>
#include <algorithm>
#include <QToolButton>
#include <QTemporaryDir>
#include <QImage>
#include <cmath>
#include "kachakacha/document/Commands.h"
#include "kachakacha/app/SceneBuilder.h"

namespace kachakacha::v2::selftest {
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
