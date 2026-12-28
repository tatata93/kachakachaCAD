#include "kachakacha/base/TestHarness.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctSolidExport.h"
#include "kachakacha/kernel/OcctStepRoundTrip.h"
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_NurbsConvert.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepGProp.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <GProp_GProps.hxx>
#include <Geom2d_BSplineCurve.hxx>
#include <Geom2d_Curve.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Geom_CylindricalSurface.hxx>
#include <Geom_Line.hxx>
#include <IFSelect_ReturnStatus.hxx>
#include <NCollection_Array1.hxx>
#include <STEPControl_Reader.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Solid.hxx>
#include <gp_Ax2.hxx>
#include <gp_Dir.hxx>
#include <gp_Pnt.hxx>
#include <gp_Pnt2d.hxx>
#include <sstream>
#include <string>

using kachakacha::v2::test::Require;
using kachakacha::v2::test::RequireEqual;
using kachakacha::v2::test::RequireNear;

namespace {
void ShiftTrimSpeed(const TopoDS_Edge& edge, const TopoDS_Face& face, int i)
{
    double a, b;
    const auto uv = BRep_Tool::CurveOnSurface(edge, face, a, b);
    const double t = a + (b-a)*(.36937+i*.0003), width = (b-a)*.0009;
    NCollection_Array1<double> knots(1, 5);
    knots(1)=a; knots(2)=t-width; knots(3)=t; knots(4)=t+width; knots(5)=b;
    NCollection_Array1<gp_Pnt2d> poles(1, 5);
    NCollection_Array1<int> multiplicities(1, 5);
    for (int k = 1; k <= 5; ++k) {
        poles(k) = uv->Value(knots(k) + (k == 3 ? 1.e-4 : 0.));
        multiplicities(k) = (k == 1 || k == 5) ? 2 : 1;
    }
    const occ::handle<Geom2d_Curve> shifted = new Geom2d_BSplineCurve(poles, knots, multiplicities, 1);
    BRep_Builder builder;
    builder.UpdateEdge(edge, shifted, face, BRep_Tool::Tolerance(edge));
    builder.Range(edge, face, a, b);
}

TopoDS_Shape CylinderTrimExcursion(int i)
{
    // Offset the sector from the box, so each batch has disjoint solids.
    const auto cylinder = BRepPrimAPI_MakeCylinder(gp_Ax2(gp_Pnt(20.,0.,0.),gp_Dir(0.,0.,1.)),
        5.+i*.02, 6.+i*.03, 1.+i*.04).Shape();
    auto shape = BRepBuilderAPI_NurbsConvert(cylinder, true).Shape();
    for (TopExp_Explorer faces(shape, TopAbs_FACE); faces.More(); faces.Next()) {
        const auto face = TopoDS::Face(faces.Current());
        const auto surface = occ::down_cast<Geom_BSplineSurface>(BRep_Tool::Surface(face));
        if (surface.IsNull() || surface->UDegree()!=2) continue;
        int skip = i%2;
        for (TopExp_Explorer edges(face, TopAbs_EDGE); edges.More(); edges.Next()) {
            const auto edge = TopoDS::Edge(edges.Current());
            double a, b;
            const auto curve = occ::down_cast<Geom_BSplineCurve>(BRep_Tool::Curve(edge, a, b));
            if (curve.IsNull() || curve->Degree()!=1 || skip--!=0) continue;
            ShiftTrimSpeed(edge, face, i);
            return shape;
        }
    }
    return {};
}
} // namespace

KACHA_V2_TEST(kernel_export, step_realigns_only_a_valid_native_trim_on_an_export_copy)
{
    namespace kernel = kachakacha::v2::kernel;
    for (int i = 0; i < 24; ++i) {
        const double width = 2. + .01 * i;
        auto shape = BRepBuilderAPI_NurbsConvert(BRepPrimAPI_MakeBox(width, 3.1, 4.2).Shape(), true).Shape();
        TopExp_Explorer faces(shape, TopAbs_FACE);
        for (int n = 0; n < i % 6; ++n) faces.Next();
        const auto face = TopoDS::Face(faces.Current());
        TopExp_Explorer edges(face, TopAbs_EDGE);
        for (int n = 0; n < i / 6; ++n) edges.Next();
        const auto edge = TopoDS::Edge(edges.Current());
        // The input allows this narrow variation in parameter speed. STEP
        // recomputes tolerances, so its original transfer loses validity.
        BRep_Builder builder;
        builder.UpdateEdge(edge, .0006);
        for (TopExp_Explorer v(edge, TopAbs_VERTEX); v.More(); v.Next())
            builder.UpdateVertex(TopoDS::Vertex(v.Current()), .0006);
        ShiftTrimSpeed(edge, face, i);
        Require(BRepCheck_Analyzer(shape, true, true, true).IsValid(), "strict native check before export");
        const auto handle = kernel::StoreShape(shape);
        const auto before = kernel::CaptureOutputShape(handle);
        const auto exported = kernel::OutputStep({handle});
        Require(exported.HasValue() && exported.Diagnostics().empty(), "valid trim survives transfer");
        STEPControl_Reader reader;
        std::istringstream in(exported.Value());
        Require(reader.ReadStream("trim.step", in) == IFSelect_RetDone && reader.TransferRoots(),
            "read back the actual delivered bytes");
        const auto restored = reader.OneShape();
        Require(BRepCheck_Analyzer(restored, true, true, true).IsValid(), "strict STEP shape");
        GProp_GProps mass;
        BRepGProp::VolumeProperties(restored, mass);
        RequireNear(mass.Mass(), width * 3.1 * 4.2, 1.e-7, "original volume retained");
        const auto again = kernel::OutputStep({handle});
        Require(again.HasValue() && again.Diagnostics().empty() && again.Value() == exported.Value(),
            "cache contains only verified output");
        const auto after = kernel::CaptureOutputShape(handle);
        Require(before.HasValue() && after.HasValue() && before.Value() == after.Value(), "unchanged input");
        kernel::ReleaseShape(handle);
    }
}

