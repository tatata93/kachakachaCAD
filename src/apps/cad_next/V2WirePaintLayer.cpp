#include "V2WirePaintLayer.h"
#include "V2Viewport.h"
#include <QImage>
#include <QPaintDevice>
#include <QPaintEngine>
#include <QPainter>
#include <QPointF>
#include <QSize>
#include <QTransform>
#include <QWidget>
#include <QElapsedTimer>
#include <cstdio>
#include <cmath>

namespace {
class WireLayer final : public QWidget {
public:
    explicit WireLayer(V2Viewport& view,const char* name):QWidget(&view) {setObjectName(name);hide();}
    std::vector<V2WireStroke> strokes;
    QImage image;
    QPainter::RenderHints hints;
};
void PaintStrokes(QPainter& painter,const std::vector<V2WireStroke>& strokes) {
    painter.setBrush(Qt::NoBrush);
    for(const auto& stroke:strokes) {painter.setPen(stroke.pen);painter.drawPath(stroke.path);}
}
}
void V2PaintWireLayer(const V2Viewport& view,QPainter& painter,std::vector<V2WireStroke> strokes,const char* cacheName) {
    QElapsedTimer timing;timing.start();
    const auto strokeCount=strokes.size();
    painter.save();
    auto& owner=const_cast<V2Viewport&>(view);
    // A scaled export painter needs its original vector strokes, not an enlarged screen image.
    const auto transform=painter.worldTransform();
    const bool gpu=painter.paintEngine()->type()==QPaintEngine::OpenGL2;
    // Keep camera frames on their existing GPU paint device. Rebuilding a CPU
    // image here defeats native presentation even when surfaces use the GPU.
    if(gpu
        || view.property("wireLayerCacheDisabled").toBool() || transform.m11()!=1 || transform.m22()!=1
        || transform.m12()!=0 || transform.m21()!=0) {
        PaintStrokes(painter,strokes);painter.restore();
        if(gpu)owner.setProperty("wireLayerGpuFrames",owner.property("wireLayerGpuFrames").toULongLong()+1);
        if(qEnvironmentVariableIsSet("KACHACAD_TRACE_RENDER"))std::fprintf(stderr,"wire ink ms %.3f direct %d strokes %zu\n",timing.nsecsElapsed()/1e6,1,strokes.size());
        return;
    }
    auto* layer=static_cast<WireLayer*>(view.findChild<QWidget*>(cacheName,Qt::FindDirectChildrenOnly));
    if(!layer)layer=new WireLayer(owner,cacheName);
    const double dpr=painter.device()->devicePixelRatioF();
    const QSize size(int(std::ceil(view.width()*dpr)),int(std::ceil(view.height()*dpr)));
    // Exact path, pen and order equality also covers hover, selection, hidden entities,
    // roles, theme, clipping, source replacement and camera projection without stale-state heuristics.
    if(layer->image.size()!=size || layer->image.devicePixelRatio()!=dpr
        || layer->hints!=painter.renderHints() || layer->strokes!=strokes) {
        layer->image=QImage(size,QImage::Format_ARGB32_Premultiplied);layer->image.setDevicePixelRatio(dpr);
        layer->image.fill(Qt::transparent);layer->hints=painter.renderHints();
        QPainter drawing(&layer->image);drawing.setRenderHints(layer->hints);PaintStrokes(drawing,strokes);drawing.end();
        layer->strokes=std::move(strokes);
        owner.setProperty("wireLayerBuilds",owner.property("wireLayerBuilds").toULongLong()+1);
    }
    painter.drawImage(QPointF(0,0),layer->image);painter.restore();
    if(qEnvironmentVariableIsSet("KACHACAD_TRACE_RENDER"))std::fprintf(stderr,"wire ink ms %.3f direct %d strokes %zu\n",timing.nsecsElapsed()/1e6,0,strokeCount);
}
