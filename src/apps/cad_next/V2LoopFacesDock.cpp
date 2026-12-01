#include "V2NumericSpinBox.h"
//! 「面にする」の棚。見出しは V2LoopFacesDock.h。

#include "V2LoopFacesDock.h"
#include "V2PanelFrame.h"

#include <QAbstractButton>
#include <QCheckBox>
#include <QComboBox>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLayout>
#include <QMenu>
#include <QObject>
#include <QPushButton>
#include <QString>
#include <QVBoxLayout>
#include <QWidget>
#include <QToolButton>

#include <algorithm>
#include <utility>

namespace {

//! ①〜⑳、それより先は "(21)" のように書く。
[[nodiscard]] QString CircledNumber(int number)
{
    static const QString kCircled = QStringLiteral("①②③④⑤⑥⑦⑧⑨⑩⑪⑫⑬⑭⑮⑯⑰⑱⑲⑳");
    if (number >= 1 && number <= kCircled.size()) {
        return kCircled.mid(number - 1, 1);
    }
    return QStringLiteral("(%1)").arg(number);
}


//! 行を片づける。欄の合図の中(押した欄自身のスロット)から作り直すことがあるので、
//! その場で delete せず、隠して外して deleteLater(合図を出している最中の欄を消さない)。
void Retire(QLayout* layout, QWidget* widget)
{
    if (widget == nullptr) {
        return;
    }
    widget->hide();
    if (layout != nullptr) {
        layout->removeWidget(widget);
    }
    widget->setParent(nullptr);
    widget->deleteLater();
}

//! 見えていて押せるか。作り直した直後の欄は(親が見えていても)まだ表示の合図が届いていないので、
//! isVisible ではなく「隠されていない」で見る。
[[nodiscard]] bool Usable(const QWidget* widget)
{
    return widget != nullptr && !widget->isHidden() && widget->isEnabled();
}

[[nodiscard]] bool ClickIfUsable(QAbstractButton* button)
{
    if (!Usable(button)) {
        return false;
    }
    button->click();
    return true;
}

[[nodiscard]] bool TypeIfUsable(QDoubleSpinBox* box, double value)
{
    if (!Usable(box)) {
        return false;
    }
    box->setValue(value);
    return true;
}

[[nodiscard]] bool ChooseIfUsable(QComboBox* box, int index)
{
    if (!Usable(box) || index < 0 || index >= box->count()) {
        return false;
    }
    box->setCurrentIndex(index);
    return true;
}

} // namespace

