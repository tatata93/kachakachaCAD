#include "kachakacha/view/SurfaceRaster.h"
#include "kachakacha/view/ShapeShading.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace kachakacha::v2::view {
SurfaceRaster::SurfaceRaster(int width, int height)
    : width_(std::max(0, width)), height_(std::max(0, height)),
      pixels_(static_cast<std::size_t>(width_) * height_, 0),
      depths_(pixels_.size(), std::numeric_limits<double>::infinity()) {}

void SurfaceRaster::DrawEdge(const std::vector<geometry::Vector3>& points,
    const geometry::ScreenMapping& mapping, std::uint32_t rgb, int radius)
{
    if (width_ == 0 || height_ == 0) return;
    const auto& m = mapping.matrix;
    const auto depth = [&m](const geometry::Vector3& p) {
        return (m[8]*p.x+m[9]*p.y+m[10]*p.z+m[11])
            / (m[12]*p.x+m[13]*p.y+m[14]*p.z+m[15]);
    };
    for (std::size_t i = 1; i < points.size(); ++i) {
        const auto a = mapping.Project(points[i-1]), b = mapping.Project(points[i]);
        if (!a || !b) continue;
        const double za = depth(points[i-1]), zb = depth(points[i]);
        if (!std::isfinite(za+zb)) continue;
        const double dx = b->x-a->x, dy = b->y-a->y;
        double low = 0, high = 1;
        const auto clip = [&](double origin, double delta, double limit) {
            if (std::abs(delta) < 1e-12) return origin >= 0 && origin < limit;
            const double t0 = -origin/delta, t1 = (limit-1-origin)/delta;
            low = std::max(low, std::min(t0,t1));
            high = std::min(high, std::max(t0,t1));
            return low <= high;
        };
        if (!clip(a->x,dx,width_) || !clip(a->y,dy,height_)) continue;
        const int steps = std::max(1, static_cast<int>(std::ceil(std::max(std::abs(dx),std::abs(dy))*(high-low))));
        const double bias = 1e-7 + std::abs(zb-za)/std::max(1.0,std::max(std::abs(dx),std::abs(dy)))*1.5;
        for (int step = 0; step <= steps; ++step) {
            const double t = low+(high-low)*step/steps;
            const int x = static_cast<int>(std::round(a->x+dx*t));
            const int y = static_cast<int>(std::round(a->y+dy*t));
            for (int oy = -radius; oy <= radius; ++oy) for (int ox = -radius; ox <= radius; ++ox) {
                if (x+ox < 0 || x+ox >= width_ || y+oy < 0 || y+oy >= height_) continue;
                const auto index = static_cast<std::size_t>(y+oy)*width_+x+ox;
                if (za+(zb-za)*t <= depths_[index]+bias) pixels_[index] = 0xff000000u | rgb;
            }
        }
    }
}

void SurfaceRaster::Draw(const modeling::MeshTriangle& triangle, const geometry::ScreenMapping& mapping,
    const geometry::Vector3& forward, bool closed, std::uint32_t rgb)
{
    if (triangle.normal == geometry::Vector3{} || (closed && BackFacing(triangle, forward))) { return; }
    std::array<Vertex, 3> vertices{};
    const auto& m = mapping.matrix;
    for (std::size_t at = 0; at < 3; ++at) {
        const auto& p = triangle.points[at];
        const auto screen = mapping.Project(p);
        if (!screen.has_value()) { return; }
        const double w = m[12]*p.x + m[13]*p.y + m[14]*p.z + m[15];
        if (std::abs(w) < 1e-12) { return; }
        auto normal = triangle.vertexNormals[at];
        if (normal == geometry::Vector3{}) { normal = triangle.normal; }
        vertices[at] = {screen->x, screen->y, (m[8]*p.x + m[9]*p.y + m[10]*p.z + m[11])/w, 1/w, normal};
        if (!std::isfinite(vertices[at].x + vertices[at].y + vertices[at].z)) { return; }
    }
    Paint(vertices, rgb);
}

