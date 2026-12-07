#include "kachakacha/kernel/OcctContactStopDetail.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctShapeCache.h"
#include "kachakacha/kernel/OcctSolidExport.h"

#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepGProp.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepTools.hxx>
#include <BRep_Tool.hxx>
#include <BRep_Builder.hxx>
#include <Bnd_Box.hxx>
#include <GProp_GProps.hxx>
#include <Geom_BezierCurve.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Precision.hxx>
#include <Standard_Failure.hxx>
#include <TopExp_Explorer.hxx>
#include <TopLoc_Location.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Solid.hxx>
#include <gp_Ax3.hxx>
#include <gp_Cylinder.hxx>
#include <gp_Pln.hxx>
#include <gp_Pnt.hxx>
#include <gp_Sphere.hxx>
#include <gp_Torus.hxx>
#include <gp_Trsf.hxx>
#include <gp_Vec.hxx>

#include <math_DirectPolynomialRoots.hxx>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace kachakacha::v2::kernel::detail {

double Area(const TopoDS_Shape& shape)
{
    GProp_GProps properties;
    BRepGProp::SurfaceProperties(shape, properties, true);
    return properties.Mass();
}

std::optional<TopoDS_Solid> OnlySolid(const TopoDS_Shape& shape)
{
    TopExp_Explorer solids(shape, TopAbs_SOLID);
    if (!solids.More()) return {};
    const auto solid = TopoDS::Solid(solids.Current());
    solids.Next();
    return solids.More() ? std::nullopt : std::optional(solid);
}

std::vector<TopoDS_Shape> ContactPieces(const TopoDS_Shape& shape, bool separate)
{
    if (OnlySolid(shape)) return {shape};
    std::vector<TopoDS_Shape> pieces;
    if (separate) for (TopExp_Explorer solids(shape,TopAbs_SOLID); solids.More(); solids.Next())
        pieces.push_back(solids.Current());
    return pieces;
}

TopoDS_Shape MaterialPieces(const TopoDS_Shape& shape)
{
    TopExp_Explorer solids(shape, TopAbs_SOLID);
    if (!solids.More()) return {};
    const auto first = solids.Current();
    solids.Next();
    if (!solids.More()) return first;
    BRep_Builder builder;
    TopoDS_Compound pieces;
    builder.MakeCompound(pieces);
    builder.Add(pieces, first);
    for (; solids.More(); solids.Next()) builder.Add(pieces, solids.Current());
    return pieces;
}

void AddContactOwner(std::vector<base::EntityId>& owners, base::EntityId owner)
{
    if (!owner.IsNil() && std::find(owners.begin(), owners.end(), owner) == owners.end()) owners.push_back(owner);
}

Bnd_Box ContactBoundsInFrame(const TopoDS_Shape& shape, const TopLoc_Location& frame)
{
    Bnd_Box bounds;
    try {
        // Use native geometry and its tolerances. A mesh at a shallow angle
        // can miss a bulge, while world-axis boxes can overlap an opposite cap.
        BRepBndLib::AddOptimal(shape.Moved(frame), bounds, false, true);
    } catch (const Standard_Failure&) { bounds.SetWhole(); }
    if (bounds.IsVoid()) bounds.SetWhole();
    return bounds;
}

