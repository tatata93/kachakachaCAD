#include "V2Calculation.h"
#include "V2ContactStopInput.h"
#include "V2DocumentTiming.h"
#include "V2ExtrudeDock.h"
#include "V2GeneratedBoundaryLinks.h"
#include "V2GeneratedBoundaryOutput.h"
#include "V2GeometryJob.h"
#include "V2MainWindow.h"
#include "V2Viewport.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctSurfaceExtrude.h"
#include "kachakacha/kernel/OcctTessellate.h"

#include <QScopeGuard>
#include <QString>
#include <algorithm>
#include <iomanip>
#include <sstream>

namespace {
using namespace kachakacha::v2;
using Result = base::Result<kernel::ExtrudeBuildResult>;

Result BuildStoppedExtrusion(modeling::KernelShapeHandle source, const modeling::ExtrudeRequest& request,
    const V2ContactStopInput::Targets& targets, const geometry::GeometryTolerance& tolerance)
{
    V2DocumentTiming timing("contact-extrude-kernel");
    const auto nominal = [&] {
        if (source.Valid()) return kernel::BuildSurfaceExtrude(source, request.customDirection, 0.0, request.distanceMm, tolerance);
        const auto analysis = modeling::AnalyzeExtrudeRequest(request, tolerance);
        if (!analysis.HasValue()) return Result::Failure(analysis.Diagnostics());
        return kernel::BuildExtrude(request, analysis.Value(), tolerance);
    }();
    timing.Mark("nominal");
    if (!nominal.HasValue() || targets.empty()) return nominal;
    const auto handles = qScopeGuard([&] {
        for (const auto& part : nominal.Value().parts) kernel::ReleaseShape(part.handle);
    });
    auto stopped = kernel::StopExtrusionAtContacts(nominal.Value(), request.customDirection, request.distanceMm, targets, tolerance);
    timing.Mark("contact");
    return stopped;
}

std::string PreviewKey(modeling::KernelShapeHandle source, std::uint64_t revision,
    const app::ExtrudeHandle& handle, const V2ContactStopInput::Targets& targets)
{
    std::ostringstream key;
    key << std::setprecision(17) << "contact:" << source.value << ':' << revision << ':'
        << handle.distanceMm << ':' << handle.direction.x << ':' << handle.direction.y << ':' << handle.direction.z;
    for (const auto& t : targets) key << ':' << t.shape.value << '/' << (t.face ? *t.face + 1 : 0);
    return key.str();
}

V2ContactStopInput::Sources ExtrusionContactSources(const app::ExtrudePlan& plan, V2ContactStopInput::Reference profile)
{
    V2ContactStopInput::Sources sources;
    const auto add = [&](base::EntityId owner) {
        if (!owner.IsNil() && owner != profile.owner) sources.push_back({owner, {}, {}});
    };
    for (const auto owner : plan.profiles) add(owner);
    add(plan.targetSolid);
    if (!profile.owner.IsNil()) sources.push_back(profile);
    return sources;
}
}

