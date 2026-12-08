#include "kachakacha/kernel/OcctContactStopDetail.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepTools.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <Precision.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>

#include <cmath>

namespace kachakacha::v2::kernel::detail {
namespace {
bool HasInteriorWitness(const TopoDS_Shape& solid, const TopoDS_Shape& boundary,
    const TopoDS_Face& face, double tolerance, const TopoDS_Face* parameterRegion = nullptr)
{
    double u0,u1,v0,v1;
    BRepTools::UVBounds(parameterRegion ? *parameterRegion : face,u0,u1,v0,v1);
    if (!(std::isfinite(u0) && std::isfinite(u1) && std::isfinite(v0) && std::isfinite(v1))) return false;
    BRepAdaptor_Surface surface(face);
    BRepClass3d_SolidClassifier solidClassifier(solid);
    Bnd_Box bounds;
    BRepBndLib::Add(solid,bounds,false);
    const int samples = parameterRegion ? 3 : 9;
    for (int u = 0; u < samples; ++u) {
        for (int v = 0; v < samples; ++v) {
            const gp_Pnt2d uv(std::lerp(u0,u1,(u+.5)/samples),std::lerp(v0,v1,(v+.5)/samples));
            const auto p = surface.Value(uv.X(),uv.Y());
            if (bounds.IsOut(p) || BRepClass_FaceClassifier(face,uv,Precision::PConfusion()).State() != TopAbs_IN)
                continue;
            solidClassifier.Perform(p,tolerance);
            if (solidClassifier.State() != TopAbs_IN) continue;
            const BRepExtrema_DistShapeShape distance(BRepBuilderAPI_MakeVertex(p).Vertex(),boundary);
            if (distance.IsDone() && distance.Value() > tolerance) return true;
        }
    }
    return false;
}

bool HasOverlapWitness(const TopoDS_Shape& solid, const TopoDS_Shape& boundary,
    const TopoDS_Face& face, const TopoDS_Shape& overlap, double tolerance)
{
    TopLoc_Location faceLocation;
    const auto& support = BRep_Tool::Surface(face, faceLocation);
    constexpr int maxPatchProbes = 8;
    int checked = 0;
    for (TopExp_Explorer patches(overlap, TopAbs_FACE); patches.More() && checked < maxPatchProbes; patches.Next()) {
        const auto patch = TopoDS::Face(patches.Current());
        TopLoc_Location patchLocation;
        if (BRep_Tool::Surface(patch, patchLocation) != support || patchLocation != faceLocation) continue;
        ++checked;
        if (HasInteriorWitness(solid, boundary, face, tolerance, &patch)) return true;
    }
    return false;
}

} // namespace

Contact InsidePatch(const TopoDS_Shape& solid, const TopoDS_Face& face,
    double tolerance, TopoDS_Shape& inside, bool verifyCoincidence, bool occupiedEntrance,
    bool classificationOnly)
{
    const double areaLimit = tolerance * tolerance;
    // The normal-thickness path needs only the classification. A disk that
    // stays inside both boundaries proves more than the minimum contact area,
    // including when a Boolean would erase the thin gap near the start.
    if (verifyCoincidence && !occupiedEntrance && detail::HasPlanarInteriorDisk(solid, face, tolerance))
        return Contact::Hit;
    BRepAlgoAPI_Common intersection;
    if (!Perform(intersection, solid, face)) return Contact::Failed;
    if (Area(intersection.Shape()) <= areaLimit) return Contact::None;
    if (occupiedEntrance) {
        // Material that starts on the inward-facing side of a solid stops at
        // zero distance over the finite, trimmed area of that entrance.
        inside = intersection.Shape();
        return Contact::Hit;
    }
    // Coincident joins at the beginning, along the sides or at the nominal
    // end are already in contact. They must not shadow their own sweep.
    const auto boundary = FacesOf(solid);
    // Use the overlap to choose probe coordinates on the original face.
    // A positive witness establishes contact when no trimmed patch is needed.
    if (verifyCoincidence && (HasOverlapWitness(solid, boundary, face, intersection.Shape(), tolerance)
        || (classificationOnly && HasInteriorWitness(solid,boundary,face,tolerance))))
        return Contact::Hit;
    BRepAlgoAPI_Cut interior;
    if (!Perform(interior, intersection.Shape(), boundary)) return Contact::Failed;
    inside = interior.Shape();
    if (Area(inside) > areaLimit) return Contact::Hit;
    // A close, separately fitted surface can be treated as coincident by a
    // Boolean even with points inside the material. Check a witness before
    // accepting that classification in the general normal-thickness path.
    if (!classificationOnly && verifyCoincidence && HasInteriorWitness(solid,boundary,face,tolerance))
        return Contact::Hit;
    return Contact::None;
}

} // namespace kachakacha::v2::kernel::detail
#endif
