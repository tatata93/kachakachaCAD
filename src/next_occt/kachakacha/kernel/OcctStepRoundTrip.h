#pragma once
#ifdef KACHACAD_V2_WITH_OCCT
#include "kachakacha/base/Diagnostic.h"
#include "kachakacha/modeling/GuideSurfaceResult.h"
#include <TopoDS_Shape.hxx>
#include <TopoDS_Edge.hxx>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

class STEPControl_Reader;
class STEPControl_Writer;

namespace kachakacha::v2::kernel::detail {

// Shape selection during rebuild predates exact STEP trim checks. Keep that
// decision reproducible without exposing any file content through this probe.
bool ProbeStepForRebuild(const std::vector<modeling::KernelShapeHandle>& handles, double toleranceMm);

// Only the solids actually read from the final STEP are checked here.
std::optional<base::Diagnostic> StepTrimProblem(const std::vector<TopoDS_Shape>& solids,
    bool* cylinderOnly = nullptr);

// An export candidate. Requires strict validation against the original and read-back.
TopoDS_Shape CylinderStepCopy(const TopoDS_Shape& original);

struct StepSourceEdge {
    TopoDS_Edge locatedEdge;
    TopoDS_Edge definitionEdge;
    double toleranceMm;
    int solidGroup;
    int edgeCount;
};

using StepSourceEdges = std::map<int, StepSourceEdge>;

// Capture each occurrence before transfer, retaining STEP's located/definition
// forms. A complete correspondence is required to remeasure any read-back solid.
std::vector<StepSourceEdge> CollectStepSourceEdges(const TopoDS_Shape& forest);
StepSourceEdges IndexWrittenStepEdges(STEPControl_Writer& writer,
    const std::vector<StepSourceEdge>& edges);

std::optional<double> MeasureCertifiedStepVolume(STEPControl_Reader& reader,
    const TopoDS_Shape& imported, const StepSourceEdges& original, std::set<int>& remeasuredGroups);
bool VerifyStepBoundaryEdges(STEPControl_Reader& reader, const TopoDS_Shape& imported,
    const StepSourceEdges& original);

// Returns a measured gap at an active internal offset seam, when found.
std::optional<double> MeasureNativeOffsetSeamGap(const TopoDS_Shape& solid);

// Bounds the continuous 3D separation of two corresponding trimmed curves.
std::optional<double> StepEdgeDistanceBound(const TopoDS_Edge& original,
    const TopoDS_Edge& imported, double budgetMm);

}
#endif
