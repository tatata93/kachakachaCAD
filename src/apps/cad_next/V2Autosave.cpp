#include "V2Autosave.h"

#include "V2DocumentOpen.h"
#include "V2GeometryJob.h"
#include "V2MainWindow.h"
#include "V2Viewport.h"

#include <QApplication>
#include <QByteArray>
#include <QByteArrayView>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QFormLayout>
#include <QIODevice>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QObject>
#include <QPushButton>
#include <QSaveFile>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStatusBar>
#include <QString>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <mutex>
#include <optional>

namespace {
namespace io = kachakacha::v2::io;

enum class SaveMode { Overwrite, Separate };
enum class SaveTarget { Overwrite, Separate, Recovery };

struct Settings {
    bool enabled = false;
    int minutes = 5;
    SaveMode mode = SaveMode::Overwrite;
};

QString DataDirectory()
{
    if (QCoreApplication::arguments().contains(QStringLiteral("--self-test"))
        || QCoreApplication::arguments().contains(QStringLiteral("--self-test-list"))) {
        const auto test = qEnvironmentVariable("KACHACAD_SELF_TEST_AUTOSAVE_DIR");
        if (!test.isEmpty()) return test;
        static const QTemporaryDir temporary;
        return temporary.path();
    }
    const auto directory = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    return directory.isEmpty() ? QString() : QDir(directory).filePath(QStringLiteral("kachakachaCAD/Next"));
}

QString RecoveryDirectory()
{
    const auto root = DataDirectory();
    return root.isEmpty() ? QString() : QDir(root).filePath(QStringLiteral("recovery"));
}

QString PreferencesPath()
{
    return QDir(DataDirectory()).filePath(QStringLiteral("preferences.ini"));
}

Settings ReadSettings()
{
    if (DataDirectory().isEmpty()) return {};
    const QSettings stored(PreferencesPath(), QSettings::IniFormat);
    return {stored.value(QStringLiteral("autosave/enabled"), false).toBool(),
        std::clamp(stored.value(QStringLiteral("autosave/minutes"), 5).toInt(), 1, 120),
        stored.value(QStringLiteral("autosave/mode")).toString() == QStringLiteral("separate")
            ? SaveMode::Separate : SaveMode::Overwrite};
}

bool StoreSettings(Settings settings)
{
    const auto directory = DataDirectory();
    if (directory.isEmpty() || !QDir().mkpath(directory)) return false;
    QSettings stored(PreferencesPath(), QSettings::IniFormat);
    stored.setValue(QStringLiteral("autosave/enabled"), settings.enabled);
    stored.setValue(QStringLiteral("autosave/minutes"), settings.minutes);
    stored.setValue(QStringLiteral("autosave/mode"), settings.mode == SaveMode::Separate
        ? QStringLiteral("separate") : QStringLiteral("overwrite"));
    stored.sync();
    return stored.status() == QSettings::NoError;
}

QString SlotPath(const QString& source)
{
    auto label = source.isEmpty() ? QStringLiteral("未保存の図面") : QFileInfo(source).completeBaseName();
    if (label.isEmpty()) label = QStringLiteral("図面");
    const auto suffix = QUuid::createUuid().toString(QUuid::WithoutBraces);
    return QDir(RecoveryDirectory()).filePath(label.left(48) + QStringLiteral(" — ") + suffix + QStringLiteral(".kcd2"));
}

QString SeparatePath(const QString& source)
{
    const QFileInfo file(source);
    const auto time = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz"));
    const auto unique = QUuid::createUuid().toString(QUuid::WithoutBraces);
    return file.absoluteDir().filePath(file.completeBaseName().left(48)
        + QStringLiteral(" — 自動保存 ") + time + QStringLiteral("-") + unique + QStringLiteral(".kcd2"));
}

struct Stamp {
    std::uint64_t revision = 0;
    std::uint64_t history = 0;
    std::string grid;
    bool operator==(const Stamp&) const = default;
};

struct SavedState {
    Stamp stamp;
    QByteArray digest;
};

enum class WriteStatus { Saved, MatchesSource, MatchesCopy, Failed, Cancelled };
struct WriteResult {
    WriteStatus status;
    QByteArray digest{};
};

QByteArray Digest(std::string_view bytes)
{
    return QCryptographicHash::hash(QByteArrayView(bytes.data(), static_cast<qsizetype>(bytes.size())),
        QCryptographicHash::Sha256);
}

WriteResult WriteSnapshot(const QString& path, const io::DocumentFile& document, SaveTarget target,
    const QByteArray& source, const QByteArray& previousCopy, const std::atomic_bool& cancelled, std::mutex& publication)
{
    if (cancelled) return {WriteStatus::Cancelled};
    const auto archive = io::SaveDocument(document);
    if (!archive.HasValue()) return {WriteStatus::Failed};
    auto digest = Digest(archive.Value());
    if (digest == source) return {WriteStatus::MatchesSource, std::move(digest)};
    if (digest == previousCopy) return {WriteStatus::MatchesCopy, std::move(digest)};
    if (cancelled) return {WriteStatus::Cancelled};
    if (!io::LoadDocument(archive.Value()).HasValue()) return {WriteStatus::Failed};
    if (target == SaveTarget::Recovery && !QDir().mkpath(QFileInfo(path).absolutePath()))
        return {WriteStatus::Failed};
    // The previous file remains visible until the complete temporary archive
    // is published. Cancellation and commit cannot pass each other.
    QSaveFile output(path);
    output.setDirectWriteFallback(false);
    const auto count = static_cast<qint64>(archive.Value().size());
    if (!output.open(QIODevice::WriteOnly) || output.write(archive.Value().data(), count) != count)
        return {WriteStatus::Failed};
    const std::lock_guard lock(publication);
    if (cancelled) return {WriteStatus::Cancelled};
    return output.commit() ? WriteResult{WriteStatus::Saved, std::move(digest)} : WriteResult{WriteStatus::Failed};
}
}

