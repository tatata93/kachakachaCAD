#pragma once

#include "V2ContactThicknessCache.h"
#include "kachakacha/app/ThickenInputState.h"
#include "kachakacha/app/Selection.h"
#include "kachakacha/modeling/ShapeMesh.h"
#include "kachakacha/geometry/CurveSegment.h"
#include <cstdint>
#include <vector>
#include <map>
#include <memory>
#include <optional>
#include <utility>

struct V2ThickenFacePick {
    kachakacha::v2::app::SelectionRef ref;
    std::string brep;
    kachakacha::v2::modeling::KernelShapeHandle parentAtPick{};
};

using V2ThickenSourceFaces = std::vector<std::shared_ptr<const V2ThickenFacePick>>;

struct V2ThickenDraft {
    kachakacha::v2::app::ThickenInputState input;
    V2ThickenSourceFaces faces;
    std::string sourceHint;
    bool reverseNormal = false;
};

//! 厚みツールの欄・下見・実行状態を一緒に持つ。確定までは文書へ入れない。
//! built のハンドルは V2ThickenCommands の取消・入力変更・確定で解放する。
struct V2ThickenPreviewState {
    bool shelfShown = false;
    bool fromExtrude = false;
    bool reverseNormal = false;
    kachakacha::v2::app::SelectionSet linearSelection;
    std::optional<V2ThickenDraft> extrusionDraft;
    kachakacha::v2::app::ThickenInputState input;
    // One entry per selected source. Several entries can belong to the same
    // part, with different frozen faces. A guide uses no frozen face.
    V2ThickenSourceFaces faces;
    [[nodiscard]] std::optional<std::size_t> SourceIndex(
        kachakacha::v2::base::EntityId owner, std::optional<std::size_t> faceIndex) const
    {
        for (std::size_t i = 0; i < faces.size(); ++i)
            if (input.surfaces[i] == owner
                && (faces[i] ? faces[i]->ref.pickedFaceIndex : std::nullopt) == faceIndex) return i;
        return std::nullopt;
    }
    void AppendSource(kachakacha::v2::base::EntityId owner, std::optional<V2ThickenFacePick> face = {})
    {
        faces.push_back(face ? std::make_shared<const V2ThickenFacePick>(std::move(*face)) : nullptr);
        try {
            input.surfaces.push_back(owner);
        } catch (...) {
            faces.pop_back();
            throw;
        }
    }
    void RemoveSource(std::size_t index)
    {
        input.surfaces.erase(input.surfaces.begin()+index);
        faces.erase(faces.begin()+index);
    }
    void ToggleGuide(kachakacha::v2::base::EntityId owner)
    {
        if (const auto source = SourceIndex(owner, {})) RemoveSource(*source);
        else AppendSource(owner);
    }
    void ClearSources()
    {
        input.surfaces.clear();
        faces.clear();
    }
    std::string sourceHint;
    kachakacha::v2::app::ThickenPreviewOutcome outcome;
    std::optional<std::size_t> refusedSource;
    // 確定は下見に使った形をそのまま入れる。1枚の元面から複数部品に分かれることがある。
    std::vector<kachakacha::v2::modeling::KernelShapeHandle> built;
    std::vector<std::size_t> builtSourceIndices;
    std::vector<std::vector<kachakacha::v2::geometry::CurveSegment>> builtEdges;
    std::vector<double> builtThickness;
    kachakacha::v2::modeling::ShapeMesh builtMesh;
    std::map<std::uint64_t,kachakacha::v2::modeling::ShapeMesh> builtMeshes;
    std::map<std::uint64_t,std::vector<std::vector<kachakacha::v2::geometry::CurveSegment>>> builtWires;
    std::map<std::uint64_t,std::vector<kachakacha::v2::base::Diagnostic>> materialWarnings;
    // 3D選択に映した面の写し。差分を読むための前回値。
    std::vector<kachakacha::v2::base::EntityId> mirror;
    bool mirroring = false;
    bool refreshing = false;
    bool refreshPending = false;
    V2ContactThicknessCache contactThicknessCache;
    std::uint64_t previewRevision = 0;
};

