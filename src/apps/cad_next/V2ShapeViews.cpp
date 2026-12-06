//! 核が作った形を画面へ渡すところ(棚卸し A-1)。
//!
//! V2 は押し出しても面を作っても、3D 画面には何も出なかった。
//! 核の形は `partShapes_` / `guideShapes_` に持っていたが、
//! 書き出し(STL/STEP)にしか使っておらず、画面へ渡す道が無かった。
//!
//! ここがその道である。やることは3つ:
//!   1. 形の番号(handle)を核に渡して三角形と稜線にしてもらう
//!   2. 一度作った網は覚えておく(番号が同じなら作り直さない)
//!   3. 画面へ渡す
//!
//! **網を作り直すのは重い。** 選択が変わるたびに作り直すと、
//! 部品が10個あるだけで画面が固まる。番号で覚えるのはそのためである。

#include "V2MainWindow.h"
#include "V2DocumentOpen.h"
#include "V2ImageTool.h"
#include "V2FabricationDock.h"
#include "V2SurfaceAnalysisTool.h"
#include "V2SweptMaterialNote.h"

#include "kachakacha/app/GroupTree.h"

#include "kachakacha/domain/Entity.h"
#include "kachakacha/app/CommandParameters.h"
#include "kachakacha/kernel/OcctTessellate.h"

#include <QStringList>
#include <QString>

#include <algorithm>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {

using kachakacha::v2::modeling::KernelShapeHandle;
using kachakacha::v2::modeling::ShapeMesh;

} // namespace

namespace {
//! 面の格子(U/V 線)の本数(1 方向)。多いと線で塗りが隠れ、少ないと形が読めない。
constexpr int kSurfaceGridLinesPerDirection = 8;
} // namespace

void V2MainWindow::RefreshShapeViews()
{
    // The private reader transfers native shapes; only the visible process needs a display mesh.
    if (V2DocumentOpen::IsWorker()) return;
    if (viewport_ == nullptr) {
        return;
    }
    std::vector<V2Viewport::ShapeView> shapes;
    std::map<std::uint64_t, ShapeMesh> keep;
    const auto& snapshot = session_->GetDocument().Snapshot();
    std::map<std::string, const kachakacha::v2::domain::Entity*> entities;
    for (const auto& entity : snapshot.entities) entities.emplace(entity.id.ToString(), &entity);
    // 製作モードの表示で「元の面」を消しているなら、いまの近似モデルの元の面は描かない
    // (F-04。見るだけの切り替えで、文書の表示・非表示は書き換えない)。
    std::vector<kachakacha::v2::base::EntityId> sources;
    if (fabricationDock_ != nullptr && !fabricationDock_->ShowSource()
        && Mode() == kachakacha::v2::app::UiMode::Fabrication) {
        const auto* model = session_->GetDocument().FindEntity(CurrentFabricationModelId());
        const auto* feature =
            model == nullptr ? nullptr : session_->GetDocument().FindFeature(model->createdBy);
        if (feature != nullptr) {
            sources = feature->inputEntityIds;
        }
    }

    const auto take = [&](const std::map<std::string, KernelShapeHandle>& source,
                          bool surface) {
        for (const auto& entry : source) {
            if (!entry.second.Valid()) {
                continue;
            }
            const auto foundEntity = entities.find(entry.first);
            const auto* entity = foundEntity == entities.end() ? nullptr : foundEntity->second;
            // Hidden geometry remains live: visibility changes must not discard its mesh.
            if(entity&&!keep.contains(entry.second.value)) {
                auto node=shapeMeshes_.extract(entry.second.value);
                if(!node.empty())keep.insert(std::move(node));
            }
            // まとまりごと隠しているかも見る。中身の visibility は書き換えない。
            if (entity == nullptr
                || (!viewport_->DeletionPreviewContains(entity->id) && !kachakacha::v2::app::EntityEffectivelyVisible(snapshot, *entity))
                || std::find(sources.begin(), sources.end(), entity->id) != sources.end()) {
                continue;
            }
            V2Viewport::ShapeView view;
            view.entityId = entity->id;
            view.surface = surface;
            auto cached = keep.find(entry.second.value);
            if (cached != keep.end()) {
                view.mesh = cached->second;
            } else {
                // まだ網にしていない形。ここで1度だけ作る。面には U/V の格子を入れる
                // (塗りだけだと膨らみ・ねじれが読めない。オーナー指示 2026-09-25)。
                auto made = kachakacha::v2::kernel::BuildShapeMesh(entry.second, 0.0,
                    surface ? kSurfaceGridLinesPerDirection : 0);
                if (!made.HasValue()) {
                    // 出せない形は黙って飛ばさない。知らせに出して、残りは出す。
                    ReportDiagnostics(made.Diagnostics());
                    continue;
                }
                cached=keep.emplace(entry.second.value,std::move(made.Value())).first;
                view.mesh = cached->second;
            }
            shapes.push_back(std::move(view));
        }
    };
    take(guideShapes_, true);
    take(partShapes_, false);
    AppendFabricationPanelViews(shapes);
    // もう文書にない形の網は捨てる。持ち続けると、開き直すたびに増える。
    shapeMeshes_ = std::move(keep);
    viewport_->SetShapeViews(std::move(shapes));
    V2ImageTool::Refresh(*this);
    // 形が変われば解析も取り直す(面を作り直すと核の番号が変わる)。
    if (surfaceAnalysis_ != nullptr) {
        surfaceAnalysis_->Refresh();
    }
}

