#include "V2SelfTest.h"

#include "V2MainWindow.h"
#include "V2Viewport.h"
#include "kachakacha/io/AtomicFile.h"
#include "kachakacha/io/DocumentFile.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFileInfo>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QObject>
#include <QPointF>
#include <QPushButton>
#include <QScopeGuard>
#include <QSpinBox>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>
#include <QWidget>

#include <algorithm>
#include <functional>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace kachakacha::v2::selftest {
namespace {
struct Controls {
    QDialog* dialog = nullptr;
    QCheckBox* enabled = nullptr;
    QSpinBox* minutes = nullptr;
    QLineEdit* directory = nullptr;
    QLabel* status = nullptr;
    QListWidget* copies = nullptr;
    QPushButton* apply = nullptr;
    QPushButton* restore = nullptr;
    QTimer* timer = nullptr;
    explicit operator bool() const {
        return dialog && dialog->isVisible() && enabled && minutes && directory && status && copies && apply && restore && timer;
    }
};

Controls Settings(V2MainWindow& window)
{
    auto* action = window.ActionFor("file.settings");
    if (!action || !action->isVisible() || !action->isEnabled()) return {};
    action->trigger();
    QApplication::processEvents();
    auto* dialog = window.findChild<QDialog*>("cadSettings");
    if (!dialog) return {};
    return {dialog, dialog->findChild<QCheckBox*>("autosaveEnabled"), dialog->findChild<QSpinBox*>("autosaveMinutes"),
        dialog->findChild<QLineEdit*>("autosaveDirectory"), dialog->findChild<QLabel*>("autosaveStatus"),
        dialog->findChild<QListWidget*>("autosaveRecoveryList"), dialog->findChild<QPushButton*>("autosaveApply"),
        dialog->findChild<QPushButton*>("autosaveRestore"), window.findChild<QTimer*>("documentAutosaveTimer")};
}

void Click(QWidget& widget, QPointF at)
{
    for (const auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
        QMouseEvent event(type, at, QPointF(widget.mapToGlobal(at.toPoint())), Qt::LeftButton,
            type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&widget, &event);
    }
    QApplication::processEvents();
}

bool Apply(const Controls& controls, bool enabled, int minutes)
{
    if (!controls) return false;
    const auto toggle = [&] { Click(*controls.enabled, QPointF(8, controls.enabled->height() / 2.0)); };
    if (!controls.enabled->isChecked()) toggle();
    for (int i = 0; controls.minutes->value() != minutes && i < 120; ++i) {
        QKeyEvent event(QEvent::KeyPress, controls.minutes->value() > minutes ? Qt::Key_Down : Qt::Key_Up, Qt::NoModifier);
        QApplication::sendEvent(controls.minutes, &event);
    }
    if (!enabled) toggle();
    Click(*controls.apply, controls.apply->rect().center());
    return controls.timer->isActive() == enabled && controls.minutes->value() == minutes
        && (!enabled || controls.timer->interval() == 60000 * minutes);
}

bool WaitFor(const std::function<bool()>& predicate, int timeout)
{
    QElapsedTimer time;
    time.start();
    do {
        if (predicate()) return true;
        QEventLoop events;
        QTimer::singleShot(20, &events, &QEventLoop::quit);
        events.exec();
    } while (time.elapsed() < timeout);
    return predicate();
}

QStringList Copies(const Controls& controls)
{
    return QDir(controls.directory->text()).entryList({QStringLiteral("*.kcd2")}, QDir::Files);
}

QString WaitForNewCopy(const Controls& controls, const QStringList& previous, int timeout)
{
    QString path;
    WaitFor([&] {
        for (const auto& name : Copies(controls)) {
            if (previous.contains(name)) continue;
            path = QDir(controls.directory->text()).filePath(name);
            return true;
        }
        return false;
    }, timeout);
    return path;
}

bool AddWire(V2MainWindow& window, double y, const char* label)
{
    const auto line = geometry::CurveSegment::MakeLine({50, y, 0}, {60, y, 0});
    return line.HasValue() && !window.AddPlainWire({line.Value()}, label, false).IsNil();
}

bool Restore(V2MainWindow& original, const Controls& controls, const QString& copy, std::size_t entityCount)
{
    original.RunCommand("file.settings");
    if (!WaitFor([&] {
        for (int i = 0; i < controls.copies->count(); ++i) {
            auto* item = controls.copies->item(i);
            if (QFileInfo(item->data(Qt::UserRole).toString()) != QFileInfo(copy)) continue;
            controls.copies->setCurrentItem(item);
            return true;
        }
        return false;
    }, 1500)) return false;
    const auto before = QApplication::topLevelWidgets();
    Click(*controls.restore, controls.restore->rect().center());
    for (auto* top : QApplication::topLevelWidgets()) {
        auto* restored = dynamic_cast<V2MainWindow*>(top);
        if (!restored || before.contains(top)) continue;
        const bool ok = restored->DocumentPath().isEmpty() && restored->RebuildProblems().isEmpty()
            && restored->Session().GetDocument().Snapshot().entities.size() == entityCount;
        restored->close();
        QApplication::processEvents();
        return ok;
    }
    return false;
}

bool Preferences(V2MainWindow& window)
{
    const auto controls = Settings(window);
    if (!Explain("settings menu enables a two-minute timer", Apply(controls, true, 2))
        || !Explain("settings changes apply immediately", Apply(controls, true, 1))
        || !Explain("disabling stops the timer", Apply(controls, false, 1))) return false;
    V2MainWindow another;
    const auto persisted = Settings(another);
    return Explain("both settings reload from disk", persisted && !persisted.enabled->isChecked()
        && persisted.minutes->value() == 1 && !persisted.timer->isActive());
}

bool Untitled(V2MainWindow& window)
{
    const auto controls = Settings(window);
    if (!Apply(controls, true, 1)) return false;
    const auto disable = qScopeGuard([&] {
        window.RunCommand("file.settings");
        Apply(controls, false, 5);
    });
    const auto previous = Copies(controls);
    if (!AddWire(window, 10, "committed wire")) return false;
    controls.dialog->hide();
    window.RunCommand("draw.line");
    auto& view = window.Viewport();
    const QPointF center(view.width() / 2.0, view.height() / 2.0);
    view.ClickAt(center + QPointF(40, 35));
    view.HoverAt(center + QPointF(85, 42));
    const auto revision = window.Session().GetDocument().Revision();
    const auto count = window.Session().GetDocument().Snapshot().entities.size();
    controls.timer->setInterval(40);
    const auto copy = WaitForNewCopy(controls, previous, 3000);
    if (!Explain("unsaved edits create a KCD2 while the tool remains armed",
        !copy.isEmpty() && window.DocumentPath().isEmpty() && window.Session().GetDocument().Revision() == revision)) return false;
    const auto time = QFileInfo(copy).lastModified();
    WaitFor([] { return false; }, 240);
    if (!Explain("unchanged revisions are not saved twice", QFileInfo(copy).lastModified() == time
        && Copies(controls).size() == previous.size() + 1)) return false;
    if (!Explain("committed snapshot restores into a different window", Restore(window, controls, copy, count))) return false;
    controls.dialog->hide();
    window.RunCommand("selection.activate");
    window.RunCommand("edit.undo");
    if (!Explain("undo history survives autosave and recovery", window.Session().GetDocument().Snapshot().entities.size() + 1 == count)) return false;
    window.RunCommand("edit.redo");
    return Explain("redo history survives autosave and recovery", window.Session().GetDocument().Snapshot().entities.size() == count);
}

bool Named(V2MainWindow& window)
{
    QTemporaryDir files;
    if (!files.isValid() || !AddWire(window, 20, "saved model")) return false;
    const auto path = files.filePath("manual.kcd2");
    window.SetPathChooser([path](bool) { return path; });
    window.RunCommand("file.save_as");
    if (window.DocumentPath() != path) return false;
    const auto original = io::ReadWholeFile(path.toStdString());
    const auto controls = Settings(window);
    if (!original.HasValue() || !Apply(controls, true, 1)) return false;
    const auto disable = qScopeGuard([&] { Apply(controls, false, 5); });
    const auto previous = Copies(controls);
    controls.timer->setInterval(40);
    if (!Explain("manual save baseline is not redundantly copied",
        !WaitFor([&] { return Copies(controls) != previous; }, 160))) return false;
    if (!AddWire(window, 25, "edit after manual save")) return false;
    const auto copy = WaitForNewCopy(controls, previous, 3000);
    if (!Explain("a named file receives a separate KCD2", !copy.isEmpty()
        && io::ReadWholeFile(path.toStdString()).Value() == original.Value())) return false;
    const auto checked = io::ReadWholeFile(copy.toStdString());
    if (!checked.HasValue()) return false;
    window.SetPathChooser([copy](bool) { return copy; });
    window.RunCommand("file.save_as");
    if (!Explain("manual save cannot replace an internal recovery target", window.DocumentPath() == path
        && io::ReadWholeFile(copy.toStdString()).Value() == checked.Value())) return false;
    const auto beforeNew = Copies(controls);
    window.RunCommand("file.new");
    if (!AddWire(window, 30, "separate document")) return false;
    const auto next = WaitForNewCopy(controls, beforeNew, 3000);
    return Explain("document switching uses a separate recovery slot", !next.isEmpty() && next != copy
        && io::ReadWholeFile(copy.toStdString()).Value() == checked.Value());
}

bool PreserveOnNew(V2MainWindow& window)
{
    const auto controls = Settings(window);
    if (!Explain("periodic recovery disabled", Apply(controls, false, 1))) return false;
    const auto previous = Copies(controls);
    const auto baseline = window.Session().GetDocument().Snapshot().entities.size();
    if (!AddWire(window, 45, "last unsaved line")) return false;
    const auto revision = window.Session().GetDocument().Revision();
    controls.dialog->hide();
    window.RunCommand("file.new");
    const auto copy = WaitForNewCopy(controls, previous, 100);
    if (!Explain("new document, timer preference retained",
        window.Session().GetDocument().Snapshot().entities.size() == baseline
        && !controls.timer->isActive())
        || !Explain("recovery exists without a timer", !copy.isEmpty())) return false;
    const auto archive = io::ReadWholeFile(copy.toStdString());
    if (!archive.HasValue()) return false;
    const auto recovered = io::LoadDocument(archive.Value());
    return Explain("recovery contains the last committed edit",
        recovered.HasValue() && recovered.Value().snapshot.revision == revision
        && recovered.Value().snapshot.entities.size() == baseline + 1)
        && Restore(window, controls, copy, baseline + 1);
}

#ifdef Q_OS_WIN
bool LockedRecovery(V2MainWindow& window)
{
    const auto controls = Settings(window);
    if (!Apply(controls, true, 1)) return false;
    const auto disable = qScopeGuard([&] { Apply(controls, false, 5); });
    if (!AddWire(window, 35, "recoverable model")) return false;
    const auto previous = Copies(controls);
    controls.timer->setInterval(40);
    const auto path = WaitForNewCopy(controls, previous, 3000);
    if (path.isEmpty()) return false;
    const auto baseline = io::ReadWholeFile(path.toStdString());
    if (!baseline.HasValue()) return false;
    const HANDLE lock = CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()), GENERIC_READ, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (lock == INVALID_HANDLE_VALUE) return false;
    const auto failed = AddWire(window, 40, "new edit during failed publication")
        && WaitFor([&] { return controls.status->text().contains(QStringLiteral("失敗")); }, 3000);
    const auto preserved = io::ReadWholeFile(path.toStdString());
    CloseHandle(lock);
    if (!Explain("the previous valid copy survives a denied file replacement", failed && preserved.HasValue()
        && preserved.Value() == baseline.Value())) return false;
    const auto revision = window.Session().GetDocument().Revision();
    return Explain("a later timer retries the same revision and publishes a valid copy", WaitFor([&] {
        const auto bytes = io::ReadWholeFile(path.toStdString());
        if (!bytes.HasValue() || bytes.Value() == baseline.Value()) return false;
        const auto loaded = io::LoadDocument(bytes.Value());
        return loaded.HasValue() && loaded.Value().snapshot.revision == revision;
    }, 3000));
}
#endif