bool V2MainWindow::HandleContactStopExtrude(bool confirm, modeling::KernelShapeHandle source)
{
    using namespace kachakacha::v2;
    auto* contact = extrudeDock_->ContactStop();
    if (!contact || !contact->Active()) return false;
    if (V2GeometryJob::Active() || !extrudeSnapshot_ || !viewport_->ExtrudeHandleShown()) return true;
    const app::ExtrudeHandle handle{viewport_->ExtrudeHandleOrigin(), ExtrudeDirectionNow(), extrudeDock_->DistanceMm()};
    const auto refuse = [&](const QString& message) {
        viewport_->ShowExtrudeHandle(handle, {});
        viewport_->SetExtrudePreviewFaces({});
        extrudeDock_->ShowStatusLines({message}, false);
    };
    if (extrudeDock_->ExtentMode() != modeling::ExtrudeExtentMode::Distance || extrudeDock_->EndCap().Planar()
        || extrudeDock_->BooleanMode() != modeling::ExtrudeBooleanMode::NewPart) {
        refuse(QStringLiteral("接触停止では、範囲「距離」、終端の向き「自動」、演算「新規部品」を選んでください。"));
        return true;
    }
    const auto output = extrudeDock_->Outputs();
    const bool wires = output.startWire || output.endWire || output.sideWires;
    if (!extrudeDock_->DirectionReady() || (!output.body && !wires)) {
        refuse(QStringLiteral("方向と生成対象を指定してください。"));
        return true;
    }
    const auto sources = ExtrusionContactSources(extrudeSnapshot_->plan, {faceProfileSolid_,
        faceProfilePartFace_ ? std::optional(faceProfilePartFace_->index) : std::nullopt,
        faceProfilePartFace_ ? faceProfilePartFace_->parentAtPick : modeling::KernelShapeHandle{}});
    contact->SetDisplaySources(sources);
    const auto targets = contact->Resolve(sources);
    if (!targets.HasValue()) {
        refuse(QString::fromStdString(targets.FirstSummaryJa()));
        return true;
    }
    const auto revision = session_->GetDocument().Revision();
    const auto key = PreviewKey(source, revision, handle, targets.Value());
    auto& snapshot = *extrudeSnapshot_;
    const bool confirmedPreview = snapshot.nativePreview && snapshot.nativePreviewKey == key;
    // A matching preview needs no additional tessellation or viewport update.
    if (confirm && confirmedPreview && std::all_of(snapshot.nativePreview->parts.begin(),
        snapshot.nativePreview->parts.end(), [&](const auto& part) {
            return snapshot.nativePreviewMeshes.contains(part.handle.value);
        })) {
        CommitContactStopExtrude(output.body, wires);
        return true;
    }
    V2DocumentTiming timing("contact-extrude-preview");
    if (!confirmedPreview) {
        auto choice = extrudeChoice_;
        choice.extent = modeling::ExtrudeExtentMode::Distance;
        choice.direction = modeling::ExtrudeDirectionMode::CustomXYZ;
        choice.customDirection = handle.direction;
        choice.reversed = false;
        choice.distanceMm = handle.distanceMm;
        choice.makePart = true;
        const auto request = app::ToExtrudeRequest(choice, snapshot.profiles, viewport_->WorkPlane(), std::nullopt);
        const auto tolerance = session_->GetDocument().Snapshot().settings.tolerance;
        const auto built = V2Calculation::Call(this, "接触停止を計算しています…", BuildStoppedExtrusion,
            source, request, targets.Value(), tolerance);
        timing.Mark("build");
        if (built.HasValue()) {
            auto prepared = std::shared_ptr<kernel::ExtrudeBuildResult>(new kernel::ExtrudeBuildResult(built.Value()),
                [](auto* data) { for (const auto& part : data->parts) kernel::ReleaseShape(part.handle); delete data; });
            if (!extrudeSnapshot_ || revision != session_->GetDocument().Revision() || !contact->Active()) return true;
            extrudeSnapshot_->nativePreview = std::move(prepared);
            extrudeSnapshot_->nativePreviewKey = key;
            extrudeSnapshot_->nativePreviewMeshes.clear();
        } else {
            const auto diagnostic = contact->NameDiagnosticStops(built.FirstDiagnostic());
            refuse(QString::fromStdString(diagnostic.detailsJa.empty() ? diagnostic.summaryJa
                : diagnostic.summaryJa + '\n' + diagnostic.detailsJa));
            return true;
        }
    }
    const auto result = extrudeSnapshot_->nativePreview;
    std::vector<std::vector<geometry::Vector3>> edges, faces;
    for (const auto& part : result->parts) {
        auto& cache = extrudeSnapshot_->nativePreviewMeshes;
        auto mesh = cache.find(part.handle.value);
        if (mesh == cache.end()) {
            auto built = kernel::BuildShapeMesh(part.handle);
            if (!built.HasValue()) { refuse(QString::fromStdString(built.FirstSummaryJa())); return true; }
            mesh = cache.emplace(part.handle.value, std::move(built.Value())).first;
        }
        edges.insert(edges.end(), mesh->second.edges.begin(), mesh->second.edges.end());
        if (output.body) for (const auto& t : mesh->second.triangles)
            faces.push_back({t.points[0], t.points[1], t.points[2]});
    }
    timing.Mark("mesh");
    viewport_->ShowExtrudeHandle(handle, std::move(edges));
    viewport_->SetExtrudePreviewFaces(std::move(faces));
    const auto previewStatus = result->parts.size() > 1
        ? QStringLiteral("接触停止の下見：%1 個の部品、合計 %2 mm³。ワイヤー出力は各部品の境界です。")
            .arg(result->parts.size()).arg(result->totalVolumeMm3, 0, 'f', 3)
        : QStringLiteral("接触停止の下見：%1 mm³。ワイヤー出力は出来上がりの境界です。")
            .arg(result->totalVolumeMm3, 0, 'f', 3);
    extrudeDock_->ShowStatusLines({previewStatus}, true);
    timing.Mark("show");
    if (confirm && confirmedPreview) CommitContactStopExtrude(output.body, wires);
    return true;
}

bool V2MainWindow::CommitContactStopExtrude(bool makeSolid, bool makeWires)
{
    V2DocumentTiming timing("contact-extrude-commit");
    auto& preview = *extrudeSnapshot_->nativePreview;
    std::vector<base::EntityId> addedParts;
    const auto tolerance = session_->GetDocument().Snapshot().settings.tolerance.modelLinearMm;
    document::Document::Transaction transaction(session_->GetDocument(), "接触停止の押し出し");
    auto* contact = extrudeDock_->ContactStop();
    for (const auto& output : preview.parts) {
        v2ui::BoundaryLinks boundaries;
        if (makeWires) {
            const auto wires = V2GeneratedShapeBoundaries(output.handle, tolerance);
            if (!wires.HasValue()) { ReportDiagnostics(wires.Diagnostics()); return false; }
            for (const auto& wire : wires.Value()) if (!boundaries.Add(AddPlainWire(wire, "接触停止の境界"))) return false;
        }
        const auto part = makeSolid ? contact->AddFixedPart(output.handle, "押し出し（接触停止）") : base::EntityId{};
        if ((makeSolid && part.IsNil()) || !boundaries.Attach(session_->GetDocument(), part)) return false;
        if (makeSolid) addedParts.push_back(part);
    }
    if (!transaction.Commit()) return false;
    timing.Mark("document");
    // Transfer ownership only after the entire document edit succeeds. The
    // preview still owns shapes when saving fails or only wires are requested.
    for (std::size_t i = 0; i < addedParts.size(); ++i) {
        auto& handle = preview.parts[i].handle;
        const auto key = addedParts[i].ToString();
        auto edges = kernel::OutputEdges(handle, tolerance);
        if (edges.HasValue()) partEdges_[key] = std::move(edges.Value());
        else ReportDiagnostics(edges.Diagnostics());
        auto mesh = extrudeSnapshot_->nativePreviewMeshes.extract(handle.value);
        if (!mesh.empty()) shapeMeshes_.insert(std::move(mesh));
        partShapes_[key] = handle;
    }
    if (makeSolid) preview.parts.clear();
    timing.Mark("transfer");
    EndExtrudePreview(true);
    AdoptCurrentDocument();
    timing.Mark("scene");
    SetStatus(QStringLiteral("接触停止の押し出しを確定しました。"));
    return true;
}
