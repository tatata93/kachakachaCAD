#include "kachakacha/base/TestHarness.h"
#include "kachakacha/kernel/OcctContactStop.h"
#include "kachakacha/kernel/OcctGuideSurface.h"
#include "kachakacha/kernel/OcctOutput.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctShapeCache.h"
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepLib.hxx>
#include <GC_MakeSegment2d.hxx>
#include <Geom2d_TrimmedCurve.hxx>
#include <Geom_BSplineSurface.hxx>
#include <STEPControl_Reader.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Wire.hxx>
#include <gp_Pln.hxx>
#include <gp.hxx>
#include <TopoDS_Edge.hxx>

#include <algorithm>
#include <cmath>
#include <sstream>
#include <utility>
#include <vector>

namespace {
using namespace kachakacha::v2;
using test::Require;
using Side = domain::ThickenSideMethod;
using Place = fabrication::ThicknessPlacement;
using Patch = occ::handle<Geom_BSplineSurface>;
using Loop = std::vector<std::pair<double, double>>;
struct Profile {
    Loop outer;
    std::vector<Loop> holes;
};

Loop Rectangle(double x0, double y0, double x1, double y1)
{
    return {{x0,y0}, {x1,y0}, {x1,y1}, {x0,y1}};
}

const Profile profiles[] = {
    {Rectangle(0, 0, 1, 1), {}},
    {Rectangle(.08, .12, .92, .88), {}},
    {Rectangle(0, 0, 1, 1), {Rectangle(.37, .3, .62, .67)}},
    {Rectangle(0, 0, 1, 1), {Rectangle(.14, .27, .35, .71), Rectangle(.57, .27, .84, .71)}},
    {{{0,0}, {1,0}, {1,1}, {.58,1}, {.58,.62}, {.35,.62}, {.35,1}, {0,1}}, {}},
    {{{.03,.05}, {.96,.14}, {.96,.88}, {.03,.95}}, {Rectangle(.15,.32,.40,.70)}},
};

Patch MakePatch(bool reverse, bool flat = false)
{
    NCollection_Array2<gp_Pnt> poles(1, 5, 1, 2);
    NCollection_Array1<double> u(1, 5), v(1, 2);
    NCollection_Array1<int> a(1, 5), b(1, 2);
    constexpr double heights[]{0., .21, .58, .19, -.31};
    constexpr double widths[]{4., 4.4, 4.3, 4.1, 3.9};
    for (int i = 0; i < 5; ++i) {
        u(i + 1) = .25 * i;
        a(i + 1) = i == 0 || i == 4 ? 2 : 1;
        for (int j : {1, 2}) {
            const double width = flat ? 4. : widths[i];
            poles(reverse ? 5 - i : i + 1, j) =
                gp_Pnt(4. * i - 8., j == 1 ? -width : width, flat ? 0. : heights[i]);
        }
    }
    b.Init(2);
    v(1) = 0;
    v(2) = 1;
    return new Geom_BSplineSurface(poles, u, v, a, b, 1, 1);
}

TopoDS_Wire Wire(const Patch& surface, Loop loop, bool hole)
{
    if (hole) std::reverse(loop.begin(), loop.end());
    BRepBuilderAPI_MakeWire wire;
    for (std::size_t i = 0; i < loop.size(); ++i) {
        const auto [x,y] = loop[i];
        const auto [a,b] = loop[(i + 1) % loop.size()];
        std::vector<double> ends{0, 1};
        if (x != a) {
            for (double u : {.25, .5, .75}) {
                const double t = (u - x) / (a - x);
                if (t > 0 && t < 1) ends.push_back(t);
            }
        }
        std::sort(ends.begin(), ends.end());
        const auto at = [&](double t) { return gp_Pnt2d(x + t * (a - x), y + t * (b - y)); };
        for (std::size_t j = 1; j < ends.size(); ++j) {
            const GC_MakeSegment2d line(at(ends[j - 1]), at(ends[j]));
            const auto edge = BRepBuilderAPI_MakeEdge(line.Value(), surface).Edge();
            Require(BRepLib::BuildCurves3d(edge), "native edge");
            wire.Add(edge);
            Require(wire.IsDone(), "connected wire");
        }
    }
    return wire.Wire();
}

TopoDS_Face Source(const Patch& surface, const Profile& profile, bool reverse)
{
    BRepBuilderAPI_MakeFace builder(surface, Wire(surface, profile.outer, false), true);
    for (const auto& hole : profile.holes) builder.Add(Wire(surface, hole, true));
    Require(builder.IsDone(), "trimmed face");
    auto face = builder.Face();
    BRepLib::SameParameter(face, 1.e-7, true);
    if (reverse) face.Reverse();
    Require(BRepCheck_Analyzer(face).IsValid(), "valid input");
    return face;
}

bool Inside(const Loop& loop, double u, double v)
{
    bool inside = false;
    for (std::size_t i = 0; i < loop.size(); ++i) {
        const auto [x,y] = loop[i];
        const auto [a,b] = loop[(i + 1) % loop.size()];
        if ((y > v) != (b > v) && u < (a - x) * (v - y) / (b - y) + x) inside = !inside;
    }
    return inside;
}

void CheckCutouts(const TopoDS_Shape& shape, const Patch& patch, const Profile& profile, double offset)
{
    BRepClass3d_SolidClassifier state(shape);
    for (double u : {.018, .11, .17, .22, .28, .33, .38, .417, .48, .52, .61, .65, .72, .81, .89, .94, .982}) {
        for (double v : {.024, .18, .25, .39, .52, .59, .65, .78, .86, .977}) {
            bool material = Inside(profile.outer, u, v);
            for (const auto& hole : profile.holes) material = material && !Inside(hole, u, v);
            gp_Pnt point;
            gp_Vec du, dv;
            patch->D1(u, v, point, du, dv);
            state.Perform(point.Translated(du.Crossed(dv).Normalized() * offset), 1.e-6);
            Require(state.State() == (material ? TopAbs_IN : TopAbs_OUT), "material and finite openings");
        }
    }
}

KACHA_V2_TEST(ruled_band, both_windings_and_face_directions_preserve_openings)
{
    constexpr double depths[]{.3, .1, .3, .6, .3, 1.};
    for (std::size_t i = 0; i < std::size(profiles); ++i) {
        for (bool reverse : {false, true}) for (bool turn : {false, true}) {
            const auto patch = MakePatch(reverse);
            const auto input = kernel::StoreShape(Source(patch, profiles[i], turn));
            const auto before = kernel::CaptureOutputShape(input);
            const auto made = kernel::ThickenSurface(input, depths[i], Place::Inside, {}, false, Side::RuledV1);
            Require(made.HasValue(), "finite ruled part");
            const auto id = made.Value().handle;
            const double offset = (turn ? .5 : -.5) * depths[i];
            TopoDS_Shape shape;
            Require(kernel::LookupShape(id, shape), "result BRep");
            CheckCutouts(shape, patch, profiles[i], offset);
            int count = 0;
            for (TopExp_Explorer f(shape, TopAbs_FACE); f.More(); f.Next()) ++count;
            Require(count <= 30, "keep true folds, not tessellation seams");
            const auto step = kernel::OutputStep({id});
            Require(step.HasValue() && kernel::OutputStl({id}, .01).HasValue(), "closed STEP/STL");
            std::istringstream data(step.Value());
            STEPControl_Reader reader;
            Require(reader.ReadStream("band.step", data) == IFSelect_RetDone && reader.TransferRoots(),
                "STEP reread");
            CheckCutouts(reader.OneShape(), patch, profiles[i], offset);
            Require(before.HasValue() && kernel::CaptureOutputShape(input).Value() == before.Value(),
                "source BRep unchanged");
            kernel::ReleaseShape(id);
            kernel::ReleaseShape(input);
        }
    }
}

KACHA_V2_TEST(ruled_band, never_substitute_legacy_for_an_invalid_or_unavailable_method)
{
    const auto plane = kernel::StoreShape(BRepBuilderAPI_MakeFace(gp_Pln(gp::XOY()), 0., 10., 0., 6.).Face());
    const auto count = kernel::CachedShapeCount();
    for (const auto method : {Side::RuledV1, static_cast<Side>(97)}) {
        for (bool correct : {false, true}) {
            const auto result = kernel::ThickenSurface(plane, .3, Place::Inside, {}, correct, method);
            Require(!result.HasValue() && result.FirstCode() == kernel::kThickenFailed,
                "unsupported source or method");
        }
    }
    Require(kernel::CachedShapeCount() == count, "no residual handles");
    const auto legacy = kernel::ThickenSurface(plane, .3, Place::Inside, {});
    Require(legacy.HasValue(), "default still accepts a planar sheet");
    kernel::ReleaseShape(legacy.Value().handle);
    kernel::ReleaseShape(plane);
}

KACHA_V2_TEST(ruled_band, first_contact_in_both_directions)
{
    for (bool turn : {false, true}) for (auto side : {Place::Inside, Place::Outside}) {
        const auto input = kernel::StoreShape(Source(MakePatch(false, true), profiles[0], turn));
        const double sign = (side == Place::Inside) == turn ? 1. : -1.;
        for (double depth : {.1, .3, .6, 1., 2.5}) {
            const auto plane = [&](double distance) {
                return kernel::StoreShape(BRepBuilderAPI_MakeFace(
                    gp_Pln(gp_Pnt(0., 0., sign * distance), gp_Dir(0., 0., 1.)), -12., 12., -8., 8.).Face());
            };
            const auto near = plane(.4 * depth), far = plane(.8 * depth);
            const auto result = kernel::ThickenPartsUntilContact(input, depth, side,
                {{far, {}, {}}, {near, {}, {}}}, {}, false, Side::RuledV1);
            Require(result.HasValue() && result.Value().parts.size() == 1, "first contact on flat band");
            const auto& part = result.Value().parts.front();
            Require(std::abs(part.volumeMm3 - 128 * .4 * depth) < 1.e-6, "volume to near target");
            kernel::ReleaseShape(part.handle);
            kernel::ReleaseShape(near);
            kernel::ReleaseShape(far);
        }
        kernel::ReleaseShape(input);
    }
}
} // namespace
#else
KACHA_V2_TEST(ruled_band, missing_kernel)
{
    using namespace kachakacha::v2;
    test::Require(!kernel::ThickenSurface(0, .3, fabrication::ThicknessPlacement::Centered, {},
        false, domain::ThickenSideMethod::RuledV1).HasValue(), "native kernel required");
}
#endif
KACHA_V2_TEST_MAIN("kernel_ruled_band_tests")
