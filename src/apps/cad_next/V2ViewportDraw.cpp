//! 画面に描く側(V2Viewport の描画の半分)。
//! 入力と状態は V2Viewport.cpp / V2ViewportInput.cpp、操作板は V2ViewportPanel.cpp にある。
//! 分けたのは、ファイルの長さの門(1500行)を守るため。

#include "V2Viewport.h"
#include "V2WireOcclusion.h"
#include "V2WirePaintLayer.h"
#include "V2WorkPlaneCrossingCache.h"
#include "V2RenderSelection.h"
#include "V2TransformPreview.h"
#include "V2ToolSelection.h"

#include "kachakacha/modeling/GridModel.h"

#include "kachakacha/app/PlaneFocus.h"
#include "kachakacha/view/ShapeShading.h"

#include "kachakacha/app/ControlPointPick.h"
#include "kachakacha/app/Selection.h"
#include "kachakacha/geometry/CurveIntersection.h"
#include "kachakacha/geometry/WireEdit.h"

#include <QColor>
#include <QLineF>
#include <QObject>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPointF>
#include <QPolygonF>
#include <QRectF>
#include <QString>
#include <QVariant>


#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <unordered_set>

#include "kachakacha/geometry/CurveSampling.h"
#include "kachakacha/geometry/Units.h"

using kachakacha::v2::app::SemanticState;
using kachakacha::v2::geometry::CurveKind;
using kachakacha::v2::geometry::CurveSegment;
using kachakacha::v2::geometry::ScreenPoint;
using kachakacha::v2::geometry::Vector3;
using kachakacha::v2::geometry::kPi;
using kachakacha::v2::modeling::SnapKind;
using kachakacha::v2::modeling::SnapKindLabelJa;
using kachakacha::v2::modeling::WorkPlaneFrame;

namespace {
struct GridProjectionKey {
    std::array<double,16> matrix;
    double width=0,height=0,spacing=0;
    int subdivision=0;
    Vector3 origin,u,v,planeOrigin,planeNormal;
    bool operator==(const GridProjectionKey&) const = default;
};
class GridProjectionCache final : public QObject {
public:
    explicit GridProjectionCache(QObject* parent):QObject(parent) {setObjectName("gridProjectionCache");}
    GridProjectionKey key;
    bool valid=false;
    std::array<std::vector<QLineF>,2> lines;
};

void DrawProjectedGrid(QPainter& painter, const std::array<std::vector<QLineF>, 2>& linesByLevel,
    bool overlay, QColor major, QColor minor)
{
    painter.save();
    painter.setBrush(Qt::NoBrush);
    for (int i = 0; i < 2; ++i) {
        const auto& lines = linesByLevel[i];
        if (lines.empty()) continue;
        const auto draw = [&](QColor color, double width) {
            painter.setPen(QPen(color, width));
            painter.drawLines(lines.data(), int(lines.size()));
        };
        // The overlay crosses dark faces and the light background in the same stroke.
        // Give major lines a light edge and a dark core. Wires are drawn last.
        if (overlay && i == 1) draw(QColor(255, 255, 255, 155), 2.5);
        if (overlay) draw(i ? QColor(20, 73, 123, 190) : QColor(38, 99, 145, 112), 1.);
        else draw(i ? major : minor, 1.);
    }
    painter.restore();
}
}