namespace {

std::vector<double> ProjectionTurns(const BRepAdaptor_Surface& surface, const gp_Vec& travel,
    double first, double last, double v)
{
    std::vector<double> turns;
    if (surface.GetType() == GeomAbs_Cylinder) {
        const auto cylinder = surface.Cylinder();
        const double a = travel.Dot(gp_Vec(cylinder.XAxis().Direction()));
        const double b = travel.Dot(gp_Vec(cylinder.YAxis().Direction()));
        if (std::hypot(a,b) <= travel.Magnitude()*1e-10) return {};
        constexpr double pi = std::numbers::pi_v<double>;
        const double root = std::atan2(b,a)+pi/2;
        double u = root + (std::floor((first-root)/pi)+1)*pi;
        for (int i=0; i<3 && u<last; ++i, u+=pi) turns.push_back(u);
    } else if (surface.GetType() == GeomAbs_SurfaceOfExtrusion) {
        const auto basis = surface.BasisCurve();
        if (basis.IsNull() || basis->GetType() != GeomAbs_BezierCurve) return {};
        const auto curve = basis->Bezier();
        if (curve.IsNull() || curve->IsRational() || curve->Degree() > 3) return {};
        const auto normal = gp_Vec(surface.Direction()).Crossed(travel);
        if (normal.Magnitude() <= travel.Magnitude()*1e-10) return {};
        const auto slope = [&](double u) {
            gp_Pnt point;
            gp_Vec du, dv;
            surface.D1(u,v,point,du,dv);
            return du.Dot(normal);
        };
        const double c = slope(first);
        const double end = slope(last);
        const double a = 2*(c+end-2*slope((first+last)/2));
        const math_DirectPolynomialRoots roots(a,end-c-a,c);
        if (roots.IsDone() && !roots.InfiniteRoots())
            for (int i=1; i<=roots.NbSolutions(); ++i) turns.push_back(first+(last-first)*roots.Value(i));
    }
    const double margin = Precision::PConfusion();
    std::erase_if(turns, [&](double u) { return !(u > first+margin && u < last-margin); });
    std::sort(turns.begin(),turns.end());
    turns.erase(std::unique(turns.begin(),turns.end(),[&](double a,double b) { return std::abs(a-b)<=margin; }),turns.end());
    return turns;
}

bool AppendShadowProfiles(std::vector<TopoDS_Face>& patches, const TopoDS_Face& face, const TopoDS_Shape& domain)
{
    BRepAlgoAPI_Common clipped;
    if (!Perform(clipped,face,domain)) return false;
    for (TopExp_Explorer f(clipped.Shape(),TopAbs_FACE);f.More();f.Next())
        patches.push_back(TopoDS::Face(f.Current()));
    return true;
}

std::optional<std::vector<TopoDS_Face>> SpatialShadowProfiles(const TopoDS_Face& face,
    const gp_Pln& silhouette, double first, double last, double reach)
{
    BRepBuilderAPI_MakeFace rectangle(silhouette,first,last,-reach,reach);
    if (!rectangle.IsDone()) return {};
    std::vector<TopoDS_Face> patches;
    const gp_Vec normal(silhouette.Axis().Direction());
    // A spatial split keeps the actual trim, even when a period seam or a
    // sphere's pole falls inside one of the two domains.
    for (double side : {-1.,1.}) {
        BRepPrimAPI_MakePrism domain(rectangle.Face(),normal*(side*reach),true);
        if (!domain.IsDone() || !AppendShadowProfiles(patches,face,domain.Shape())) return {};
    }
    if (patches.empty()) return {};
    return patches;
}

} // namespace

