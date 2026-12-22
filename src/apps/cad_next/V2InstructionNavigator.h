#pragma once
#include "kachakacha/view/ViewOrientation.h"
#include <memory>
struct InstructionPage;
class QMouseEvent;
class QPainter;
class QSize;
kachakacha::v2::view::Quaternion InstructionOrientation(const InstructionPage& page);
class V2InstructionNavigator {
public:
    V2InstructionNavigator();
    ~V2InstructionNavigator();
    void Paint(const InstructionPage&, const QSize&, QPainter&);
    bool Press(const InstructionPage&, const QMouseEvent&);
    bool Move(InstructionPage&, const QMouseEvent&, bool release);
private:
    struct State;
    std::unique_ptr<State> state_;
};
