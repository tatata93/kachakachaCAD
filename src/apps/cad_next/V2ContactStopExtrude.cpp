#include "V2Calculation.h"
#include "V2StockPanel.h"
#include "V2ExtrudeReferenceState.h"
#include "V2ContactStopInput.h"
#include "V2DocumentTiming.h"
#include "V2ExtrudeDock.h"
#include "V2ExtrudeInputDistance.h"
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
    const app::ExtrudeHandle& handle, const V2ContactStopInput::Targets& targets, double secondDistance)
{
    std::ostringstream key;
    key << std::setprecision(17) << "contact:" << source.value << ':' << revision << ':'
        << handle.distanceMm << ':' << secondDistance << ':' << handle.direction.x << ':' << handle.direction.y << ':' << handle.direction.z;
    for (const auto& t : targets)
        key << ':' << t.owner.ToString() << '/' << t.shape.value << '/' << (t.face ? *t.face + 1 : 0);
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
QString DrawNativePreview(V2ExtrudeSnapshot& snapshot, V2Viewport& viewport, const app::ExtrudeHandle& handle,
    bool body, V2Viewport::ExtentHint hint)
{
    std::vector<std::vector<geometry::Vector3>> edges, faces;
    for (const auto& part : snapshot.nativePreview->parts) {
        auto& cache = snapshot.nativePreviewMeshes;
        auto mesh = cache.find(part.handle.value);
        if (mesh == cache.end()) {
            auto built = kernel::BuildShapeMesh(part.handle);
            if (!built.HasValue()) return QString::fromStdString(built.FirstSummaryJa());
            mesh = cache.emplace(part.handle.value, std::move(built.Value())).first;
        }
        edges.insert(edges.end(), mesh->second.edges.begin(), mesh->second.edges.end());
        if (body) for (const auto& t : mesh->second.triangles)
            faces.push_back({t.points[0], t.points[1], t.points[2]});
    }
    viewport.ShowExtrudeHandle(handle, std::move(edges));
    viewport.SetExtrudePreviewFaces(std::move(faces), hint);
    return {};
}
void ShowResult(V2ExtrudeDock& dock, const V2StockPanel& stock, bool editing, const kernel::ExtrudeBuildResult& result)
{
    const auto previewStatus = result.parts.size() > 1
        ? QStringLiteral("接触停止の下見：%1 個の部品、合計 %2 mm³。ワイヤー出力は各部品の境界です。")
            .arg(result.parts.size()).arg(result.totalVolumeMm3, 0, 'f', 3)
        : QStringLiteral("接触停止の下見：%1 mm³。ワイヤー出力は出来上がりの境界です。")
            .arg(result.totalVolumeMm3, 0, 'f', 3);
    dock.ShowStatusLines({editing ?
        QStringLiteral("%1後の立体 %2 個、合計 %3 mm³").arg(stock.Subtract()?QStringLiteral("切削"):QStringLiteral("結合"))
        .arg(result.parts.size()).arg(result.totalVolumeMm3,0,'g',7) : previewStatus}, true);
}
app::ExtrudeChoice ToolChoice(app::ExtrudeChoice choice, const V2ExtrudeDock& dock, const app::ExtrudeHandle& handle)
{
    choice.extent = dock.ExtentMode();
    choice.secondDistanceMm=dock.SecondDistanceMm();
    choice.booleanMode=modeling::ExtrudeBooleanMode::NewPart;
    choice.hasSelectedPart=false;
    dock.ReadStop(choice);
    choice.direction = modeling::ExtrudeDirectionMode::CustomXYZ;
    choice.customDirection = handle.direction;
    choice.reversed = false;
    choice.distanceMm = handle.distanceMm;
    v2ui::ResolveSignedVector(choice);
    choice.makePart = true;
    return choice;
}
template<class Lookup>
Result ApplyTool(const V2StockPanel& stock, Result built, Lookup lookup, double tolerance)
{
    if (!built.HasValue()) return built;
    std::vector<modeling::KernelShapeHandle> tools;
    for (const auto& part : built.Value().parts) tools.push_back(part.handle);
    auto release = qScopeGuard([&] { for (auto handle : tools) kernel::ReleaseShape(handle); });
    return stock.Apply(tools, lookup, tolerance);
}
}