V2LoopFacesDock::V2LoopFacesDock(QWidget* parent)
    : QDockWidget(QStringLiteral("面にする"), parent)
{
    setObjectName(QStringLiteral("loopFacesDock"));
    auto* body = new QWidget(this);
    setWidget(body);
    auto* outer = new QVBoxLayout(body);
    outer->setContentsMargins(6, 6, 6, 6);
    outer->setSpacing(4);

    // 直前の操作(作ったあとに出す)。
    recentRow_ = new QWidget(body);
    auto* recentLine = new QHBoxLayout(recentRow_);
    recentLine->setContentsMargins(0, 0, 0, 0);
    recent_ = new QLabel(recentRow_);
    recent_->setWordWrap(true);
    recentLine->addWidget(recent_, 1);
    reopen_ = new QPushButton(QStringLiteral("開いて直す"), recentRow_);
    reopen_->setToolTip(QStringLiteral("1 回の取り消しで元に戻し、同じ線で構え直します。値を変えて Enter で作り直せます"));
    QObject::connect(reopen_, &QPushButton::clicked, this, [this] {
        if (reopenHandler_) {
            reopenHandler_();
        }
    });
    recentLine->addWidget(reopen_);
    recentRow_->hide();
    outer->addWidget(recentRow_);

    planBody_ = new QWidget(body);
    outer->addWidget(planBody_);
    auto* layout = new QVBoxLayout(planBody_);
    planLayout_=layout;
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);

    auto* help=new QLabel(QStringLiteral("面を作る輪郭の線を選んでください。内側の輪郭は穴、面の境界に接する輪郭は切り欠きとして扱います。"),body);
    help->setObjectName("loopFacesHelp");
    help->setWordWrap(true);layout->addWidget(help);
    layout->addWidget(MakePanelSectionTitle(body, QStringLiteral("作る面")));
    auto* facesContainer = new QWidget(body);
    facesLayout_ = new QVBoxLayout(facesContainer);
    facesLayout_->setContentsMargins(0, 0, 0, 0);
    facesLayout_->setSpacing(2);
    layout->addWidget(facesContainer);
    summary_ = new QLabel(body);
    summary_->setWordWrap(true);layout->addWidget(summary_);
    detailsToggle_=new QToolButton(body);
    detailsToggle_->setObjectName("loopFacesDetails");
    detailsToggle_->setText(QStringLiteral("詳細設定（作り方・端の補正・連続）"));
    detailsToggle_->setCheckable(true);detailsToggle_->setArrowType(Qt::RightArrow);
    detailsToggle_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    layout->addWidget(detailsToggle_);
    auto* details=new QWidget(body);auto* detailLayout=new QVBoxLayout(details);
    detailLayout->setContentsMargins(0,0,0,0);details->hide();layout->addWidget(details);
    QObject::connect(detailsToggle_,&QToolButton::toggled,details,&QWidget::setVisible);
    QObject::connect(detailsToggle_,&QToolButton::toggled,this,[this](bool open){detailsToggle_->setArrowType(open?Qt::DownArrow:Qt::RightArrow);});
    detailLayout->addWidget(MakePanelSectionTitle(body, QStringLiteral("端の許容差")));
    auto* toleranceRow = new QHBoxLayout();
    toleranceRow->addWidget(new QLabel(QStringLiteral("許容(端)"), body));
    tolerance_ = new V2NumericSpinBox(body);
    tolerance_->setObjectName(QStringLiteral("loopFacesTolerance"));
    tolerance_->setRange(0.001, 1.0);
    tolerance_->setDecimals(3);
    tolerance_->setSuffix(QStringLiteral(" mm"));
    toleranceRow->addWidget(tolerance_, 1);
    detailLayout->addLayout(toleranceRow);
    QObject::connect(tolerance_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        if (!loading_ && toleranceHandler_) {
            toleranceHandler_(value);
        }
    });

    detailLayout->addWidget(MakePanelSectionTitle(body, QStringLiteral("端の補正・交点")));
    auto* gapsContainer = new QWidget(body);
    gapsLayout_ = new QVBoxLayout(gapsContainer);
    gapsLayout_->setContentsMargins(0, 0, 0, 0);
    gapsLayout_->setSpacing(2);
    detailLayout->addWidget(gapsContainer);
    layout->addStretch(1);
    layout->addLayout(MakeCancelConfirmRow(body, &cancel_, &confirm_));
    QObject::connect(cancel_, &QPushButton::clicked, this, [this] {
        if (cancelHandler_) {
            cancelHandler_();
        }
    });
    QObject::connect(confirm_, &QPushButton::clicked, this, [this] {
        if (confirmHandler_) {
            confirmHandler_();
        }
    });
    PinToolActions(this, cancel_, confirm_);
}

void V2LoopFacesDock::SetAlternativeMethods(QMenu* menu)
{
    auto* button = new QToolButton(planBody_);
    button->setObjectName(QStringLiteral("loopFacesAlternativeMethods"));
    button->setText(QStringLiteral("別の作り方"));
    button->setPopupMode(QToolButton::InstantPopup);
    button->setMenu(menu);
    planLayout_->insertWidget(1, button, 0, Qt::AlignLeft);
}