const kachakacha::v2::domain::Entity* V2MainWindow::FindEntityByIdText(
    const kachakacha::v2::document::DocumentSnapshot& snapshot, const std::string& idText)
{
    for (const auto& entity : snapshot.entities) {
        if (entity.id.ToString() == idText) {
            return &entity;
        }
    }
    return nullptr;
}

//! 部品の棚を、いまの数と選択に合わせて書き直す。
//!
//! 値は数の棚と同じものを映す。別に持つと、数の棚で変えたのに
//! 部品の棚が古いまま、ということが起きる。
void V2MainWindow::RefreshPartDock(const kachakacha::v2::app::SelectionFacts* sharedFacts)
{
    using kachakacha::v2::app::ParameterId;
    if (partDock_ == nullptr || parameterDock_ == nullptr) {
        return;
    }
    const auto& values = parameterDock_->Values();
    for (const ParameterId id : {ParameterId::ExtrudeDistance, ParameterId::ExtrudeLengthMm, ParameterId::OffsetDistanceMm,
             ParameterId::RevolveAngleDeg, ParameterId::JigClearanceMm,
             ParameterId::JigThicknessMm}) {
        partDock_->SetParameterMm(id, kachakacha::v2::app::ParameterValueOf(values, id));
    }
    partDock_->SetPlacement(thicknessPlacement_);
    // いま何を選んでいるかを一言で出す。押す前に「足りない」と分かるようにする。
    const auto facts = sharedFacts?*sharedFacts:BuildFactsForCommands();
    if (facts.wires + facts.parts + facts.guideSurfaces + facts.workPlanes == 0) {
        partDock_->SetSelectionText(QStringLiteral("選んでいるものはありません。"));
        return;
    }
    QStringList parts;
    if (facts.closedProfiles > 0) {
        parts << QStringLiteral("閉じた輪郭 %1").arg(facts.closedProfiles);
    }
    if (facts.wires > 0) {
        parts << QStringLiteral("線 %1").arg(facts.wires);
    }
    if (facts.guideSurfaces > 0) {
        parts << QStringLiteral("面 %1").arg(facts.guideSurfaces);
    }
    if (facts.parts > 0) {
        parts << QStringLiteral("部品 %1").arg(facts.parts);
    }
    if (facts.workPlanes > 0) {
        parts << QStringLiteral("作図面 %1").arg(facts.workPlanes);
    }
    auto text=QStringLiteral("選択: %1").arg(parts.join(QStringLiteral(" / ")));
    const auto notes=v2ui::StoredSweptMaterialNotes(session_->GetDocument(),viewport_->Selection().entityIds);
    if(!notes.empty())text+=QStringLiteral("\n")+QString::fromStdString(notes);
    partDock_->SetSelectionText(text);
}
