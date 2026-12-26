#include "V2ContactStopInput.h"
#include "V2MainWindow.h"
#include "V2GeometryJob.h"
#include "V2RoleInput.h"
#include "V2Viewport.h"
#include "kachakacha/app/ExplorerModel.h"
#include "kachakacha/app/GroupTree.h"
#include "kachakacha/document/Commands.h"
#include "kachakacha/kernel/OcctOutput.h"

#include <QAbstractItemView>
#include <QColor>
#include <QComboBox>
#include <QLabel>
#include <QListWidget>
#include <QListWidgetItem>
#include <QObject>
#include <QPushButton>
#include <QSignalBlocker>
#include <QString>
#include <QStringList>
#include <QTextDocument>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>
#include <algorithm>

using namespace kachakacha::v2;

V2ContactStopInput::V2ContactStopInput(V2MainWindow& window, QWidget* parent, const char* name)
    : QWidget(parent), window_(window)
{
    const QString key = QString::fromLatin1(name);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(new QLabel(QStringLiteral("接触停止"), this));
    mode_ = new QComboBox(this);
    mode_->setObjectName(key);
    mode_->addItems({QStringLiteral("使わない"), QStringLiteral("この面に触れたら止める"),
        QStringLiteral("面に触れたら止める")});
    mode_->setToolTip(QStringLiteral("指定量を上限にします。自動では表示中の面と部品を検索します。接触停止の結果は作成時の形を保存します。"));
    layout->addWidget(mode_);
    summary_ = new QPushButton(this);
    summary_->setObjectName(key + QStringLiteral("AutoCount"));
    summary_->setCheckable(true);
    summary_->setToolTip(QStringLiteral("表示中の停止候補を確認します。部品は中のフェイス数にかかわらず1件です。実際に接触した数とは異なります。"));
    candidates_ = new QListWidget(this);
    candidates_->setObjectName(key + QStringLiteral("AutoList"));
    candidates_->setMaximumHeight(fontMetrics().height() * 6);
    candidates_->setSelectionMode(QAbstractItemView::NoSelection);
    candidates_->setFocusPolicy(Qt::NoFocus);
    layout->addWidget(summary_);
    layout->addWidget(candidates_);
    connect(summary_, &QPushButton::toggled, candidates_, &QWidget::setVisible);
    ClearAutomaticList();
    role_ = new V2RoleInput(this, QStringLiteral("停止面・部品"));
    role_->value->setObjectName(key + QStringLiteral("Count"));
    role_->value->setTextFormat(Qt::PlainText);
    role_->arm->setObjectName(key + QStringLiteral("Pick"));
    role_->clear->setObjectName(key + QStringLiteral("Clear"));
    role_->arm->setToolTip(QStringLiteral("3Dまたは左一覧で追加します。指定した停止面は緑色です。全体を指定した対象には個別面も含まれます。立体の個別面は左一覧の「部分を指定」から選べます。Escで選択を終えます。"));
    layout->addWidget(role_);
    connect(mode_, &QComboBox::currentIndexChanged, this, [this] {
        if (armed_) window_.Viewport().CancelReferencePick();
        Changed();
    });
    connect(role_->arm, &QPushButton::clicked, this, [this] {
        if (armed_) window_.Viewport().CancelReferencePick();
        else Arm();
    });
    connect(role_->clear, &QPushButton::clicked, this, [this] {
        picks_.clear();
        Changed();
    });
    role_->removeItem = [this](int index) {
        if (index < 0 || static_cast<std::size_t>(index) >= picks_.size()) return;
        picks_.erase(picks_.begin() + index);
        Changed();
    };
    Refresh();
}

bool V2ContactStopInput::Active() const { return available_ && mode_->currentIndex() != 0; }

void V2ContactStopInput::Reset()
{
    pendingPickUpdate_ = false;
    if (armed_) window_.Viewport().CancelReferencePick();
    const QSignalBlocker blocked(mode_);
    mode_->setCurrentIndex(0);
    picks_.clear();
    displaySources_.clear();
    automaticPreview_ = false;
    previewTargets_.clear();
    Refresh();
}

