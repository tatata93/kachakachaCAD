#include "V2NumericSpinBox.h"
#include <QString>
#include <QWidget>
#include "V2OffsetTool.h"
#include "V2WireEditEvaluation.h"
#include "V2DrawingCommit.h"
#include "V2DrawingPlaneProjection.h"
#include "V2MainWindow.h"
#include "V2Viewport.h"
#include "V2OperationPanelHost.h"
#include "kachakacha/app/Selection.h"
#include "kachakacha/app/SurfacePreview.h"
#include "kachakacha/document/FeatureReevaluation.h"
#include "kachakacha/geometry/CurveProjection.h"
#include "kachakacha/geometry/CurveSampling.h"
#include <algorithm>
#include <cmath>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QVBoxLayout>
#include <QCloseEvent>
using namespace kachakacha::v2;
namespace {
using Curves = std::vector<geometry::CurveSegment>;
using CurveResult = base::Result<Curves>;
using Frame = modeling::WorkPlaneFrame;
using FrameResult = base::Result<Frame>;

V2OffsetTool* Active(V2MainWindow& w){return dynamic_cast<V2OffsetTool*>(w.OperationHost().TemporaryPage());}

bool SameCurve(const geometry::CurveSegment& first, const geometry::CurveSegment& second)
{
    return first.Kind() == second.Kind() && first.ControlPoints() == second.ControlPoints()
        && first.Center() == second.Center() && first.Normal() == second.Normal()
        && first.ReferenceDirection() == second.ReferenceDirection()
        && first.Radius() == second.Radius() && first.StartAngleRad() == second.StartAngleRad()
        && first.SweepAngleRad() == second.SweepAngleRad();
}

bool SameTarget(const std::optional<Frame>& first, const std::optional<Frame>& second)
{
    if (!first || !second) return first.has_value() == second.has_value();
    return first->origin == second->origin && first->normal == second->normal
        && first->uAxis == second->uAxis && first->vAxis == second->vAxis;
}

bool SameTolerance(const geometry::GeometryTolerance& first, const geometry::GeometryTolerance& second)
{
    return first.numericEpsilon == second.numericEpsilon && first.modelLinearMm == second.modelLinearMm
        && first.modelAngularRad == second.modelAngularRad && first.interactiveJoinMm == second.interactiveJoinMm;
}

base::Result<std::vector<geometry::CurveSegment>> PreviewOffsets(V2MainWindow& w,
    const domain::TransformWireDefinition& definition,V2DrawingProjectionStats* stats=nullptr) {
    using Out=base::Result<std::vector<geometry::CurveSegment>>;
    const auto& selection=w.Viewport().Selection();
    const auto tolerance=w.Session().GetDocument().Snapshot().settings.tolerance;
    const auto evaluate=[&](const auto& curves) {
        V2DrawingProjectionStats part;
        const auto made = V2OffsetTool::Evaluate(w, definition, curves, tolerance, stats ? &part : nullptr);
        if(stats){
            const double squares=stats->rmsErrorMm*stats->rmsErrorMm*stats->samples+part.rmsErrorMm*part.rmsErrorMm*part.samples;
            stats->samples += part.samples;
            stats->curveConversionBoundMm = std::max(stats->curveConversionBoundMm, part.curveConversionBoundMm);
            stats->maximumSampleErrorMm = std::max(stats->maximumSampleErrorMm, part.maximumSampleErrorMm);
            stats->rmsErrorMm=stats->samples?std::sqrt(squares/stats->samples):0;
        }
        return made;
    };
    if(selection.entityIds.size()<=1) return evaluate(app::SelectedCurves(selection,w.Session().Scene()));
    std::vector<geometry::CurveSegment> combined;
    std::vector<base::Diagnostic> diagnostics;
    // Confirmation offsets each selected wire separately. Preview the same groups,
    // rather than accidentally joining edges from different objects into a contour.
    for(const auto id:selection.entityIds){
        app::SelectionSet one;one.entityIds={id};
        for(const auto& ref:selection.ordered)if(ref.entityId==id)one.ordered.push_back(ref);
        const auto curves=app::SelectedCurves(one,w.Session().Scene());if(curves.empty())continue;
        const auto made=evaluate(curves);
        if(!made.HasValue())return Out::Failure(made.Diagnostics());
        combined.insert(combined.end(),made.Value().begin(),made.Value().end());
        diagnostics.insert(diagnostics.end(),made.Diagnostics().begin(),made.Diagnostics().end());
    }
    return Out::Success(std::move(combined),std::move(diagnostics));
}
}

