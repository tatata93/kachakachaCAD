#pragma once

#include "kachakacha/exporters/PatternExport.h"

namespace kachakacha::v2::exporters {

// Numbers are indexed by the source panel, never by the position on the paper.
// Sheet marks have no owner. A panel label can be filtered with its owner.
[[nodiscard]] base::Result<std::vector<PatternCurve>> PatternPrintMarks(
    const PatternPage& page, int sheetNumber, const std::vector<int>& partNumbers);

} // namespace kachakacha::v2::exporters