void V2Viewport::DrawGrid(QPainter& painter) const
{
    const auto& grid = session_->Scene().grid;
    if (!grid.visible || !display_.gridVisible || gridSuppressedByMode_) {
        return;
    }
    auto* owner=const_cast<V2Viewport*>(this);
    auto* cache=static_cast<GridProjectionCache*>(findChild<QObject*>("gridProjectionCache",Qt::FindDirectChildrenOnly));
    if(!cache)cache=new GridProjectionCache(owner);
    const GridProjectionKey key{mapping_.matrix,mapping_.widthPx,mapping_.heightPx,grid.majorSpacingMm,
        grid.subdivision,grid.origin,grid.uDirection,grid.vDirection,workPlane_.origin,workPlane_.normal};
    const auto drawProjected = [&] {
        DrawProjectedGrid(painter, cache->lines, gridOnTop_, palette_.gridMajor, palette_.gridMinor);
    };
    if (cache->valid && cache->key == key) { drawProjected(); return; }
    cache->valid=false;for(auto& lines:cache->lines)lines.clear();
    const double pixelsPerMm = mapping_.PixelsPerMillimeterAt(workPlane_.origin);
    if (!(pixelsPerMm > 0.0)) {
        return;
    }
    // 間隔と副点は場面のグリッド(棚で決めたもの)。画面側で別の値を持たない。
    // 持っていたころ、「グリッド」で間隔を変えても画面が変わらなかった。
    const double majorMm = std::max(grid.majorSpacingMm, 0.001);
    // 画面で6px を下回る間隔は出さない(geometry-contract §6.3)。
    const double majorPx = majorMm * pixelsPerMm;
    // いま画面に見えている範囲を、作業平面の UV(グリッド原点から mm)で測る。
    // 原点を中心にした決まった大きさの塊を引いていたころは、原点から離れて拡大すると
    // 画面の端からグリッドが消えていた(オーナー報告 2026-09-21)。
    const auto visible = VisibleGridRangeUV();
    if (!visible.has_value()) {
        return;
    }

    const auto drawSet = [&](double spacingMm, int slot) {
        if (spacingMm * pixelsPerMm < 6.0) {
            return;
        }
        const auto range = kachakacha::v2::modeling::GridLineRangeFor(spacingMm,
            visible->minU, visible->maxU, visible->minV, visible->maxV);
        if (!range.any) {
            return;
        }
        auto& lines=cache->lines[slot];
        // Independent grid strokes do not need QPainterPath's path stroker/tessellator.
        // Clip before submitting: almost edge-on planes can project endpoints far outside the widget.
        const auto append=[&](QPointF a,QPointF b) {
            const double dx=b.x()-a.x(),dy=b.y()-a.y();double lo=0,hi=1;
            const auto clip=[&](double p,double q){if(std::abs(p)<1e-14)return q>=0;
                const double t=q/p;if(p<0)lo=std::max(lo,t);else hi=std::min(hi,t);return lo<=hi;};
            if(clip(-dx,a.x()+2)&&clip(dx,width()+2-a.x())&&clip(-dy,a.y()+2)&&clip(dy,height()+2-a.y()))
                lines.emplace_back(QPointF(a.x()+dx*lo,a.y()+dy*lo),QPointF(a.x()+dx*hi,a.y()+dy*hi));
        };
        const bool showU=kachakacha::v2::modeling::GridLineSpacingPx(mapping_,grid.origin,grid.vDirection,grid.uDirection*spacingMm)>=6;
        const bool showV=kachakacha::v2::modeling::GridLineSpacingPx(mapping_,grid.origin,grid.uDirection,grid.vDirection*spacingMm)>=6;
        // 線は見えている範囲の端から端まで。長さを決め打ちにしない。
        const double spanVMin = static_cast<double>(range.firstV) * spacingMm;
        const double spanVMax = static_cast<double>(range.lastV) * spacingMm;
        const double spanUMin = static_cast<double>(range.firstU) * spacingMm;
        const double spanUMax = static_cast<double>(range.lastU) * spacingMm;
        if (showU) for (long long index = range.firstU; index <= range.lastU; ++index) {
            const double offset = static_cast<double>(index) * spacingMm;
            const auto sa = ToScreen(grid.origin + grid.uDirection * offset
                + grid.vDirection * spanVMin);
            const auto sb = ToScreen(grid.origin + grid.uDirection * offset
                + grid.vDirection * spanVMax);
            if (sa && sb) {
                append(*sa,*sb);
            }
        }
        if (showV) for (long long index = range.firstV; index <= range.lastV; ++index) {
            const double offset = static_cast<double>(index) * spacingMm;
            const auto sc = ToScreen(grid.origin + grid.vDirection * offset
                + grid.uDirection * spanUMin);
            const auto sd = ToScreen(grid.origin + grid.vDirection * offset
                + grid.uDirection * spanUMax);
            if (sc && sd) {
                append(*sc,*sd);
            }
        }
    };
    if (majorPx >= 6.0) {
        // 副点: 0 = 主点のみ、2 = 1/2、3 = 1/3、4 = 1/4(V1 と同じ)。
        if (grid.subdivision >= 2) {
            drawSet(majorMm / grid.subdivision, 0);
        }
        drawSet(majorMm, 1);
    }
    drawProjected();
    cache->key=key;cache->valid=true;
    owner->setProperty("gridProjectionBuilds",owner->property("gridProjectionBuilds").toULongLong()+1);
}

//! 画面の四隅を作業平面へ戻して、見えている範囲を UV(グリッド原点から mm)で測る。
//! 平面を真横から見ているなど、戻せない隅があるときは値を返さない。
std::optional<V2Viewport::GridRangeUV> V2Viewport::VisibleGridRangeUV() const
{
    const auto& grid = session_->Scene().grid;
    const double w = static_cast<double>(std::max(1, width()));
    const double h = static_cast<double>(std::max(1, height()));
    const kachakacha::v2::geometry::ScreenPoint corners[4] = {
        {0.0, 0.0}, {w, 0.0}, {0.0, h}, {w, h}};
    GridRangeUV range;
    bool first = true;
    for (const auto& corner : corners) {
        const auto world = mapping_.UnprojectOntoPlane(corner, grid.origin, workPlane_.normal);
        if (!world.has_value()) {
            return std::nullopt;
        }
        const Vector3 relative = *world - grid.origin;
        const double u = Dot(relative, grid.uDirection);
        const double v = Dot(relative, grid.vDirection);
        if (first) {
            range.minU = range.maxU = u;
            range.minV = range.maxV = v;
            first = false;
            continue;
        }
        range.minU = std::min(range.minU, u);
        range.maxU = std::max(range.maxU, u);
        range.minV = std::min(range.minV, v);
        range.maxV = std::max(range.maxV, v);
    }
    return range;
}

void V2Viewport::DrawAxes(QPainter& painter) const
{
    const double length = visibleWidthMm_ * 0.5;
    const std::pair<Vector3, QColor> axes[3] = {
        {Vector3{length, 0.0, 0.0}, palette_.axisX},
        {Vector3{0.0, length, 0.0}, palette_.axisY},
        {Vector3{0.0, 0.0, length}, palette_.axisZ},
    };
    const auto origin = ToScreen(Vector3{});
    if (!origin.has_value()) {
        return;
    }
    for (int index = 0; index < 3; ++index) {
        if (!axisVisible_[index]) {
            continue;
        }
        const auto& axis = axes[index];
        const auto end = ToScreen(axis.first);
        if (!end.has_value()) {
            continue;
        }
        painter.setPen(QPen(axis.second, 1.0, Qt::DashLine));
        painter.drawLine(*origin, *end);
    }
}

