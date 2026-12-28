#include "V2Viewport.h"
#include "V2RenderSelection.h"
#include "V2ProfileRegionSelection.h"
#include "V2DocumentTiming.h"

#include <QBrush>
#include <QByteArray>
#include <QDataStream>
#include <QColor>
#include <QIODevice>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPointF>
#include <QPolygonF>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <set>

using kachakacha::v2::app::ApplySelection;
using kachakacha::v2::app::IsSelected;
using kachakacha::v2::app::PickCandidate;
using kachakacha::v2::app::ProfileRegionEntityIds;
using kachakacha::v2::app::SelectionElementKind;
using kachakacha::v2::app::SelectionMode;
using kachakacha::v2::geometry::Dot;
using kachakacha::v2::geometry::ScreenPoint;

namespace {

double DistanceToSegment(const QPointF& point, const QPointF& first, const QPointF& second)
{
    const QPointF delta = second - first;
    const double lengthSquared = delta.x() * delta.x() + delta.y() * delta.y();
    if (lengthSquared <= 1.0e-12) {
        return std::hypot(point.x() - first.x(), point.y() - first.y());
    }
    const QPointF offset = point - first;
    const double parameter = std::clamp(
        (offset.x() * delta.x() + offset.y() * delta.y()) / lengthSquared, 0.0, 1.0);
    const QPointF closest = first + delta * parameter;
    return std::hypot(point.x() - closest.x(), point.y() - closest.y());
}

bool BoundaryNearScreen(const kachakacha::v2::app::ProfileBoundary& boundary,
    const kachakacha::v2::geometry::ScreenMapping& mapping, const QPointF& pointer,
    double tolerancePx)
{
    if (boundary.sampled.size() < 2) {
        return false;
    }
    for (std::size_t index = 0; index < boundary.sampled.size(); ++index) {
        const auto first = mapping.Project(boundary.sampled[index]);
        const auto second = mapping.Project(boundary.sampled[(index + 1)
            % boundary.sampled.size()]);
        if (first.has_value() && second.has_value()
            && DistanceToSegment(pointer, {first->x, first->y}, {second->x, second->y})
                <= tolerancePx) {
            return true;
        }
    }
    return false;
}

void AddBoundary(QPainterPath& path, const V2Viewport& viewport,
    const kachakacha::v2::app::ProfileBoundary& boundary)
{
    QPolygonF polygon;
    polygon.reserve(static_cast<int>(boundary.sampled.size()));
    for (const auto& point : boundary.sampled) {
        const auto screen = viewport.Mapping().Project(point);
        if (screen.has_value()) {
            polygon.push_back(QPointF(screen->x, screen->y));
        }
    }
    if (polygon.size() >= 3) {
        path.addPolygon(polygon);
        path.closeSubpath();
    }
}

bool WholeSegmentInRegion(const kachakacha::v2::app::ProfileRegion& region,
    const kachakacha::v2::modeling::SnapCurve& source, double tolerance)
{
    // Network pieces partition their source parameter range. A face walk can
    // visit a bridge twice, so count each forward/reversed piece only once.
    std::vector<const kachakacha::v2::geometry::CurveSegment*> pieces;
    double covered = 0;
    const auto append = [&](const kachakacha::v2::app::ProfileBoundary& boundary) {
        for (std::size_t i = 0; i < boundary.segmentIds.size() && i < boundary.segments.size(); ++i) {
            if (boundary.segmentIds[i] != source.segmentId) continue;
            const auto& piece = boundary.segments[i];
            bool duplicate = false;
            for (const auto* prior : pieces) {
                bool forward = true, reverse = true;
                for (int j = 0; j <= 4; ++j) {
                    const auto point = piece.Evaluate(j / 4.);
                    forward &= (point - prior->Evaluate(j / 4.)).Length() <= tolerance;
                    reverse &= (point - prior->Evaluate(1 - j / 4.)).Length() <= tolerance;
                }
                duplicate |= forward || reverse;
            }
            if (duplicate) continue;
            pieces.push_back(&piece); covered += piece.TotalLength(tolerance);
        }
    };
    append(region.outer); for (const auto& hole : region.holes) append(hole);
    return covered >= source.segment.TotalLength(tolerance) - tolerance;
}

} // namespace