KACHA_V2_TEST(kernel_export, cylindrical_spline_trim_preserves_volume_and_native_shape)
{
    namespace kernel = kachakacha::v2::kernel;
    for (int i = 0; i < 24; ++i) {
        const double radius = 2.1 + .07*i, height = 1.2 + .03*i, angle = 1.4 + .08*i;
        const gp_Ax2 axis(gp_Pnt(i*.2, -i*.3, .5), gp_Dir(i%3, 1, (i%2) ? 1 : -1));
        auto shape = BRepPrimAPI_MakeCylinder(axis, radius, height, angle).Solid();
        bool changed = false;
        for (TopExp_Explorer f(shape, TopAbs_FACE); f.More() && !changed; f.Next()) {
            const auto face = TopoDS::Face(f.Current());
            if (occ::down_cast<Geom_CylindricalSurface>(BRep_Tool::Surface(face)).IsNull()) continue;
            int skip = i%2;
            for (TopExp_Explorer e(face, TopAbs_EDGE); e.More(); e.Next()) {
                const auto edge = TopoDS::Edge(e.Current());
                double a, b;
                const auto line = occ::down_cast<Geom_Line>(BRep_Tool::Curve(edge, a, b));
                if (line.IsNull() || skip-- != 0) continue;
                // An exact straight B-spline at the boundary of a cylinder.
                // Only its pcurve has a narrow change in parameter speed.
                NCollection_Array1<gp_Pnt> poles(1,4);
                for (int j = 0; j <= 3; ++j) poles(j+1) = line->Value(a + (b-a)*j/3.);
                NCollection_Array1<double> knots(1,2);
                knots(1) = a; knots(2) = b;
                NCollection_Array1<int> mult(1,2);
                mult.Init(4);
                BRep_Builder builder;
                builder.UpdateEdge(edge, new Geom_BSplineCurve(poles, knots, mult, 3), .0006);
                builder.Range(edge, a, b);
                for (TopExp_Explorer v(edge, TopAbs_VERTEX); v.More(); v.Next())
                    builder.UpdateVertex(TopoDS::Vertex(v.Current()), .0006);
                ShiftTrimSpeed(edge, face, i);
                changed = true;
                break;
            }
        }
        Require(changed && BRepCheck_Analyzer(shape, true, true, true).IsValid(), "strict native cylinder");
        const auto handle = kernel::StoreShape(shape);
        const auto before = kernel::CaptureOutputShape(handle);
        const auto exported = kernel::OutputStep({handle});
        Require(exported.HasValue() && exported.Diagnostics().empty(), "valid cylinder trim survives STEP");
        STEPControl_Reader reader;
        std::istringstream input(exported.Value());
        Require(reader.ReadStream("cylinder.step", input) == IFSelect_RetDone && reader.TransferRoots(),
            "read actual cylinder bytes");
        const auto restored = reader.OneShape();
        Require(BRepCheck_Analyzer(restored, true, true, true).IsValid(), "strict cylinder after transfer");
        GProp_GProps mass;
        BRepGProp::VolumeProperties(restored, mass);
        RequireNear(mass.Mass(), angle*.5*radius*radius*height, 1.e-7, "cylinder volume");
        const auto again = kernel::OutputStep({handle});
        Require(again.HasValue() && again.Diagnostics().empty() && again.Value() == exported.Value(),
            "cached transfer preserves checked contents");
        Require(before.HasValue() && before.Value() == kernel::CaptureOutputShape(handle).Value(),
            "native cylinder unchanged");
        kernel::ReleaseShape(handle);
    }
}

