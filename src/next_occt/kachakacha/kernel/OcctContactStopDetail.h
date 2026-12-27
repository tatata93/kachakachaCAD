#pragma once

#include "kachakacha/kernel/OcctContactStop.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctGuideSurface.h"

#include <Bnd_Box.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <NCollection_Array2.hxx>
#include <NCollection_IndexedMap.hxx>
#include <NCollection_List.hxx>
#include <TopLoc_Location.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Solid.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <gp_Pln.hxx>
#include <gp_Pnt.hxx>
#include <gp_Vec.hxx>

#include <functional>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace kachakacha::v2::kernel::detail {

struct ShapeGuard {
    modeling::KernelShapeHandle handle;
    ~ShapeGuard() { if (handle.Valid()) ReleaseShape(handle); }
};

template<class Operation>
bool Perform(Operation& operation, const TopoDS_Shape& a, const TopoDS_Shape& b)
{
    NCollection_List<TopoDS_Shape> arguments, tools;
    arguments.Append(a);
    tools.Append(b);
    operation.SetArguments(arguments);
    operation.SetTools(tools);
    operation.SetNonDestructive(true);
    operation.SetRunParallel(true);
    operation.Build();
    return operation.IsDone() && !operation.HasErrors();
}

struct StoppedShape {
    TopoDS_Shape shape;
    bool changed = false;
    bool relievedJunction = false;
    double edgeProjectionBoundMm = 0;
    std::optional<double> verifiedVolumeMm3;
    std::vector<base::EntityId> contactOwners;
};

enum class Contact { None, Hit, Failed };
Contact InsidePatch(const TopoDS_Shape& solid, const TopoDS_Face& face, double tolerance, TopoDS_Shape& inside,
                    bool verifyCoincidence = false, bool occupiedEntrance = false, bool classificationOnly = false);

struct CorrectedFitBoundary;

std::optional<StoppedShape> TryFittedThicknessContact(const TopoDS_Shape& stock, const CorrectedFitBoundary& fit,
    const std::vector<ContactStopTarget>& targets, double tolerance, std::string& correctionReport);
std::optional<StoppedShape> TryFittedContactAfterPartialStart(const TopoDS_Shape& stock, const TopoDS_Face& start,
    const CorrectedFitBoundary& fit, const std::vector<ContactStopTarget>& targets, double tolerance,
    std::string& correctionReport);
TopoDS_Shape TightenContactTolerances(TopoDS_Shape shape);

base::Diagnostic WithContactOwners(base::Diagnostic diagnostic, const std::vector<base::EntityId>& owners);
base::Diagnostic ContactFailure(const char* detail, const std::vector<base::EntityId>& owners);
base::Result<double> StoppedVolume(modeling::KernelShapeHandle handle, double tolerance, bool changed);
base::Result<StoppedShape> BuildStoppedThicknessShape(modeling::KernelShapeHandle source, double thickness,
    fabrication::ThicknessPlacement placement, const std::vector<ContactStopTarget>& targets,
    const geometry::GeometryTolerance& tolerance, bool correctOpposite, bool separate, std::string& correctionReport,
    domain::ThickenSideMethod sideMethod = domain::ThickenSideMethod::Legacy);
base::Result<StoppedShape> TrimDirectionalContact(const TopoDS_Shape& stock, const TopoDS_Face& source,
    const gp_Vec& travel, const std::vector<ContactStopTarget>& targets, double tolerance, double signedThickness);
std::optional<StoppedShape> TryNearPlanarThicknessContact(modeling::KernelShapeHandle source, double thickness,
    fabrication::ThicknessPlacement placement, const std::vector<ContactStopTarget>& targets,
    const geometry::GeometryTolerance& tolerance, bool separate, std::span<const base::EntityId> contactOwners);
bool NearPlanarContactMatches(const TopoDS_Face& source, const TopoDS_Face& nearPlane,
    const TopoDS_Shape& result, double signedThickness,
    const std::vector<ContactStopTarget>& targets, double tolerance);

inline constexpr double kContactJunctionReliefMm = 0.001;
using ContactSegment = std::pair<gp_Pnt, gp_Pnt>;
struct ContactRelief {
    std::vector<ContactSegment> axes;
    std::size_t uprightCount = 0;
};

std::optional<ContactRelief> FindContactRelief(const TopoDS_Shape& shape, const TopoDS_Shape& source,
    const gp_Vec& travel, double tolerance, bool allowStandalone = false);
bool RelieveStandalonePlanarStart(StoppedShape& stopped, const TopoDS_Shape& stock,
    const gp_Vec& travel, double tolerance);
