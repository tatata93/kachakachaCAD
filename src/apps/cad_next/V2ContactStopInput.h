#pragma once

#include "kachakacha/app/Selection.h"
#include "kachakacha/kernel/OcctContactStop.h"
#include <QWidget>
#include <functional>

class QComboBox;
class V2MainWindow;
class V2RoleInput;

class V2ContactStopInput final : public QWidget {
public:
    V2ContactStopInput(V2MainWindow& window, QWidget* parent, const char* objectName);
    std::function<void()> changed;
    [[nodiscard]] bool Active() const;
    void Reset();
    void SetAvailable(bool available);
    using Targets = std::vector<kachakacha::v2::kernel::ContactStopTarget>;
    [[nodiscard]] kachakacha::v2::base::Result<Targets> Resolve(
        const std::vector<kachakacha::v2::base::EntityId>& sources) const;
    [[nodiscard]] kachakacha::v2::base::Diagnostic NameDiagnosticStops(
        kachakacha::v2::base::Diagnostic diagnostic) const;
    void RememberPreviewTargets(const Targets& targets);
    [[nodiscard]] bool PreviewTargetsMatch(const std::vector<kachakacha::v2::base::EntityId>& sources) const;
    [[nodiscard]] kachakacha::v2::base::EntityId AddFixedPart(
        kachakacha::v2::modeling::KernelShapeHandle handle, const char* name);

private:
    struct Pick {
        kachakacha::v2::base::EntityId owner;
        std::optional<std::size_t> face;
        kachakacha::v2::modeling::KernelShapeHandle handleAtPick;
    };
    void Arm();
    void AcceptPick(const std::optional<kachakacha::v2::app::PickCandidate>& pick);
    void Refresh();
    void Changed();
    [[nodiscard]] kachakacha::v2::modeling::KernelShapeHandle Shape(
        kachakacha::v2::base::EntityId id) const;

    V2MainWindow& window_;
    QComboBox* mode_ = nullptr;
    V2RoleInput* role_ = nullptr;
    std::vector<Pick> picks_;
    Targets previewTargets_;
    bool available_ = true;
    bool armed_ = false;
    bool hasFaceColors_ = false;
};
