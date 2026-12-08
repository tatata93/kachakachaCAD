#pragma once

class V2EntityTree;
namespace kachakacha::v2::io { class JsonValue; }

namespace V2TreeViewState {
void Store(kachakacha::v2::io::JsonValue& uiState, const V2EntityTree& tree);
void Restore(V2EntityTree& tree, const kachakacha::v2::io::JsonValue* uiState);
}
