#include "kachakacha/base/TestHarness.h"
#include "kachakacha/kernel/OcctContactStop.h"
#include "kachakacha/kernel/OcctContactStopDetail.h"
#include "kachakacha/kernel/OcctCorrectedThicken.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctOutput.h"
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctSolidExport.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepLib.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRep_Builder.hxx>
#include <GCE2d_MakeSegment.hxx>
#include <GeomConvert.hxx>
#include <Geom_BezierSurface.hxx>
#include <Geom_BSplineSurface.hxx>
#include <NCollection_Array2.hxx>
#include <NCollection_IndexedMap.hxx>
#include <TopExp.hxx>
#include <TopoDS_Compound.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <gp_Dir.hxx>
#include <gp_Pln.hxx>
#include <gp_Pnt.hxx>
#include <gp_Pnt2d.hxx>
#include <gp_Vec.hxx>

#include <algorithm>

namespace {
using namespace kachakacha::v2;
using modeling::KernelShapeHandle;
using test::Require;

template<class T>
std::string FailureText(const base::Result<T>& result)
{
    return result.HasValue() ? std::string{} : result.FirstMessageJa();
}

KACHA_V2_TEST(kernel_contact_stop_matrix, SelectedCurvedEntranceStopsOnlyItsTrimmedStartingArea)
{
    NCollection_Array2<gp_Pnt> poles(1,3,1,3);
    for (int u=0;u<3;++u) for (int v=0;v<3;++v)
        poles.SetValue(u+1,v+1,gp_Pnt(5*u,5*v,.025*(u==2)+.020*(v==2)+.012*(u==2&&v==2)));
    const occ::handle<Geom_BezierSurface> bezier = new Geom_BezierSurface(poles);
    const auto support = GeomConvert::SurfaceToBSplineSurface(bezier);
    const auto face = BRepBuilderAPI_MakeFace(support, 0, 1, 0, 1, 1e-7).Face();
    const kernel::detail::ShapeGuard source{kernel::StoreShape(face)};
    const geometry::GeometryTolerance tolerance;
    using fabrication::ThicknessPlacement;
    const auto materialAt = [&](const kernel::ContactThicknessBuild& build, double u, double depth) {
        const auto point = support->Value(u,.5).Translated(gp_Vec(0,0,depth));
        return std::any_of(build.parts.begin(), build.parts.end(), [&](const auto& part) {
            TopoDS_Shape solid;
            Require(kernel::LookupShape(part.handle,solid), "closed result is registered");
            return BRepClass3d_SolidClassifier(solid,point,1e-7).State() == TopAbs_IN;
        });
    };
    for (const bool withHole : {false,true}) {
        BRepBuilderAPI_MakeFace cap(support, 0, .4, 0, 1, 1e-7);
        if (withHole) {
            const gp_Pnt2d corners[]{{.13,.35},{.13,.65},{.27,.65},{.27,.35}};
            BRepBuilderAPI_MakeWire hole;
            for (std::size_t i=0;i<4;++i)
                hole.Add(BRepBuilderAPI_MakeEdge(
                    GCE2d_MakeSegment(corners[i],corners[(i+1)%4]).Value(),support).Edge());
            Require(hole.IsDone() && BRepLib::BuildCurves3d(hole.Wire()), "hole has closed trim curves");
            cap.Add(hole.Wire());
        }
        BRepPrimAPI_MakePrism prism(cap.Face(), gp_Vec(0,0,.3));
        Require(prism.IsDone() && BRepCheck_Analyzer(prism.Shape()).IsValid(), "obstacle is a closed solid");
        const kernel::detail::ShapeGuard stop{kernel::StoreShape(prism.Shape())};
        NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> faces;
        TopExp::MapShapes(prism.Shape(),TopAbs_FACE,faces);
        const int entrance=faces.FindIndex(prism.FirstShape()), rear=faces.FindIndex(prism.LastShape());
        Require(entrance > 0 && rear > 0 && rear != entrance, "the two cap faces can be selected independently");
        const std::vector<kernel::ContactStopTarget> targets{{stop.handle,static_cast<std::size_t>(entrance-1)}};
        const auto outside = kernel::ThickenPartsUntilContact(source.handle,.2,ThicknessPlacement::Outside,
            targets,tolerance,false);
        Require(outside.HasValue(), FailureText(outside));
        Require(outside.Value().parts.size() == (withHole ? 2 : 1), "only the uncovered areas produce parts");
        for (const double depth : {.05,.17}) {
            Require(!materialAt(outside.Value(),.08,depth), "the covered area stops at the start");
            Require(materialAt(outside.Value(),.2,depth) == withHole, "the opening in the stop admits material");
            Require(materialAt(outside.Value(),.7,depth), "the uncovered part retains the entire thickness");
        }
        std::vector<KernelShapeHandle> parts;
        for (const auto& part : outside.Value().parts) parts.push_back(part.handle);
        Require(kernel::BuildStepForSelection(parts,1e-6).HasValue(), "remaining material exports to STEP");
        Require(kernel::BuildBinaryStlForSelection(parts,.02).HasValue(), "remaining material exports to closed STL");
        for (const auto handle : parts) kernel::ReleaseShape(handle);
        if (withHole) continue;

        const auto centered = kernel::ThickenPartsUntilContact(source.handle,.2,ThicknessPlacement::Centered,
            targets,tolerance,false);
        Require(centered.HasValue(), FailureText(centered));
        Require(centered.Value().parts.size() == 1, "the unblocked half joins the remaining material");
        Require(!materialAt(centered.Value(),.2,.05) && materialAt(centered.Value(),.2,-.05)
            && materialAt(centered.Value(),.7,.05), "the entrance only stops growth toward the selected face");
        for (const auto& part : centered.Value().parts) kernel::ReleaseShape(part.handle);
        const auto rearOnly = kernel::ThickenPartsUntilContact(source.handle,.2,ThicknessPlacement::Outside,
            {{stop.handle,static_cast<std::size_t>(rear-1)}}, tolerance, false);
        Require(rearOnly.HasValue(), FailureText(rearOnly));
        Require(materialAt(rearOnly.Value(),.2,.17), "choosing the distant face does not apply the entrance");
        for (const auto& part : rearOnly.Value().parts) kernel::ReleaseShape(part.handle);
        const auto later = BRepBuilderAPI_MakeFace(gp_Pln(gp_Pnt(0,0,.12),gp_Dir(0,0,1)), -1,11,-1,11).Face();
        const kernel::detail::ShapeGuard plane{kernel::StoreShape(later)};
        auto both = targets;
        both.push_back({plane.handle,{}});
        for (int order=0;order<2;++order) {
            const auto multiple = kernel::ThickenPartsUntilContact(source.handle,.2,ThicknessPlacement::Outside,
                both,tolerance,false);
            Require(multiple.HasValue(), FailureText(multiple));
            Require(!materialAt(multiple.Value(),.2,.05)
                && materialAt(multiple.Value(),.7,.05) && !materialAt(multiple.Value(),.7,.17),
                "the coincident face and later stop limit their respective areas in either order");
            for (const auto& part : multiple.Value().parts) kernel::ReleaseShape(part.handle);
            std::reverse(both.begin(),both.end());
        }
    }
}

KACHA_V2_TEST(kernel_contact_stop_matrix, FittedStopAfterPartialStartKeepsTheFirstBoundary)
{
    NCollection_Array2<gp_Pnt> poles(1,3,1,3);
    for (int u = 0; u < 3; ++u) for (int v = 0; v < 3; ++v)
        poles.SetValue(u+1, v+1, gp_Pnt(5*u, 5*v, .008*(u == 2)+.015*(v == 2)));
    const occ::handle<Geom_BezierSurface> bezier = new Geom_BezierSurface(poles);
    const auto support = GeomConvert::SurfaceToBSplineSurface(bezier);
    const auto original = BRepBuilderAPI_MakeFace(support, 0., 1., 0., 1., 1e-7).Face();
    const auto remaining = BRepBuilderAPI_MakeFace(support, .4, 1., 0., 1., 1e-7).Face();
    const auto opposite = occ::handle<Geom_BSplineSurface>::DownCast(support->Translated(gp_Vec(0,0,.24)));
    const kernel::detail::CorrectedFitBoundary fit{original,opposite};
    const auto stock = kernel::detail::BuildFittedStartWall(fit, original, remaining, 1e-6);
    Require(stock.has_value(), "the remaining footprint has a closed fitted thickness");

    const auto slab = BRepPrimAPI_MakeBox(gp_Pnt(5,-1,.14), gp_Pnt(11,11,.16)).Solid();
    BRep_Builder builder;
    TopoDS_Compound wrapped;
    builder.MakeCompound(wrapped);
    builder.Add(wrapped,slab);
    const kernel::detail::ShapeGuard whole{kernel::StoreShape(wrapped)};
    const auto patch = BRepBuilderAPI_MakeFace(gp_Pln(gp_Pnt(0,0,.09),gp_Dir(0,0,1)), 4.9,6.7,3.,7.).Face();
    const kernel::detail::ShapeGuard finite{kernel::StoreShape(patch)};
    std::vector<kernel::ContactStopTarget> targets{{whole.handle,{}}, {finite.handle,{}}};
    for (int order = 0; order < 2; ++order) {
        std::string report;
        const auto stopped = kernel::detail::TryFittedContactAfterPartialStart(*stock, remaining, fit, targets, 1e-6, report);
        Require(stopped.has_value() && stopped->changed, "both stops cut the fitted thickness");
        const auto parts = kernel::detail::ContactPieces(stopped->shape,true);
        Require(parts.size() == 1, "the remainder is one closed part");
        BRepClass3d_SolidClassifier part(parts.front());
        const auto verify = [&](double x, double depth, TopAbs_State expected) {
            part.Perform(gp_Pnt(x,5,depth),1e-7);
            Require(part.State() == expected, "material only reaches the first contact along its fitted path");
        };
        verify(2.,.05,TopAbs_OUT);
        verify(4.5,.2,TopAbs_IN);
        verify(6.,.05,TopAbs_IN);
        verify(6.,.11,TopAbs_OUT);
        verify(8.,.12,TopAbs_IN);
        verify(8.,.19,TopAbs_OUT);
        Require(!kernel::detail::OverlapsSolid(parts.front(), slab, 1e-6), "automatic solid stops leave no overlap");
        std::reverse(targets.begin(),targets.end());
    }
}

} // namespace
#endif
