#include <QPointF>
#include <QWidget>
#include "V2OutputPreview.h"
#include "kachakacha/view/SurfaceRaster.h"
#include <QColor>
#include <QImage>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPolygonF>
#include <QPen>
#include <QWheelEvent>
#include <QVariant>
#include <QVariantList>
#include <algorithm>
#include <cmath>
using namespace kachakacha::v2;
V2OutputPreview::V2OutputPreview(QWidget* parent):QWidget(parent){setObjectName("outputPreview3d");setMinimumSize(440,360);}
void V2OutputPreview::SetModels(std::vector<modeling::ShapeMesh> models){models_=std::move(models);bounds_={};
    SetInspectionHighlights({}, {}, {}, {});
    ++sceneRevision_;
    for(auto& mesh:models_){
        bounds_.Add(mesh.minimum);bounds_.Add(mesh.maximum);
        if(!mesh.triangles.empty())mesh.edges.clear();
    }
    setProperty("previewBoundsMinimum",QVariantList{bounds_.minimum.x,bounds_.minimum.y,bounds_.minimum.z});
    setProperty("previewBoundsMaximum",QVariantList{bounds_.maximum.x,bounds_.maximum.y,bounds_.maximum.z});update();}
void V2OutputPreview::Fit(){zoom_=1;pan_={};update();}
void V2OutputPreview::SetInspectionHighlights(std::vector<std::size_t> faces,
    std::vector<std::vector<geometry::Vector3>> edges, std::vector<geometry::Vector3> vertices,
    std::optional<geometry::Vector3> fold)
{
    inspectionFaces_ = std::move(faces);
    inspectionEdges_ = std::move(edges);
    inspectionVertices_ = std::move(vertices);
    inspectionFold_ = fold;
    setProperty("inspectionFaceCount", static_cast<int>(inspectionFaces_.size()));
    update();
}

namespace {
QImage RasterOutput(const std::vector<modeling::ShapeMesh>& models,
    const geometry::ScreenMapping& mapping,const geometry::Vector3& forward,int width,int height)
{
    view::SurfaceRaster raster(width,height);
    for(const auto& model:models)
        for(const auto& triangle:model.triangles)
            raster.Draw(triangle,mapping,forward,model.closed,0x8eb8d1);
    for(const auto& model:models)
        for(const auto& edge:model.edges)raster.DrawEdge(edge,mapping,0xd9e6eb);
    QImage result(width,height,QImage::Format_ARGB32);
    if(result.isNull())return result;
    for(int y=0;y<height;++y)
        std::copy_n(raster.Pixels().data()+static_cast<std::size_t>(y)*width,width,
            reinterpret_cast<std::uint32_t*>(result.scanLine(y)));
    return result;
}
}

void V2OutputPreview::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.fillRect(rect(),QColor(30,35,42));
    if(models_.empty()||width()<=0||height()<=0)return;
    const geometry::Vector3 forward{-std::cos(pitch_)*std::cos(yaw_),-std::cos(pitch_)*std::sin(yaw_),-std::sin(pitch_)};
    const geometry::Vector3 up{-std::sin(pitch_)*std::cos(yaw_),-std::sin(pitch_)*std::sin(yaw_),std::cos(pitch_)};
    const double span=std::max(1.0,bounds_.DiagonalLength())*1.15*std::max(1.0,static_cast<double>(width())/height())/zoom_;
    mapping_=geometry::MakeOrthographicMapping((bounds_.minimum+bounds_.maximum)*0.5,forward,up,span,width(),height());
    mapping_.matrix[3]+=2*pan_.x()/width();
    mapping_.matrix[7]-=2*pan_.y()/height();
    std::vector<V2GpuRenderer::Item> items;
    items.reserve(models_.size());
    for(const auto& model:models_)items.push_back({&model,0x8eb8d1,0xd9e6eb,true,false});
    // Use the same depth and vertex-normal rendering as the modelling view.
    auto image=renderer_.Render(items,sceneRevision_,mapping_,forward,width(),height());
    if(image.isNull())image=RasterOutput(models_,mapping_,forward,width(),height());
    painter.drawImage(0,0,image);
    painter.setRenderHint(QPainter::Antialiasing);
    if (!inspectionFaces_.empty() || !inspectionEdges_.empty() || !inspectionVertices_.empty() || inspectionFold_) {
        const auto project = [this](const auto& points) {
            QPolygonF polygon;
            for (const auto& p : points)
                if (const auto view = mapping_.Project(p)) polygon << QPointF(view->x,view->y);
            return polygon;
        };
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(242,73,63,145));
        for (const auto& triangle : models_.front().triangles)
            if (std::ranges::find(inspectionFaces_,triangle.faceIndex) != inspectionFaces_.end())
                painter.drawPolygon(project(triangle.points));
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(QColor(255,74,62),3));
        for (const auto& line : inspectionEdges_) painter.drawPolyline(project(line));
        for (const auto& vertex : inspectionVertices_)
            if (const auto p = mapping_.Project(vertex)) painter.drawEllipse(QPointF(p->x,p->y),5,5);
        painter.setPen(QPen(QColor(255,179,54),3));
        if (inspectionFold_)
            if (const auto p = mapping_.Project(*inspectionFold_)) painter.drawEllipse(QPointF(p->x,p->y),7,7);
    }
    painter.setPen(QPen(QColor(217,230,235),1));painter.setBrush(Qt::NoBrush);
    for(const auto& model:models_)for(const auto& point:model.edges)
        if(point.size()==1)if(const auto screen=mapping_.Project(point.front()))
            painter.drawEllipse(QPointF(screen->x,screen->y),3,3);
}
void V2OutputPreview::mousePressEvent(QMouseEvent* event){last_=event->position();}
void V2OutputPreview::mouseMoveEvent(QMouseEvent* event){const auto delta=event->position()-last_;last_=event->position();
    if(event->buttons()&Qt::MiddleButton)pan_+=delta;
    else if(event->buttons()&(Qt::LeftButton|Qt::RightButton)){yaw_-=delta.x()*0.01;pitch_=std::clamp(pitch_+delta.y()*0.01,-1.55,1.55);}update();}
void V2OutputPreview::wheelEvent(QWheelEvent* event){zoom_=std::clamp(zoom_*std::pow(1.15,event->angleDelta().y()/120.0),0.1,50.0);update();}