void v2ui::MatchSeededBoundaryReference(PickCandidate& candidate,
    const kachakacha::v2::app::SelectionSet& selection,
    const std::vector<kachakacha::v2::app::ProfileRegion>& regions,
    const kachakacha::v2::geometry::ScreenMapping& mapping,
    const QPointF& position, double edgePickPx)
{
    const kachakacha::v2::app::SelectionRef* matched = nullptr;
    for (const auto& ref : selection.ordered) {
        if (ref.entityId != candidate.entityId || !ref.profileSeed) continue;
        for (const auto& region : regions) {
            if (!kachakacha::v2::app::ProfileRegionContains(region, *ref.profileSeed, 1e-6)) continue;
            bool boundaryHit = BoundaryNearScreen(region.outer, mapping, position, edgePickPx);
            for (const auto& hole : region.holes) boundaryHit |= BoundaryNearScreen(hole, mapping, position, edgePickPx);
            if (!boundaryHit) continue;
            if (matched && matched != &ref) return; // Preserve both cells at an ambiguous shared border.
            matched = &ref;
        }
    }
    if (!matched) return;
    candidate.kind = matched->kind;
    candidate.segmentId = matched->segmentId.value_or(kachakacha::v2::base::SegmentId{});
    candidate.profileSeed = matched->profileSeed;
}

namespace {

QByteArray ProfileRegionKey(const kachakacha::v2::modeling::SnapScene& scene,
    const kachakacha::v2::geometry::GeometryTolerance& tolerance)
{
    QByteArray key;
    QDataStream out(&key, QIODevice::WriteOnly);
    out << tolerance.numericEpsilon << tolerance.modelLinearMm << tolerance.modelAngularRad
        << tolerance.interactiveJoinMm << tolerance.displayPickPx << tolerance.edgePickPx
        << tolerance.snapPickPx << tolerance.candidateMenuPx << quint64(scene.curves.size());
    const auto point = [&](const auto& p) { out << p.x << p.y << p.z; };
    for (const auto& item : scene.curves) {
        const auto& entity = item.entityId.Value().Bytes();
        const auto& segment = item.segmentId.Value().Bytes();
        out.writeRawData(reinterpret_cast<const char*>(entity.data()), int(entity.size()));
        out.writeRawData(reinterpret_cast<const char*>(segment.data()), int(segment.size()));
        const auto& curve = item.segment;
        out << item.construction << qint32(curve.Kind()) << quint64(curve.ControlPoints().size());
        for (const auto& p : curve.ControlPoints()) point(p);
        point(curve.Center());point(curve.Normal());point(curve.ReferenceDirection());
        out << curve.Radius() << curve.StartAngleRad() << curve.SweepAngleRad();
    }
    return key;
}

std::vector<kachakacha::v2::app::ProfileRegion> CachedProfileRegions(
    const kachakacha::v2::modeling::SnapScene& scene,
    const kachakacha::v2::geometry::GeometryTolerance& tolerance, bool includeSpatial)
{
    using namespace kachakacha::v2;
    struct Entry { QByteArray key; std::vector<app::ProfileRegion> regions; };
    // Bound memory to the last geometry for each of the two picking modes. Keys
    // contain complete geometry and UUIDs, so reuse does not depend on a window's
    // address, document revision, labels or hash collisions.
    static thread_local std::array<Entry, 2> cache;
    auto& entry = cache[includeSpatial ? 1 : 0];
    auto key = ProfileRegionKey(scene, tolerance);
    if (entry.key == key) {
        V2DocumentTiming("profile-cache").Mark("hit");
        return entry.regions;
    }
    V2DocumentTiming timing("profile-detection");
    timing.Mark("begin");
    auto result = app::DetectProfileRegions(scene, tolerance);
    timing.Mark("planar");
    const auto spatial = includeSpatial ? app::DetectSpatialBoundaries(scene, tolerance)
        : std::vector<app::ProfileBoundary>{};
    timing.Mark("spatial-boundaries");
    for (auto boundary : spatial) {
        const auto plane = geometry::FitPlane(boundary.sampled);
        if (!plane.valid || plane.maximumDeviationMm <= tolerance.modelLinearMm) continue;
        app::ProfileRegion region;
        region.plane = plane;region.frame = geometry::MakeFrame(plane);
        boundary.planar = geometry::ProjectToFrame(boundary.sampled, region.frame);
        region.outer = std::move(boundary);result.push_back(std::move(region));
    }
    timing.Mark("complete");
    entry.key = std::move(key);entry.regions = result;
    V2DocumentTiming("profile-cache").Mark("miss");
    return result;
}

} // namespace