// Only the most recent group is kept. Geometry, plane and tolerances must match
// before its projection can be reused, even if the document or selection changed.
struct V2OffsetTool::GeometryMemo {
    struct Offset {
        geometry::Vector3 normal;
        double distanceMm;
        CurveResult result;
    };

    GeometryMemo(const Curves& curves, const std::optional<Frame>& frame,
        const geometry::GeometryTolerance& tolerances)
        : input(curves), target(frame), tolerance(tolerances),
          projected(target ? V2ProjectDrawingCurves(input, *target, tolerance, &statistics)
                           : CurveResult::Success(input)) {}

    bool Matches(const Curves& curves, const std::optional<Frame>& frame,
        const geometry::GeometryTolerance& tolerances) const
    {
        return SameTarget(target, frame) && SameTolerance(tolerance, tolerances)
            && std::equal(input.begin(), input.end(), curves.begin(), curves.end(), SameCurve);
    }

    Curves input;
    std::optional<Frame> target;
    geometry::GeometryTolerance tolerance;
    V2DrawingProjectionStats statistics;
    CurveResult projected;
    std::optional<Offset> offset;
};

V2OffsetTool::~V2OffsetTool() = default;

void V2OffsetTool::Open(V2MainWindow& w) {
    if(Active(w))return;
    w.RunCommand("selection.activate");
    auto* tool=new V2OffsetTool(w);
    w.OperationHost().ShowTemporaryPage(tool,QStringLiteral("オフセット"));
    w.Viewport().SetToolPickActive(true);w.Viewport().SetToolPickToggle(true);tool->Preview();
}
V2OffsetTool::V2OffsetTool(V2MainWindow& w):QWidget(&w),window_(w) {
    setObjectName(QStringLiteral("offsetPlanePanel"));auto* layout=new QVBoxLayout(this);
    auto* hint=new QLabel(QStringLiteral("対象の線を続けて選択 → 距離と加工平面を確認 → Enter。作図面は変更しません。"),this);
    hint->setWordWrap(true);layout->addWidget(hint);
    layout->addWidget(new QLabel(QStringLiteral("加工平面"),this));
    plane_=new QComboBox(this);plane_->setObjectName(QStringLiteral("offsetPlaneChoice"));
    plane_->addItem(QStringLiteral("選んだ線の平面（元の位置）"));plane_->addItem(QStringLiteral("現在の作図面へ投影して加工"));
    for(const auto& entity:w.Session().GetDocument().Snapshot().entities)if(entity.kind==domain::EntityKind::WorkPlane)
        plane_->addItem(QString::fromStdString(entity.displayName),QString::fromStdString(entity.id.ToString()));
    if(const auto* scope=w.findChild<QComboBox*>("drawingScope");scope&&scope->currentIndex()==0)plane_->setCurrentIndex(1);
    layout->addWidget(plane_);layout->addWidget(new QLabel(QStringLiteral("距離（符号で反転）"),this));
    distance_=new V2NumericSpinBox(this);distance_->setObjectName(QStringLiteral("offsetDistance"));
    distance_->setRange(-1000,1000);distance_->setDecimals(3);distance_->setSuffix(QStringLiteral(" mm"));
    distance_->setKeyboardTracking(false);
    distance_->setValue(app::ParameterValueOf(w.ParameterDock().Values(),app::ParameterId::OffsetDistanceMm));layout->addWidget(distance_);
    status_=new QLabel(this);status_->setObjectName(QStringLiteral("offsetStatus"));status_->setWordWrap(true);layout->addWidget(status_);layout->addStretch();
    auto* confirm=new QPushButton(QStringLiteral("確定 Enter"),this);confirm->setObjectName(QStringLiteral("offsetConfirm"));layout->addWidget(confirm);
    auto* clear=new QPushButton(QStringLiteral("入力を取り消す Esc"),this);layout->addWidget(clear);
    auto* done=new QPushButton(QStringLiteral("ツール一覧に戻る"),this);layout->addWidget(done);
    connect(plane_,&QComboBox::currentIndexChanged,this,[this]{Preview();});
    connect(distance_,&QDoubleSpinBox::valueChanged,this,[this]{Preview();});
    connect(confirm,&QPushButton::clicked,this,[this]{Confirm();});
    connect(clear,&QPushButton::clicked,this,[this]{Key(window_,Qt::Key_Escape);});
    connect(done,&QPushButton::clicked,this,[this]{window_.RunCommand("selection.activate");});
}
FrameResult V2OffsetTool::TargetFrame() const
{
    if (plane_->currentIndex() < 2) return FrameResult::Success(window_.Viewport().WorkPlane());
    const auto parsed = base::Uuid::Parse(plane_->currentData().toString().toStdString());
    const auto chosen = parsed ? window_.WorkPlaneFrameOf(base::EntityId(*parsed)) : std::nullopt;
    if (chosen) return FrameResult::Success(*chosen);
    return FrameResult::Failure(base::MakeError("GEO-E005", "指定した加工平面がありません。", "別の候補を選んでください。"));
}