V2LoopFacesDock::FaceRowWidgets V2LoopFacesDock::MakeFaceRow(const V2LoopFaceRow& face)
{
    auto* body = widget();
    FaceRowWidgets widgets;
    widgets.row = new QWidget(body);
    widgets.column = new QVBoxLayout(widgets.row);
    widgets.column->setContentsMargins(0, 0, 0, 0);
    widgets.column->setSpacing(1);
    auto* first = new QWidget(widgets.row);
    widgets.column->addWidget(first);
    auto* line = new QHBoxLayout(first);
    line->setContentsMargins(0, 0, 0, 0);
    widgets.number = new QLabel(CircledNumber(face.number), widgets.row);
    line->addWidget(widgets.number);
    widgets.method = new QComboBox(widgets.row);
    widgets.method->setObjectName(QStringLiteral("loopFaceMethod%1").arg(face.number));
    for (const QString& choice : face.methodChoicesJa) {
        widgets.method->addItem(choice);
    }
    widgets.method->setCurrentIndex(face.methodIndex);
    widgets.method->setVisible(detailsToggle_->isChecked());
    QObject::connect(detailsToggle_,&QToolButton::toggled,widgets.method,&QWidget::setVisible);
    line->addWidget(widgets.method, 1);
    widgets.edges = new QLabel(face.lineCount > 0 && face.lineCount != face.edgeCount
            ? QStringLiteral("辺 %1(線 %2)").arg(face.edgeCount).arg(face.lineCount)
            : QStringLiteral("辺 %1").arg(face.edgeCount),
        widgets.row);
    line->addWidget(widgets.edges);
    widgets.status = new QLabel(face.statusJa, widgets.row);
    widgets.status->setWordWrap(true);
    widgets.make = new QCheckBox(QStringLiteral("作る"), widgets.row);
    widgets.make->setChecked(face.make);
    line->addWidget(widgets.make);
    widgets.column->addWidget(widgets.status);
    if (face.styleIndex>=0) {
        auto* styleGroup=new QWidget(widgets.row);
        auto* styleLine=new QHBoxLayout(styleGroup);styleLine->setContentsMargins(0,0,0,0);
        styleGroup->setVisible(detailsToggle_->isChecked());
        QObject::connect(detailsToggle_,&QToolButton::toggled,styleGroup,&QWidget::setVisible);
        styleLine->addWidget(new QLabel(CircledNumber(face.number)+QStringLiteral("の張り方（近似）"),widgets.row));
        widgets.style=new QComboBox(widgets.row);
        widgets.style->setObjectName(QStringLiteral("loopFaceStyle%1").arg(face.number));
        widgets.style->addItem(QStringLiteral("標準"));
        widgets.style->addItem(QStringLiteral("平坦優先"));
        widgets.style->addItem(QStringLiteral("丸み優先"));
        widgets.style->addItem(QStringLiteral("滑らかなドーム（近似）"));
        widgets.style->setCurrentIndex(face.styleIndex);
        widgets.style->setEnabled(face.styleEnabled);
        widgets.style->setToolTip(QStringLiteral("同じ境界を保って比較します。滑らかなドームは断面の丸みを広げる近似です。内部ガイド・支持面G1/G2は標準などを選んでください。不要な区画は「作る」を外します。"));
        styleLine->addWidget(widgets.style,1);
        widgets.column->addWidget(styleGroup);
        widgets.applyStyle=new QPushButton(QStringLiteral("この張り方を作る曲面すべてに適用"),widgets.row);
        widgets.applyStyle->setEnabled(face.make && face.styleEnabled);
        widgets.applyStyle->setToolTip(QStringLiteral("張り方は区画ごとの設定です。「作る」が有効な四辺面・境界面に適用します。平面・ロフトや「作る」を外した区画は変更しません。"));
        widgets.column->addWidget(widgets.applyStyle);
        widgets.applyStyle->setVisible(detailsToggle_->isChecked());
        QObject::connect(detailsToggle_,&QToolButton::toggled,widgets.applyStyle,&QWidget::setVisible);
    }
    return widgets;
}

namespace {
void UpdateEdgeButton(QPushButton& button, const V2LoopEdgeCell& cell)
{
    button.setText(QStringLiteral("辺 %1 G%2").arg(cell.edge + 1).arg(std::clamp(cell.continuityIndex, 0, 2)));
    button.setEnabled(cell.allowed);
    button.setToolTip(cell.allowed
        ? cell.neighborJa + QStringLiteral("。押すと G0 → G1 → G2 と回ります(3D でその辺に置いて Tab でも)")
        : cell.neighborJa + QStringLiteral("。平面の輪には連続を付けられません(境界面に変えると付けられます)"));
}
}

