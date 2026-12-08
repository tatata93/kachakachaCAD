#include "V2TreeViewState.h"
#include "V2EntityTree.h"
#include "kachakacha/io/Json.h"
#include <QString>
#include <utility>

namespace {
constexpr char key[]="kachakacha.tree";
const kachakacha::v2::io::JsonValue* Saved(const kachakacha::v2::io::JsonValue* state) {
    const auto* extensions=state?state->Find("extensions"):nullptr;
    return extensions?extensions->Find(key):nullptr;
}
}

void V2TreeViewState::Store(kachakacha::v2::io::JsonValue& state,const V2EntityTree& tree) {
    using namespace kachakacha::v2::io;
    if(tree.topLevelItemCount()==0)return;
    JsonArray collapsed;
    for(const auto& [row,expanded]:tree.ExpansionState())
        if(!expanded)collapsed.push_back(JsonValue::String(row.toStdString()));
    // Keep default/legacy documents byte-compatible unless a view state is needed.
    if(collapsed.empty()&&!Saved(&state))return;
    if(!state.IsObject())state=JsonValue::Object({});
    auto& extensions=state.MutableObject()["extensions"];
    if(!extensions.IsObject())extensions=JsonValue::Object({});
    auto& saved=extensions.MutableObject()[key];
    if(!saved.IsObject())saved=JsonValue::Object({});
    saved.MutableObject()["collapsedKeys"]=JsonValue::Array(std::move(collapsed));
}

void V2TreeViewState::Restore(V2EntityTree& tree,const kachakacha::v2::io::JsonValue* state) {
    using namespace kachakacha::v2::io;
    const auto* saved=Saved(state);
    const auto* collapsed=saved?saved->Find("collapsedKeys"):nullptr;
    std::map<QString,bool> rows;
    if(collapsed&&collapsed->IsArray())for(const auto& value:collapsed->AsArray())
        if(value.Type()==JsonType::String)rows[QString::fromStdString(value.AsString())]=false;
    tree.RestoreExpansionState(rows);
}
