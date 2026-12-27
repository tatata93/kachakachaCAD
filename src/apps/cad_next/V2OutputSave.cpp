#include "V2Calculation.h"
#include <QChar>
#include <QString>
#include <QStringView>
#include "V2DocumentOpen.h"
#include "V2OutputTool.h"
#include "V2OutputMergeTarget.h"
#include "V2MainWindow.h"
#include "kachakacha/app/DocumentIds.h"
#include "kachakacha/document/Commands.h"
#include "kachakacha/io/DocumentFile.h"
#include "kachakacha/io/AtomicFile.h"
#include "kachakacha/io/Zip.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctSolidExport.h"
#include <QComboBox>
#include <QFileInfo>
#include <QLabel>
#include <QPushButton>
#include <algorithm>
using namespace kachakacha::v2;
namespace {
std::string PartStlFilename(const std::string& displayName, std::size_t number)
{
    auto label = QString::fromStdString(displayName).trimmed().left(120);
    if (!label.isEmpty() && label.back().isHighSurrogate()) label.chop(1);
    for (QChar& character : label) {
        if (character.unicode() < 32 || QStringView(u"<>:\"/\\|?*").contains(character))
            character = u'_';
    }
    if (label.isEmpty()) label = QStringLiteral("部品");
    // Numbering keeps equal labels unique, including on case-insensitive filesystems.
    return QStringLiteral("%1_%2.stl").arg(qulonglong(number), 4, 10, u'0').arg(label).toStdString();
}

base::Result<std::string> BuildPartStlArchive(const std::vector<V2OutputAsset>& parts, double deflection)
{
    using Out = base::Result<std::string>;
    const io::ZipLimits limits;
    if (parts.empty() || parts.size() > limits.maximumEntryCount)
        return Out::Failure(base::MakeError("EXP-STL-ZIP", "一括保存する部品数を確認してください。"));

    std::vector<io::ZipEntry> entries;
    entries.reserve(parts.size());
    std::uint64_t totalBytes = 0;
    for (const auto& part : parts) {
        const auto stl = kernel::BuildBinaryStl(part.shape, deflection);
        if (!stl.HasValue()) {
            auto error = stl.FirstDiagnostic();
            error.detailsJa = part.entity.displayName + "\n" + error.detailsJa;
            return Out::Failure(std::move(error));
        }
        const auto size = stl.Value().size();
        if (size > limits.maximumEntryBytes || size > limits.maximumTotalBytes - totalBytes)
            return Out::Failure(base::MakeError("EXP-STL-ZIP", "一括保存するSTLの容量が上限を超えました。",
                "部品を分けて保存してください。"));
        totalBytes += size;
        entries.push_back({PartStlFilename(part.entity.displayName, entries.size() + 1), stl.Value()});
    }
    return io::WriteZip(entries);
}

base::Result<domain::Feature> OutputFeature(const V2OutputAsset& asset,base::IdGenerator& ids,domain::Entity& entity) {
    using Out=base::Result<domain::Feature>;
    entity=asset.entity;entity.id=ids.NextTyped<base::IdKind::Entity>();entity.groupId.reset();entity.generatedFrom.reset();entity.revision=0;entity.visibility=domain::Visibility::Visible;
    domain::Feature feature;feature.id=ids.NextTyped<base::IdKind::Feature>();feature.displayName=entity.displayName;
    entity.createdBy=feature.id;feature.outputs.push_back({"output",entity.id,entity.kind});
    if(entity.kind==domain::EntityKind::Part || entity.kind==domain::EntityKind::GuideSurface){
        const auto brep=kernel::CaptureOutputShape(asset.shape);if(!brep.HasValue())return Out::Failure(brep.Diagnostics());
        domain::FreezeDerivedDefinition frozen;frozen.frozenBrep=brep.Value();feature.definition=frozen;feature.type=domain::FeatureType::FreezeDerived;entity.editPolicy=domain::EditPolicy::Frozen;
    }else if(entity.kind==domain::EntityKind::Wire){domain::CreateWireDefinition wire;wire.segments=asset.curves;wire.construction=entity.construction;
        for(std::size_t i=0;i<wire.segments.size();++i)wire.segmentIds.push_back(ids.NextTyped<base::IdKind::Segment>());
        feature.definition=wire;feature.type=domain::FeatureType::CreateWire;entity.editPolicy=domain::EditPolicy::Source;
    }else if(entity.kind==domain::EntityKind::Point){domain::CreatePointDefinition point;point.positionMm=asset.frame.origin;feature.definition=point;feature.type=domain::FeatureType::CreatePoint;entity.editPolicy=domain::EditPolicy::Source;
    }else if(entity.kind==domain::EntityKind::WorkPlane){domain::CreateWorkPlaneDefinition plane;plane.origin=asset.frame.origin;plane.normal=asset.frame.normal;plane.uDirection=asset.frame.xDirection;feature.definition=plane;feature.type=domain::FeatureType::CreateWorkPlane;entity.editPolicy=domain::EditPolicy::Source;
    }else return Out::Failure(base::MakeError("EXP-P003","この種類は独立コピーにできません。",entity.displayName));
    return Out::Success(std::move(feature));
}
bool AppendOutputs(document::Document& document,base::IdGenerator& ids,const std::vector<V2OutputAsset>& assets,QString& error) {
    document::Document::Transaction transaction(document,"選択形状を出力");
    for(const auto& asset:assets){domain::Entity entity;const auto feature=OutputFeature(asset,ids,entity);
        if(!feature.HasValue()){error=QString::fromStdString(feature.FirstSummaryJa());return false;}
        const auto added=document.Run(document::AddFeatureCommand(feature.Value(),{entity},"独立コピー"));
        if(!added.committed){error=QStringLiteral("独立コピーを文書に追加できません。");return false;}}
    return transaction.Commit();
}
base::Result<std::string> MergedArchive(io::DocumentFile file,const document::DocumentSnapshot& source,
    const std::vector<V2OutputAsset>& assets,const std::string& title) {
    using Out=base::Result<std::string>;base::DeterministicIdGenerator ids;
    app::AdvanceIdsPastDocument(ids,file.snapshot);app::AdvanceIdsPastDocument(ids,source);
    base::RandomIdGenerator documentIds;file.snapshot.id=documentIds.NextTyped<base::IdKind::Document>();
    document::Document document(file.snapshot.id);const auto problems=document.ResetTo(file.snapshot);
    if(std::any_of(problems.begin(),problems.end(),[](const auto& d){return d.IsError();}))return Out::Failure(problems);
    QString error;if(!AppendOutputs(document,ids,assets,error))return Out::Failure(base::MakeError("EXP-P004",error.toStdString()));
    file.snapshot=document.Snapshot();file.metadata.title=title;return io::SaveDocument(file);
}
}
bool V2OutputTool::CopyIntoDocument() {
    // Independent points, planes and wires introduce fresh UUIDs. Existing
    // native shapes cannot depend on them and must keep their cached geometry.
    const bool nativeOutput=std::any_of(prepared_.begin(),prepared_.end(),[](const auto& asset){
        return asset.entity.kind==domain::EntityKind::Part||asset.entity.kind==domain::EntityKind::GuideSurface;
    });
    QString error;if(!AppendOutputs(window_.session_->GetDocument(),*window_.ids_,prepared_,error)){SetProblem(error);return false;}
    window_.AdoptCurrentDocument();if(nativeOutput)window_.RebuildKernelShapes();window_.RefreshShapeViews();window_.SetStatus(QStringLiteral("選んだ形状の独立コピーを作成しました。元の対象は残しています。"));return true;
}
bool V2OutputTool::SaveTo(const QString& path) {
    return SaveOutput(path, false);
}
bool V2OutputTool::SaveOutput(QString path, bool chooseStepPath) {
    if (chooseStepPath && format_->currentIndex() != 1) return false;
    if(window_.session_->GetDocument().Revision()!=revision_ || window_.session_->GetDocument().Snapshot().id!=documentId_){SetProblem(QStringLiteral("文書が変更されています。対象を取り込み直してプレビューを確認してください。"));return false;}
    RefreshPreview();if(!save_->isEnabled())return false;
    const auto validDestination = [&] {
        if(path.isEmpty())return false;
        if(!window_.documentPath_.isEmpty() && QFileInfo(path).absoluteFilePath().compare(QFileInfo(window_.documentPath_).absoluteFilePath(),Qt::CaseInsensitive)==0){SetProblem(QStringLiteral("現在開いているKCDを出力先に上書きできません。別名にしてください。"));return false;}
        return true;
    };
    if (!chooseStepPath && format_->currentIndex()!=3 && !validDestination()) return false;
    if(!EnsurePrepared())return false;
    if(format_->currentIndex()==3)return CopyIntoDocument();
    if(format_->currentIndex()==4)return MergeIntoNewDocument(path);
    std::string bytes;
    std::vector<base::Diagnostic> warnings;
    if (format_->currentIndex() == PartStlArchiveFormat) {
        const auto archive = V2Calculation::Call(nullptr, "部品ごとのSTLを生成して検査しています…",
            BuildPartStlArchive, prepared_, stlDeflection_->currentData().toDouble());
        if (!archive.HasValue()) {
            SetProblem(QString::fromStdString(archive.FirstSummaryJa() + "\n" + archive.FirstDetailsJa()));
            return false;
        }
        bytes = archive.Value();
    } else if(format_->currentIndex()==2){auto settings=window_.session_->GetDocument().Snapshot().settings;settings.activeGroupId.reset();
        document::Document document(window_.ids_->NextTyped<base::IdKind::Document>(),settings);QString error;
        if(!AppendOutputs(document,*window_.ids_,prepared_,error)){SetProblem(error);return false;}
        io::DocumentFile file;file.snapshot=document.Snapshot();file.metadata.title=QFileInfo(path).fileName().toStdString();
        const auto archive=io::SaveDocument(file);if(!archive.HasValue()){SetProblem(QString::fromStdString(archive.FirstMessageJa()));return false;}bytes=archive.Value();
    }else {std::vector<modeling::KernelShapeHandle> shapes;std::vector<V2OutputAsset> curveOwners;
        for(const auto& asset:prepared_){if(!asset.curves.empty()){const auto shape=kernel::OutputCurveShape(asset.curves);if(!shape.HasValue()){SetProblem(QString::fromStdString(shape.FirstSummaryJa()));return false;}shapes.push_back(shape.Value());V2OutputAsset owner;owner.OwnShape(shape.Value());curveOwners.push_back(std::move(owner));}else shapes.push_back(asset.shape);}
        const auto content=format_->currentIndex()==0?V2Calculation::Call(nullptr, "STLを生成して検査しています…",
        [](const auto&... values) { return kachakacha::v2::kernel::OutputStl(values...); },
        shapes, stlDeflection_->currentData().toDouble()):V2Calculation::Call(nullptr,"STEPを生成して検査しています…",
        [](const auto& values){return kachakacha::v2::kernel::OutputStep(values);},shapes);
        if(!content.HasValue()){SetProblem(QString::fromStdString(content.FirstSummaryJa()+"\n"+content.FirstDetailsJa()));return false;}
        bytes=content.Value();warnings=content.Diagnostics();}
    const bool referenceOnly = std::any_of(warnings.begin(), warnings.end(),
        [](const auto& diagnostic) { return diagnostic.code == "EXP-W003"; });
    if (chooseStepPath) {
        path = ChooseDestination(QStringLiteral("step"), referenceOnly);
        if (!validDestination()) return false;
    }
    if (window_.session_->GetDocument().Revision() != revision_ ||
        window_.session_->GetDocument().Snapshot().id != documentId_) {
        SetProblem(QStringLiteral("文書が変更されました。対象を取り込み直してください。"));
        return false;
    }
    const auto written=io::WriteFileAtomically(V2DocumentOpen::NativeArchivePath(path),bytes);
    if(!written.HasValue()){SetProblem(QString::fromStdString(written.FirstMessageJa()));return false;}
    auto message = QStringLiteral("プレビューした%1個の形状を%2へ出力しました。").arg(prepared_.size()).arg(path);
    if (!warnings.empty()) {
        window_.ReportDiagnostics(warnings);
        message.prepend(QString::fromStdString(warnings.front().summaryJa) + QStringLiteral(" "));
    }
    if (referenceOnly) message.prepend(QStringLiteral("【参考専用・工作不可】"));
    window_.SetStatus(message);return true;
}
bool V2OutputTool::MergeIntoNewDocument(const QString& path) {
    QString error;if(!mergeTarget_->CheckUnchanged(error)){SetProblem(error);return false;}
    const auto resolved=[](const QString& value){const QFileInfo info(value);return info.exists()?info.canonicalFilePath():info.absoluteFilePath();};
    const auto destination=resolved(path);
    for(const auto& source:{mergeTarget_->Path(),window_.documentPath_})if(!source.isEmpty()&&destination.compare(resolved(source),Qt::CaseInsensitive)==0){
        SetProblem(QStringLiteral("元のファイルへ上書きできません。新しい名前で保存してください。"));return false;}
    const auto archive=V2Calculation::Call(this,"文書を組み合わせて検査しています…",MergedArchive,
        mergeTarget_->File(),window_.session_->GetDocument().Snapshot(),prepared_,QFileInfo(path).fileName().toStdString());
    if(!archive.HasValue()){SetProblem(QString::fromStdString(archive.FirstMessageJa()));return false;}
    if(window_.session_->GetDocument().Revision()!=revision_||window_.session_->GetDocument().Snapshot().id!=documentId_){
        SetProblem(QStringLiteral("計算中に文書が変わりました。対象を取り込み直してください。"));return false;}
    if(!mergeTarget_->CheckUnchanged(error)){SetProblem(error);return false;}
    const auto written=io::WriteFileAtomically(V2DocumentOpen::NativeArchivePath(path),archive.Value());
    if(!written.HasValue()){SetProblem(QString::fromStdString(written.FirstMessageJa()));return false;}
    window_.SetStatus(QStringLiteral("%1へ%2個を追加した文書を%3に保存しました。両原本は保持しています。").arg(mergeTarget_->Description()).arg(prepared_.size()).arg(path));return true;
}
