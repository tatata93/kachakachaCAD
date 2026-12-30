#include "V2OperationPanelHost.h"
#include "V2DimensionTool.h"
#include "V2ToolSelection.h"
#include "V2OffsetTool.h"
//! 道具の Enter / Esc を、窓のところで受ける(オーナー指示 2026-09-15 §14)。
//!
//! これまで Enter と Esc は `V2Viewport::keyPressEvent` にしか無かった。
//! 3D画面にキーボードの焦点が無いと届かないので、右の欄へ数字を打った直後の
//! Enter は何も起きなかった。**直すには 3D を一度クリックするしかなく、
//! そのクリックで選択が変わる。**
//!
//! ここでは窓が合図を先に受け取る。焦点がどこにあっても同じように効く。
//!
//! 数値欄との取り合いは、次の1つの決まりで解く。
//!
//!   - 欄の中で Enter を押し、**値が変わった** → その値を入れて下見を作り直す。確定しない。
//!   - 欄の中で Enter を押し、**値が変わっていない** → 確定する。
//!   - 欄の外で Enter → 確定する。
//!
//! 「打った値は必ず一度、下見で見える」ようになる。見ていない値で作らない
//! (オーナー指示 §9)。

#include "V2MainWindow.h"
#include "V2EntityTree.h"
#include "V2ThickenPreviewState.h"
#include "V2GeometryJob.h"
#include "V2GptSurfaceTool.h"
#include "V2GptFabricationTool.h"
#include "V2EdgeFinishTool.h"
#include "V2LoopFacesTool.h"
#include "V2ShellSplitTool.h"
#include "V2SolidTool.h"
#include "V2SurfaceEditTool.h"

#include "V2Viewport.h"

#include "kachakacha/app/ShelfLayout.h"
#include "kachakacha/app/ToolKeys.h"

#include <QAbstractSpinBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QPointer>
#include <QPoint>
#include <QToolTip>
#include <QApplication>
#include <QEvent>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMainWindow>
#include <QObject>
#include <QString>
#include <QWidget>

namespace {

bool ComboField(QObject* target)
{
    for(auto* widget=qobject_cast<QWidget*>(target);widget;widget=widget->parentWidget())
        if(qobject_cast<QComboBox*>(widget))return true;
    return false;
}
bool ComboOwnsKey(QObject* target,int key)
{
    if(!target||(key!=Qt::Key_Return&&key!=Qt::Key_Enter&&key!=Qt::Key_Escape))return false;
    auto* widget=qobject_cast<QWidget*>(target);auto* focus=QApplication::focusWidget();
    return QApplication::activePopupWidget()||ComboField(target)
        ||(widget&&ComboField(focus)&&widget->isAncestorOf(focus));
}

//! その相手が、道具の棚の中の「打ち込む欄」か。
[[nodiscard]] bool IsTypingField(QObject* target)
{
    return dynamic_cast<QAbstractSpinBox*>(target) != nullptr
        || dynamic_cast<QLineEdit*>(target) != nullptr;
}

// Delay valueChanged until a complete number is committed, including child line edits.
QDoubleSpinBox* NumericField(QObject* target)
{
    if(auto* spin=dynamic_cast<QDoubleSpinBox*>(target))return spin;
    return target ? dynamic_cast<QDoubleSpinBox*>(target->parent()) : nullptr;
}
bool CommitNumericEntry(QObject* target,int key)
{
    auto* field=NumericField(target);
    if(!field || (key!=Qt::Key_Return&&key!=Qt::Key_Enter))return false;
    if(!field->hasAcceptableInput()){
        QToolTip::showText(field->mapToGlobal(QPoint(0,field->height())),QStringLiteral("入力を完成させてください。範囲：%1 ～ %2").arg(field->minimum()).arg(field->maximum()),field);
        return true;
    }
    const double before=field->value();QPointer<QDoubleSpinBox> alive(field);
    field->interpretText();
    if(!alive)return true;
    if(field->value()==before)return false;
    field->editingFinished();
    return true; // First Enter applies the value and previews; the next confirms the tool.
}

bool HandleFabricationKey(V2MainWindow& window,V2FabricationDock* dock,int key)
{
    if(!dock)return false;
    if(key==Qt::Key_Escape)window.ForgetPendingPartition();
    return dock->HandleKey(key);
}

bool HandleDirectionPickKey(V2Viewport* viewport, int key)
{
    if (!viewport || !viewport->DirectionPickPending()) return false;
    if (key == Qt::Key_Escape) {
        viewport->CancelPointPick();
        return true;
    }
    return key == Qt::Key_Return || key == Qt::Key_Enter;
}

bool ContainsWidget(const QWidget* panel, const QWidget* widget)
{
    return panel && widget && (panel == widget || panel->isAncestorOf(widget));
}

} // namespace