V2OffsetTool::GeometryMemo& V2OffsetTool::Prepare(const Curves& curves,
    const std::optional<Frame>& target, const geometry::GeometryTolerance& tolerance)
{
    if (!memo_ || !memo_->Matches(curves, target, tolerance))
        memo_ = std::make_unique<GeometryMemo>(curves, target, tolerance);
    return *memo_;
}

CurveResult V2OffsetTool::Evaluate(V2MainWindow& w, const domain::TransformWireDefinition& definition,
    const Curves& curves, const geometry::GeometryTolerance& tolerance, V2DrawingProjectionStats* stats)
{
    auto* tool = Active(w);
    if (!tool) return v2ui::EvaluateWireEdit(definition, curves, tolerance);

    std::optional<Frame> target;
    if (tool->plane_->currentIndex() != 0) {
        const auto plane = tool->TargetFrame();
        if (!plane.HasValue()) return CurveResult::Failure(plane.Diagnostics());
        target = plane.Value();
    }
    auto& memo = tool->Prepare(curves, target, tolerance);
    if (stats) *stats = memo.statistics;
    if (!memo.projected.HasValue()) return CurveResult::Failure(memo.projected.Diagnostics());

    const double distance = definition.scalarArgument.value;
    if (!memo.offset || memo.offset->normal != definition.vectorArgument || memo.offset->distanceMm != distance) {
        memo.offset.emplace(GeometryMemo::Offset{definition.vectorArgument, distance,
            v2ui::EvaluateWireEdit(definition, memo.projected.Value(), tolerance)});
    }
    return memo.offset->result;
}
base::Result<modeling::WorkPlaneFrame> V2OffsetTool::PlaneFor(V2MainWindow& w,const std::vector<geometry::CurveSegment>& curves) {
    auto frame=w.Viewport().WorkPlane();auto* tool=Active(w);const int index=tool?tool->plane_->currentIndex():0;
    if(index==0&&curves.size()==1&&curves.front().Kind()==geometry::CurveKind::Line){
        const auto whole=app::SelectedWholeCurves(w.Viewport().Selection(),w.Session().Scene());
        if(whole.size()>1){const auto inferred=app::EditingPlane(whole,frame);if(inferred.HasValue())frame=inferred.Value();}
    }
    if (index == 0) return app::EditingPlane(curves, frame, true);
    const auto target = tool->TargetFrame();
    if (!target.HasValue()) return target;
    const auto& prepared = tool->Prepare(curves, target.Value(),
        w.Session().GetDocument().Snapshot().settings.tolerance).projected;
    if (!prepared.HasValue()) return FrameResult::Failure(prepared.Diagnostics());
    return app::EditingPlane(prepared.Value(), target.Value(), false);
}
void V2OffsetTool::Refresh(V2MainWindow& w){if(auto* tool=Active(w))tool->Preview();}
void V2OffsetTool::AdoptAddedWires(V2MainWindow& w, std::span<const base::EntityId> created,
    const std::function<void()>& adopt)
{
    // The shelf clears the selection after confirmation, so there is no need
    // to notify the unchanged input selection before publishing the new rows.
    if (auto* tool=Active(w); tool && tool->confirming_) {
        v2ui::NotifyDrawingAppend(w.Viewport(), w.Session(), created, adopt);
    } else {
        adopt();
    }
}

