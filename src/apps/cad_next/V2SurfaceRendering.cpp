#include "V2Viewport.h"
#include "V2RenderSelection.h"
#include "V2RenderLayers.h"
#include "kachakacha/view/SurfaceRaster.h"
#include <QImage>
#include <QColor>
#include <QPainter>
#include <QRect>
#include <QPoint>
#include <algorithm>
#include <bit>

void V2Viewport::DrawSmoothShapes(QPainter& painter) const
{
    if (DrawGpuShapes(painter)) return;
    using namespace kachakacha::v2;
    const auto& selection=V2RenderSelectionOf(*this);
    // Exact display-state key, no geometry hash and no cursor position. A cursor
    // move inside the same face must not rerasterize an unchanged CAD/image layer.
    std::vector<std::uint64_t> key={shapeViewRevision_,imageViewRevision_,analysisViewRevision_,
        std::uint64_t(width()),std::uint64_t(height()),std::uint64_t(display_.shapesVisible),
        palette_.background.rgba(),SemanticColor(app::SemanticState::Selected).rgba(),
        SemanticColor(app::SemanticState::Hover).rgba()};
    for(double value:mapping_.matrix)key.push_back(std::bit_cast<std::uint64_t>(value));
    const auto forward = view::ForwardOf(orientation_);
    for(double value:{forward.x,forward.y,forward.z})key.push_back(std::bit_cast<std::uint64_t>(value));
    for(const auto& shape:shapeViews_) {
        key.push_back(EntityShown(shape.entityId));key.push_back(selection.Entity(shape.entityId));
        key.push_back(shape.entityId==hoveredEntityId_);
        for(const auto& piece:roleShapePieces_[&shape-shapeViews_.data()]) {
            const auto color=FaceRoleColorOf(shape.entityId,piece.faceIndex);
            key.push_back((color ? std::uint64_t(color->rgba()) : 0)
                | (std::uint64_t(FaceOutlineOnly(shape.entityId, piece.faceIndex)) << 32));
        }
    }
    for(const auto& image:imageViews_)key.push_back(EntityShown(image.entityId));
    if(key==smoothRasterKey_&&!smoothRaster_.isNull()) {
        painter.drawImage(QPoint(0,0),smoothRaster_);return;
    }
    ++interactionMetrics_.rasterizations;
    view::SurfaceRaster raster(width(), height());
    if (display_.shapesVisible) for (const auto& shape : shapeViews_) {
        if(!EntityShown(shape.entityId))continue;
        const auto* analysis = AnalysisFor(shape.entityId);
        if (analysis != nullptr && analysis->Painted() && app::AnalysisPaintsSurface(analysis->mode)) { continue; }
        const bool selected = !shape.entityId.IsNil() && selection.Entity(shape.entityId);
        const std::uint32_t color = shape.surface ? (selected ? 0xb0d2e8 : 0x91bed9)
            : (selected ? 0xc8d4df : 0xb2bcc7);
        for (const auto& triangle : shape.mesh.triangles) {
            if (!faceRoleOutlines_.empty() && FaceOutlineOnly(shape.entityId, triangle.faceIndex)) continue;
            const auto role = FaceRoleColorOf(shape.entityId, triangle.faceIndex);
            raster.Draw(triangle, mapping_, forward, shape.mesh.closed, role ? role->rgb() & 0xffffffu : color);
        }
    }
    struct Layer { const modeling::ImageTriangle* triangle; const view::RasterImage* image; double depth; };
    std::vector<Layer> layers;
    for (const auto& image : imageViews_) if(EntityShown(image.entityId)) for (const auto& triangle : image.triangles) {
        const auto center=(triangle.mesh.points[0]+triangle.mesh.points[1]+triangle.mesh.points[2])*(1.0/3);
        layers.push_back({&triangle,&image.image,geometry::Dot(center,forward)});
    }
    std::stable_sort(layers.begin(),layers.end(),[](const auto& a,const auto& b){return a.depth>b.depth;});
    for(const auto& layer:layers)raster.DrawImage(*layer.triangle,mapping_,*layer.image);
    if (display_.shapesVisible) for (const auto& shape : shapeViews_) {
        if (!EntityShown(shape.entityId)) continue;
        const bool selected = selection.Entity(shape.entityId);
        const bool hovered = shape.entityId == hoveredEntityId_;
        QColor edge = palette_.background.red() > 160 ? QColor(0x36,0x52,0x66) : QColor(0xc9,0xdf,0xeb);
        if (selected) edge = SemanticColor(app::SemanticState::Selected).darker(125);
        else if (hovered) edge = SemanticColor(app::SemanticState::Hover);
        for (const auto& line : shape.mesh.edges) {
            raster.DrawEdge(line, mapping_, edge.rgb() & 0xffffffu, selected || hovered ? 1 : 0);
        }
    }
    QImage image(width(), height(), QImage::Format_ARGB32);
    if (image.isNull()) { return; }
    for (int y = 0; y < height(); ++y) {
        const auto start = raster.Pixels().begin() + static_cast<std::size_t>(y)*width();
        std::copy_n(start, width(), reinterpret_cast<std::uint32_t*>(image.scanLine(y)));
    }
    painter.drawImage(QRect(0, 0, width(), height()), image);
    smoothRaster_=std::move(image);smoothRasterKey_=std::move(key);
}

