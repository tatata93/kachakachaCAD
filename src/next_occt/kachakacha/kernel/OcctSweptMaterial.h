#pragma once
#ifdef KACHACAD_V2_WITH_OCCT
#include <TopoDS_Shape.hxx>
#include <TopoDS_Face.hxx>
#include <gp_Vec.hxx>
#include <gp_Pnt.hxx>
#include <NCollection_Map.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <functional>
#include <optional>
#include "kachakacha/base/Diagnostic.h"
#include "kachakacha/kernel/OcctExtrude.h"

namespace kachakacha::v2::kernel::detail {
// Private native construction, not a permission to store an invalid shell.
using SweepFaceSet = NCollection_Map<TopoDS_Shape, TopTools_ShapeMapHasher>;
using SweptMaterialPredicate = std::function<bool(const gp_Pnt&)>;
[[nodiscard]] std::optional<TopoDS_Shape> SweptMaterialCells(
    const TopoDS_Shape& boundary, const SweptMaterialPredicate& material, double tolerance,
    SweepFaceSet* starts = nullptr, SweepFaceSet* ends = nullptr);
[[nodiscard]] TopoDS_Shape CanonicalSweepPlanes(const TopoDS_Shape& boundary, double tolerance,
    SweepFaceSet* starts = nullptr, SweepFaceSet* ends = nullptr);
struct SurfaceSweepMaterial {
    TopoDS_Shape shape;
    SweepFaceSet starts, ends;
};
[[nodiscard]] std::optional<SurfaceSweepMaterial> RecoverCornerSweep(
    const TopoDS_Shape& source, const gp_Vec& travel, double tolerance,
    double& maximum, double& rms, const TopoDS_Face* plane = nullptr);
[[nodiscard]] base::Result<ExtrudeBuildResult> CheckCornerMaterial(
    const SurfaceSweepMaterial& material,const geometry::GeometryTolerance& tolerance,double maximum,double rms);
[[nodiscard]] bool SurfaceSweepNeedsPartition(const TopoDS_Shape& source, const gp_Vec& travel);
[[nodiscard]] std::optional<SurfaceSweepMaterial> PartitionSurfaceSweep(
    const TopoDS_Shape& source, const gp_Vec& travel, double tolerance);
[[nodiscard]] std::optional<TopoDS_Shape> CylindricalNormalMaterial(
    const TopoDS_Shape& source, double first, double last, double tolerance);
[[nodiscard]] std::optional<TopoDS_Shape> RadialNormalMaterial(
    const TopoDS_Shape& source, double first, double last, double tolerance);
[[nodiscard]] std::optional<TopoDS_Shape> NativeNormalMaterial(
    const TopoDS_Shape& source, double first, double last, double tolerance);
[[nodiscard]] base::Diagnostic SweptMaterialWarning();
[[nodiscard]] bool ExportableMaterial(const TopoDS_Shape& shape, double tolerance);
}
#endif