struct V2Autosave::State {
    State(V2Autosave& controller, V2MainWindow& owner);
    void Configure(Settings value);
    void NewDocument();
    void SavedByHand(std::string_view archive);
    bool PreserveBeforeReplace();
    bool BeforeClose();
    void CancelPending();
    [[nodiscard]] Stamp CurrentStamp() const;
    [[nodiscard]] bool MatchesBaseline(const Stamp& stamp) const;
    [[nodiscard]] SaveTarget Target() const;
    [[nodiscard]] bool Ready() const;
    void Request();
    void Poll();
    void ShowSettings();
    void MakeDialog();
    void RefreshCopies();
    void RefreshFeedback();
    void RecoverSelected();

    V2MainWindow& window;
    QTimer* interval;
    QTimer* completion;
    Settings settings;
    SavedState baseline;
    std::uint64_t documentSession = 0;
    std::uint64_t history = 0;
    std::optional<SavedState> latestCopy;
    std::optional<SavedState> latestRecovery;
    QString savedPath;
    QString recoveryPath;
    QString status;
    bool due = false;
    bool manualSaving = false;
    std::shared_ptr<std::mutex> publication = std::make_shared<std::mutex>();
    struct Job {
        std::future<WriteResult> result;
        std::shared_ptr<std::atomic_bool> cancel;
        std::uint64_t session;
        Stamp stamp;
        SaveTarget target;
        QString path;
    };
    std::optional<Job> writing;
    QDialog* dialog = nullptr;
    QCheckBox* enabled = nullptr;
    QSpinBox* minutes = nullptr;
    QComboBox* mode = nullptr;
    QLineEdit* savedLocation = nullptr;
    QListWidget* copies = nullptr;
    QPushButton* restore = nullptr;
    QLabel* feedback = nullptr;
};

V2Autosave::State::State(V2Autosave& controller, V2MainWindow& owner)
    : window(owner), interval(new QTimer(&controller)), completion(new QTimer(&controller))
{
    interval->setObjectName(QStringLiteral("documentAutosaveTimer"));
    interval->setTimerType(Qt::PreciseTimer);
    completion->setInterval(100);
    QObject::connect(interval, &QTimer::timeout, &controller, [this] { Request(); });
    QObject::connect(completion, &QTimer::timeout, &controller, [this] { Poll(); });
    NewDocument();
    Configure(ReadSettings());
}

