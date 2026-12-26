#include "V2Viewport.h"
#include "V2ContactStopInput.h"
#include "V2RenderSelection.h"
#include "V2QuickDisplayControls.h"
#include "kachakacha/app/GroupTree.h"
#include <QPushButton>
#include <QPointer>
#include <QString>
#include <QWidget>
#include <algorithm>
#include <unordered_set>
using namespace kachakacha::v2;
bool V2Viewport::FoldBandShown(std::size_t band,bool selectedOnly) const {
    if(band>=foldOwners_.size()||foldOwners_[band].IsNil())
        return !selectedOnly||(band<foldEmphasis_.size()&&foldEmphasis_[band]!=0);
    const auto owner=foldOwners_[band];
    if(selectedOnly&&!app::IsSelected(selection_,owner))return false;
    if(DeletionPreviewContains(owner))return true;
    const auto& document=session_->GetDocument();const auto& snapshot=document.Snapshot();
    // Visibility depends on document edits, not camera frames. Refresh the
    // small owner mask only when its document, revision or rail set changes.
    if(foldVisibilityDocument_!=snapshot.id||foldVisibilityRevision_!=document.Revision()
        ||foldVisibility_.size()!=foldOwners_.size()){
        foldVisibilityDocument_=snapshot.id;foldVisibilityRevision_=document.Revision();
        foldVisibility_.assign(foldOwners_.size(),true);
        for(std::size_t i=0;i<foldOwners_.size();++i)if(!foldOwners_[i].IsNil()){
            const auto* entity=document.FindEntity(foldOwners_[i]);
            foldVisibility_[i]=entity&&app::EntityEffectivelyVisible(snapshot,*entity);
        }
    }
    return foldVisibility_[band]&&EntityShown(owner);
}
bool V2Viewport::IsolationActive() const {
    return isolationActive_&&isolationDocument_==session_->GetDocument().Snapshot().id;
}
bool V2Viewport::EntityShown(base::EntityId id) const {
    if(DeletionPreviewContains(id))return true;
    if(!id.IsNil()&&!PlaneWireDisplayAllows(*this,id))return false;
    if(id.IsNil())return true; // Tool previews are not document entities yet.
    if(IsolationActive()&&std::find(isolationExcluded_.begin(),isolationExcluded_.end(),id)!=isolationExcluded_.end())return false;
    return !display_.selectionOnly||V2RenderSelectionOf(*this).Entity(id);
}
void V2Viewport::IsolateSelection() {
    if(selection_.entityIds.empty())return;
    if(!isolationActive_)isolationPreviousSelectionOnly_=display_.selectionOnly;
    isolationExcluded_.clear();isolationDocument_=session_->GetDocument().Snapshot().id;isolationActive_=true;
    for(const auto& e:session_->GetDocument().Snapshot().entities)
        if(!V2RenderSelectionOf(*this).Entity(e.id))isolationExcluded_.push_back(e.id);
    display_.selectionOnly=false;
    auto* button=findChild<QPushButton*>(QStringLiteral("exitIsolation"));
    if(!button){button=new QPushButton(QStringLiteral("局所表示中 — 解除"),this);button->setObjectName(QStringLiteral("exitIsolation"));
        connect(button,&QPushButton::clicked,this,[this]{ClearIsolation();});}
    button->move(8,80);button->resize(180,30);button->show();button->raise();
    ApplyVisibilityFilter();ForgetPickCycle();update();
}
void V2Viewport::ClearIsolation() {
    if(isolationActive_)display_.selectionOnly=isolationPreviousSelectionOnly_;
    isolationActive_=false;isolationExcluded_.clear();
    if(auto* button=findChild<QPushButton*>(QStringLiteral("exitIsolation")))button->hide();
    ApplyVisibilityFilter();ForgetPickCycle();update();
}

void V2Viewport::IncludeInIsolation(const std::vector<base::EntityId>& entities) {
    if(!IsolationActive())return;
    std::erase_if(isolationExcluded_,[&](const auto id){return std::find(entities.begin(),entities.end(),id)!=entities.end();});
    ApplyVisibilityFilter();ForgetPickCycle();update();
}

void V2Viewport::ApplyVisibilityFilter() {
    V2ContactStopInput::VisibilityChanged(*this);
    if(!PlaneWireDisplayActive(*this)&&!sectionView_&&!IsolationActive()&&!display_.selectionOnly){session_->SetSnapEntityFilter({});return;}
    QPointer<V2Viewport> alive(this);
    std::unordered_set<base::EntityId> blocked,section;
    if(IsolationActive())blocked.insert(isolationExcluded_.begin(),isolationExcluded_.end());
    for(const auto& entity:session_->GetDocument().Snapshot().entities){
        if(sectionView_&&(entity.kind==domain::EntityKind::Part||entity.kind==domain::EntityKind::GuideSurface))section.insert(entity.id);
        if(!PlaneWireDisplayAllows(*this,entity.id)||(display_.selectionOnly&&!V2RenderSelectionOf(*this).Entity(entity.id)))blocked.insert(entity.id);
    }
    // Build membership once when display state changes, never FindEntity for
    // every curve on every pointer move. Delete-preview emphasis stays live.
    session_->SetSnapEntityFilter([alive,blocked=std::move(blocked),section=std::move(section)](base::EntityId id){
        if(!alive)return true;
        return !section.contains(id)&&(alive->DeletionPreviewContains(id)||!blocked.contains(id));
    });
    DiscardHoverState();
}