//! いま Enter と Esc を引き受ける道具が動いているか。
//! 押し出しと「面を作る」。どちらも右の棚で入力してから Enter で確定する。
bool V2MainWindow::ToolWantsConfirmKeys() const
{
    if (viewport_ == nullptr) {
        return false;
    }
    return (operationHost_ && dynamic_cast<V2OffsetTool*>(operationHost_->TemporaryPage()))
        || !pendingCommandId_.empty() || viewport_->ExtrudeHandleShown()
        || surfaceShelfShown_ || approxShelfShown_ || booleanShelfShown_
        || thicken_->shelfShown || session_->CurrentTool() == kachakacha::v2::modeling::DrawingTool::ChamferOrFilletPair
        || ShelfShown(kachakacha::v2::app::Shelf::WorkPlane)
        || ShelfShown(kachakacha::v2::app::Shelf::Array)
        || (surfaceEdit_ != nullptr && surfaceEdit_->Active())
        || (loopFaces_ != nullptr && loopFaces_->Active())
        || OwnedToolShelf() != kachakacha::v2::app::Shelf::None;
}

bool V2MainWindow::HandleWorkPlaneToolKey(int key, QObject* target)
{
    if (key == Qt::Key_Escape) {
        viewport_->SetSelection(kachakacha::v2::app::SelectionSet{});
        workPlanePreviewShown_ = false;
        viewport_->HideToolPreview();
        SetStatus(QStringLiteral("作業面: 入力と下見を取り消しました。作り方と設定は維持します。"));
        return true;
    }
    if (key != Qt::Key_Return && key != Qt::Key_Enter) return false;
    if (auto* field = dynamic_cast<QAbstractSpinBox*>(target)) field->interpretText();
    if (!workPlaneDock_->CanCreate()) {
        SetStatus(workPlaneDock_->NeedsText());
        return true;
    }
    CreateWorkPlaneFromDock();
    return true;
}

bool V2MainWindow::HandleToolKey(int key, QObject* target)
{
    if(ComboOwnsKey(target,key))return false;
    if (HandleDirectionPickKey(viewport_, key)) return true;
    if(viewport_&&V2ToolSelection::Active(*viewport_))return V2ToolSelection::Key(*viewport_,key,IsTypingField(target));
    if (ContainsWidget(gridDock_, qobject_cast<QWidget*>(target)) || ContainsWidget(gridDock_, QApplication::focusWidget())) return false;
    if (viewport_ && viewport_->ReferencePickPending()) {
        if (key == Qt::Key_Escape) { viewport_->CancelReferencePick(); return true; }
        if (key == Qt::Key_Return || key == Qt::Key_Enter) {
            SetStatus(QStringLiteral("参照を選択中です。3Dビューで強調された対象をクリックしてください。Tabで候補切替、Escで選択だけ取消。"));
            return true;
        }
    }
    if (CommitNumericEntry(target,key)) return true;
    if (V2OffsetTool::Key(*this,key)) return true;
    if (viewport_ == nullptr) {
        return false;
    }
    if (ShelfShown(kachakacha::v2::app::Shelf::WorkPlane) && HandleWorkPlaneToolKey(key, target)) return true;
    if (gptFabrication_ != nullptr && gptFabrication_->HandleKey(key)) { return true; }
    if (gptSurface_ != nullptr && gptSurface_->HandleKey(key)) { return true; }
    if (!pendingCommandId_.empty()) {
        if (key == Qt::Key_Escape) {
            const QString label = PendingCommandLabel();
            viewport_->CancelTool();
            viewport_->SetSelection(kachakacha::v2::app::SelectionSet{});
            SetStatus(label + QStringLiteral(": 入力を取り消しました。対象を選んで続けられます。"));
            return true;
        }
        if (key == Qt::Key_Return || key == Qt::Key_Enter) {
            ConfirmPendingCommand();
            return true;
        }
    }
    if (viewport_->ExtrudeHandleShown()) {
        return HandleExtrudeToolKey(key, target);
    }
    if (surfaceShelfShown_) {
        return HandleSurfaceToolKey(key);
    }
    if (approxShelfShown_) {
        // 近似も同じ。打ち込む欄との取り合いは無い。Enter は確定、Esc はやめる。
        if (key == Qt::Key_Escape) {
            EndApprox(true);
            SetStatus(QStringLiteral("近似: やめました。何も作っていません。"));
            return true;
        }
        if (key == Qt::Key_Return || key == Qt::Key_Enter) {
            RunFabricationCreate();
            return true;
        }
    }
    if (HandleFabricationKey(*this,fabricationDock_,key)) return true;
    if (partDock_ != nullptr && partDock_->HandleKey(key)) return true;
    if (HandleCornerToolKey(key)) {
        return true;
    }
    if (loopFaces_ != nullptr && loopFaces_->Active() && loopFaces_->HandleKey(key)) {
        return true;
    }
    if (booleanShelfShown_) {
        if (key == Qt::Key_Escape) {
            EndBoolean(true);
            SetStatus(QStringLiteral("足す・引く: やめました。何も作っていません。"));
            return true;
        }
        if (key == Qt::Key_Return || key == Qt::Key_Enter) {
            ConfirmBoolean();
            return true;
        }
    }
    if (thicken_->shelfShown) {
        return HandleThickenToolKey(key, target);
    }
    if (surfaceEdit_ != nullptr && surfaceEdit_->Active()) {
        return surfaceEdit_->HandleKey(key);
    }
    // 立体を作る。角度の欄は打つたびに下見を作り直すので、打ちかけの取り合いは無い。
    if (solidTool_ != nullptr && solidTool_->Active()) {
        return solidTool_->HandleKey(key);
    }
    if (edgeFinishTool_ != nullptr && edgeFinishTool_->Active()) {
        return edgeFinishTool_->HandleKey(key);
    }
    if (shellSplitTool_ != nullptr && shellSplitTool_->Active()) {
        return shellSplitTool_->HandleKey(key);
    }
    if (ShelfShown(kachakacha::v2::app::Shelf::Array)) {
        // 配列の棚(D-23)。打ち込む欄との取り合いは無い。Enter は確定、Esc はやめる。
        if (key == Qt::Key_Escape) {
            SetStatus(QStringLiteral("配列: 道具はそのままです。対象や条件を選び直せます。"));
            return true;
        }
        if (key == Qt::Key_Return || key == Qt::Key_Enter) {
            ConfirmArray();
            return true;
        }
    }
    return false;
}

