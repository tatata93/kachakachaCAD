#pragma once
#include <QPainterPath>
#include <QPen>
#include <vector>
class QPainter;
class V2Viewport;
struct V2WireStroke {
    QPainterPath path;
    QPen pen;
    bool operator==(const V2WireStroke&) const = default;
};
// Reuse only an identical sequence of display strokes. Editing and picking use source curves.
void V2PaintWireLayer(const V2Viewport& view,QPainter& painter,
    std::vector<V2WireStroke> strokes,const char* cacheName="wirePaintLayer");