//! 作業平面を描く(V1 の作図面と同じ出し方)。
//!
//! V1 は **すべての作図面** を、薄い塗りと破線の枠で出していた。
//! 作業中の1枚だけを、しかも塗らずに点線の枠で出していたので、
//! グリッドに紛れて「どこに描いているのか分からない」状態になっていた。
//!
//! 色は3通り。選んでいる面(橙)・作業中の面(青緑)・そのほか(灰)。
//! 原点から u(青緑)と v(茶)の短い線を出す。どちらが横でどちらが縦かが読める。
void V2Viewport::DrawWorkPlane(QPainter& painter) const
{
    if (!display_.workPlaneVisible) {
        return;
    }
    if (workPlaneViews_.empty()) {
        // 文書の面がまだ届いていないときも、いま描いている面だけは出す。
        // 何も出さないと、描く場所が画面から消える。
        DrawOneWorkPlane(painter, WorkPlaneView{{}, workPlane_, QString(), true});
        return;
    }
    for (const WorkPlaneView& plane : workPlaneViews_) {
        DrawOneWorkPlane(painter, plane);
    }
}

void V2Viewport::DrawOneWorkPlane(QPainter& painter, const WorkPlaneView& plane) const
{
    // 大きさは画面に合わせる。固定寸法だと、寄ると枠が画面の外へ出て見えなくなり、
    // 引くと点にしか見えない。
    const double half = std::clamp(visibleWidthMm_ * 0.3, 5.0, 5000.0);
    const Vector3 corners[4] = {
        plane.frame.PointAt(-half, -half),
        plane.frame.PointAt(half, -half),
        plane.frame.PointAt(half, half),
        plane.frame.PointAt(-half, half),
    };
    QPolygonF polygon;
    for (const Vector3& corner : corners) {
        const auto screen = ToScreen(corner);
        if (!screen.has_value()) {
            return;
        }
        polygon << *screen;
    }
    const bool selected = !plane.entityId.IsNil()
        && V2RenderSelectionOf(*this).Entity(plane.entityId);
    // 選んだ面の色はテーマの選択色にする。固定の橙だと、テーマを替えたときに
    // 線の選択色と面の選択色が食い違う。
    QColor selectedFill = SemanticColor(SemanticState::Selected);
    selectedFill.setAlpha(52);
    QColor fill = selected ? selectedFill
        : (plane.active ? QColor(0, 127, 120, 36) : QColor(69, 132, 142, 18));
    QColor edge = selected ? SemanticColor(SemanticState::Selected)
        : (plane.active ? QColor(0x00, 0x7f, 0x78) : QColor(0x7d, 0x9a, 0xa0));
    painter.setBrush(fill);
    painter.setPen(QPen(edge, selected || plane.active ? 2.2 : 1.0, Qt::DashLine));
    painter.drawPolygon(polygon);

    // 原点と u/v。どちらが横でどちらが縦かを、色で見分ける(V1 と同じ色)。
    const double tick = half * 0.22;
    const auto origin = ToScreen(plane.frame.origin);
    const auto uEnd = ToScreen(plane.frame.PointAt(tick, 0.0));
    const auto vEnd = ToScreen(plane.frame.PointAt(0.0, tick));
    if (origin.has_value() && uEnd.has_value() && vEnd.has_value()) {
        painter.setPen(QPen(QColor(0x25, 0x74, 0x7d), 1.7));
        painter.drawLine(*origin, *uEnd);
        painter.setPen(QPen(QColor(0x8b, 0x5a, 0x2b), 1.7));
        painter.drawLine(*origin, *vEnd);
    }
    if (plane.label.isEmpty() || polygon.isEmpty()) {
        return;
    }
    // 名前は左上の角へ。どの面に描いているのかを、数えずに読めるようにする。
    painter.setPen(QPen(edge, 1.0));
    painter.drawText(polygon[3] + QPointF(4.0, 14.0),
        plane.active ? plane.label + QStringLiteral("(作業中)") : plane.label);
}

void V2Viewport::SetWorkPlaneViews(std::vector<WorkPlaneView> planes)
{
    workPlaneViews_ = std::move(planes);
    update();
}

namespace {

[[nodiscard]] Qt::PenStyle PenStyleOf(kachakacha::v2::app::LineStyle style)
{
    switch (style) {
    case kachakacha::v2::app::LineStyle::Solid:  return Qt::SolidLine;
    case kachakacha::v2::app::LineStyle::Dashed: return Qt::DashLine;
    case kachakacha::v2::app::LineStyle::Dotted: return Qt::DotLine;
    }
    return Qt::SolidLine;
}

QPen SelectionStroke(const QColor& color,double width,double sourceWidth,Qt::PenStyle style)
{
    QPen pen(color,width,style,Qt::RoundCap,Qt::RoundJoin);
    if(style!=Qt::SolidLine) {
        pen.setCapStyle(Qt::FlatCap);
        // Qt dash units are multiples of pen width. Keep every outline in the same pixel phase.
        QPen source(color,sourceWidth,style);auto pattern=source.dashPattern();
        for(auto& length:pattern)length*=sourceWidth/width;
        pen.setDashPattern(pattern);
    }
    return pen;
}
void AppendHighlightOutline(std::vector<V2WireStroke>& strokes,const QPainterPath& path,double width,
    bool hasRole,const QColor& accent,Qt::PenStyle style)
{
    // White and dark rims separate the ink from light planes, dark faces and images.
    strokes.push_back({path,SelectionStroke(Qt::white,width+(hasRole?8.:4.),width,style)});
    strokes.push_back({path,SelectionStroke(QColor(24,24,24),width+(hasRole?6.:2.),width,style)});
    if(hasRole) {
        strokes.push_back({path,SelectionStroke(accent,width+4.,width,style)});
    }
}

//! その線が作業平面の上にあるか(両端と中央が面から浮いていない)。
} // namespace

