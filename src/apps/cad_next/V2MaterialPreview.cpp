#include "V2MaterialPreview.h"
#include "kachakacha/view/SurfaceRaster.h"
#include <QImage>
#include <QPainter>
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace v2preview {
namespace {
using namespace kachakacha::v2;

struct Span {
    Point a, b;
    double low, high;
    Point At(double height) const {
        return a + (b - a) * ((height - low) / (high - low));
    }
};

struct Plane {
    Point origin, normal, horizontal;
    std::vector<Span> spans;
    std::vector<double> levels;
};

// Slice at the existing corners, with even/odd crossings inside each strip.
// No perspective projection here: the same triangles work as the view rotates.
void FillPlane(Plane& plane, Paths& faces)
{
    auto& levels = plane.levels;
    std::sort(levels.begin(), levels.end());
    levels.erase(std::unique(levels.begin(), levels.end()), levels.end());
    auto& spans = plane.spans;
    std::sort(spans.begin(), spans.end(), [](const Span& a, const Span& b) { return a.low < b.low; });
    std::size_t next = 0;
    std::vector<const Span*> active;
    for (std::size_t k = 1; k < levels.size(); ++k) {
        const double lo = levels[k - 1], hi = levels[k], mid = (lo + hi) * .5;
        std::erase_if(active, [lo](const Span* edge) { return edge->high <= lo; });
        while (next < spans.size() && spans[next].low <= lo) active.push_back(&spans[next++]);
        std::sort(active.begin(), active.end(), [&](const Span* a, const Span* b) {
            return geometry::Dot(a->At(mid) - plane.origin, plane.horizontal)
                < geometry::Dot(b->At(mid) - plane.origin, plane.horizontal);
        });
        for (std::size_t i = 1; i < active.size(); i += 2) {
            const auto a = active[i - 1]->At(lo), b = active[i]->At(lo);
            const auto c = active[i]->At(hi), d = active[i - 1]->At(hi);
            if (a != b) faces.push_back({a,b,c});
            if (c != d) faces.push_back({a,c,d});
        }
    }
}
} // namespace

void AppendCaps(const Paths& contours, Paths& faces)
{
    std::vector<Plane> planes;
    for (const auto& loop : contours) {
        if (loop.size() < 3) continue;
        const auto origin = loop.front();
        Point sum{};
        for (std::size_t i = 1; i < loop.size(); ++i)
            sum = sum + geometry::Cross(loop[i - 1] - origin, loop[i] - origin);
        const auto normal = geometry::Normalized(sum);
        if (normal == Point{}) continue;
        auto it = std::find_if(planes.begin(), planes.end(), [&](const Plane& plane) {
            return std::abs(geometry::Dot(origin - plane.origin, plane.normal)) < 1.e-7
                && std::abs(geometry::Dot(normal, plane.normal)) > 1. - 1.e-10;
        });
        if (it == planes.end()) {
            const auto x = geometry::Normalized(geometry::Cross(normal,
                std::abs(normal.z) < .9 ? Point{0, 0, 1} : Point{0, 1, 0}));
            planes.push_back({origin, normal, x, {}, {}});
            it = planes.end() - 1;
        }
        const auto y = geometry::Cross(it->normal, it->horizontal);
        auto a = loop.back();
        for (const auto& b : loop) {
            const double start = geometry::Dot(a - it->origin, y);
            const double end = geometry::Dot(b - it->origin, y);
            if (start < end) it->spans.push_back({a, b, start, end});
            if (start > end) it->spans.push_back({b, a, end, start});
            it->levels.push_back(end);
            a = b;
        }
    }
    for (auto& plane : planes) FillPlane(plane, faces);
}

void DrawMaterial(QPainter& painter, const geometry::ScreenMapping& mapping, Point forward,
    const Paths& edges, const Paths& faces, const modeling::ShapeMesh* smooth)
{
    const auto size = painter.viewport().size();
    if (size.isEmpty()) return;
    view::SurfaceRaster raster(size.width(), size.height());
    constexpr std::uint32_t material = 0x53cbd4;
    if (smooth) {
        for (const auto& t : smooth->triangles) raster.Draw(t, mapping, forward, false, material);
    } else {
        for (const auto& face : faces) {
            // Only triangles and the swept side quads arrive here.
            for (std::size_t i = 2; i < face.size(); ++i) {
                modeling::MeshTriangle t;
                t.points = {face[0], face[i-1], face[i]};
                t.normal = geometry::Normalized(geometry::Cross(face[i-1] - face[0], face[i] - face[0]));
                raster.Draw(t, mapping, forward, false, material);
            }
        }
    }
    // Clip the outlines against the same depth buffer, including the rear
    // cap and the far side of each hole. Leave picking on the original scene.
    for (const auto& edge : edges) raster.DrawEdge(edge, mapping, 0x602366);
    const QImage image(reinterpret_cast<const uchar*>(raster.Pixels().data()), size.width(),
        size.height(), QImage::Format_ARGB32);
    painter.drawImage(0, 0, image);
}
} // namespace v2preview
