#include "V2ContactThicknessCache.h"

#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctOutput.h"

#include <algorithm>
#include <tuple>
#include <utility>

namespace {
using Request = V2ContactThicknessCache::Request;
constexpr std::size_t maxEntries = 2;
constexpr std::size_t maxBytes = 8 * 1024 * 1024;
constexpr std::size_t maxRejectionBytes = 64 * 1024;

std::size_t RequestBytes(const Request& request)
{
    return request.pickedFace.capacity()
        + request.targets.capacity() * sizeof(kachakacha::v2::kernel::ContactStopTarget);
}

std::size_t DiagnosticBytes(const kachakacha::v2::base::Diagnostic& note)
{
    return sizeof(note) + note.code.size() + note.summaryJa.size() + note.detailsJa.size()
        + note.entityIds.size() * sizeof(kachakacha::v2::base::EntityId);
}

auto ToleranceValues(const kachakacha::v2::geometry::GeometryTolerance& tolerance)
{
    return std::tie(tolerance.numericEpsilon, tolerance.modelLinearMm, tolerance.modelAngularRad,
        tolerance.interactiveJoinMm, tolerance.displayPickPx, tolerance.edgePickPx,
        tolerance.snapPickPx, tolerance.candidateMenuPx);
}

bool SameRequest(const Request& first, const Request& second)
{
    if (first.revision != second.revision || first.sourceHandle != second.sourceHandle
        || first.pickedFace != second.pickedFace || first.thickness != second.thickness
        || first.placement != second.placement || first.correctOpposite != second.correctOpposite
        || ToleranceValues(first.tolerance) != ToleranceValues(second.tolerance)) {
        return false;
    }
    return std::ranges::equal(first.targets, second.targets, [](const auto& left, const auto& right) {
        return left.shape.value == right.shape.value && left.face == right.face && left.owner == right.owner;
    });
}
}

V2ContactThicknessCache::~V2ContactThicknessCache()
{
    Clear();
}

std::optional<V2ContactThicknessCache::Result> V2ContactThicknessCache::Find(const Request& request)
{
    using namespace kachakacha::v2;
    if (separatedStart_ && SameRequest(separatedStart_->request, request))
        return Result::Failure(separatedStart_->reason);
    const auto matches = [&](const Entry& entry) { return SameRequest(entry.request, request); };
    const auto entry = std::ranges::find_if(entries_, matches);
    if (entry == entries_.end()) return std::nullopt;

    auto value = entry->result;
    auto notes = entry->notes;
    value.handle = kernel::RetainShape(entry->result.handle);
    if (!value.handle.Valid()) {
        entries_.erase(entry);
        return std::nullopt;
    }

    return Result::Success(std::move(value), std::move(notes));
}

void V2ContactThicknessCache::Remember(Request request, const Result& result)
{
    using namespace kachakacha::v2;
    const auto& notes = result.Diagnostics();
    if (!result.HasValue()) {
        // The kernel proved that two separated regions retain material. Keep
        // this result independently of the two recent successful previews.
        if (notes.size() == 1 && notes.front().code == kernel::kContactStopSeparatedStart
            && RequestBytes(request) + DiagnosticBytes(notes.front()) <= maxRejectionBytes)
            separatedStart_ = Rejection{std::move(request), notes.front()};
        return;
    }
    const auto native = kernel::CaptureOutputShape(result.Value().handle);
    if (!native.HasValue()) return;

    const auto& edges = result.Value().edges;
    std::size_t bytes = native.Value().size() + RequestBytes(request) + edges.size() * sizeof(geometry::CurveSegment);
    for (const auto& edge : edges) bytes += edge.ControlPoints().size() * sizeof(geometry::Vector3);
    for (const auto& note : notes) bytes += DiagnosticBytes(note);
    if (bytes > maxBytes) return;

    std::size_t total = bytes;
    for (const auto& entry : entries_) total += entry.bytes;
    while (!entries_.empty() && (entries_.size() >= maxEntries || total > maxBytes)) {
        total -= entries_.front().bytes;
        kernel::ReleaseShape(entries_.front().result.handle);
        entries_.pop_front();
    }

    auto information = result.Value();
    information.handle = {};
    entries_.push_back({std::move(request), std::move(information), result.Diagnostics(), bytes});
    // Re-reading a BRep changes floating-point values at its curved edges.
    // Keep an independent handle to the original preview geometry instead.
    auto& own = entries_.back().result.handle;
    own = kernel::RetainShape(result.Value().handle);
    if (!own.Valid()) entries_.pop_back();
}

void V2ContactThicknessCache::Clear()
{
    for (const auto& entry : entries_) kachakacha::v2::kernel::ReleaseShape(entry.result.handle);
    entries_.clear();
    separatedStart_.reset();
}
