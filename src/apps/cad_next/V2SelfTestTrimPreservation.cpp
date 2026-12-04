#include "V2SelfTest.h"
#include "V2MainWindow.h"
#include "V2Viewport.h"
#include "V2HoverEditTool.h"
#include "kachakacha/document/Commands.h"
#include "kachakacha/app/SceneBuilder.h"
#include "kachakacha/geometry/CurveTrim.h"
#include "kachakacha/io/DocumentFile.h"
#include "kachakacha/document/Dimension.h"
#include <QApplication>
#include <QCheckBox>
#include <QDir>
#include <QFile>
#include <QPointF>
#include <QPixmap>
#include <QString>
#include <algorithm>
#include <cmath>

namespace kachakacha::v2::selftest {
namespace {
using namespace kachakacha::v2;
bool Same(const geometry::CurveSegment& a, const geometry::CurveSegment& b) {
    return a.Kind()==b.Kind() && a.ControlPoints()==b.ControlPoints() && a.Center()==b.Center()
        && a.Normal()==b.Normal() && a.ReferenceDirection()==b.ReferenceDirection() && a.Radius()==b.Radius()
        && a.StartAngleRad()==b.StartAngleRad() && a.SweepAngleRad()==b.SweepAngleRad();
}
double Deviation(const geometry::CurveSegment& a,const geometry::CurveSegment& b) {
    if(a.Kind()!=b.Kind()||a.ControlPoints().size()!=b.ControlPoints().size())return 1e100;
    double error=0;for(std::size_t i=0;i<a.ControlPoints().size();++i)error=std::max(error,geometry::Distance(a.ControlPoints()[i],b.ControlPoints()[i]));
    for(int i=0;i<=32;++i)error=std::max(error,geometry::Distance(a.Evaluate(i/32.),b.Evaluate(i/32.)));return error;
}
bool OthersIntact(const modeling::SnapScene& before, const modeling::SnapScene& after, base::EntityId edited, double savedTolerance=0) {
    for(const auto& curve:before.curves) if(curve.entityId!=edited) {
        const auto match=std::find_if(after.curves.begin(),after.curves.end(),[&](const auto& c){
            return c.entityId==curve.entityId && c.segmentId==curve.segmentId && (savedTolerance>0 ? Deviation(c.segment,curve.segment)<=savedTolerance : Same(c.segment,curve.segment));
        });
        if(match==after.curves.end()) {
            const auto sameId=std::find_if(after.curves.begin(),after.curves.end(),[&](const auto& c){return c.entityId==curve.entityId&&c.segmentId==curve.segmentId;});
            Note((std::string("curve mismatch entity=")+curve.entityId.ShortSuffix()+" segment="+curve.segmentId.ShortSuffix()
                +" savedTolerance="+std::to_string(savedTolerance)+" deviation="+(sameId==after.curves.end()?"missing ID":std::to_string(Deviation(curve.segment,sameId->segment)))).c_str());
            return false;
        }
    }
    return true;
}
bool ReloadedOthersIntact(const modeling::SnapScene& before, const modeling::SnapScene& after,
    const document::DocumentSnapshot& snapshot, base::EntityId edited) {
    // Saved wire segment UUIDs are editing identities. Native part/surface edges are
    // rebuilt display geometry and receive temporary IDs, so compare their shapes instead.
    const double tolerance=snapshot.settings.tolerance.modelLinearMm;
    std::vector<bool> used(after.curves.size(),false);double maximum=0;
    for(const auto& old:before.curves)if(old.entityId!=edited) {
        const auto entity=std::find_if(snapshot.entities.begin(),snapshot.entities.end(),[&](const auto& e){return e.id==old.entityId;});
        if(entity==snapshot.entities.end())return false;
        const bool native=entity->kind==domain::EntityKind::Part||entity->kind==domain::EntityKind::GuideSurface;
        bool found=false;
        for(std::size_t i=0;i<after.curves.size();++i) {
            const auto& now=after.curves[i];if(used[i]||now.entityId!=old.entityId||(!native&&now.segmentId!=old.segmentId))continue;
            const double error=Deviation(old.segment,now.segment);
            if(error>tolerance)continue;
            used[i]=true;maximum=std::max(maximum,error);found=true;break;
        }
        if(!found){Note((std::string("reloaded geometry mismatch ")+old.entityId.ShortSuffix()+" / "+old.segmentId.ShortSuffix()).c_str());return false;}
    }
    for(std::size_t i=0;i<after.curves.size();++i)if(after.curves[i].entityId!=edited&&!used[i])return false;
    Note((std::string("maximum saved geometry deviation (nm)=")+std::to_string(maximum*1e6)).c_str());return true;
}

double Length(const modeling::SnapScene& scene, base::EntityId id) {
    double length=0;for(const auto& c:scene.curves)if(c.entityId==id)length+=c.segment.TotalLength(1e-8);return length;
}
void Capture(V2MainWindow& w,const char* name) {
    const auto path=qEnvironmentVariable("KACHACAD_TRIM_CAPTURE_DIR");if(path.isEmpty())return;
    QDir().mkpath(path);QApplication::processEvents();w.grab().save(path+"/"+name);
}
bool PointAt(V2MainWindow& w, geometry::Vector3 point, base::EntityId wanted, bool click) {
    const auto p=w.Viewport().Mapping().Project(point);if(!p)return false;
    w.Viewport().HoverAt({p->x,p->y});
    for(int i=0;i<100;++i) {
        const auto candidate=w.Viewport().CurrentCandidate();
        if(candidate&&candidate->entityId==wanted) {
            if(click)w.Viewport().ClickAt({p->x,p->y});
            return true;
        }
        if(!w.Viewport().CycleCandidate(false))break;
    }
    return Explain("カーソル位置で目的の元線を選べる",false);
}
base::EntityId Baked(V2MainWindow& w,const std::vector<geometry::CurveSegment>& curves,
    const std::vector<base::EntityId>& inputs,const char* name,base::IdGenerator& ids) {
    domain::Feature f;f.id=ids.NextTyped<base::IdKind::Feature>();f.type=domain::FeatureType::TransformWire;
    f.displayName=name;f.inputEntityIds=inputs;domain::CreateWireDefinition wire;wire.segments=curves;
    for(const auto& c:curves){(void)c;wire.segmentIds.push_back(ids.NextTyped<base::IdKind::Segment>());}
    f.definition=wire;domain::Entity e;e.id=ids.NextTyped<base::IdKind::Entity>();e.kind=domain::EntityKind::Wire;e.displayName=name;
    f.outputs={{"wire",e.id,e.kind}};
    return w.Session().GetDocument().Run(document::AddFeatureCommand(f,{e},name)).committed?e.id:base::EntityId{};
}
bool CaseLegacyR(V2MainWindow& w) {
    w.RunCommand("file.new");base::DeterministicIdGenerator ids(870000);
    const auto source=w.Session().AddWire({geometry::CurveSegment::MakeLine({0,0,0},{10,0,0}).Value()},false,"元直線");
    const auto cut=w.Session().AddWire({geometry::CurveSegment::MakeLine({9,-2,0},{9,2,0}).Value()},false,"境界");
    if(!source.committed||!cut.committed)return false;const auto id=source.createdEntityIds.front();
    const auto arc=geometry::CurveSegment::MakeCircularArc({9,1,0},{0,0,1},{0,-1,0},1,0,1.5707963267948966).Value();
    const auto r=Baked(w,{arc},{id,cut.createdEntityIds.front()},"過去版のR丸め",ids);
    const auto r2=Baked(w,{geometry::CurveSegment::MakeCubicBezier({{0,3,0},{2,5,0},{6,5,0},{8,3,0}}).Value()},{r},"後続曲線",ids);
    if(r.IsNil()||r2.IsNil())return false;
    w.Session().SetScene(app::RebuildSceneKeepingView(w.Session().Scene(),w.Session().GetDocument().Snapshot(),ids));
    w.RunCommand("wire.trim");w.resize(1440,900);QApplication::processEvents();
    w.Viewport().SetViewDirection(ViewDirection::Top);w.Viewport().SetViewCenter({5,1,0});w.Viewport().SetVisibleWidthMm(24);
    const auto before=w.Session().Scene();
    if(!PointAt(w,{9.5,0,0},id,false))return false;
    Capture(w,"legacy-r-before.png");const auto planned=w.HoverEditTool().Outcome();
    if(!Explain("赤い下見は直線の1 mmだけ",planned&&planned->previewLine.size()>1
        &&std::abs(geometry::Distance(planned->previewLine.front(),planned->previewLine.back())-1)<1e-6))return false;
    if(!PointAt(w,{9.5,0,0},id,true))return false;Capture(w,"legacy-r-after.png");
    const auto after=w.Session().Scene();
    if(!Explain("赤い区間だけ消え、元線UUID・全てのRと後続曲線を維持",w.Session().GetDocument().FindEntity(id)
        &&OthersIntact(before,after,id)&&std::abs(Length(before,id)-Length(after,id)-1)<1e-6))return false;
    w.RunCommand("edit.undo");if(std::abs(Length(w.Session().Scene(),id)-10)>1e-6||!OthersIntact(before,w.Session().Scene(),id))return false;
    w.RunCommand("edit.redo");return w.SaveAndReopen("trim-legacy-r-preserved.kcd2")
        &&OthersIntact(before,w.Session().Scene(),id)&&std::abs(Length(w.Session().Scene(),id)-9)<1e-6&&w.RebuildProblems().isEmpty();
}
bool CaseWholeWithBakedR(V2MainWindow& w) {
    w.RunCommand("file.new");base::DeterministicIdGenerator ids(880000);
    const auto source=w.Session().AddWire({geometry::CurveSegment::MakeLine({0,0,0},{1,0,0}).Value()},false,"不要な短線");
    if(!source.committed)return false;const auto id=source.createdEntityIds.front();
    const auto r=Baked(w,{geometry::CurveSegment::MakeCircularArc({0,3,0},{0,0,1},{1,0,0},1,0,1.57).Value()},{id},"残すR",ids);
    if(r.IsNil())return false;
    w.Session().SetScene(app::RebuildSceneKeepingView(w.Session().Scene(),w.Session().GetDocument().Snapshot(),ids));
    w.RunCommand("wire.trim");w.Viewport().SetViewDirection(ViewDirection::Top);
    w.Viewport().SetViewCenter({0,0,0});w.Viewport().SetVisibleWidthMm(20);const auto before=w.Session().Scene();
    if(!PointAt(w,{.5,0,0},id,true))return false;
    return Explain("短い元線全体を削除しても完成済みのRを巻き込まない",!w.Session().GetDocument().FindEntity(id)
        &&w.Session().GetDocument().FindEntity(r)&&OthersIntact(before,w.Session().Scene(),id)
        &&w.SaveAndReopen("trim-whole-preserves-r.kcd2")&&OthersIntact(before,w.Session().Scene(),id)&&w.RebuildProblems().isEmpty());
}
bool CaseUntouchedSegments(V2MainWindow& w) {
    w.RunCommand("file.new");std::vector<geometry::CurveSegment> chain{
        geometry::CurveSegment::MakeLine({0,0,0},{10,0,0}).Value(),
        geometry::CurveSegment::MakeCircularArc({10,2,0},{0,0,1},{0,-1,0},2,0,1.5707963267948966).Value(),
        geometry::CurveSegment::MakeLine({12,2,0},{12,8,0}).Value()};
    const auto source=w.Session().AddWire(chain,false,"直線とRの連続ワイヤー");
    if(!source.committed||!w.Session().AddWire({geometry::CurveSegment::MakeLine({1,-2,0},{1,2,0}).Value()},false,"境界").committed)return false;
    const auto id=source.createdEntityIds.front();w.RunCommand("wire.trim");
    w.Viewport().SetViewDirection(ViewDirection::Top);w.Viewport().SetViewCenter({6,3,0});w.Viewport().SetVisibleWidthMm(24);
    const auto before=w.Session().Scene();
    if(!PointAt(w,{.5,0,0},id,true))return false;
    int unchanged=0;for(const auto& old:before.curves)if(old.entityId==id&&old.segment.Kind()!=geometry::CurveKind::Line)
        for(const auto& now:w.Session().Scene().curves)if(now.entityId==id&&now.segmentId==old.segmentId&&Same(now.segment,old.segment))++unchanged;
    return Explain("同じワイヤー内の未編集Rは種類・形・線分UUIDを維持",unchanged==1&&OthersIntact(before,w.Session().Scene(),id)
        &&std::abs(Length(before,id)-Length(w.Session().Scene(),id)-1)<1e-6);
}
bool CaseTrimDerivedWireSurvivesSourceDeletion(V2MainWindow& w)
{
    w.RunCommand("file.new");
    base::DeterministicIdGenerator ids(891000);
    const auto original = w.Session().AddWire({geometry::CurveSegment::MakeLine({0,-5,0},{10,-5,0}).Value()},
        false, "オフセット前");
    const auto cutter = w.Session().AddWire({geometry::CurveSegment::MakeLine({9,-2,0},{9,2,0}).Value()},
        false, "境界");
    if (!original.committed || !cutter.committed) return false;
    const auto source = original.createdEntityIds.front();
    const auto offset = Baked(w, {geometry::CurveSegment::MakeLine({0,0,0},{10,0,0}).Value()}, {source}, "旧オフセット", ids);
    if (offset.IsNil() || !w.SaveAndReopen("trim-derived-source.kcd2")) return false;
    w.RunCommand("wire.trim");
    w.Viewport().SetViewDirection(ViewDirection::Top);
    w.Viewport().SetViewCenter({5,0,0});
    w.Viewport().SetVisibleWidthMm(24);
    if (!PointAt(w, {9.5,0,0}, offset, true)) return false;
    const auto& document = w.Session().GetDocument();
    const auto* entity = document.FindEntity(offset);
    const auto* owner = entity ? document.FindFeature(entity->createdBy) : nullptr;
    if (!Explain("トリムした派生ワイヤーを同じIDで保持し、古い参照を外す",
            owner && owner->inputEntityIds.empty() && std::abs(Length(w.Session().Scene(), offset) - 9.) < 1.e-8)) return false;
    w.RunCommand("selection.activate");
    app::SelectionSet selection;
    selection.entityIds = {source};
    w.Viewport().SetSelection(selection);
    w.RunCommand("edit.delete");
    if (!Explain("古い元線だけが消える", !document.FindEntity(source) && document.FindEntity(offset))) return false;
    return w.SaveAndReopen("trim-derived-independent.kcd2")
        && Explain("読み直しても9 mmの独立した線が残る", w.Session().GetDocument().FindEntity(offset)
            && std::abs(Length(w.Session().Scene(), offset) - 9.) < 1.e-8);
}

bool CaseExtendKeepsWireAndSegments(V2MainWindow& w, bool preselected)
{
    w.RunCommand("file.new");
    const auto line = [](geometry::Vector3 a, geometry::Vector3 b) { return geometry::CurveSegment::MakeLine(a,b).Value(); };
    const auto upstream = w.Session().AddWire({line({0,-5,0},{10,-5,0})}, false, "元線");
    const auto boundary = w.Session().AddWire({line({11,-2,0},{11,2,0})}, false, "延長先");
    if (!upstream.committed || !boundary.committed) return false;
    base::DeterministicIdGenerator ids(891100);
    const auto elbow = line({-5,3,0},{0,0,0});
    const auto target = Baked(w, {elbow, line({0,0,0},{10,0,0})}, {upstream.createdEntityIds.front()}, "オフセット済みの折れ線", ids);
    if (target.IsNil() || !w.SaveAndReopen("extension-in-place-source.kcd2")) return false;
    const auto& document = w.Session().GetDocument();
    const auto before = w.Session().Scene();
    const auto owner = document.FindEntity(target)->createdBy;
    const auto& sourceFeature = *document.FindFeature(owner);
    const auto oldSegments = std::get<domain::CreateWireDefinition>(sourceFeature.definition).segmentIds;
    const auto oldInputs = sourceFeature.inputEntityIds;

    if (preselected) {
        app::SelectionSet selection;
        selection.entityIds = {target, boundary.createdEntityIds.front()};
        w.Viewport().SetSelection(selection);
    }
    w.RunCommand("wire.extend");
    w.Viewport().SetViewDirection(ViewDirection::Top);
    w.Viewport().SetViewCenter({4,0,0});
    w.Viewport().SetVisibleWidthMm(25);
    if (!PointAt(w, {9.4,0,0}, target, true)) return false;

    const auto matches = [&](double endpoint, bool derived) {
        const auto* entity = document.FindEntity(target);
        const auto* feature = entity ? document.FindFeature(entity->createdBy) : nullptr;
        const auto* wire = feature ? std::get_if<domain::CreateWireDefinition>(&feature->definition) : nullptr;
        return wire && feature->id == owner && feature->inputEntityIds == (derived ? oldInputs : std::vector<base::EntityId>{})
            && wire->segmentIds == oldSegments && wire->segments.size() == 2
            && Same(wire->segments[0], elbow) && geometry::Distance(wire->segments[1].EndPoint(), {endpoint,0,0}) < 1e-8;
    };
    if (!Explain("延長した線と隣の区間を同じ識別子で保持し、相手の線を編集しない",
            matches(11., false) && OthersIntact(before,w.Session().Scene(),target))) return false;
    w.RunCommand("edit.undo");
    if (!Explain("一度の取り消しで元の長さと参照へ戻る", matches(10., true))) return false;
    w.RunCommand("edit.redo");
    return matches(11., false) && w.SaveAndReopen("extension-in-place-result.kcd2")
        && Explain("保存再読込で11 mmと両区間の識別子を維持", matches(11., false));
}

bool CaseSplitKeepsUneditedSegments(V2MainWindow& w, bool preselected)
{
    w.RunCommand("file.new");
    const auto line = [](geometry::Vector3 a, geometry::Vector3 b) { return geometry::CurveSegment::MakeLine(a,b).Value(); };
    const auto upstream = w.Session().AddWire({line({0,-5,0},{10,-5,0})}, false, "元線");
    const auto boundary = w.Session().AddWire({line({5,-2,0},{5,2,0})}, false, "分割の境界");
    if (!upstream.committed || !boundary.committed) return false;
    base::DeterministicIdGenerator ids(891200);
    const auto elbow = line({10,0,0},{15,3,0});
    const auto target = Baked(w, {line({0,0,0},{10,0,0}), elbow}, {upstream.createdEntityIds.front()}, "分割する折れ線", ids);
    if (target.IsNil() || !w.SaveAndReopen("split-in-place-source.kcd2")) return false;
    const auto& document = w.Session().GetDocument();
    const auto before = w.Session().Scene();
    const auto owner = document.FindEntity(target)->createdBy;
    const auto& feature = *document.FindFeature(owner);
    const auto oldSegments = std::get<domain::CreateWireDefinition>(feature.definition).segmentIds;
    const auto oldInputs = feature.inputEntityIds;
    const std::vector<base::EntityId> originalEntities{upstream.createdEntityIds.front(), boundary.createdEntityIds.front(), target};

    if (preselected) {
        app::SelectionSet selection;
        selection.entityIds = {target, boundary.createdEntityIds.front()};
        w.Viewport().SetSelection(selection);
    }
    w.RunCommand("wire.split");
    if (!preselected) {
        w.Viewport().SetViewDirection(ViewDirection::Top);
        w.Viewport().SetViewCenter({7,0,0});
        w.Viewport().SetVisibleWidthMm(25);
        if (!PointAt(w, {4.,0,0}, target, true)) return false;
    }

    const auto matches = [&] {
        const auto* entity = document.FindEntity(target);
        const auto* edited = entity ? document.FindFeature(entity->createdBy) : nullptr;
        if (!edited || edited->id != owner || !edited->inputEntityIds.empty()) return false;
        std::vector<geometry::CurveSegment> pieces;
        bool keepsElbow = false;
        for (const auto& curve : w.Session().Scene().curves) {
            if (curve.entityId != target && std::find(originalEntities.begin(), originalEntities.end(), curve.entityId) != originalEntities.end()) continue;
            if (curve.segmentId == oldSegments[1]) keepsElbow = Same(curve.segment, elbow);
            else pieces.push_back(curve.segment);
        }
        return keepsElbow && pieces.size() == 2
            && std::all_of(pieces.begin(), pieces.end(), [](const auto& piece) {
                const geometry::Vector3 crossing{5,0,0};
                return (geometry::Distance(piece.StartPoint(), crossing) < 1e-8 || geometry::Distance(piece.EndPoint(), crossing) < 1e-8)
                    && std::abs(piece.TotalLength(1e-8) - 5.) < 1e-8;
            });
    };
    if (!Explain("分割位置と隣の区間を保持し、境界はそのまま", matches()
            && document.FindEntity(boundary.createdEntityIds.front()))) return false;
    w.RunCommand("edit.undo");
    if (!Explain("一度の取り消しで折れ線と旧参照に戻る", document.FindFeature(owner)->inputEntityIds == oldInputs
            && OthersIntact(before, w.Session().Scene(), {}))) return false;
    w.RunCommand("edit.redo");
    return matches() && w.SaveAndReopen("split-in-place-result.kcd2")
        && Explain("再読込しても分割位置と隣の区間の識別子を維持", matches());
}

bool CaseSplitDimension(V2MainWindow& w) {
    w.RunCommand("file.new");base::DeterministicIdGenerator ids(890000);
    const auto a=w.Session().AddWire({geometry::CurveSegment::MakeLine({0,0,0},{10,0,0}).Value(),
        geometry::CurveSegment::MakeLine({10,0,0},{10,5,0}).Value()},false,"折れ線");
    if(!a.committed)return false;const auto id=a.createdEntityIds.front();
    for(double x:{4.,6.})if(!w.Session().AddWire({geometry::CurveSegment::MakeLine({x,-1,0},{x,1,0}).Value()},false,"境界").committed)return false;
    const auto before=w.Session().Scene();base::SegmentId vertical;
    for(const auto& c:before.curves)if(c.entityId==id&&c.segment.EndPoint().y==5)vertical=c.segmentId;
    document::ReferenceDimension d;d.id=ids.NextTyped<base::IdKind::Dimension>();d.kind="dim_length";d.label="残す側の寸法";
    d.unit="mm";d.targets={id};d.segments={{id,vertical}};d.recordedValue=5;
    if(!w.Session().GetDocument().Run(document::SetDimensionCommand(d)).committed)return false;
    w.RunCommand("wire.trim");w.Viewport().SetViewDirection(ViewDirection::Top);w.Viewport().SetViewCenter({5,2,0});w.Viewport().SetVisibleWidthMm(20);
    if(!PointAt(w,{5,0,0},id,true))return false;
    const auto& dims=w.Session().GetDocument().Snapshot().referenceDimensions;
    if(!Explain("2本に分かれた先の未編集線分IDと寸法を正しい線へ引継ぐ",dims.size()==1&&dims[0].segments.front().segmentId==vertical
        &&dims[0].segments.front().entityId!=id&&document::EvaluateDimension(w.Session().GetDocument().Snapshot(),dims[0]).HasValue()))return false;
    w.RunCommand("edit.undo");if(w.Session().GetDocument().Snapshot().referenceDimensions.front().segments.front().entityId!=id)return false;
    w.RunCommand("edit.redo");return w.SaveAndReopen("trim-split-dimension.kcd2")
        &&std::abs(document::EvaluateDimension(w.Session().GetDocument().Snapshot(),w.Session().GetDocument().Snapshot().referenceDimensions.front()).Value().value-5)<1e-8;
}
bool CaseNativeRollback(V2MainWindow& w) {
    w.RunCommand("file.new");const auto source=w.Session().AddWire({
        geometry::CurveSegment::MakeLine({0,0,0},{10,0,0}).Value(),geometry::CurveSegment::MakeLine({10,0,0},{10,10,0}).Value(),
        geometry::CurveSegment::MakeLine({10,10,0},{0,10,0}).Value(),geometry::CurveSegment::MakeLine({0,10,0},{0,0,0}).Value()},false,"面の境界");
    if(!source.committed)return false;const auto id=source.createdEntityIds.front();
    app::SelectionSet picked;picked.entityIds={id};w.Viewport().SetSelection(picked);w.RunCommand("part.extrude");
    if(!w.HandleToolKey(Qt::Key_Return,nullptr)||CountOfKind(w,domain::EntityKind::Part)!=1)return false;
    if(!w.Session().AddWire({geometry::CurveSegment::MakeLine({1,-1,0},{1,1,0}).Value()},false,"境界").committed)return false;
    w.RunCommand("wire.trim");w.Viewport().SetViewDirection(ViewDirection::Top);w.Viewport().SetViewCenter({5,5,0});w.Viewport().SetVisibleWidthMm(20);
    const auto before=w.Session().Scene();const auto revision=w.Session().GetDocument().Revision();
    if(!PointAt(w,{.5,0,0},id,true))return false;
    Note((std::string("native rollback revision=")+std::to_string(revision)+" -> "+std::to_string(w.Session().GetDocument().Revision())
        +" length="+std::to_string(Length(before,id))+" -> "+std::to_string(Length(w.Session().Scene(),id))
        +" problems="+w.RebuildProblems().toStdString()+" status="+w.StatusText().toStdString()).c_str());
    return Explain("参照面を再計算できない編集は文書と表示を戻す",w.Session().GetDocument().Revision()==revision
        &&std::abs(Length(before,id)-Length(w.Session().Scene(),id))<1e-8&&w.RebuildProblems().isEmpty()
        &&CountOfKind(w,domain::EntityKind::Part)==1&&!w.Viewport().ShapeViews().empty());
}
bool CaseOwner(V2MainWindow& w) {
    const auto path=qEnvironmentVariable("KACHACAD_TRIM_OWNER_FILE");
    if(path.isEmpty()||!w.OpenDocumentFile(path)||!w.RebuildProblems().isEmpty())return false;
    base::EntityId id;for(const auto& e:w.Session().GetDocument().Snapshot().entities)if(e.id.ShortSuffix()=="0089")id=e.id;
    if(id.IsNil())return false;w.resize(1600,1000);QApplication::processEvents();
    w.RunCommand("wire.trim");w.Viewport().SetViewDirection(ViewDirection::Front);
    w.Viewport().SetViewCenter({0,0,14});w.Viewport().SetVisibleWidthMm(48);
    const auto before=w.Session().Scene();const auto count=w.Session().GetDocument().Snapshot().entities.size();
    if(!PointAt(w,{6,0,2},id,false))return false;Capture(w,"115-before.png");
    const auto plan=w.HoverEditTool().Outcome();
    if(plan) for(const auto& c:before.curves) if(c.entityId.ShortSuffix()=="00c0") {
        const auto& target=plan->source.segments.front();
        const auto cuts=geometry::CutPointsOn(target,{c.segment},w.Session().GetDocument().Snapshot().settings.tolerance);
        Note((std::string("owner R ")+c.segmentId.ShortSuffix()+" kind="+std::to_string(static_cast<int>(c.segment.Kind()))+" cuts="+std::to_string(cuts.size())).c_str());
    }
    Note(plan ? (std::string("owner preview source=")+plan->source.entityId.ShortSuffix()+" / "+plan->summaryJa+" chains="+std::to_string(plan->chains.size())).c_str() : "owner preview absent");
    if(!Explain("115投影の下見は1 mmのはみ出し区間",plan&&plan->chains.size()==1
        &&std::abs(geometry::Distance(plan->previewLine.front(),plan->previewLine.back())-1)<1e-5))return false;
    if(!PointAt(w,{6,0,2},id,true))return false;Capture(w,"115-after.png");
    if(!Explain("115投影で全ての他の線・R・窓・面を残し1 mmだけ削除",w.Session().GetDocument().Snapshot().entities.size()==count
        &&OthersIntact(before,w.Session().Scene(),id)&&std::abs(Length(before,id)-Length(w.Session().Scene(),id)-1)<1e-5))return false;
    w.RunCommand("edit.undo");if(std::abs(Length(before,id)-Length(w.Session().Scene(),id))>1e-5)return false;
    w.RunCommand("edit.redo");
    if(!Explain("115のトリム結果を保存して読み直せる",w.SaveAndReopen("115-trim-local-preserved.kcd2")))return false;
    Note((std::string("owner reopen problems=")+w.RebuildProblems().toStdString()).c_str());
    return Explain("保存再読込でも他の線のID・曲線種類・形状を文書の許容差内で維持",
        w.Session().GetDocument().Snapshot().entities.size()==count
        &&ReloadedOthersIntact(before,w.Session().Scene(),w.Session().GetDocument().Snapshot(),id)
        &&std::abs(Length(before,id)-Length(w.Session().Scene(),id)-1)<1e-5&&w.RebuildProblems().isEmpty());
}
}
std::vector<SelfTestCase> TrimPreservationCases() {
    std::vector<SelfTestCase> cases{
        {"HP-TR-07 one millimeter trim preserves legacy fillets and all other geometry",CaseLegacyR},
        {"HP-TR-08 whole wire removal preserves baked downstream curves",CaseWholeWithBakedR},
        {"HP-TR-09 untouched curve geometry and segment identities survive partial trim",CaseUntouchedSegments},
        {"HP-TR-10 split preserves unedited dimension references",CaseSplitDimension},
        {"HP-TR-11 native consumer failure rolls back geometry and history",CaseNativeRollback},
        {"HP-TR-12 derived trim remains after deleting the old source",CaseTrimDerivedWireSurvivesSourceDeletion},
        {"HP-EXT-WIRE-01 hover extension preserves the edited and adjacent segment IDs",[](auto& w) { return CaseExtendKeepsWireAndSegments(w,false); }},
        {"HP-EXT-WIRE-02 preselected wire and boundary extend the clicked segment",[](auto& w) { return CaseExtendKeepsWireAndSegments(w,true); }},
        {"HP-SPLIT-WIRE-01 hover split preserves the adjacent segment ID",[](auto& w) { return CaseSplitKeepsUneditedSegments(w,false); }},
        {"HP-SPLIT-WIRE-02 preselected split preserves the adjacent segment ID",[](auto& w) { return CaseSplitKeepsUneditedSegments(w,true); }}};
    if(qEnvironmentVariableIsSet("KACHACAD_TRIM_OWNER_FILE"))cases.push_back({"HP-TR-OWNER actual 115 one millimeter trim preserves all rounded geometry",CaseOwner});
    return cases;
}
}
