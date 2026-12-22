#pragma once
#include <QWidget>
#include "kachakacha/document/Dimension.h"
#include "kachakacha/app/SelectionEdit.h"
class V2MainWindow;
class V2RoleInput;
class QComboBox;
class QVBoxLayout;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QCheckBox;
class QPushButton;
class V2DimensionTool final : public QWidget {
public:
    static V2DimensionTool* Open(V2MainWindow&);
    explicit V2DimensionTool(V2MainWindow&);
    bool AddTarget(const kachakacha::v2::app::SelectionRef&);
    bool Commit();
    void Reset();
    void RefreshPreview();
    void Load(kachakacha::v2::base::DimensionId);
protected:
    bool eventFilter(QObject*,QEvent*) override;
    void closeEvent(QCloseEvent*) override;
private:
    void BuildUi();
    void BuildEditPanel(QVBoxLayout*);
    bool Direct() const;
    void SwitchPage();
    void ClearEdit();
    bool PickEdit(kachakacha::v2::app::SelectionRef);
    void ImportEdit();
    kachakacha::v2::app::SelectionEdit CurrentEdit() const;
    void ShowEdit(bool initialize);
    bool CommitEdit();
    QWidget *normalPanel_=nullptr, *editPanel_=nullptr;
    QComboBox *element_[3]{}, *basis_=nullptr, *pivot_=nullptr;
    QPushButton* pick_[3]{};
    QLabel *measured_=nullptr,*motion_=nullptr;
    QDoubleSpinBox* requested_=nullptr;
    QCheckBox* opposite_=nullptr;
    kachakacha::v2::app::SelectionRef refs_[3]{};
    int next_=0;
    bool editReady_=false;
    void BuildInputRoles(QVBoxLayout* layout);
    void RefreshInputRoles();
    V2RoleInput* inputRoles_[2]{};
    int activeInput_=-1;
    void TakeSelection();
    void RefreshList();
    void UpdateKind();
    V2MainWindow& window_;
    kachakacha::v2::base::DocumentId documentId_;
    kachakacha::v2::document::ReferenceDimension dimension_;
    QComboBox *kind_, *saved_;
    QDoubleSpinBox* value_;
    QCheckBox* driving_;
    QLineEdit* name_;
    QLabel* status_;
    bool placing_=false, loading_=false, fresh_=true;
};
