#pragma once
#include "kachakacha/geometry/CurveSegment.h"
#include <QPainterPath>
#include <functional>
#include <cstdint>
#include <utility>
#include <vector>
class V2Viewport;
class V2WireOcclusionCache;
bool V2WireThroughEnabled(const V2Viewport& view);
void V2SetWireThrough(V2Viewport& view, bool enabled);
using V2WireIntervals = std::vector<std::pair<double,double>>;
// Prepare visibility once per paint, not once per wire. Paths are display-only
// and expire with the camera, visible occluders or document revision.
class V2WireOcclusionFrame {
public:
    V2WireOcclusionFrame(const V2Viewport& view, std::uint64_t documentRevision);
    ~V2WireOcclusionFrame();
    V2WireOcclusionFrame(const V2WireOcclusionFrame&)=delete;
    V2WireOcclusionFrame& operator=(const V2WireOcclusionFrame&)=delete;
    using AppendCurve=std::function<void(QPainterPath&,const kachakacha::v2::geometry::CurveSegment&)>;
    QPainterPath Path(const kachakacha::v2::geometry::CurveSegment& curve,
        const AppendCurve& appendCurve);
private:
    const V2Viewport& view_;
    V2WireOcclusionCache& cache_;
};
// Display intervals only. Source curves, selection, snapping and output stay exact.
V2WireIntervals V2VisibleWireIntervals(const V2Viewport& view,
    const kachakacha::v2::geometry::CurveSegment& curve);
