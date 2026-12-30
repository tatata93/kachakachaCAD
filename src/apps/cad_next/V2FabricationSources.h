#pragma once
#include "kachakacha/app/FabricationEvaluate.h"
#include "kachakacha/modeling/GuideSurfaceResult.h"
#include "kachakacha/app/GuideTableBuild.h"

bool PrepareSheetSources(const kachakacha::v2::document::Document& document,
    const kachakacha::v2::modeling::SnapScene& scene,
    const std::vector<kachakacha::v2::base::EntityId>& ids,
    std::vector<kachakacha::v2::app::FabricationSource>& sources);
void AppendNativeFabricationSources(kachakacha::v2::modeling::KernelShapeHandle handle,
    kachakacha::v2::base::EntityId entity,const std::string& name,
    std::vector<kachakacha::v2::app::FabricationSource>& sources);