void V2ContactStopInput::SetAvailable(bool available)
{
    available_ = available;
    if (!available) pendingPickUpdate_ = false;
    if (!available && armed_) window_.Viewport().CancelReferencePick();
    setVisible(available);
    Refresh();
}

void V2ContactStopInput::Changed()
{
    pendingPickUpdate_ = armed_;
    Refresh();
    if (changed) changed();
}

modeling::KernelShapeHandle V2ContactStopInput::Shape(base::EntityId id) const
{
    const auto key = id.ToString();
    // A curved extrusion source may also have a temporary copy of one face in guideShapes_.
    for (const auto* shapes : {&window_.partShapes_, &window_.guideShapes_}) {
        const auto found = shapes->find(key);
        if (found != shapes->end()) return found->second;
    }
    return {};
}

void V2ContactStopInput::Refresh()
{
    const bool specified = available_ && mode_->currentIndex() == 1;
    const bool automatic = available_ && mode_->currentIndex() == 2;
    if (!automatic) ClearAutomaticList();
    summary_->setVisible(automatic);
    role_->setVisible(specified);
    role_->arm->setChecked(armed_);
    QStringList names;
    for (const auto& pick : picks_) {
        const auto* entity = window_.Session().GetDocument().FindEntity(pick.owner);
        auto label = entity ? QString::fromStdString(entity->displayName) : QStringLiteral("選び直してください");
        if (pick.face) label += QStringLiteral("：面 %1").arg(*pick.face + 1);
        names.push_back(label);
    }
    RefreshFaceRoles();
    role_->SetItems(names);
    role_->value->setToolTip(names.join(u'\n'));
    role_->value->setText(names.empty() ? QStringLiteral("未指定")
        : names.size() == 1 ? names.front() : QStringLiteral("%1件選択").arg(names.size()));
}

void V2ContactStopInput::SetDisplaySources(const Sources& sources, bool automaticPreview)
{
    if (available_ && mode_->currentIndex() == 2) {
        automaticSources_ = sources;
        if (sources.empty()) ClearAutomaticList();
    }
    automaticPreview = automaticPreview && mode_->currentIndex() == 2 && !previewTargets_.empty();
    decltype(displaySources_) outlineFaces;
    const auto& document = window_.Session().GetDocument();
    for (const auto& source : sources) {
        const auto* entity = document.FindEntity(source.owner);
        if (entity && (source.face || entity->kind == domain::EntityKind::GuideSurface))
            outlineFaces.emplace_back(source.owner, source.face);
    }
    if (outlineFaces == displaySources_ && automaticPreview == automaticPreview_) return;
    displaySources_ = std::move(outlineFaces);
    automaticPreview_ = automaticPreview;
    RefreshFaceRoles();
}

void V2ContactStopInput::RefreshFaceRoles()
{
    const auto& document = window_.Session().GetDocument();
    std::vector<V2Viewport::FaceRoleColor> colors;
    if (available_ && mode_->currentIndex() == 1)
        for (const auto& pick : picks_)
            if (document.FindEntity(pick.owner))
                colors.push_back({pick.owner, pick.face, QColor(58, 200, 106), true});
    // Keep the source outline over the result or stop face without competing fills.
    const bool showRoles = !colors.empty() || (available_ && mode_->currentIndex() == 2
        && automaticPreview_ && !displaySources_.empty());
    if (hasFaceRoles_ || showRoles) {
        auto outlines = showRoles ? displaySources_ : decltype(displaySources_){};
        std::erase_if(outlines, [&](const auto& source) {
            return std::any_of(colors.begin(), colors.end(), [&](const auto& stop) {
                return stop.entityId == source.first && (!stop.faceIndex || stop.faceIndex == source.second);
            });
        });
        window_.Viewport().SetFaceRoleColors(std::move(colors), std::move(outlines));
    }
    hasFaceRoles_ = showRoles;
}

void V2ContactStopInput::Arm()
{
    if (!Active() || mode_->currentIndex() != 1) return;
    auto& viewport = window_.Viewport();
    if (viewport.ReferencePickPending()) viewport.CancelReferencePick();
    armed_ = true;
    Refresh();
    viewport.BeginElementPick([this](const app::PickCandidate& pick) {
        return (pick.kind == app::SelectionElementKind::Object || pick.kind == app::SelectionElementKind::Face)
            && Shape(pick.entityId).Valid();
    }, [this](std::optional<app::PickCandidate> pick) { AcceptPick(pick); });
    window_.SetStatus(QStringLiteral("停止先を3Dビューまたは左一覧から選んでください。続けて追加でき、Escで選択を終えます。"));
}