bool V2Viewport::DrawGpuShapes(QPainter& painter) const
{
    // Painted analysis retains the software compositor. Images share shape depth
    // on the GPU; their original pixels/triangles are uploaded only after changes.
    const auto layers=V2RenderLayersOf(*this,analysisViews_);
    if(layers.analysis)return false;
    if(!layers.shapes&&!layers.images)return true;
    std::vector<const V2ImageView*> images;
    images.reserve(imageViews_.size());
    for(const auto& image:imageViews_)if(EntityShown(image.entityId)&&image.image.opacity>0
        &&!image.image.pixels.empty()&&!image.triangles.empty())images.push_back(&image);
    std::vector<V2GpuRenderer::Item> items;
    items.reserve(shapeViews_.size());
    const auto& selection=V2RenderSelectionOf(*this);
    for(const auto& shape:shapeViews_) {
        const bool selected=selection.Entity(shape.entityId);
        const bool hovered=shape.entityId==hoveredEntityId_;
        QColor edge=palette_.background.red()>160?QColor(0x36,0x52,0x66):QColor(0xc9,0xdf,0xeb);
        if(selected)edge=SemanticColor(kachakacha::v2::app::SemanticState::Selected).darker(125);
        else if(hovered)edge=SemanticColor(kachakacha::v2::app::SemanticState::Hover);
        const unsigned fill=shape.surface?(selected?0xb0d2e8:0x91bed9):(selected?0xc8d4df:0xb2bcc7);
        for (const auto& piece : roleShapePieces_[&shape-shapeViews_.data()]) {
            const auto color=FaceRoleColorOf(shape.entityId,piece.faceIndex);
            items.push_back({&piece.mesh,color ? color->rgb()&0xffffffu : fill,
                edge.rgb()&0xffffffu,display_.shapesVisible&&EntityShown(shape.entityId),selected||hovered,
                !FaceOutlineOnly(shape.entityId, piece.faceIndex)});
        }
    }
    const bool native=gpuRenderer_.PaintingFrame();
    if(native)painter.beginNativePainting();
    const auto image=gpuRenderer_.Render(items,shapeViewRevision_,mapping_,
        kachakacha::v2::view::ForwardOf(orientation_),width(),height(),images,imageViewRevision_);
    if(native){painter.endNativePainting();return gpuRenderer_.RenderSucceeded();}
    if(image.isNull())return false;
    painter.drawImage(QRect(0,0,width(),height()),image);return true;
}