double SemanticInkDistanceGate() noexcept
{
    // 64 は「明るさを1段変えただけ」では届かない幅である。
    // これより近い2色は、線が重なったところで見分けられなかった。
    return 64.0;
}

bool SemanticInksAreDistinct(const QColor& first, const QColor& second)
{
    const double dr = first.red() - second.red();
    const double dg = first.green() - second.green();
    const double db = first.blue() - second.blue();
    return std::sqrt(dr * dr + dg * dg + db * db) >= SemanticInkDistanceGate();
}

QColor V2Viewport::SemanticColor(kachakacha::v2::app::SemanticState state) const
{
    switch (state) {
    case SemanticState::Default:  return palette_.wire;
    case SemanticState::Hover:    return palette_.hover;
    case SemanticState::Selected: return palette_.selected;
    case SemanticState::Snap:     return palette_.snap;
    case SemanticState::Preview:  return palette_.preview;
    }
    return palette_.wire;
}

double V2Viewport::SemanticWidthPx(kachakacha::v2::app::SemanticState state) const
{
    switch (state) {
    case SemanticState::Default:
        return display_.wireWidthPx;
    case SemanticState::Hover:
        // 色だけでなく太さも変える。色が読めない画面でも、当たっている線が分かる。
        // ただし選択より必ず細くする。Hover は選択と違う軽い強調である(§3 規則1)。
        // 線の太さの設定がいくつでも、通常 < Hover < 選択 の順を崩さない。
        return std::max(2.8, display_.wireWidthPx + 1.0);
    case SemanticState::Selected:
        // 細い線の設定でも選択は必ず太くする。太さが同じだと色だけが頼りになる。
        return std::max(3.6, display_.wireWidthPx + 1.6);
    case SemanticState::Snap:
        return 1.8;
    case SemanticState::Preview:
        // 確定した線より必ず細くする。途中経過は確定済みより薄く見せる(§3 規則3)。
        // 下限を固定値にすると、細い線の設定(0.25px〜)で通常より太くなる。
        return std::max(display_.wireWidthPx * 0.5, display_.wireWidthPx - 0.6);
    }
    return display_.wireWidthPx;
}

QPen V2Viewport::PreviewPen() const
{
    // 確定した線より細く、半透明の破線にする(§3 規則3)。
    // 太さを固定値にすると、細い線の設定で確定した線より太くなる。
    QColor ink = SemanticColor(SemanticState::Preview);
    ink.setAlphaF(0.75);
    return QPen(ink, SemanticWidthPx(SemanticState::Preview), Qt::DashLine, Qt::RoundCap,
        Qt::RoundJoin);
}

kachakacha::v2::app::SemanticState V2Viewport::CurveStateOf(
    kachakacha::v2::base::EntityId entityId,
    kachakacha::v2::base::SegmentId segmentId) const
{
    if(V2RenderSelectionOf(*this).Curve(entityId,segmentId))return SemanticState::Selected;
    return V2RenderSelectionOf(*this).HoverCurve(entityId,segmentId)?SemanticState::Hover:SemanticState::Default;
}

void V2Viewport::DrawPoints(QPainter& painter) const
{
    const auto& selection=V2RenderSelectionOf(*this);
    for (const auto& point : session_->Scene().points) {
        const auto screen = ToScreen(point.position);
        if (!screen.has_value()) continue;
        const SemanticState state = selection.Entity(point.entityId)?SemanticState::Selected
            :(!hoveredEntityId_.IsNil()&&point.entityId==hoveredEntityId_?SemanticState::Hover:SemanticState::Default);
        if (!EntityShown(point.entityId)) continue;
        const bool plain = state == SemanticState::Default;
        const QColor ink = plain ? palette_.point : SemanticColor(state);
        const double half = plain ? 2.0 : 3.5;
        painter.setPen(QPen(ink, 1.0));
        painter.setBrush(ink);
        painter.drawRect(QRectF(screen->x() - half, screen->y() - half, half * 2.0,
            half * 2.0));
    }
}