void V2Autosave::State::Configure(Settings value)
{
    if (!value.enabled || value.mode != settings.mode) {
        CancelPending();
        status.clear();
    }
    settings = value;
    due = false;
    if (settings.enabled) interval->start(settings.minutes * 60 * 1000);
    else interval->stop();
    if (dialog) {
        enabled->setChecked(settings.enabled);
        minutes->setValue(settings.minutes);
        mode->setCurrentIndex(mode->findData(static_cast<int>(settings.mode)));
    }
    RefreshFeedback();
}

Stamp V2Autosave::State::CurrentStamp() const
{
    return {window.Session().GetDocument().Revision(), history, V2DocumentOpen::GridSaveStamp(window)};
}

bool V2Autosave::State::MatchesBaseline(const Stamp& stamp) const
{
    return baseline.stamp == stamp || (baseline.digest.isEmpty()
        && baseline.stamp.revision == stamp.revision && baseline.stamp.grid == stamp.grid);
}

void V2Autosave::State::NewDocument()
{
    ++documentSession;
    history = 0;
    baseline = {CurrentStamp(), {}};
    latestCopy.reset();
    latestRecovery.reset();
    savedPath.clear();
    recoveryPath.clear();
    status.clear();
    due = false;
    if (interval->isActive()) interval->start();
    RefreshFeedback();
}

void V2Autosave::State::CancelPending()
{
    if (!writing) return;
    const std::lock_guard lock(*publication);
    *writing->cancel = true;
}

void V2Autosave::State::SavedByHand(std::string_view archive)
{
    ++documentSession;
    baseline = {CurrentStamp(), Digest(archive)};
    if (savedPath != window.DocumentPath()) {
        latestCopy.reset();
        latestRecovery.reset();
        recoveryPath.clear();
    }
    savedPath = window.DocumentPath();
    status.clear();
    due = false;
    if (interval->isActive()) interval->start();
    RefreshFeedback();
}

bool V2Autosave::State::PreserveBeforeReplace()
{
    due = false;
    CancelPending();
    Poll();
    auto stamp = CurrentStamp();
    if (MatchesBaseline(stamp) || (latestRecovery && latestRecovery->stamp == stamp)) return true;
    if (RecoveryDirectory().isEmpty()) return false;
    if (recoveryPath.isEmpty()) recoveryPath = SlotPath(window.DocumentPath());
    const std::atomic_bool cancelled{false};
    const auto result = WriteSnapshot(recoveryPath, V2DocumentOpen::FileForSave(window, window.DocumentPath()),
        SaveTarget::Recovery, baseline.digest, latestRecovery ? latestRecovery->digest : QByteArray{}, cancelled, *publication);
    if (result.status == WriteStatus::Failed || result.status == WriteStatus::Cancelled) return false;
    auto& saved = result.status == WriteStatus::MatchesSource ? baseline : latestRecovery.emplace();
    saved = {std::move(stamp), result.digest};
    return true;
}

SaveTarget V2Autosave::State::Target() const
{
    if (window.DocumentPath().isEmpty()) return SaveTarget::Recovery;
    return settings.mode == SaveMode::Separate ? SaveTarget::Separate : SaveTarget::Overwrite;
}

bool V2Autosave::State::Ready() const
{
    return !manualSaving && !V2GeometryJob::Active() && !window.Session().GetDocument().InCompound();
}

void V2Autosave::State::Request()
{
    due = false;
    if (!settings.enabled) return;
    if (writing || !Ready()) {
        due = true;
        if (!completion->isActive()) completion->start();
        return;
    }
    auto stamp = CurrentStamp();
    if (MatchesBaseline(stamp)) return;
    const auto target = Target();
    const auto source = window.DocumentPath();
    const auto* previous = target == SaveTarget::Separate ? &latestCopy : &latestRecovery;
    if (target != SaveTarget::Overwrite && *previous && (*previous)->stamp == stamp) return;

    QString path = source;
    if (target == SaveTarget::Separate) path = SeparatePath(source);
    if (target == SaveTarget::Recovery) {
        if (RecoveryDirectory().isEmpty()) return;
        if (recoveryPath.isEmpty()) recoveryPath = SlotPath(source);
        path = recoveryPath;
    }
    auto cancel = std::make_shared<std::atomic_bool>(false);
    auto task = std::make_shared<std::packaged_task<WriteResult()>>(
        [path, document = V2DocumentOpen::FileForSave(window, source), target, original = baseline.digest,
            last = target != SaveTarget::Overwrite && *previous ? (*previous)->digest : QByteArray{},
            cancel, publication = publication] {
            return WriteSnapshot(path, document, target, original, last, *cancel, *publication);
        });
    writing.emplace(Job{task->get_future(), cancel, documentSession, std::move(stamp), target, path});
    QThreadPool::globalInstance()->start([task] { (*task)(); });
    if (!completion->isActive()) completion->start();
}

