#pragma once

#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/modeling/GuideSurfaceResult.h"
#include "kachakacha/modeling/ShapeMesh.h"
#include <TopoDS_Shape.hxx>

namespace kachakacha::v2::kernel::detail {
// Retry a failed solid STL mesh on a copy with synchronized boundary samples
// at tangent tips. The caller still validates the float-coordinate triangles.
TopoDS_Shape TessellateStlPlanarTips(const TopoDS_Shape& source, double deflection);
// Subdivide only interior diagonals with two opposite uses on a ring torus.
// An empty result means the original mesh is retained.
[[nodiscard]] modeling::ShapeMesh RefineStlTorusChords(const TopoDS_Shape& shape, const modeling::ShapeMesh& mesh,
    double deflection, const std::vector<std::size_t>& internalFaces);
[[nodiscard]] modeling::ShapeMesh RepairStlCurvedDiagonals(const TopoDS_Shape& shape, const modeling::ShapeMesh& mesh,
    double deflection, const std::vector<std::size_t>& internalFaces);
[[nodiscard]] modeling::ShapeMesh BuildStlPlanarTipMesh(
    modeling::KernelShapeHandle handle, double deflectionMm);
}
#endif