const std::unordered_set<kachakacha::v2::base::EntityId>& V2Viewport::MeshedEntities() const
{
    if(meshedViewRevision_!=shapeViewRevision_) {
        meshedEntityIds_.clear();meshedEntityIds_.reserve(shapeViews_.size());
        for(const auto& shape:shapeViews_)meshedEntityIds_.insert(shape.entityId);
        meshedViewRevision_=shapeViewRevision_;
    }
    return meshedEntityIds_;
}
void V2Viewport::DrawDocument(QPainter& painter) const
{
    const auto& scene = session_->Scene();
    std::optional<V2WireOcclusionFrame> occlusion;
    if(!V2WireThroughEnabled(*this)&&display_.shapesVisible)
        occlusion.emplace(*this,session_->GetDocument().Revision());
    // 作図中は、作図面の上にない線を薄くして、自分の線を見やすくする(V1 の #6)。
    const bool dimming = session_->DrawingPlaneOnly() && display_.dimOffPlaneLines
        && kachakacha::v2::app::UsesDrawingPlaneFocus(session_->CurrentTool());
    const std::unordered_set<kachakacha::v2::base::EntityId> empty;
    const auto& meshed=display_.shapesVisible?MeshedEntities():empty;
    const auto& selection=V2RenderSelectionOf(*this);
    std::vector<const kachakacha::v2::modeling::SnapCurve*> selectedCurves;
    std::vector<const kachakacha::v2::modeling::SnapCurve*> hoveredCurves;
    std::vector<V2WireStroke> strokes;
    strokes.reserve(scene.curves.size());
    QPen strokePen(palette_.wire,display_.wireWidthPx,PenStyleOf(display_.wireStyle),Qt::RoundCap,Qt::RoundJoin);
    const V2WireOcclusionFrame::AppendCurve appendProjected=[this](QPainterPath& path,const CurveSegment& segment) {
        bool started=false;
        AppendCurve(path,segment,started);
    };
    const auto drawCurve=[&](const auto& curve,SemanticState state) {
        if(sectionView_){const auto* e=session_->GetDocument().FindEntity(curve.entityId);
            if(e&&(e->kind==kachakacha::v2::domain::EntityKind::Part||e->kind==kachakacha::v2::domain::EntityKind::GuideSurface))return;}
        const bool plain = state == SemanticState::Default;
        // 派生稜線の二重描画と、描かない曲線の標本化を避ける。
        if (plain && meshed.count(curve.entityId) != 0) return;
        if(!EntityShown(curve.entityId)||(curve.construction&&!display_.constructionVisible))return;
        QPainterPath path;
        bool started = false;
        if(!occlusion)AppendCurve(path,curve.segment,started);
        else {
            path=occlusion->Path(curve.segment,appendProjected);
            started=!path.isEmpty();
        }
        if (!started) return;
        const bool entitySelected = selection.Entity(curve.entityId);
        // 意味状態は core が決める(app/SemanticState)。
        // 選んだ線分だけが Selected になり、同じワイヤーの残りは通常表示のままになる。
        // 通常表示のときだけデータ種類(補助線)の色と太さを使う。
        // 状態が付いた線は状態の色にする(§3「見た目はデータ種類より状態を優先する」)。
        QColor color = plain && curve.construction ? palette_.construction
                                                   : SemanticColor(state);
        // 薄くするかどうかの判断は core にある(app/PlaneFocus)。
        // 掴めるかどうかと同じところから出さないと、薄いのに掴める、が起きる。
        if (plain && dimming && !entitySelected
            && !kachakacha::v2::app::CurveLiesOnPlane(curve.segment, workPlane_)) {
            color.setAlphaF(color.alphaF() * 0.24);
        }
        // 太さと様式は表示設定(既定は V1 と同じ: 線 2.0 実線、補助線 1.7 破線)。
        // 細い実線は高解像度の画面で点線に見えることがある。
        double width = plain && curve.construction ? display_.constructionWidthPx
                                                   : SemanticWidthPx(state);
        // 面を作っている最中は、欄に入った線を役割の色で出す(3D・右の棚・札で同じ色)。
        const auto role = SegmentRoleColorOf(curve.entityId,curve.segmentId);
        if (role.has_value()) {
            color = *role;
            width = std::max(width, 3.0);
        }
        // 基準線は一点鎖線(V1 と同じ)。補助線は補助線の様式、ほかは線の様式。
        const Qt::PenStyle style = curve.datum
            ? Qt::DashDotLine
            : PenStyleOf(curve.construction ? display_.constructionStyle : display_.wireStyle);
        if((state==SemanticState::Selected||state==SemanticState::Hover)
            &&!DeletionPreviewContains(curve.entityId))
            AppendHighlightOutline(strokes,path,width,role.has_value(),SemanticColor(state),style);
        if(strokePen.widthF()!=width||strokePen.style()!=style||strokePen.color()!=color)
            strokePen=QPen(color,width,style,Qt::RoundCap,Qt::RoundJoin);
        strokes.push_back({std::move(path),strokePen});
        if (state == SemanticState::Selected && bodyDrag_.active && bodyDrag_.gesture.IsDrag()) {
            // 掴んでいる間の行き先を出す。元の線はそのまま残して、両方見せる。
            // 出さないと、離すまでどこへ行くのか分からない。
            QPainterPath ghost;
            bool ghostStarted = false;
            AppendCurve(ghost, kachakacha::v2::geometry::TranslateCurve(curve.segment,
                bodyDrag_.delta), ghostStarted);
            if (ghostStarted) {
                // 行き先は確定した形ではない。Preview のペンで出す(§3 規則3)。
                strokes.push_back({ghost,PreviewPen()});
            }
        }
    };
    for(const auto& curve:scene.curves) {
        if(meshed.contains(curve.entityId)&&!selection.Entity(curve.entityId)&&curve.entityId!=hoveredEntityId_)continue;
        const auto state=selection.Curve(curve.entityId,curve.segmentId)?SemanticState::Selected:
            selection.HoverCurve(curve.entityId,curve.segmentId)?SemanticState::Hover:SemanticState::Default;
        if(state==SemanticState::Selected)selectedCurves.push_back(&curve);
        else if(state==SemanticState::Hover)hoveredCurves.push_back(&curve);
        else drawCurve(curve,state);
    }
    for(const auto* curve:selectedCurves)drawCurve(*curve,SemanticState::Selected);
    for(const auto* curve:hoveredCurves)drawCurve(*curve,SemanticState::Hover);
    V2PaintWireLayer(*this,painter,std::move(strokes));
    DrawPoints(painter);
    DrawControlPoints(painter);
    DrawFoldPreview(painter);
    DrawKeptDimensions(painter);
    DrawMeasureOverlay(painter);
}

void V2Viewport::SetKeptDimensions(std::vector<KeptDimensionView> dimensions)
{
    keptDimensions_ = std::move(dimensions);
    update();
}

void V2Viewport::DrawKeptDimensions(QPainter& painter) const
{
    for (const auto& dimension : keptDimensions_) DrawDimensionView(painter, dimension);
    if (dimensionPreview_) DrawDimensionView(painter, *dimensionPreview_);
}