void V2OffsetTool::Preview() {
    auto& view=window_.Viewport();view.HideToolPreview();
    status_->setToolTip({});
    const auto inputs=app::SelectedCurves(view.Selection(),window_.Session().Scene());
    const auto tolerance=window_.Session().GetDocument().Snapshot().settings.tolerance;
    const auto plane=PlaneFor(window_,inputs);
    if(!plane.HasValue()){status_->setText(QString::fromStdString(plane.FirstSummaryJa())+QStringLiteral(" 平面候補を変更すると3Dで確認できます。"));return;}
    domain::TransformWireDefinition d;d.method=domain::WireTransformMethod::Offset;d.vectorArgument=plane.Value().normal;d.scalarArgument.value=distance_->value();
    V2DrawingProjectionStats projection;
    const auto made=PreviewOffsets(window_,d,&projection);
    if(!made.HasValue()){status_->setText(QString::fromStdString(made.FirstSummaryJa()));return;}
    view.ShowToolPreview(app::SurfaceBoundaryLines(made.Value(),24));
    auto text=QStringLiteral("加工平面：%1。%2辺の下見。Enterで確定、Escで入力だけ取り消します。")
        .arg(plane_->currentText()).arg(made.Value().size());
    if(plane_->currentIndex()==1)if(const auto* drawing=window_.findChild<QComboBox*>("drawingPlane"))
        text+=QStringLiteral("\n結果の作図面：%1。この平面上に線を作ります。曲面へ沿わせる仕上げは「面へ投影」で行います。")
            .arg(drawing->currentText());
    if(plane_->currentIndex()!=0){
        double maximum=0,squares=0;std::size_t count=0;
        for(const auto& curve:inputs)for(const auto& sample:geometry::SampleCurve(curve,tolerance.modelLinearMm,256)){
            const double move=std::abs(geometry::Dot(sample.position-plane.Value().origin,plane.Value().normal));
            maximum=std::max(maximum,move);squares+=move*move;++count;
        }
        text+=QStringLiteral("\n元の線は保持。平面への移動（標本）：最大 %1 mm / RMS %2 mm").arg(maximum,0,'g',8).arg(count?std::sqrt(squares/count):0,0,'g',8);
    }
    QString details;
    if (projection.samples) {
        text += QStringLiteral("\n正射影との差（標本） 最大 %1 mm / RMS %2 mm\n投影曲線を編集用曲線へ変換した偏差上界 %3 mm")
            .arg(projection.maximumSampleErrorMm, 0, 'g', 8)
            .arg(projection.rmsErrorMm, 0, 'g', 8)
            .arg(projection.curveConversionBoundMm, 0, 'g', 8);
    }
    for(const auto& diagnostic:made.Diagnostics()) {
        const auto line=QString::fromStdString(diagnostic.summaryJa);
        details+=line+QStringLiteral("\n");
        if(details.count('\n')<=4)text+=QStringLiteral("\n")+line;
    }
    if(made.Diagnostics().size()>4)text+=QStringLiteral("\n残り%1件の計測値はここにポインターを置いて確認できます。").arg(made.Diagnostics().size()-4);
    status_->setToolTip(details);status_->setText(text);
}
void V2OffsetTool::Confirm() {
    if(app::SelectedCurves(window_.Viewport().Selection(),window_.Session().Scene()).empty()){Preview();return;}
    distance_->interpretText();
    const auto inputs=app::SelectedCurves(window_.Viewport().Selection(),window_.Session().Scene());
    const auto plane=PlaneFor(window_,inputs);if(!plane.HasValue()){Preview();return;}
    domain::TransformWireDefinition d;d.method=domain::WireTransformMethod::Offset;d.vectorArgument=plane.Value().normal;d.scalarArgument.value=distance_->value();
    if(!PreviewOffsets(window_,d).HasValue()){Preview();return;}
    if(!window_.ParameterDock().Apply(app::ParameterId::OffsetDistanceMm,QString::number(distance_->value()))){status_->setText(QStringLiteral("距離を適用できません。値を見直してください。"));return;}
    const auto revision=window_.Session().GetDocument().Revision();
    {
        QScopedValueRollback confirming(confirming_, true);
        window_.RunCommand("wire.offset");
    }
    if(window_.Session().GetDocument().Revision()!=revision)window_.Viewport().SetSelection({});
    Preview();
}
bool V2OffsetTool::Key(V2MainWindow& w,int key) {
    auto* tool=Active(w);if(!tool)return false;
    if(key==Qt::Key_Return||key==Qt::Key_Enter){tool->Confirm();return true;}
    if(key==Qt::Key_Escape){w.Viewport().SetSelection({});w.Viewport().HideToolPreview();tool->Preview();return true;}
    return false;
}
void V2OffsetTool::closeEvent(QCloseEvent* e) {
    window_.Viewport().HideToolPreview();window_.Viewport().SetToolPickActive(false);window_.Viewport().SetToolPickToggle(false);QWidget::closeEvent(e);
}
