#include "V2SelfTest.h"
#include "V2EntityTree.h"
#include "V2LoopFacesTool.h"
#include "V2MainWindow.h"
#include "V2Ribbon.h"
#include "V2ThickenDock.h"
#include "V2Viewport.h"
#include "kachakacha/app/Selection.h"
#include "kachakacha/domain/Entity.h"
#include "kachakacha/geometry/CurveSegment.h"
#include "kachakacha/geometry/CurveSampling.h"
#include "kachakacha/geometry/WireEdit.h"
#include "kachakacha/io/DocumentFile.h"
#include "kachakacha/modeling/MeshPick.h"
#include <QApplication>
#include <QByteArray>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFile>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QLabel>
#include <QMouseEvent>
#include <QPixmap>
#include <QPointF>
#include <QPushButton>
#include <QString>
#include <QTreeWidgetItem>
#include <QWidget>
#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

namespace kachakacha::v2::selftest {
namespace {
using base::EntityId;
using domain::EntityKind;
using geometry::CurveSegment;
using geometry::Vector3;
// Reload reconstructs unit frames. Permit only machine roundoff in numeric fields;
// object keys, array order/length, IDs, references and all other values stay exact.
bool RoundTripValueEqual(const QJsonValue& a,const QJsonValue& b)
{
    if(a.type()!=b.type())return false;
    if(a.isDouble()){
        const double x=a.toDouble(),y=b.toDouble();
        return std::isfinite(x)&&std::isfinite(y)&&std::abs(x-y)
            <=4*std::numeric_limits<double>::epsilon()*std::max({1.,std::abs(x),std::abs(y)});
    }
    if(a.isArray()){
        const auto x=a.toArray(),y=b.toArray();if(x.size()!=y.size())return false;
        for(qsizetype i=0;i<x.size();++i)if(!RoundTripValueEqual(x[i],y[i]))return false;
        return true;
    }
    if(a.isObject()){
        const auto x=a.toObject(),y=b.toObject();if(x.keys()!=y.keys())return false;
        for(auto it=x.begin();it!=x.end();++it)if(!RoundTripValueEqual(it.value(),y.value(it.key())))return false;
        return true;
    }
    return a==b;
}
bool RoundTripContentEqual(const std::string& a,const std::string& b)
{
    QJsonParseError firstError,secondError;
    const auto x=QJsonDocument::fromJson(QByteArray::fromStdString(a),&firstError);
    const auto y=QJsonDocument::fromJson(QByteArray::fromStdString(b),&secondError);
    return firstError.error==QJsonParseError::NoError&&secondError.error==QJsonParseError::NoError
        &&x.isObject()&&y.isObject()&&RoundTripValueEqual(x.object(),y.object());
}
void MouseClick(QWidget& target,const QPointF& p,Qt::KeyboardModifiers modifiers)
{
    for(const auto type:{QEvent::MouseButtonPress,QEvent::MouseButtonRelease}){
        QMouseEvent event(type,p,QPointF(target.mapToGlobal(p.toPoint())),Qt::LeftButton,
            type==QEvent::MouseButtonPress?Qt::LeftButton:Qt::NoButton,modifiers);
        QApplication::sendEvent(&target,&event);
    }
}

bool OwnerPickInputs(V2MainWindow& window, const std::vector<EntityId>& inputs, bool viewportPick);

bool CaseLoopFacesSplineDivider(V2MainWindow& window, bool viewportPick)
{
    window.RunCommand("file.new");
    const auto spline = CurveSegment::MakeCubicBSpline({{-18, -9, 0}, {-12, -9, 0}, {-5, -11, 0},
        {5, -11, 0}, {12, -9, 0}, {18, -9, 0}}).Value();
    const auto start = spline.StartPoint();
    const auto end = spline.EndPoint();
    const auto junction = spline.Evaluate(0.58);
    const Vector3 upperStart{start.x, 10, 0}, upperEnd{end.x, 10, 0};
    const auto line = [](Vector3 a, Vector3 b) { return CurveSegment::MakeLine(a, b).Value(); };
    const std::vector<CurveSegment> input{spline, line(end, upperEnd), line(upperEnd, upperStart),
        line(upperStart, start), line(junction, {junction.x, 10, 0})};
    std::vector<EntityId> ids;
    for (const auto& curve : input) {
        const auto id = window.AddPlainWire({curve}, "屋根輪郭", false);
        if (id.IsNil()) return false;
        ids.push_back(id);
    }
    const auto unrelated = window.AddPlainWire({line({-4, 18, 0}, {4, 18, 0})}, "別の線", false);
    if (unrelated.IsNil() || !window.SaveAndReopen("spline-divider-input.kcd2")) return false;

    window.resize(1600, 1000);
    window.Viewport().SetViewDirection(ViewDirection::Top);
    window.RunCommand("selection.activate");
    QApplication::processEvents();
    if (!Explain("only the five requested wires are selected", OwnerPickInputs(window, ids, viewportPick))) return false;
    window.RunCommand("surface.from_lines");
    QApplication::processEvents();
    const auto& plan = window.LoopFacesTool().Plan();
    if (!Explain("two face candidates and a surface preview at the spline junction",
            plan && plan->faces.size() == 2 && window.Viewport().ToolPreviewFaceCount() > 0)) return false;
    if (!window.LoopFacesTool().HandleKey(Qt::Key_Return)) return false;
    const auto hasBothFaces = [&] { return CountOfKind(window, EntityKind::GuideSurface) == 2
        && window.Session().GetDocument().FindEntity(unrelated); };
    if (!Explain("both faces commit and the unselected wire remains", hasBothFaces())) return false;
    window.RunCommand("edit.undo");
    if (!Explain("undo restores the original spline and removes both faces",
            CountOfKind(window, EntityKind::GuideSurface) == 0 && window.Session().GetDocument().FindEntity(ids.front()))) return false;
    window.RunCommand("edit.redo");
    return Explain("redo and reopen preserve both faces and the unselected wire", hasBothFaces()
        && window.SaveAndReopen("spline-divider.kcd2") && hasBothFaces() && window.RebuildProblems().isEmpty());
}

bool CaseLoopFacesSplineOpeningAcrossDivider(V2MainWindow& window, bool dividedWire, bool viewportPick,
    bool extraHole, bool curved = false)
{
    window.RunCommand("file.new");
    const auto line = [](Vector3 a, Vector3 b) { return CurveSegment::MakeLine(a, b).Value(); };
    const double bend = curved ? 0.005 : 0.0;
    const auto point = [bend](double x, double y) { return Vector3{x, y, bend * x * x}; };
    const auto across = [&](double a, double b, double y) {
        if (!curved) return line(point(a, y), point(b, y));
        const double step = (b - a) / 3;
        auto firstPole = point(a + step, y);
        auto secondPole = point(b - step, y);
        firstPole.z = point(a, y).z + 2 * bend * a * step;
        secondPole.z = point(b, y).z - 2 * bend * b * step;
        return CurveSegment::MakeCubicBezier({point(a, y), firstPole, secondPole, point(b, y)}).Value();
    };
    const auto outer = window.AddPlainWire({across(-18, 18, -12), line(point(18, -12), point(18, 12)),
        across(18, -18, 12), line(point(-18, 12), point(-18, -12))}, "屋根外周", false);
    const auto spline = [&](double y, double offset) {
        auto poles = std::vector<Vector3>{point(-10, y), point(-6, y), point(-2, y + offset),
            point(2, y + offset), point(6, y), point(10, y)};
        // Uniform cubic basis adds the constant second moment of the four-mm spacing.
        for (auto& pole : poles) pole.z -= 16 * bend / 3;
        return CurveSegment::MakeCubicBSpline(std::move(poles)).Value();
    };
    const auto low = spline(-3, -.5);
    const auto high = geometry::ReverseCurve(spline(3, .5)).Value();
    const auto hole = window.AddPlainWire({low, line(low.EndPoint(), high.StartPoint()),
        high, line(high.EndPoint(), low.StartPoint())}, "中央の開口", false);
    const Vector3 bottom{0, -12, 0}, top{0, 12, 0};
    const auto demand = dividedWire ? std::vector<CurveSegment>{line(bottom, low.Evaluate(.5)),
        line(low.Evaluate(.5), high.Evaluate(.5)), line(high.Evaluate(.5), top)} : std::vector<CurveSegment>{line(bottom, top)};
    const auto divider = window.AddPlainWire(demand, "中央の分割線", false);
    std::vector<EntityId> selected{outer, hole, divider};
    if (extraHole) selected.push_back(window.AddPlainWire({CurveSegment::MakeCircle(
        {-12, 7, 0}, {0, 0, 1}, {1, 0, 0}, 1.4).Value()}, "独立した開口", false));
    if (std::any_of(selected.begin(), selected.end(), [](auto id) { return id.IsNil(); })
        || !window.SaveAndReopen("spline-opening-input.kcd2")) return false;

    window.resize(1600, 1000);
    window.Viewport().SetViewDirection(ViewDirection::Top);
    window.RunCommand("selection.activate");
    if (!Explain("only the roof, openings, and divider are selected", OwnerPickInputs(window, selected, viewportPick))) return false;
    window.RunCommand("surface.from_lines");
    if (viewportPick && !window.LoopFacesTool().Dock()->ClickWholeWires()) return false;
    QApplication::processEvents();
    const auto& plan = window.LoopFacesTool().Plan();
    if (plan) Note(plan->summaryJa.c_str());
    if (!Explain("both halves have a surface preview", plan && plan->faces.size() == 2
            && window.Viewport().ToolPreviewFaceCount() > 0)) return false;
    if (!window.LoopFacesTool().HandleKey(Qt::Key_Return)) return false;
    const auto aperturesAndMaterial = [&] {
        std::vector<modeling::ShapeMesh> meshes;
        for (const auto& view : window.Viewport().ShapeViews()) meshes.push_back(view.mesh);
        const auto hit = [&](double x, double y) { return modeling::PickMesh(meshes, {x, y, 20}, {0, 0, -1}).has_value(); };
        return meshes.size() == 2 && !hit(-4, 0) && !hit(4, 0) && hit(-4, 7) && hit(4, 7)
            && hit(-12, 7) != extraHole;
    };
    if (!Explain("both opening halves are clear and both roof halves contain material", aperturesAndMaterial())) return false;
    const auto imageDirectory = qEnvironmentVariable("KACHACAD_TOOL_AUDIT_DIR");
    if (curved && !imageDirectory.isEmpty()) {
        window.Viewport().SetViewDirection(ViewDirection::Isometric);
        window.Viewport().FitToDocument();
        QApplication::processEvents();
        if (!window.grab().save(imageDirectory + "/curved-roof-opening.png")) return false;
    }
    window.RunCommand("edit.undo");
    if (!Explain("one undo removes both guides", CountOfKind(window, EntityKind::GuideSurface) == 0)) return false;
    window.RunCommand("edit.redo");
    return Explain("redo and reopen retain the open areas and both roof halves", aperturesAndMaterial()
        && window.SaveAndReopen("spline-opening-both.kcd2") && aperturesAndMaterial() && window.RebuildProblems().isEmpty());
}

bool CaseLoopFacesPanoramaHrubber(V2MainWindow& window,bool compound=false,bool viewportPick=false)
{
    const QString path=qEnvironmentVariable("KACHACAD_SURFACE_TEST_FILE");
    if(path.isEmpty()||!window.OpenDocumentFile(path))return false;
    window.RunCommand("surface.from_lines");
    app::SelectionSet selection;
    for(const auto& entity:window.Session().GetDocument().Snapshot().entities)
        if(entity.id.ToString().ends_with("169a")||entity.id.ToString().ends_with("16a5")
            ||entity.id.ToString().ends_with("1a32")||entity.id.ToString().ends_with("1a3d"))
            selection.entityIds.push_back(entity.id);
    if(!Explain("パノラマ窓の外周と内周の投影ワイヤ4本を元データから選べる",selection.entityIds.size()==4))return false;
    if(compound){
        std::vector<geometry::CurveSegment> curves;
        for(const auto id:selection.entityIds)for(const auto& curve:window.Session().Scene().curves)
            if(curve.entityId==id)curves.push_back(curve.segment);
        if(!Explain("同じ32区間を1つの複合ワイヤとして選べる",curves.size()==32))return false;
        const auto made=window.Session().AddWire(curves,false,"Hゴムの内外周をまとめた入力");
        if(!made.committed)return false;
        selection.entityIds={made.createdEntityIds.front()};
        if(!window.SaveAndReopen(qEnvironmentVariable("KACHACAD_SURFACE_TEST_OUTPUT")+"-compound-input.kcd2"))return false;
        window.RunCommand("surface.from_lines");
    }
    const auto original=window.Session().GetDocument().Snapshot();
    io::DocumentFile originalFile;originalFile.snapshot=original;
    const auto originalJson=io::WriteDocumentJson(originalFile);
    const auto originalContent=[&]{
        io::DocumentFile current;current.snapshot=window.Session().GetDocument().Snapshot();
        std::erase_if(current.snapshot.entities,[&](const auto& entity){return std::none_of(original.entities.begin(),original.entities.end(),[&](const auto& e){return e.id==entity.id;});});
        std::erase_if(current.snapshot.features,[&](const auto& feature){return std::none_of(original.features.begin(),original.features.end(),[&](const auto& f){return f.id==feature.id;});});
        current.snapshot.revision=original.revision;current.snapshot.evaluationOrder=original.evaluationOrder;
        return io::WriteDocumentJson(current);
    };
    const auto originalsPreserved=[&]{return originalContent()==originalJson;};
    window.Viewport().SetSelection({});QApplication::processEvents();
    if(viewportPick){
        auto& view=window.Viewport();
        window.resize(1600,1000);view.SetViewDirection(ViewDirection::Isometric);view.FitToDocument();
        QApplication::processEvents();
        for(const auto id:selection.entityIds){
            bool pressed=false;
            for(const auto& curve:window.Session().Scene().curves){
                if(curve.entityId!=id||curve.segment.Kind()==geometry::CurveKind::Line)continue;
                const auto pixel=view.Mapping().Project(curve.segment.Evaluate(.43));if(!pixel)continue;
                const QPointF p(pixel->x,pixel->y);view.HoverAt(p);
                for(std::size_t i=0,n=view.CandidateCount();i<n;++i){
                    const auto candidate=view.CurrentCandidate();
                    if(candidate&&candidate->entityId==id&&candidate->segmentId==curve.segmentId){
                        MouseClick(view,p,Qt::ControlModifier);
                        pressed=true;break;
                    }
                    view.CycleCandidate(false);
                }
                if(pressed)break;
            }
            if(!Explain("3Dビューの曲線をCtrlクリックで選び足せる",pressed))return false;
        }
        if(!Explain("3Dの4回のクリックは4ワイヤーの部分区間を選ぶ",view.Selection().entityIds==selection.entityIds
            &&view.Selection().ordered.size()==4&&std::all_of(view.Selection().ordered.begin(),view.Selection().ordered.end(),
                [](const auto& ref){return ref.segmentId.has_value();})))return false;
        QApplication::processEvents();
        const auto& partialPlan=window.LoopFacesTool().Plan();
        if(partialPlan)Note(partialPlan->summaryJa.c_str());
        if(!Explain("4部分区間を選んだだけでは窓枠の帯にならず、原本を変えない",partialPlan
            &&partialPlan->summaryJa.find("穴 1個")==std::string::npos&&originalsPreserved()))return false;
        auto* whole=window.findChild<QPushButton*>("loopFacesWholeWires");
        if(!Explain("選択した区間数とワイヤー全体を使うボタンが右棚に見える",whole&&whole->isVisible()
            &&whole->isEnabled()&&window.LoopFacesTool().Dock()->SelectionTextJa().contains(QStringLiteral("4区間"))))return false;
        const auto output=qEnvironmentVariable("KACHACAD_SURFACE_TEST_OUTPUT");
        if(!output.isEmpty())window.grab().save(output+"-partial-selection.png");
        MouseClick(*whole,whole->rect().center(),Qt::NoModifier);
        QApplication::processEvents();
        if(!Explain("1回のボタン操作で指定4本の全32区間を使い原本は不変",view.Selection().entityIds==selection.entityIds
            &&app::SelectedCurves(view.Selection(),window.Session().Scene()).size()==32&&originalsPreserved()
            &&!whole->isVisible()))return false;
        if(!output.isEmpty())window.grab().save(output+"-whole-selection.png");
    }else{
        auto* tree=window.EntityTree();if(!tree)return false;
        for(std::size_t i=0;i<selection.entityIds.size();++i){
            auto* item=tree->FindKey("entity:"+QString::fromStdString(selection.entityIds[i].ToString()));
            if(!item)return false;
            for(auto* parent=item->parent();parent;parent=parent->parent())parent->setExpanded(true);
            tree->scrollToItem(item);QApplication::processEvents();
            MouseClick(*tree->viewport(),tree->visualItemRect(item).center(),i?Qt::ControlModifier:Qt::NoModifier);
        }
        if(!Explain("左ペインのCtrlクリックから指定した入力だけを選べる",window.Viewport().Selection().entityIds==selection.entityIds))return false;
    }
    QApplication::processEvents(); // Let the queued preview run after the final mouse release.
    const auto& plan=window.LoopFacesTool().Plan();
    if(plan)Note(plan->summaryJa.c_str());
    if(!Explain("投影区間の継ぎ目を含む窓枠の面候補を表示する",
        plan&& !plan->faces.empty() && window.Viewport().ToolPreviewFaceCount()>0))return false;
    const double tolerance=window.LoopFacesTool().Dock()->JoinToleranceValue();
    if(!Explain("窓全体を埋めず1つの穴を持つ帯を下見する",plan->faces.size()==1
        &&plan->summaryJa.find("穴 1個")!=std::string::npos))return false;
    const QString toleranceLabel=QStringLiteral("文書の接続許容値をそのまま使う（実値 %1）")
        .arg(tolerance,0,'f',3);
    if(!Explain(toleranceLabel.toUtf8().constData(),
        std::abs(tolerance-window.Session().GetDocument().Snapshot().settings.tolerance.interactiveJoinMm)<1e-10))return false;
    const int before=CountOfKind(window,EntityKind::GuideSurface);
    const int wires=CountOfKind(window,EntityKind::Wire);
    std::vector<EntityId> priorSurfaces;
    for(const auto& entity:window.Session().GetDocument().Snapshot().entities)
        if(entity.kind==EntityKind::GuideSurface)priorSurfaces.push_back(entity.id);
    if(!window.LoopFacesTool().HandleKey(Qt::Key_Return))return false;
    QApplication::processEvents();
    const QString buildLabel=QStringLiteral("候補を面にして元の投影ワイヤを保つ（%1）").arg(window.StatusText());
    const bool surfaceMade=CountOfKind(window,EntityKind::GuideSurface)>before;
    if(!Explain(buildLabel.toUtf8().constData(),surfaceMade))return false;
    const QString outputRoot=qEnvironmentVariable("KACHACAD_SURFACE_TEST_OUTPUT");
    const QString output=outputRoot.isEmpty()?QString():outputRoot+(compound?"-compound":"");
    if(!output.isEmpty()){
        window.Viewport().SetViewDirection(ViewDirection::Isometric);
        window.Viewport().FitToDocument();QApplication::processEvents();
        window.grab().save(output+QStringLiteral("-h-rubber-made-face.png"));
    }
    if(!Explain("面を作っても輪郭ワイヤを全て消さない",CountOfKind(window,EntityKind::Wire)>=wires))return false;
    EntityId madeSurface;
    for(const auto& entity:window.Session().GetDocument().Snapshot().entities)
        if(entity.kind==EntityKind::GuideSurface
            &&std::find(priorSurfaces.begin(),priorSurfaces.end(),entity.id)==priorSurfaces.end())madeSurface=entity.id;
    if(!Explain("作った面を選択できる",!madeSurface.IsNil()))return false;
    const auto hits=[&](EntityId id,Vector3 origin,Vector3 direction){
        for(const auto& shape:window.Viewport().ShapeViews())if(shape.entityId==id)
            for(const auto& tri:shape.mesh.triangles)if(modeling::RayHitsTriangle(origin,direction,tri))return true;
        return false;
    };
    const auto hollowBand=[&](EntityId id){return !hits(id,{10,0,21.5},{0,-1,0})
        &&hits(id,{10,0,25.35},{0,-1,0})&&hits(id,{10,0,18.15},{0,-1,0})
        &&hits(id,{30,-20.65,21.5},{-1,0,0});};
    if(!Explain("窓内を空けたまま前面の上下と側面にHゴムの帯を残す",hollowBand(madeSurface)&&originalsPreserved()))return false;
    app::SelectionSet faceSelection;faceSelection.entityIds={madeSurface};
    window.Viewport().SetSelection(faceSelection);QApplication::processEvents();
    const auto* selectedFace=window.Session().GetDocument().FindEntity(madeSurface);
    if(!Explain("厚み付け前に選択欄が新しい形状ガイドの面を指す",
        window.Viewport().Selection().entityIds.size()==1
            &&window.Viewport().Selection().entityIds.front()==madeSurface
            &&selectedFace&&selectedFace->kind==EntityKind::GuideSurface))return false;
    window.RunCommand("part.thicken");
    auto* amount=window.findChild<QDoubleSpinBox*>("thickenAmount");
    if(!Explain("面の厚み設定欄が開く",amount!=nullptr))return false;
    if(!Explain(window.ThickenDock().SurfaceTextJa().toUtf8().constData(),
        window.ThickenDock().SurfaceTextJa().contains(QStringLiteral("面"))))return false;
    amount->setValue(.1);
    QApplication::processEvents();
    (void)window.ThickenDock().ClickCorrection(false);
    bool thickened=false;
    const QString thicknessTrace=qEnvironmentVariable("KACHACAD_SURFACE_TEST_OUTPUT")+QStringLiteral("-thickness.txt");
    if(thicknessTrace!=QStringLiteral("-thickness.txt"))QFile::remove(thicknessTrace);
    for(const auto placement:{kachakacha::v2::fabrication::ThicknessPlacement::Centered,
        kachakacha::v2::fabrication::ThicknessPlacement::Inside,
        kachakacha::v2::fabrication::ThicknessPlacement::Outside}){
        if(!window.ThickenDock().ClickPlacementCard(placement))continue;
        QApplication::processEvents();
        const bool confirmed=window.ThickenDock().ClickConfirm();
        if(confirmed&&CountOfKind(window,EntityKind::Part)>0){thickened=true;break;}
        if(thicknessTrace!=QStringLiteral("-thickness.txt")){
            QFile file(thicknessTrace);if(file.open(QIODevice::WriteOnly|QIODevice::Append))
                file.write(QStringLiteral("placement=%1 confirmed=%2\n%3\nstatus=%4\n")
                    .arg(static_cast<int>(placement)).arg(confirmed).arg(window.ThickenDock().StatusTextJa(),window.StatusText())
                    .toUtf8());
        }
    }
    if(!thickened&&!output.isEmpty())window.grab().save(output+QStringLiteral("-h-rubber-thicken-failed.png"));
    if(!Explain("Hゴム面を現実的な0.1 mm厚で立体にできる",thickened))return false;
    if(!Explain("選択した H ゴム面を0.1 mm厚の立体にできる",CountOfKind(window,EntityKind::Part)>0))return false;
    EntityId madePart;
    for(const auto& entity:window.Session().GetDocument().Snapshot().entities)if(entity.kind==EntityKind::Part)madePart=entity.id;
    if(!Explain("厚みを付けても窓と帯と原本のUUID・曲線・参照を保つ",hollowBand(madePart)&&originalsPreserved()))return false;
    if(!output.isEmpty()){
        app::SelectionSet solid;solid.entityIds={madePart};window.Viewport().SetSelection(solid);
        window.Viewport().IsolateSelection();window.RunCommand("view.fit_selection");QApplication::processEvents();
        window.grab().save(output+"-h-rubber-solid.png");window.Viewport().ClearIsolation();
    }
    window.RunCommand("edit.undo");
    if(!Explain("厚み付けだけを取り消して元の面を保つ",CountOfKind(window,EntityKind::Part)==0
        &&CountOfKind(window,EntityKind::GuideSurface)==before+1))return false;
    window.RunCommand("edit.redo");
    if(!Explain("厚み付けをやり直せる",CountOfKind(window,EntityKind::Part)==1&&hollowBand(madePart)&&originalsPreserved()))return false;
    if(!output.isEmpty()){
        const bool reopened=window.SaveAndReopen(output+"-h-rubber-solid.kcd2");
        const bool clean=window.RebuildProblems().isEmpty(),face=hollowBand(madeSurface),part=hollowBand(madePart);
        const bool preserved=RoundTripContentEqual(originalJson,originalContent());
        Note(QStringLiteral("再読込=%1 再計算=%2 面の帯=%3 部品の帯=%4 原本保全=%5 状態=%6")
            .arg(reopened).arg(clean).arg(face).arg(part).arg(preserved).arg(window.StatusText()).toUtf8().constData());
        if(!preserved)for(const auto& item:std::vector<std::pair<QString,std::string>>{
            {output+"-original.json",originalJson},{output+"-reopened.json",originalContent()}}){
            QFile file(item.first);if(file.open(QIODevice::WriteOnly))file.write(item.second.data(),static_cast<qint64>(item.second.size()));
        }
        if(!Explain("穴付き面とHゴム立体を保存して実際に再読込できる",reopened&&clean&&face&&part&&preserved))return false;
        return true;
    }
    window.RunCommand("edit.undo");window.RunCommand("edit.undo");
    if(!Explain("面作成を取り消すと元の面数に戻る",CountOfKind(window,EntityKind::GuideSurface)==before))return false;
    return true;
}

bool CaseLoopFacesOpenInner(V2MainWindow& window)
{
    window.RunCommand("file.new");
    const auto line=[](Vector3 a,Vector3 b){return CurveSegment::MakeLine(a,b).Value();};
    const auto first=window.Session().AddWire({line({0,0,0},{20,0,0}),line({20,0,0},{20,20,0}),
        line({20,20,0},{0,20,0}),line({0,20,0},{0,0,0}),line({3,3,0},{7,3,0}),
        line({7,3,0},{7,7,0}),line({7,7,0},{3,7,0})},false,"外周と未閉窓");
    const auto second=window.Session().AddWire({line({12,3,0},{16,3,0}),line({16,3,0},{16,7,0}),
        line({16,7,0},{12,7,0}),line({12,7,0},{12,3,0})},true,"閉じた別の窓");
    if(!first.committed||!second.committed||!window.SaveAndReopen("open-inner-loop.kcd2"))return false;
    app::SelectionSet selected;selected.entityIds={first.createdEntityIds.front(),second.createdEntityIds.front()};
    window.Viewport().SetSelection(selected);window.RunCommand("surface.from_lines");
    QApplication::processEvents();
    if(!Explain("別の閉じた穴があっても未閉窓を黙って埋めず、確定を止める",
        window.LoopFacesTool().Plan()&&window.LoopFacesTool().Plan()->faces.empty()
        &&!window.LoopFacesTool().Dock()->ConfirmEnabled()
        &&window.LoopFacesTool().Dock()->SummaryTextJa().contains(QStringLiteral("内側"))))return false;
    const auto revision=window.Session().GetDocument().Revision();
    window.HandleToolKey(Qt::Key_Return,nullptr);
    if(!Explain("Enterを押しても選択と原本と履歴を変更しない",window.Session().GetDocument().Revision()==revision
        &&CountOfKind(window,EntityKind::GuideSurface)==0&&window.Viewport().Selection().entityIds==selected.entityIds))return false;
    window.HandleToolKey(Qt::Key_Escape,nullptr);
    window.RunCommand("draw.line");window.RunCommand("surface.from_lines");
    const auto close=window.Session().AddWire({line({3,7,0},{3,3,0})},false,"未閉窓を閉じる辺");
    if(!close.committed||!window.SaveAndReopen("closed-inner-loop.kcd2"))return false;
    selected.entityIds.push_back(close.createdEntityIds.front());
    window.Viewport().SetSelection(selected);window.RunCommand("surface.from_lines");
    QApplication::processEvents();
    const auto& plan=window.LoopFacesTool().Plan();
    if(!Explain("不足辺を加えれば2つの穴を持つ1枚の面に戻れる",plan&&plan->faces.size()==1
        &&plan->summaryJa.find("穴 2個")!=std::string::npos))return false;
    window.HandleToolKey(Qt::Key_Return,nullptr);
    return Explain("修復後は元の3ワイヤを残して穴付き面を確定する",CountOfKind(window,EntityKind::GuideSurface)==1
        &&CountOfKind(window,EntityKind::Wire)==3);
}

bool CaseLoopFacesSeparateOpenInner(V2MainWindow& window)
{
    window.RunCommand("file.new");
    const std::vector<Vector3> corners{{0,0,0}, {20,0,0}, {20,20,0}, {0,20,0}};
    app::SelectionSet selected;
    for (std::size_t i = 0; i < corners.size(); ++i) {
        const auto edge = CurveSegment::MakeLine(corners[i], corners[(i + 1) % corners.size()]);
        if (!edge.HasValue()) return false;
        const auto wire = window.Session().AddWire({edge.Value()}, false, "外周辺");
        if (!wire.committed) return false;
        selected.entityIds.push_back(wire.createdEntityIds.front());
    }
    const auto opening = CurveSegment::MakeCubicBezier({{3,3,0}, {8,3,0}, {8,7,0}, {3,7,0}});
    if (!opening.HasValue()) return false;
    const auto wire = window.Session().AddWire({opening.Value()}, false, "閉じていない窓の曲線");
    if (!wire.committed) return false;
    selected.entityIds.push_back(wire.createdEntityIds.front());
    window.Viewport().SetSelection(selected);
    window.RunCommand("surface.from_lines");
    const auto revision = window.Session().GetDocument().Revision();
    const auto& plan = window.LoopFacesTool().Plan();
    if (!Explain("外周が一面でも選択した内部区間を残して確定を止める",
            plan && plan->faces.empty() && !window.LoopFacesTool().Dock()->ConfirmEnabled())) return false;
    window.HandleToolKey(Qt::Key_Return, nullptr);
    if (!Explain("Enterを押しても面や履歴は増えない",
            window.Session().GetDocument().Revision() == revision
            && CountOfKind(window, EntityKind::GuideSurface) == 0)) return false;
    selected.entityIds.pop_back();
    window.Viewport().SetSelection(selected);
    window.HandleToolKey(Qt::Key_Return, nullptr);
    return Explain("内側の区間を選択解除すれば元の外周だけで面を作れる",
        CountOfKind(window, EntityKind::GuideSurface) == 1 && CountOfKind(window, EntityKind::Wire) == 5);
}

bool CaseLoopFacesAlignsNearPlanarEnds(V2MainWindow& window)
{
    const auto prepare = [&](double innerHeight, bool includeInnerChord, bool outerArcOffPlane = false) {
        window.RunCommand("file.new");
        const auto profile = [&](double radius, double y, double z, bool includeChord, bool arcChord) {
            constexpr double gap = 0.000017;
            const double bottom = y - radius * 0.3;
            std::vector<CurveSegment> curves{CurveSegment::MakeCircularArc({0,y,z}, {0,0,1},
                {1,0,0}, radius, 0, std::acos(-1.0)).Value()};
            curves.push_back(CurveSegment::MakeLine({-radius,y,z+gap}, {-radius,bottom,z+gap}).Value());
            if (arcChord) {
                const double arcRadius = radius * 1.4;
                const double centerOffset = std::sqrt(arcRadius * arcRadius - radius * radius);
                const double sweep = 2 * std::atan2(radius, centerOffset);
                curves.push_back(CurveSegment::MakeCircularArc({0,bottom+centerOffset,z+gap}, {0,0,1},
                    {1,0,0}, arcRadius, -std::acos(-1.0)/2 - sweep/2, sweep).Value());
            } else if (includeChord)
                curves.push_back(CurveSegment::MakeLine({-radius,bottom,z+gap}, {radius,bottom,z+gap}).Value());
            curves.push_back(CurveSegment::MakeLine({radius,bottom,z+gap}, {radius,y,z+gap}).Value());
            return window.Session().AddWire(std::move(curves), false, "面の試験輪郭");
        };
        const auto outer = profile(10, 0, 0, true, outerArcOffPlane);
        const auto inner = profile(2, 3, innerHeight, includeInnerChord, false);
        if (!outer.committed || !inner.committed || !window.SaveAndReopen("nearly-planar-hole.kcd2")) return false;
        app::SelectionSet selection;
        selection.entityIds = {outer.createdEntityIds.front(), inner.createdEntityIds.front()};
        window.Viewport().SetSelection(std::move(selection));
        window.RunCommand("surface.from_lines");
        QApplication::processEvents();
        return true;
    };
    const auto corrected = [&] {
        const auto& plan = window.LoopFacesTool().Plan();
        return plan && plan->faces.size() == 1 && plan->summaryJa.find("穴 1個") != std::string::npos
            && plan->summaryJa.find("共通平面へ補正") != std::string::npos;
    };
    if (!prepare(0, true, true)) return false;
    if (!corrected()) {
        const auto& plan = window.LoopFacesTool().Plan();
        if (plan) Note(plan->summaryJa.c_str());
        return Explain("closed planar projection previews one hole with its movement bound", false);
    }
    window.HandleToolKey(Qt::Key_Return, nullptr);
    if (!Explain("the face and its untouched source wires survive reopening",
            CountOfKind(window, EntityKind::GuideSurface) == 1
            && window.SaveAndReopen("nearly-planar-hole-result.kcd2")
            && CountOfKind(window, EntityKind::GuideSurface) == 1
            && CountOfKind(window, EntityKind::Wire) == 2 && window.RebuildProblems().isEmpty())) return false;
    if (!prepare(0, false) || !Explain("a genuinely missing inner chord cannot be aligned into a hole", !corrected()))
        return false;
    const auto beforeOpen = window.Session().GetDocument().Snapshot();
    if (!Explain("a projected outer cycle cannot be confirmed over the open inner chord",
            window.LoopFacesTool().Plan() && window.LoopFacesTool().Plan()->faces.empty()
            && window.LoopFacesTool().Plan()->summaryJa.find("内側") != std::string::npos
            && !window.LoopFacesTool().Dock()->ConfirmEnabled())) return false;
    window.HandleToolKey(Qt::Key_Return, nullptr);
    if (!Explain("refusal leaves both wires and history in place",
            window.Session().GetDocument().Revision() == beforeOpen.revision
            && CountOfKind(window, EntityKind::GuideSurface) == 0
            && CountOfKind(window, EntityKind::Wire) == 2)) return false;
    if (!prepare(0.001, true)) return false;
    return Explain("nested outlines from separate planes cannot be flattened together", !corrected());
}

bool CaseLoopFacesAlignsClosedTiltedHole(V2MainWindow& window)
{
    constexpr double tilt = .00003;
    const auto select = [&](double offset, bool includeSecondHalf) {
        window.RunCommand("file.new");
        const auto arc = [](double radius, double height, double angle, double first) {
            return CurveSegment::MakeCircularArc({0,0,height}, {-std::sin(angle),0,std::cos(angle)},
                {std::cos(angle),0,std::sin(angle)}, radius, first, std::acos(-1.)).Value();
        };
        const double half = std::acos(-1.);
        app::SelectionSet selection;
        for (const auto& curves : {std::vector{arc(5,0,0,0),arc(5,0,0,half)},
                std::vector{arc(3,offset,tilt,0)},std::vector{arc(3,offset,tilt,half)}}) {
            if (!includeSecondHalf && selection.entityIds.size() == 2) break;
            const auto id = window.AddPlainWire(curves, "閉じた輪郭の試験", false);
            if (id.IsNil()) return false;
            selection.entityIds.push_back(id);
        }
        window.Viewport().SetSelection(std::move(selection));
        window.RunCommand("surface.from_lines");
        QApplication::processEvents();
        return true;
    };
    const auto corrected = [&] {
        const auto& plan = window.LoopFacesTool().Plan();
        return plan && plan->faces.size() == 1 && plan->summaryJa.find("穴 1個") != std::string::npos
            && plan->summaryJa.find("共通平面へ補正") != std::string::npos;
    };
    if (!select(0.,true) || !Explain("two closed contours align where the tilted hole crosses the outer plane", corrected()))
        return false;
    window.HandleToolKey(Qt::Key_Return, nullptr);
    if (!Explain("the aligned hole is rebuilt from all three original wires",
            CountOfKind(window, EntityKind::GuideSurface) == 1
            && window.SaveAndReopen("tilted-closed-opening.kcd2")
            && CountOfKind(window, EntityKind::Wire) == 3
            && window.RebuildProblems().isEmpty())) return false;
    if (!select(.001,true) || !Explain("a loop wholly above the reference plane keeps its depth", !corrected()))
        return false;
    if (!select(0.,false) || !Explain("an incomplete opening cannot confirm a filled face",
            !window.LoopFacesTool().Dock()->ConfirmEnabled())) return false;
    window.HandleToolKey(Qt::Key_Return, nullptr);
    return Explain("refusal leaves the selected source wires intact",
        CountOfKind(window, EntityKind::GuideSurface) == 0 && CountOfKind(window, EntityKind::Wire) == 2);
}

bool CaseLoopFacesWholeWires(V2MainWindow& w)
{
    const std::string original=R"({"curve":[1,2],"uuid":"a"})";
    if(!Explain("保存照合は末尾の丸めだけ許し、形状・UUID・配列変更を拒否する",
        RoundTripContentEqual(original,R"({"curve":[1.0000000000000002,2],"uuid":"a"})")
        &&!RoundTripContentEqual(original,R"({"curve":[1.000001,2],"uuid":"a"})")
        &&!RoundTripContentEqual(original,R"({"curve":[1,2],"uuid":"b"})")
        &&!RoundTripContentEqual(original,R"({"curve":[2,1],"uuid":"a"})")
        &&!RoundTripContentEqual(original,R"({"curve":[1],"uuid":"a"})")))return false;
    w.RunCommand("file.new");
    const auto line=[](Vector3 a,Vector3 b){return CurveSegment::MakeLine(a,b).Value();};
    std::vector<EntityId> wires;
    for(double x:{0.,3.,30.}){
        const double size=x==3?4:10;
        const double y=x==3?3:0;
        const auto wire=w.Session().AddWire({line({x,y,0},{x+size,y,0}),line({x+size,y,0},{x+size,y+size,0}),
            line({x+size,y+size,0},{x,y+size,0}),line({x,y+size,0},{x,y,0})},true,"選択範囲の試験");
        if(!wire.committed)return false;wires.push_back(wire.createdEntityIds.front());
    }
    if(!w.SaveAndReopen("whole-wire-selection.kcd2"))return false;
    auto& viewport=w.Viewport();viewport.SetSelection({});w.RunCommand("surface.from_lines");
    viewport.SetViewDirection(ViewDirection::Top);viewport.SetViewCenter({15,8,0});viewport.SetVisibleWidthMm(50);
    QApplication::processEvents();
    for(const auto& curve:w.Session().Scene().curves)if(curve.entityId==wires[0]){
        const auto pixel=viewport.Mapping().Project(curve.segment.Evaluate(.43));if(!pixel)return false;
        MouseClick(viewport,{pixel->x,pixel->y},Qt::ControlModifier);break;
    }
    QApplication::processEvents();
    auto* dock=w.LoopFacesTool().Dock();const auto revision=w.Session().GetDocument().Revision();
    auto* help=w.findChild<QLabel*>("loopFacesHelp");
    if(!Explain("面作成は用途固有の語を使わず輪郭と穴を案内する",help&&help->isVisible()
        &&help->text().contains(QStringLiteral("輪郭"))&&help->text().contains(QStringLiteral("穴"))
        &&!help->text().contains(QStringLiteral("窓"))&&!help->text().contains(QStringLiteral("外周"))))return false;
    const double tolerance=dock->JoinToleranceValue();
    if(!Explain("矩形の1辺だけを3Dで選び、候補が無くても全体切替を表示する",!w.LoopFacesTool().Plan()
        &&dock->SelectionTextJa().contains(QStringLiteral("1区間"))&&dock->ClickWholeWires()))return false;
    QApplication::processEvents();
    if(!Explain("1辺から同じワイヤーの4辺へ広げて面を下見できる",viewport.Selection().entityIds==std::vector<EntityId>{wires[0]}
        &&app::SelectedCurves(viewport.Selection(),w.Session().Scene()).size()==4&&w.LoopFacesTool().Plan()
        &&w.LoopFacesTool().Plan()->faces.size()==1&&viewport.ToolPreviewFaceCount()>0
        &&w.Session().GetDocument().Revision()==revision))return false;
    app::SelectionSet selected;selected.entityIds={wires[0],wires[1]};
    for(auto id:selected.entityIds)for(const auto& curve:w.Session().Scene().curves)if(curve.entityId==id){
        app::SelectionRef ref;ref.entityId=id;ref.kind=app::SelectionElementKind::Edge;ref.segmentId=curve.segmentId;
        selected.ordered.push_back(ref);break;
    }
    w.Viewport().SetSelection(selected);w.RunCommand("surface.from_lines");QApplication::processEvents();
    if(!Explain("部分区間の入力を黙って全体にしない",app::SelectedCurves(w.Viewport().Selection(),w.Session().Scene()).size()==2
        &&dock->SelectionTextJa().contains(QStringLiteral("2区間"))))return false;
    if(!Explain("棚から選んだ2本だけを全体へ広げる",dock->ClickWholeWires()
        &&w.Viewport().Selection().entityIds==selected.entityIds
        &&app::SelectedCurves(w.Viewport().Selection(),w.Session().Scene()).size()==8
        &&!app::IsSelected(w.Viewport().Selection(),wires[2])&&w.Session().GetDocument().Revision()==revision
        &&dock->JoinToleranceValue()==tolerance&&!dock->ClickWholeWires()))return false;
    QApplication::processEvents();
    if(!Explain("全体へ切り替えると1つの穴を持つ1枚の面を下見する",w.LoopFacesTool().Plan()
        &&w.LoopFacesTool().Plan()->faces.size()==1&&w.Viewport().ToolPreviewFaceCount()>0
        &&dock->SummaryTextJa().contains(QStringLiteral("穴 1個"))))return false;
    w.HandleToolKey(Qt::Key_Escape,nullptr);w.RunCommand("draw.line");w.RunCommand("surface.from_lines");
    w.Viewport().SetSelection(selected);QApplication::processEvents();
    if(!Explain("取消して他の道具を経由しても部分選択と全体ボタンへ戻れる",app::SelectedCurves(w.Viewport().Selection(),w.Session().Scene()).size()==2
        &&dock->ClickWholeWires()))return false;
    w.HandleToolKey(Qt::Key_Escape,nullptr);
    return Explain("選択範囲の変更と取消で形状や履歴を変えない",w.Session().GetDocument().Revision()==revision
        &&CountOfKind(w,EntityKind::GuideSurface)==0);
}
} // namespace
namespace {
bool OwnerInputsPreserved(V2MainWindow& w,const auto& original)
{
    io::DocumentFile before,after;before.snapshot=original;after.snapshot=w.Session().GetDocument().Snapshot();
    std::erase_if(after.snapshot.entities,[&](const auto& e){return std::none_of(original.entities.begin(),original.entities.end(),[&](const auto& old){return old.id==e.id;});});
    std::erase_if(after.snapshot.features,[&](const auto& f){return std::none_of(original.features.begin(),original.features.end(),[&](const auto& old){return old.id==f.id;});});
    after.snapshot.revision=original.revision;after.snapshot.evaluationOrder=original.evaluationOrder;
    return RoundTripContentEqual(io::WriteDocumentJson(before),io::WriteDocumentJson(after));
}
bool OwnerPickInputs(V2MainWindow& w,const std::vector<EntityId>& inputs,bool viewportPick)
{
    auto& view=w.Viewport();app::SelectionSet focus;focus.entityIds=inputs;
    view.SetSelection(focus);w.RunCommand("view.fit_selection");view.SetSelection({});
    auto* tree=w.EntityTree();if(!tree)return false;
    for(std::size_t i=0;i<inputs.size();++i){
        if(viewportPick){
            bool picked=false;
            for(const auto kind:{app::SelectionElementKind::Edge,app::SelectionElementKind::Object}){
              for(const auto& curve:w.Session().Scene().curves){
                if(curve.entityId!=inputs[i])continue;
                for(const double parameter:{.23,.43,.67,.83}){
                    const auto pixel=view.Mapping().Project(curve.segment.Evaluate(parameter));if(!pixel)continue;
                    const QPointF point(pixel->x,pixel->y);view.HoverAt(point);
                    for(std::size_t j=0,n=view.CandidateCount();j<n;++j){
                        const auto candidate=view.CurrentCandidate();
                        if(candidate&&candidate->entityId==inputs[i]&&candidate->kind==kind){
                            MouseClick(view,point,Qt::ControlModifier);picked=true;break;
                        }
                        view.CycleCandidate(false);
                    }
                    if(picked)break;
                }
                if(picked)break;
              }
              if(picked)break;
            }
            if(!picked){Note(("no visible curve candidate for "+inputs[i].ToString()).c_str());return false;}
        }else{
            auto* item=tree->FindKey("entity:"+QString::fromStdString(inputs[i].ToString()));if(!item)return false;
            for(auto* parent=item->parent();parent;parent=parent->parent())parent->setExpanded(true);
            tree->scrollToItem(item);tree->setFocus();QApplication::processEvents();
            const auto at=tree->visualItemRect(item).intersected(tree->viewport()->rect()).center();
            if(tree->itemAt(at)!=item)return false;
            MouseClick(*tree->viewport(),at,i?Qt::ControlModifier:Qt::NoModifier);
        }
        QApplication::processEvents();
        Note(("input "+inputs[i].ToString()+" selected="+std::to_string(view.Selection().entityIds.size())).c_str());
    }
    return view.Selection().entityIds==inputs;
}
bool OwnerOpeningRays(V2MainWindow& w,EntityId made,const std::vector<EntityId>& inputs,bool band)
{
    std::vector<modeling::ShapeMesh> meshes;
    for(const auto& shape:w.Viewport().ShapeViews())if(shape.entityId==made)meshes.push_back(shape.mesh);
    if(meshes.empty())return false;
    if(!band)return !modeling::PickMesh(meshes,{0,12.5,60},{0,0,-1})
        &&modeling::PickMesh(meshes,{6,12.5,60},{0,0,-1}).has_value();
    app::SelectionSet selected;selected.entityIds.assign(inputs.begin(),inputs.begin()+4);
    const auto outer=app::SelectedCurves(selected,w.Session().Scene());
    selected.entityIds.assign(inputs.begin()+4,inputs.end());
    const auto inner=app::SelectedCurves(selected,w.Session().Scene());
    std::vector<Vector3> points;Vector3 center{};std::size_t count=0;
    for(const auto& c:outer)for(int i=0;i<16;++i)points.push_back(c.Evaluate(i/16.));
    for(const auto& c:inner)for(int i=0;i<16;++i){center=center+c.Evaluate(i/16.);++count;}
    if(!count)return false;center=center*(1./count);
    const auto plane=geometry::FitPlane(points);if(!plane.valid)return false;
    if(modeling::PickMesh(meshes,center+plane.normal*100,-plane.normal))return false;
    // At least one point in the narrow band must contain material.
    for(const auto& c:outer){
        const auto p=c.Evaluate(.5),toward=geometry::Normalized(center-p);
        if(modeling::PickMesh(meshes,p+toward*.05+plane.normal*100,-plane.normal))return true;
    }
    return false;
}
bool CaseOwnerCurvedOpening(V2MainWindow& w)
{
    const auto path=qEnvironmentVariable("KACHACAD_OPENING_OWNER_FILE");
    if(path.isEmpty()||!w.OpenDocumentFile(path))return false;
    const auto original=w.Session().GetDocument().Snapshot();
    const auto kind=qEnvironmentVariable("KACHACAD_OPENING_OWNER_KIND");
    const bool band=kind.startsWith(QStringLiteral("band"));
    std::vector<EntityId> inputs;
    // The supplied cap's six perimeter wires and four opening wires, all in model coordinates.
    const std::vector<const char*> suffixes=kind==QStringLiteral("band-current")
        ?std::vector<const char*>{"07aa","1612","1615","1618","16a5"}
        :band?std::vector<const char*>{"07aa","1612","1615","1618","1658","1667","1691","1664","1661","166a","165b","165e"}
        :std::vector<const char*>{"041b","0481","0487","048a","041e","0484","15b3","15b6","15bf","15d0"};
    for(const char* suffix:suffixes){
        const auto found=std::find_if(original.entities.begin(),original.entities.end(),[&](const auto& e){return e.id.ToString().ends_with(suffix);});
        if(found==original.entities.end()){Note((std::string("fixture input no longer present: ")+suffix).c_str());return false;}
        inputs.push_back(found->id);
    }
    w.resize(1600,1000);w.Viewport().SetViewDirection(ViewDirection::Isometric);w.Viewport().FitToDocument();
    w.RunCommand("selection.activate");w.Viewport().SetSelection({});
    const bool viewportPick=qEnvironmentVariable("KACHACAD_OPENING_OWNER_PICK")==QStringLiteral("view");
    if(!Explain("perimeter and opening selected with actual Ctrl clicks",OwnerPickInputs(w,inputs,viewportPick)))return false;
    if(!w.Ribbon().ClickCategory(QStringLiteral("面作成"))||!w.Ribbon().ClickTool(QStringLiteral("面にする")))return false;
    QApplication::processEvents();
    if(viewportPick){
        auto* whole=w.findChild<QPushButton*>("loopFacesWholeWires");
        if(whole&&whole->isVisible()&&whole->isEnabled()){
            MouseClick(*whole,whole->rect().center(),Qt::NoModifier);QApplication::processEvents();
        }
    }
    const auto& plan=w.LoopFacesTool().Plan();if(plan)Note(plan->summaryJa.c_str());
    for(const auto* label:w.findChildren<QLabel*>())if(label->text().contains(QStringLiteral("生成不可")))Note(label->text().toStdString().c_str());
    const auto output=qEnvironmentVariable("KACHACAD_OPENING_OWNER_OUTPUT");
    if(!output.isEmpty())w.grab().save(output+"-preview.png");
    if(!Explain("actual selected curved opening has a surface preview",plan&&plan->faces.size()==1&&w.Viewport().ToolPreviewFaceCount()>0))return false;
    const int before=CountOfKind(w,EntityKind::GuideSurface);
    if(!w.HandleToolKey(Qt::Key_Return,nullptr)||CountOfKind(w,EntityKind::GuideSurface)!=before+1)return false;
    const auto snapshot=w.Session().GetDocument().Snapshot();EntityId made;
    for(const auto& e:snapshot.entities)if(e.kind==EntityKind::GuideSurface
        &&std::none_of(original.entities.begin(),original.entities.end(),[&](const auto& old){return old.id==e.id;}))made=e.id;
    if(!Explain("opening empty, surrounding material and original definitions retained",OwnerOpeningRays(w,made,inputs,band)
        &&OwnerInputsPreserved(w,original)))return false;
    if(!output.isEmpty()){
        app::SelectionSet result;result.entityIds={made};w.Viewport().SetSelection(result);
        w.Viewport().IsolateSelection();w.RunCommand("view.fit_selection");QApplication::processEvents();
        w.grab().save(output+"-result.png");w.Viewport().ClearIsolation();
    }
    w.RunCommand("selection.activate");w.RunCommand("edit.undo");
    if(CountOfKind(w,EntityKind::GuideSurface)!=before)return false;
    w.RunCommand("edit.redo");
    return w.SaveAndReopen("owner-curved-opening.kcd2")&&w.RebuildProblems().isEmpty()
        &&OwnerInputsPreserved(w,original)&&OwnerOpeningRays(w,made,inputs,band);
}
}
std::vector<SelfTestCase> LoopFacesHrubberCases()
{
    std::vector<SelfTestCase> cases{{"HP-LF-OPEN-INNER 閉じていない窓を別の閉輪で埋めない",CaseLoopFacesOpenInner}};
    cases.push_back({"HP-LF-OPEN-INNER-SEPARATE 1枚の外周と閉じていない曲線",CaseLoopFacesSeparateOpenInner});
    cases.push_back({"HP-LF-NEAR-PLANAR-HOLE aligns closed projected ends and preserves true gaps",CaseLoopFacesAlignsNearPlanarEnds});
    cases.push_back({"HP-LF-CLOSED-TILTED-HOLE aligns a closed tilted opening", CaseLoopFacesAlignsClosedTiltedHole});
    cases.push_back({"HP-LF-WHOLE-WIRES 部分区間から明示的に選択ワイヤー全体へ切り替える",CaseLoopFacesWholeWires});
    cases.push_back({"HP-LF-SPLINE-DIVIDER explorer preview confirm undo reopen",
        [](V2MainWindow& w){return CaseLoopFacesSplineDivider(w,false);}});
    cases.push_back({"HP-LF-SPLINE-DIVIDER viewport preview confirm undo reopen",
        [](V2MainWindow& w){return CaseLoopFacesSplineDivider(w,true);}});
    cases.push_back({"HP-LF-SPLINE-OPENING both halves with one divider",
        [](V2MainWindow& w){return CaseLoopFacesSplineOpeningAcrossDivider(w,false,false,false);}});
    cases.push_back({"HP-LF-SPLINE-OPENING both halves with a segmented divider",
        [](V2MainWindow& w){return CaseLoopFacesSplineOpeningAcrossDivider(w,true,true,false);}});
    cases.push_back({"HP-LF-SPLINE-OPENING both halves with an independent opening",
        [](V2MainWindow& w){return CaseLoopFacesSplineOpeningAcrossDivider(w,true,false,true);}});
    cases.push_back({"HP-LF-SPLINE-OPENING both halves of a curved roof",
        [](V2MainWindow& w){return CaseLoopFacesSplineOpeningAcrossDivider(w,true,false,false,true);}});
    if(qEnvironmentVariableIsSet("KACHACAD_OPENING_OWNER_FILE"))
        cases.push_back({"HP-LF-OWNER-OPENING actual curved cap and projected opening",CaseOwnerCurvedOpening});
    if(qEnvironmentVariableIsSet("KACHACAD_SURFACE_TEST_FILE")){
        cases.push_back({"HP-LF-115-HRUBBER パノラマ窓の投影継ぎ目を補正して面にする",[](V2MainWindow& w){return CaseLoopFacesPanoramaHrubber(w);}});
        cases.push_back({"HP-LF-115-HRUBBER-COMPOUND 同じ内外周を1ワイヤで選び穴付きの帯と立体にする",[](V2MainWindow& w){return CaseLoopFacesPanoramaHrubber(w,true);}});
        cases.push_back({"HP-LF-115-HRUBBER-VIEW 3DのCtrlクリックから穴付きの帯と立体にする",[](V2MainWindow& w){return CaseLoopFacesPanoramaHrubber(w,false,true);}});
    }
    return cases;
}
} // namespace kachakacha::v2::selftest
