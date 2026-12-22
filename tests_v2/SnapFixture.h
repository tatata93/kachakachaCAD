#pragma once
// スナップ(v1-drawing-parity.md §4)。V1の8種すべてと、仕様から漏れていた2種。
// 「グリッドが端点を奪わない」「画面だけの交差へ吸着しない」がここの肝。
#include "kachakacha/base/TestHarness.h"
#include "kachakacha/geometry/CurveIntersection.h"
#include "kachakacha/geometry/CurveSampling.h"
#include "kachakacha/geometry/ScreenMapping.h"
#include "kachakacha/modeling/SnapEngine.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

using kachakacha::v2::base::DeterministicIdGenerator;
using kachakacha::v2::geometry::kCurveScreenApproachTolerancePx;
using kachakacha::v2::base::EntityId;
using kachakacha::v2::base::IdKind;
using kachakacha::v2::base::SegmentId;
using kachakacha::v2::geometry::ApproachToCurveOnScreen;
using kachakacha::v2::geometry::CurveLiesInPlane;
using kachakacha::v2::geometry::CurveSegment;
using kachakacha::v2::geometry::ExtensionPoint;
using kachakacha::v2::geometry::GeometryTolerance;
using kachakacha::v2::geometry::IntersectCurves;
using kachakacha::v2::geometry::MakeOrthographicMapping;
using kachakacha::v2::geometry::MakePerspectiveMapping;
using kachakacha::v2::geometry::PerpendicularFeet;
using kachakacha::v2::geometry::QuadrantPoints;
using kachakacha::v2::geometry::ScreenDistance;
using kachakacha::v2::geometry::ScreenMapping;
using kachakacha::v2::geometry::ScreenPoint;
using kachakacha::v2::geometry::TangentPoints;
using kachakacha::v2::geometry::Vector3;
using kachakacha::v2::modeling::ChooseSnap;
using kachakacha::v2::modeling::CollectSnapCandidates;
using kachakacha::v2::modeling::SnapCandidate;
using kachakacha::v2::modeling::SnapCurve;
using kachakacha::v2::modeling::SnapDrawingPoint;
using kachakacha::v2::modeling::SnapHysteresis;
using kachakacha::v2::modeling::SnapKind;
using kachakacha::v2::modeling::SnapKindLabelJa;
using kachakacha::v2::modeling::SnapPriorityRank;
using kachakacha::v2::modeling::SnapScene;
using kachakacha::v2::modeling::SnapSettings;
using kachakacha::v2::test::Require;
using kachakacha::v2::test::RequireEqual;
using kachakacha::v2::test::RequireNear;

namespace {

void RequireCount(std::size_t actual, std::size_t expected, const std::string& why)
{
    RequireEqual(std::to_string(actual), std::to_string(expected), why);
}

[[nodiscard]] GeometryTolerance Tolerance()
{
    GeometryTolerance tolerance;
    tolerance.modelLinearMm = 1.0e-6;
    tolerance.interactiveJoinMm = 0.01;
    return tolerance;
}

//! 真上から見た平行投影。1mm = 10px。画面は 1000x1000。
[[nodiscard]] ScreenMapping TopView()
{
    return MakeOrthographicMapping({50.0, 50.0, 0.0}, {0.0, 0.0, -1.0}, {0.0, 1.0, 0.0},
        100.0, 1000.0, 1000.0);
}

[[nodiscard]] CurveSegment Line(Vector3 a, Vector3 b)
{
    const auto made = CurveSegment::MakeLine(a, b);
    Require(made.HasValue(), "直線が作れること");
    return made.Value();
}

struct SceneBuilder {
    DeterministicIdGenerator ids{21};
    SnapScene scene;

    void AddLine(Vector3 a, Vector3 b)
    {
        scene.curves.push_back(SnapCurve{ids.NextTyped<IdKind::Entity>(),
            ids.NextTyped<IdKind::Segment>(), Line(a, b), false});
    }
    void AddCircle(Vector3 center, double radius)
    {
        const auto made =
            CurveSegment::MakeCircle(center, {0.0, 0.0, 1.0}, {1.0, 0.0, 0.0}, radius);
        Require(made.HasValue(), "円が作れること");
        scene.curves.push_back(SnapCurve{ids.NextTyped<IdKind::Entity>(),
            ids.NextTyped<IdKind::Segment>(), made.Value(), false});
    }
    void AddArc(Vector3 center, double radius, double start, double sweep)
    {
        const auto made = CurveSegment::MakeCircularArc(center, {0.0, 0.0, 1.0},
            {1.0, 0.0, 0.0}, radius, start, sweep);
        Require(made.HasValue(), "円弧が作れること");
        scene.curves.push_back(SnapCurve{ids.NextTyped<IdKind::Entity>(),
            ids.NextTyped<IdKind::Segment>(), made.Value(), false});
    }
    void AddPoint(Vector3 position)
    {
        scene.points.push_back(
            SnapDrawingPoint{ids.NextTyped<IdKind::Entity>(), position});
    }
    void EnablePlane()
    {
        scene.workPlane.active = true;
        scene.workPlane.origin = {0.0, 0.0, 0.0};
        scene.workPlane.normal = {0.0, 0.0, 1.0};
    }
    void EnableGrid(double spacing, int subdivision)
    {
        scene.grid.visible = true;
        scene.grid.majorSpacingMm = spacing;
        scene.grid.subdivision = subdivision;
        scene.grid.uDirection = {1.0, 0.0, 0.0};
        scene.grid.vDirection = {0.0, 1.0, 0.0};
    }
};

//! 世界座標を画面座標へ写す。試験でポインタ位置を作るのに使う。
[[nodiscard]] ScreenPoint At(const ScreenMapping& mapping, Vector3 world)
{
    const auto projected = mapping.Project(world);
    Require(projected.has_value(), "画面へ写せること");
    return *projected;
}

[[nodiscard]] bool HasKind(const std::vector<SnapCandidate>& candidates, SnapKind kind)
{
    return std::any_of(candidates.begin(), candidates.end(),
        [&](const SnapCandidate& candidate) { return candidate.kind == kind; });
}

} // namespace