void V2Autosave::State::Poll()
{
    if (writing && writing->result.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        auto job = std::move(*writing);
        writing.reset();
        WriteResult result{WriteStatus::Failed};
        try { result = job.result.get(); } catch (const std::exception&) {}
        if (result.status == WriteStatus::Saved && job.target == SaveTarget::Recovery && dialog && dialog->isVisible())
            RefreshCopies();
        if (job.session == documentSession) {
            SavedState saved{std::move(job.stamp), std::move(result.digest)};
            if (result.status == WriteStatus::MatchesSource
                || (result.status == WriteStatus::Saved && job.target == SaveTarget::Overwrite)) {
                baseline = std::move(saved);
                if (job.target == SaveTarget::Overwrite) savedPath = job.path;
            } else if (result.status == WriteStatus::Saved || result.status == WriteStatus::MatchesCopy) {
                auto& last = job.target == SaveTarget::Separate ? latestCopy : latestRecovery;
                last = std::move(saved);
            }
            if (settings.enabled && job.target == Target() && !*job.cancel) {
                if (result.status == WriteStatus::Saved) {
                    const auto time = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
                    status = QStringLiteral("最後の自動保存 %1\n%2").arg(time, QDir::toNativeSeparators(job.path));
                } else if (result.status == WriteStatus::Failed) {
                    const auto message = QStringLiteral("自動保存に失敗しました。保存先を確認してください。%1")
                        .arg(QDir::toNativeSeparators(job.path));
                    if (status != message) window.statusBar()->showMessage(message, 5000);
                    status = message;
                }
                RefreshFeedback();
            }
        }
    }
    if (!writing && due && Ready()) Request();
    if (!writing && !due) completion->stop();
}

void V2Autosave::State::RefreshFeedback()
{
    if (!feedback) return;
    const auto path = window.DocumentPath();
    const bool separate = mode->currentData().toInt() == static_cast<int>(SaveMode::Separate);
    const auto destination = path.isEmpty() ? RecoveryDirectory()
        : separate ? QFileInfo(path).absolutePath() : QFileInfo(path).absoluteFilePath();
    savedLocation->setText(QDir::toNativeSeparators(destination));
    if (!settings.enabled) feedback->setText(QStringLiteral("自動保存は無効です。"));
    else if (path.isEmpty() && status.isEmpty())
        feedback->setText(QStringLiteral("初回の手動保存までは復元用コピーに保存します。"));
    else feedback->setText(status);
}

