#pragma once
#include "kachakacha/app/DrawingSession.h"
#include <QWidget>
#include <QVariant>
#include <QStringList>
#include <functional>
#include <span>
namespace v2ui {
// A commit that only adds wire/point entities can retain the existing tree rows.
inline void NotifyDrawingAppend(QWidget& view,const kachakacha::v2::app::DrawingSession& session,
    std::span<const kachakacha::v2::base::EntityId> created,const std::function<void()>& callback){
    QStringList ids;
    for(auto id:created){const auto* entity=session.GetDocument().FindEntity(id);
        using K=kachakacha::v2::domain::EntityKind;
        if(!entity||(entity->kind!=K::Wire&&entity->kind!=K::Point)){ids.clear();break;}
        ids.push_back(QString::fromStdString(id.ToString()));}
    auto* root=view.window();const auto previous=root->property("drawingAppendIds");
    root->setProperty("drawingAppendIds",ids);callback();root->setProperty("drawingAppendIds",previous);
}
inline void NotifyDrawingCommit(QWidget& view,const kachakacha::v2::app::DrawingSession& session,
    const kachakacha::v2::app::ClickResult& result,const std::function<void()>& callback){
    if(result.committed&&callback)NotifyDrawingAppend(view,session,result.createdEntityIds,callback);
}
}
