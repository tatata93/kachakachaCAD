#include "V2SelfTest.h"
#include "V2MainWindow.h"
#include "V2EntityTree.h"
#include "V2OutputTool.h"
#include "V2ExportDock.h"
#include "V2OperationPanelHost.h"
#include "V2OutputPreview.h"
#include "V2PatternDock.h"
#include "V2FabricationMaterial.h"
#include "kachakacha/io/AtomicFile.h"
#include "kachakacha/io/DocumentFile.h"
#include "kachakacha/io/Zip.h"
#include "kachakacha/document/Commands.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/app/ExtrudeOptions.h"
#include "kachakacha/app/ExtrudePlan.h"
#include "kachakacha/app/GroupTree.h"
#include "kachakacha/geometry/WireChain.h"
#include "kachakacha/view/PatternView.h"
#include <QColor>
#include <QCheckBox>
#include <QLineEdit>
#include <QSpinBox>
#include <QCoreApplication>
#include <QEvent>
#include <QImage>
#include "kachakacha/kernel/OcctTessellate.h"
#include <QString>
#include <QPointF>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QApplication>
#include <QDir>
#include <QPixmap>
#include <algorithm>
#include <QWidget>
#include <QTemporaryDir>
#include <QComboBox>
#include <QListWidget>
#include <QDialog>
#include <QPushButton>
#include <QSize>
#include <QToolButton>
#include <cmath>
#include <optional>
#include <string>
#include <QElapsedTimer>
#include <QPointer>
#include <QScopeGuard>
#include <QJsonObject>
#include <QJsonDocument>
#include <QFile>
#include <QIODevice>
#include <iostream>
namespace kachakacha::v2::selftest {
std::vector<SelfTestCase> OutputMergeCases();

QString OutputFixtureFolder(const QString& root)
{
#ifdef Q_OS_WIN
    auto path = root;
    while (path.size() < 280) path += QStringLiteral("/深い場所の出力フォルダー");
    return QDir().mkpath(path) ? path : QString();
#else
    return root;
#endif
}

namespace {
bool CheckPatternPrintSettings(exporters::PatternPage page)
{
    for (auto& c : page.curves) c.ownerPanelIndex=0;
    auto second=page;
    for (auto& c : second.curves) c.ownerPanelIndex=1;
    second.curves.push_back({exporters::PatternLine::Outline,
        geometry::CurveSegment::MakeLine({60,10,0},{85,28,0}).Value(),false,"third",2});
    V2PatternDock dock(nullptr);
    dock.SetPages({page,second},{1,2,3});
    auto* enable=dock.findChild<QCheckBox*>("patternPrintMarks");
    auto* sheet=dock.findChild<QSpinBox*>("patternFirstSheet");
    auto* numbers=dock.findChild<QLineEdit*>("patternPartNumbers");
    if (!enable || !sheet || !numbers || dock.MarksEnabled()) return false;
    enable->click();
    sheet->setValue(23);
    numbers->setText("29,26,27");
    auto partial=second;
    partial.curves.pop_back();
    const auto subset=dock.ForPrint({partial});
    if (!subset.HasValue()) return false;
    const auto& curves=subset.Value().front().curves;
    auto has=[&](const char* name) {
        return std::any_of(curves.begin(),curves.end(),[&](const auto& c){return c.label==name;});
    };
    if (!Explain("selected part keeps sheet 24 and printed number 26 after page filtering",
            has("B24") && has("P26") && !has("B23") && !has("P27") && !has("P29"))) return false;
    for (auto bad : {"1,2","1,2,2","1,,3","0,2,3","10000,2,3","x,2,3"}) {
        numbers->setText(bad);
        if (dock.ForPrint({page,second}).HasValue()) return false;
    }
    numbers->clear();
    sheet->setValue(9999);
    if (dock.ForPrint({page,second}).HasValue()) return false;
    dock.SetPages({page},{1});
    return Explain("a new layout cannot inherit print IDs or change the cut curves",
        !dock.MarksEnabled() && sheet->value()==1 && numbers->text().isEmpty()
        && dock.ForPrint({page}).Value().front().curves.size()==page.curves.size());
}

bool PatternPreviewPrintCoordinates(V2MainWindow&)
{
    using geometry::CurveSegment;
    using geometry::Point2;
    using geometry::Vector3;
    exporters::PatternPage page;
    const Vector3 points[]{{18, 22, 0}, {43, 24, 0}, {26, 37, 0}};
    for (int i = 0; i < 3; ++i) {
        const auto line = CurveSegment::MakeLine(points[i], points[(i + 1) % 3]);
        if (!line.HasValue()) return false;
        page.curves.push_back({exporters::PatternLine::Outline, line.Value(), false, {}, std::nullopt});
    }
    const auto svg = exporters::WritePatternSvg(page, "Asymmetric pattern");
    if (!Explain("SVG lays the asymmetric contour out in print coordinates",
            svg.HasValue() && svg.Value().find("M 18,275 L 43,273") != std::string::npos)) return false;

    V2PatternView preview(nullptr);
    preview.resize(420, 480);
    preview.SetPage(page);
    QImage image(preview.size(), QImage::Format_RGB32);
    preview.render(&image);
    const auto fit = view::FitPatternPage(page.widthMm, page.heightMm, preview.width(), preview.height(), 14.0);
    const auto hasInkNear = [&](Point2 point) {
        const int u = static_cast<int>(std::lround(point.u));
        const int v = static_cast<int>(std::lround(point.v));
        for (int y = v - 2; y <= v + 2; ++y) {
            for (int x = u - 2; x <= u + 2; ++x) {
                if (image.pixelColor(x, y).red() < 120) return true;
            }
        }
        return false;
    };
    for (const auto& curve : page.curves) {
        const auto middle = curve.segment.Evaluate(0.5);
        const auto printed = fit.ToScreen({middle.x, page.heightMm - middle.y});
        const auto reversed = fit.ToScreen({middle.x, middle.y});
        if (!Explain("each preview edge occupies the same sheet position as SVG",
                hasInkNear(printed) && !hasInkNear(reversed))) return false;
    }
    return CheckPatternPrintSettings(page);
}

bool DrawOutputRectangle(V2MainWindow& window,double visibleWidth=200) {
    auto& viewport=window.Viewport();viewport.SetViewDirection(ViewDirection::Top);
    viewport.SetViewCenter({});viewport.SetVisibleWidthMm(visibleWidth);
    window.SelectTool(modeling::DrawingTool::Rectangle);viewport.SetSnapSuppressed(true);
    viewport.ClickAt(QPointF(viewport.width()*0.35,viewport.height()*0.35));
    viewport.HoverAt(QPointF(viewport.width()*0.65,viewport.height()*0.65));
    viewport.ClickAt(QPointF(viewport.width()*0.65,viewport.height()*0.65));viewport.SetSnapSuppressed(false);
    window.SelectTool(modeling::DrawingTool::Select);
    viewport.SetSelection(app::SelectAllOfKind(window.Session().GetDocument().Snapshot(),domain::EntityKind::Wire));
    return !viewport.Selection().entityIds.empty();
}
bool OutputBox(V2MainWindow& window){window.RunCommand("file.new");if(!DrawOutputRectangle(window))return false;window.RunCommand("part.extrude");window.RunCommand("part.extrude");return CountOfKind(window,domain::EntityKind::Part)==1;}
struct HiddenOutputFixture {base::EntityId wire,part,visiblePart;base::GroupId parent;};
bool PrepareHiddenOutput(V2MainWindow& w,HiddenOutputFixture& made)
{
    if(!OutputBox(w))return false;
    for(const auto& e:w.Session().GetDocument().Snapshot().entities){
        if(e.kind==domain::EntityKind::Wire)made.wire=e.id;
        if(e.kind==domain::EntityKind::Part)made.part=e.id;
    }
    w.Viewport().SetSelection(app::SelectionSet{{made.part}});
    auto* copy=V2OutputTool::Open(w,3);if(!copy->SaveTo(QString()))return false;copy->close();
    for(const auto& e:w.Session().GetDocument().Snapshot().entities)
        if(e.kind==domain::EntityKind::Part&&e.id!=made.part)made.visiblePart=e.id;
    if(made.visiblePart.IsNil())return false;
    w.EntityTree()->clearSelection();w.Viewport().SetSelection({});w.RunCommand("group.create");
    made.parent=w.Session().GetDocument().Snapshot().groups.back().id;
    auto* parent=w.EntityTree()->FindKey("group:"+QString::fromStdString(made.parent.ToString()));
    if(!parent)return false;parent->setSelected(true);w.RunCommand("group.create");
    const auto child=w.Session().GetDocument().Snapshot().groups.back().id;
    auto* childRow=w.EntityTree()->FindKey("group:"+QString::fromStdString(child.ToString()));
    if(!childRow||child==made.parent)return false;
    w.EntityTree()->DropOnto({w.ItemOfEntity(made.wire),w.ItemOfEntity(made.part)},childRow);
    parent=w.EntityTree()->FindKey("group:"+QString::fromStdString(made.parent.ToString()));
    if(!parent)return false;parent->setCheckState(0,Qt::Unchecked);QApplication::processEvents();
    const auto& snapshot=w.Session().GetDocument().Snapshot();
    const auto* part=w.Session().GetDocument().FindEntity(made.part);
    return part&&part->groupId==child&&part->visibility==domain::Visibility::Visible
        &&!app::EntityEffectivelyVisible(snapshot,*part);
}
bool VisibleOutputHonorsAncestors(V2MainWindow& w)
{
    HiddenOutputFixture made;if(!PrepareHiddenOutput(w,made))return false;
    w.Viewport().SetSelection({});w.SetMode(app::UiMode::Output);
    w.OperationHost().SetShelves({app::Shelf::Export});
    auto& dock=w.ExportDock();
    Note(dock.TargetRowText(0).toUtf8().constData());
    if(!Explain("visible output count includes ancestor visibility",dock.TargetRowText(0).endsWith(QStringLiteral("表示している部品(1)"))))return false;
    if(!dock.ChooseTarget(app::ExportTarget::VisibleParts)||!dock.ChooseFormat(app::ExportFormat::Step))return false;
    const auto shots=qEnvironmentVariable("KACHACAD_OUTPUT_UI_SHOTS");
    const auto originalTheme=w.Theme();const auto originalSize=w.size();
    for(const auto theme:{UiTheme::Normal,UiTheme::Windows95})for(const auto size:{QSize(1000,700),QSize(900,600)}) {
        w.ApplyTheme(theme);w.resize(size);w.Viewport().SetSelection({});
        w.OperationHost().SetShelves({app::Shelf::Export});QApplication::processEvents();
        if(!shots.isEmpty())w.grab().save(shots+QString("-%1-%2.png").arg(int(theme)).arg(size.width()));
        // The dock's body is hosted in the current-operation panel. The primary
        // action must remain directly reachable, without a toolbar overflow menu.
        bool pressed=false;for(auto* b:w.findChildren<QToolButton*>())
            if(b->text()==QStringLiteral("プレビュー・配置…")){
                Note(QString("output action visible=%1 enabled=%2 reachable=%3 size=%4x%5 window=%6x%7")
                    .arg(b->isVisible()).arg(b->isEnabled()).arg(b->visibleRegion().contains(b->rect().center()))
                    .arg(b->width()).arg(b->height()).arg(w.width()).arg(w.height()).toUtf8().constData());
                if(b->isVisible()&&b->isEnabled()&&b->visibleRegion().contains(b->rect().center())){b->click();pressed=true;break;}
            }
        if(!Explain("visible export preview action is reachable",pressed))return false;
        V2OutputTool* output=nullptr;for(auto* dialog:w.findChildren<QDialog*>())
            if(dialog->isVisible())if(auto* candidate=dynamic_cast<V2OutputTool*>(dialog))output=candidate;
        if(!Explain("visible output preview excludes the hidden ancestor's part",output&&output->AssetCount()==1
            &&w.Viewport().Selection().entityIds==std::vector<base::EntityId>{made.visiblePart}))return false;
        output->close();QApplication::processEvents();
    }
    w.ApplyTheme(originalTheme);w.resize(originalSize);return true;
}
bool ExplicitHiddenOutput(V2MainWindow& w)
{
    HiddenOutputFixture made;if(!PrepareHiddenOutput(w,made))return false;
    w.Viewport().SetSelection(app::SelectionSet{{made.wire,made.part}});
    const auto before=w.Session().GetDocument().Snapshot();auto* output=V2OutputTool::Open(w,2);
    if(!Explain("explicitly selected hidden wire and solid are captured",output->AssetCount()==2))return false;
    QTemporaryDir folder;const auto path=folder.filePath("explicit-hidden.kcd2");
    if(!output->SaveTo(path))return false;output->close();
    const auto bytes=io::ReadWholeFile(path.toStdString());if(!bytes.HasValue())return false;
    const auto file=io::LoadDocument(bytes.Value());
    if(!Explain("hidden selection exports only its independent wire and solid",file.HasValue()&&file.Value().snapshot.entities.size()==2))return false;
    const auto* originalWire=w.Session().GetDocument().FindEntity(made.wire);
    const auto* originalFeature=originalWire?w.Session().GetDocument().FindFeature(originalWire->createdBy):nullptr;
    const auto* originalDefinition=originalFeature?std::get_if<domain::CreateWireDefinition>(&originalFeature->definition):nullptr;
    if(!originalDefinition||originalDefinition->segmentIds.empty())return false;
    app::SelectionRef edge;edge.entityId=made.wire;edge.kind=app::SelectionElementKind::Edge;
    edge.segmentId=originalDefinition->segmentIds.front();app::SelectionSet subset;
    subset.entityIds={made.wire};subset.ordered={edge};w.Viewport().SetSelection(subset);
    auto* partial=V2OutputTool::Open(w,2);auto* scope=partial->findChild<QComboBox*>("outputScope");
    if(!scope)return false;scope->setCurrentIndex(1);
    if(!Explain("an explicitly selected edge in a hidden ancestor is captured",partial->AssetCount()==1))return false;
    const auto edgePath=folder.filePath("explicit-hidden-edge.kcd2");
    if(!partial->SaveTo(edgePath))return false;partial->close();
    const auto edgeBytes=io::ReadWholeFile(edgePath.toStdString());if(!edgeBytes.HasValue())return false;
    const auto edgeFile=io::LoadDocument(edgeBytes.Value());
    if(!edgeFile.HasValue()||edgeFile.Value().snapshot.features.size()!=1)return false;
    const auto* exported=std::get_if<domain::CreateWireDefinition>(&edgeFile.Value().snapshot.features.front().definition);
    if(!Explain("partial output preserves just the selected source segment",exported&&exported->segments.size()==1
        &&exported->segments.front().Kind()==originalDefinition->segments.front().Kind()
        &&geometry::Distance(exported->segments.front().StartPoint(),originalDefinition->segments.front().StartPoint())<1e-9
        &&geometry::Distance(exported->segments.front().EndPoint(),originalDefinition->segments.front().EndPoint())<1e-9))return false;
    const auto* wire=w.Session().GetDocument().FindEntity(made.wire);
    const auto* part=w.Session().GetDocument().FindEntity(made.part);
    if(!Explain("reading hidden inputs does not alter their source visibility or revision",wire&&part
        &&wire->visibility==domain::Visibility::Visible&&part->visibility==domain::Visibility::Visible
        &&w.Session().GetDocument().Snapshot().revision==before.revision
        &&!app::EntityEffectivelyVisible(w.Session().GetDocument().Snapshot(),*wire)))return false;
    if(!w.OpenDocumentFile(path))return false;
    return Explain("independent hidden selection reopens as editable wire and closed solid",CountOfKind(w,domain::EntityKind::Wire)==1
        &&CountOfKind(w,domain::EntityKind::Part)==1&&w.Viewport().ShapeViewCount()==1&&w.Viewport().ShapeViews().front().mesh.closed);
}
app::SelectionSet OutputSelection(V2MainWindow& window,bool wires){app::SelectionSet selection;for(const auto& entity:window.Session().GetDocument().Snapshot().entities)if(entity.kind==domain::EntityKind::Part || (wires&&entity.kind==domain::EntityKind::Wire))selection.entityIds.push_back(entity.id);return selection;}
bool PartStlArchive(V2MainWindow& window)
{
    HiddenOutputFixture made;
    QTemporaryDir folder;
    if (!folder.isValid() || !PrepareHiddenOutput(window, made)) return false;
    auto& document = window.Session().GetDocument();
    for (const auto& id : {made.part, made.visiblePart}) {
        if (!document.Run(document::RenameEntityCommand(id, "おでこ/試作")).committed) return false;
    }
    const auto revision = document.Revision();
    auto* output = V2OutputTool::Open(window, 0);
    if (!output) return false;
    auto* quality = output->findChild<QComboBox*>("outputStlDeflection");
    if (!quality || quality->isHidden() || quality->count() != 3
        || quality->currentData().toDouble() != 0.01) return false;
    for (const auto value : {0.001, 0.0001, 0.01}) {
        quality->setCurrentIndex(quality->findData(value));
        for (const int format : {1, 2, 3, 4, V2OutputTool::PartStlArchiveFormat, 0}) {
            output->ChooseFormat(format);
            if (quality->isHidden() != (format >= 1 && format <= 4)
                || quality->currentData().toDouble() != value || document.Revision() != revision)
                return false;
        }
    }
    std::vector<std::string> separateStls;
    for (const auto& id : {made.part, made.visiblePart}) {
        const auto path = folder.filePath(QStringLiteral("single-%1.stl").arg(separateStls.size()));
        window.Viewport().SetSelection(app::SelectionSet{{id}});
        output->TakeSelection();
        if (!output->SaveTo(path)) return false;
        const auto single = io::ReadWholeFile(path.toStdString());
        if (!single.HasValue() || single.Value().size() <= 84) return false;
        separateStls.push_back(single.Value());
    }

    window.Viewport().SetSelection(app::SelectionSet{{made.part, made.visiblePart}});
    output->TakeSelection();
    if (!Explain("single STL for contacting parts reports the individual ZIP option",
            output->SaveTo(folder.filePath("coincident.stl"))
            && window.StatusText().startsWith(QStringLiteral("STL内で部品が接しています"))
            && window.StatusText().contains(QStringLiteral("部品ごとのSTL（ZIP）")))) return false;
    output->ChooseFormat(V2OutputTool::PartStlArchiveFormat);
    const auto archivePath = folder.filePath(QStringLiteral("おでこ.zip"));
    if (!Explain("coincident solids can be saved as independent STL entries", output->SaveTo(archivePath))) return false;
    const auto bytes = io::ReadWholeFile(archivePath.toStdString());
    if (!bytes.HasValue()) return false;
    const auto zip = io::ReadZip(bytes.Value());
    if (!Explain("reopened ZIP contains two files", zip.HasValue() && zip.Value().size() == 2)) return false;
    if (!Explain("equal Japanese labels get distinct, safe names",
            zip.Value()[0].path == "0001_おでこ_試作.stl" && zip.Value()[1].path == "0002_おでこ_試作.stl")) return false;
    if (!Explain("both entries match their own individual exports",
            zip.Value()[0].data == separateStls[0] && zip.Value()[1].data == separateStls[1])) return false;

    window.Viewport().SetSelection(app::SelectionSet{{made.wire, made.visiblePart}});
    output->TakeSelection();
    if (!Explain("a mixed wire selection cannot replace the valid archive", !output->SaveTo(archivePath))) return false;
    const auto unchanged = io::ReadWholeFile(archivePath.toStdString());
    if (!Explain("the archive and document survive the rejected output",
            unchanged.HasValue() && unchanged.Value() == bytes.Value() && document.Revision() == revision)) return false;

    window.Viewport().SetSelection(app::SelectionSet{{made.part, made.visiblePart}});
    output->TakeSelection();
    auto* targets = output->findChild<QListWidget*>("outputTargets");
    if (!targets || targets->count() != 2) return false;
    targets->item(1)->setCheckState(Qt::Unchecked);
    const auto subsetPath = folder.filePath("subset.zip");
    if (!output->SaveTo(subsetPath)) return false;
    output->close();
    const auto subsetBytes = io::ReadWholeFile(subsetPath.toStdString());
    if (!subsetBytes.HasValue()) return false;
    const auto subset = io::ReadZip(subsetBytes.Value());
    if (!Explain("retry writes only the checked part and leaves document geometry alone",
        subset.HasValue() && subset.Value().size() == 1 && subset.Value().front().data == separateStls[0]
        && document.Revision() == revision)) return false;

    window.SetMode(app::UiMode::Output);
    window.Viewport().SetSelection(app::SelectionSet{{made.part, made.visiblePart}});
    auto& dock = window.ExportDock();
    if (!dock.ChooseTarget(app::ExportTarget::SelectedParts) || !dock.ChooseFormat(app::ExportFormat::Stl)) return false;
    dock.ChoosePath(folder.filePath("selected-parts.stl"));
    return Explain("the output shelf carries the same warning through the successful save",
        dock.RunNow() && dock.LastMessage().contains(QStringLiteral("部品ごとのSTL（ZIP）"))
        && QFile::exists(folder.filePath("selected-parts.stl")) && document.Revision() == revision);
}
bool OutputPreviewReuse(V2MainWindow& window) {
    const auto model=qEnvironmentVariable("KACHACAD_OUTPUT_PERF_MODEL");
    if(model.isEmpty()){if(!OutputBox(window))return false;}else if(!window.OpenDocumentFile(model))return false;
    QTemporaryDir folder;if(!folder.isValid())return false;
    window.Viewport().SetSelection(OutputSelection(window,false));
    QElapsedTimer timer;timer.start();auto* output=V2OutputTool::Open(window,1);const double capture=timer.nsecsElapsed()/1e6;
    const auto builds=output->property("outputMeshBuilds").toULongLong();
    timer.restart();output->ChooseFormat(0);output->ChooseFormat(2);output->ChooseFormat(1);const double formats=timer.nsecsElapsed()/1e6;
    if(!Explain("format changes reuse prepared geometry and meshes",builds>0&&output->property("outputMeshBuilds").toULongLong()==builds))return false;
    geometry::OutputPlacement placement;placement.keepPosition=false;placement.destination.origin={10,3,4};
    placement.destination.normal=geometry::Normalized(geometry::Vector3{0,1,1});
    output->SetPlacement(placement);const auto moved=output->property("outputMeshBuilds").toULongLong();
    if(!Explain("rigid placement previews reuse source meshes without native placement",moved==builds
        &&output->property("outputNativePlacementBuilds").toULongLong()==0))return false;
    if(model.isEmpty()){
        const auto& original=window.Viewport().ShapeViews().front().mesh;geometry::Bounds3 expected;
        for(double x:{original.minimum.x,original.maximum.x})for(double y:{original.minimum.y,original.maximum.y})
            for(double z:{original.minimum.z,original.maximum.z})expected.Add(placement.Point({x,y,z}));
        auto* preview=output->findChild<QWidget*>("outputPreview3d");if(!preview)return false;
        const auto vector=[&](const char* name){const auto values=preview->property(name).toList();
            return values.size()==3?geometry::Vector3{values[0].toDouble(),values[1].toDouble(),values[2].toDouble()}:geometry::Vector3{};};
        if(!Explain("the actual rendered preview follows the complete rigid frame",geometry::Distance(vector("previewBoundsMinimum"),expected.minimum)<1e-9
            &&geometry::Distance(vector("previewBoundsMaximum"),expected.maximum)<1e-9))return false;
    }
    timer.restart();if(!output->SaveTo(folder.filePath("reuse.step")))return false;const double step=timer.nsecsElapsed()/1e6;
    if(!Explain("confirmation builds and checks the actual native output once",output->property("outputNativePlacementBuilds").toULongLong()==builds))return false;
    output->ChooseFormat(0);timer.restart();if(!output->SaveTo(folder.filePath("reuse.stl")))return false;const double stl=timer.nsecsElapsed()/1e6;
    if(!Explain("saving another format reuses the checked native output and source mesh",output->property("outputMeshBuilds").toULongLong()==moved
        &&output->property("outputNativePlacementBuilds").toULongLong()==builds))return false;
    const auto bytes=io::ReadWholeFile(folder.filePath("reuse.step").toStdString());
    if(!Explain("reused preview still exports complete STEP bytes",bytes.HasValue()&&bytes.Value().find("END-ISO-10303-21;")!=std::string::npos))return false;
    if(!model.isEmpty()) {
        const QJsonObject row{{"capture_ms",capture},{"three_format_changes_ms",formats},{"step_ms",step},{"stl_ms",stl},{"parts",output->AssetCount()},{"mesh_builds",double(moved)}};
        std::cout<<QJsonDocument(row).toJson(QJsonDocument::Compact).constData()<<std::endl;
        const auto path=qEnvironmentVariable("KACHACAD_OUTPUT_PERF_OUTPUT");
        if(!path.isEmpty()){QFile file(path);if(!file.open(QIODevice::WriteOnly))return false;file.write(QJsonDocument(row).toJson());}
    }
    output->close();return true;
}
bool RepeatStlExport(V2OutputTool& output, const QString& path, const std::string& expected)
{
    if (!Explain("selected STL can be saved twice under the output folder",output.SaveTo(path)&&output.SaveTo(path))) return false;
    QFile actual(path), backup(path+QStringLiteral(".bak"));
    return Explain("STL and the previous copy both match the short-path export",
        actual.open(QIODevice::ReadOnly)&&backup.open(QIODevice::ReadOnly)
        &&actual.readAll().toStdString()==expected&&backup.readAll().toStdString()==expected
        &&!QFile::exists(path+QStringLiteral(".tmp")));
}

bool CaseSelectedOutput(V2MainWindow& window){
    if(!OutputBox(window))return false;QTemporaryDir folder;if(!folder.isValid())return false;
    window.Viewport().SetSelection({});auto* output=V2OutputTool::Open(window,1);
    window.EntityTree()->clearSelection();
    for(const auto& id:OutputSelection(window,true).entityIds){auto* item=window.ItemOfEntity(id);if(!item)return false;item->setSelected(true);}
    QApplication::processEvents();output->TakeSelection();
    if(!Explain("道具先行で選択を取り込める",output->AssetCount()>=2))return false;
    if(!Explain("出力専用の3Dプレビューがある",output->findChild<QWidget*>("outputPreview3d")!=nullptr))return false;
    const auto before=window.Session().GetDocument().Revision();
    if(!Explain("線と立体のSTEPを作る",output->SaveTo(folder.filePath("selected.step"))))return false;
    const auto step=io::ReadWholeFile(folder.filePath("selected.step").toStdString());
    if(!Explain("STEPの内容がある",step.HasValue()&&step.Value().find("ISO-10303-21")!=std::string::npos))return false;
    output->ChooseFormat(0);
    if(!Explain("STLに線を黙って混ぜない",!output->SaveTo(folder.filePath("rejected.stl"))))return false;
    window.Viewport().SetSelection(OutputSelection(window,false));output->TakeSelection();
    if(!Explain("選択した立体だけSTLへ出せる",output->SaveTo(folder.filePath("solid.stl"))))return false;
    const auto stl=io::ReadWholeFile(folder.filePath("solid.stl").toStdString());
    const auto outputFolder=OutputFixtureFolder(folder.path());
    const bool ok=Explain("STLに三角形がある",stl.HasValue()&&stl.Value().size()>84)
        &&!outputFolder.isEmpty()&&RepeatStlExport(*output,QDir(outputFolder).filePath(QStringLiteral("成形型.stl")),stl.Value())
        &&Explain("出力で元の文書を変えない",before==window.Session().GetDocument().Revision());
    output->close();return ok;
}
bool CaseOutputPlacement(V2MainWindow& window){
    if(!OutputBox(window))return false;QTemporaryDir folder;if(!folder.isValid())return false;
    window.Viewport().SetSelection(OutputSelection(window,false));
    const auto original=window.Viewport().ShapeViews().front().mesh;auto* output=V2OutputTool::Open(window,2);
    geometry::OutputPlacement placement;placement.keepPosition=false;placement.source.origin={1,2,3};placement.destination={{30,20,10},{0,1,0},{1,0,0}};
    if(!Explain("基準点は配置点に一致",geometry::Distance(placement.Point(placement.source.origin),placement.destination.origin)<1e-9))return false;
    output->SetPlacement(placement);QApplication::processEvents();output->grab().save(QDir::tempPath()+QStringLiteral("/kachakacha-selected-output.png"));if(!Explain("配置した別KCDを保存",output->SaveTo(folder.filePath("placed.kcd2"))))return false;
    const auto data=io::ReadWholeFile(folder.filePath("placed.kcd2").toStdString());if(!data.HasValue())return false;
    const auto file=io::LoadDocument(data.Value());if(!Explain("独立した1部品のKCD",file.HasValue()&&file.Value().snapshot.entities.size()==1))return false;
    const auto* frozen=std::get_if<domain::FreezeDerivedDefinition>(&file.Value().snapshot.features.front().definition);
    if(!Explain("三角形ではなくBRepを保存",frozen!=nullptr&&!frozen->frozenBrep.empty()))return false;
    const auto shape=kernel::RestoreOutputShape(frozen->frozenBrep);if(!shape.HasValue())return false;
    const auto mesh=kernel::BuildShapeMesh(shape.Value());if(!Explain("読み戻した立体が閉じている",mesh.HasValue()&&mesh.Value().closed))return false;
    geometry::Bounds3 expected;
    for(int i=0;i<8;++i)expected.Add(placement.Point({(i&1)?original.maximum.x:original.minimum.x,(i&2)?original.maximum.y:original.minimum.y,(i&4)?original.maximum.z:original.minimum.z}));
    if(!Explain("保存BRepの位置と向きが配置指定に一致",geometry::Distance(expected.minimum,mesh.Value().minimum)<1e-5 && geometry::Distance(expected.maximum,mesh.Value().maximum)<1e-5))return false;
    output->ChooseFormat(3);if(!Explain("同一KCDにも同じ配置で出力",output->SaveTo(QString())))return false;output->close();
    if(!Explain("元を残した独立コピー",CountOfKind(window,domain::EntityKind::Part)==2))return false;
    window.RunCommand("edit.undo");if(!Explain("1回のUndoでコピーだけ戻る",CountOfKind(window,domain::EntityKind::Part)==1))return false;
    window.RunCommand("edit.redo");if(!window.SaveAndReopen(QStringLiteral("output-placement.kcd2")))return false;
    return Explain("再読込後にも2つの実形状",window.Viewport().ShapeViewCount()==2);
}
bool CaseOutputManufacturing(V2MainWindow& window){
    window.RunCommand("file.new");if(!MakeCurvedGuideSurface(window))return false;
    auto* automatic=window.findChild<QComboBox*>("fabricationAutomaticGeneration");if(!automatic)return false;automatic->setCurrentIndex(0);
    auto& dock=window.FabricationDock();dock.SetGenerationDestination(0);dock.SetEqualPartCount(3);dock.SetSplitAxisIndex(4);
    window.RunCommand("fabrication.create");window.RunCommand("fabrication.create");if(window.FabricationModelCount()!=1)return false;
    dock.SetPartNumbersText(QStringLiteral("2"));dock.TypeAssemblyPercent(37);dock.PressApplyAssembly();
    window.Viewport().SetSelection(app::SelectAllOfKind(window.Session().GetDocument().Snapshot(),domain::EntityKind::FabricationModel));
    const auto before=window.Session().GetDocument().Revision();auto* output=V2OutputTool::Open(window,2);QTemporaryDir folder;
    if(!Explain("近似の対象部材だけを出力",output->AssetCount()==1&&output->SaveTo(folder.filePath("panel.kcd2"))))return false;
    output->close();if(!Explain("モデルの出力評価は文書を変えない",window.Session().GetDocument().Revision()==before))return false;
    auto* contents=window.findChild<QComboBox*>("fabricationGenerationOutput");if(!contents)return false;contents->setCurrentIndex(3);
    V2OutputTool::Generate(window,"fabrication.freeze_state");
    V2OutputTool* generated=nullptr;for(auto* d:window.findChildren<QDialog*>())if(d->isVisible()&&d->objectName()=="selectionOutput")generated=dynamic_cast<V2OutputTool*>(d);
    if(!Explain("帯近似の生成プレビューは指定部材の四辺と面",generated&&generated->AssetCount()==5))return false;
    generated->ChooseFormat(2);generated->SetPlacement({});
    if(!generated->SaveTo(folder.filePath("generated.kcd2")))return false;
    const auto load=[&](const char* name){
        const auto bytes=io::ReadWholeFile(folder.filePath(QString::fromLatin1(name)).toStdString());
        return bytes.HasValue()?io::LoadDocument(bytes.Value()):base::Result<io::DocumentFile>::Failure(bytes.Diagnostics());
    };
    const auto expected=load("panel.kcd2"),actual=load("generated.kcd2");
    if(!Explain("出力と固定の同じ部材を読み戻せる",expected.HasValue()&&actual.HasValue()
        &&expected.Value().snapshot.entities.size()==1&&actual.Value().snapshot.entities.size()==5))return false;
    const auto native=[](const auto& snapshot){
        for(const auto& entity:snapshot.entities)if(entity.kind==domain::EntityKind::GuideSurface)
            for(const auto& feature:snapshot.features)if(feature.id==entity.createdBy)
                if(const auto* frozen=std::get_if<domain::FreezeDerivedDefinition>(&feature.definition))return frozen->frozenBrep;
        return std::string{};
    };
    const auto expectedShape=kernel::RestoreOutputShape(native(expected.Value().snapshot));
    const auto actualShape=kernel::RestoreOutputShape(native(actual.Value().snapshot));
    if(!expectedShape.HasValue()||!actualShape.HasValue())return false;
    const auto release=qScopeGuard([&]{kernel::ReleaseShape(expectedShape.Value());kernel::ReleaseShape(actualShape.Value());});
    const auto expectedMesh=kernel::BuildShapeMesh(expectedShape.Value()),actualMesh=kernel::BuildShapeMesh(actualShape.Value());
    if(!Explain("指定部材以外を混ぜず同じ範囲の面を固定",expectedMesh.HasValue()&&actualMesh.HasValue()
        &&geometry::Distance(expectedMesh.Value().minimum,actualMesh.Value().minimum)<1e-5
        &&geometry::Distance(expectedMesh.Value().maximum,actualMesh.Value().maximum)<1e-5))return false;
    std::vector<geometry::CurveSegment> boundary;
    for(const auto& feature:actual.Value().snapshot.features)
        if(const auto* wire=std::get_if<domain::CreateWireDefinition>(&feature.definition))
            boundary.insert(boundary.end(),wire->segments.begin(),wire->segments.end());
    if(!Explain("四辺を合わせると欠けや重複のない閉輪郭になる",boundary.size()>=4
        &&geometry::SegmentsFormClosedLoop(boundary,window.Session().GetDocument().Snapshot().settings.tolerance)))return false;
    for(std::size_t i=0;i<boundary.size();++i){
        for(const double parameter:{0.,.5,1.}){
            const auto distance=kernel::DistanceToShapeSurface(actualShape.Value(),boundary[i].Evaluate(parameter));
            if(!Explain("輪郭は生成面の上にあり形状を省略しない",distance.HasValue()&&distance.Value()<1e-5))return false;
        }
    }
    generated->close();return Explain("生成配置の取消は元を変えない",window.Session().GetDocument().Revision()==before);
}
bool CaseOutputSelectionRecovery(V2MainWindow& window){
    if(!OutputBox(window))return false;auto* output=V2OutputTool::Open(window,2);
    window.Viewport().SetSelection({});output->TakeSelection();output->ChooseFormat(1);QTemporaryDir folder;
    if(!Explain("選択解除後は古い対象を書き出さない",output->AssetCount()==0&&!output->SaveTo(folder.filePath("empty.step"))))return false;
    const auto wires=app::SelectAllOfKind(window.Session().GetDocument().Snapshot(),domain::EntityKind::Wire);
    if(wires.entityIds.empty()||!ClickOnCurveOf(window,wires.entityIds.front()))return false;output->TakeSelection();
    const bool ok=Explain("3Dで選び直した線を出せる",output->AssetCount()==1&&output->SaveTo(folder.filePath("wire.step")));output->close();return ok;
}
bool CaseOutputSubelements(V2MainWindow& window){
    if(!OutputBox(window))return false;const auto id=OutputSelection(window,false).entityIds.front();
    app::SelectionRef ref;ref.entityId=id;ref.kind=app::SelectionElementKind::Face;ref.pickedFaceIndex=0;
    window.Viewport().SetSelection(app::SelectionSet{{id},{ref}});auto* output=V2OutputTool::Open(window,2);
    auto* scope=output->findChild<QComboBox*>("outputScope");if(!scope)return false;scope->setCurrentIndex(1);QTemporaryDir folder;
    if(!output->SaveTo(folder.filePath("face.kcd2")))return false;
    const auto bytes=io::ReadWholeFile(folder.filePath("face.kcd2").toStdString());if(!bytes.HasValue())return false;const auto file=io::LoadDocument(bytes.Value());
    if(!Explain("選択面だけを独立した面へ",file.HasValue()&&file.Value().snapshot.entities.size()==1&&file.Value().snapshot.entities.front().kind==domain::EntityKind::GuideSurface))return false;
    ref.kind=app::SelectionElementKind::Vertex;ref.hitPoint={3,4,5};window.Viewport().SetSelection(app::SelectionSet{{id},{ref}});output->TakeSelection();
    if(!output->SaveTo(folder.filePath("point.kcd2")))return false;
    output->ChooseFormat(0);const bool ok=Explain("選択点のSTLは明示的に拒否",!output->SaveTo(folder.filePath("point.stl")));output->close();return ok;
}
bool CaseOutputPlacementInvalid(V2MainWindow& window){
    if(!OutputBox(window))return false;window.Viewport().SetSelection(OutputSelection(window,false));auto* output=V2OutputTool::Open(window,3);
    geometry::OutputPlacement placement;placement.keepPosition=false;placement.destination.normal={};output->SetPlacement(placement);
    const auto before=window.Session().GetDocument().Revision();const bool ok=!output->SaveTo(QString())&&before==window.Session().GetDocument().Revision();output->close();return Explain("不正な配置は文書を変更しない",ok);
}
bool OutputAcrossDocuments(V2MainWindow& w) {
    if(!OutputBox(w))return false;
    QTemporaryDir folder;if(!folder.isValid())return false;
    auto other=io::DocumentFile{};other.snapshot=w.Session().GetDocument().Snapshot();
    const auto original=other.snapshot;
    // Clone entity IDs and revision deliberately: revision alone cannot identify a document.
    other.snapshot.id=*base::DocumentId::Parse("b0000000-0000-4000-8000-000000000901");
    const auto archive=io::SaveDocument(other);const auto path=folder.filePath("other.kcd2");
    if(!archive.HasValue()||!io::WriteFileAtomically(path.toStdString(),archive.Value()).HasValue())return false;
    w.Viewport().SetSelection(OutputSelection(w,false));
    QPointer<V2OutputTool> output=V2OutputTool::Open(w,1);
    if(!output||output->AssetCount()!=1)return false;
    if(!Explain("failed open retains source and usable export preview",!w.OpenDocumentFile(folder.filePath("missing.kcd2"))
        &&w.Session().GetDocument().Snapshot().id==original.id&&output&&output->SaveTo(folder.filePath("before.step"))))return false;
    if(!w.OpenDocumentFile(path))return false;
    const auto revision=w.Session().GetDocument().Revision();
    const auto entities=w.Session().GetDocument().Snapshot().entities.size();
    if(!Explain("document clone keeps revision but changes identity",revision==original.revision
        &&w.Session().GetDocument().Snapshot().id!=original.id))return false;
    if(output) {
        if(!Explain("stale preview cannot export a previous document",!output->SaveTo(folder.filePath("stale.step"))
            &&!QFile::exists(folder.filePath("stale.step"))))return false;
        output->ChooseFormat(3);
        if(!Explain("stale preview cannot append to a different document",!output->SaveTo(QString())
            &&w.Session().GetDocument().Revision()==revision
            &&w.Session().GetDocument().Snapshot().entities.size()==entities))return false;
        w.Viewport().SetSelection(OutputSelection(w,false));output->TakeSelection();output->ChooseFormat(1);
    }else {
        w.Viewport().SetSelection(OutputSelection(w,false));output=V2OutputTool::Open(w,1);
    }
    const bool passed=Explain("reacquiring the current document restores export",output&&output->AssetCount()==1
        &&output->SaveTo(folder.filePath("after.step")));
    if(output)output->close();return passed;
}
bool SelectedPatternPanels(V2MainWindow& w)
{
    w.RunCommand("file.new");if(!MakeCurvedGuideSurface(w))return false;
    auto* automatic=w.findChild<QComboBox*>("fabricationAutomaticGeneration");if(!automatic)return false;automatic->setCurrentIndex(0);
    auto& parts=w.FabricationDock();parts.SetGenerationDestination(0);parts.SetEqualPartCount(3);parts.SetSplitAtCorners(false);
    w.RunCommand("fabrication.create");w.RunCommand("fabrication.create");
    if(!Explain("three fabrication panels for selection",w.FabricationPanelCount()==3))return false;
    w.RunCommand("fabrication.create_pattern");parts.SetPartNumbersText(QStringLiteral("2"));w.RunCommand("export.svg");
    auto& out=w.ExportDock();
    if(!Explain("export count is the chosen panel rather than all three",out.Counts().selectedFabricationPanels==1))return false;
    QTemporaryDir dir;const auto revision=w.Session().GetDocument().Revision();
    if(!out.ChooseTarget(app::ExportTarget::SelectedFabricationPanels))return false;
    for(const auto format:{app::ExportFormat::Svg,app::ExportFormat::Dxf,app::ExportFormat::Pdf}) {
        if(!out.ChooseFormat(format))return false;
        const auto suffix=QString::fromUtf8(app::ExportFormatExtension(format).data());
        parts.SetPartNumbersText(QStringLiteral("すべて"));out.ChoosePath(dir.filePath("all"+suffix));
        if(!out.RunNow())return false;const auto all=io::ReadWholeFile(dir.filePath("all"+suffix).toStdString());
        parts.SetPartNumbersText(QStringLiteral("2"));out.ChoosePath(dir.filePath("one"+suffix));
        if(!out.RunNow())return false;const auto one=io::ReadWholeFile(dir.filePath("one"+suffix).toStdString());
        if(!Explain("every 2D format excludes non-selected panel geometry",all.HasValue()&&one.HasValue()
            &&one.Value().size()>100&&one.Value().size()<all.Value().size()))return false;
    }
    for(const auto bad:{QStringLiteral("99"),QStringLiteral("abc"),QStringLiteral(","),QString()}) {
        parts.SetPartNumbersText(bad);out.ChoosePath(dir.filePath("bad.pdf"));
        if(!Explain("invalid or blank target never exports all panels",out.Counts().selectedFabricationPanels==0
            &&!out.RunNow()&&!QFile::exists(dir.filePath("bad.pdf"))))return false;
    }
    parts.SetPartNumbersText(QStringLiteral("2, 2"));
    return Explain("selection and export preserve source pattern and document",out.Counts().selectedFabricationPanels==1
        &&w.Session().GetDocument().Revision()==revision);
}

bool SmallAccurateStep(V2MainWindow& w) {
    w.RunCommand("file.new");if(!DrawOutputRectangle(w,.15))return false;
    w.SetExtrudeChooser([](const app::ExtrudeChoice& initial,const app::ExtrudeFacts&){auto choice=initial;choice.distanceMm=.05;return std::optional<app::ExtrudeChoice>{choice};});
    w.RunCommand("part.extrude");w.RunCommand("part.extrude");
    if(!Explain("small profile makes a real closed part",CountOfKind(w,domain::EntityKind::Part)==1&&w.Viewport().ShapeViews().front().mesh.closed))return false;
    w.Viewport().SetSelection(OutputSelection(w,false));const auto revision=w.Session().GetDocument().Revision();
    if(!Explain("STEP eligibility uses model accuracy rather than pointer joining distance",w.CanExportSelectedParts()))return false;
    QTemporaryDir folder;if(!folder.isValid())return false;auto* output=V2OutputTool::Open(w,1);
    const bool saved=output->SaveTo(folder.filePath("small-accurate.step"));output->close();
    const auto bytes=io::ReadWholeFile(folder.filePath("small-accurate.step").toStdString());
    return Explain("small part passes actual STEP roundtrip without changing the document",saved&&bytes.HasValue()
        &&bytes.Value().find("END-ISO-10303-21;")!=std::string::npos&&w.Session().GetDocument().Revision()==revision
        &&w.Session().GetDocument().Snapshot().settings.tolerance.interactiveJoinMm==.01);
}
bool WireCopyKeepsExistingShapes(V2MainWindow& w) {
    if(!OutputBox(w))return false;
    const auto parts=app::SelectAllOfKind(w.Session().GetDocument().Snapshot(),domain::EntityKind::Part);
    const auto wires=app::SelectAllOfKind(w.Session().GetDocument().Snapshot(),domain::EntityKind::Wire);
    if(parts.entityIds.size()!=1||wires.entityIds.size()!=1)return false;
    app::ExtrudeChoice choice;choice.makePart=true;choice.booleanMode=modeling::ExtrudeBooleanMode::AddToPart;
    app::ExtrudePlan plan;plan.targetSolid=parts.entityIds.front();
    const auto before=w.BooleanTargetShapeFor(choice,plan);
    const auto original=w.Viewport().ShapeViews().front().mesh;
    if(!before)return false;
    w.Viewport().SetSelection(wires);w.RunCommand("output.copy");
    V2OutputTool* output=nullptr;
    for(auto* dialog:w.findChildren<QDialog*>())
        if(dialog->isVisible()&&dialog->objectName()=="selectionOutput")output=dynamic_cast<V2OutputTool*>(dialog);
    auto* format=output?output->findChild<QComboBox*>("outputFormat"):nullptr;
    auto* confirm=output?output->findChild<QPushButton*>("outputConfirm"):nullptr;
    if(!format||!confirm||!confirm->isVisible())return false;
    format->setCurrentIndex(3);confirm->click();QApplication::processEvents();
    const auto after=w.BooleanTargetShapeFor(choice,plan);
    if(!Explain("wire-only independent copy retains existing native shape handles",after&&after->value==before->value
        &&CountOfKind(w,domain::EntityKind::Wire)==2&&CountOfKind(w,domain::EntityKind::Part)==1))return false;
    const auto& copy=w.Session().GetDocument().Snapshot().features.back();
    if(!Explain("copied wire is editable and independent of its source",copy.type==domain::FeatureType::CreateWire
        &&copy.inputEntityIds.empty()))return false;
    w.RunCommand("edit.undo");
    if(!Explain("one Undo removes only the independent wire",CountOfKind(w,domain::EntityKind::Wire)==1
        &&CountOfKind(w,domain::EntityKind::Part)==1))return false;
    w.RunCommand("edit.redo");
    if(!w.SaveAndReopen(QStringLiteral("wire-copy-keeps-shapes.kcd2")))return false;
    const auto& restored=w.Viewport().ShapeViews();
    return Explain("wire copy survives Redo and reopen without altering the original solid",CountOfKind(w,domain::EntityKind::Wire)==2
        &&restored.size()==1&&restored.front().mesh.closed
        &&geometry::Distance(restored.front().mesh.minimum,original.minimum)<1e-9
        &&geometry::Distance(restored.front().mesh.maximum,original.maximum)<1e-9);
}
bool CompactNativeBoundaryOutput(V2MainWindow& w)
{
    using geometry::Vector3;
    const auto tolerance=w.Session().GetDocument().Snapshot().settings.tolerance;
    std::vector<std::vector<Vector3>> rails(2);
    for(int i=0;i<=64;++i)for(int row=0;row<2;++row)rails[row].push_back({i/6.4,row*8.+.3*std::sin(i/12.8),0});
    auto outer=rails[0];outer.insert(outer.end(),rails[1].rbegin(),rails[1].rend());
    const auto made=V2BuildMaterialSurface(rails,{outer},tolerance,.001,{0,0,1});if(!made.HasValue())return false;
    const auto release=qScopeGuard([&]{kernel::ReleaseShape(made.Value().handle);});
    const auto native=kernel::CaptureOutputShape(made.Value().handle);
    const auto boundaries=kernel::OutputBoundaryWires(made.Value().handle,tolerance.modelLinearMm);
    if(!native.HasValue()||!boundaries.HasValue()||boundaries.Value().size()!=1||boundaries.Value()[0].empty())return false;
    // A test fixture only. Delivery models are created by the actual UI replay.
    io::DocumentFile file;file.snapshot=w.Session().GetDocument().Snapshot();
    domain::Feature feature;feature.id=*base::FeatureId::Parse("ab000000-0000-4000-8000-000000000001");
    feature.type=domain::FeatureType::FreezeDerived;feature.displayName="複合境界試験";
    domain::FreezeDerivedDefinition definition;definition.frozenBrep=native.Value();feature.definition=definition;
    domain::Entity entity;entity.id=*base::EntityId::Parse("ab000000-0000-4000-8000-000000000002");
    entity.kind=domain::EntityKind::GuideSurface;entity.editPolicy=domain::EditPolicy::Frozen;
    entity.createdBy=feature.id;entity.displayName=feature.displayName;feature.outputs.push_back({"guide",entity.id,entity.kind});
    file.snapshot.features.push_back(feature);file.snapshot.entities.push_back(entity);
    const auto archive=io::SaveDocument(file);QTemporaryDir folder;if(!archive.HasValue()||!folder.isValid())return false;
    const auto source=folder.filePath("compact-boundary-source.kcd2");
    if(!io::WriteFileAtomically(source.toStdString(),archive.Value()).HasValue()||!w.OpenDocumentFile(source))return false;
    const auto before=w.Session().GetDocument().Revision();
    app::SelectionRef ref;ref.entityId=entity.id;ref.kind=app::SelectionElementKind::Edge;
    ref.hitPoint=boundaries.Value()[0].front().Evaluate(.5);
    w.Viewport().SetSelection(app::SelectionSet{{entity.id},{ref}});
    auto* output=V2OutputTool::Open(w,2);auto* scope=output->findChild<QComboBox*>("outputScope");
    if(!scope)return false;scope->setCurrentIndex(1);
    if(!Explain("a selected exact piecewise boundary remains one reusable wire",output->AssetCount()==1))return false;
    const auto target=folder.filePath("selected-compact-boundary.kcd2");
    if(!Explain("partial output exports the selected complex edge",output->SaveTo(target)))return false;output->close();
    const auto bytes=io::ReadWholeFile(target.toStdString());if(!bytes.HasValue())return false;
    const auto exported=io::LoadDocument(bytes.Value());if(!exported.HasValue()||exported.Value().snapshot.features.size()!=1)return false;
    const auto* wire=std::get_if<domain::CreateWireDefinition>(&exported.Value().snapshot.features.front().definition);
    if(!Explain("only the selected boundary is exported, with every original interval",wire&&wire->segments.size()==boundaries.Value()[0].size()
        &&geometry::SegmentsFormClosedLoop(wire->segments,tolerance)))return false;
    for(std::size_t i=0;i<wire->segments.size();++i)for(const double t:{0.,.5,1.})
        if(geometry::Distance(wire->segments[i].Evaluate(t),boundaries.Value()[0][i].Evaluate(t))>1e-12)return false;
    const auto* retained=w.Session().GetDocument().FindFeature(feature.id);
    const auto* unchanged=retained?std::get_if<domain::FreezeDerivedDefinition>(&retained->definition):nullptr;
    return Explain("reading the boundary preserves the native source and document revision",unchanged&&unchanged->frozenBrep==native.Value()
        &&w.Session().GetDocument().Revision()==before);
}

bool CaseOutputOwnership(V2MainWindow& w){
    if(!OutputBox(w))return false;
    w.Viewport().SetSelection(OutputSelection(w,false));const auto baseline=kernel::CachedShapeCount();
    auto* output=V2OutputTool::Open(w,2);
    if(!Explain("output owns a native snapshot",output->AssetCount()==1&&kernel::CachedShapeCount()==baseline+1))return false;
    geometry::OutputPlacement placement;placement.keepPosition=false;
    for(int i=0;i<6;++i){placement.destination.origin.x=i;output->SetPlacement(placement);
        if(!Explain("output preview keeps one independent source without allocating placed native copies",kernel::CachedShapeCount()==baseline+1))return false;}
    QTemporaryDir folder;if(!output->SaveTo(folder.filePath("placed.kcd2")))return false;
    output->close();QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
    return Explain("closing output releases snapshots without affecting the source",kernel::CachedShapeCount()==baseline&&CountOfKind(w,domain::EntityKind::Part)==1);
}
bool NativePartialDeletePreservesObjects(V2MainWindow& w,base::EntityId copied,bool face)
{
    const auto revision=w.Session().GetDocument().Revision();
    const auto before=w.Session().GetDocument().Snapshot().entities.size();
    const bool hadUndo=w.Session().GetDocument().CanUndo();
    app::SelectionRef ref;ref.entityId=copied;ref.pickedFaceIndex=0;
    for(const auto& curve:w.Session().Scene().curves)if(curve.entityId==copied){ref.segmentId=curve.segmentId;break;}
    for(const auto kind:{app::SelectionElementKind::Edge,app::SelectionElementKind::Vertex,
            app::SelectionElementKind::ControlPoint,app::SelectionElementKind::Face}){
        if(face&&kind==app::SelectionElementKind::Face)continue;
        ref.kind=kind;w.Viewport().SetSelection(app::SelectionSet{{copied},{ref}});w.RunCommand("edit.delete");
        if(!Explain("native partial Delete preserves geometry and history",w.Session().GetDocument().Revision()==revision
            &&w.Session().GetDocument().Snapshot().entities.size()==before&&w.Session().GetDocument().CanUndo()==hadUndo
            &&w.StatusText().contains(QStringLiteral("部分だけ"))))return false;
    }
    const auto wires=app::SelectAllOfKind(w.Session().GetDocument().Snapshot(),domain::EntityKind::Wire);
    if(wires.entityIds.empty())return false;
    app::SelectionRef whole;whole.entityId=wires.entityIds.front();ref.kind=app::SelectionElementKind::Edge;
    w.Viewport().SetSelection(app::SelectionSet{{whole.entityId,copied},{whole,ref}});w.RunCommand("edit.delete");
    return Explain("mixed whole-wire and native partial deletion is atomic",w.Session().GetDocument().Revision()==revision
        &&w.Session().GetDocument().FindEntity(whole.entityId)&&w.Session().GetDocument().FindEntity(copied)
        &&w.Session().GetDocument().Snapshot().entities.size()==before);
}
bool FrozenCopyKeepsPickableEdgesCase(V2MainWindow& w,bool face)
{
    if(!OutputBox(w))return false;
    const auto originals=app::SelectAllOfKind(w.Session().GetDocument().Snapshot(),domain::EntityKind::Part);
    app::SelectionRef ref;ref.entityId=originals.entityIds.front();ref.kind=app::SelectionElementKind::Face;ref.pickedFaceIndex=0;
    w.Viewport().SetSelection(face?app::SelectionSet{originals.entityIds,{ref}}:originals);
    auto* output=V2OutputTool::Open(w,3);
    if(face)output->findChild<QComboBox*>("outputScope")->setCurrentIndex(1);
    if(!output->SaveTo(QString()))return false;output->close();
    base::EntityId copied;
    for(const auto& e:w.Session().GetDocument().Snapshot().entities)
        if(e.kind==(face?domain::EntityKind::GuideSurface:domain::EntityKind::Part)
            &&e.id!=originals.entityIds.front())copied=e.id;
    if(copied.IsNil())return false;
    const auto edgeCount=[&]{return std::count_if(w.Session().Scene().curves.begin(),w.Session().Scene().curves.end(),
        [&](const auto& curve){return curve.entityId==copied;});};
    const auto brep=[&]{
        const auto* e=w.Session().GetDocument().FindEntity(copied);
        if(e)for(const auto& f:w.Session().GetDocument().Snapshot().features)if(f.id==e->createdBy)
            if(const auto* frozen=std::get_if<domain::FreezeDerivedDefinition>(&f.definition))return frozen->frozenBrep;
        return std::string{};
    };
    const auto originalBrep=brep();
    const int expected=face?4:12;
    if(!Explain("independent native copy has all pickable edges",edgeCount()==expected&&!originalBrep.empty()))return false;
    if(!NativePartialDeletePreservesObjects(w,copied,face))return false;
    if(!w.SaveAndReopen(QStringLiteral("native-copy-pickable-edges.kcd2")))return false;
    if(!Explain("native edge restoration preserves the authoritative BRep after reopen",
        edgeCount()==expected&&brep()==originalBrep&&CountOfKind(w,domain::EntityKind::Part)==(face?1:2)
        &&CountOfKind(w,domain::EntityKind::Wire)==1))return false;
    w.Viewport().SetSelection(app::SelectionSet{{copied}});w.RunCommand("edit.delete");
    if(!Explain("explicit whole-object deletion remains available",!w.Session().GetDocument().FindEntity(copied)))return false;
    w.RunCommand("edit.undo");
    return Explain("whole-object Delete Undo restores the exact native object",brep()==originalBrep&&edgeCount()==expected);
}
bool FrozenCopyKeepsPickableEdges(V2MainWindow& w)
{
    return FrozenCopyKeepsPickableEdgesCase(w,false)&&FrozenCopyKeepsPickableEdgesCase(w,true);
}

bool FormatSurvivesCountRefresh(V2MainWindow&)
{
    for(const auto format:{app::ExportFormat::Svg,app::ExportFormat::Dxf,app::ExportFormat::Pdf,app::ExportFormat::Step}) {
        V2ExportDock dock(nullptr);app::ExportCounts counts;counts.selectedFabricationPanels=1;counts.patternPages=1;counts.project=1;
        dock.SetCounts(counts);
        if(!dock.ChooseFormat(format))return false;
        dock.SetCounts(counts);
        if(!Explain("unchanged export counts preserve the explicitly requested format",dock.State().format==format
            &&dock.State().target==app::ExportTarget::SelectedFabricationPanels))return false;
        counts.selectedFabricationPanels=2;dock.SetCounts(counts);
        if(!Explain("positive subset count changes retain format and subset",dock.State().format==format
            &&dock.State().target==app::ExportTarget::SelectedFabricationPanels))return false;
        counts.selectedFabricationPanels=0;dock.SetCounts(counts);
        if(!Explain("lost selected panels never become the whole pattern or another format",dock.State().format==format
            &&dock.State().target==app::ExportTarget::SelectedFabricationPanels&&!dock.CanRun()))return false;
        counts.selectedFabricationPanels=1;dock.SetCounts(counts);
        if(dock.State().format!=format)return false;
    }
    V2ExportDock automatic(nullptr);app::ExportCounts counts;counts.visibleParts=1;counts.project=1;automatic.SetCounts(counts);
    if(!automatic.ChooseFormat(app::ExportFormat::Step))return false;
    QTemporaryDir folder;if(!folder.isValid())return false;
    automatic.SetContentMaker([](const app::ExportRequest&){return base::Result<std::string>::Success("state test only; never written");});
    automatic.ChoosePath(folder.filePath("unused.step"));
    if(!Explain("compatible automatic export is initially ready",automatic.CanRun()))return false;
    counts.visibleParts=0;counts.selectedWires=1;automatic.SetCounts(counts);
    if(!Explain("incompatible automatic selection cannot silently change the requested format or export the old scope",
        automatic.State().format==app::ExportFormat::Step&&!automatic.CanRun()
        &&!automatic.RunNow()&&!QFile::exists(folder.filePath("unused.step"))))return false;
    if(!automatic.ChooseFormat(app::ExportFormat::Svg))return false;
    if(!Explain("choosing a supported format restores the new selected target",automatic.State().format==app::ExportFormat::Svg
        &&automatic.State().target==app::ExportTarget::SelectedWires))return false;
    V2ExportDock project(nullptr);counts={};counts.project=1;project.SetCounts(counts);
    if(!project.ChooseFormat(app::ExportFormat::Kcd2))return false;
    counts.selectedWires=1;counts.selectedEntities=1;project.SetCounts(counts);
    return Explain("automatic KCD2 follows selected entities while preserving the requested format",
        project.State().target==app::ExportTarget::SelectedEntities&&project.State().format==app::ExportFormat::Kcd2);
}

bool FormatCommandResolvesCompatibleSelection(V2MainWindow&)
{
    V2ExportDock dock(nullptr);app::ExportCounts counts;
    counts.visibleParts=2;counts.selectedFabricationPanels=3;counts.patternPages=1;counts.project=1;
    dock.SetCounts(counts);
    if(!Explain("PDF command resolves selected fabrication panels while solids stay visible",
        dock.ChooseFormat(app::ExportFormat::Pdf)&&dock.State().target==app::ExportTarget::SelectedFabricationPanels
        &&dock.State().targetChosenByUser))return false;
    counts.selectedFabricationPanels=0;dock.SetCounts(counts);
    if(!Explain("empty selected panels cannot silently become another export",dock.State().target==app::ExportTarget::SelectedFabricationPanels
        &&!dock.CanRun()))return false;
    if(!dock.ChooseTarget(app::ExportTarget::VisibleParts))return false;
    if(!Explain("explicit solid scope is never replaced for a 2D format",!dock.ChooseFormat(app::ExportFormat::Svg)
        &&dock.State().target==app::ExportTarget::VisibleParts))return false;
    V2ExportDock wires(nullptr);counts.selectedWires=2;counts.selectedFabricationPanels=3;wires.SetCounts(counts);
    if(!Explain("selected wires take precedence over an unrelated active manufacturing model",
        wires.ChooseFormat(app::ExportFormat::Dxf)&&wires.State().target==app::ExportTarget::SelectedWires))return false;
    V2ExportDock pattern(nullptr);counts.selectedWires=0;counts.selectedFabricationPanels=0;pattern.SetCounts(counts);
    if(!Explain("current pattern can be exported beside visible solids",pattern.ChooseFormat(app::ExportFormat::Svg)
        &&pattern.State().target==app::ExportTarget::CurrentPattern))return false;
    V2ExportDock missing(nullptr);counts.patternPages=0;missing.SetCounts(counts);
    return Explain("no compatible selected or pattern target remains a refusal",!missing.ChooseFormat(app::ExportFormat::Pdf)
        &&missing.State().target==app::ExportTarget::VisibleParts);
}
}
std::vector<SelfTestCase> OutputCases(){auto cases=std::vector<SelfTestCase>{
    {"HP-OUT-22 contacting parts export as individual closed STL entries", PartStlArchive},
    {"HP-OUT-21 pattern preview matches paper SVG coordinates", PatternPreviewPrintCoordinates},
    {"HP-OUT-20 compact native boundary remains reusable as one wire",CompactNativeBoundaryOutput},{"HP-OUT-19 explicit export format survives count refresh",FormatSurvivesCountRefresh},{"HP-OUT-18 format command resolves compatible explicit selection",FormatCommandResolvesCompatibleSelection},{"HP-OUT-15 native copy retains pickable edges after reopen",FrozenCopyKeepsPickableEdges},{"HP-OUT-13 visible output respects hidden ancestors",VisibleOutputHonorsAncestors},{"HP-OUT-14 explicit hidden wire and solid selection remains exportable",ExplicitHiddenOutput},{"HP-OUT-12 wire-only independent copy preserves existing shapes",WireCopyKeepsExistingShapes},{"HP-OUT-11 small STEP uses model accuracy",SmallAccurateStep},{"HP-OUT-10 selected fabrication patterns exclude other panels",SelectedPatternPanels},{"HP-OUT-09 same revision different document rejects stale export",OutputAcrossDocuments},{"HP-OUT-08 prepared output reuse and format changes",OutputPreviewReuse},{"HP-OUT-07 output snapshot and placement ownership",CaseOutputOwnership},{"HP-OUT-06 面と点の選択部分出力",CaseOutputSubelements},{"HP-OUT-04 近似の指定部材と生成配置の取消",CaseOutputManufacturing},{"HP-OUT-05 3D選択と選び直し",CaseOutputSelectionRecovery},{"HP-OUT-01 選択先行と道具先行の出力・3Dプレビュー・混在形式",CaseSelectedOutput},{"HP-OUT-02 同一と別KCDの配置・BRep保存・Undo再生成",CaseOutputPlacement},{"HP-OUT-03 不正な配置を拒否し元文書を保持",CaseOutputPlacementInvalid}};const auto merge=OutputMergeCases();cases.insert(cases.end(),merge.begin(),merge.end());return cases;}
}
