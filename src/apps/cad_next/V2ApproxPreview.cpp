#include "V2ApproxPreview.h"
#include "V2Viewport.h"
#include "kachakacha/modeling/ShapeMesh.h"
#include "V2FabricationMaterial.h"
#include "V2Calculation.h"
#include "kachakacha/kernel/OcctTessellate.h"
#include <algorithm>
#include <QLabel>
#include <QColor>
#include <QPen>
#include <QPixmap>
#include <QPointF>
#include <QRect>
#include <QPainter>
#include <QPainterPath>

// A face-on view of the developed blank stays readable even when the current
// camera points along the XY plane or the model is far from the drawing origin.
void ShowSheetPlan(QLabel& target,const kachakacha::v2::fabrication::PatternPanel& panel)
{
    QPainterPath cuts;
    cuts.setFillRule(Qt::OddEvenFill);
    const auto add=[&](const auto& loop) {
        cuts.moveTo(loop.front().u,-loop.front().v);
        for (const auto& p:loop) cuts.lineTo(p.u,-p.v);
        cuts.closeSubpath();
    };
    add(panel.outline);
    for (const auto& hole:panel.openings) add(hole);
    const auto bounds=cuts.boundingRect();
    const auto scale=std::min(246./bounds.width(),102./bounds.height());
    const int height=int(bounds.height()*scale)+14;
    QPixmap image(520,2*(height+20));
    image.setDevicePixelRatio(2.);
    image.fill(Qt::white);
    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing);
    p.translate(130.,height*.5);
    p.scale(scale,scale);
    p.translate(-bounds.center());
    p.setPen(QPen(QColor("#153358"),1.3/scale));
    p.setBrush(QColor("#dcebf7"));
    p.drawPath(cuts);
    p.setPen(QPen(QColor("#b74014"),1.35/scale,Qt::DashLine));
    for (const auto& fold:panel.folds) {
        const auto a=fold.path.front(), b=fold.path.back();
        p.drawLine(QPointF(a.u,-a.v),QPointF(b.u,-b.v));
    }
    p.resetTransform();
    p.drawText(QRect(0,height,260,20),Qt::AlignCenter,QStringLiteral("実線  切り抜き　　破線  折り線"));
    p.end();
    target.setPixmap(image);
}

bool ShowBandApproxPreview(V2Viewport& viewport,
    const std::vector<std::vector<kachakacha::v2::geometry::Vector3>>& rails,
    const kachakacha::v2::app::FabricationEvaluation& evaluation,std::string& error)
{
    using namespace kachakacha::v2;
    modeling::ShapeMesh mesh;
    std::vector<std::vector<geometry::Vector3>> faces;
    for(std::size_t band=0;band+1<rails.size();band+=2) {
        if(band/2<evaluation.materialBands.size()&&evaluation.materialBands[band/2])continue;
        const auto& a=rails[band];const auto& b=rails[band+1];
        if(a.size()!=b.size())continue;
        for(std::size_t i=1;i<a.size();++i) {
            faces.push_back({a[i-1],a[i],b[i],b[i-1]});
            modeling::MeshTriangle first,second;
            first.points={a[i-1],a[i],b[i]};second.points={a[i-1],b[i],b[i-1]};
            mesh.triangles.push_back(first);mesh.triangles.push_back(second);
        }
    }
    for(const auto& panel:evaluation.materialPanels){
        const auto native=V2MaterialMesh(panel,rails);
        if(native.Empty()){error="窓と切り欠きを保つ近似下見を作れません。";return false;}
        for(const auto& triangle:native.triangles){faces.push_back({triangle.points[0],triangle.points[1],triangle.points[2]});mesh.triangles.push_back(triangle);}
    }
    modeling::RefreshNormals(mesh);
    viewport.SetToolPreviewFaces(std::move(faces),&mesh);
    return true;
}
