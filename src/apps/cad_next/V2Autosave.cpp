#include "V2Autosave.h"

#include "V2DocumentOpen.h"
#include "V2GeometryJob.h"
#include "V2MainWindow.h"
#include "V2Viewport.h"

#include <QApplication>
#include <QCheckBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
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

struct Settings {
    bool enabled = false;
    int minutes = 5;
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
        std::clamp(stored.value(QStringLiteral("autosave/minutes"), 5).toInt(), 1, 120)};
}

bool StoreSettings(Settings settings)
{
    const auto directory = DataDirectory();
    if (directory.isEmpty() || !QDir().mkpath(directory)) return false;
    QSettings stored(PreferencesPath(), QSettings::IniFormat);
    stored.setValue(QStringLiteral("autosave/enabled"), settings.enabled);
    stored.setValue(QStringLiteral("autosave/minutes"), settings.minutes);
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

enum class WriteStatus { Saved, Failed, Cancelled };

WriteStatus WriteRecovery(const QString& path, const io::DocumentFile& document,
    const std::atomic_bool& cancelled, std::mutex& publication)
{
    if (cancelled) return WriteStatus::Cancelled;
    const auto archive = io::SaveDocument(document);
    if (!archive.HasValue() || !io::LoadDocument(archive.Value()).HasValue()) return WriteStatus::Failed;
    if (cancelled) return WriteStatus::Cancelled;
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return WriteStatus::Failed;
    // The temporary file stays beside the previous copy. Direct writes to
    // the destination are never allowed, even under a permissions failure.
    QSaveFile output(path);
    output.setDirectWriteFallback(false);
    const auto count = static_cast<qint64>(archive.Value().size());
    if (!output.open(QIODevice::WriteOnly) || output.write(archive.Value().data(), count) != count)
        return WriteStatus::Failed;
    const std::lock_guard lock(publication);
    if (cancelled) return WriteStatus::Cancelled;
    return output.commit() ? WriteStatus::Saved : WriteStatus::Failed;
}
}

struct V2Autosave::State {
    State(V2Autosave& controller, V2MainWindow& owner);
    void Configure(Settings value);
    void NewDocument();
    void SavedByHand();
    bool PreserveBeforeReplace();
    io::DocumentFile RecoverySnapshot() const;
    void Request();
    void Poll();
    void ShowSettings();
    void MakeDialog();
    void RefreshCopies();
    void RecoverSelected();

    V2MainWindow& window;
    QTimer* interval;
    QTimer* completion;
    Settings settings;
    std::uint64_t baseline = 0;
    std::uint64_t documentSession = 0;
    std::optional<std::uint64_t> copiedRevision;
    QString sourcePath;
    QString destination;
    QString status;
    bool due = false;
    std::shared_ptr<std::mutex> publication = std::make_shared<std::mutex>();
    struct Job {
        std::future<WriteStatus> result;
        std::shared_ptr<std::atomic_bool> cancel;
        std::uint64_t session;
        std::uint64_t revision;
    };
    std::optional<Job> writing;
    QDialog* dialog = nullptr;
    QCheckBox* enabled = nullptr;
    QSpinBox* minutes = nullptr;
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
    settings = value;
    due = false;
    if (settings.enabled) interval->start(settings.minutes * 60 * 1000);
    else {
        interval->stop();
        if (writing) *writing->cancel = true;
    }
    if (feedback) feedback->setText(settings.enabled ? status : QStringLiteral("自動保存は無効です。"));
}

void V2Autosave::State::NewDocument()
{
    ++documentSession;
    baseline = window.Session().GetDocument().Revision();
    copiedRevision.reset();
    sourcePath.clear();
    destination.clear();
    status.clear();
    due = false;
    if (interval->isActive()) interval->start();
    if (feedback && settings.enabled) feedback->clear();
}

void V2Autosave::State::SavedByHand()
{
    baseline = window.Session().GetDocument().Revision();
    if (writing && writing->session == documentSession) *writing->cancel = true;
    if (sourcePath != window.DocumentPath()) {
        destination.clear();
        copiedRevision.reset();
    }
    due = false;
    if (interval->isActive()) interval->start();
}