void V2Autosave::State::ShowSettings()
{
    if (!dialog) MakeDialog();
    if (!dialog->isVisible()) {
        enabled->setChecked(settings.enabled);
        minutes->setValue(settings.minutes);
        minutes->setEnabled(settings.enabled);
        mode->setCurrentIndex(mode->findData(static_cast<int>(settings.mode)));
        mode->setEnabled(settings.enabled);
        RefreshFeedback();
        RefreshCopies();
    }
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

void V2Autosave::State::MakeDialog()
{
    dialog = new QDialog(&window);
    dialog->setObjectName(QStringLiteral("cadSettings"));
    dialog->setWindowTitle(QStringLiteral("設定"));
    dialog->setMinimumWidth(520);
    auto* layout = new QVBoxLayout(dialog);
    auto* form = new QFormLayout;
    layout->addLayout(form);
    enabled = new QCheckBox(QStringLiteral("自動保存を有効にする"), dialog);
    enabled->setObjectName(QStringLiteral("autosaveEnabled"));
    form->addRow(enabled);
    minutes = new QSpinBox(dialog);
    minutes->setObjectName(QStringLiteral("autosaveMinutes"));
    minutes->setRange(1, 120);
    form->addRow(QStringLiteral("保存間隔（分）"), minutes);
    QObject::connect(enabled, &QCheckBox::toggled, minutes, &QWidget::setEnabled);
    mode = new QComboBox(dialog);
    mode->setObjectName(QStringLiteral("autosaveMode"));
    mode->addItem(QStringLiteral("使用中のファイルを上書き（既定）"), static_cast<int>(SaveMode::Overwrite));
    mode->addItem(QStringLiteral("別の新しいファイルへ保存"), static_cast<int>(SaveMode::Separate));
    form->addRow(QStringLiteral("保存方式"), mode);
    QObject::connect(enabled, &QCheckBox::toggled, mode, &QWidget::setEnabled);
    QObject::connect(mode, &QComboBox::currentIndexChanged, dialog, [this] { RefreshFeedback(); });
    savedLocation = new QLineEdit(dialog);
    savedLocation->setObjectName(QStringLiteral("autosaveSaveLocation"));
    savedLocation->setReadOnly(true);
    form->addRow(QStringLiteral("定期保存先"), savedLocation);
    auto* path = new QLineEdit(QDir::toNativeSeparators(RecoveryDirectory()), dialog);
    path->setObjectName(QStringLiteral("autosaveDirectory"));
    path->setReadOnly(true);
    form->addRow(QStringLiteral("復元用フォルダー"), path);
    auto* instructions = new QLabel(QStringLiteral("別ファイル方式では使用中の図面と同じフォルダーに日時付きのKCD2を作ります。"
        "復元用コピーは下の一覧から別ウィンドウで開きます。続きは「名前を付けて保存」で保存してください。"), dialog);
    instructions->setWordWrap(true);
    layout->addWidget(instructions);
    copies = new QListWidget(dialog);
    copies->setObjectName(QStringLiteral("autosaveRecoveryList"));
    copies->setAccessibleName(QStringLiteral("復元用コピー"));
    layout->addWidget(copies);
    restore = new QPushButton(QStringLiteral("復元用コピーを開く"), dialog);
    restore->setObjectName(QStringLiteral("autosaveRestore"));
    layout->addWidget(restore);
    feedback = new QLabel(dialog);
    feedback->setObjectName(QStringLiteral("autosaveStatus"));
    feedback->setWordWrap(true);
    layout->addWidget(feedback);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Close, dialog);
    auto* apply = buttons->button(QDialogButtonBox::Apply);
    apply->setText(QStringLiteral("適用"));
    apply->setObjectName(QStringLiteral("autosaveApply"));
    buttons->button(QDialogButtonBox::Close)->setText(QStringLiteral("閉じる"));
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::hide);
    QObject::connect(copies, &QListWidget::currentItemChanged, dialog, [this] {
        restore->setEnabled(copies->currentItem() != nullptr);
    });
    QObject::connect(restore, &QPushButton::clicked, dialog, [this] { RecoverSelected(); });
    QObject::connect(apply, &QPushButton::clicked, dialog, [this] {
        const Settings proposed{enabled->isChecked(), minutes->value(), static_cast<SaveMode>(mode->currentData().toInt())};
        if (!StoreSettings(proposed)) {
            feedback->setText(QStringLiteral("設定を保存できませんでした。設定の保存先を確認してください。"));
            return;
        }
        for (auto* top : QApplication::topLevelWidgets())
            if (auto* other = dynamic_cast<V2MainWindow*>(top))
                if (auto* controller = V2Autosave::Find(*other)) controller->state_->Configure(proposed);
    });
}