bool V2MainWindow::HandleContactStopExtrude(bool confirm, modeling::KernelShapeHandle source)
{
    using namespace kachakacha::v2;
    auto* contact = extrudeDock_->ContactStop();
    auto& stock=V2StockPanel::Of(*extrudeDock_);
    const bool stopping=contact && contact->Active();
    const bool editing=stock.Enabled() && extrudeSnapshot_ &&
        (stopping || extrudeSnapshot_->plan.targetSolid.IsNil());
    if(!contact || (!stopping && !editing))return false;
    if (editing && !extrudeSnapshot_->plan.targetSolid.IsNil()) stock.stocks = {extrudeSnapshot_->plan.targetSolid};
    if (V2GeometryJob::Active() || !extrudeSnapshot_ || !viewport_->ExtrudeHandleShown()) return true;
    const app::ExtrudeHandle handle{viewport_->ExtrudeHandleOrigin(), ExtrudeDirectionNow(), extrudeDock_->DistanceMm()};
    const auto refuse = [&](const QString& message) {
        viewport_->ShowExtrudeHandle(handle, {});
        viewport_->SetExtrudePreviewFaces({});
        extrudeDock_->ShowStatusLines({message}, false);
    };
    if (stopping && (extrudeDock_->ExtentMode() != modeling::ExtrudeExtentMode::Distance || extrudeDock_->EndCap().Planar())) {
        refuse(QStringLiteral("接触停止では範囲「距離」、終端の向き「自動」を選んでください。"));
        return true;
    }
    const auto output = extrudeDock_->Outputs();
    const bool wires = output.startWire || output.endWire || output.sideWires;
    if (!extrudeDock_->DirectionReady() || (!output.body && !wires)) {
        refuse(QStringLiteral("方向と生成対象を指定してください。"));
        return true;
    }
    auto sources = ExtrusionContactSources(extrudeSnapshot_->plan, {faceProfileSolid_,
        faceProfilePartFace_ ? std::optional(faceProfilePartFace_->index) : std::nullopt,
        faceProfilePartFace_ ? faceProfilePartFace_->parentAtPick : modeling::KernelShapeHandle{}});
    if (editing) for (const auto id : stock.stocks) sources.push_back({id, {}, {}});
    contact->SetDisplaySources(sources);
    if(editing && (!output.body || stock.stocks.empty())) {
        refuse(QStringLiteral("加工する立体を選び、生成対象にソリッドを含めてください。"));return true;
    }
    const auto targets = stopping ? contact->Resolve(sources)
        : base::Result<V2ContactStopInput::Targets>::Success({});
    if (!targets.HasValue()) { refuse(QString::fromStdString(targets.FirstSummaryJa())); return true; }
    if (stopping) contact->RememberPreviewTargets(targets.Value());
    const auto revision = session_->GetDocument().Revision();
    const auto key = PreviewKey(source,revision,handle,targets.Value(),extrudeDock_->SecondDistanceMm())
        + (editing ? stock.Key() : "") + ":" + std::to_string(static_cast<int>(extrudeDock_->ExtentMode()));
    auto& snapshot = *extrudeSnapshot_;
    const bool terminal=extrudeDock_->ExtentMode()==modeling::ExtrudeExtentMode::ToTarget || extrudeDock_->EndCap().Planar();
    const bool confirmedPreview = !terminal && snapshot.nativePreview && snapshot.nativePreviewKey == key;
    if (confirm && confirmedPreview && std::all_of(snapshot.nativePreview->parts.begin(),
        snapshot.nativePreview->parts.end(), [&](const auto& part) {
            return snapshot.nativePreviewMeshes.contains(part.handle.value);
        })) {
        CommitContactStopExtrude(output.body, wires);
        return true;
    }
    V2DocumentTiming timing("contact-extrude-preview");
    if (!confirmedPreview) {
        const auto choice = ToolChoice(extrudeChoice_, *extrudeDock_, handle);
        const auto request = app::ToExtrudeRequest(choice, snapshot.profiles, viewport_->WorkPlane(), std::nullopt);
        const auto tolerance = session_->GetDocument().Snapshot().settings.tolerance;
        auto built=[&]{
            if(terminal)return BuildToTarget(choice,snapshot.profiles,source);
            if(!stopping && source.Valid()) {
                const bool both=choice.extent==modeling::ExtrudeExtentMode::SymmetricDistance;
                const double start=both ? -.5*choice.distanceMm :
                    choice.extent==modeling::ExtrudeExtentMode::TwoDistances ? -choice.secondDistanceMm : 0.;
                return kernel::BuildSurfaceExtrude(source,choice.customDirection,start,
                    both?.5*choice.distanceMm:choice.distanceMm,tolerance);
            }
            return V2Calculation::Call(this, "押し出しを計算しています…", BuildStoppedExtrusion,
                source, request, targets.Value(), tolerance);
        }();
        if (editing) built = ApplyTool(stock, std::move(built), [this](auto id) {
            const auto found = partShapes_.find(id.ToString());
            return found == partShapes_.end() ? modeling::KernelShapeHandle{} : found->second;
        }, tolerance.modelLinearMm);
        timing.Mark("build");
        if (built.HasValue()) {
            auto prepared = std::shared_ptr<kernel::ExtrudeBuildResult>(new kernel::ExtrudeBuildResult(built.Value()),
                [](auto* data) { for (const auto& part : data->parts) kernel::ReleaseShape(part.handle); delete data; });
            if (!extrudeSnapshot_ || revision != session_->GetDocument().Revision() || stopping!=contact->Active()) return true;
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
    const auto hint = stopping ? V2Viewport::ExtentHint::Contact : terminal ? V2Viewport::ExtentHint::Target :
        extrudeDock_->Symmetric() || extrudeDock_->ExtentMode()==modeling::ExtrudeExtentMode::TwoDistances ?
        V2Viewport::ExtentHint::Both : V2Viewport::ExtentHint::Distance;
    const auto error = DrawNativePreview(snapshot, *viewport_, handle, output.body, hint);
    if (!error.isEmpty()) { refuse(error); return true; }
    timing.Mark("mesh");
    if (editing) SetStatus(stock.Subtract() ? QStringLiteral("押し出しで引く　切削後の立体を表示しています。")
                                           : QStringLiteral("押し出しで足す　結合後の立体を表示しています。"));
    ShowResult(*extrudeDock_, stock, editing, *snapshot.nativePreview);
    timing.Mark("show");
    if (confirm && (confirmedPreview || terminal)) CommitContactStopExtrude(output.body, wires);
    return true;
}

bool V2MainWindow::CommitContactStopExtrude(bool makeSolid, bool makeWires)
{
    V2DocumentTiming timing("contact-extrude-commit");
    auto& stock=V2StockPanel::Of(*extrudeDock_);
    const auto* label=stock.Enabled()?(stock.Subtract()?"押し出しで引く":"押し出しで足す"):"押し出し（接触停止）";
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
        const auto part = makeSolid ? contact->AddFixedPart(output.handle,label) : base::EntityId{};
        if ((makeSolid && part.IsNil()) || !boundaries.Attach(session_->GetDocument(), part)) return false;
        if (makeSolid) addedParts.push_back(part);
    }
    if(makeSolid && !stock.HideInputs(session_->GetDocument()))return false;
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
    SetStatus(QString::fromUtf8(label)+QStringLiteral("を確定しました。"));
    return true;
}