bool HasFullHeightContactJunctions(const ContactRelief& relief, double height, double tolerance);
std::optional<TopoDS_Shape> CutContactRelief(const TopoDS_Shape& shape, std::span<const ContactSegment> axes,
    double tolerance, double seamAngle);

double Area(const TopoDS_Shape& shape);
TopoDS_Shape FacesOf(const TopoDS_Shape& shape);
bool HasPlanarInteriorDisk(const TopoDS_Shape& solid, const TopoDS_Face& face, double tolerance);
std::optional<TopoDS_Solid> OnlySolid(const TopoDS_Shape& shape);
std::vector<TopoDS_Shape> ContactPieces(const TopoDS_Shape& shape, bool separate);
TopoDS_Shape MaterialPieces(const TopoDS_Shape& shape);
void AddContactOwner(std::vector<base::EntityId>& owners, base::EntityId owner);
Bnd_Box ContactBoundsInFrame(const TopoDS_Shape& shape, const TopLoc_Location& frame);

// Bounds the tangent of the angle from the geometric normal to the axis.
// An empty result means the entire supported surface could not be certified.
std::optional<double> ContactNormalConeSlope(const TopoDS_Face& face, const gp_Vec& axis);
std::optional<NCollection_Array2<gp_Pnt>> SinglePatchPoles(const BRepAdaptor_Surface& surface);
std::optional<double> NormalConeSlope(const NCollection_Array2<gp_Pnt>& poles, const gp_Vec& axis);
bool NormalsFace(const TopoDS_Face& source, const gp_Vec& axis);

using ContactShapeSet = NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher>;

struct SolidContactSet {
    ContactShapeSet obstacles;
    ContactShapeSet allowedFaces;
    bool usesFaceFilter = false;
    bool touchesSheet = false;
};

std::optional<gp_Pln> IncomingPlane(const TopoDS_Face& face, const gp_Vec& travel);
bool OnOccupiedEntrance(const TopoDS_Face& stop, const gp_Vec& travel,
    std::span<const gp_Pln> starts, double tolerance);
struct ThicknessStartCoverage {
    bool fullyCovered = false;
    // The original support and its unblocked region after subtracting proven
    // curved entrance patches.
    TopoDS_Shape remaining;
    std::vector<base::EntityId> owners;
    TopoDS_Face start;
    bool selectedEntrance = false;
};
ThicknessStartCoverage FindThicknessStartCoverage(const TopoDS_Shape& source,
    fabrication::ThicknessPlacement placement, const std::vector<ContactStopTarget>& targets, double tolerance);

enum class EntranceCheck { Planar, Certified };

std::optional<TopoDS_Shape> CutAtSolidEntrances(const TopoDS_Shape& stock, const TopoDS_Shape& source,
    const SolidContactSet& contacts, double signedThickness, double tolerance,
    EntranceCheck check, const gp_Vec* travel = nullptr, bool separate = false);

std::optional<std::vector<TopoDS_Face>> ShadowProfilesAlongDirection(const TopoDS_Face& face,
    const gp_Vec& travel, double tolerance);

bool AppendGuideShadowCutters(const TopoDS_Shape& stock, const TopoDS_Face& face,
    const gp_Vec& travel, double tolerance, NCollection_List<TopoDS_Shape>& cutters);

bool CutLinearShadow(TopoDS_Shape& stock, const TopoDS_Face& face, const gp_Vec& travel, double tolerance);

bool OverlapsSolid(const TopoDS_Shape& stock, const TopoDS_Shape& obstacle, double tolerance);
std::optional<TopoDS_Shape> RemoveOccupiedMaterial(const TopoDS_Shape& stock,
    const TopoDS_Shape& obstacle, double tolerance);

std::optional<StoppedShape> TrimOccupiedPlanarStart(const TopoDS_Shape& stock, const TopoDS_Shape& source,
    const gp_Vec& travel, const std::vector<ContactStopTarget>& targets, double tolerance);

std::optional<std::vector<base::EntityId>> FindDisconnectedPlanarStart(
    const TopoDS_Shape& source, const std::vector<ContactStopTarget>& targets, double tolerance,
    const std::function<bool(const TopoDS_Face&)>& keepsProbe);

using GuideJunctionRepair = std::function<std::optional<StoppedShape>(StoppedShape)>;

std::optional<StoppedShape> TryPartitionedGuideStops(const TopoDS_Shape& stock, const TopoDS_Shape& source,
    const Bnd_Box& stockRange, const gp_Vec& travel, const std::vector<ContactStopTarget>& targets,
    double tolerance, const GuideJunctionRepair& repair);

std::optional<StoppedShape> TryLinearSolidEntrances(const TopoDS_Shape& stock, const gp_Vec& travel,
    const std::vector<ContactStopTarget>& targets, double tolerance);

} // namespace kachakacha::v2::kernel::detail
#endif
