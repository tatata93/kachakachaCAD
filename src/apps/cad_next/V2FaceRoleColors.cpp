#include "V2ToolSelection.h"
#include "V2Viewport.h"
#include <QColor>
#include <algorithm>
#include <utility>
#include <map>
void V2Viewport::SetSegmentRoleColors(std::vector<SegmentRoleColor> colors) {
    segmentRoleColors_=std::move(colors);update();
}
std::optional<QColor> V2Viewport::SegmentRoleColorOf(
    const kachakacha::v2::base::EntityId& id,const kachakacha::v2::base::SegmentId& segmentId) const {
    if(DeletionPreviewContains(id))return QColor(235,65,55);
    for(const auto& role:segmentRoleColors_)if(role.entityId==id&&role.segmentId==segmentId)return role.color;
    return RoleColorOf(id);
}

std::optional<QColor> V2Viewport::FaceRoleColorOf(
    const kachakacha::v2::base::EntityId& id, std::size_t faceIndex) const
{
    if(DeletionPreviewContains(id)) return QColor(235,65,55);
    const auto role = std::find_if(faceRoleColors_.begin(),faceRoleColors_.end(),[&](const auto& color) {
        return color.entityId == id && (!color.faceIndex || *color.faceIndex == faceIndex);
    });
    if (role != faceRoleColors_.end() && role->prioritizeOverHover) return role->color;
    if (((profileRegionPicking_ && !referencePickHandler_) || elementPickHandler_) && !hoveredProfileRegion_
        && id == hoveredEntityId_ && hoveredFaceIndex_ == faceIndex)
        return SemanticColor(kachakacha::v2::app::SemanticState::Hover);
    return role != faceRoleColors_.end() ? std::optional(role->color) : std::nullopt;
}

bool V2Viewport::FaceOutlineOnly(
    const kachakacha::v2::base::EntityId& id, std::size_t faceIndex) const
{
    return std::any_of(faceRoleOutlines_.begin(), faceRoleOutlines_.end(), [&](const auto& source) {
        return source.first == id && (!source.second || *source.second == faceIndex);
    });
}

void V2Viewport::SetFaceRoleColors(std::vector<FaceRoleColor> colors, std::vector<FaceReference> outlineFaces)
{
    faceRoleColors_ = std::move(colors);
    faceRoleOutlines_ = std::move(outlineFaces);
    RefreshFaceRolePieces();
}

void V2Viewport::RefreshFaceRolePieces()
{
    // Face partitions depend on geometry only. Hover and role changes supply colors
    // at draw time, without copying triangles or invalidating the GPU buffers.
    if (facePiecesRevision_ == shapeViewRevision_) { update(); return; }
    roleShapePieces_.clear();
    for (const auto& shape : shapeViews_) {
        std::vector<RoleShapePiece> pieces;
        std::map<std::size_t,std::size_t> indices;
        for (const auto& triangle : shape.mesh.triangles) {
            const auto [entry,inserted]=indices.emplace(triangle.faceIndex,pieces.size());
            if(inserted)pieces.push_back({{},triangle.faceIndex});
            pieces[entry->second].mesh.triangles.push_back(triangle);
        }
        if(pieces.empty())pieces.push_back({});
        pieces.front().mesh.edges=shape.mesh.edges;
        for (auto& piece : pieces) {
            piece.mesh.closed = shape.mesh.closed;
            kachakacha::v2::modeling::RefreshBounds(piece.mesh);
        }
        roleShapePieces_.push_back(std::move(pieces));
    }
    facePiecesRevision_=shapeViewRevision_;
    ++interactionMetrics_.facePartitions;
    update();
}

void V2Viewport::BeginReferencePick(std::vector<kachakacha::v2::base::EntityId> ids,
    std::function<void(std::optional<kachakacha::v2::base::EntityId>)> handler)
{
    if(V2ToolSelection::Active(*this))V2ToolSelection::End(*this);
    CancelPointPick();
    CancelReferencePick();
    referencePickIds_ = std::move(ids);
    referencePickHandler_ = std::move(handler);
    setProperty("inputPickGeneration",property("inputPickGeneration").toULongLong()+1);
    hoveredProfileRegion_.reset();
    ForgetPickCycle();
    update();
}

void V2Viewport::CancelReferencePick()
{
    setProperty("referencePickPrompt", {});
    if(ReferencePickPending())setProperty("inputPickGeneration",property("inputPickGeneration").toULongLong()+1);
    if (elementPickHandler_) {
        auto handler = std::move(elementPickHandler_);
        elementPickFilter_ = {};
        ForgetPickCycle();
        handler(std::nullopt);
        RefreshFaceRolePieces();
    }
    if (!referencePickHandler_) return;
    auto handler = std::move(referencePickHandler_);
    referencePickIds_.clear();
    ForgetPickCycle();
    handler(std::nullopt);
    update();
}

void V2Viewport::BeginElementPick(
    std::function<bool(const kachakacha::v2::app::PickCandidate&)> filter,
    std::function<void(std::optional<kachakacha::v2::app::PickCandidate>)> handler)
{
    if(V2ToolSelection::Active(*this))V2ToolSelection::End(*this);
    CancelPointPick();
    CancelReferencePick();
    elementPickFilter_ = std::move(filter);
    elementPickHandler_ = std::move(handler);
    setProperty("inputPickGeneration",property("inputPickGeneration").toULongLong()+1);
    hoveredProfileRegion_.reset();
    ForgetPickCycle();
    RefreshFaceRolePieces();
}

bool V2Viewport::AcceptElementPick(const kachakacha::v2::app::PickCandidate& candidate)
{
    if (!elementPickHandler_ || !elementPickFilter_(candidate)) return false;
    auto handler = std::move(elementPickHandler_);
    elementPickFilter_ = {};
    setProperty("referencePickPrompt", {});
    ForgetPickCycle();
    handler(candidate);
    RefreshFaceRolePieces();
    return true;
}