//! 「厚み」の Enter / Esc。厚み(mm)の欄だけ、打ちかけの字を確かめる取り合いがある
//! (押し出しと同じ決まり。値が変わっていれば下見だけ作り直し、確定は次の Enter で)。
bool V2MainWindow::HandleThickenToolKey(int key, QObject* target)
{
    using kachakacha::v2::app::ToolKeyAction;
    kachakacha::v2::app::ToolKeyContext context;
    context.previewActive = true;
    if (key == Qt::Key_Escape) {
        if (kachakacha::v2::app::ActionForCancelKey(context) != ToolKeyAction::Cancel) {
            return false;
        }
        EndThicken(true);
        SetStatus(QStringLiteral("厚み: やめました。何も作っていません。"));
        return true;
    }
    if (key != Qt::Key_Return && key != Qt::Key_Enter) {
        return false;
    }
    context.inTypingField = IsTypingField(target);
    if (context.inTypingField) {
        // 打ちかけの字を、まず値にする。変わったかどうかは入力の厚みで見る。
        const double before = thicken_->input.thicknessMm;
        if (auto* spin = dynamic_cast<QAbstractSpinBox*>(target); spin != nullptr) {
            spin->interpretText();
        }
        context.valueChanged = thicken_->input.thicknessMm != before;
    }
    if (kachakacha::v2::app::ActionForConfirmKey(context) == ToolKeyAction::CommitValueAndWait) {
        SetStatus(QStringLiteral("厚み: %1 mm にしました。"
                                 "下見のとおりでよければ、もう一度 Enter で確定します。")
                .arg(thicken_->input.thicknessMm));
        return true;
    }
    ConfirmThicken();
    return true;
}

//! 「面を作る」の Enter / Esc(§12・§14)。
//!
//! ここには打ち込む欄との取り合いが無い。距離のような数値を打つ欄が無く、
//! 入力はどれも押して選ぶものだからである。Enter は素直に確定にする。
bool V2MainWindow::HandleSurfaceToolKey(int key)
{
    if (key == Qt::Key_Escape) {
        EndSurfacePreview(true);
        SetStatus(QStringLiteral("面を作る: やめました。何も作っていません。"));
        return true;
    }
    if (key != Qt::Key_Return && key != Qt::Key_Enter) {
        return false;
    }
    ConfirmSurface();
    return true;
}