void V2Viewport::SetProfileRegionPicking(bool active, bool wiresFirst)
{
    const bool previousWiresFirst = profileRegionWiresFirst_;
    profileRegionWiresFirst_ = active && wiresFirst;
    if (profileRegionPicking_ == active && previousWiresFirst == profileRegionWiresFirst_) {
        return;
    }
    profileRegionPicking_ = active;
    RefreshFaceRolePieces();
    hoveredProfileRegion_.reset();
    if (active) {
        RebuildProfileRegions();
    } else {
        profileRegions_.clear();
    }
    update();
}

void V2Viewport::RebuildProfileRegions()
{
    profileRegions_.clear();
    hoveredProfileRegion_.reset();
    if (!profileRegionPicking_ || session_ == nullptr) {
        return;
    }
    V2DocumentTiming timing("profile-regions");
    timing.Mark("begin");
    auto wires = session_->Scene();
    std::set<kachakacha::v2::base::EntityId> wireIds;
    for(const auto& entity:session_->GetDocument().Snapshot().entities)
        if(entity.kind==kachakacha::v2::domain::EntityKind::Wire)wireIds.insert(entity.id);
    wires.curves.erase(std::remove_if(wires.curves.begin(), wires.curves.end(), [&](const auto& c) {
        return !wireIds.contains(c.entityId);
    }), wires.curves.end());
    timing.Mark("wire-scene");
    profileRegions_ = CachedProfileRegions(wires,
        session_->GetDocument().Snapshot().settings.tolerance, !profileRegionWiresFirst_);
    timing.Mark("planar-regions");
    timing.Mark("complete");
}