//! 辺の連続の欄(隣のある辺だけ)。「辺 2 G1」を押すと G0 → G1 → G2 → G0 と回る。
//! 平面の輪では押せない(平面に連続は付かない。欄は出して、なぜ押せないかを tip で言う)。
void V2LoopFacesDock::AddEdgeLine(FaceRowWidgets& widgets, int faceIndex, const V2LoopFaceRow& face)
{
    if (face.edges.empty()) {
        return;
    }
    widgets.edgeLine = new QWidget(widgets.row);
    auto* line = new QHBoxLayout(widgets.edgeLine);
    line->setContentsMargins(18, 0, 0, 0);
    line->setSpacing(4);
    auto* caption = new QLabel(QStringLiteral("連続"), widgets.edgeLine);
    line->addWidget(caption);
    for (const V2LoopEdgeCell& cell : face.edges) {
        auto* button = new QPushButton(widgets.edgeLine);
        UpdateEdgeButton(*button, cell);
        const int edge = cell.edge;
        QObject::connect(button, &QPushButton::clicked, this, [this, faceIndex, edge] {
            if (!loading_ && continuityHandler_) {
                continuityHandler_(faceIndex, edge);
            }
        });
        line->addWidget(button);
        widgets.edgeButtons.emplace_back(edge, button);
    }
    line->addStretch(1);
    widgets.column->addWidget(widgets.edgeLine);
    widgets.edgeLine->setVisible(detailsToggle_->isChecked());
    QObject::connect(detailsToggle_,&QToolButton::toggled,widgets.edgeLine,&QWidget::setVisible);
}

V2LoopFacesDock::GapRowWidgets V2LoopFacesDock::MakeGapRow(int gap, const V2LoopGapRow& row)
{
    auto* body = widget();
    GapRowWidgets widgets;
    widgets.row = new QWidget(body);
    auto* line = new QHBoxLayout(widgets.row);
    line->setContentsMargins(0, 0, 0, 0);
    widgets.text = new QLabel(row.textJa, widgets.row);
    widgets.text->setWordWrap(true);
    line->addWidget(widgets.text, 1);
    widgets.close = new QPushButton(QStringLiteral("寄せる"), widgets.row);
    widgets.close->setEnabled(row.movable && !row.leave);
    line->addWidget(widgets.close);
    widgets.leave = new QPushButton(QStringLiteral("そのまま"), widgets.row);
    widgets.leave->setCheckable(true);
    widgets.leave->setChecked(row.leave);
    line->addWidget(widgets.leave);
    QObject::connect(widgets.close, &QPushButton::clicked, this, [this, gap] {
        if (!loading_ && closeGapHandler_) {
            closeGapHandler_(gap);
        }
    });
    QObject::connect(widgets.leave, &QPushButton::clicked, this, [this, gap] {
        if (!loading_ && leaveGapHandler_) {
            leaveGapHandler_(gap);
        }
    });
    return widgets;
}

void V2LoopFacesDock::RebuildFaceRows(const std::vector<V2LoopFaceRow>& faces)
{
    for (const FaceRowWidgets& widgets : faceRows_) {
        Retire(facesLayout_, widgets.row);
    }
    faceRows_.clear();
    for (std::size_t index = 0; index < faces.size(); ++index) {
        const V2LoopFaceRow& face = faces[index];
        FaceRowWidgets widgets = MakeFaceRow(face);
        const int faceIndex = static_cast<int>(index);
        AddEdgeLine(widgets, faceIndex, face);
        facesLayout_->addWidget(widgets.row);
        widgets.row->show();
        QObject::connect(widgets.method, &QComboBox::currentIndexChanged, this,
            [this, faceIndex](int methodIndex) {
                if (!loading_ && methodHandler_) {
                    methodHandler_(faceIndex, methodIndex);
                }
            });
        QObject::connect(widgets.make, &QCheckBox::toggled, this, [this, faceIndex](bool checked) {
            if (!loading_ && makeHandler_) {
                makeHandler_(faceIndex, checked);
            }
        });
        if (widgets.style) QObject::connect(widgets.style,&QComboBox::currentIndexChanged,this,[this,faceIndex](int style){
            if (!loading_&&styleHandler_) styleHandler_(faceIndex,style);
        });
        if(widgets.applyStyle)QObject::connect(widgets.applyStyle,&QPushButton::clicked,this,[this,faceIndex]{
            if(!loading_ && applyStyleHandler_ && static_cast<std::size_t>(faceIndex)<faceRows_.size())
                applyStyleHandler_(faceRows_[static_cast<std::size_t>(faceIndex)].style->currentIndex());
        });
        faceRows_.push_back(widgets);
    }
}

