#pragma once
#include <QWidget>
#include <QPointer>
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
class QFrame;
class QMouseEvent;
class V2DimensionTool final : public QWidget {
public:
    static V2DimensionTool* Open(V2MainWindow&);
    explicit V2DimensionTool(V2MainWindow&);
    bool AddTarget(const kachakacha::v2::app::SelectionRef&);
    bool Commit();
    void Reset();
    void RefreshPreview();
    void Load(kachakacha::v2::base::DimensionId);
    static bool EditAt(V2MainWindow&,QMouseEvent*);
    QString GuideText() const;
protected:
    bool eventFilter(QObject*,QEvent*) override;
    void closeEvent(QCloseEvent*) override;
    void hideEvent(QHideEvent*) override;
private:
    bool PickCanvas(kachakacha::v2::app::SelectionRef);
    bool PickSecond(kachakacha::v2::app::SelectionRef);
    bool CanvasEvent(QMouseEvent*);
    void PlaceAt(const QPointF&);
    void ChooseKind(int);
    void BeginInput(const QPointF&);
    void CloseInput();
    void ApplyInput();
    void EditLabel(kachakacha::v2::base::DimensionId,const QPointF&);
    void ToggleAutomatic(bool);
    void DetectProjection(const QPointF&);
    QCheckBox* automatic_=nullptr;
    QPointer<QFrame> editor_;
    QLineEdit* field_=nullptr;
    std::vector<kachakacha::v2::app::SelectionRef> picked_;
    bool canProject_=false;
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
