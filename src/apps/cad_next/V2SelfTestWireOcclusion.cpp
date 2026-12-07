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