void SurfaceRaster::Paint(const std::array<Vertex, 3>& v, std::uint32_t rgb)
{
    if (width_ == 0 || height_ == 0) { return; }
    const double determinant = (v[1].y-v[2].y)*(v[0].x-v[2].x) + (v[2].x-v[1].x)*(v[0].y-v[2].y);
    if (!std::isfinite(determinant) || std::abs(determinant) < 1e-10) { return; }
    const int x0 = static_cast<int>(std::clamp(std::floor(std::min({v[0].x,v[1].x,v[2].x})), 0.0, double(width_-1)));
    const int x1 = static_cast<int>(std::clamp(std::ceil(std::max({v[0].x,v[1].x,v[2].x})), 0.0, double(width_-1)));
    const int y0 = static_cast<int>(std::clamp(std::floor(std::min({v[0].y,v[1].y,v[2].y})), 0.0, double(height_-1)));
    const int y1 = static_cast<int>(std::clamp(std::ceil(std::max({v[0].y,v[1].y,v[2].y})), 0.0, double(height_-1)));
    const auto light = StandardLightDirection();
    const auto colorOf = [&](const geometry::Vector3& normal) {
        const double shade = .45 + .55*LambertShade(normal, light);
        const auto channel = [&](int shift) {
            return static_cast<std::uint32_t>(std::clamp(double((rgb >> shift)&255)*shade, 0.0, 255.0)) << shift;
        };
        return 0xff000000u | channel(16) | channel(8) | channel(0);
    };
    // 正射影の平らな端面では補間しても同じ法線。最初に見える画素で一度だけ評価する。
    // 曲面の頂点法線と透視補間は、従来どおり各画素で評価する。
    const bool flat = v[0].inverseW == 1.0 && v[1].inverseW == 1.0 && v[2].inverseW == 1.0
        && v[0].normal == v[1].normal && v[0].normal == v[2].normal;
    std::uint32_t flatColor = 0;
    // In a long diagonal strip the bounding box can cover most of the window.
    // On any row a and b are monotone in x. Use the steeper of the two to
    // estimate a narrow span, then verify each skipped side at its nearest
    // pixel with the original expression. Keep the full span on uncertainty.
    constexpr double epsilon = 1e-9;
    const bool useA = std::abs(v[1].y-v[2].y) >= std::abs(v[2].y-v[0].y);
    const double dx = useA ? v[1].y-v[2].y : v[2].y-v[0].y;
    const double dy = useA ? v[2].x-v[1].x : v[0].x-v[2].x;
    const bool narrow = x1-x0 >= 32 && std::abs(determinant) < .5*(x1-x0)*std::abs(dx);
    const double span = narrow ? determinant/dx : 0.;
    for (int y = y0; y <= y1; ++y) {
        int first = x0, last = x1;
        if (narrow) {
            const double offset = dy*(y+.5-v[2].y);
            const double zero = v[2].x-.5-offset/dx;
            if (std::isfinite(zero) && std::isfinite(span)) {
                const int lo = static_cast<int>(std::clamp(std::floor(zero+std::min(span,0.)),
                    double(x0), double(x1)));
                const int hi = static_cast<int>(std::clamp(std::ceil(zero+std::max(span,0.)),
                    double(x0), double(x1)));
                // Accepted a,b are >= -epsilon and, since c = 1-a-b, at most
                // 1+2*epsilon up to rounding. Leave an extra epsilon above.
                const auto outside = [&](int x, bool below) {
                    const double t = (dx*(x+.5-v[2].x)+offset)/determinant;
                    return below ? t < -epsilon : t > 1+3*epsilon;
                };
                if (lo > x0 && outside(lo-1, span > 0)) first = lo;
                if (hi < x1 && outside(hi+1, span < 0)) last = hi;
            }
        }
        for (int x = first; x <= last; ++x) {
            const double a = ((v[1].y-v[2].y)*(x+.5-v[2].x)+(v[2].x-v[1].x)*(y+.5-v[2].y))/determinant;
            const double b = ((v[2].y-v[0].y)*(x+.5-v[2].x)+(v[0].x-v[2].x)*(y+.5-v[2].y))/determinant;
            const double c = 1-a-b;
            if (a < -epsilon || b < -epsilon || c < -epsilon) { continue; }
            const auto index = static_cast<std::size_t>(y)*width_+x;
            const double depth = a*v[0].z + b*v[1].z + c*v[2].z;
            if (depth >= depths_[index]) { continue; }
            if (flat) {
                if (!flatColor) flatColor = colorOf(v[0].normal);
                pixels_[index] = flatColor;
            } else {
                pixels_[index] = colorOf(v[0].normal*(a*v[0].inverseW)
                    + v[1].normal*(b*v[1].inverseW) + v[2].normal*(c*v[2].inverseW));
            }
            depths_[index] = depth;
        }
    }
}
}
