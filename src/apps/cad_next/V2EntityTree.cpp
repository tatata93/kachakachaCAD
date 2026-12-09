#include "V2EntityTree.h"
#include <QPoint>
#include <QAccessible>
#include <QAccessibleTableModelChangeEvent>
#include <QAbstractItemModel>
#include <QItemSelection>

#include <QAbstractItemView>
#include <QContextMenuEvent>
#include <QEvent>
#include <QModelIndex>
#include <QScopedValueRollback>
#include <QTreeWidget>
#include <QWidget>
#include <QDropEvent>
#include <QTreeWidgetItem>
#include <QScrollBar>
#include <QTreeWidgetItemIterator>
#include <QVariant>
#include <QString>
#include <QTimer>
#include <QSignalBlocker>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QKeySequence>
#include <QMouseEvent>
#include <QPainter>
#include <QStyleOptionViewItem>
#include <QStyle>
#include <QRect>
#include <QObject>
#include <QPersistentModelIndex>
#include <utility>

namespace {
bool HasExpansionState(const QTreeWidgetItem* item) {
    const auto key=V2EntityTree::KeyOf(item);
    return item->childCount()>0||key.contains("/section:")||key.startsWith("group:")||key=="document";
}
void InvalidateAccessibleRows(QTreeWidget& tree) {
    // Qt's tree accessibility cache is keyed by flattened row number. Clients
    // can query it while accessibility is inactive; Qt then skips its normal
    // model notifications. Never leave old row/index pairs live after a change.
    if(auto* accessible=QAccessible::queryAccessibleInterface(&tree))
        if(auto* table=accessible->tableInterface()) {
            QAccessibleTableModelChangeEvent reset(&tree,QAccessibleTableModelChangeEvent::ModelReset);
            table->modelChange(&reset);
        }
}
}

V2EntityTree::V2EntityTree(QWidget* parent) : QTreeWidget(parent)
{
    setDragEnabled(true);
    setAcceptDrops(true);
    setDropIndicatorShown(true);
    // 木の中だけで動かす。外から落ちてくるものは受けない。
    setDragDropMode(QAbstractItemView::InternalMove);
    setExpandsOnDoubleClick(false);setAutoExpandDelay(650);
    setEditTriggers(QAbstractItemView::EditKeyPressed);
    const auto rowsChanged=[this]{InvalidateAccessibleRows(*this);};
    const auto foldChanged=[this,rowsChanged]{rowsChanged();RefreshSelectionHints();};
    QObject::connect(this,&QTreeWidget::expanded,this,foldChanged);
    QObject::connect(this,&QTreeWidget::collapsed,this,foldChanged);
    QObject::connect(selectionModel(),&QItemSelectionModel::selectionChanged,this,[this]{RefreshSelectionHints();});
    QObject::connect(model(),&QAbstractItemModel::modelAboutToBeReset,this,rowsChanged);
    QObject::connect(model(),&QAbstractItemModel::modelReset,this,rowsChanged);
    QObject::connect(model(),&QAbstractItemModel::rowsAboutToBeRemoved,this,rowsChanged);
    QObject::connect(model(),&QAbstractItemModel::rowsRemoved,this,rowsChanged);
    QObject::connect(model(),&QAbstractItemModel::rowsInserted,this,rowsChanged);
    QObject::connect(model(),&QAbstractItemModel::rowsMoved,this,rowsChanged);
    QObject::connect(model(),&QAbstractItemModel::layoutChanged,this,rowsChanged);
    QObject::connect(this,&QTreeWidget::itemChanged,this,[this](auto* item,int column){
        if(column!=0||!item)return;const auto key=KeyOf(item);if(key.isEmpty())return;
        changes_.insert_or_assign(key,Change{item->text(0),item->checkState(0)});
        if(changeQueued_)return;changeQueued_=true;QTimer::singleShot(0,this,[this]{FlushChanges();});
    });
}

void V2EntityTree::SetDropHandler(
    std::function<void(const std::vector<QTreeWidgetItem*>&, QTreeWidgetItem*)> handler)
{
    dropHandler_ = std::move(handler);
}

