#pragma once

#include "kachakacha/kernel/OcctContactStop.h"

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/kernel/OcctGuideSurface.h"

#include <Bnd_Box.hxx>
#include <NCollection_List.hxx>
#include <TopLoc_Location.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Solid.hxx>
#include <gp_Vec.hxx>

#include <optional>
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

double Area(const TopoDS_Shape& shape);
TopoDS_Shape FacesOf(const TopoDS_Shape& shape);
std::optional<TopoDS_Solid> OnlySolid(const TopoDS_Shape& shape);
void AddContactOwner(std::vector<base::EntityId>& owners, base::EntityId owner);
Bnd_Box ContactBoundsInFrame(const TopoDS_Shape& shape, const TopLoc_Location& frame);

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

std::optional<StoppedShape> TryPartitionedGuideStops(const TopoDS_Shape& stock, const TopoDS_Shape& source,
    const Bnd_Box& stockRange, const gp_Vec& travel, const std::vector<ContactStopTarget>& targets,
    double tolerance);

} // namespace kachakacha::v2::kernel::detail
#endif
