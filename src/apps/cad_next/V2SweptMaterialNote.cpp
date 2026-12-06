#include "V2SweptMaterialNote.h"
#include "kachakacha/document/Commands.h"

namespace v2ui {
std::vector<kachakacha::v2::base::Diagnostic> SweptMaterialWarnings(
    const std::vector<kachakacha::v2::base::Diagnostic>& diagnostics)
{
    std::vector<kachakacha::v2::base::Diagnostic> notes;
    for(const auto& d:diagnostics)if(d.code=="THK-010")notes.push_back(d);
    return notes;
}

bool SaveSweptMaterialNote(kachakacha::v2::document::Document& document,
    kachakacha::v2::base::EntityId part,
    const std::vector<kachakacha::v2::base::Diagnostic>& warnings)
{
    const auto notes=SweptMaterialWarnings(warnings);
    if(notes.empty())return true;
    const auto* entity=document.FindEntity(part);if(!entity)return false;
    auto properties=entity->manufacturing.value_or(kachakacha::v2::domain::ManufacturingProperties{});
    for(const auto& d:notes) {
        const auto text=d.code+" "+d.summaryJa+" "+d.detailsJa;
        if(properties.note.find(text)==std::string::npos) {
            if(!properties.note.empty())properties.note+='\n';properties.note+=text;
        }
    }
    return document.Run(kachakacha::v2::document::SetManufacturingCommand({part},std::move(properties))).committed;
}
bool SaveSweptMaterialNotes(kachakacha::v2::document::Document& document,
    const std::vector<kachakacha::v2::base::EntityId>& parts,
    const std::vector<kachakacha::v2::base::Diagnostic>& warnings)
{
    for(auto part:parts)if(!SaveSweptMaterialNote(document,part,warnings))return false;
    return true;
}
std::string StoredSweptMaterialNotes(const kachakacha::v2::document::Document& document,
    const std::vector<kachakacha::v2::base::EntityId>& parts)
{
    std::string notes;
    for(auto id:parts) {
        const auto* entity=document.FindEntity(id);
        if(!entity||!entity->manufacturing||entity->manufacturing->note.find("THK-010")==std::string::npos)continue;
        if(!notes.empty())notes+='\n';
        notes+=entity->displayName+" 作成時の警告: "+entity->manufacturing->note;
    }
    return notes;
}
}
