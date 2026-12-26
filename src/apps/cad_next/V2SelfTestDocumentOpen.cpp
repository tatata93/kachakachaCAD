#include "V2SelfTest.h"
#include "V2MainWindow.h"
#include "V2DocumentOpen.h"
#include "V2DocumentCache.h"
#include "V2Viewport.h"
#include "V2GeometryJob.h"
#include "V2HeavyJobFixture.h"
#include "V2ThickenDock.h"
#include "kachakacha/app/UiMode.h"
#include "kachakacha/io/AtomicFile.h"
#include "kachakacha/kernel/OcctExtrude.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctShapeTransfer.h"
#include "kachakacha/kernel/OcctTessellate.h"
#include "kachakacha/modeling/ShapeMesh.h"
#include "kachakacha/geometry/CurveSegment.h"
#include <QApplication>
#include <QByteArray>
#include <QCoreApplication>
#include <QDataStream>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QFile>
#include <QIODevice>
#include <QKeyEvent>
#include <QObject>
#include <QProcess>
#include <QPushButton>
#include <QScopeGuard>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QImage>
#include <QColor>
#include <QDoubleSpinBox>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonDocument>
#include <QCryptographicHash>
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace kachakacha::v2::selftest {
bool MakeCurvedGuideSurface(V2MainWindow&);
namespace {
struct SoftwareRendererScope {
    QByteArray previous=qgetenv("KACHACAD_SOFTWARE_RENDER");
    SoftwareRendererScope(){qputenv("KACHACAD_SOFTWARE_RENDER","1");}
    ~SoftwareRendererScope(){if(previous.isNull())qunsetenv("KACHACAD_SOFTWARE_RENDER");else qputenv("KACHACAD_SOFTWARE_RENDER",previous);}
};
std::string Snapshot(V2MainWindow& w) {
    io::DocumentFile file;file.snapshot=w.Session().GetDocument().Snapshot();return io::WriteDocumentJson(file);
}
bool Write(const QString& path,const io::DocumentFile& file) {
    const auto bytes=io::SaveDocument(file);
    return bytes.HasValue()&&io::WriteFileAtomically(path.toStdString(),bytes.Value()).HasValue();
}
io::DocumentFile HeavyFile(V2MainWindow& w,bool invalid,bool warped) {
    static const char* brep=
#include "../../../tests_v2/fixtures/warped-panel-source.inc"
    ;
    std::string surfaceBrep=brep;
    if(!warped&&!invalid){const auto source=HeavySmoothSurface();if(!source.HasValue())throw std::runtime_error(source.FirstSummaryJa());
        const auto captured=kernel::CaptureOutputShape(source.Value());kernel::ReleaseShape(source.Value());
        if(!captured.HasValue())throw std::runtime_error(captured.FirstSummaryJa());surfaceBrep=captured.Value();}
    auto file=V2DocumentOpen::FileForSave(w);base::DeterministicIdGenerator ids(900000);
    domain::Feature frozen;frozen.id=ids.NextTyped<base::IdKind::Feature>();
    frozen.type=domain::FeatureType::FreezeDerived;frozen.displayName=warped?"ねじれ帯の面":"滑らかな壺の面";
    domain::FreezeDerivedDefinition definition;definition.frozenBrep=invalid?"invalid BRep":surfaceBrep;frozen.definition=definition;
    domain::Entity surface;surface.id=ids.NextTyped<base::IdKind::Entity>();surface.kind=domain::EntityKind::GuideSurface;
    surface.createdBy=frozen.id;surface.displayName=frozen.displayName;surface.editPolicy=domain::EditPolicy::Frozen;
    frozen.outputs.push_back({"surface",surface.id,surface.kind});
    file.snapshot.features.push_back(frozen);file.snapshot.entities.push_back(surface);
    domain::Feature thick;thick.id=ids.NextTyped<base::IdKind::Feature>();thick.type=domain::FeatureType::ThickenSurface;
    thick.displayName=warped?"ねじれ帯の厚み":"複雑な壺の厚み";thick.inputEntityIds={surface.id};
    domain::ThickenSurfaceDefinition td;td.surface=surface.id;td.thickness.value=.8;td.placement=2;thick.definition=td;
    domain::Entity part;part.id=ids.NextTyped<base::IdKind::Entity>();part.kind=domain::EntityKind::Part;
    part.createdBy=thick.id;part.displayName=thick.displayName;part.editPolicy=domain::EditPolicy::Derived;
    thick.outputs.push_back({"part",part.id,part.kind});file.snapshot.features.push_back(thick);file.snapshot.entities.push_back(part);
    return file;
}
bool ExerciseStop(V2MainWindow& w,int mode) {
    QTemporaryDir temp;if(!temp.isValid())return false;w.RunCommand("file.new");
    const auto oldPath=temp.filePath("original.kcd2"),input=temp.filePath("incoming.kcd2");
    w.SetPathChooser([oldPath](bool){return oldPath;});w.RunCommand("file.save_as");
    // Start with a saved empty document, then add an edit whose history must survive cancellation.
    if(!DrawRectangleByHand(w))return false;
    if(!Explain("select rectangle for source face",ClickOnAnyCurve(w,Qt::NoModifier)))return false;
    w.RunCommand("surface.create");if(!Explain("confirm source face",w.HandleToolKey(Qt::Key_Return,nullptr)))return false;
    w.SetMode(app::UiMode::Part);w.RunCommand("part.thicken");
    if(!Explain("old document contains a real solid",ClickOnAnyGuideSurface(w)&&w.ThickenDock().ClickConfirm()))return false;
    const auto before=Snapshot(w);
    w.RunCommand("edit.undo");const auto undo=Snapshot(w);w.RunCommand("edit.redo");
    if(!Explain("baseline Undo/Redo restores the document",Snapshot(w)==before&&undo!=before))return false;
    const auto cache=kernel::CachedShapeCount();const int shapes=w.KernelShapeCount();
    const auto baselineRevision=w.Session().GetDocument().Revision();
    if(!Write(input,HeavyFile(w,mode==2,mode==3)))return false;
    const auto inputBytes=io::ReadWholeFile(input.toStdString());
    if(mode==0){w.RunCommand("part.thicken");if(!Explain("old editor is armed before opening",w.ThickenShelfShown()))return false;}
    QTimer timer;timer.setInterval(5);QElapsedTimer running,total;total.start();bool stopped=false,timedOut=false;int ticks=0;
    QObject::connect(&timer,&QTimer::timeout,&w,[&]{
        auto* dialog=QApplication::activeModalWidget();if(!dialog||dialog->objectName()!="geometryJobDialog")return;++ticks;
        if(total.elapsed()>10000){timedOut=true;if(auto* child=dialog->findChild<QProcess*>("geometryJobProcess"))child->kill();return;}
        if(dialog->property("calculationPhase").toString().contains(QStringLiteral("複雑な壺の厚み"))&&!running.isValid())running.start();
        if(stopped||!running.isValid()||running.elapsed()<150)return;
        const auto report=qEnvironmentVariable("KACHACAD_JOB_REPORT_DIR");
        if(!report.isEmpty()){QDir().mkpath(report);dialog->grab().save(report+QString("/document-stop-%1.png").arg(mode));}
        if(mode==0){stopped=true;QKeyEvent escape(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);QApplication::sendEvent(dialog,&escape);}
        if(mode==1){auto* child=dialog->findChild<QProcess*>("geometryJobProcess");if(child){stopped=true;child->kill();}}
    });
    timer.start();w.SetPathChooser([input](bool){return input;});w.RunCommand("file.open");timer.stop();
    std::cout<<"document stop mode="<<mode<<", elapsed="<<total.elapsed()<<" ms, UI ticks="<<ticks<<'\n';
    std::cout<<"preserved: document="<<(Snapshot(w)==before)<<", revision="<<(w.Session().GetDocument().Revision()==baselineRevision)
        <<", cache="<<cache<<" -> "<<kernel::CachedShapeCount()<<", displayed shapes="<<shapes<<" -> "<<w.KernelShapeCount()<<'\n';
    const auto details=QStringLiteral("file open failure/cancel preserves the old document and cache: mode=%1, stopped=%2, timedOut=%3, ticks=%4, elapsedMs=%5, document=%6, revision=%7, cache=%8/%9, shapes=%10/%11, active=%12")
        .arg(mode).arg(stopped).arg(timedOut).arg(ticks).arg(total.elapsed()).arg(Snapshot(w)==before)
        .arg(w.Session().GetDocument().Revision()==baselineRevision).arg(cache).arg(kernel::CachedShapeCount())
        .arg(shapes).arg(w.KernelShapeCount()).arg(V2GeometryJob::Active());
    if(!Explain(details.toUtf8().constData(),(mode>=2||stopped)&&!timedOut&&ticks>0&&total.elapsed()<10000
        &&Snapshot(w)==before&&w.Session().GetDocument().Revision()==baselineRevision
        &&kernel::CachedShapeCount()==cache&&w.KernelShapeCount()==shapes&&!V2GeometryJob::Active()))return false;
    if(!Explain("input file remains byte identical",io::ReadWholeFile(input.toStdString()).Value()==inputBytes.Value()))return false;
    w.RunCommand("edit.undo");if(!Explain("original Undo remains usable",Snapshot(w)==undo))return false;
    w.RunCommand("edit.redo");if(!Explain("original Redo remains usable",Snapshot(w)==before))return false;
    bool asked=false;w.SetPathChooser([&](bool){asked=true;return QString();});w.RunCommand("file.save");
    if(!Explain("original save path remains in effect",!asked&&io::LoadDocument(io::ReadWholeFile(oldPath.toStdString()).Value()).HasValue()))return false;
    return Explain("a normal document opens after the failed attempt",w.OpenDocumentFile(oldPath)&&Snapshot(w)==before);
}
bool Cancel(V2MainWindow& w){return ExerciseStop(w,0);}
bool Crash(V2MainWindow& w){return ExerciseStop(w,1);}
bool Failure(V2MainWindow& w){return ExerciseStop(w,2);}
bool Unsupported(V2MainWindow& w){return ExerciseStop(w,3);}
bool PortableTitles(V2MainWindow& w)
{
    QTemporaryDir folder;
    if (!folder.isValid() || !w.ApplyManualState(QStringLiteral("select"))) return false;
    auto original = V2DocumentOpen::FileForSave(w);
    original.metadata.author = "author";
    original.metadata.description = "description";
    original.sideEntries.push_back({"extras/a.txt", "do not change"});
    struct TitleCase { QString title; bool replace; };
    const TitleCase inputs[] = {
        {"", true}, {"C:/old/file.kcd2", true}, {"d:\\nested\\name.kcd2", true},
        {"//server/share/file.KCD2", true}, {"\\\\server\\share\\file.kcd2", true},
        {"/tmp/sub/file.kcd2", true}, {"C:/日本語/外板.kcd2", true},
        {"E:\\a b/c d.KcD2", true}, {"\\\\?\\C:\\old\\body.kcd2", true},
        {"\\\\?\\UNC\\server\\folder\\name.kcd2", true}, {"/drawing.kcd2", true},
        {"組立 1/80", false}, {"A/B.kcd2", false}, {"original.kcd2", false},
        {"車体内側", false}, {"C:/chapter 1", false}, {"https://test.invalid/a.kcd2", false},
        {"file.kcd2 (試作)", false}, {"A:part.kcd2", false}, {" /text.kcd2", false},
        {"Section / 表題", false}, {"\\notes\\plan", false}
    };
    int n = 0;
    for (const auto& input : inputs) {
        original.metadata.title = input.title.toStdString();
        const auto source = folder.filePath(QStringLiteral("in%1.kcd2").arg(++n));
        const auto name = QStringLiteral("図面 %1.kcd2").arg(n);
        const auto path = folder.filePath(name);
        if (!Write(source, original) || !w.OpenDocumentFile(source)) return false;
        const auto before = io::ReadWholeFile(source.toStdString());
        w.SetPathChooser([path](bool) { return path; });
        w.RunCommand("file.save_as");
        w.SetPathChooser([](bool) { return QString(); });
        const auto after = io::ReadWholeFile(source.toStdString());
        const auto copy = io::ReadWholeFile(path.toStdString());
        if (!before.HasValue() || !after.HasValue() || before.Value() != after.Value() || !copy.HasValue()) return false;
        const auto saved = io::LoadDocument(copy.Value());
        auto expected = original;
        if (input.replace) expected.metadata.title = name.toStdString();
        if (!Explain("Save As writes a portable default and preserves custom titles, content and extras",
            saved.HasValue() && io::WriteDocumentJson(saved.Value()) == io::WriteDocumentJson(expected)
            && saved.Value().sideEntries.size() == 1 && saved.Value().sideEntries.front().data == "do not change"))
            return false;
    }
    return true;
}
bool Metadata(V2MainWindow& w) {
    QTemporaryDir temp;if(!temp.isValid()||!w.ApplyManualState(QStringLiteral("select")))return false;
    auto file=V2DocumentOpen::FileForSave(w);file.metadata={"saved title","saved author","saved description"};
    file.sideEntries.push_back({"extras/reference.txt","reference bytes"});
    file.uiState=io::JsonValue::Object({{"futureSetting",io::JsonValue::String("preserved")}});
    const auto path=temp.filePath("metadata.kcd2");if(!Write(path,file)||!w.OpenDocumentFile(path))return false;
    w.SetPathChooser([](bool){return QString();});w.RunCommand("file.save");
    const auto bytes=io::ReadWholeFile(path.toStdString());if(!bytes.HasValue())return false;
    const auto saved=io::LoadDocument(bytes.Value());if(!saved.HasValue())return false;
    return Explain("save after prepared open preserves editable history and unknown file data",io::WriteDocumentJson(saved.Value())==io::WriteDocumentJson(file)
        &&saved.Value().sideEntries.size()==1&&saved.Value().sideEntries.front().data=="reference bytes");
}
struct CacheScope {
    QByteArray previous=qgetenv("KACHACAD_DOCUMENT_CACHE_DIR");QTemporaryDir folder;
    CacheScope(){qputenv("KACHACAD_DOCUMENT_CACHE_DIR",folder.path().toUtf8());}
    ~CacheScope(){if(previous.isNull())qunsetenv("KACHACAD_DOCUMENT_CACHE_DIR");else qputenv("KACHACAD_DOCUMENT_CACHE_DIR",previous);}
};
bool SameMesh(const modeling::ShapeMesh& a,const modeling::ShapeMesh& b) {
    if(a.edges!=b.edges||a.isoLines!=b.isoLines||a.minimum!=b.minimum||a.maximum!=b.maximum
        ||a.closed!=b.closed||a.faceCount!=b.faceCount||a.triangles.size()!=b.triangles.size())return false;
    for(std::size_t i=0;i<a.triangles.size();++i) {
        const auto& x=a.triangles[i];const auto& y=b.triangles[i];
        if(x.points!=y.points||x.normal!=y.normal||x.vertexNormals!=y.vertexNormals||x.faceIndex!=y.faceIndex)return false;
    }
    return true;
}
bool OpenWithWorkerCacheStage(V2MainWindow& w, const QString& path, const QString& tracePath,
                              const QString& expectedStage)
{
    const auto previous = qgetenv("KACHACAD_OPEN_TRACE_DIR");
    if (!qputenv("KACHACAD_OPEN_TRACE_DIR", tracePath.toUtf8())) return false;
    const auto restoreTrace = qScopeGuard([&] {
        if (previous.isNull()) qunsetenv("KACHACAD_OPEN_TRACE_DIR");
        else qputenv("KACHACAD_OPEN_TRACE_DIR", previous);
    });
    if (!w.OpenDocumentFile(path)) return false;

    // Observe the worker's actual cache decision after it exits. A fast worker
    // can finish before the next modal progress timer tick.
    QStringList stages;
    for (const auto& entry : QDir(tracePath).entryInfoList({"load-*.jsonl"}, QDir::Files)) {
        QFile trace(entry.absoluteFilePath());
        if (!trace.open(QIODevice::ReadOnly)) return false;
        while (!trace.atEnd()) {
            const auto event = QJsonDocument::fromJson(trace.readLine()).object();
            if (event.value("scope").toString() != "worker") continue;
            const auto stage = event.value("stage").toString();
            if (stage == "read-cache-hit" || stage == "read-cache-miss") stages.append(stage);
        }
    }
    return Explain(("document worker cache stages: expected " + expectedStage + ", observed " + stages.join(", ")).toUtf8().constData(),
        stages == QStringList{expectedStage});
}
bool Cache(V2MainWindow& w) {
    CacheScope scope;if(!scope.folder.isValid())return false;
    w.RunCommand("file.new");if(!DrawRectangleByHand(w)||!ClickOnAnyCurve(w,Qt::NoModifier))return false;
    w.RunCommand("surface.create");if(!w.HandleToolKey(Qt::Key_Return,nullptr))return false;
    const auto path=scope.folder.filePath("model.kcd2");
    w.SetPathChooser([path](bool){return path;});w.RunCommand("file.save_as");
    const auto original=io::ReadWholeFile(path.toStdString());if(!original.HasValue())return false;
    const auto cached=V2DocumentCache::Read(original.Value());
    if(!Explain("saving seeds a complete calculation and display mesh cache",cached&&cached->meshes.size()==1
        &&w.Viewport().ShapeViews().size()==1&&SameMesh(cached->meshes.begin()->second,w.Viewport().ShapeViews().front().mesh)))return false;
    auto changed=V2DocumentOpen::FileForSave(w);changed.metadata.description="different file bytes";
    const auto bytes=io::SaveDocument(changed);
    if(!Explain("any source byte change invalidates cached result",bytes.HasValue()&&!V2DocumentCache::Read(bytes.Value())))return false;
    QElapsedTimer elapsed;
    elapsed.start();
    const bool opened = OpenWithWorkerCacheStage(w, path, scope.folder.filePath("warm-open-trace"), "read-cache-hit");
    std::cout<<"cached saved document open="<<elapsed.elapsed()<<" ms\n";
    if(!Explain("cache restores exact native shape with editable history",opened&&w.KernelShapeCount()==1&&w.RebuildProblems().isEmpty()))return false;
    if(!Explain("warm open restores all display triangles, face indices, normals and curves",w.Viewport().ShapeViews().size()==1
        &&SameMesh(cached->meshes.begin()->second,w.Viewport().ShapeViews().front().mesh)))return false;
    const auto cachePath=scope.folder.filePath(V2DocumentCache::Key(original.Value())+".bin");
    QFile corrupted(cachePath);if(!corrupted.open(QIODevice::ReadWrite)||!corrupted.seek(corrupted.size()-1))return false;
    const char byte=char(corrupted.read(1).at(0)^0x7f);corrupted.seek(corrupted.size()-1);corrupted.write(&byte,1);corrupted.close();
    if(!Explain("corrupted cache rejected before native restoration",!V2DocumentCache::Read(original.Value())))return false;
    elapsed.restart();
    const bool rebuilt = OpenWithWorkerCacheStage(w, path, scope.folder.filePath("cold-open-trace"), "read-cache-miss");
    std::cout<<"cold rebuild after cache corruption="<<elapsed.elapsed()<<" ms\n";
    return Explain("bad cache falls back to full reconstruction and leaves source intact",rebuilt&&w.KernelShapeCount()==1
        &&V2DocumentCache::Read(original.Value()).has_value()&&io::ReadWholeFile(path.toStdString()).Value()==original.Value());
}
bool TriangleTransferFormat(const QTemporaryDir& folder) {
    V2PreparedDocument data;
    modeling::MeshTriangle triangle;
    triangle.points={geometry::Vector3{1.125,-2.25,-0.0},{4.0,5.0,6.0},{-7.5,8.25,9.0}};
    triangle.normal={-.5,.25,.125};
    triangle.vertexNormals={geometry::Vector3{.125,.25,.5},{-.75,0.,.875},{1.,.25,-.125}};
    // The no-face sentinel and signed zero use their original wire encodings.
    auto& mesh=data.meshes["mesh"];
    mesh.triangles.push_back(triangle);
    const auto output=folder.filePath("triangle-format.bin");
    const QString token=QStringLiteral("mesh-validation");
    if(!WritePreparedDocument(output,token,data))return false;
    const auto readBytes=[](const QString& path) {
        QFile file(path);return file.open(QIODevice::ReadOnly)?file.readAll():QByteArray{};
    };
    QByteArray record;
    QDataStream legacy(&record,QIODevice::WriteOnly);
    legacy.setVersion(QDataStream::Qt_6_0);
    legacy.setFloatingPointPrecision(QDataStream::DoublePrecision);
    const auto writeVector=[&](const geometry::Vector3& value){legacy<<value.x<<value.y<<value.z;};
    for(const auto& point:triangle.points)writeVector(point);
    writeVector(triangle.normal);
    legacy<<static_cast<quint64>(triangle.faceIndex);
    for(const auto& normal:triangle.vertexNormals)writeVector(normal);
    const auto written=readBytes(output);
    const auto position=written.indexOf(record);
    const auto accept=[] {return true;};
    const auto opened=ReadPreparedDocument(output,token,accept);
    if(!Explain("triangle retains legacy transfer bytes, face index and vertex normals",record.size()==176
        && position>=0 && written.indexOf(record,position+1)<0 && opened.HasValue()
        && opened.Value()->meshes.contains("mesh") && SameMesh(mesh,opened.Value()->meshes.at("mesh"))))return false;

    QByteArray invalidValue;
    QDataStream invalid(&invalidValue,QIODevice::WriteOnly);
    invalid.setFloatingPointPrecision(QDataStream::DoublePrecision);
    invalid<<std::numeric_limits<double>::infinity();
    auto broken=written;
    broken.replace(position,invalidValue.size(),invalidValue);
    const auto writeTestBytes=[](const QString& path,const QByteArray& bytes) {
        QFile file(path);return file.open(QIODevice::WriteOnly)&&file.write(bytes)==bytes.size();
    };
    const auto invalidPath=folder.filePath("triangle-nonfinite.bin"),partialPath=folder.filePath("triangle-partial.bin");
    if(!Explain("truncated and non-finite triangle values fail to restore",
        writeTestBytes(invalidPath,broken)&&!ReadPreparedDocument(invalidPath,token,accept).HasValue()
        &&writeTestBytes(partialPath,written.left(position+7))&&!ReadPreparedDocument(partialPath,token,accept).HasValue()))return false;
    mesh.triangles.front().normal.x=std::numeric_limits<double>::infinity();
    if(!Explain("failed triangle serialization leaves the previous valid file intact",
        !WritePreparedDocument(output,token,data)&&readBytes(output)==written))return false;
    mesh.triangles.assign(200,triangle);
    if(!WritePreparedDocument(output,token,data))return false;
    int pulses=0;
    return Explain("reading a mesh still polls for cancellation within the triangle sequence",
        !ReadPreparedDocument(output,token,[&]{++pulses;return false;}).HasValue() && pulses==1);
}

bool CachePayloadToken(const QTemporaryDir& folder)
{
    const std::string source="cache payload identity fixture";
    V2PreparedDocument data;
    data.archive="same cache contents";
    const auto cold=folder.filePath("worker-cache-example.bin");
    const auto warm=folder.filePath("worker-cache-reopen.bin");
    const auto key=V2DocumentCache::Key(source);
    if(!WritePreparedDocument(cold,"initial-worker",data,V2PreparedFile::WorkerReply))return false;
    if(!Explain("cache rejects the wrong initial worker identity",
            !V2DocumentCache::StoreTransfer(source,cold,"different-worker")))return false;
    if(!V2DocumentCache::StoreTransfer(source,cold,"initial-worker"))return false;
    const auto manifestPath=folder.filePath(key+".json");
    QFile manifest(manifestPath);
    if(!manifest.open(QIODevice::ReadOnly))return false;
    auto info=QJsonDocument::fromJson(manifest.readAll()).object();
    manifest.close();
    if(!Explain("stored cache survives closing the original worker's lifetime",
            QFile::remove(cold)&&V2DocumentCache::Transfer(source,warm,"new-worker")))return false;
    const auto restored=ReadPreparedDocument(warm,"new-worker",[]{return true;});
    if(!Explain("transferred cached payload uses the current worker identity",
            restored.HasValue()&&restored.Value()->archive==data.archive
            &&!ReadPreparedDocument(warm,"initial-worker",[]{return true;}).HasValue()))return false;
    info["payloadToken"]="incorrect-token";
    if(!manifest.open(QIODevice::WriteOnly|QIODevice::Truncate))return false;
    const auto forged=QJsonDocument(info).toJson(QJsonDocument::Compact);
    const bool wrote=manifest.write(forged)==forged.size();
    manifest.close();
    return Explain("matching cache digest with a wrong payload identity is rejected",
        wrote&&!V2DocumentCache::HasMatchingPayload(source)&&!V2DocumentCache::Read(source)
        &&!V2DocumentCache::Transfer(source,warm,"wrong-cache"));
}

bool TransferValidation(V2MainWindow& w) {
    CacheScope scope;if(!scope.folder.isValid())return false;
    if(!TriangleTransferFormat(scope.folder)||!CachePayloadToken(scope.folder))return false;
    V2PreparedDocument data;data.archive=std::string(3*1024*1024,'x');
    const auto path=scope.folder.filePath("source.bin"),copy=scope.folder.filePath("copy.bin");
    if(!WritePreparedDocument(path,"source",data)||!CopyPreparedDocument(path,"source",copy,"destination"))return false;
    auto restored=ReadPreparedDocument(copy,"destination",[]{return true;});
    if(!Explain("retokened payload round-trips without changing data",restored.HasValue()&&restored.Value()->archive==data.archive
        &&!ReadPreparedDocument(copy,"source",[]{return true;}).HasValue()))return false;
    QFile output(copy);if(!output.open(QIODevice::ReadOnly))return false;const auto before=output.readAll();output.close();
    if(!Explain("wrong identity and cancellation never replace output",!CopyPreparedDocument(path,"wrong",copy,"destination")
        &&!CopyPreparedDocument(path,"source",copy,"destination",[]{return false;})))return false;
    int blocks=0;
    if(!Explain("cancellation after a copied block never commits partial output",!CopyPreparedDocument(path,"source",copy,"destination",[&]{return ++blocks<2;})&&blocks==2))return false;
    if(!output.open(QIODevice::ReadOnly)||output.readAll()!=before)return false;output.close();
    const auto temporary=scope.folder.filePath("worker-result.bin");
    const auto aborted=scope.folder.filePath("worker-cancelled.bin");
    const auto invalid=scope.folder.filePath("worker-invalid.bin");
    int workerBlocks=0;
    const auto mode=V2PreparedFile::WorkerReply;
    if(!Explain("cancelled worker copy never publishes partial data",
        !CopyPreparedDocument(path,"source",aborted,"destination",[&]{return ++workerBlocks<2;},mode)
        &&workerBlocks==2&&!QFile::exists(aborted)))return false;
    if(!Explain("worker reply preserves the durable transfer bytes",
        CopyPreparedDocument(path,"source",temporary,"destination",[]{return true;},mode)))return false;
    QFile reply(temporary);
    if(!reply.open(QIODevice::ReadOnly)||reply.readAll()!=before)return false;
    reply.close();
    if(!Explain("an existing worker result can still be safely replaced",
        WritePreparedDocument(temporary,"replacement",data,mode)
        &&ReadPreparedDocument(temporary,"replacement",[]{return true;}).HasValue()
        &&!ReadPreparedDocument(temporary,"destination",[]{return true;}).HasValue()))return false;
    if(!Explain("worker serialization publishes a readable result",WritePreparedDocument(aborted,"destination",data,mode)
        &&ReadPreparedDocument(aborted,"destination",[]{return true;}).HasValue()))return false;
    auto& mesh=data.meshes["invalid"];
    mesh.triangles.emplace_back().normal.x=std::numeric_limits<double>::infinity();
    if(!Explain("bad geometry never publishes a worker result",
        !WritePreparedDocument(invalid,"destination",data,mode)&&!QFile::exists(invalid)))return false;
    if(!Explain("worker cleanup removes intermediate files",
        QDir(scope.folder.path()).entryList({"worker-*.bin.*"},QDir::Files).isEmpty()))return false;
    QFile truncated(path);if(!truncated.open(QIODevice::ReadWrite)||!truncated.resize(4))return false;truncated.close();
    if(!Explain("truncated transfer header is rejected",!CopyPreparedDocument(path,"source",copy,"destination")))return false;
    w.RunCommand("file.new");if(!DrawRectangleByHand(w)||!ClickOnAnyCurve(w,Qt::NoModifier))return false;
    w.RunCommand("surface.create");if(!w.HandleToolKey(Qt::Key_Return,nullptr))return false;
    const auto model=scope.folder.filePath("model.kcd2");if(!Write(model,V2DocumentOpen::FileForSave(w))||!w.OpenDocumentFile(model))return false;
    const auto bytes=io::ReadWholeFile(model.toStdString());if(!bytes.HasValue())return false;
    const auto key=V2DocumentCache::Key(bytes.Value());const auto cachePath=scope.folder.filePath(key+".bin");
    QFile poisoned(cachePath);if(!poisoned.open(QIODevice::ReadWrite)||!poisoned.resize(poisoned.size()-1))return false;
    poisoned.seek(0);const auto content=poisoned.readAll();poisoned.close();
    QFile manifest(scope.folder.filePath(key+".json"));if(!manifest.open(QIODevice::ReadOnly))return false;
    auto info=QJsonDocument::fromJson(manifest.readAll()).object();manifest.close();
    if(info.value("key").toString()!=key||!manifest.open(QIODevice::WriteOnly|QIODevice::Truncate))return false;
    info["size"]=double(content.size());
    info["sha256"]=QString::fromLatin1(QCryptographicHash::hash(content,QCryptographicHash::Sha256).toHex());
    manifest.write(QJsonDocument(info).toJson());manifest.close();
    if(!Explain("matching SHA cannot legitimize malformed cache fields",!V2DocumentCache::Transfer(bytes.Value(),copy,"destination")))return false;
    if(!w.OpenDocumentFile(model))return false;
    auto badNative=V2DocumentCache::Read(bytes.Value());if(!badNative||badNative->guides.empty())return false;
    const auto expected = Snapshot(w);
    const auto handles = kernel::CachedShapeCount();
    const auto goodGuides = badNative->guides;
    auto& native=badNative->guides.begin()->second;if(native.empty())return false;native.back()^=1;
    if(!V2DocumentCache::Write(bytes.Value(),*badNative))return false;
    if(!Explain("matching outer hash cannot legitimize corrupted native shape bytes",
        V2DocumentCache::HasMatchingPayload(bytes.Value())&&!V2DocumentCache::Transfer(bytes.Value(),copy,"destination")))return false;
    QTemporaryDir traceDirectory;
    if (!traceDirectory.isValid()) return false;
    const auto previousTrace = qgetenv("KACHACAD_OPEN_TRACE_DIR");
    qputenv("KACHACAD_OPEN_TRACE_DIR", traceDirectory.path().toUtf8());
    const bool opened = w.OpenDocumentFile(model);
    if (previousTrace.isNull()) qunsetenv("KACHACAD_OPEN_TRACE_DIR");
    else qputenv("KACHACAD_OPEN_TRACE_DIR", previousTrace);
    QFile trace(traceDirectory.filePath(QStringLiteral("load-%1.jsonl").arg(QCoreApplication::applicationPid())));
    if (!trace.open(QIODevice::ReadOnly)) return false;
    const int expectedRetries = qEnvironmentVariableIsSet("KACHACAD_OPEN_KEEP_WORKER_CACHE_VALIDATION") ? 0 : 1;
    if (!Explain("a rejected reader cache causes one fresh rebuild",
            trace.readAll().count("\"stage\":\"rejected-cache-rebuild\"") == expectedRetries)) return false;
    const auto recovered = V2DocumentCache::Read(bytes.Value());
    return Explain("malformed cache falls back exactly, with no leaked native handles",
        opened && w.KernelShapeCount()==1 && kernel::CachedShapeCount()==handles && Snapshot(w)==expected
        && recovered && recovered->guides==goodGuides && io::ReadWholeFile(model.toStdString()).Value()==bytes.Value());
}
bool HiddenMesh(V2MainWindow& w) {
    CacheScope scope;if(!scope.folder.isValid())return false;
    w.RunCommand("file.new");if(!DrawRectangleByHand(w)||!ClickOnAnyCurve(w,Qt::NoModifier))return false;
    w.RunCommand("surface.create");if(!w.HandleToolKey(Qt::Key_Return,nullptr))return false;
    if(w.Viewport().ShapeViews().size()!=1)return false;
    auto file=V2DocumentOpen::FileForSave(w);
    // Compare against eager reconstruction of this same serialized definition,
    // rather than the interactive builder's permissible topology ordering.
    const auto visiblePath=scope.folder.filePath("visible.kcd2");
    if(!Write(visiblePath,file)||!w.OpenDocumentFile(visiblePath)||w.Viewport().ShapeViews().size()!=1)return false;
    const auto visibleBytes=io::ReadWholeFile(visiblePath.toStdString());if(!visibleBytes.HasValue())return false;
    const auto visibleData=V2DocumentCache::Read(visibleBytes.Value());if(!visibleData)return false;
    for(auto& entity:file.snapshot.entities)if(entity.kind==domain::EntityKind::GuideSurface)entity.visibility=domain::Visibility::Hidden;
    const auto path=scope.folder.filePath("hidden.kcd2");if(!Write(path,file)||!w.OpenDocumentFile(path))return false;
    const auto bytes=io::ReadWholeFile(path.toStdString());if(!bytes.HasValue())return false;
    const auto cached=V2DocumentCache::Read(bytes.Value());
    if(!Explain("hidden face keeps native geometry and history without eager display meshing",cached&&cached->guides.size()==1&&cached->guides==visibleData->guides&&cached->meshes.empty()&&w.KernelShapeCount()==1&&w.Viewport().ShapeViews().empty()))return false;
    w.RunCommand("view.show_all");
    // Remeshing that same transferred
    // native shape must be exact; a worker mesh can differ at sub-ulp edge ends.
    const auto restored=kernel::RestoreTransferShape(cached->guides.begin()->second);
    if(!restored.HasValue())return false;
    const auto eager=kernel::BuildShapeMesh(restored.Value(),0.0,8);kernel::ReleaseShape(restored.Value());
    if(!Explain("lazy and eager display meshes of the transferred native face are identical",eager.HasValue()
        &&w.Viewport().ShapeViews().size()==1&&SameMesh(eager.Value(),w.Viewport().ShapeViews().front().mesh)))return false;
    w.RunCommand("edit.undo");
    if(!Explain("Undo of visibility retains the native shape",w.Viewport().ShapeViews().empty()&&w.KernelShapeCount()==1))return false;
    return Explain("warm hidden read is still exact and source remains intact",w.OpenDocumentFile(path)&&w.Viewport().ShapeViews().empty()&&w.KernelShapeCount()==1&&io::ReadWholeFile(path.toStdString()).Value()==bytes.Value());
}
bool ParallelReadMode(V2MainWindow& w,bool withParts) {
    QTemporaryDir folder;if(!Explain("independent rebuild temporary folder",folder.isValid()))return false;w.RunCommand("file.new");
    if(!MakeCurvedGuideSurface(w))return false;
    if(withParts) {
    std::vector<geometry::CurveSegment> outline;
    const std::vector<geometry::Vector3> corners{{30,0,0},{40,0,0},{40,10,0},{30,10,0}};
    for(std::size_t i=0;i<corners.size();++i)outline.push_back(geometry::CurveSegment::MakeLine(corners[i],corners[(i+1)%corners.size()]).Value());
    const auto wire=w.Session().AddWire(outline,false,"independent source profile");
    if(!Explain("create independent source profile",wire.committed))return false;
    const bool reopened=w.SaveAndReopen(folder.filePath("independent-source.kcd2"));
    if(!Explain(("reopen independent source: "+w.StatusText().toStdString()).c_str(),reopened))return false;
    w.Viewport().SetSelection(app::SelectionSet{{wire.createdEntityIds.front()}});
    w.RunCommand("part.extrude");
    auto* distance=w.findChild<QDoubleSpinBox*>("extrudeDistance");if(distance)distance->setValue(3);
    const bool accepted=w.HandleToolKey(Qt::Key_Return,nullptr);
    if(!Explain(("independent source extrusion: parts="+std::to_string(CountOfKind(w,domain::EntityKind::Part))
        +"; "+w.StatusText().toStdString()).c_str(),accepted&&CountOfKind(w,domain::EntityKind::Part)==1))return false;
    }
    auto file=V2DocumentOpen::FileForSave(w);
    const auto source=std::find_if(file.snapshot.entities.begin(),file.snapshot.entities.end(),[](const auto& e){return e.kind==domain::EntityKind::GuideSurface;});
    if(!Explain("independent fixture retains guide surface",source!=file.snapshot.entities.end()))return false;
    const auto feature=std::find_if(file.snapshot.features.begin(),file.snapshot.features.end(),[&](const auto& f){return f.id==source->createdBy;});
    if(!Explain("guide surface retains feature",feature!=file.snapshot.features.end()))return false;base::DeterministicIdGenerator ids(940000);
    auto clone=*feature;auto entity=*source;clone.id=ids.NextTyped<base::IdKind::Feature>();entity.id=ids.NextTyped<base::IdKind::Entity>();
    entity.createdBy=clone.id;clone.outputs={{"surface",entity.id,entity.kind}};file.snapshot.features.push_back(clone);file.snapshot.entities.push_back(entity);
    if(withParts) {
    const auto part=std::find_if(file.snapshot.entities.begin(),file.snapshot.entities.end(),[](const auto& e){return e.kind==domain::EntityKind::Part;});
    const auto partFeature=part==file.snapshot.entities.end()?file.snapshot.features.end():
        std::find_if(file.snapshot.features.begin(),file.snapshot.features.end(),[&](const auto& f){return f.id==part->createdBy;});
    if(!Explain("extrusion retains saved feature",partFeature!=file.snapshot.features.end()))return false;
    auto partClone=*partFeature;auto partEntity=*part;partClone.id=ids.NextTyped<base::IdKind::Feature>();partEntity.id=ids.NextTyped<base::IdKind::Entity>();
    // Identical saved definitions encode successive outputs of one operation.
    // A different distance represents a second independent extrusion instead.
    std::get<domain::ExtrudeDefinition>(partClone.definition).distance.value=4;
    partEntity.createdBy=partClone.id;partClone.outputs={{"part",partEntity.id,partEntity.kind}};
    file.snapshot.features.push_back(partClone);file.snapshot.entities.push_back(partEntity);
    }
    const auto path=folder.filePath("independent.kcd2");if(!Explain("write independent rebuild fixture",Write(path,file)))return false;
    const auto original=io::ReadWholeFile(path.toStdString());if(!original.HasValue())return false;
    struct SerialFlag {QByteArray previous=qgetenv("KACHACAD_OPEN_SERIAL");~SerialFlag(){if(previous.isNull())qunsetenv("KACHACAD_OPEN_SERIAL");else qputenv("KACHACAD_OPEN_SERIAL",previous);}}flag;
    std::optional<V2PreparedDocument> serial,parallel;
    for(bool sequential:{true,false}) {
        CacheScope scope;if(!scope.folder.isValid())return false;
        if(sequential)qputenv("KACHACAD_OPEN_SERIAL","1");else qunsetenv("KACHACAD_OPEN_SERIAL");
        if(!Explain(("open independent fixture: "+w.StatusText().toStdString()).c_str(),w.OpenDocumentFile(path)))return false;
        auto data=V2DocumentCache::Read(original.Value());if(!Explain("read prepared independent fixture",data.has_value()))return false;
        (sequential?serial:parallel)=std::move(data);
    }
    if(!Explain("parallel cold read preserves exact native BRep, editable archive and curve correspondence",serial&&parallel&&serial->guides.size()==2
        &&serial->parts.size()==(withParts?2u:0u)&&serial->guides==parallel->guides&&serial->parts==parallel->parts&&serial->archive==parallel->archive
        &&serial->guideEdges.size()==parallel->guideEdges.size()&&serial->meshes.size()==parallel->meshes.size()))return false;
    for(const auto& [id,edges]:serial->guideEdges) {
        if(!parallel->guideEdges.contains(id)||edges.size()!=parallel->guideEdges.at(id).size())return false;
        for(std::size_t i=0;i<edges.size();++i){const auto& a=edges[i];const auto& b=parallel->guideEdges.at(id)[i];
            if(!Explain("parallel native boundaries retain curve types and exact parameters",a.Kind()==b.Kind()&&a.ControlPoints()==b.ControlPoints()
                &&a.Center()==b.Center()&&a.Normal()==b.Normal()&&a.ReferenceDirection()==b.ReferenceDirection()&&a.Radius()==b.Radius()
                &&a.StartAngleRad()==b.StartAngleRad()&&a.SweepAngleRad()==b.SweepAngleRad()))return false;}
    }
    for(const auto& [id,mesh]:serial->meshes)if(!Explain("parallel rebuild retains exact display triangles normals and face indices",parallel->meshes.contains(id)&&SameMesh(mesh,parallel->meshes.at(id))))return false;
    return Explain("parallel rebuild does not overwrite the user's model",io::ReadWholeFile(path.toStdString()).Value()==original.Value());
}
bool ParallelRead(V2MainWindow& w) {
    return ParallelReadMode(w,false)&&ParallelReadMode(w,true);
}
bool ForegroundRestore(V2MainWindow& w)
{
    CacheScope scope;
    if (!scope.folder.isValid()) return false;
    w.RunCommand("file.new");
    if (!DrawRectangleByHand(w) || !ClickOnAnyCurve(w, Qt::NoModifier)) return false;
    w.RunCommand("surface.create");
    if (!w.HandleToolKey(Qt::Key_Return, nullptr) || w.KernelShapeCount() != 1) return false;

    auto incoming = V2DocumentOpen::FileForSave(w);
    const auto& initial = incoming.snapshot;
    const auto source = std::find_if(initial.entities.begin(), initial.entities.end(),
        [](const auto& entity) { return entity.kind == domain::EntityKind::GuideSurface; });
    if (source == initial.entities.end()) return false;
    const auto feature = std::find_if(initial.features.begin(), initial.features.end(),
        [&](const auto& item) { return item.id == source->createdBy; });
    if (feature == initial.features.end()) return false;
    const auto exemplar = *source;
    const auto producer = *feature;
    base::DeterministicIdGenerator ids(960000);
    constexpr int count = 80;
    for (int i = 1; i < count; ++i) {
        auto entity = exemplar;
        auto clone = producer;
        clone.id = ids.NextTyped<base::IdKind::Feature>();
        entity.id = ids.NextTyped<base::IdKind::Entity>();
        entity.createdBy = clone.id;
        clone.outputs = {{"surface", entity.id, entity.kind}};
        incoming.snapshot.features.push_back(std::move(clone));
        incoming.snapshot.entities.push_back(std::move(entity));
    }
    const auto path = scope.folder.filePath("large-native.kcd2");
    if (!Write(path, incoming)) return false;
    const auto input = io::ReadWholeFile(path.toStdString());
    if (!input.HasValue() || !w.OpenDocumentFile(path) || w.KernelShapeCount() != count) return false;
    const auto expected = Snapshot(w);
    const auto views = w.Viewport().ShapeViews();
    if (!Explain("the cold open attaches every restored surface", views.size() == count)) return false;

    if (QThread::idealThreadCount() >= 4 && !qEnvironmentVariableIsSet("KACHACAD_OPEN_SERIAL")
        && !qEnvironmentVariableIsSet("KACHACAD_OPEN_FOREGROUND_SERIAL")) {
        w.RunCommand("file.new");
        if (!DrawRectangleByHand(w)) return false;
        const auto before = Snapshot(w);
        const auto handles = kernel::CachedShapeCount();
        bool responded = false;
        const auto reset = qScopeGuard([] { V2DocumentOpen::SetForegroundRestoreObserverForTest({}); });
        V2DocumentOpen::SetForegroundRestoreObserverForTest([&] {
            auto* job = QApplication::activeModalWidget();
            if (!job || responded || job->objectName() != "geometryJobDialog") return;
            auto* cancel = job->findChild<QPushButton*>("geometryJobCancel");
            if (!cancel || !cancel->isEnabled()) return;
            responded = true;
            cancel->click();
        });
        const bool opened = w.OpenDocumentFile(path);
        if (!Explain("cancelling foreground native restoration releases pending handles and preserves the document",
                responded && !opened && kernel::CachedShapeCount() == handles && Snapshot(w) == before
                    && !V2GeometryJob::Active())) return false;
    }
    if (!w.OpenDocumentFile(path) || Snapshot(w) != expected || w.KernelShapeCount() != count) return false;
    const auto& warm = w.Viewport().ShapeViews();
    return Explain("retry attaches the exact visible geometry and editable history", warm.size() == views.size()
        && std::equal(warm.begin(), warm.end(), views.begin(), [](const auto& a, const auto& b) {
            return a.entityId == b.entityId && a.surface == b.surface && SameMesh(a.mesh, b.mesh);
        }) && io::ReadWholeFile(path.toStdString()).Value() == input.Value());
}

void InteractionTiming(V2MainWindow& w,const char* label,ViewDirection direction=ViewDirection::Top) {
    auto& v=w.Viewport();w.resize(1500,950);QApplication::processEvents();
    v.SetViewDirection(direction);v.SetViewCenter({0,0,0});v.SetVisibleWidthMm(35);
    QImage image(v.size(),QImage::Format_ARGB32);
    for(bool profiles:{false,true}) {
        v.SetProfileRegionPicking(profiles);v.render(&image);
        std::vector<double> hover,paint;
        for(int i=0;i<24;++i) {
            QElapsedTimer timer;timer.start();
            v.HoverAt({v.width()*(.35+.012*i),v.height()*.5});
            hover.push_back(timer.nsecsElapsed()/1e6);timer.restart();v.render(&image);
            paint.push_back(timer.nsecsElapsed()/1e6);
        }
        for(auto* values:{&hover,&paint})std::sort(values->begin(),values->end());
        std::cout<<"interaction "<<label<<" profiles="<<profiles
            <<" triangles="<<v.ShapeTriangleCount()<<" hover median/p95 ms="<<hover[12]<<"/"<<hover[22]
            <<" paint median/p95 ms="<<paint[12]<<"/"<<paint[22]<<std::endl;
    }
    v.SetProfileRegionPicking(false);
}
bool Interaction(V2MainWindow& w) {
    w.RunCommand("file.new");w.RunCommand("selection.activate");
    modeling::ShapeMesh mesh;mesh.faceCount=4;
    for(int y=0;y<100;++y)for(int x=0;x<100;++x) {
        const double a=-10+x*.2,b=-10+y*.2;
        for(auto points:{std::array<geometry::Vector3,3>{{{a,b,0},{a+.2,b,0},{a+.2,b+.2,0}}},
            std::array<geometry::Vector3,3>{{{a,b,0},{a+.2,b+.2,0},{a,b+.2,0}}}}) {
            modeling::MeshTriangle triangle;triangle.points=points;triangle.normal={0,0,1};
            triangle.faceIndex=x/25;mesh.triangles.push_back(triangle);
        }
    }
    modeling::RefreshBounds(mesh);base::DeterministicIdGenerator ids(910000);
    const auto id=ids.NextTyped<base::IdKind::Entity>();
    w.Viewport().SetShapeViews({{id,mesh,true}});
    InteractionTiming(w,"dense GPU");
    // An empty image must not force the depth-composited software path.
    w.Viewport().SetImageViews({V2ImageView{}});InteractionTiming(w,"dense image path");
    w.Viewport().SetImageViews({});w.Viewport().SetShapeViews({});
    const SoftwareRendererScope software;
    V2Viewport v(w.Session());v.resize(900,600);v.SetShapeViews({{id,std::move(mesh),true}});
    v.SetViewDirection(ViewDirection::Top);v.SetVisibleWidthMm(30);v.SetProfileRegionPicking(true);
    v.SetImageViews({V2ImageView{}});QImage first(v.size(),QImage::Format_ARGB32),second=first;
    v.HoverAt({420,300});v.render(&first);
    const auto initial=v.InteractionCounts();
    v.render(&second);const bool identical=first==second;
    v.HoverAt({425,300});v.render(&second);const auto reused=v.InteractionCounts();
    if(!Explain("unchanged face reuses exact raster and immutable partitions",identical
        &&initial.rasterizations==reused.rasterizations&&initial.facePartitions==reused.facePartitions
        &&reused.meshTraversals==initial.meshTraversals+1))return false;
    v.HoverAt({600,300});v.render(&second);
    if(!Explain("face hover changes color without repartitioning geometry",first!=second
        &&v.InteractionCounts().facePartitions==initial.facePartitions))return false;
    const auto invalidates=[&](auto change){const auto before=v.InteractionCounts().rasterizations;
        change();v.render(&second);return v.InteractionCounts().rasterizations==before+1;};
    if(!Explain("camera, roles, images and analysis invalidate software layer",invalidates([&]{v.SetVisibleWidthMm(31);})
        &&invalidates([&]{v.SetFaceRoleColors({{id,0,QColor(Qt::red)}});})
        &&invalidates([&]{v.SetImageViews({V2ImageView{}});})
        &&invalidates([&]{v.SetAnalysisViews({});})))return false;
    V2ImageView image;image.image={1,1,{0xff00ff00u},1};
    modeling::ImageTriangle triangle;triangle.mesh.points={geometry::Vector3{-8,-8,1},{8,-8,1},{0,8,1}};
    triangle.mesh.normal={0,0,1};image.triangles={triangle};
    v.SetImageViews({image});v.render(&first);image.image.pixels[0]=0xffff0000u;
    v.SetImageViews({image});v.render(&second);
    if(!Explain("replacement pasted image updates rendered pixels",first!=second))return false;
    auto display=v.DisplaySettingsNow();display.shapesVisible=false;
    if(!Explain("shape visibility invalidates raster",invalidates([&]{v.SetDisplaySettings(display);})))return false;
    display.shapesVisible=true;v.SetDisplaySettings(display);v.SetImageViews({});v.SetShapeViews({});
    return true;
}
bool ProfileCache(V2MainWindow& w) {
    QTemporaryDir temp;if(!temp.isValid())return false;
    w.RunCommand("file.new");
    w.Viewport().SetProfileRegionPicking(true,true);
    if(!Explain("new document has no stale profile regions",w.Viewport().ProfileRegionCount()==0))return false;
    w.Viewport().SetProfileRegionPicking(false);
    if(!DrawRectangleByHand(w))return false;
    auto& v=w.Viewport();v.SetProfileRegionPicking(true,true);
    if(!Explain("one visible rectangle is available",v.ProfileRegionCount()==1))return false;
    v.SetProfileRegionPicking(false);
    if(!DrawRectangleByHand(w))return false;
    v.SetProfileRegionPicking(false);v.SetProfileRegionPicking(true,true);
    if(!Explain("coincident source UUIDs stay independently selectable",v.ProfileRegionCount()==2))return false;
    const auto original=V2DocumentOpen::FileForSave(w);
    const auto originalPath=temp.filePath("original.kcd2"),changedPath=temp.filePath("same-ids.kcd2");
    if(!Write(originalPath,original))return false;
    auto root=QJsonDocument::fromJson(QByteArray::fromStdString(io::WriteDocumentJson(original))).object();
    QString featureId,entityId;
    for(const auto& entity:original.snapshot.entities)if(entity.kind==domain::EntityKind::Wire){
        entityId=QString::fromStdString(entity.id.ToString());
        featureId=QString::fromStdString(entity.createdBy.ToString());break;}
    auto features=root["features"].toArray();bool shifted=false;
    for(int i=0;i<features.size();++i){
        auto feature=features[i].toObject();if(feature["id"].toString()!=featureId)continue;
        auto definition=feature["definition"].toObject(),wire=definition["wire"].toObject();
        auto segments=wire["segments"].toArray();
        double low=std::numeric_limits<double>::max(),high=-low;
        for(const auto& value:segments)for(const char* end:{"start","end"}){
            const auto point=value.toObject()[end].toObject();
            low=std::min(low,point["x"].toDouble());high=std::max(high,point["x"].toDouble());}
        if(!(high>low)||segments.isEmpty())return false;
        for(int j=0;j<segments.size();++j){
            auto segment=segments[j].toObject();
            for(const char* end:{"start","end"}){auto point=segment[end].toObject();
                point["x"]=point["x"].toDouble()+(high-low)*.5;segment[end]=point;}
            segments[j]=segment;
        }
        wire["segments"]=segments;definition["wire"]=wire;feature["definition"]=definition;features[i]=feature;shifted=true;
    }
    if(!shifted)return false;
    root["features"]=features;
    const auto changed=io::ReadDocumentJson(QJsonDocument(root).toJson(QJsonDocument::Compact).toStdString());
    if(!changed.HasValue()||!Write(changedPath,changed.Value())||!w.OpenDocumentFile(changedPath))return false;
    v.SetProfileRegionPicking(true,true);
    if(!Explain("same UUIDs and revisions with moved geometry rebuild three overlap cells",v.ProfileRegionCount()==3))return false;
    auto entities=root["entities"].toArray();
    for(int i=0;i<entities.size();++i){auto entity=entities[i].toObject();
        if(entity["id"].toString()==entityId){entity["visibility"]="hidden";entities[i]=entity;}}
    root["entities"]=entities;
    const auto hidden=io::ReadDocumentJson(QJsonDocument(root).toJson(QJsonDocument::Compact).toStdString());
    const auto hiddenPath=temp.filePath("hidden.kcd2");
    if(!hidden.HasValue()||!Write(hiddenPath,hidden.Value())||!w.OpenDocumentFile(hiddenPath))return false;
    v.SetProfileRegionPicking(true,true);
    if(!Explain("visibility changes invalidate region reuse",v.ProfileRegionCount()==1))return false;
    if(!w.OpenDocumentFile(originalPath))return false;
    v.SetProfileRegionPicking(true,true);
    return Explain("restoring original source restores both independent profiles",v.ProfileRegionCount()==2);
}
bool OwnerRead(V2MainWindow& w) {
    CacheScope scope;const auto path=qEnvironmentVariable("KACHACAD_OWNER_OPEN_FILE");
    const auto original=io::ReadWholeFile(path.toStdString());if(!original.HasValue())return false;
    QElapsedTimer time;time.start();if(!w.OpenDocumentFile(path))return false;const auto cold=time.elapsed();
    const auto snapshot=Snapshot(w);const auto count=w.KernelShapeCount();
    time.restart();if(!w.OpenDocumentFile(path))return false;const auto warm=time.elapsed();
    std::cout<<"owner KCD read cold="<<cold<<" ms, reused="<<warm<<" ms, shapes="<<count<<std::endl;
    if(qEnvironmentVariableIsSet("KACHACAD_INTERACTION_TIMING")) {
        InteractionTiming(w,"owner model");InteractionTiming(w,"owner front",ViewDirection::Front);
        InteractionTiming(w,"owner isometric",ViewDirection::Isometric);
    }
    return Explain("owner read cache keeps native geometry, history and source bytes",Snapshot(w)==snapshot&&w.KernelShapeCount()==count
        &&w.RebuildProblems().isEmpty()&&io::ReadWholeFile(path.toStdString()).Value()==original.Value());
}

std::string CacheTestPrism(geometry::Vector3 start, double width, double height, double depth) {
    const std::array corners{start, start + geometry::Vector3{width,0,0},
        start + geometry::Vector3{width,height,0}, start + geometry::Vector3{0,height,0}};
    modeling::ExtrudeProfile profile;
    profile.closed = true;
    for (std::size_t i=0;i<corners.size();++i)
        profile.segments.push_back(geometry::CurveSegment::MakeLine(corners[i],corners[(i+1)%corners.size()]).Value());
    modeling::ExtrudeRequest request;
    request.profiles = {std::move(profile)};
    request.directionMode = modeling::ExtrudeDirectionMode::WorldZ;
    request.distanceMm = depth;
    request.outputs.part = true;
    const geometry::GeometryTolerance tolerance;
    const auto plan=modeling::AnalyzeExtrudeRequest(request,tolerance);
    if (!plan.HasValue()) return {};
    const auto result=kernel::BuildExtrude(request,plan.Value(),tolerance);
    if (!result.HasValue()) return {};
    const auto clean=qScopeGuard([&] { for (const auto& part:result.Value().parts) kernel::ReleaseShape(part.handle); });
    if (result.Value().parts.size()!=1) return {};
    const auto captured=kernel::CaptureOutputShape(result.Value().parts.front().handle);
    return captured.HasValue() ? captured.Value() : std::string{};
}

bool OpenBooleanRevision(V2MainWindow& w, const QString& path, const QString& tracePath,
    base::EntityId output, bool expectReuse, double expectedVolume) {
    if (!OpenWithWorkerCacheStage(w,path,tracePath,"read-cache-miss")) return false;
    QStringList events;
    for (const auto& entry : QDir(tracePath).entryInfoList({"load-*.jsonl"}, QDir::Files)) {
        QFile trace(entry.absoluteFilePath());
        if (!trace.open(QIODevice::ReadOnly)) return false;
        while (!trace.atEnd()) {
            const auto event=QJsonDocument::fromJson(trace.readLine()).object();
            if (event.value("scope").toString()!=QStringLiteral("rebuild")) continue;
            const auto stage=event.value("stage").toString();
            if (stage.endsWith("-kind-3") || stage.endsWith("-kind-3-cache")) events.append(stage);
        }
    }
    if (!Explain("Boolean reuse matches its transitive geometry history",events.size()==1
        && events.front().endsWith("-cache")==expectReuse)) return false;
    const auto source=io::ReadWholeFile(path.toStdString());
    const auto payload=source.HasValue() ? V2DocumentCache::Read(source.Value()) : std::nullopt;
    if (!payload || !payload->parts.contains(output.ToString())) return false;
    const auto solid=kernel::RestoreTransferShape(payload->parts.at(output.ToString()));
    if (!solid.HasValue()) return false;
    const auto held=qScopeGuard([&] { kernel::ReleaseShape(solid.Value()); });
    const auto volume=kernel::ShapeVolume(solid.Value());
    return Explain("saved Boolean result uses the actual cutter position", volume.HasValue()
        && std::abs(volume.Value()-expectedVolume)<1e-7 && w.RebuildProblems().isEmpty());
}

bool BooleanRevisionCache(V2MainWindow& w) {
    CacheScope cache;
    if (!cache.folder.isValid()) return false;
    w.RunCommand("file.new");
    auto doc=V2DocumentOpen::FileForSave(w);
    base::DeterministicIdGenerator ids(950000);
    const auto add=[&](auto recipe, domain::FeatureType type, std::vector<base::EntityId> inputs, const char* name) {
        domain::Feature feature;
        feature.id=ids.NextTyped<base::IdKind::Feature>();
        feature.displayName=name;
        feature.type=type;
        feature.inputEntityIds=std::move(inputs);
        feature.definition=std::move(recipe);
        domain::Entity entity;
        entity.id=ids.NextTyped<base::IdKind::Entity>();
        entity.kind=domain::EntityKind::Part;
        entity.createdBy=feature.id;
        entity.displayName=name;
        entity.editPolicy=type==domain::FeatureType::FreezeDerived ? domain::EditPolicy::Frozen : domain::EditPolicy::Derived;
        feature.outputs.push_back({"part",entity.id,entity.kind});
        doc.snapshot.features.push_back(std::move(feature));
        doc.snapshot.entities.push_back(entity);
        return entity.id;
    };
    domain::FreezeDerivedDefinition stock, cutter;
    stock.frozenBrep=CacheTestPrism({0,0,0},10.,10.,4.);
    cutter.frozenBrep=CacheTestPrism({2,2,-1},4.,4.,6.);
    if (stock.frozenBrep.empty() || cutter.frozenBrep.empty()) return false;
    const auto base=add(stock,domain::FeatureType::FreezeDerived,{},"Boolean stock");
    const auto die=add(cutter,domain::FeatureType::FreezeDerived,{},"Tool geometry");
    domain::TransformPartDefinition move;
    move.method=1;
    move.source=die;
    move.vectorArgument={.5,0,0};
    const auto tool=add(move,domain::FeatureType::TransformPart,{die},"Positioned tool");
    domain::BooleanDefinition cut;
    cut.mode=1;
    cut.targets={base};
    cut.tools={tool};
    const auto result=add(cut,domain::FeatureType::Boolean,{base,tool},"Boolean result");

    const auto original=cache.folder.filePath("original.kcd2");
    const auto renamed=cache.folder.filePath("label.kcd2");
    const auto edited=cache.folder.filePath("tool-location.kcd2");
    if (!Write(original,doc) || !OpenBooleanRevision(w,original,cache.folder.filePath("cold"),result,false,336.)) return false;
    doc.snapshot.entities.back().displayName="Renamed result";
    if (!Write(renamed,doc) || !OpenBooleanRevision(w,renamed,cache.folder.filePath("renamed"),result,true,336.)) return false;
    std::get<domain::TransformPartDefinition>(doc.snapshot.features[doc.snapshot.features.size()-2].definition).vectorArgument.x=5.;
    return Write(edited,doc) && OpenBooleanRevision(w,edited,cache.folder.filePath("edited"),result,false,352.);
}
}
std::vector<SelfTestCase> DocumentOpenCases(){std::vector<SelfTestCase> cases{
    {"HP-OPEN-01 Escape cancels saved vessel history with an armed editor and preserves Undo",Cancel},
    {"HP-OPEN-02 crashed rebuild preserves document path and permits retry",Crash},
    {"HP-OPEN-03 invalid rebuilt geometry preserves original document",Failure},
    {"HP-OPEN-04 prepared open preserves metadata and unknown archive entries",Metadata},
    {"HP-OPEN-PORTABLE Save As omits folders from default titles across platforms",PortableTitles},
    {"HP-OPEN-05 unsupported warped history preserves the old document",Unsupported},
    {"HP-OPEN-06 saved native cache, invalidation and corruption recovery",Cache},
    {"HP-OPEN-07 hidden native shapes mesh on first visibility",HiddenMesh},
    {"HP-OPEN-08 parallel independent surfaces match serial cold rebuild",ParallelRead},
    {"HP-OPEN-09 prepared transfer identities cancellation and poisoned cache",TransferValidation},
    {"HP-OPEN-10 cancellation during foreground restoration releases the prepared shapes",ForegroundRestore},
    {"HP-OPEN Boolean cache follows transitive cutter geometry across document revisions",BooleanRevisionCache},
    {"HP-PERF-01 dense face hover and image compositing",Interaction},
    {"HP-PROFILE-CACHE source identity geometry visibility and reload",ProfileCache}};
    if(qEnvironmentVariableIsSet("KACHACAD_OWNER_OPEN_FILE"))cases.push_back({"HP-OPEN-OWNER actual KCD load timing",OwnerRead});return cases;}
}