void V2ContactStopInput::AcceptPick(const std::optional<app::PickCandidate>& pick)
{
    if (!pick) {
        armed_ = false;
        Refresh();
        if (pendingPickUpdate_) {
            // A tool switch also ends the pick. Let the new tool finish hiding or resetting this shelf first.
            QTimer::singleShot(0, this, [this] {
                if (!pendingPickUpdate_ || armed_) return;
                if (isVisible()) Changed();
                else pendingPickUpdate_ = false;
            });
        }
        return;
    }
    const auto sameOwner = [&](const Reference& old) { return old.owner == pick->entityId; };
    const auto found = std::find_if(picks_.begin(), picks_.end(), [&](const Reference& old) {
        return sameOwner(old) && (!old.face || old.face == pick->pickedFaceIndex);
    });
    if (found == picks_.end()) {
        if (!pick->pickedFaceIndex) std::erase_if(picks_, sameOwner);
        picks_.push_back({pick->entityId, pick->pickedFaceIndex, Shape(pick->entityId)});
        Changed();
    } else if (found->face == pick->pickedFaceIndex) {
        picks_.erase(found);
        Changed();
    } else {
        Refresh();
    }
    if (isVisible() && !window_.Viewport().ReferencePickPending()) Arm();
}

base::Diagnostic V2ContactStopInput::NameDiagnosticStops(base::Diagnostic diagnostic) const
{
    if (diagnostic.code != kernel::kContactStopFailure && diagnostic.code != kernel::kContactStopSeparatedStart)
        return diagnostic;
    const auto& document = window_.Session().GetDocument();
    std::string names;
    for (const auto owner : diagnostic.entityIds) {
        const auto* entity = document.FindEntity(owner);
        if (!entity) continue;
        if (!names.empty()) names += "、";
        names += "「" + entity->displayName + "」";
    }
    if (!names.empty()) diagnostic.detailsJa += "\n停止先" + names;
    return diagnostic;
}

base::Result<V2ContactStopInput::Targets> V2ContactStopInput::Resolve(const Sources& sources) const
{
    using Result = base::Result<Targets>;
    Targets result;
    const auto isSource = [&](base::EntityId id) {
        return std::any_of(sources.begin(), sources.end(), [&](const auto& source) { return source.owner == id; });
    };
    if (mode_->currentIndex() == 1) {
        for (const auto& pick : picks_) {
            const auto shape = Shape(pick.owner);
            const bool overlapsSource = std::any_of(sources.begin(), sources.end(), [&](const auto& source) {
                return source.owner == pick.owner && (!pick.face || !source.face || source.face == pick.face
                    || source.handleAtPick.value != shape.value);
            });
            if (overlapsSource || !shape.Valid() || (pick.face && shape.value != pick.handleAtPick.value))
                return Result::Failure(base::MakeError("UI-R030", "停止先を選び直してください。", "元の面とは別の既存面または部品を指定してください。"));
            result.push_back({shape, pick.face, pick.owner});
        }
        if (result.empty()) return Result::Failure(base::MakeError("UI-R030", "停止先の面または部品を選んでください。", ""));
        if (pendingPickUpdate_)
            return Result::Failure(base::MakeError("UI-R030", "停止先の選択を終えると下見を表示します。", ""));
    } else {
        const auto& snapshot = window_.Session().GetDocument().Snapshot();
        for (const auto& entity : snapshot.entities) {
            if ((entity.kind != domain::EntityKind::GuideSurface && entity.kind != domain::EntityKind::Part)
                || isSource(entity.id) || !app::EntityEffectivelyVisible(snapshot,entity)
                || !window_.Viewport().EntityShown(entity.id)) continue;
            const auto handle = Shape(entity.id);
            if (handle.Valid()) result.push_back({handle, {}, entity.id});
        }
    }
    return Result::Success(std::move(result));
}

void V2ContactStopInput::RememberPreviewTargets(const Targets& targets)
{
    previewTargets_ = targets;
    if (available_ && mode_->currentIndex() == 2) UpdateAutomaticList(targets);
}

