//! 表示範囲のフィットと視点操作板の回避。
#include "V2Viewport.h"

#include "kachakacha/app/Selection.h"
#include "kachakacha/geometry/CurveSampling.h"
#include "kachakacha/view/ViewOrientation.h"

#include <QRectF>

#include <algorithm>
#include <cmath>
#include <vector>

using kachakacha::v2::geometry::Vector3;

namespace {

// 選択にフィットした直後に端点を押せるようにする。操作板の当たり判定は変えない。
void KeepFitPointsClearOfNavigator(const V2Viewport& view, const std::vector<Vector3>& points,
    double horizontal, double vertical, Vector3& center, double& visibleWidth)
{
    if (points.empty() || view.width() <= 0 || view.height() <= 0) return;
    const auto nav = view.ViewGadgets();
    if (nav.gadgets.empty()) return;
    constexpr double margin = 10.0; // 端点を拾う余白（論理ピクセル）
    const double w = view.width(), h = view.height();
    const QRectF covered = QRectF(nav.xPx, nav.yPx, nav.widthPx, nav.heightPx)
        .adjusted(-margin, -margin, margin, margin);
    const auto right = kachakacha::v2::view::RightOf(view.Orientation());
    const auto up = kachakacha::v2::view::UpOf(view.Orientation());
    const double pxPerMm = w / visibleWidth;
    const auto obscured = [&](const Vector3& p) {
        return covered.contains(w * .5 + Dot(p - center, right) * pxPerMm,
            h * .5 - Dot(p - center, up) * pxPerMm);
    };
    if (std::none_of(points.begin(), points.end(), obscured)) return;

    // 操作板の左か下に収める。倍率を保てる方、同じなら画面移動が短い方を選ぶ。
    const double roomLeft = covered.left() - margin;
    const double roomBelow = h - covered.bottom() - margin;
    if (std::max(roomLeft, roomBelow) <= 0.) return;
    const auto fit = [pxPerMm](double room, double extent) {
        if (room <= 0.) return 0.;
        return extent > 0. ? std::min(pxPerMm, room / extent) : pxPerMm;
    };
    const double leftScale = fit(roomLeft, horizontal);
    const double lowerScale = fit(roomBelow, vertical);
    const double scale = std::max(leftScale, lowerScale);
    const double dx = std::max(0., (w + horizontal * scale) * .5 - covered.left());
    const double dy = std::max(0., covered.bottom() - (h - vertical * scale) * .5);
    const bool moveLeft = leftScale > lowerScale || (leftScale == lowerScale && dx < dy);
    center = center + (moveLeft ? right * (dx / scale) : up * (dy / scale));
    visibleWidth = w / scale;
}

} // namespace

void V2Viewport::FitToDocument(bool selectedOnly)
{
    const auto& scene = session_->Scene();
    const auto shown=[&](auto id){return EntityShown(id)&&(!selectedOnly||kachakacha::v2::app::IsSelected(selection_,id));};
    bool any = false;
    Vector3 minimum{};
    Vector3 maximum{};
    std::vector<Vector3> fitPoints;
    const auto include = [&](const Vector3& point) {
        if (!any) {
            minimum = point;
            maximum = point;
            any = true;
            return;
        }
        minimum.x = std::min(minimum.x, point.x);
        minimum.y = std::min(minimum.y, point.y);
        minimum.z = std::min(minimum.z, point.z);
        maximum.x = std::max(maximum.x, point.x);
        maximum.y = std::max(maximum.y, point.y);
        maximum.z = std::max(maximum.z, point.z);
    };
    for (const auto& curve : scene.curves) {
        if(!shown(curve.entityId))continue;
        if (selectedOnly) {
            fitPoints.push_back(curve.segment.StartPoint());
            fitPoints.push_back(curve.segment.EndPoint());
        }
        for (const Vector3& point :
            kachakacha::v2::geometry::SampleChain({curve.segment}, 0.05)) {
            include(point);
        }
    }
    for (const auto& point : scene.points) {
        if (!shown(point.entityId)) continue;
        include(point.position);
        if (selectedOnly) fitPoints.push_back(point.position);
    }
    for (const auto& image : imageViews_) if(shown(image.entityId)) for (const auto& triangle : image.triangles)
        for (const auto& point : triangle.mesh.points) include(point);
    for(const auto& shape:shapeViews_) if(shown(shape.entityId)) for(const auto& triangle:shape.mesh.triangles)
        for(const auto& point:triangle.points) include(point);
    // A manufacturing model is drawn by fold preview rather than ShapeViews.
    // Include that actual pose when fitting an unfolded or partly assembled sheet.
    for(std::size_t rail=0;rail<foldPreview_.size();++rail){
        const auto band=rail/2;
        if(!FoldBandShown(band,selectedOnly))continue;
        for(const auto& point:foldPreview_[rail])include(point);
    }
    if(!any&&selectedOnly)return;
    if (!any) {
        center_ = Vector3{};
        visibleWidthMm_ = 200.0;
    } else {
        center_ = (minimum + maximum) * 0.5;
        const Vector3 span = maximum - minimum;
        const auto extent=[&](const Vector3& axis){return std::abs(axis.x)*span.x
            +std::abs(axis.y)*span.y+std::abs(axis.z)*span.z;};
        const double horizontal=extent(kachakacha::v2::view::RightOf(orientation_));
        const double vertical=extent(kachakacha::v2::view::UpOf(orientation_));
        const double aspect=static_cast<double>(std::max(1,width()))/std::max(1,height());
        visibleWidthMm_=std::max({horizontal,vertical*aspect,1.0})*1.2;
        if (selectedOnly) KeepFitPointsClearOfNavigator(*this, fitPoints, horizontal, vertical,
            center_, visibleWidthMm_);
    }
    RebuildMapping();
    update();
}
