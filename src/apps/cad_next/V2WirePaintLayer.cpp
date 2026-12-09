#include "V2WirePaintLayer.h"
#include "V2Viewport.h"
#include <QImage>
#include <QPaintDevice>
#include <QPaintEngine>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPointF>
#include <QRectF>
#include <QSize>
#include <QTransform>
#include <QWidget>
#include <QElapsedTimer>
#include <algorithm>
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
std::size_t PaintStrokes(QPainter& painter,const std::vector<V2WireStroke>& strokes,
    QRectF viewport={},bool batchOpaque=false) {
    painter.setBrush(Qt::NoBrush);
    std::size_t submitted=0;
    QPainterPath pending;
    QPen pendingPen;
    const auto flush=[&] {
        if(pending.isEmpty())return;
        painter.setPen(pendingPen);
        painter.drawPath(pending);
        pending.clear();
        ++submitted;
    };
    for(const auto& stroke:strokes) {
        if(!viewport.isEmpty()) {
            const auto bounds=stroke.path.controlPointRect();
            const double width=std::max(1.,stroke.pen.widthF());
            // Include square caps, miter joins and the antialias fringe.
            const double padding=width*(1+stroke.pen.miterLimit())+2;
            if(bounds.right()+padding<viewport.left()||bounds.left()-padding>viewport.right()
                ||bounds.bottom()+padding<viewport.top()||bounds.top()-padding>viewport.bottom())
                continue;
        }
        if(batchOpaque&&stroke.pen.style()==Qt::SolidLine&&stroke.pen.brush().style()==Qt::SolidPattern
            &&stroke.pen.color().alpha()==255) {
            if(stroke.pen!=pendingPen||pending.elementCount()>=2048)flush();
            pendingPen=stroke.pen;
            pending.addPath(stroke.path);
        } else {
            flush();
            painter.setPen(stroke.pen);
            painter.drawPath(stroke.path);
            ++submitted;
        }
    }
    flush();
    return submitted;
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
        const bool optimized=gpu&&!view.property("wireLayerCacheDisabled").toBool();
        const QRectF viewport=optimized&&transform.isIdentity()&&painter.window()==view.rect()
            &&painter.viewport()==painter.window()
            ?QRectF(view.rect()):QRectF();
        const bool batchOpaque=!viewport.isEmpty()&&painter.opacity()==1.
            &&painter.compositionMode()==QPainter::CompositionMode_SourceOver;
        const auto submitted=PaintStrokes(painter,strokes,viewport,batchOpaque);painter.restore();
        if(gpu)owner.setProperty("wireLayerGpuFrames",owner.property("wireLayerGpuFrames").toULongLong()+1);
        if(qEnvironmentVariableIsSet("KACHACAD_TRACE_RENDER"))std::fprintf(stderr,"wire ink ms %.3f direct %d strokes %zu submitted %zu\n",timing.nsecsElapsed()/1e6,1,strokes.size(),submitted);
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
