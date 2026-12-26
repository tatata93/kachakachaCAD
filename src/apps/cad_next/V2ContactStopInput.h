#pragma once

#include "kachakacha/app/Selection.h"
#include "kachakacha/kernel/OcctContactStop.h"
#include <QWidget>
#include <functional>
#include <utility>

class QComboBox;
class QListWidget;
class QPushButton;
class V2MainWindow;
class V2RoleInput;
class V2Viewport;

class V2ContactStopInput final : public QWidget {
public:
    V2ContactStopInput(V2MainWindow& window, QWidget* parent, const char* objectName);
    std::function<void()> changed;
    [[nodiscard]] bool Active() const;
    void Reset();
    void SetAvailable(bool available);
    struct Reference {
        kachakacha::v2::base::EntityId owner;
        std::optional<std::size_t> face;
        kachakacha::v2::modeling::KernelShapeHandle handleAtPick;
    };
    using Sources = std::vector<Reference>;
    using Targets = std::vector<kachakacha::v2::kernel::ContactStopTarget>;
    void SetDisplaySources(const Sources& sources, bool automaticPreview = false);
    [[nodiscard]] kachakacha::v2::base::Result<Targets> Resolve(
        const Sources& sources) const;
    [[nodiscard]] kachakacha::v2::base::Diagnostic NameDiagnosticStops(
        kachakacha::v2::base::Diagnostic diagnostic) const;
    void RememberPreviewTargets(const Targets& targets);
    static void VisibilityChanged(V2Viewport& viewport);
    [[nodiscard]] bool PreviewTargetsMatch(const Sources& sources) const;
    [[nodiscard]] kachakacha::v2::base::EntityId AddFixedPart(
        kachakacha::v2::modeling::KernelShapeHandle handle, const char* name);

private:
    void Arm();
    void AcceptPick(const std::optional<kachakacha::v2::app::PickCandidate>& pick);
    void Refresh();
    void RefreshFaceRoles();
    void UpdateAutomaticList(const Targets& targets);
    void ClearAutomaticList();
    void Changed();
    [[nodiscard]] kachakacha::v2::modeling::KernelShapeHandle Shape(
        kachakacha::v2::base::EntityId id) const;

    V2MainWindow& window_;
    QComboBox* mode_ = nullptr;
    V2RoleInput* role_ = nullptr;
    QPushButton* summary_ = nullptr;
    QListWidget* candidates_ = nullptr;
    Sources automaticSources_;
    bool watchingVisibility_ = false;
    std::vector<Reference> picks_;
    std::vector<std::pair<kachakacha::v2::base::EntityId, std::optional<std::size_t>>> displaySources_;
    Targets previewTargets_;
    bool available_ = true;
    bool armed_ = false;
    bool pendingPickUpdate_ = false;
    bool automaticPreview_ = false;
    bool hasFaceRoles_ = false;
};
