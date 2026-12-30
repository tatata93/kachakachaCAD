#include "kachakacha/base/TestHarness.h"
#include "kachakacha/io/DocumentFile.h"

using namespace kachakacha::v2;

KACHA_V2_TEST(documentFile, joined_sheet_schema_follows_history_not_visibility)
{
    using namespace domain;
    using test::Require;
    for (int step=0;step<6;++step) for (bool enabled:{true,false}) for (bool hidden:{true,false}) {
        io::DocumentFile file;
        auto& model=file.snapshot;
        base::DeterministicIdGenerator ids;
        model.id=ids.NextTyped<base::IdKind::Document>();
        CreateFabricationModelDefinition sheet;
        for (int i=0;i<2;++i) {
            Feature guide;
            guide.id=ids.NextTyped<base::IdKind::Feature>();
            guide.type=FeatureType::CreateGuideSurface;
            guide.definition=CreateGuideSurfaceDefinition{};
            Entity face;
            face.kind=EntityKind::GuideSurface;
            face.createdBy=guide.id;
            face.id=ids.NextTyped<base::IdKind::Entity>();
            guide.outputs={{"surface",face.id,face.kind}};
            model.entities.push_back(face);
            model.features.push_back(guide);
            sheet.parts.push_back(face.id);
        }
        sheet.method=3;
        sheet.masterPercent=20.*step;
        sheet.materialThickness={"0.3",.3,geometry::QuantityKind::Length};
        sheet.targetMaxDeviation={"0.1",.1,geometry::QuantityKind::Length};
        Feature feature;
        feature.id=ids.NextTyped<base::IdKind::Feature>();
        feature.type=FeatureType::CreateFabricationModel;
        feature.inputEntityIds=sheet.parts;
        feature.enabled=enabled;
        feature.definition=sheet;
        Entity part;
        part.kind=EntityKind::FabricationModel;
        part.createdBy=feature.id;
        part.id=ids.NextTyped<base::IdKind::Entity>();
        part.visibility=hidden?Visibility::Hidden:Visibility::Visible;
        feature.outputs={{"fabrication",part.id,part.kind}};
        model.entities.push_back(part);
        model.features.push_back(feature);
        const auto text=io::WriteDocumentJson(file);
        const auto zip=io::SaveDocument(file);
        Require(zip.HasValue(),"new sheet can be saved");
        const auto read=io::LoadDocument(zip.Value());
        Require(read.HasValue(),read.FirstSummaryJa());
        Require(text==io::WriteDocumentJson(read.Value()),"method and percent survive");
        const auto reject=[&](const std::string& oldText,const std::string& changed) {
            auto corrupted=text;
            const auto index=corrupted.find(oldText);
            Require(index!=std::string::npos,"expected attribute");
            corrupted.replace(index,oldText.size(),changed);
            Require(!io::ReadDocumentJson(corrupted).HasValue(),"no fallback to separate panels");
        };
        reject("\"schemaVersion\": 5","\"schemaVersion\": 2");
        reject("straight_edges_v1","other_rule");
        reject("sheetRule","lostRule");
        reject("\"method\": 3","\"method\": 0");
        model.features.pop_back();
        model.entities.pop_back();
        Require(io::WriteDocumentJson(file).find("\"schemaVersion\": 2")!=std::string::npos,"legacy file retained");
    }
}