std::optional<std::vector<TopoDS_Face>> ShadowProfilesAlongDirection(const TopoDS_Face& face,
    const gp_Vec& travel, double tolerance)
{
    const BRepAdaptor_Surface surface(face);
    const double clearance = std::max(tolerance,BRep_Tool::Tolerance(face));
    if (surface.GetType()==GeomAbs_Sphere) {
        const auto sphere=surface.Sphere();
        const double reach=sphere.Radius()+clearance;
        return SpatialShadowProfiles(face,gp_Pln(sphere.Location(),gp_Dir(travel)),-reach,reach,reach);
    }
    if (surface.GetType() == GeomAbs_Torus) {
        const auto torus = surface.Torus();
        const gp_Dir direction(travel);
        if (direction.IsParallel(torus.Axis().Direction(), Precision::Angular())) {
            // The two annular halves project monotonically onto the same ring.
            // Sweeping across their shared silhouette would omit material on some rays.
            const double reach = torus.MajorRadius() + torus.MinorRadius() + clearance;
            return SpatialShadowProfiles(face, gp_Pln(torus.Location(), direction), -reach, reach, reach);
        }
    }
    double u0,u1,v0,v1;
    BRepTools::UVBounds(face,u0,u1,v0,v1);
    auto turns=ProjectionTurns(surface,travel,u0,u1,(v0+v1)/2);
    if (turns.empty()) return std::vector{face};
    if (surface.GetType()==GeomAbs_Cylinder) {
        const auto cylinder=surface.Cylinder();
        const auto axis=gp_Vec(cylinder.Axis().Direction());
        const auto across=travel-axis*travel.Dot(axis);
        const gp_Pln silhouette(gp_Ax3(cylinder.Location(),gp_Dir(across),cylinder.Axis().Direction()));
        return SpatialShadowProfiles(face,silhouette,v0-clearance,v1+clearance,cylinder.Radius()+clearance);
    }
    turns.insert(turns.begin(),u0);
    turns.push_back(u1);
    std::vector<TopoDS_Face> patches;
    const auto support = BRep_Tool::Surface(face);
    for (std::size_t i=1; i<turns.size(); ++i) {
        BRepBuilderAPI_MakeFace band(support,turns[i-1],turns[i],v0,v1,tolerance);
        if (!band.IsDone() || !AppendShadowProfiles(patches,face,band.Face())) return {};
    }
    if (patches.empty()) return {};
    return patches;
}