void V2ContactStopInput::ClearAutomaticList()
{
    automaticSources_.clear();
    summary_->setChecked(false);
    summary_->setEnabled(false);
    summary_->setText(QStringLiteral("元の形を選ぶと停止候補を表示"));
    candidates_->hide();
    candidates_->clear();
}

void V2ContactStopInput::UpdateAutomaticList(const Targets& targets)
{
    // Use the resolved owners, never the tessellation or the faces of a solid.
    const auto& document = window_.Session().GetDocument();
    int parts = 0, surfaces = 0;
    candidates_->clear();
    for (const auto& target : targets) {
        const auto* entity = document.FindEntity(target.owner);
        if (!entity) continue;
        const bool part = entity->kind == domain::EntityKind::Part;
        if (part) ++parts; else ++surfaces;
        const auto name = QString::fromStdString(entity->displayName);
        auto* row = new QListWidgetItem((part ? QStringLiteral("部品　") : QStringLiteral("面　")) + name, candidates_);
        row->setToolTip(Qt::convertFromPlainText(name));
    }
    if (targets.empty()) summary_->setChecked(false);
    summary_->setEnabled(!targets.empty());
    summary_->setText(QStringLiteral("候補 %1件（面 %2・部品 %3）%4").arg(parts + surfaces)
        .arg(surfaces).arg(parts).arg(targets.empty() ? QString() : QStringLiteral(" 一覧")));
    if (watchingVisibility_) return;
    watchingVisibility_ = true;
    // Coalesce selection, isolation and document updates. No idle polling or
    // geometry work on a camera move. Resolve again only after the change.
    auto* timer = new QTimer(&window_.Viewport());
    timer->setObjectName(QStringLiteral("contactVisibilityUpdate"));
    timer->setSingleShot(true);
    connect(this, &QObject::destroyed, timer, &QObject::deleteLater);
    connect(timer, &QTimer::timeout, this, [this] {
        if (!isVisible() || !available_ || mode_->currentIndex() != 2 || automaticSources_.empty()) return;
        if (!V2GeometryJob::Active() && !PreviewTargetsMatch(automaticSources_) && changed) changed();
    });
}

void V2ContactStopInput::VisibilityChanged(V2Viewport& viewport)
{
    for (auto* timer : viewport.findChildren<QTimer*>(QStringLiteral("contactVisibilityUpdate"),
             Qt::FindDirectChildrenOnly)) timer->start();
}

bool V2ContactStopInput::PreviewTargetsMatch(const Sources& sources) const
{
    const auto current = Resolve(sources);
    return current.HasValue() && std::equal(previewTargets_.begin(),previewTargets_.end(),
        current.Value().begin(),current.Value().end(),[](const auto& a,const auto& b) {
            return a.shape.value == b.shape.value && a.face == b.face && a.owner == b.owner;
        });
}

base::EntityId V2ContactStopInput::AddFixedPart(modeling::KernelShapeHandle handle, const char* name)
{
    const auto brep = kernel::CaptureOutputShape(handle);
    if (!brep.HasValue()) { window_.ReportDiagnostics(brep.Diagnostics()); return {}; }
    domain::Feature feature;
    feature.id = window_.ids_->NextTyped<base::IdKind::Feature>();
    feature.type = domain::FeatureType::FreezeDerived;
    feature.displayName = name;
    domain::FreezeDerivedDefinition definition;
    definition.frozenBrep = brep.Value();
    feature.definition = std::move(definition);
    domain::Entity entity;
    entity.id = window_.ids_->NextTyped<base::IdKind::Entity>();
    entity.kind = domain::EntityKind::Part;
    entity.editPolicy = domain::EditPolicy::Frozen;
    entity.createdBy = feature.id;
    entity.displayName = app::UniqueDisplayName(window_.Session().GetDocument().Snapshot(), entity.kind, name);
    feature.outputs.push_back({"part", entity.id, entity.kind});
    const auto added = window_.Session().GetDocument().Run(document::AddFeatureCommand(feature, {entity}, name));
    if (!added.committed) { window_.ReportDiagnostics(added.diagnostics); return {}; }
    return entity.id;
}