KACHA_V2_TEST(kernel_export, step_rejects_a_local_parameter_excursion_after_readback)
{
    namespace kernel = kachakacha::v2::kernel;
    const auto verifyReference = [](const std::string& bytes, int count) {
        const std::string marker = "REFERENCE ONLY - DO NOT MANUFACTURE (EXP-W003)";
        const auto first = bytes.find(marker);
        Require(first < bytes.find("ENDSEC;") && first > bytes.find("FILE_DESCRIPTION((")
            && bytes.find(marker, first + 1) == std::string::npos, "one reference warning in the STEP header");
        STEPControl_Reader reader;
        std::istringstream input(bytes);
        Require(reader.ReadStream("reference.step", input) == IFSelect_RetDone && reader.TransferRoots(),
            "a standalone marked STEP can be opened");
        int actual = 0;
        for (TopExp_Explorer e(reader.OneShape(), TopAbs_SOLID); e.More(); e.Next()) ++actual;
        Require(actual == count, "the warning covers the entire selection without dropping a solid");
    };
    // Exercise each of the 24 face/edge occurrences. The 3D edge, endpoints,
    // volume and locus of the pcurve stay fixed, only its speed changes.
    for (int i = 0; i < 24; ++i) {
        const auto box = BRepPrimAPI_MakeBox(5.+i*.02, 6.+i*.03, 7.+i*.04).Shape();
        const auto shape = BRepBuilderAPI_NurbsConvert(box, true).Shape();
        const auto good = kernel::StoreShape(shape);
        const auto baseline = kernel::OutputStep({good});
        Require(baseline.HasValue() && baseline.Diagnostics().empty(), "undisturbed spline box exports cleanly");
        Require(baseline.Value().find("EXP-W003") == std::string::npos, "a normal STEP stays unmarked");
        auto changed = BRepBuilderAPI_Copy(shape, true, false).Shape();
        TopExp_Explorer faces(changed, TopAbs_FACE);
        for (int n = 0; n < i%6; ++n) faces.Next();
        const auto face = TopoDS::Face(faces.Current());
        TopExp_Explorer edges(face, TopAbs_EDGE);
        for (int n = 0; n < i/6; ++n) edges.Next();
        const auto edge = TopoDS::Edge(edges.Current());
        ShiftTrimSpeed(edge, face, i);
        Require(BRepCheck_Analyzer(changed).IsValid(), "ordinary check misses the narrow excursion");
        const auto bad = kernel::StoreShape(changed);
        const auto before = kernel::CaptureOutputShape(bad);
        Require(before.HasValue(), "retain native shape for comparison");
        Require(kernel::detail::ProbeStepForRebuild({bad}, 1.e-6), "existing feature choice is reproducible");
        const auto refused = kernel::OutputStep({bad});
        Require(!refused.HasValue() && refused.FirstCode()=="EXP-P003"
            && refused.FirstDiagnostic().detailsJa.find("許容差")!=std::string::npos,
            "rebuild cache cannot bypass strict STEP trim validation");
        const auto selection = kernel::OutputStep({good, bad});
        Require(!selection.HasValue() && selection.FirstCode()=="EXP-P003",
            "one bad component blocks the entire output");

        // A higher-order trim is reference-only. Repetition and selection must
        // preserve the warning, without masking an error on another solid.
        const auto sector = CylinderTrimExcursion(i);
        Require(!sector.IsNull() && BRepCheck_Analyzer(sector).IsValid(), "ordinary sector check passes");
        const auto reference = kernel::StoreShape(sector);
        const auto raised = kernel::OutputStep({reference});
        const auto repeated = kernel::BuildStepForSelection({reference}, 1.e-6);
        Require(raised.HasValue() && raised.FirstCode()=="EXP-W003"
            && raised.FirstDetailsJa().find("許容差")!=std::string::npos
            && repeated.HasValue() && repeated.FirstCode()=="EXP-W003"
            && repeated.FirstDetailsJa()==raised.FirstDetailsJa(), "repeated export retains trim warning");
        verifyReference(raised.Value(), 1);
        verifyReference(repeated.Value().content, 1);
        const auto combined = i%2 ? kernel::OutputStep({reference, good}) : kernel::OutputStep({good, reference});
        Require(combined.HasValue() && combined.FirstCode()=="EXP-W003", "one warning marks a mixed selection");
        verifyReference(combined.Value(), 2);
        const auto mixed = i%2 ? kernel::OutputStep({reference, bad}) : kernel::OutputStep({bad, reference});
        Require(!mixed.HasValue() && mixed.FirstCode()=="EXP-P003", "a warning cannot hide a rejected trim");
        kernel::ReleaseShape(reference);
        RequireEqual(kernel::CaptureOutputShape(bad).Value(), before.Value(), "source remains unchanged");
        const auto clean = kernel::OutputStep({good});
        Require(clean.HasValue() && clean.Diagnostics().empty() && clean.Value().find("EXP-W003")==std::string::npos,
            "a failed or reference export does not poison a valid one");
        kernel::ReleaseShape(bad);
        kernel::ReleaseShape(good);
    }
}

#endif