bool RealMinute(V2MainWindow& window)
{
    const auto path = qEnvironmentVariable("KACHACAD_AUTOSAVE_OWNER_FILE");
    if (path.isEmpty() || !window.OpenDocumentFile(path)) return false;
    const auto original = io::ReadWholeFile(path.toStdString());
    const auto controls = Settings(window);
    if (!original.HasValue() || !controls || !AddWire(window, 900, "owner model timer test")) return false;
    const auto previous = Copies(controls);
    const auto count = window.Session().GetDocument().Snapshot().entities.size();
    QElapsedTimer elapsed;
    elapsed.start();
    if (!Apply(controls, true, 1)) return false;
    const auto png = qEnvironmentVariable("KACHACAD_AUTOSAVE_SETTINGS_SNAPSHOT");
    if (!png.isEmpty()) controls.dialog->grab().save(png);
    const auto icon = qEnvironmentVariable("KACHACAD_AUTOSAVE_SETTINGS_ICON");
    if (!icon.isEmpty()) window.ActionFor("file.settings")->icon().pixmap(48, 48).save(icon);
    qint64 previousHeartbeat = elapsed.elapsed();
    qint64 longestGap = 0;
    QTimer heartbeat;
    heartbeat.setTimerType(Qt::PreciseTimer);
    QObject::connect(&heartbeat, &QTimer::timeout, [&] {
        const auto now = elapsed.elapsed();
        if (now >= 59000) longestGap = std::max(longestGap, now - previousHeartbeat);
        previousHeartbeat = now;
    });
    heartbeat.start(100);
    const auto copy = WaitForNewCopy(controls, previous, 80000);
    heartbeat.stop();
    longestGap = std::max(longestGap, elapsed.elapsed() - previousHeartbeat);
    Note(("real timer ms=" + std::to_string(elapsed.elapsed())
        + ", longest 100 ms heartbeat gap around publication=" + std::to_string(longestGap)).c_str());
    if (!Explain("one full real minute elapses and produces a recovery copy", !copy.isEmpty()
        && elapsed.elapsed() >= 60000)) return false;
    const bool restored = Explain("real owner copy restores while the original file and working path are preserved",
        Restore(window, controls, copy, count) && window.DocumentPath() == path
        && io::ReadWholeFile(path.toStdString()).Value() == original.Value());
    return Explain("the event loop keeps responding during publication", longestGap > 0 && longestGap <= 500) && restored;
}

