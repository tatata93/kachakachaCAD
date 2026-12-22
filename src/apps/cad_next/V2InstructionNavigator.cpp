#include "V2InstructionNavigator.h"
#include "V2InstructionScene.h"
#include "V2Viewport.h"
#include "kachakacha/app/DrawingSession.h"
#include "kachakacha/base/Ids.h"
#include <QMouseEvent>
#include <QPainter>
#include <QSize>
#include <QVariant>
#include <cmath>

using namespace kachakacha::v2;
namespace {
geometry::Vector3 North(double yaw, double pitch)
{
    return {-std::sin(pitch)*std::cos(yaw), -std::sin(pitch)*std::sin(yaw), std::cos(pitch)};
}
void StoreCamera(InstructionPage& page, const view::Quaternion& q)
{
    const auto eye = view::ForwardOf(q) * -1.;
    const auto up = view::UpOf(q);
    const double radius = std::hypot(eye.x, eye.y);
    if (radius > 1.e-10) page.yaw = std::atan2(eye.y, eye.x);
    page.pitch = std::atan2(eye.z, radius);
    const geometry::Vector3 right{-std::sin(page.yaw), std::cos(page.yaw), 0};
    page.roll = std::atan2(geometry::Dot(up, right), geometry::Dot(up, North(page.yaw, page.pitch)));
}
}
view::Quaternion InstructionOrientation(const InstructionPage& page)
{
    const auto x = page.yaw, y = page.pitch;
    const geometry::Vector3 eye{std::cos(y)*std::cos(x), std::cos(y)*std::sin(x), std::sin(y)};
    const geometry::Vector3 right{-std::sin(x), std::cos(x), 0};
    const auto up = North(x,y)*std::cos(page.roll) + right*std::sin(page.roll);
    return view::OrientationFacing(eye,up).Value();
}
// Keep navigator interaction completely separate from the model, selection
// and the printable scene. No view is constructed during sheet rendering.
struct V2InstructionNavigator::State {
    base::DeterministicIdGenerator ids;
    app::DrawingSession session{ids.NextTyped<base::IdKind::Document>(), ids};
    V2Viewport controller{session, nullptr};
    V2Viewport::ViewPress drag = V2Viewport::ViewPress::None;
    State() { controller.setMinimumSize(0,0); controller.setProperty("instructionNavigator", true); }
};
V2InstructionNavigator::V2InstructionNavigator() : state_(std::make_unique<State>()) {}
V2InstructionNavigator::~V2InstructionNavigator() = default;

void V2InstructionNavigator::Paint(const InstructionPage& page, const QSize& size, QPainter& painter)
{
    auto& v = state_->controller;
    if (v.size() != size) v.resize(size);
    if (state_->drag == V2Viewport::ViewPress::None) v.SetOrientation(InstructionOrientation(page));
    v.PaintNavigation(painter);
}
bool V2InstructionNavigator::Press(const InstructionPage& page, const QMouseEvent& event)
{
    auto& v = state_->controller;
    v.SetOrientation(InstructionOrientation(page));
    if (auto index = v.ViewButtonAt(event.position())) {
        const auto kind = v.ViewGadgets().gadgets[*index].kind;
        if (kind == view::ViewGadgetKind::AlignSelection || kind == view::ViewGadgetKind::AlignHorizontal)
            return false;
    }
    state_->drag = v.PressViewNavigator(event.position(), event.modifiers() & Qt::ShiftModifier ?
        view::AxisArrowModifier::Fine : view::AxisArrowModifier::None);
    return state_->drag != V2Viewport::ViewPress::None;
}
bool V2InstructionNavigator::Move(InstructionPage& page, const QMouseEvent& event, bool release)
{
    if (state_->drag == V2Viewport::ViewPress::None) return false;
    auto& v = state_->controller;
    if (state_->drag == V2Viewport::ViewPress::Cube) {
        if (release) v.ReleaseViewCube(event.position());
        else v.DragViewCube(event.position());
    } else {
        if (release) v.ReleaseViewGadget(event.position());
        else v.DragViewGadget(event.position());
    }
    if (release) state_->drag = V2Viewport::ViewPress::None;
    if (view::AngleBetween(InstructionOrientation(page),v.Orientation()) > 1.e-8)
        StoreCamera(page,v.Orientation());
    return true;
}
