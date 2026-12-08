#include "kachakacha/kernel/OcctFittedContactPaths.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctContactStopDetail.h"

#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Splitter.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepLib.hxx>
#include <BRepTools.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <Geom2dAPI_Interpolate.hxx>
#include <Geom2d_BSplineCurve.hxx>
#include <Geom_Plane.hxx>
#include <NCollection_HArray1.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <gp_Cone.hxx>
#include <gp_Pln.hxx>

#include <cmath>
#include <numeric>

namespace kachakacha::v2::kernel::detail {
namespace {

// Build the same trimmed domain on a different support, preserving its
// p-curves and sharing vertices between the recreated edges.
std::optional<TopoDS_Face> CopyTrimDomain(const TopoDS_Face& input, const occ::handle<Geom_Surface>& target)
{
    const auto face = TopoDS::Face(input.Oriented(TopAbs_FORWARD));
    const auto support = BRep_Tool::Surface(face);
    const auto outer = BRepTools::OuterWire(face);
    NCollection_IndexedMap<TopoDS_Shape,TopTools_ShapeMapHasher> originals;
    std::vector<TopoDS_Vertex> vertices;
    const auto mapVertex = [&](const TopoDS_Vertex& old, const gp_Pnt2d& uv) -> TopoDS_Vertex {
        if (old.IsNull() || support->Value(uv.X(),uv.Y()).Distance(BRep_Tool::Pnt(old))
                            > BRep_Tool::Tolerance(old)+1e-7) return {};
        const auto point = target->Value(uv.X(),uv.Y());
        if (const auto index = originals.FindIndex(old)) {
            const auto& vertex = vertices[index-1];
            const double gap = point.Distance(BRep_Tool::Pnt(vertex));
            if (gap > BRep_Tool::Tolerance(vertex)) BRep_Builder{}.UpdateVertex(vertex,gap+1e-9);
            return vertex;
        }
        const auto vertex = BRepBuilderAPI_MakeVertex(point).Vertex();
        originals.Add(old);
        vertices.push_back(vertex);
        return vertex;
    };
    std::vector<TopoDS_Wire> loops;
    for (TopExp_Explorer it(face,TopAbs_WIRE); it.More(); it.Next()) {
        const auto wire = TopoDS::Wire(it.Current());
        BRepBuilderAPI_MakeWire projected;
        int count=0, expected=0;
        for (TopExp_Explorer edges(wire,TopAbs_EDGE); edges.More(); edges.Next()) ++expected;
        for (BRepTools_WireExplorer edges(wire,face); edges.More(); edges.Next()) {
            const auto edge = TopoDS::Edge(edges.Current().Oriented(TopAbs_FORWARD));
            double first, last;
            const auto curve = BRep_Tool::CurveOnSurface(edge,face,first,last);
            if (curve.IsNull() || !(first<last)) return {};
            const auto a = mapVertex(TopExp::FirstVertex(edge),curve->Value(first));
            const auto b = mapVertex(TopExp::LastVertex(edge),curve->Value(last));
            if (a.IsNull() || b.IsNull()) return {};
            BRepBuilderAPI_MakeEdge copy(curve,target,a,b,first,last);
            if (!copy.IsDone() || !BRepLib::BuildCurve3d(copy.Edge(),1e-8)) return {};
            projected.Add(TopoDS::Edge(copy.Edge().Oriented(edges.Current().Orientation())));
            if (!projected.IsDone()) return {};
            ++count;
        }
        if (count == 0 || count != expected) return {};
        if (wire.IsSame(outer)) loops.insert(loops.begin(),projected.Wire());
        else loops.push_back(projected.Wire());
    }
    if (loops.empty()) return {};
    BRepBuilderAPI_MakeFace result(target,loops.front(),true);
    for (std::size_t i=1;i<loops.size();++i) result.Add(loops[i]);
    if (!result.IsDone() || !BRepCheck_Analyzer(result.Face()).IsValid()) return {};
    return result.Face();
}

struct ConeSilhouette {
    const FittedContactPaths& paths;
    std::array<double, 4> projectionRange;
    occ::handle<Geom_Surface> surface;
    gp_Cone cone;
    double firstAngle, lastAngle;