void V2Autosave::State::RefreshCopies()
{
    const auto* selected = copies->currentItem();
    const auto oldPath = selected ? selected->data(Qt::UserRole).toString() : QString();
    copies->clear();
    const auto root = RecoveryDirectory();
    if (!root.isEmpty()) {
        const auto files = QDir(root).entryInfoList({QStringLiteral("*.kcd2")}, QDir::Files | QDir::NoSymLinks, QDir::Time);
        for (const auto& file : files) {
            const auto name = file.completeBaseName().section(QStringLiteral(" — "), 0, -2);
            const auto label = name.isEmpty() ? file.completeBaseName() : name;
            auto* item = new QListWidgetItem(label + QStringLiteral("   ")
                + file.lastModified().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")), copies);
            item->setData(Qt::UserRole, file.absoluteFilePath());
            item->setToolTip(file.absoluteFilePath());
            if (file.absoluteFilePath() == oldPath) copies->setCurrentItem(item);
        }
    }
    if (!copies->currentItem() && copies->count()) copies->setCurrentRow(0);
    restore->setEnabled(copies->currentItem() != nullptr);
}

void V2Autosave::State::RecoverSelected()
{
    if (!copies->currentItem() || V2GeometryJob::Active()) return;
    const auto path = copies->currentItem()->data(Qt::UserRole).toString();
    auto restored = std::make_unique<V2MainWindow>();
    restored->setAttribute(Qt::WA_DeleteOnClose);
    if (!restored->OpenDocumentFile(path)) {
        feedback->setText(QStringLiteral("復元用コピーを開けませんでした。") + restored->StatusText());
        return;
    }
    restored->Viewport().FitToDocument();
    restored->show();
    (void)restored.release();
}

V2Autosave::V2Autosave(V2MainWindow& window)
    : QObject(&window), state_(std::make_unique<State>(*this, window))
{
    window.installEventFilter(this);
}

V2Autosave::~V2Autosave()
{
    state_->CancelPending();
    delete state_->dialog;
}

V2Autosave* V2Autosave::Find(V2MainWindow& window)
{
    for (auto* child : window.children()) {
        if (auto* controller = dynamic_cast<V2Autosave*>(child)) return controller;
    }
    return nullptr;
}

void V2Autosave::Attach(V2MainWindow& window)
{
    if (!V2DocumentOpen::IsWorker()) new V2Autosave(window);
}

void V2Autosave::Adopted(V2MainWindow& window)
{
    if (auto* controller = Find(window)) controller->state_->NewDocument();
}

void V2Autosave::PathChanged(V2MainWindow& window)
{
    if (auto* controller = Find(window)) {
        controller->state_->savedPath = window.DocumentPath();
        controller->state_->RefreshFeedback();
    }
}

void V2Autosave::SetManualSaveActive(V2MainWindow& window, bool active)
{
    if (auto* controller = Find(window)) {
        auto& state = *controller->state_;
        state.manualSaving = active;
        if (active) state.CancelPending();
    }
}

void V2Autosave::ManuallySaved(V2MainWindow& window, std::string_view archive)
{
    if (auto* controller = Find(window)) controller->state_->SavedByHand(archive);
}

void V2Autosave::HistoryMoved(V2MainWindow& window)
{
    if (auto* controller = Find(window)) ++controller->state_->history;
}

bool V2Autosave::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == &state_->window && event->type() == QEvent::Close && !state_->BeforeClose()) {
        event->ignore();
        return true;
    }
    return QObject::eventFilter(watched, event);
}

bool V2Autosave::PreserveBeforeReplace(V2MainWindow& window)
{
    auto* controller = Find(window);
    return !controller || controller->state_->PreserveBeforeReplace();
}

bool V2Autosave::State::BeforeClose()
{
    if (!Ready()) {
        window.statusBar()->showMessage(QStringLiteral("処理が完了してから閉じてください。"), 5000);
        return false;
    }
    if (!PreserveBeforeReplace()) {
        window.statusBar()->showMessage(QStringLiteral("復元用コピーを書き込めません。保存してから閉じてください。"), 5000);
        return false;
    }
    interval->stop();
    completion->stop();
    return true;
}

void V2Autosave::ShowSettings(V2MainWindow& window)
{
    if (auto* controller = Find(window)) controller->state_->ShowSettings();
}

bool V2Autosave::IsRecoveryPath(const QString& path)
{
    const auto root = RecoveryDirectory();
    if (root.isEmpty() || path.isEmpty()) return false;
    const auto resolved = [](const QDir& dir) {
        const auto canonical = dir.canonicalPath();
        return canonical.isEmpty() ? dir.absolutePath() : canonical;
    };
#ifdef Q_OS_WIN
    constexpr auto comparison = Qt::CaseInsensitive;
#else
    constexpr auto comparison = Qt::CaseSensitive;
#endif
    return resolved(QFileInfo(path).absoluteDir()).compare(resolved(QDir(root)), comparison) == 0;
}