void V2LoopFacesDock::RefreshFaceRows(const std::vector<V2LoopFaceRow>& faces)
{
    const auto matches = [](const FaceRowWidgets& row, const V2LoopFaceRow& face) {
        if (bool(row.style) != (face.styleIndex >= 0)
            || row.method->count() != int(face.methodChoicesJa.size())
            || row.edgeButtons.size() != face.edges.size()) return false;
        for (int i = 0; i < row.method->count(); ++i)
            if (row.method->itemText(i) != face.methodChoicesJa[i]) return false;
        return std::equal(row.edgeButtons.begin(), row.edgeButtons.end(), face.edges.begin(),
            [](const auto& button, const auto& edge) { return button.first == edge.edge; });
    };
    if (!std::equal(faceRows_.begin(), faceRows_.end(), faces.begin(), faces.end(), matches)) {
        RebuildFaceRows(faces);
        return;
    }
    for (std::size_t i = 0; i < faces.size(); ++i) {
        const auto& face = faces[i];
        auto& row = faceRows_[i];
        row.method->setCurrentIndex(face.methodIndex);
        row.make->setChecked(face.make);
        row.status->setText(face.statusJa);
        row.edges->setText(face.lineCount > 0 && face.lineCount != face.edgeCount
            ? QStringLiteral("辺 %1(線 %2)").arg(face.edgeCount).arg(face.lineCount)
            : QStringLiteral("辺 %1").arg(face.edgeCount));
        if (row.style) {
            row.style->setCurrentIndex(face.styleIndex);
            row.style->setEnabled(face.styleEnabled);
            row.applyStyle->setEnabled(face.make && face.styleEnabled);
        }
        for (std::size_t edge = 0; edge < face.edges.size(); ++edge)
            UpdateEdgeButton(*row.edgeButtons[edge].second, face.edges[edge]);
    }
}

void V2LoopFacesDock::RebuildGapSection(const V2LoopFacesView& view)
{
    for (const GapRowWidgets& widgets : gapRows_) {
        Retire(gapsLayout_, widgets.row);
    }
    gapRows_.clear();
    for (QLabel* label : splitLabels_) {
        Retire(gapsLayout_, label);
    }
    splitLabels_.clear();
    Retire(gapsLayout_, unusedLabel_);
    unusedLabel_ = nullptr;

    auto* body = widget();
    for (std::size_t index = 0; index < view.gaps.size(); ++index) {
        GapRowWidgets widgets = MakeGapRow(static_cast<int>(index), view.gaps[index]);
        gapsLayout_->addWidget(widgets.row);
        widgets.row->show();
        gapRows_.push_back(widgets);
    }
    for (const QString& line : view.splitsJa) {
        auto* label = new QLabel(line, body);
        label->setWordWrap(true);
        gapsLayout_->addWidget(label);
        label->show();
        splitLabels_.push_back(label);
    }
    if (!view.unusedJa.isEmpty()) {
        unusedLabel_ = new QLabel(view.unusedJa, body);
        unusedLabel_->setWordWrap(true);
        gapsLayout_->addWidget(unusedLabel_);
        unusedLabel_->show();
    }
}

void V2LoopFacesDock::EnsureSelectionControls()
{
    if(selection_)return;
    auto* body=widget();
    selection_=new QLabel(body);selection_->setObjectName("loopFacesSelection");
    selection_->setWordWrap(true);planLayout_->insertWidget(1,selection_);
    wholeWires_=new QPushButton(QStringLiteral("選んだワイヤー全体を使う"),body);
    wholeWires_->setObjectName("loopFacesWholeWires");
    wholeWires_->setToolTip(QStringLiteral("3Dで選んだ線が属するワイヤーの全区間を面作成に使います。元の線の形は変更しません。"));
    planLayout_->insertWidget(2,wholeWires_);wholeWires_->hide();
    QObject::connect(wholeWires_,&QPushButton::clicked,this,[this]{if(wholeWiresHandler_)wholeWiresHandler_();});
}