void V2Viewport::SetFoldPreview(
    std::vector<std::vector<kachakacha::v2::geometry::Vector3>> rails, std::vector<int> emphasis,
    std::vector<std::optional<std::vector<std::vector<kachakacha::v2::geometry::Vector3>>>> materialLoops,
    std::vector<kachakacha::v2::base::EntityId> owners)
{
    foldPreview_ = std::move(rails);
    foldEmphasis_ = std::move(emphasis);
    foldOwners_ = std::move(owners);
    foldVisibility_.clear();
    foldMaterialLoops_=std::move(materialLoops);
    update();
}

void V2Viewport::DrawFoldPreview(QPainter& painter) const
{
    if (foldPreview_.empty()) {
        return;
    }
    // 帯ごとに下レール・上レールの2本が並ぶ。帯を閉じた輪で描くと、
    // 曲げ具合を変えたときに帯が「板」として動くのが見える。
    // 帯はまだ確定した形ではない。ほかの途中経過と同じ Preview のペンで出す(§3 規則3)。
    // いまの近似モデルの帯は選択色の線、「対象部材」の帯は選択色で塗る(どれを選んで
    // いるのかが見えないと、曲げ状態も部材の編集もどこに当たるのか分からない)。
    const QColor selected = SemanticColor(SemanticState::Selected);
    QColor fill = selected;
    fill.setAlphaF(0.28f);
    // 強い強調ほど後に描く。塗りが隣の帯の線に隠れないように。
    for (int level = 0; level <= 2; ++level) {
        if (level == 0) {
            painter.setPen(PreviewPen());
            painter.setBrush(Qt::NoBrush);
        } else if (level == 1) {
            painter.setPen(QPen(selected, SemanticWidthPx(SemanticState::Preview), Qt::SolidLine,
                Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(Qt::NoBrush);
        } else {
            painter.setPen(QPen(selected, SemanticWidthPx(SemanticState::Selected), Qt::SolidLine,
                Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(fill);
        }
        DrawFoldBands(painter, level);
    }
}

//! その強調の帯だけを描く(ペンと筆は呼ぶ側が決める)。
void V2Viewport::DrawFoldBands(QPainter& painter, int level) const
{
    for (std::size_t index = 0; index + 1 < foldPreview_.size(); index += 2) {
        if (!FoldBandShown(index/2) || FoldPreviewEmphasis(static_cast<int>(index / 2)) != level) {
            continue;
        }
        if(index/2<foldMaterialLoops_.size()&&foldMaterialLoops_[index/2].has_value()){
            QPainterPath material;material.setFillRule(Qt::OddEvenFill);
            for(const auto& loop:*foldMaterialLoops_[index/2]){
                bool first=true;for(const auto& point:loop)if(const auto screen=ToScreen(point)){
                    if(first){material.moveTo(*screen);first=false;}else material.lineTo(*screen);
                }
                if(!first)material.closeSubpath();
            }
            painter.drawPath(material);continue;
        }
        const auto& bottom = foldPreview_[index];
        const auto& top = foldPreview_[index + 1];
        QPainterPath path;
        bool started = false;
        const auto appendRail = [&](const std::vector<kachakacha::v2::geometry::Vector3>& rail,
                                    bool reverse) {
            const std::size_t count = rail.size();
            for (std::size_t at = 0; at < count; ++at) {
                const auto& point = rail[reverse ? count - 1 - at : at];
                const auto screen = ToScreen(point);
                if (!screen.has_value()) {
                    continue;
                }
                if (!started) {
                    path.moveTo(*screen);
                    started = true;
                } else {
                    path.lineTo(*screen);
                }
            }
        };
        appendRail(bottom, false);
        appendRail(top, true);
        if (started) {
            path.closeSubpath();
            painter.drawPath(path);
        }
    }
}

void V2Viewport::DrawControlPoints(QPainter& painter) const
{
    // 選んだワイヤーの制御点だけ出す。掴めることが見えていないと、
    // 掴めると思わない。四角は当たり判定(9px)より小さく描く。
    if (session_->CurrentTool() != kachakacha::v2::modeling::DrawingTool::Select) {
        return;
    }
    if (controlDrag_.active && controlDrag_.gesture.IsDrag() && controlDrag_.preview.has_value()) {
        QPainterPath ghost;
        bool started = false;
        AppendCurve(ghost, *controlDrag_.preview, started);
        if (started) {
            painter.setPen(PreviewPen());
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(ghost);
        }
    }
    painter.setPen(QPen(SemanticColor(SemanticState::Selected), 1.0));
    painter.setBrush(palette_.background);
    const auto& selectionIndex = V2RenderSelectionOf(*this);
    for (const auto& curve : session_->Scene().curves) {
        if (!selectionIndex.Curve(curve.entityId, curve.segmentId)) continue;
        for (const auto& point : kachakacha::v2::geometry::EditableControlPointsOf(curve.segment)) {
            const auto screen = ToScreen(point.position);
            if (!screen.has_value()) continue;
            painter.drawRect(QRectF(screen->x() - 3.0, screen->y() - 3.0, 6.0, 6.0));
        }
    }
}

void V2Viewport::DrawPreview(QPainter& painter) const
{
    using Tool = kachakacha::v2::modeling::DrawingTool;
    const auto tool = session_->CurrentTool();
    if ((tool == Tool::Move || tool == Tool::Copy) && !V2ToolSelection::Active(*this)) {
        if (const auto delta = v2ui::TransformDragDelta(*this, *session_, hover_, cursorPanel_, cursorDelta_)) {
            const auto& selection = V2RenderSelectionOf(*this);
            painter.setPen(QPen(SemanticColor(SemanticState::Preview), 1.5));
            painter.setBrush(Qt::NoBrush);
            for (const auto& point : session_->Scene().points) {
                if (!selection.Entity(point.entityId)) continue;
                if (const auto screen = ToScreen(point.position + *delta))
                    painter.drawRect(QRectF(screen->x() - 3.5, screen->y() - 3.5, 7.0, 7.0));
            }
        }
    }
    QPainterPath path;
    bool started = false;
    for (const CurveSegment& segment : hover_.preview) {
        AppendCurve(path, segment, started);
    }
    if (!started) {
        return;
    }
    // 引いている途中の線。V1 と同じく破線(確定した線は実線)。
    // 破線・色・半透明で分ける。確定した線より薄く見せる(§3 規則3)。
    painter.setPen(PreviewPen());
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(path);
}

void V2Viewport::DrawWorkPlaneCrossings(QPainter& painter) const
{
    const auto& scene = session_->Scene();
    if (!scene.workPlane.active || !session_->DrawingPlaneLimited()
        || snapSuppressedByKey_ || snapSuppressedBySetting_) {
        return;
    }
    const auto& document = session_->GetDocument().Snapshot();
    const auto& tolerance = document.settings.tolerance;
    V2BeginPlaneCrossings(*this,document.revision,scene.workPlane,tolerance);
    std::unordered_set<kachakacha::v2::base::EntityId> wires;
    for (const auto& entity : document.entities) {
        if (entity.kind == kachakacha::v2::domain::EntityKind::Wire) wires.insert(entity.id);
    }
    constexpr double radius = 4.0;
    const QRectF visible = QRectF(rect()).adjusted(-radius, -radius, radius, radius);
    QPainterPath markers;
    for (const auto& curve : scene.curves) {
        if (!wires.contains(curve.entityId) || !EntityShown(curve.entityId)
            || (curve.construction && !display_.constructionVisible)) continue;
        for (const auto& root : V2CachedPlaneCrossings(*this,curve.segment)) {
            const auto screen = ToScreen(root);
            if (!screen || !visible.contains(*screen)) continue;
            markers.moveTo(screen->x(), screen->y() - radius);
            markers.lineTo(screen->x() + radius, screen->y());
            markers.lineTo(screen->x(), screen->y() + radius);
            markers.lineTo(screen->x() - radius, screen->y());
            markers.closeSubpath();
        }
    }
    if (markers.isEmpty()) return;
    V2PaintWireLayer(*this,painter,{{markers,QPen(QColor(255,255,255,225),3.5)},
        {markers,QPen(SemanticColor(SemanticState::Snap),1.5)}},"planeCrossingPaintLayer");
}

void V2Viewport::DrawSnap(QPainter& painter) const
{
    if (!hover_.snap.has_value()) {
        return;
    }
    const auto screen = ToScreen(hover_.snap->position);
    if (!screen.has_value()) {
        return;
    }
    const double size = 6.0;
    const SnapKind kind = hover_.snap->kind;
    const auto glyph = [&] {
        switch (kind) {
        case SnapKind::Endpoint:
        case SnapKind::DrawingPoint:
            painter.drawRect(QRectF(screen->x() - size, screen->y() - size,
                size * 2, size * 2));
            break;
        case SnapKind::Midpoint:
            painter.drawPolygon(QPolygonF({QPointF(screen->x(), screen->y() - size),
                QPointF(screen->x() + size, screen->y() + size),
                QPointF(screen->x() - size, screen->y() + size)}));
            break;
        case SnapKind::Center:
        case SnapKind::Quadrant:
            painter.drawEllipse(*screen, size, size);
            break;
        case SnapKind::Intersection:
        case SnapKind::WorkPlaneIntersection:
        case SnapKind::ScreenIntersection:
            painter.drawLine(QPointF(screen->x() - size, screen->y() - size),
                QPointF(screen->x() + size, screen->y() + size));
            painter.drawLine(QPointF(screen->x() - size, screen->y() + size),
                QPointF(screen->x() + size, screen->y() - size));
            break;
        default:
            painter.drawEllipse(*screen, size * 0.7, size * 0.7);
            break;
        }
    };
    // 白フチを下に敷いてから色を重ねる(V1 と同じ)。
    // 1本線だけだと、線の上に来たときに記号が背景へ溶けて読めない。
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(255, 255, 255, 225), 4.0));
    glyph();
    painter.setPen(QPen(SemanticColor(SemanticState::Snap),
        SemanticWidthPx(SemanticState::Snap)));
    glyph();
    // 何に吸着したかを、記号だけでなく言葉でも出す(PRD-061)。
    painter.setPen(QPen(palette_.text, 1.0));
    painter.drawText(QPointF(screen->x() + size + 4.0, screen->y() - size),
        QString::fromUtf8(std::string(SnapKindLabelJa(kind)).c_str()));
}

void V2Viewport::DrawBoxSelect(QPainter& painter) const
{
    const auto kind = BoxSelectKind();
    if (!kind.has_value()) {
        // まだ矩形として扱わない大きさ。枠を出すと「効いている」と誤解させる。
        return;
    }
    // 取り方を線の形で見せる。完全包含は実線、交差は破線。
    // 色だけで分けると、どちらが厳しい取り方なのかを覚えていないと読めない。
    const bool contained = *kind == kachakacha::v2::app::BoxSelectionKind::Contained;
    const QColor ink = SemanticColor(SemanticState::Selected);
    painter.setPen(QPen(ink, 1.4, contained ? Qt::SolidLine : Qt::DashLine));
    QColor fill = ink;
    fill.setAlphaF(0.10f);
    painter.setBrush(fill);
    painter.drawRect(BoxSelectRect());
    painter.setBrush(Qt::NoBrush);
}

void V2Viewport::DrawScaleBar(QPainter& painter) const
{
    const double pixelsPerMm = mapping_.PixelsPerMillimeterAt(center_);
    if (!(pixelsPerMm > 0.0)) {
        return;
    }
    // 60px 前後に収まる、切りのよい長さを選ぶ。
    static const double kNice[] = {0.1, 0.2, 0.5, 1, 2, 5, 10, 20, 50, 100, 200, 500,
        1000, 2000, 5000};
    double chosen = kNice[0];
    for (const double candidate : kNice) {
        if (candidate * pixelsPerMm <= 90.0) {
            chosen = candidate;
        }
    }
    const double lengthPx = chosen * pixelsPerMm;
    const double baseX = 16.0;
    const double baseY = height() - 20.0;
    painter.setPen(QPen(palette_.text, 1.0));
    painter.drawLine(QPointF(baseX, baseY), QPointF(baseX + lengthPx, baseY));
    painter.drawLine(QPointF(baseX, baseY - 4.0), QPointF(baseX, baseY + 4.0));
    painter.drawLine(QPointF(baseX + lengthPx, baseY - 4.0),
        QPointF(baseX + lengthPx, baseY + 4.0));
    painter.drawText(QPointF(baseX, baseY - 8.0),
        QStringLiteral("%1 mm").arg(chosen, 0, 'g', 4));
}


int V2Viewport::ShapeTriangleCount() const noexcept
{
    int count = 0;
    for (const ShapeView& shape : shapeViews_) {
        count += static_cast<int>(shape.mesh.triangles.size());
    }
    return count;
}

//! 立体と面を描く(棚卸し A-1)。
//!
//! QPainter には深度バッファが無いので、**形をまたいで** 奥から手前へ塗る。
//! 形ごとに塗ると、2つの部品が食い込んでいるところで前後が入れ替わる。
void V2Viewport::DrawShapes(QPainter& painter) const
{
    if (shapeViews_.empty() && imageViews_.empty()) {
        return;
    }
    DrawSmoothShapes(painter);
    painter.setBrush(Qt::NoBrush);
    if (!display_.shapesVisible) return;
    for (const ShapeView& shape : shapeViews_) {
        if(!EntityShown(shape.entityId))continue;
        // 解析で塗り替える面は、ふだんの塗りの代わりに解析の色で描く。
        const AnalysisView* analysis = AnalysisFor(shape.entityId);
        if (analysis != nullptr && analysis->Painted()
            && kachakacha::v2::app::AnalysisPaintsSurface(analysis->mode)) {
            DrawAnalysisShape(painter, *analysis);
            continue;
        }
        DrawOneShape(painter, shape);
    }
    for (const AnalysisView& view : analysisViews_) {
        if (!view.entityId.IsNil() && EntityShown(view.entityId)) {
            DrawAnalysisLines(painter, view);
        }
    }
}

void V2Viewport::DrawSurfaceGrid(QPainter& painter, const ShapeView& shape, const QColor& edge,
    bool emphasized) const
{
    QColor grid = edge;
    grid.setAlpha(emphasized ? 150 : 110);
    painter.setPen(QPen(grid, 0.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    for (const auto& line : shape.mesh.isoLines) {
        QPolygonF path;
        bool ok = true;
        for (const Vector3& point : line) {
            const auto screen = ToScreen(point);
            if (!screen.has_value()) {
                ok = false;
                break;
            }
            path << *screen;
        }
        if (ok && path.size() >= 2) {
            painter.drawPolyline(path);
        }
    }
}

void V2Viewport::DrawOneShape(QPainter& painter, const ShapeView& shape) const
{
    if(!shape.surface||shape.mesh.isoLines.empty())return;
    const int gridMode=property("surfaceGridMode").isValid()?property("surfaceGridMode").toInt():1;
    if(gridMode!=1&&gridMode!=2)return;
    const bool selected = !shape.entityId.IsNil()
        && V2RenderSelectionOf(*this).Entity(shape.entityId);
    if(gridMode==1&&!selected)return;
    const bool hovered = !selected && !shape.entityId.IsNil()
        && shape.entityId == hoveredEntityId_;
    // 稜線を上から重ねる。三角形の網だけだと継ぎ目が全部見えて形が読めない。
    // 選択と Hover の色はテーマが持つものを使う。ここで固定の色を書くと、
    // Windows 95 テーマへ替えたときに2つの状態が同じ色になる。
    QColor edge = palette_.background.red() > 160 ? QColor(0x36, 0x52, 0x66) : QColor(0xc9, 0xdf, 0xeb);
    if (selected) {
        // 塗りより濃くする。同じ色だと稜線が塗りに溶けて、形の境目が読めない。
        edge = SemanticColor(SemanticState::Selected).darker(125);
    } else if (hovered) {
        edge = SemanticColor(SemanticState::Hover);
    }
    painter.setBrush(Qt::NoBrush);
    // 面の格子(U/V 線)。稜線より細く薄く、稜線の下に。塗りだけだと膨らみやねじれが読めない
    // (オーナー指示 2026-09-25「作った面の形がわかりにくいからグリッドを入れて」)。
    DrawSurfaceGrid(painter, shape, edge, selected || hovered);
    painter.setPen(QPen(edge, selected || hovered ? 2.0 : 1.1, Qt::SolidLine, Qt::RoundCap,
        Qt::RoundJoin));
    // 稜線は DrawSmoothShapes で面と同じ深度を使って描く。

}
