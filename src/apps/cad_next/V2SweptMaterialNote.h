#pragma once
#include "kachakacha/base/Diagnostic.h"
#include "kachakacha/document/Document.h"
#include <string>
#include <vector>

namespace v2ui {
[[nodiscard]] std::vector<kachakacha::v2::base::Diagnostic> SweptMaterialWarnings(
    const std::vector<kachakacha::v2::base::Diagnostic>& diagnostics);
[[nodiscard]] bool SaveSweptMaterialNote(kachakacha::v2::document::Document& document,
    kachakacha::v2::base::EntityId part,
    const std::vector<kachakacha::v2::base::Diagnostic>& warnings);
[[nodiscard]] bool SaveSweptMaterialNotes(kachakacha::v2::document::Document& document,
    const std::vector<kachakacha::v2::base::EntityId>& parts,
    const std::vector<kachakacha::v2::base::Diagnostic>& warnings);
[[nodiscard]] std::string StoredSweptMaterialNotes(const kachakacha::v2::document::Document& document,
    const std::vector<kachakacha::v2::base::EntityId>& parts);
}
