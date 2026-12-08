#include "V2SelfTest.h"
#include "V2MainWindow.h"
#include "V2EntityTree.h"
#include "V2DocumentOpen.h"
#include "kachakacha/io/AtomicFile.h"
#include <QApplication>
#include <QString>
#include <QTemporaryDir>
#include <QTreeWidgetItem>

namespace kachakacha::v2::selftest {
namespace {
QString Folder(V2MainWindow& window,const QString& parent={}) {
    auto* tree=window.EntityTree();tree->clearSelection();
    if(!parent.isEmpty()) {
        auto* row=tree->FindKey(parent);if(!row)return {};
        row->setSelected(true);
    }
    window.RunCommand("group.create");
    const auto& groups=window.Session().GetDocument().Snapshot().groups;
    return groups.empty()?QString():"group:"+QString::fromStdString(groups.back().id.ToString());
}
struct Folders {QString parent,child,sibling;};
Folders Fixture(V2MainWindow& window) {
    window.RunCommand("file.new");
    Folders keys;keys.parent=Folder(window);keys.child=Folder(window,keys.parent);
    keys.sibling=Folder(window,keys.parent);Folder(window,keys.child);
    for(const auto& key:{keys.parent,keys.child,keys.sibling}) {
        if(auto* row=window.EntityTree()->FindKey(key))row->setText(0,QStringLiteral("同名"));
        QApplication::processEvents();
    }
    return keys;
}
bool Expanded(V2MainWindow& window,const QString& key,bool value) {
    const auto* row=window.EntityTree()->FindKey(key);
    return row&&row->isExpanded()==value;
}
bool Save(V2MainWindow& window,const QString& path) {
    window.SetPathChooser([path](bool){return path;});window.RunCommand("file.save_as");
    return io::ReadWholeFile(path.toStdString()).HasValue();
}
std::string Snapshot(V2MainWindow& window) {
    io::DocumentFile file;file.snapshot=window.Session().GetDocument().Snapshot();
    return io::WriteDocumentJson(file);
}
bool RoundTrip(V2MainWindow& window) {
    QTemporaryDir folder;if(!folder.isValid())return false;
    const auto keys=Fixture(window);auto* tree=window.EntityTree();
    if(!tree->FindKey(keys.parent)||!tree->FindKey(keys.child)||!tree->FindKey(keys.sibling))return false;
    const auto category=V2EntityTree::KeyOf(tree->topLevelItem(0)->child(0));
    const auto before=Snapshot(window);const bool undo=window.Session().GetDocument().CanUndo();
    tree->FindKey(keys.child)->setExpanded(false);tree->FindKey(keys.sibling)->setExpanded(true);
    tree->FindKey(category)->setExpanded(false);tree->FindKey(keys.parent)->setExpanded(false);
    const auto path=folder.filePath("nested.kcd2");
    if(!Save(window,path)||!Explain("collapsing and saving changes no model or Undo",Snapshot(window)==before
        &&window.Session().GetDocument().CanUndo()==undo))return false;
    tree->RestoreExpansionState({});
    if(!window.OpenDocumentFile(path))return false;
    if(!Explain("same-name groups and children behind a collapsed parent restore independently",
        Expanded(window,keys.parent,false)&&Expanded(window,keys.child,false)
        &&Expanded(window,keys.sibling,true)&&Expanded(window,category,false)&&Snapshot(window)==before))return false;
    tree->FindKey(keys.child)->setText(0,QStringLiteral("別名"));QApplication::processEvents();
    if(!Explain("rename preserves collapsed parent",Expanded(window,keys.parent,false)))return false;
    if(!Explain("rename preserves collapsed child",Expanded(window,keys.child,false)))return false;
    window.RunCommand("edit.undo");
    if(!Explain("Undo preserves collapsed parent",Expanded(window,keys.parent,false)))return false;
    if(!Explain("Undo preserves collapsed child",Expanded(window,keys.child,false)))return false;
    window.RunCommand("edit.redo");
    if(!Explain("renaming and Undo/Redo preserve the saved UUID-keyed collapse",Expanded(window,keys.child,false)
        &&Expanded(window,keys.parent,false)&&Expanded(window,keys.sibling,true)))return false;
    window.RunCommand("file.new");
    for(const auto& [key,expanded]:tree->ExpansionState())
        if(!Explain("new documents have independent default expansion",expanded))return false;
    return true;
}
bool Search(V2MainWindow& window) {
    QTemporaryDir folder;if(!folder.isValid())return false;
    const auto keys=Fixture(window);auto* tree=window.EntityTree();
    if(!tree->FindKey(keys.parent)||!tree->FindKey(keys.child))return false;
    tree->FindKey(keys.child)->setText(0,QStringLiteral("検索の子"));QApplication::processEvents();
    tree->FindKey(keys.parent)->setExpanded(false);
    const auto before=Snapshot(window);
    window.SetEntityFilterText(QStringLiteral("検索の子"));
    if(!Explain("search temporarily reveals the child",Expanded(window,keys.parent,true)))return false;
    const auto path=folder.filePath("search.kcd2");if(!Save(window,path))return false;
    window.SetEntityFilterText({});
    if(!Explain("clearing search restores the baseline collapse",Expanded(window,keys.parent,false)))return false;
    return Explain("saving during search persists baseline rather than temporary expansion",
        window.OpenDocumentFile(path)&&Expanded(window,keys.parent,false)&&Snapshot(window)==before);
}
bool LegacyAndInvalid(V2MainWindow& window) {
    using J=io::JsonValue;
    QTemporaryDir folder;if(!folder.isValid())return false;
    const auto keys=Fixture(window);auto* tree=window.EntityTree();
    if(!tree->FindKey(keys.parent))return false;
    auto file=V2DocumentOpen::FileForSave(window);
    file.uiState=J::Object({{"futureSetting",J::String("keep")},
        {"extensions",J::Object({{"third.party",J::String("keep")}})}});
    const auto path=folder.filePath("legacy.kcd2");
    auto write=[&] {const auto bytes=io::SaveDocument(file);return bytes.HasValue()
        &&io::WriteFileAtomically(path.toStdString(),bytes.Value()).HasValue();};
    if(!write())return false;
    tree->FindKey(keys.parent)->setExpanded(false);
    if(!Explain("legacy files reset same-document memory to default expansion",window.OpenDocumentFile(path)
        &&Expanded(window,keys.parent,true)))return false;
    file.uiState.MutableObject()["extensions"].MutableObject()["kachakacha.tree"]=J::Object({
        {"collapsedKeys",J::Array({J::Number(9),J::Bool(false),J::String("group:removed")})}});
    if(!write())return false;
    tree->FindKey(keys.parent)->setExpanded(false);
    if(!Explain("invalid entries and absent rows are ignored",window.OpenDocumentFile(path)&&Expanded(window,keys.parent,true)))return false;
    const auto saved=V2DocumentOpen::FileForSave(window);
    const auto* future=saved.uiState.Find("futureSetting");const auto* extensions=saved.uiState.Find("extensions");
    const auto* third=extensions?extensions->Find("third.party"):nullptr;
    return Explain("tree view state preserves unknown document UI extensions",future&&future->AsString()=="keep"
        &&third&&third->AsString()=="keep");
}
}
std::vector<SelfTestCase> TreeViewStateCases() {return {
    {"HP-XP-SAVE-01 nested expansion survives save reopen rename and Undo",RoundTrip},
    {"HP-XP-SAVE-02 search expansion is temporary when saving",Search},
    {"HP-XP-SAVE-03 legacy invalid and unknown UI state stays compatible",LegacyAndInvalid}};}
}
