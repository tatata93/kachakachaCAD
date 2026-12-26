#pragma once
#include "V2InstructionSheet.h"
#include <QWidget>
#include <QJsonObject>
#include <QPointer>
#include <vector>
#include <string_view>
#include <functional>
class V2MainWindow;
class QComboBox;
class QLineEdit;
class QLabel;
class QListWidget;
class QSpinBox;
class QHBoxLayout;
class QLayout;
class V2InstructionSceneBrowser;
class V2InstructionMode final:public QWidget {
public:
    static void Sync(V2MainWindow&);
    static bool Run(V2MainWindow&,std::string_view);
    static void SetPathChooser(V2MainWindow&,std::function<QString(bool)>);
    explicit V2InstructionMode(V2MainWindow&);
    QJsonObject Snapshot() const;
    bool Restore(const QJsonObject&);
    bool Save(const QString&);
    bool Load(const QString&);
    bool ExportPdf(const QString&);
    bool ExportImage(const QString&,QSize);
    void Capture();
    bool ReadModel(const QString&);
    void AcceptParts();
    void Command(std::string_view);
protected:
    bool eventFilter(QObject*,QEvent*) override;
private:
    void CancelInput();
    void NewPage(bool copy);
    void ShowPage(int);
    void SwitchWorkspace(bool layout);
    void NewSheet(bool copy);
    void ShowSheet(int);
    void ShowSheetSettings();
    void ShowSceneSettings();
    void InsertImage();
    void AddFontControls(QWidget*,bool sheet);
    void AddImageExportControls(QWidget*);
    void ShowSettings();
    void ShowModelPicker();
    void BuildWorkspaceActions(QHBoxLayout*);
    void BuildViewControls(QHBoxLayout*);
    void AddSheetLayoutControls(QWidget*);
    void MoveCurrentPage(int);
    bool CommitSelectedText();
    bool ReadyToSwitch();
    void FocusSelectedText();
    void RefreshWorkspaceActions();
    void ShowSceneSelection(QWidget*);
    void AddSelectedTextControls(QWidget*,bool sheet);
    void DeletePage(bool sceneFromBrowser=false);
    void NewDocument();
    void SyncPlacementInput();
    void RefreshSceneBrowser();
    void ChooseBrowserScene(int,bool place);
    void SyncBrowserVisibility(bool active);
    bool AcceptTextInput(const QString&);
    bool Collect(V2MainWindow&);
    void Remember();
    void Undo(bool redo);
    bool CheckSaved();
    void FileAction(std::string_view);
    V2MainWindow& window_;
    V2InstructionScene* view_=nullptr;
    V2InstructionSheetView* sheetView_=nullptr;
    QComboBox* pages_=nullptr;
    QComboBox* workspace_=nullptr;
    QLineEdit* title_=nullptr;
    QPointer<QLabel> hint_;
    QPointer<QWidget> settings_;
    QPointer<QListWidget> partList_;
    std::vector<InstructionPage> scenes_;
    std::vector<InstructionSheet> sheets_;
    InstructionPage source_;
    // Picker-only labels. The original asset names are shared with saved scenes.
    std::vector<QString> sourceLabels_;
    // Original drawing edges while the model picker previews a simplified illustration.
    std::vector<decltype(InstructionAsset::mesh.edges)> pickerEdges_;
    int current_=0;
    int currentSheet_=0;
    bool layoutEditing_=false;
    QFont textFont_=QFont(QString(),18);
    InstructionSheetItem pendingItem_;
    bool loading_=false,dirty_=false,choosing_=false;
    QString path_,activeTool_="move";
    QString sceneText_=QStringLiteral("1"),sheetText_;
    std::vector<bool> sourceChecks_;
    int sourceRow_=-1;
    QLayout* workspaceActions_=nullptr;
    V2InstructionSceneBrowser* sceneBrowser_=nullptr;
    bool browserActive_=false,entityDockVisible_=false;
    std::function<QString(bool)> pathChooser_;
    std::function<bool()> commitText_;
    QSize imageOutputSize_{1600,1131};
    QJsonObject before_;
    std::vector<QJsonObject> undo_,redo_;
};