void V2LoopFacesDock::ShowView(const V2LoopFacesView& view)
{
    EnsureSelectionControls();
    loading_ = true;
    recentRow_->hide();
    planBody_->show();
    tolerance_->setValue(view.joinMm);
    RefreshFaceRows(view.faces);
    RebuildGapSection(view);
    summary_->setText(view.summaryJa);
    selection_->setText(view.selectionJa);
    selection_->setVisible(!view.selectionJa.isEmpty());
    wholeWires_->setVisible(view.canUseWholeWires);
    wholeWires_->setEnabled(view.canUseWholeWires);
    int first=-1;bool different=false;
    for(const auto& face:view.faces)if(face.make && face.styleIndex>=0) {
        if(first<0)first=face.styleIndex;else different=different || first!=face.styleIndex;
    }
    if(different)summary_->setText(view.summaryJa+QStringLiteral("\n張り方が区画ごとに異なります。一括適用でそろえられます。"));
    confirm_->setEnabled(view.canConfirm);
    loading_ = false;
}

void V2LoopFacesDock::SetMethodHandler(std::function<void(int, int)> handler)
{
    methodHandler_ = std::move(handler);
}

void V2LoopFacesDock::SetMakeHandler(std::function<void(int, bool)> handler)
{
    makeHandler_ = std::move(handler);
}

void V2LoopFacesDock::SetGapHandlers(std::function<void(int)> close, std::function<void(int)> leave)
{
    closeGapHandler_ = std::move(close);
    leaveGapHandler_ = std::move(leave);
}

void V2LoopFacesDock::SetToleranceHandler(std::function<void(double)> handler)
{
    toleranceHandler_ = std::move(handler);
}

void V2LoopFacesDock::SetActionHandlers(std::function<void()> confirm, std::function<void()> cancel)
{
    confirmHandler_ = std::move(confirm);
    cancelHandler_ = std::move(cancel);
}

void V2LoopFacesDock::SetWholeWiresHandler(std::function<void()> handler)
{
    wholeWiresHandler_=std::move(handler);
}

bool V2LoopFacesDock::ClickWholeWires()
{
    return ClickIfUsable(wholeWires_);
}

QString V2LoopFacesDock::SelectionTextJa() const
{
    return selection_?selection_->text():QString();
}

bool V2LoopFacesDock::ClickConfirm()
{
    return ClickIfUsable(confirm_);
}

bool V2LoopFacesDock::ClickCancel()
{
    return ClickIfUsable(cancel_);
}

bool V2LoopFacesDock::ClickCloseGap(int gap)
{
    detailsToggle_->setChecked(true);
    if (gap < 0 || gap >= static_cast<int>(gapRows_.size())) {
        return false;
    }
    return ClickIfUsable(gapRows_[static_cast<std::size_t>(gap)].close);
}

bool V2LoopFacesDock::ClickLeaveGap(int gap)
{
    detailsToggle_->setChecked(true);
    if (gap < 0 || gap >= static_cast<int>(gapRows_.size())) {
        return false;
    }
    return ClickIfUsable(gapRows_[static_cast<std::size_t>(gap)].leave);
}

bool V2LoopFacesDock::ChooseMethod(int face, int methodIndex)
{
    detailsToggle_->setChecked(true);
    if (face < 0 || face >= static_cast<int>(faceRows_.size())) {
        return false;
    }
    return ChooseIfUsable(faceRows_[static_cast<std::size_t>(face)].method, methodIndex);
}

bool V2LoopFacesDock::ToggleMake(int face)
{
    if (face < 0 || face >= static_cast<int>(faceRows_.size())) {
        return false;
    }
    return ClickIfUsable(faceRows_[static_cast<std::size_t>(face)].make);
}

bool V2LoopFacesDock::TypeTolerance(double joinMm)
{
    detailsToggle_->setChecked(true);
    return TypeIfUsable(tolerance_, joinMm);
}

void V2LoopFacesDock::ShowRecent(const QString& textJa)
{
    recent_->setText(textJa);
    recentRow_->show();
    planBody_->hide();
}

void V2LoopFacesDock::HideRecent()
{
    recent_->setText(QString());
    recentRow_->hide();
    planBody_->show();
}