void V2EntityTree::DropOnto(const std::vector<QTreeWidgetItem*>& moved,
    QTreeWidgetItem* onto)
{
    if (dropHandler_) {
        dropHandler_(moved, onto);
    }
}

void V2EntityTree::dropEvent(QDropEvent* event)
{
    // Qt に行を動かさせない。動かしても、次に文書から作り直したときに戻る。
    // 「動いたように見えたのに戻る」は、いちばん分かりにくい失敗である。
    std::vector<QTreeWidgetItem*> moved;
    const auto chosen = selectedItems();
    moved.reserve(static_cast<std::size_t>(chosen.size()));
    for (QTreeWidgetItem* item : chosen) {
        moved.push_back(item);
    }
    QTreeWidgetItem* onto = itemAt(event->position().toPoint());
    event->setDropAction(Qt::IgnoreAction);
    event->accept();
    DropOnto(moved, onto);
}

void V2EntityTree::Key(QTreeWidgetItem* item, const QString& key) {
    item->setData(0, Qt::UserRole + 23, key);
}
QString V2EntityTree::KeyOf(const QTreeWidgetItem* item) {
    return item ? item->data(0, Qt::UserRole + 23).toString() : QString();
}
void V2EntityTree::BeginRebuild(const QString& documentId) {
    InvalidateAccessibleRows(*this);
    if(documentId_ != documentId) {
        expanded_.clear(); beforeFilter_.clear(); filter_.clear(); documentId_=documentId;
        currentKey_.clear();selectedKeys_.clear();rows_.clear();changes_.clear();scroll_=0; return;
    }
    for(QTreeWidgetItemIterator it(this); *it; ++it) {
        const auto key=KeyOf(*it);
        if(!key.isEmpty()&&HasExpansionState(*it))expanded_[key]=(*it)->isExpanded();
    }
    scroll_=verticalScrollBar()->value();
    currentKey_=KeyOf(currentItem());selectedKeys_.clear();
    for(auto* item:selectedItems())selectedKeys_.insert(KeyOf(item));rows_.clear();
}
void V2EntityTree::EndRebuild() {
    QItemSelection selected;
    for(QTreeWidgetItemIterator it(this); *it; ++it) {
        const auto key=KeyOf(*it);
        rows_.insert_or_assign(key,QPersistentModelIndex(indexFromItem(*it)));
        if(selectedKeys_.contains(key)) {
            const auto index=indexFromItem(*it);selected.select(index,index);
        }
    }
    selectionModel()->select(selected,QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);
    if(auto* item=FindKey(currentKey_))setCurrentItem(item,0,QItemSelectionModel::NoUpdate);
    // Qt reveals a restored current row by expanding its parents. Restore the
    // user's folds after that selection, including folds above the current row.
    for(QTreeWidgetItemIterator it(this); *it; ++it) {
        const auto found=expanded_.find(KeyOf(*it));
        (*it)->setExpanded(found==expanded_.end() || found->second);
    }
    RefreshAccessibleLayout();
    verticalScrollBar()->setValue(scroll_);
}
void V2EntityTree::RefreshAccessibleLayout() {
    // Do not override doItemsLayout: a cell's rect()/state() can invoke it.
    // Resetting the cache there would delete that cell during its own query.
    // Finish this explicit mutation before a client can fetch new cell objects.
    InvalidateAccessibleRows(*this);
    QTreeWidget::doItemsLayout();
    InvalidateAccessibleRows(*this);
    RefreshSelectionHints();
}

void V2EntityTree::RefreshSelectionHints()
{
    std::map<QString,int> next;
    std::set<std::pair<QString,QString>> counted;
    // The selection model includes descendants of collapsed rows. Search
    // hides rows explicitly, so a filtered-out selection does not add a badge.
    for(const auto& index:selectionModel()->selectedRows(0)) {
        const auto* item=itemFromIndex(index);
        const auto identity=KeyOf(item);
        if(!item||item->isHidden()||!identity.startsWith(QStringLiteral("entity:")))continue;
        const QTreeWidgetItem* visibleFold=nullptr;
        for(auto* parent=item->parent();parent;parent=parent->parent()) {
            if(parent->isHidden()){visibleFold=nullptr;break;}
            if(!parent->isExpanded())visibleFold=parent;
        }
        const auto key=KeyOf(visibleFold);
        if(!key.isEmpty()&&counted.emplace(key,identity).second)++next[key];
    }
    if(next==selectionHints_)return;
    selectionHints_=std::move(next);
    viewport()->update();
}

