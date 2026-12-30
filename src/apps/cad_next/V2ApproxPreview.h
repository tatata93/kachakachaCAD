#pragma once
#include "kachakacha/geometry/Vector3.h"
#include <vector>
#include "kachakacha/app/FabricationEvaluate.h"
class V2Viewport;
class QLabel;
void ShowSheetPlan(QLabel&,const kachakacha::v2::fabrication::PatternPanel&);
bool ShowBandApproxPreview(V2Viewport& viewport,
    const std::vector<std::vector<kachakacha::v2::geometry::Vector3>>& rails,
    const kachakacha::v2::app::FabricationEvaluation& evaluation,std::string& error);