bool PersistedAcrossProcess(V2MainWindow& window)
{
    const auto controls = Settings(window);
    return Explain("one-minute enabled setting survives a separate application process",
        controls && controls.enabled->isChecked() && controls.minutes->value() == 1
        && controls.timer->isActive() && controls.timer->interval() == 60000);
}
}

std::vector<SelfTestCase> AutosaveCases()
{
    std::vector<SelfTestCase> cases{
        {"HP-AS-01 settings apply and reload", Preferences},
        {"HP-AS-02 untitled autosave, preview, undo and recovery", Untitled},
        {"HP-AS-03 manual save baseline and document switch", Named},
        {"HP-AS-05 new document keeps unsaved edit without requiring the timer", PreserveOnNew}};
#ifdef Q_OS_WIN
    cases.push_back({"HP-AS-04 denied commit preserves copy and retries", LockedRecovery});
#endif
    if (!QCoreApplication::arguments().contains(QStringLiteral("--self-test-all"))) {
        if (!qEnvironmentVariableIsEmpty("KACHACAD_AUTOSAVE_OWNER_FILE"))
            cases.push_back({"HP-AS-REAL owner KCD2 one-minute timer and live recovery", RealMinute});
        if (qEnvironmentVariableIsSet("KACHACAD_AUTOSAVE_REQUIRE_PERSISTENCE"))
            cases.push_back({"HP-AS-PERSIST settings survive application restart", PersistedAcrossProcess});
    }
    return cases;
}
}