int V2EntityTree::SelectedDescendantCount(const QTreeWidgetItem* item) const
{
    const auto found=selectionHints_.find(KeyOf(item));
    return found==selectionHints_.end()?0:found->second;
}

void V2EntityTree::drawRow(QPainter* painter,const QStyleOptionViewItem& option,
    const QModelIndex& index) const
{
    QTreeWidget::drawRow(painter,option,index);
    if(selectionHints_.empty())return;
    const int count=SelectedDescendantCount(itemFromIndex(index));
    if(count==0)return;
    const auto label=QStringLiteral("選択%1件").arg(count);
    const int width=option.fontMetrics.horizontalAdvance(label)+12;
    const auto row=option.rect.intersected(viewport()->rect());
    const QRect badge(row.right()-width-3,row.top()+1,width,row.height()-2);
    painter->save();
    painter->setClipRect(row,Qt::IntersectClip);
    painter->fillRect(badge,option.palette.highlight());
    painter->setPen(option.palette.highlightedText().color());
    painter->setFont(option.font);
    painter->drawText(badge,Qt::AlignCenter,label);
    painter->restore();
}
std::map<QString,bool> V2EntityTree::ExpansionState() const {
    std::map<QString,bool> state;
    for(QTreeWidgetItemIterator it(const_cast<V2EntityTree*>(this));*it;++it) {
        const auto key=KeyOf(*it);
        if(key.isEmpty()||!HasExpansionState(*it))continue;
        const auto before=beforeFilter_.find(key);
        state[key]=!filter_.isEmpty()&&before!=beforeFilter_.end()?before->second:(*it)->isExpanded();
    }
    return state;
}
void V2EntityTree::RestoreExpansionState(const std::map<QString,bool>& state) {
    const QSignalBlocker block(this);
    const bool updates=updatesEnabled();setUpdatesEnabled(false);
    expanded_=state;beforeFilter_.clear();filter_.clear();
    for(QTreeWidgetItemIterator it(this);*it;++it) {
        const auto key=KeyOf(*it);
        if(key.isEmpty()||!HasExpansionState(*it))continue;
        const auto saved=state.find(key);
        (*it)->setExpanded(saved==state.end()||saved->second);
    }
    RefreshAccessibleLayout();setUpdatesEnabled(updates);
}
bool V2EntityTree::BeginFilter(const QString& term) {
    if(term==filter_)return false;
    if(filter_.isEmpty()&&!term.isEmpty()) {
        beforeFilter_.clear();
        for(QTreeWidgetItemIterator it(this); *it; ++it)
            if(!KeyOf(*it).isEmpty()&&HasExpansionState(*it))beforeFilter_[KeyOf(*it)]=(*it)->isExpanded();
    }
    if(term.isEmpty()) {
        for(QTreeWidgetItemIterator it(this); *it; ++it) {
            const auto found=beforeFilter_.find(KeyOf(*it));
            if(found!=beforeFilter_.end())(*it)->setExpanded(found->second);
        }
        beforeFilter_.clear();
    }
    filter_=term;return !term.isEmpty();
}
bool V2EntityTree::AncestorsExpanded(const QTreeWidgetItem* item) {
    for(auto* parent=item->parent();parent;parent=parent->parent())
        if(!parent->isExpanded())return false;
    return true;
}
QTreeWidgetItem* V2EntityTree::FindKey(const QString& key) const {
    const auto found=rows_.find(key);return found==rows_.end()||!found->second.isValid()?nullptr:itemFromIndex(found->second);
}
void V2EntityTree::RegisterAppendedRow(QTreeWidgetItem* item) {
    if(!item)return;
    rows_.insert_or_assign(KeyOf(item),QPersistentModelIndex(indexFromItem(item)));
}
void V2EntityTree::SetChangeHandler(std::function<void(QTreeWidgetItem*)> handler){changed_=std::move(handler);}
void V2EntityTree::FlushChanges(){
    changeQueued_=false;const auto pending=std::exchange(changes_,{});
    for(const auto& [key,change]:pending)if(auto* item=FindKey(key)){
        {QSignalBlocker block(this);item->setText(0,change.text);item->setCheckState(0,change.check);}
        if(changed_)changed_(item);
    }
}
bool V2EntityTree::CheckHit(QTreeWidgetItem* row,const QPoint& point) const{
    if(!row||!(row->flags()&Qt::ItemIsUserCheckable))return false;
    QStyleOptionViewItem option;initViewItemOption(&option);option.rect=visualItemRect(row);
    option.features|=QStyleOptionViewItem::HasCheckIndicator;option.checkState=row->checkState(0);
    return style()->subElementRect(QStyle::SE_ItemViewItemCheckIndicator,&option,this).contains(point);
}
void V2EntityTree::mousePressEvent(QMouseEvent* event){
    if(event->button()==Qt::LeftButton)if(auto* item=itemAt(event->position().toPoint());event->button()==Qt::LeftButton&&CheckHit(item,event->position().toPoint())){
        checkKey_=KeyOf(item);checkAtPress_=item->checkState(0);event->accept();return;
    }
    auto* row=itemAt(event->position().toPoint());
    const auto key=KeyOf(row);
    const bool folder=row&&key.startsWith("group:")&&!key.contains("/section:");
    const bool plain=event->button()==Qt::LeftButton&&event->modifiers()==Qt::NoModifier;
    const bool label=row&&event->position().x()>=visualItemRect(row).left();
    const bool expanded=row&&row->isExpanded();
    QTreeWidget::mousePressEvent(event);
    if(folder&&plain&&label)if(auto* current=FindKey(key))current->setExpanded(!expanded);
}
void V2EntityTree::mouseMoveEvent(QMouseEvent* event){
    if(!checkKey_.isEmpty()){event->accept();return;}
    QTreeWidget::mouseMoveEvent(event);
}
void V2EntityTree::mouseReleaseEvent(QMouseEvent* event){
    if(!checkKey_.isEmpty()){
        const auto key=std::exchange(checkKey_,{});
        if(event->button()==Qt::LeftButton)if(auto* row=FindKey(key);CheckHit(row,event->position().toPoint())&&row->checkState(0)==checkAtPress_)
            row->setCheckState(0,checkAtPress_==Qt::Checked?Qt::Unchecked:Qt::Checked);
        event->accept();return;
    }
    setProperty("treeClickModifiers",int(event->modifiers()));
    QTreeWidget::mouseReleaseEvent(event);
    setProperty("treeClickModifiers",{});
}
void V2EntityTree::mouseDoubleClickEvent(QMouseEvent* event){
    if(event->button()==Qt::LeftButton&&CheckHit(itemAt(event->position().toPoint()),event->position().toPoint())){
        mousePressEvent(event);return;
    }
    QTreeWidget::mouseDoubleClickEvent(event);
}

