#pragma once

#include "V2MaterialPreview.h"
#include "V2Viewport.h"
#include "kachakacha/view/ViewOrientation.h"

#include <QEvent>
#include <QHelpEvent>
#include <QString>
#include <QToolTip>

namespace v2nav {
inline bool KeepOperationHint(const V2Viewport& view)
{
    return view.ExtrudeHandleShown() || v2preview::HasThicknessArrow(view.ToolRoleLabels());
}

// Camera help is transient. Keep the active operation and its validation
// message in the panel even after the pointer has left the navigator.
inline bool ShowToolTip(V2Viewport& view, QEvent* event)
{
    if (event->type() != QEvent::ToolTip || !KeepOperationHint(view)) return false;
    auto& help = *static_cast<QHelpEvent*>(event);
    const auto layout = view.ViewGadgets();
    const auto index = kachakacha::v2::view::ViewGadgetAtScreen(layout, help.pos().x(), help.pos().y());
    if (!index || *index >= layout.gadgets.size()) return false;
    const auto text = kachakacha::v2::view::ViewGadgetTooltipJa(layout.gadgets[*index]);
    QToolTip::showText(help.globalPos(), QString::fromStdString(text), &view);
    return true;
}
} // namespace v2nav