bool V2MainWindow::HandleExtrudeToolKey(int key, QObject* target)
{
    using kachakacha::v2::app::ToolKeyAction;
    kachakacha::v2::app::ToolKeyContext context;
    context.previewActive = true;   // ここへ来た時点で動いている
    if (key == Qt::Key_Escape) {
        if (kachakacha::v2::app::ActionForCancelKey(context) != ToolKeyAction::Cancel) {
            return false;
        }
        EndExtrudePreview(true);
        SetStatus(QStringLiteral("押し出し: やめました。"));
        return true;
    }
    if (key != Qt::Key_Return && key != Qt::Key_Enter) {
        return false;
    }
    context.inTypingField = IsTypingField(target);
    if (context.inTypingField) {
        // 打ちかけの字を、まず値にする。変わったかどうかは下見の距離で見る。
        const double before = viewport_->ExtrudeHandleDistanceMm();
        if (auto* spin = dynamic_cast<QAbstractSpinBox*>(target); spin != nullptr) {
            spin->interpretText();
        }
        context.valueChanged = viewport_->ExtrudeHandleDistanceMm() != before;
    }
    if (kachakacha::v2::app::ActionForConfirmKey(context)
        == ToolKeyAction::CommitValueAndWait) {
        SetStatus(QStringLiteral("押し出し: %1 mm にしました。"
                                 "下見のとおりでよければ、もう一度 Enter で確定します。")
                .arg(viewport_->ExtrudeHandleDistanceMm()));
        return true;
    }
    ConfirmExtrude();
    return true;
}

bool V2MainWindow::eventFilter(QObject* target, QEvent* event)
{
    if(viewport_&&V2ToolSelection::Active(*viewport_)&&event&&event->type()==QEvent::MouseButtonPress)
        if(auto* widget=qobject_cast<QWidget*>(target);widget&&operationHost_&&operationHost_->isAncestorOf(widget)){
            const auto* notice=operationHost_->findChild<QWidget*>("toolSelectionNotice");
            if(!notice||(widget!=notice&&!notice->isAncestorOf(widget)))V2ToolSelection::End(*viewport_);
        }
    if(event && (event->type()==QEvent::Polish || event->type()==QEvent::FocusIn || event->type()==QEvent::KeyPress))
        if(auto* field=NumericField(target))field->setKeyboardTracking(false);
    if(V2GeometryJob::Active()) {
        if(event&&event->type()==QEvent::KeyPress&&static_cast<QKeyEvent*>(event)->key()==Qt::Key_Escape
            &&thicken_->refreshing) {V2GeometryJob::CancelPreview(this);return true;}
        if(event&&event->type()==QEvent::KeyPress) {
            const auto key=static_cast<QKeyEvent*>(event)->key();
            if(CommitNumericEntry(target,key))return true;
            if(NumericField(target)&&(key==Qt::Key_Return||key==Qt::Key_Enter))return true;
        }
        return QMainWindow::eventFilter(target,event);
    }
    if(auto* widget=qobject_cast<QWidget*>(target);widget&&widget->window()!=this)
        return QMainWindow::eventFilter(target,event);
    if(QApplication::activeModalWidget())return QMainWindow::eventFilter(target,event);
    if (target==viewport_ && event && event->type()==QEvent::MouseButtonDblClick
        && V2DimensionTool::EditAt(*this,static_cast<QMouseEvent*>(event)))return true;
    // Inline tree labels own Enter/Esc even while a modeling tool is armed.
    if(entityTree_) {
        const auto inTree=[this](QWidget* field){return field&&IsTypingField(field)&&entityTree_->isAncestorOf(field);};
        if(inTree(qobject_cast<QWidget*>(target))||inTree(QApplication::focusWidget()))
            return QMainWindow::eventFilter(target,event);
    }
    if (event != nullptr && event->type() == QEvent::KeyPress) {
        auto* key = static_cast<QKeyEvent*>(event);
        // A viewport can receive the first key before the menu shortcuts become active.
        if(target==viewport_ && viewport_ && session_ && operationHost_ && !key->isAutoRepeat()
            && key->key()==Qt::Key_D && (key->modifiers()==Qt::NoModifier || key->modifiers()==Qt::ShiftModifier)
            && session_->CurrentTool()==kachakacha::v2::modeling::DrawingTool::Select
            && !operationHost_->HasTemporaryPage() && !ToolWantsConfirmKeys() && !V2ToolSelection::Active(*viewport_)) {
            RunCommand(key->modifiers()==Qt::ShiftModifier?"draw.point":"dimension.open");
            return true;
        }
        if (HandleToolKey(key->key(), target)) {
            return true;   // ここで受け止めた。欄や画面へは渡さない。
        }
    }
    return QMainWindow::eventFilter(target, event);
}