void V2EntityTree::keyPressEvent(QKeyEvent* event)
{
    if (!event->matches(QKeySequence::SelectAll)) {
        QTreeWidget::keyPressEvent(event);
        return;
    }
    setProperty("explicitBulkSelection",true);
    QTreeWidget::keyPressEvent(event);
    setProperty("explicitBulkSelection",{});
}

bool V2EntityTree::viewportEvent(QEvent* event)
{
    if (event->type() == QEvent::ContextMenu) {
        const auto* context = static_cast<QContextMenuEvent*>(event);
        if (context->modifiers().testFlag(Qt::ControlModifier)) {
            const QScopedValueRollback hold(contextModifiers_, context->modifiers());
            emit customContextMenuRequested(context->pos());
            event->accept();
            return true;
        }
    }
    return QTreeWidget::viewportEvent(event);
}

QItemSelectionModel::SelectionFlags V2EntityTree::selectionCommand(const QModelIndex& index,
    const QEvent* event) const
{
    if (event && (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonRelease)) {
        const auto* mouse = static_cast<const QMouseEvent*>(event);
        if (mouse->button() == Qt::RightButton && mouse->modifiers().testFlag(Qt::ControlModifier))
            return QItemSelectionModel::NoUpdate;
    }
    return QTreeWidget::selectionCommand(index, event);
}