void V2LoopFacesDock::SetReopenHandler(std::function<void()> handler)
{
    reopenHandler_ = std::move(handler);
}

bool V2LoopFacesDock::ClickReopen()
{
    if (recentRow_->isHidden() || !reopenHandler_) {
        return false;
    }
    reopenHandler_();
    return true;
}

QString V2LoopFacesDock::RecentTextJa() const
{
    return recent_->text();
}

void V2LoopFacesDock::SetContinuityHandler(std::function<void(int, int)> handler)
{
    continuityHandler_ = std::move(handler);
}

bool V2LoopFacesDock::CycleContinuity(int face, int edge)
{
    detailsToggle_->setChecked(true);
    if (face < 0 || face >= static_cast<int>(faceRows_.size())) {
        return false;
    }
    for (const auto& [index, button] : faceRows_[static_cast<std::size_t>(face)].edgeButtons) {
        if (index == edge) {
            return ClickIfUsable(button);
        }
    }
    return false;
}

QString V2LoopFacesDock::EdgeCellTextJa(int face, int edge) const
{
    if (face < 0 || face >= static_cast<int>(faceRows_.size())) {
        return QString();
    }
    for (const auto& [index, button] : faceRows_[static_cast<std::size_t>(face)].edgeButtons) {
        if (index == edge) {
            return button->text();
        }
    }
    return QString();
}

int V2LoopFacesDock::FaceRowCount() const
{
    return static_cast<int>(faceRows_.size());
}

int V2LoopFacesDock::GapRowCount() const
{
    return static_cast<int>(gapRows_.size());
}

QString V2LoopFacesDock::FaceRowTextJa(int face) const
{
    if (face < 0 || face >= static_cast<int>(faceRows_.size())) {
        return QString();
    }
    const FaceRowWidgets& widgets = faceRows_[static_cast<std::size_t>(face)];
    QString text = widgets.number->text() + QStringLiteral(" ") + widgets.method->currentText()
        + QStringLiteral("  ") + widgets.edges->text();
    if(widgets.style)text+=QStringLiteral("  ")+widgets.style->currentText();
    if (!widgets.status->text().isEmpty()) {
        text += QStringLiteral("  ") + widgets.status->text();
    }
    if (widgets.style) text += QStringLiteral("  ") + widgets.style->currentText();
    return text;
}

QString V2LoopFacesDock::GapRowTextJa(int gap) const
{
    if (gap < 0 || gap >= static_cast<int>(gapRows_.size())) {
        return QString();
    }
    return gapRows_[static_cast<std::size_t>(gap)].text->text();
}

QString V2LoopFacesDock::SummaryTextJa() const
{
    return summary_->text();
}

QString V2LoopFacesDock::SplitTextJa() const
{
    QString text;
    for (const QLabel* label : splitLabels_) {
        text += (text.isEmpty() ? QString() : QStringLiteral("\n")) + label->text();
    }
    return text;
}

bool V2LoopFacesDock::ConfirmEnabled() const
{
    return confirm_ != nullptr && confirm_->isEnabled();
}

double V2LoopFacesDock::JoinToleranceValue() const
{
    return tolerance_ != nullptr ? tolerance_->value() : 0.0;
}

void V2LoopFacesDock::SetProgressText(const QString& text)
{
    summary_->setText(text);
    summary_->repaint();
}

void V2LoopFacesDock::SetStyleHandler(std::function<void(int,int)> handler)
{
    styleHandler_=std::move(handler);
}

void V2LoopFacesDock::SetApplyStyleHandler(std::function<void(int)> handler)
{
    applyStyleHandler_=std::move(handler);
}

bool V2LoopFacesDock::ChooseStyle(int face,int style)
{
    detailsToggle_->setChecked(true);
    return face>=0&&face<static_cast<int>(faceRows_.size())&&ChooseIfUsable(faceRows_[static_cast<std::size_t>(face)].style,style);
}

bool V2LoopFacesDock::ClickApplyStyleToAll(int face)
{
    detailsToggle_->setChecked(true);
    if(face<0 || static_cast<std::size_t>(face)>=faceRows_.size())return false;
    return ClickIfUsable(faceRows_[static_cast<std::size_t>(face)].applyStyle);
}
