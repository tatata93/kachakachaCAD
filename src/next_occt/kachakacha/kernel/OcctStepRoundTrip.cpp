#include "kachakacha/kernel/OcctStepRoundTrip.h"
#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctMassProperties.h"
#include "kachakacha/kernel/OcctSolidTopology.h"
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepLib_CheckCurveOnSurface.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepTools.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <GProp_GProps.hxx>
#include <Geom_BezierCurve.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Geom_Circle.hxx>
#include <Geom_Ellipse.hxx>
#include <Geom_Line.hxx>
#include <Geom_OffsetSurface.hxx>
#include <Geom_TrimmedCurve.hxx>
#include <GeomConvert.hxx>
#include <GeomConvert_BSplineCurveToBezierCurve.hxx>
#include <NCollection_Array1.hxx>
#include <Precision.hxx>
#include <STEPControl_Reader.hxx>
#include <STEPControl_Writer.hxx>
#include <StepData_StepModel.hxx>
#include <StepShape_EdgeCurve.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TransferBRep.hxx>
#include <TransferBRep_ShapeMapper.hxx>
#include <Transfer_FinderProcess.hxx>
#include <XSControl_TransferReader.hxx>
#include <XSControl_WorkSession.hxx>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <sstream>
#include <utility>

namespace kachakacha::v2::kernel::detail {
namespace {

constexpr double kMaxRecoveryToleranceMm = 1e-4;

using BezierEdgeCurve = occ::handle<Geom_BezierCurve>;

struct EdgeCurveSpan {
    double first = 0;
    double last = 0;
    BezierEdgeCurve curve;
};

std::vector<EdgeCurveSpan> EdgeSpans(const occ::handle<Geom_Curve>& curve, double first, double last,
    bool reverse)
{
    auto basis = curve;
    while (const auto trimmed = occ::handle<Geom_TrimmedCurve>::DownCast(basis)) basis = trimmed->BasisCurve();
    if (basis.IsNull()) return {};
    const bool splineBasis = basis->IsKind(STANDARD_TYPE(Geom_BSplineCurve)) ||
        basis->IsKind(STANDARD_TYPE(Geom_BezierCurve));
    if (!splineBasis && !basis->IsKind(STANDARD_TYPE(Geom_Line)) &&
        !basis->IsKind(STANDARD_TYPE(Geom_Circle)) && !basis->IsKind(STANDARD_TYPE(Geom_Ellipse))) return {};

    const auto spline = GeomConvert::CurveToBSplineCurve(splineBasis ? basis
        : occ::handle<Geom_Curve>(new Geom_TrimmedCurve(curve, first, last)));
    if (spline.IsNull()) return {};
    if (!splineBasis) {
        first = spline->FirstParameter();
        last = spline->LastParameter();
    }
    if (!(first < last) || !std::isfinite(last-first)) return {};
    GeomConvert_BSplineCurveToBezierCurve divided(spline, first, last, 1e-12);
    const int count = divided.NbArcs();
    if (count <= 0 || count > 2048) return {};
    NCollection_Array1<double> knots(1, count+1);
    divided.Knots(knots);
    // The spans must cover the complete edge. Endpoints outside the converted
    // interval cannot be silently clipped by the decomposition.
    if (std::abs(knots(1)-first) > 1e-12 || std::abs(knots(count+1)-last) > 1e-12) return {};
    const auto t = [&](int i) { return i==1 ? 0. : i==count+1 ? 1. : (knots(i)-first)/(last-first); };
    std::vector<EdgeCurveSpan> spans;
    spans.reserve(count);
    for (int i = 1; i <= count; ++i) {
        const int index = reverse ? count+1-i : i;
        auto bezier = divided.Arc(index);
        const double a = reverse ? 1.-t(index+1) : t(index);
        const double b = reverse ? 1.-t(index) : t(index+1);
        if (bezier.IsNull() || !(0. <= a && a < b && b <= 1.)) return {};
        if (reverse) bezier->Reverse();
        spans.push_back({a,b,std::move(bezier)});
    }
    return spans;
}

double BernsteinChoose(int n, int k)
{
    double value = 1.;
    for (int i = 1; i <= k; ++i) value = value * (n-i+1) / i;
    return value;
}

double BezierDifferenceBound(const BezierEdgeCurve& source, const BezierEdgeCurve& target)
{
    const auto inf = std::numeric_limits<double>::infinity();
    const int m = source->Degree(), n = target->Degree();
    double sourceScale = 0., targetScale = 0., magnitude = 1.;
    for (int i=1; i<=m+1; ++i) {
        if (!(source->Weight(i)>0) || !std::isfinite(source->Weight(i))) return inf;
        sourceScale = std::max(sourceScale,source->Weight(i));
        magnitude = std::max(magnitude, source->Pole(i).XYZ().Modulus());
    }
    for (int j=1; j<=n+1; ++j) {
        if (!(target->Weight(j)>0) || !std::isfinite(target->Weight(j))) return inf;
        targetScale = std::max(targetScale,target->Weight(j));
        magnitude = std::max(magnitude, target->Pole(j).XYZ().Modulus());
    }
    // P-Q = (N_P W_Q - N_Q W_P)/(W_P W_Q). Multiply the positive
    // Bernstein weights; the resulting rational control polygon bounds
    // the vector difference for every parameter on this Bézier interval.
    double bound = 0.;
    double minWeight = 1.;
    for (int k = 0; k <= m+n; ++k) {
        gp_XYZ numerator(0.,0.,0.);
        double denominator = 0.;
        for (int i = std::max(0,k-n); i <= std::min(m,k); ++i) {
            const int j = k-i;
            const double weight = BernsteinChoose(m,i)*BernsteinChoose(n,j)/BernsteinChoose(m+n,k) *
                (source->Weight(i+1)/sourceScale)*(target->Weight(j+1)/targetScale);
            numerator += (source->Pole(i+1).XYZ()-target->Pole(j+1).XYZ())*weight;
            denominator += weight;
        }
        if (!(denominator > 0.) || !std::isfinite(numerator.Modulus())) return inf;
        minWeight = std::min(minWeight, denominator);
        bound = std::max(bound, numerator.Modulus()/denominator);
    }
    return bound + 256.*std::numeric_limits<double>::epsilon()*magnitude*(m+n+1)/minWeight;
}

BezierEdgeCurve RestrictBezier(const BezierEdgeCurve& curve, double a, double b)
{
    if (a == 0. && b == 1.) return curve;
    auto copy = BezierEdgeCurve::DownCast(curve->Copy());
    copy->Segment(a,b);
    return copy;
}

std::optional<double> ProveBezierPair(const BezierEdgeCurve& a, const BezierEdgeCurve& b,
    double budget, int depth = 0)
{
    const double bound = BezierDifferenceBound(a,b);
    if (bound <= budget) return bound;
    if (depth >= 8 || a->Value(.5).Distance(b->Value(.5)) > budget) return std::nullopt;
    const auto left = ProveBezierPair(RestrictBezier(a,0.,.5), RestrictBezier(b,0.,.5), budget, depth+1);
    if (!left) return std::nullopt;
    const auto right = ProveBezierPair(RestrictBezier(a,.5,1.), RestrictBezier(b,.5,1.), budget, depth+1);
    return right ? std::optional<double>(std::max(*left,*right)) : std::nullopt;
}

std::optional<double> ProveEdgeSpans(const std::vector<EdgeCurveSpan>& source,
    const std::vector<EdgeCurveSpan>& imported, double budget)
{
    if (source.empty() || imported.empty()) return std::nullopt;
    std::size_t i = 0, j = 0;
    double bound = 0.;
    while (i < source.size() && j < imported.size()) {
        const auto& a = source[i];
        const auto& b = imported[j];
        const double lo = std::max(a.first,b.first), hi = std::min(a.last,b.last);
        if (!(lo < hi)) return std::nullopt;
        const auto restrict = [&](const auto& span) {
            return RestrictBezier(span.curve,(lo-span.first)/(span.last-span.first),
                (hi-span.first)/(span.last-span.first));
        };
        const auto piece = ProveBezierPair(restrict(a),restrict(b),budget);
        if (!piece) return std::nullopt;
        bound = std::max(bound,*piece);
        if (a.last <= b.last) ++i;
        if (b.last <= a.last) ++j;
    }
    return i==source.size() && j==imported.size() ? std::optional<double>(bound) : std::nullopt;
}

}

std::optional<double> StepEdgeDistanceBound(const TopoDS_Edge& native, const TopoDS_Edge& imported,
    double budget)
{
    if (!(budget > 0.) || !std::isfinite(budget) || BRep_Tool::Degenerated(native) ||
        BRep_Tool::Degenerated(imported)) return std::nullopt;
    double sourceFirst, sourceLast, importedFirst, importedLast;
    const auto source = BRep_Tool::Curve(native, sourceFirst, sourceLast);
    const auto target = BRep_Tool::Curve(imported, importedFirst, importedLast);
    if (source.IsNull() || target.IsNull() || !(sourceFirst < sourceLast) ||
        !(importedFirst < importedLast)) return std::nullopt;
    const auto a=source->Value(sourceFirst), b=source->Value(sourceLast);
    const auto c=target->Value(importedFirst), d=target->Value(importedLast);
    const double forward=std::max(a.Distance(c),b.Distance(d));
    const double reverse=std::max(a.Distance(d),b.Distance(c));
    if (std::min(forward,reverse)>budget) return std::nullopt;
    const auto sourceSpans=EdgeSpans(source,sourceFirst,sourceLast,false);
    for (const bool flip : {reverse < forward, reverse >= forward}) {
        if ((flip?reverse:forward)>budget) continue;
        const auto proof=ProveEdgeSpans(sourceSpans,EdgeSpans(target,importedFirst,importedLast,flip),budget);
        if (proof) return proof;
    }
    return std::nullopt;
}

std::vector<StepSourceEdge> CollectStepSourceEdges(const TopoDS_Shape& forest)
{
    constexpr std::size_t edgeLimit = 4096;
    std::vector<StepSourceEdge> edges;
    int group = 0;
    for (TopExp_Explorer solid(forest, TopAbs_SOLID); solid.More(); solid.Next()) {
        ++group;
        TopTools_IndexedMapOfShape indexed;
        TopExp::MapShapes(solid.Current(), TopAbs_EDGE, indexed);
        if (edges.size() + static_cast<std::size_t>(indexed.Extent()) > edgeLimit) return {};
        const auto fromOccurrence = solid.Current().Location().Inverted();
        for (int i = 1; i <= indexed.Extent(); ++i) {
            const auto edge = TopoDS::Edge(indexed(i));
            const auto definition = TopoDS::Edge(edge.Located(fromOccurrence * edge.Location()));
            edges.push_back({edge, definition, BRep_Tool::Tolerance(edge), group, indexed.Extent()});
        }
    }
    return edges;
}

StepSourceEdges IndexWrittenStepEdges(STEPControl_Writer& writer,
    const std::vector<StepSourceEdge>& edges)
{
    StepSourceEdges numbers;
    const auto model = writer.Model();
    const auto process = writer.WS()->TransferWriter()->FinderProcess();
    if (model.IsNull() || process.IsNull()) return {};
    std::set<int> incomplete;
    for (const auto& source : edges) {
        if (incomplete.contains(source.solidGroup)) continue;
        occ::handle<StepShape_EdgeCurve> entity;
        const auto find = [&](const TopoDS_Edge& edge) {
            return process->FindTypedTransient(TransferBRep::ShapeMapper(process, edge),
                STANDARD_TYPE(StepShape_EdgeCurve), entity);
        };
        if (!find(source.locatedEdge) && !find(source.definitionEdge)) {
            incomplete.insert(source.solidGroup);
            continue;
        }
        const auto writtenId = model->IdentLabel(entity);
        const auto id = writtenId > 0 ? writtenId : model->Number(entity);
        if (id <= 0) {
            incomplete.insert(source.solidGroup);
            continue;
        }
        if (!numbers.try_emplace(id, source).second) return {};
    }
    std::erase_if(numbers, [&](const auto& value) {
        return incomplete.contains(value.second.solidGroup);
    });
    return numbers;
}

namespace {

std::optional<int> FindOccurrence(const TopTools_IndexedMapOfShape& edges, const TopoDS_Shape& mapped)
{
    if (const int exact = edges.FindIndex(mapped)) return exact;
    // STEP assemblies can supply the definition edge. Accept it only when its
    // occurrence in this solid is unambiguous. The world-space curve is then checked.
    int occurrence = 0;
    for (int i = 1; i <= edges.Extent(); ++i) {
        if (!edges(i).IsPartner(mapped)) continue;
        if (occurrence) return std::nullopt;
        occurrence = i;
    }
    return occurrence;
}

struct MatchedStepEdges {
    int sourceGroup = 0;
    std::vector<std::pair<TopoDS_Edge, const StepSourceEdge*>> edges;
};

std::optional<MatchedStepEdges> MatchStepEdges(STEPControl_Reader& reader,
    const TopoDS_Shape& solid, const StepSourceEdges& original)
{
    if (original.empty()) return std::nullopt;
    TopTools_IndexedMapOfShape edges;
    TopExp::MapShapes(solid, TopAbs_EDGE, edges);
    const auto model = reader.StepModel();
    const auto process = reader.WS()->TransferReader()->TransientProcess();
    if (model.IsNull() || process.IsNull()) return std::nullopt;
    TopTools_IndexedMapOfShape paired;
    MatchedStepEdges matched;
    for (int i = 1; i <= model->NbEntities(); ++i) {
        const auto& entity = model->Value(i);
        const auto source = original.find(model->IdentLabel(entity));
        if (source == original.end()) continue;
        if (!entity->IsKind(STANDARD_TYPE(StepShape_EdgeCurve))) return std::nullopt;
        const auto mapped = TransferBRep::ShapeResult(process, entity);
        if (mapped.IsNull() || mapped.ShapeType() != TopAbs_EDGE) continue;
        const auto occurrence = FindOccurrence(edges, mapped);
        if (!occurrence) return std::nullopt;
        if (*occurrence == 0) continue;
        const auto edge = TopoDS::Edge(edges(*occurrence));
        const auto& captured = source->second;
        if (paired.Contains(edge) || captured.edgeCount != edges.Extent()) return std::nullopt;
        if (!matched.sourceGroup) matched.sourceGroup = captured.solidGroup;
        if (matched.sourceGroup != captured.solidGroup) return std::nullopt;
        paired.Add(edge);
        matched.edges.emplace_back(edge, &captured);
    }
    if (!matched.sourceGroup || paired.Extent() != edges.Extent()) return std::nullopt;
    return matched;
}

}

std::optional<base::Diagnostic> StepTrimProblem(const std::vector<TopoDS_Shape>& solids, bool* cylinderOnly)
{
    if (cylinderOnly) *cylinderOnly = false;
    bool allCylinders = true;
    // Keep the existing solid, volume, bounds and boundary checks mandatory.
    // The additional check targets the trimmed bilinear patches of folded
    // stock. Other surfaces can acquire a smaller tolerance in the reader;
    // report that separately, without changing the recorded edge tolerance.
    double largestExcess = 0.;
    std::optional<base::Diagnostic> warning;
    for (std::size_t index = 0; index < solids.size(); ++index) {
        const auto& solid = solids[index];
        if (BRepCheck_Analyzer(solid, true, true, true).IsValid()) continue;
        int faceIndex = 0;
        bool measured = false;
        for (TopExp_Explorer faces(solid, TopAbs_FACE); faces.More(); faces.Next()) {
            const auto face = TopoDS::Face(faces.Current());
            ++faceIndex;
            const BRepAdaptor_Surface surface(face, false);
            const bool bilinear = (surface.GetType() == GeomAbs_BSplineSurface ||
                surface.GetType() == GeomAbs_BezierSurface) &&
                surface.UDegree() == 1 && surface.VDegree() == 1;
            int edgeIndex = 0;
            for (TopExp_Explorer edges(face, TopAbs_EDGE); edges.More(); edges.Next()) {
                const auto edge = TopoDS::Edge(edges.Current());
                ++edgeIndex;
                if (BRep_Tool::Degenerated(edge)) continue;
                BRepLib_CheckCurveOnSurface check(edge, face);
                check.Perform();
                const auto tolerance = BRep_Tool::Tolerance(edge);
                if (!check.IsDone() || !std::isfinite(check.MaxDistance()) || !std::isfinite(tolerance))
                    return base::MakeError("EXP-P003", "STEPの辺と面を照合できないため保存しませんでした。");
                const double excess = check.MaxDistance() - tolerance;
                if (excess <= 0.) continue;
                measured = true;
                if (surface.GetType() != GeomAbs_Cylinder) allCylinders = false;
                if (!bilinear && excess <= largestExcess) continue;
                std::ostringstream message;
                message << "再読込した立体 " << index + 1 << " の面 " << faceIndex << "、辺 " << edgeIndex
                    << std::fixed << std::setprecision(10)
                    << "\n同じパラメータでの偏差 " << check.MaxDistance()
                    << " mm\n辺の許容差 " << tolerance << " mm";
                if (excess < 1.e-10)
                    message << "\n超過量 " << std::scientific << std::setprecision(3) << excess << " mm";
                message << "\n元の図面で切断位置や面の継ぎ目を確認してください。";
                if (bilinear)
                    return base::MakeError("EXP-P003",
                        "STEP再読込後に辺と面が一致しないため、保存しませんでした。", message.str());
                largestExcess = excess;
                warning = base::MakeWarning("EXP-W003",
                    "STEPの辺と面にずれがあります。工作には使わず、診断を確認してください。", message.str());
            }
        }
        if (!measured)
            return base::MakeError("EXP-P003", "STEPの厳密検査に失敗したため保存しませんでした。",
                "再読込した立体 " + std::to_string(index + 1) + " の境界を確認してください。");
    }
    if (cylinderOnly) *cylinderOnly = warning.has_value() && allCylinders;
    return warning;
}

bool VerifyStepBoundaryEdges(STEPControl_Reader& reader, const TopoDS_Shape& imported,
    const StepSourceEdges& original)
{
    const auto solid = UnwrapSingleSolid(imported);
    if (solid.ShapeType() != TopAbs_SOLID) return false;
    const auto matched = MatchStepEdges(reader, solid, original);
    if (!matched) return false;
    for (const auto& [edge, captured] : matched->edges) {
        const auto budget = std::min(kMaxRecoveryToleranceMm, captured->toleranceMm);
        if (BRep_Tool::Tolerance(edge) > captured->toleranceMm + Precision::Confusion()
            || !StepEdgeDistanceBound(captured->locatedEdge, edge, budget)) return false;
    }
    return true;
}

std::optional<double> MeasureNativeOffsetSeamGap(const TopoDS_Shape& solid)
{
    double largest = 0.;
    for (TopExp_Explorer faces(solid, TopAbs_FACE); faces.More(); faces.Next()) {
        try {
            const auto face = TopoDS::Face(faces.Current().Oriented(TopAbs_FORWARD));
            const auto offset = occ::down_cast<Geom_OffsetSurface>(BRep_Tool::Surface(face));
            if (offset.IsNull()) continue;
            const auto basis = occ::down_cast<Geom_BSplineSurface>(offset->BasisSurface());
            if (basis.IsNull() || basis->Continuity() != GeomAbs_C0
                || basis->IsUPeriodic() || basis->IsVPeriodic()) continue;
            double u0, u1, v0, v1, tu0, tu1, tv0, tv1;
            basis->Bounds(u0, u1, v0, v1);
            BRepTools::UVBounds(face, tu0, tu1, tv0, tv1);
            for (const bool alongU : {true, false}) {
                const int first = alongU ? basis->FirstUKnotIndex() : basis->FirstVKnotIndex();
                const int last = alongU ? basis->LastUKnotIndex() : basis->LastVKnotIndex();
                const int degree = alongU ? basis->UDegree() : basis->VDegree();
                const auto knot = [&](int index) { return alongU ? basis->UKnot(index) : basis->VKnot(index); };
                const auto point = [&](double across, double at) {
                    return alongU ? gp_Pnt2d(at, across) : gp_Pnt2d(across, at);
                };
                const double low = alongU ? std::max(v0, tv0) : std::max(u0, tu0);
                const double high = alongU ? std::min(v1, tv1) : std::min(u1, tu1);
                if (!(high > low)) continue;
                for (int i = first + 1; i < last; ++i) {
                    const int multiplicity = alongU ? basis->UMultiplicity(i) : basis->VMultiplicity(i);
                    const double at = knot(i);
                    if (multiplicity < degree
                        || !(at > (alongU ? tu0 : tv0) && at < (alongU ? tu1 : tv1))) continue;
                    const double previous = knot(i - 1), next = knot(i + 1);
                    const double inset = .001 * std::min(at - previous, next - at);
                    if (inset <= Precision::PConfusion()) continue;
                    const auto left = occ::down_cast<Geom_BSplineSurface>(basis->Copy());
                    const auto right = occ::down_cast<Geom_BSplineSurface>(basis->Copy());
                    if (alongU) {
                        left->Segment(previous, at, v0, v1);
                        right->Segment(at, next, v0, v1);
                    } else {
                        left->Segment(u0, u1, previous, at);
                        right->Segment(u0, u1, at, next);
                    }
                    const Geom_OffsetSurface before(left, offset->Offset());
                    const Geom_OffsetSurface after(right, offset->Offset());
                    for (const double fraction : {.1, .3, .5, .7, .9}) {
                        const double across = std::lerp(low, high, fraction);
                        if (BRepClass_FaceClassifier(face, point(across, at - inset), Precision::PConfusion()).State() != TopAbs_IN
                            || BRepClass_FaceClassifier(face, point(across, at + inset), Precision::PConfusion()).State() != TopAbs_IN)
                            continue;
                        const auto uv = point(across, at);
                        const double gap = before.Value(uv.X(), uv.Y()).Distance(after.Value(uv.X(), uv.Y()));
                        if (std::isfinite(gap)) largest = std::max(largest, gap);
                    }
                }
            }
        } catch (const Standard_Failure&) {
            // This optional diagnostic cannot replace the primary export error.
        }
    }
    if (largest > kMaxRecoveryToleranceMm) return largest;
    return std::nullopt;
}

std::optional<double> MeasureCertifiedStepVolume(STEPControl_Reader& reader,
    const TopoDS_Shape& imported, const StepSourceEdges& original, std::set<int>& remeasuredGroups)
{
    if (original.empty()) return std::nullopt;
    const auto solid = UnwrapSingleSolid(imported);
    if (solid.ShapeType() != TopAbs_SOLID || !BRepCheck_Analyzer(solid).IsValid()) return std::nullopt;
    const auto matched = MatchStepEdges(reader, solid, original);
    if (!matched || remeasuredGroups.contains(matched->sourceGroup)) return std::nullopt;
    BRepBuilderAPI_Copy analysis(solid, true, false);
    BRep_Builder builder;
    for (const auto& [edge, captured] : matched->edges) {
        const auto budget = std::min(kMaxRecoveryToleranceMm, captured->toleranceMm);
        if (BRep_Tool::Tolerance(edge) > budget || !StepEdgeDistanceBound(captured->locatedEdge, edge, budget))
            return std::nullopt;
        const auto copied = analysis.ModifiedShape(edge);
        if (copied.IsNull() || copied.ShapeType() != TopAbs_EDGE) return std::nullopt;
        builder.UpdateEdge(TopoDS::Edge(copied), budget);
    }
    GProp_GProps properties;
    if (!MeasureClosedStepTrimVolume(analysis.Shape(), properties, kMaxRecoveryToleranceMm) ||
        !(properties.Mass() > 0.))
        return std::nullopt;
    remeasuredGroups.insert(matched->sourceGroup);
    return properties.Mass();
}

}
#endif