std::optional<std::size_t> V2Viewport::ProfileRegionAt(const QPointF& position) const
{
    if (!profileRegionPicking_ || profileRegions_.empty()) {
        return std::nullopt;
    }
    // 面を作る: 線の上を押したら、その線 1 本だけを入れる/外す。縁の線を押すたびに
    // 輪郭がまとめて入ったり外れたりすると、線を 1 本ずつ選べない(おまかせで起きた)。
    if (profileRegionWiresFirst_ && WireUnderCursor(position)) {
        return std::nullopt;
    }
    // Extrusion also accepts individual boundary wires, even after its first
    // valid profile has changed the next-needed slot to None. Interior points,
    // construction lines and generated part edges must not suppress a region.
    if (toolPickActive_ && !profileRegionWiresFirst_
        && pickSlot_ != kachakacha::v2::app::ExtrudeSlot::Target) {
        const auto candidates = kachakacha::v2::app::CollectPickCandidates(
            session_->Scene(), mapping_, ScreenPoint{position.x(), position.y()},
            session_->GetDocument().Snapshot().settings.tolerance, PickFocusNow());
        for (const auto& candidate : candidates) {
            const auto* entity = session_->GetDocument().FindEntity(candidate.entityId);
            if (!entity || entity->kind != kachakacha::v2::domain::EntityKind::Wire
                || !EntityShown(candidate.entityId)) continue;
            for (const auto& region : profileRegions_) {
                const auto ids = ProfileRegionEntityIds(region);
                if (std::find(ids.begin(), ids.end(), candidate.entityId) != ids.end())
                    return std::nullopt;
            }
        }
    }
    const auto ray = mapping_.RayThrough(ScreenPoint{position.x(), position.y()});
    if (!ray.has_value()) {
        return std::nullopt;
    }
    const double tolerance = session_->GetDocument().Snapshot().settings.tolerance
        .interactiveJoinMm;
    const double edgePickPx = session_->GetDocument().Snapshot().settings.tolerance.edgePickPx;
    double nearest = std::numeric_limits<double>::infinity();
    double smallestSpatialArea=std::numeric_limits<double>::infinity();
    const auto shape=PickShapeAt(position);
    const auto* shapeEntity=shape?session_->GetDocument().FindEntity(shape->entityId):nullptr;
    const bool solidFirst=shape.has_value()&&!SelectionHasPart();
    std::optional<std::size_t> result;
    for (std::size_t index = 0; index < profileRegions_.size(); ++index) {
        const auto& region = profileRegions_[index];
        const auto ids = ProfileRegionEntityIds(region);
        if (std::any_of(ids.begin(),ids.end(),[this](auto id){return !EntityShown(id);})) continue;
        const auto point = mapping_.UnprojectOntoPlane(ScreenPoint{position.x(), position.y()},
            region.plane.origin, region.plane.normal);
        const bool curved=region.plane.maximumDeviationMm>session_->GetDocument().Snapshot().settings.tolerance.modelLinearMm;
        // Ordinary solid selection and planar face push/pull retain their priority.
        // An explicit profile slot, a spatial contour, or a guide surface can use its interior.
        if(solidFirst && !(toolPickActive_&&pickSlot_==kachakacha::v2::app::ExtrudeSlot::Profile
            &&(curved||property("explicitProfilePicking").toBool()
                ||(shapeEntity&&shapeEntity->kind==kachakacha::v2::domain::EntityKind::GuideSurface))))continue;
        if (!point.has_value() && !curved) {
            continue;
        }
        QPainterPath spatial;if(curved)AddBoundary(spatial,*this,region.outer);
        bool taken = (curved ? spatial.contains(position) : kachakacha::v2::app::ProfileRegionContains(region, *point, tolerance))
            || BoundaryNearScreen(region.outer, mapping_, position, edgePickPx);
        for (const auto& hole : region.holes) {
            taken = taken || BoundaryNearScreen(hole, mapping_, position, edgePickPx);
        }
        if (!taken) {
            continue;
        }
        // A spatial loop has no picking plane. A least-squares plane can be
        // parallel to the view even when its projected interior is visible.
        const double distance = Dot((curved ? region.plane.origin : *point) - ray->origin, ray->direction);
        const auto polygon=curved?spatial.toFillPolygon():QPolygonF{};double area=0;
        for(int i=0;i<polygon.size();++i)area+=polygon[i].x()*polygon[(i+1)%polygon.size()].y()-polygon[i].y()*polygon[(i+1)%polygon.size()].x();
        area=std::abs(area);
        const bool previousSpatial=result&&profileRegions_[*result].plane.maximumDeviationMm>session_->GetDocument().Snapshot().settings.tolerance.modelLinearMm;
        if (distance >= 0.0 && ((curved&&previousSpatial)?area<smallestSpatialArea:distance<nearest)) {
            nearest = distance;
            smallestSpatialArea=area;
            result = index;
        }
    }
    return result;
}

bool V2Viewport::ProfileRegionSelected(std::size_t index) const
{
    if (index >= profileRegions_.size()) {
        return false;
    }
    const auto ids = ProfileRegionEntityIds(profileRegions_[index]);
    const auto& seeds = V2RenderSelectionOf(*this).ProfileSeeds();
    if (!seeds.empty() && profileRegions_[index].plane.maximumDeviationMm <= 1e-6) {
        return std::any_of(seeds.begin(), seeds.end(), [&](const auto& seed) {
            return kachakacha::v2::app::ProfileRegionContains(profileRegions_[index], seed, 1e-6);
        });
    }
    return !ids.empty() && std::all_of(ids.begin(), ids.end(), [this](const auto& id) {
        return V2RenderSelectionOf(*this).Entity(id);
    });
}

bool V2Viewport::WireUnderCursor(const QPointF& position) const
{
    const auto candidates = kachakacha::v2::app::CollectPickCandidates(session_->Scene(), mapping_,
        ScreenPoint{position.x(), position.y()},
        session_->GetDocument().Snapshot().settings.tolerance, PickFocusNow());
    return std::any_of(candidates.begin(),candidates.end(),[this](const auto& c){return EntityShown(c.entityId);});
}

bool V2Viewport::SelectionHasPart() const
{
    const auto& document = session_->GetDocument();
    return std::any_of(selection_.entityIds.begin(), selection_.entityIds.end(),
        [&document](const auto& id) {
            const auto* entity = document.FindEntity(id);
            return entity != nullptr
                && entity->kind == kachakacha::v2::domain::EntityKind::Part;
        });
}