std::optional<StoppedShape> TryPartitionedGuideStops(const TopoDS_Shape& stock, const TopoDS_Shape& source,
    const Bnd_Box& stockRange, const gp_Vec& travel, const std::vector<ContactStopTarget>& targets,
    double tolerance, const GuideJunctionRepair& repair) try
{
    if (targets.empty() || source.IsNull() || source.ShapeType() != TopAbs_FACE ||
        BRepAdaptor_Surface(TopoDS::Face(source)).GetType() != GeomAbs_Plane) return {};

    struct Guide {
        TopoDS_Face face;
        base::EntityId owner;
    };
    std::vector<Guide> guides;
    guides.reserve(targets.size());
    for (const auto& target : targets) {
        TopoDS_Shape shape;
        if (!LookupShape(target.shape, shape)) return {};
        Bnd_Box targetRange;
        BRepBndLib::Add(shape, targetRange, false);
        // Auto detection lists every visible shape. A disjoint shape cannot
        // intersect the stock, regardless of its surface type.
        if (stockRange.IsOut(targetRange)) continue;
        // A 3D pick carries face index zero for the same standalone face
        // that the tree supplies as a whole entity.
        if (target.face.value_or(0) != 0 || shape.ShapeType() != TopAbs_FACE) return {};
        auto guide = TopoDS::Face(shape);
        const BRepAdaptor_Surface surface(guide);
        if (surface.GetType() != GeomAbs_BSplineSurface) return {};
        const auto spline = surface.BSpline();
        if (spline->NbUKnots() <= 2 && spline->NbVKnots() <= 2) return {};
        guide.Orientation(TopAbs_FORWARD);
        guides.push_back({std::move(guide), target.owner});
    }

    if (guides.empty()) return {};
    gp_Trsf frame;
    frame.SetTransformation(gp_Ax3(gp_Pnt(0,0,0), gp_Dir(travel)));
    const auto localStock = BRepBuilderAPI_Transform(stock, frame, true, false).Shape();
    Bnd_Box bounds;
    BRepBndLib::AddOptimal(localStock, bounds, false, false);
    if (bounds.IsVoid() || bounds.IsOpen()) return {};
    double x0, y0, z0, x1, y1, z1;
    bounds.Get(x0, y0, z0, x1, y1, z1);
    for (const auto& guide : guides) {
        const auto reach = ContactBoundsInFrame(guide.face, TopLoc_Location(frame));
        if (reach.IsOpen() || reach.IsOut(bounds) ||
            reach.GetZMin() > z0 + tolerance || reach.GetZMax() < z1 - tolerance) return {};
    }

    const auto cutSections = [&](int sectionCount, double offset = 0.) -> std::optional<StoppedShape> {
        const auto inverse = frame.Inverted();
        std::vector<TopoDS_Shape> sections;
        sections.reserve(static_cast<std::size_t>(sectionCount));
        const double margin = std::max(z1-z0, 4*tolerance);
        const auto level = [&](int index) {
            if (index == 0) return z0;
            if (index == sectionCount) return z1;
            return std::lerp(z0, z1, (index + offset) / sectionCount);
        };
        for (int i = 0; i < sectionCount; ++i) {
            const auto slab = BRepPrimAPI_MakeBox(gp_Pnt(x0-margin, y0-margin, level(i)),
                gp_Pnt(x1+margin, y1+margin, level(i + 1))).Shape();
            sections.push_back(BRepBuilderAPI_Transform(slab, inverse, true, false).Shape());
        }

        StoppedShape result;
        NCollection_List<TopoDS_Shape> cutters;
        for (const auto& guide : guides) {
            const auto previousCount = cutters.Size();
            for (const auto& slab : sections) {
                BRepAlgoAPI_Common clipped;
                if (!Perform(clipped, guide.face, slab)) return {};
                for (TopExp_Explorer faces(clipped.Shape(), TopAbs_FACE); faces.More(); faces.Next()) {
                    if (!AppendGuideShadowCutters(stock, TopoDS::Face(faces.Current()), travel, tolerance, cutters))
                        return {};
                }
            }
            if (cutters.Size() != previousCount) AddContactOwner(result.contactOwners, guide.owner);
        }
        if (cutters.IsEmpty()) return {};

        // All intersection patches come from the untouched stock. Cutting them
        // together avoids losing a narrow contact when another guide alters the
        // stock boundary first.
        NCollection_List<TopoDS_Shape> object;
        object.Append(stock);
        BRepAlgoAPI_Cut cut;
        cut.SetArguments(object);
        cut.SetTools(cutters);
        cut.SetNonDestructive(true);
        cut.SetRunParallel(true);
        cut.Build();
        if (!cut.IsDone() || cut.HasErrors()) return {};
        const auto solid = OnlySolid(cut.Shape());
        if (!solid) return {};
        const ShapeGuard handle{StoreShape(*solid)};
        const auto checked = CheckSolidForExport(handle.handle, tolerance);
        if (!checked.HasValue()) return {};
        if (!checked.Value().Ok()) {
            // A full-depth contact junction can persist across every slab layout.
            // Attempt the usual junction relief before building more partitions.
            if (sectionCount == 4 && repair && !checked.Value().closed && checked.Value().selfIntersectionFree) {
                result.shape = *solid;
                result.changed = true;
                return repair(std::move(result));
            }
            return {};
        }
        GProp_GProps nominalVolume;
        BRepGProp::VolumeProperties(stock, nominalVolume);
        if (nominalVolume.Mass() - checked.Value().volumeMm3 <= tolerance*tolerance*tolerance) return {};
        BRepAlgoAPI_Cut lostStart;
        if (!Perform(lostStart, source, *solid) || Area(lostStart.Shape()) > tolerance*tolerance) return {};

        result.shape = *solid;
        result.changed = true;
        result.verifiedVolumeMm3 = checked.Value().volumeMm3;
        return result;
    };
    if (auto result = cutSections(4)) return result;
    // A narrower interval can avoid imprints at a coincident guide boundary.
    if (auto result = cutSections(8)) return result;
    // The quarter and eighth divisions share cut positions. Try an offset
    // partition to keep the clipping faces away from the same junctions.
    return cutSections(3, .25);
} catch (const Standard_Failure&) {
    return {};
}

} // namespace kachakacha::v2::kernel::detail
#endif