io::DocumentFile V2Autosave::State::RecoverySnapshot() const
{
    auto file = V2DocumentOpen::FileForSave(window);
    if (file.metadata.title.empty()) file.metadata.title = window.DocumentPath().toStdString();
    return file;
}

bool V2Autosave::State::PreserveBeforeReplace()
{
    const auto revision = window.Session().GetDocument().Revision();
    if (revision == baseline) return true;
    if (RecoveryDirectory().isEmpty()) return false;
    // A periodic write may still be serializing an older revision. Publishing
    // under the shared lock ensures it cannot overwrite this final copy.
    if (writing && writing->session == documentSession) *writing->cancel = true;
    const auto path = destination.isEmpty() ? SlotPath(window.DocumentPath()) : destination;
    const std::atomic_bool cancelled{false};
    if (WriteRecovery(path, RecoverySnapshot(), cancelled, *publication) != WriteStatus::Saved) return false;
    copiedRevision = revision;
    destination = path;
    return true;
}

void V2Autosave::State::Request()
{
    due = false;
    const auto revision = window.Session().GetDocument().Revision();
    if (!settings.enabled || revision == baseline || revision == copiedRevision) return;
    if (writing || V2GeometryJob::Active()) {
        due = true;
        if (!completion->isActive()) completion->start();
        return;
    }
    if (destination.isEmpty()) {
        if (RecoveryDirectory().isEmpty()) return;
        sourcePath = window.DocumentPath();
        destination = SlotPath(sourcePath);
    }
    auto cancel = std::make_shared<std::atomic_bool>(false);
    auto task = std::make_shared<std::packaged_task<WriteStatus()>>(
        [path = destination, document = RecoverySnapshot(), cancel, publication = publication] {
            return WriteRecovery(path, document, *cancel, *publication);
        });
    writing.emplace(Job{task->get_future(), cancel, documentSession, revision});
    QThreadPool::globalInstance()->start([task] { (*task)(); });
    if (!completion->isActive()) completion->start();
}

void V2Autosave::State::Poll()
{
    if (writing && writing->result.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        auto job = std::move(*writing);
        writing.reset();
        WriteStatus result = WriteStatus::Failed;
        try { result = job.result.get(); } catch (const std::exception&) {}
        if (result == WriteStatus::Saved && dialog && dialog->isVisible()) RefreshCopies();
        if (settings.enabled && job.session == documentSession && job.revision != baseline && !*job.cancel) {
            if (result == WriteStatus::Saved) {
                copiedRevision = job.revision;
                status = QStringLiteral("最後の自動保存 %1").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));
            } else if (result == WriteStatus::Failed) {
                const auto message = QStringLiteral("自動保存に失敗しました。保存先の空き容量とアクセス権を確認してください。");
                if (status != message) window.statusBar()->showMessage(message, 5000);
                status = message;
            }
            if (feedback) feedback->setText(status);
        }
    }
    if (!writing && due && !V2GeometryJob::Active()) Request();
    if (!writing && !due) completion->stop();
}

void V2Autosave::State::ShowSettings()
{
    if (!dialog) MakeDialog();
    if (!dialog->isVisible()) {
        enabled->setChecked(settings.enabled);
        minutes->setValue(settings.minutes);
        minutes->setEnabled(settings.enabled);
        feedback->setText(settings.enabled ? status : QStringLiteral("自動保存は無効です。"));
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
    auto* path = new QLineEdit(QDir::toNativeSeparators(RecoveryDirectory()), dialog);
    path->setObjectName(QStringLiteral("autosaveDirectory"));
    path->setReadOnly(true);
    form->addRow(QStringLiteral("保存先"), path);
    auto* instructions = new QLabel(QStringLiteral("復元用コピー（.kcd2）を選んで開くと別ウィンドウで再開します。"
        "続きは「名前を付けて保存」で保存してください。"), dialog);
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
        const Settings proposed{enabled->isChecked(), minutes->value()};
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
}

V2Autosave::~V2Autosave()
{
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

void V2Autosave::ManuallySaved(V2MainWindow& window)
{
    if (auto* controller = Find(window)) controller->state_->SavedByHand();
}

bool V2Autosave::PreserveBeforeReplace(V2MainWindow& window)
{
    auto* controller = Find(window);
    return !controller || controller->state_->PreserveBeforeReplace();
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