    std::optional<double> Crossing(double axial) const;
};

std::optional<double> ConeSilhouette::Crossing(double axial) const
{
    const auto derivative = [&](double angle) -> std::optional<double> {
        const auto point = surface->Value(angle,axial);
        const auto position = paths.Invert(point, projectionRange);
        if (!position) return {};
        const gp_Vec axis(cone.Axis().Direction()), radial(cone.Location(), point);
        const gp_Vec advance(paths.At({position->u,position->v,0.}), paths.At({position->u,position->v,1.}));
        const double z = radial.Dot(axis), dz = advance.Dot(axis), slope = std::tan(cone.SemiAngle());
        return (radial-axis*z).Dot(advance-axis*dz) - (cone.RefRadius()+z*slope)*slope*dz;
    };
    std::optional<double> previousValue, result;
    double previousAngle=0.;
    constexpr int stations = 56;
    for (int i=0;i<=stations;++i) {
        const auto angle = std::lerp(firstAngle,lastAngle,double(i)/stations);
        const auto value = derivative(angle);
        if (previousValue && value && std::signbit(*previousValue)!=std::signbit(*value)) {
            if (result) return {};
            double a=previousAngle,b=angle;
            for (int step=0;step<39;++step) {
                const auto middle = std::midpoint(a,b);
                const auto middleValue = derivative(middle);
                if (!middleValue) return {};
                if (std::signbit(*middleValue)==std::signbit(*previousValue)) a=middle;
                else b=middle;
            }
            result=std::midpoint(a,b);
        }
        previousValue=value;
        previousAngle=angle;
    }
    return result;
}

std::optional<std::pair<double,double>> FindSpan(const ConeSilhouette& section, const TopoDS_Face& patch,
                                                double minV, double maxV)
{
    std::vector<double> axial;
    std::optional<std::size_t> first, last;
    const auto padding = (maxV-minV)*.04;
    constexpr int stations=80;
    for (int i=0;i<=stations;++i) {
        const auto v = std::lerp(minV-padding,maxV+padding,double(i)/stations);
        const auto u = section.Crossing(v);
        if (!u) continue;
        const auto inside = BRepClass_FaceClassifier(patch,gp_Pnt2d(*u,v),1e-8).State();
        if (inside==TopAbs_IN || inside==TopAbs_ON) {
            if (!first) first=axial.size();
            last=axial.size();
        }
        axial.push_back(v);
    }
    if (!first || *first==0 || *last+1>=axial.size()) return {};
    return std::pair{axial[*first-1],axial[*last+1]};
}

occ::handle<Geom2d_BSplineCurve> FitDivider(const ConeSilhouette& section, double lower, double upper,
                                          double tolerance)
{
    constexpr int stations=81;
    auto points = new NCollection_HArray1<gp_Pnt2d>(1,stations);
    auto parameters = new NCollection_HArray1<double>(1,stations);
    for (int i=1;i<=stations;++i) {
        const double v = std::lerp(lower,upper,(i-1.)/(stations-1));
        const auto u = section.Crossing(v);
        if (!u) return {};
        points->SetValue(i,gp_Pnt2d(*u,v));
        parameters->SetValue(i,v);
    }
    Geom2dAPI_Interpolate trace(points,parameters,false,1e-12);
    trace.Perform();
    if (!trace.IsDone()) return {};
    const auto divider = trace.Curve();
    for (int i=1;i<stations;++i) {
        const double v=std::midpoint(parameters->Value(i),parameters->Value(i+1));
        const auto u=section.Crossing(v);
        if (!u || section.surface->Value(*u,v).Distance(section.surface->Value(divider->Value(v).X(),v))
                  > tolerance*.1) return {};
    }
    return divider;
}
} // namespace

std::vector<TopoDS_Face> SplitFittedConeContact(const TopoDS_Face& patch, const FittedContactPaths& paths,
                                                double tolerance)
{
    const auto face = TopoDS::Face(patch.Oriented(TopAbs_FORWARD));
    const BRepAdaptor_Surface guide(face);
    if (guide.GetType()!=GeomAbs_Cone) return {};
    double u0,u1,v0,v1;
    BRepTools::UVBounds(face,u0,u1,v0,v1);
    const double margin = (u1-u0)*.12;
    ConeSilhouette section{paths, paths.bounds, BRep_Tool::Surface(face), guide.Cone(),u0-margin,u1+margin};
    for (const int axis : {0,2}) {
        const double padding = (paths.bounds[axis+1]-paths.bounds[axis])*.08;
        section.projectionRange[axis]-=padding;
        section.projectionRange[axis+1]+=padding;
    }
    const auto span=FindSpan(section,face,v0,v1);
    if (!span) return {};
    const auto divider=FitDivider(section,span->first,span->second,tolerance);
    if (divider.IsNull()) return {};
    const occ::handle<Geom_Plane> chart=new Geom_Plane(gp_Pln(gp_Pnt(0,0,0),gp_Dir(0,0,1)));
    const auto flat=CopyTrimDomain(face,chart);
    if (!flat) return {};
    BRepBuilderAPI_MakeEdge edge(divider,chart,span->first,span->second);
    if (!edge.IsDone() || !BRepLib::BuildCurve3d(edge.Edge(),1e-9)) return {};
    BRepAlgoAPI_Splitter split;
    if (!Perform(split,*flat,edge.Edge()) || split.HasWarnings()) return {};
    std::vector<TopoDS_Face> pieces;
    for (TopExp_Explorer it(split.Shape(),TopAbs_FACE); it.More(); it.Next()) {
        const auto curved=CopyTrimDomain(TopoDS::Face(it.Current()),section.surface);
        if (!curved) return {};
        pieces.push_back(*curved);
    }
    return pieces;
}
} // namespace kachakacha::v2::kernel::detail
#endif