bool V2Viewport::ToggleProfileRegionAt(const QPointF& position)
{
    if (toolPickActive_ && pickSlot_ == kachakacha::v2::app::ExtrudeSlot::Target) return false;
    // 塗った立体と未選択の輪郭が重なるとき、最初のクリックは対象立体を取る。
    // 対象が決まった後は、同じ場所でも輪郭領域を取れる。
    const auto index = ProfileRegionAt(position);
    if (!index.has_value()) {
        return false;
    }
    const bool remove = ProfileRegionSelected(*index);
    auto next = selection_;
    std::set<kachakacha::v2::base::SegmentId> boundarySegments;
    const auto& region = profileRegions_[*index];
    boundarySegments.insert(region.outer.segmentIds.begin(), region.outer.segmentIds.end());
    for (const auto& hole : region.holes)
        boundarySegments.insert(hole.segmentIds.begin(), hole.segmentIds.end());
    for (const auto& id : ProfileRegionEntityIds(profileRegions_[*index])) {
        // Individually selected full boundaries have Edge refs rather than a
        // seeded Object ref. Remove those exact refs too, preserving segments
        // outside this region and any other seeded region on the same wire.
        if (remove) for (const auto& ref : selection_.ordered) {
            if (ref.entityId != id || ref.kind != SelectionElementKind::Edge
                || !ref.segmentId || !boundarySegments.contains(*ref.segmentId)) continue;
            const auto& curves = session_->Scene().curves;
            const auto source = std::find_if(curves.begin(), curves.end(), [&](const auto& curve) {
                return curve.entityId == id && curve.segmentId == *ref.segmentId;
            });
            if (source == curves.end()) continue;
            const double tolerance = session_->GetDocument().Snapshot().settings.tolerance.modelLinearMm;
            if (!WholeSegmentInRegion(region, *source, tolerance)) continue;
            PickCandidate edge; edge.entityId = id; edge.kind = ref.kind;
            edge.segmentId = *ref.segmentId; edge.subshapeKey = ref.subshapeKey;
            edge.profileSeed = ref.profileSeed;
            next = ApplySelection(next, edge, SelectionMode::Subtract);
        }
        PickCandidate candidate;
        candidate.entityId = id;
        candidate.kind = SelectionElementKind::Object;
        if(profileRegions_[*index].plane.maximumDeviationMm <= 1e-6)
            candidate.profileSeed = kachakacha::v2::app::ProfileRegionInterior(profileRegions_[*index]);
        next = ApplySelection(next, candidate,
            remove ? SelectionMode::Subtract : SelectionMode::Add);
    }
    SetSelection(std::move(next));
    status_ = remove
        ? "輪郭領域を入力から外しました。別の内側をクリックして追加できます。"
        : "輪郭領域を入力へ追加しました。別の内側も続けてクリックできます。";
    if (statusCallback_) {
        statusCallback_(status_);
    }
    update();
    return true;
}

void V2Viewport::DrawProfileRegions(QPainter& painter) const
{
    if (!profileRegionPicking_) {
        return;
    }
    painter.save();
    for (std::size_t index = 0; index < profileRegions_.size(); ++index) {
        const auto ids = ProfileRegionEntityIds(profileRegions_[index]);
        if (std::any_of(ids.begin(),ids.end(),[this](auto id){return !EntityShown(id);})) continue;
        QPainterPath path;
        path.setFillRule(Qt::OddEvenFill);
        AddBoundary(path, *this, profileRegions_[index].outer);
        for (const auto& hole : profileRegions_[index].holes) {
            AddBoundary(path, *this, hole);
        }
        const bool hovered = hoveredProfileRegion_ == index;
        const bool selected = ProfileRegionSelected(index);
        // 非表示の外周を明示したとき、表示線だけの候補は穴を単独の面とみなす。
        // 実際の面を下見中は塗りを重ねない。候補の縁・ホバー・クリックは保つ。
        const bool previewed = profileRegionWiresFirst_ && !toolPreviewFaces_.empty() && selected;
        QColor ink = selected ? palette_.selected : palette_.preview;
        if (hovered) {
            ink = palette_.hover;
        }
        QColor fill = ink;
        fill.setAlpha(hovered ? 82 : (selected ? 62 : 30));
        painter.setPen(QPen(ink, hovered ? 2.5 : 1.5, Qt::DashLine));
        painter.setBrush(previewed ? QBrush(Qt::NoBrush) : QBrush(fill));
        painter.drawPath(path);
    }
    painter.restore();
}
