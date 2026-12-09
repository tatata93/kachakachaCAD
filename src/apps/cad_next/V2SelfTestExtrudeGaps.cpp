#include "V2SelfTest.h"
#include "V2MainWindow.h"
#include "V2Viewport.h"
#include "V2ExtrudeDock.h"
#include "V2ExtrudeGapFeedback.h"
#include "V2WireOcclusion.h"
#include <QApplication>
#include <QColor>
#include <QEvent>
#include <QImage>
#include <QMouseEvent>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QSize>
#include <QString>
#include <algorithm>
#include <cmath>

namespace kachakacha::v2::selftest {
namespace {
modeling::ExtrudeProfile Square(double x,double gap) {
    modeling::ExtrudeProfile p; p.closed=true;
    const std::vector<geometry::Vector3> points{{x-10,-10,0},{x+10,-10,0},
        {x+10,10,0},{x-10,10,0},{x-10,-10+gap,0}};
    for (std::size_t i=1;i<points.size();++i)
        p.segments.push_back(geometry::CurveSegment::MakeLine(points[i-1],points[i]).Value());
    return p;
}
QPointF Pixel(V2Viewport& view,const geometry::Vector3& point) {
    const auto p=view.Mapping().Project(point); return p?QPointF(p->x,p->y):QPointF(-100,-100);
}
bool RedNear(const QImage& image,QPointF point) {
    const auto box=QRect(point.toPoint()-QPoint(15,15),QSize(31,31)).intersected(image.rect());
    int red=0;
    for (int y=box.top();y<=box.bottom();++y) for (int x=box.left();x<=box.right();++x) {
        const auto c=image.pixelColor(x,y);
        if (c.red()>150 && c.green()<90 && c.blue()<90) ++red;
    }
    return red>20;
}
}

bool ExtrudeGapDisplay(V2MainWindow& window) {
    auto& v=window.Viewport();
    v.SetViewDirection(ViewDirection::Top);v.SetViewCenter({0,0,0});v.SetVisibleWidthMm(80);
    const auto tolerance=window.Session().GetDocument().Snapshot().settings.tolerance;
    const auto revision=window.Session().GetDocument().Revision();
    auto outer=Square(0,.0095), separate=Square(40,0);
    if (!Explain("separate closed profiles do not create false connections",
        V2ShowExtrudeGaps(v,{Square(0,0),separate},tolerance)==0)) return false;
    if (!Explain("0.0095 mm closure gap is visible independently of other loops",
        V2ShowExtrudeGaps(v,{outer,separate},tolerance)==1)) return false;
    QImage image(v.size(),QImage::Format_ARGB32); image.fill(Qt::transparent); v.render(&image);
    const auto center=(outer.segments.back().EndPoint()+outer.segments.front().StartPoint())*.5;
    if (!Explain("actual viewport draws the tiny gap above its preview",RedNear(image,Pixel(v,center)))) return false;
    v.OrbitByPixels(12,8);v.SetVisibleWidthMm(60);
    V2SetWireThrough(v,false);
    image.fill(Qt::transparent);v.render(&image);
    if (!Explain("gap markers follow rotation and remain when rear wires are hidden",RedNear(image,Pixel(v,center)))) return false;
    const auto point=Pixel(v,center);
    for (const auto type:{QEvent::MouseButtonPress,QEvent::MouseButtonRelease}) {
        QMouseEvent event(type,point,point,point,Qt::LeftButton,
            type==QEvent::MouseButtonPress?Qt::LeftButton:Qt::NoButton,Qt::NoModifier);
        QApplication::sendEvent(&v,&event);
    }
    if (!Explain("clicking the gap magnifies it without changing document geometry",
        std::abs(v.VisibleWidthMm()-.38)<1e-8 && window.Session().GetDocument().Revision()==revision)) return false;
    outer.closed=false;
    if (!Explain("an open wire has no invented closing seam",V2ShowExtrudeGaps(v,{outer},tolerance)==0)) return false;
    outer.segments[1]=geometry::CurveSegment::MakeLine({10.004,-10,0},{10,10,0}).Value();
    if (!Explain("an internal open-chain gap is still marked",V2ShowExtrudeGaps(v,{outer},tolerance)==1)) return false;
    auto shifted=Square(40,.005);
    if (!Explain("all disconnected joints are retained",V2ShowExtrudeGaps(v,{Square(0,.0095),shifted},tolerance)==2)) return false;
    V2ClearExtrudeGaps(v);V2SetWireThrough(v,true);
    return Explain("clearing feedback removes labels and click targets",v.property("extrudeGapCount").toInt()==0
        && !V2ClickExtrudeGap(v,point));
}

bool ExtrudeGapInteraction(V2MainWindow& window) {
    auto& v=window.Viewport();
    v.SetViewDirection(ViewDirection::Top);v.SetViewCenter({0,0,0});v.SetVisibleWidthMm(50);
    auto profile=Square(0,0);
    profile.segments[1]=geometry::CurveSegment::MakeLine({10.0095,-10,0},{10,10,0}).Value();
    app::SelectionSet selected;
    for (const auto& curve:profile.segments) {
        const auto added=window.Session().AddWire({curve},false,"切れ目のある輪郭");
        if (!added.committed) return false;
        selected.entityIds.insert(selected.entityIds.end(),added.createdEntityIds.begin(),added.createdEntityIds.end());
    }
    const auto revision=window.Session().GetDocument().Revision();
    v.SetSelection(selected);window.RunCommand("part.extrude");
    if (!Explain("normal extrusion selection shows the unresolved source joint",v.property("extrudeGapCount").toInt()==1)) return false;
    window.ExtrudeDock().TypeDistanceMm(.5);window.ExtrudeDock().PressConfirm();
    Note(window.StatusText().toUtf8().constData());
    if (!Explain("native extrusion rejection preserves the gap and the original wires",
        v.property("extrudeGapCount").toInt()==1 && window.Session().GetDocument().Revision()==revision
        && window.StatusText().contains(QStringLiteral("KER-C003")))) return false;
    window.HandleToolKey(Qt::Key_Escape,nullptr);
    return Explain("cancel clears gap feedback without changing input wires",v.property("extrudeGapCount").toInt()==0
        && window.Session().GetDocument().Revision()==revision);
}
}
