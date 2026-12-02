#include "V2SelfTest.h"

#include "V2MainWindow.h"
#include "V2Calculation.h"
#include "V2DocumentOpen.h"
#include "V2GridDock.h"
#include "V2LoopFacesTool.h"
#include "V2Viewport.h"
#include "kachakacha/io/AtomicFile.h"
#include "kachakacha/io/DocumentFile.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QObject>
#include <QPointF>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QSpinBox>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>
#include <QWidget>

#include <algorithm>
#include <chrono>
#include <thread>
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
    QComboBox* mode = nullptr;
    QLineEdit* location = nullptr;
    QLineEdit* directory = nullptr;
    QLabel* status = nullptr;
    QListWidget* copies = nullptr;
    QPushButton* apply = nullptr;
    QPushButton* restore = nullptr;
    QTimer* timer = nullptr;
    explicit operator bool() const {
        return dialog && dialog->isVisible() && enabled && minutes && mode && location && directory && status && copies && apply && restore && timer;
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
        dialog->findChild<QComboBox*>("autosaveMode"), dialog->findChild<QLineEdit*>("autosaveSaveLocation"),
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

bool Apply(const Controls& controls, bool enabled, int minutes, int mode = 0)
{
    if (!controls) return false;
    const auto toggle = [&] { Click(*controls.enabled, QPointF(8, controls.enabled->height() / 2.0)); };
    if (!controls.enabled->isChecked()) toggle();
    QKeyEvent select(QEvent::KeyPress, mode == 0 ? Qt::Key_Home : Qt::Key_End, Qt::NoModifier);
    QApplication::sendEvent(controls.mode, &select);
    for (int i = 0; controls.minutes->value() != minutes && i < 120; ++i) {
        QKeyEvent event(QEvent::KeyPress, controls.minutes->value() > minutes ? Qt::Key_Down : Qt::Key_Up, Qt::NoModifier);
        QApplication::sendEvent(controls.minutes, &event);
    }
    if (!enabled) toggle();
    Click(*controls.apply, controls.apply->rect().center());
    return controls.timer->isActive() == enabled && controls.minutes->value() == minutes && controls.mode->currentIndex() == mode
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

auto ReadKcd2(const QString& path)
{
    return io::ReadWholeFile(V2DocumentOpen::NativeArchivePath(path));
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
    if (!controls) return false;
    QSettings legacy(QFileInfo(controls.directory->text()).dir().filePath("preferences.ini"), QSettings::IniFormat);
    legacy.setValue("autosave/enabled", false);
    legacy.setValue("autosave/minutes", 7);
    legacy.remove("autosave/mode");
    legacy.sync();
    V2MainWindow migrated;
    const auto old = Settings(migrated);
    if (!Explain("preferences without a mode use overwrite and retain the disabled seven-minute setting",
        old && old.mode->currentIndex() == 0 && !old.enabled->isChecked() && old.minutes->value() == 7)) return false;
    legacy.setValue("autosave/enabled", true);
    legacy.sync();
    V2MainWindow previouslyEnabled;
    const auto existing = Settings(previouslyEnabled);
    if (!Explain("an enabled legacy timer keeps the interval and selects overwrite",
        existing && existing.mode->currentIndex() == 0 && existing.timer->isActive()
        && existing.timer->interval() == 420000)
        || !Explain("settings enable the chosen interval and separate mode", Apply(old, true, 2, 1))
        || !Explain("disabling the timer retains the save mode", Apply(old, false, 1, 1))) return false;
    V2MainWindow another;
    const auto persisted = Settings(another);
    return Explain("all settings reload from disk", persisted && !persisted.enabled->isChecked()
        && persisted.minutes->value() == 1 && !persisted.timer->isActive() && persisted.mode->currentIndex() == 1)
        && Apply(persisted, false, 5);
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
    QKeyEvent numeric(QEvent::KeyPress, Qt::Key_2, Qt::NoModifier, QStringLiteral("2"));
    QApplication::sendEvent(&view, &numeric);
    const auto points = window.Session().PlacedPointCount();
    const auto revision = window.Session().GetDocument().Revision();
    const auto count = window.Session().GetDocument().Snapshot().entities.size();
    controls.timer->setInterval(40);
    const auto copy = WaitForNewCopy(controls, previous, 3000);
    if (!Explain("unsaved edits create a KCD2 while the tool remains armed",
        !copy.isEmpty() && window.DocumentPath().isEmpty() && window.Session().GetDocument().Revision() == revision
        && points == 1 && window.Session().PlacedPointCount() == points)) return false;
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

QStringList DatedFiles(const QDir& directory)
{
    return directory.entryList({QStringLiteral("* — 自動保存 *.kcd2")}, QDir::Files);
}

QString WaitForDatedFile(const QDir& directory, const QStringList& previous, int timeout)
{
    QString path;
    WaitFor([&] {
        for (const auto& name : DatedFiles(directory)) {
            if (previous.contains(name)) continue;
            path = directory.filePath(name);
            return true;
        }
        return false;
    }, timeout);
    return path;
}

bool Named(V2MainWindow& window)
{
    QTemporaryDir files;
    if (!files.isValid() || !AddWire(window, 20, "saved model")) return false;
    const auto path = files.filePath("manual.kcd2");
    window.SetPathChooser([path](bool) { return path; });
    window.RunCommand("file.save_as");
    if (window.DocumentPath() != path) return false;
    const auto original = ReadKcd2(path);
    const auto modified = QFileInfo(path).lastModified();
    const auto controls = Settings(window);
    if (!original.HasValue() || !Apply(controls, true, 1, 1)) return false;
    const auto disable = qScopeGuard([&] { Apply(Settings(window), false, 5); });
    const QDir parent(files.path());
    controls.timer->setInterval(40);
    if (!Explain("manual save baseline is not redundantly copied",
        !WaitFor([&] { return !DatedFiles(parent).isEmpty(); }, 160))) return false;
    if (!AddWire(window, 25, "edit after manual save")) return false;
    const auto copy = WaitForDatedFile(parent, {}, 3000);
    if (!Explain("a named file receives a separate KCD2 next to the source", !copy.isEmpty()
        && window.DocumentPath() == path && QFileInfo(path).lastModified() == modified
        && ReadKcd2(path).Value() == original.Value())) return false;
    const auto checked = ReadKcd2(copy);
    if (!checked.HasValue()) return false;
    const auto loaded = io::LoadDocument(checked.Value());
    if (!Explain("the separate copy captures the current revision without changing undo",
        loaded.HasValue() && loaded.Value().snapshot.revision == window.Session().GetDocument().Revision()
        && window.Session().GetDocument().CanUndo())) return false;
    const auto first = DatedFiles(parent);
    if (!Explain("successive timer ticks skip an unchanged copy",
        !WaitFor([&] { return DatedFiles(parent) != first; }, 230))) return false;
    if (!AddWire(window, 27, "another copied edit")) return false;
    const auto next = WaitForDatedFile(parent, first, 3000);
    if (!Explain("the next edit gets its own name and retains the previous copy",
        !next.isEmpty() && next != copy && ReadKcd2(copy).Value() == checked.Value())) return false;
    const auto recovery = Copies(controls);
    const auto revision = window.Session().GetDocument().Revision();
    window.RunCommand("file.new");
    const auto preserved = WaitForNewCopy(controls, recovery, 1000);
    const auto saved = ReadKcd2(preserved);
    if (!saved.HasValue()) return false;
    const auto reopened = io::LoadDocument(saved.Value());
    return Explain("a separate copy leaves the original unsaved state available for recovery on switching",
        window.DocumentPath().isEmpty() && reopened.HasValue() && reopened.Value().snapshot.revision == revision);
}

bool ChangedOnDisk(const QString& path, std::string_view previous, std::uint64_t revision)
{
    const auto read = ReadKcd2(path);
    if (!read.HasValue() || read.Value() == previous) return false;
    const auto loaded = io::LoadDocument(read.Value());
    return loaded.HasValue() && loaded.Value().snapshot.revision == revision;
}

bool Overwrite(V2MainWindow& window)
{
    QTemporaryDir files;
    if (!files.isValid() || !AddWire(window, 29, "original wire")) return false;
    auto source = V2DocumentOpen::FileForSave(window);
    source.sideEntries.push_back({"unknown.bin", std::string("preserve\0bytes",14)});
    const auto original = io::SaveDocument(source);
    const auto path = files.filePath("overwrite.kcd2");
    if (!original.HasValue() || !io::WriteFileAtomically(V2DocumentOpen::NativeArchivePath(path),original.Value()).HasValue()
        || !window.OpenDocumentFile(path)) return false;
    const auto modified = QFileInfo(path).lastModified();
    const auto controls = Settings(window);
    if (!Apply(controls, true, 1)) return false;
    const auto disable = qScopeGuard([&] { Apply(Settings(window), false, 5); });
    controls.timer->setInterval(40);
    if (!Explain("unchanged input has no automatic write",
        !WaitFor([&] { return QFileInfo(path).lastModified() != modified; }, 200))) return false;
    if (!AddWire(window, 30, "first saved branch")) return false;
    const auto revision = window.Session().GetDocument().Revision();
    if (!Explain("timer replaces the working KCD2 and keeps its path",
        WaitFor([&] { return ChangedOnDisk(path,original.Value(),revision); },3000)
        && window.DocumentPath() == path && QFileInfo(path).lastModified() != modified
        && DatedFiles(QDir(files.path())).isEmpty())) return false;
    const auto first = ReadKcd2(path);
    if (!first.HasValue()) return false;
    controls.dialog->hide();
    window.RunCommand("edit.undo");
    if (!AddWire(window, 32, "different branch")) return false;
    if (!Explain("an edit at the same revision after undo is still saved",
        window.Session().GetDocument().Revision() == revision
        && WaitFor([&] { return ChangedOnDisk(path,first.Value(),revision); },3000))) return false;
    auto grid = window.CurrentGridChoice();
    grid.grid.majorSpacingMm = 2.25;
    grid.spacingExpression = "2.25";
    const auto branch = ReadKcd2(path);
    window.ApplyGridChoice(grid);
    if (!branch.HasValue() || !Explain("a committed grid setting saves without changing revision",
        WaitFor([&] { return ChangedOnDisk(path,branch.Value(),revision); },3000))) return false;
    const auto bytes = ReadKcd2(path);
    const auto loaded = io::LoadDocument(bytes.Value());
    const auto* extensions = loaded.HasValue() ? loaded.Value().uiState.Find("extensions") : nullptr;
    const auto* savedGrid = extensions ? extensions->Find("kachakacha.grid") : nullptr;
    const auto* spacing = savedGrid ? savedGrid->Find("spacingMm") : nullptr;
    return Explain("unknown archive items, the revised grid and the undo history survive overwrite",
        loaded.HasValue() && loaded.Value().sideEntries.size() == 1
        && loaded.Value().sideEntries.front().data == source.sideEntries.front().data
        && window.Session().GetDocument().CanUndo() && spacing && spacing->AsNumber() == 2.25);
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
    const auto archive = ReadKcd2(copy);
    if (!archive.HasValue()) return false;
    const auto recovered = io::LoadDocument(archive.Value());
    return Explain("recovery contains the last committed edit",
        recovered.HasValue() && recovered.Value().snapshot.revision == revision
        && recovered.Value().snapshot.entities.size() == baseline + 1)
        && Restore(window, controls, copy, baseline + 1);
}

bool SaveAsRace(V2MainWindow& window)
{
    QTemporaryDir files;
    if (!files.isValid() || !AddWire(window, 50, "saved original")) return false;
    const auto oldPath = files.filePath("original.kcd2");
    const auto newPath = files.filePath("next.kcd2");
    window.SetPathChooser([oldPath](bool) { return oldPath; });
    window.RunCommand("file.save_as");
    const auto original = ReadKcd2(oldPath);
    const auto controls = Settings(window);
    if (!original.HasValue() || !Apply(controls, true, 1) || !AddWire(window, 51, "queued snapshot")) return false;
    const auto disable = qScopeGuard([&] { Apply(controls, false, 5); });
    controls.timer->setInterval(25);
    bool entered = false;
    bool stableInDialog = false;
    bool fresh = false;
    const auto target = QObject::connect(controls.timer, &QTimer::timeout, &window, [&] {
        if (entered) return;
        entered = true;
        fresh = AddWire(window, 52, "latest before Save As");
        window.SetPathChooser([&](bool) {
            const auto before = ReadKcd2(oldPath);
            stableInDialog = before.HasValue() && !WaitFor([&] {
                return ReadKcd2(oldPath).Value() != before.Value();
            }, 220);
            return newPath;
        });
        window.RunCommand("file.save_as");
    });
    const auto disconnect = qScopeGuard([&] { QObject::disconnect(target); });
    if (!WaitFor([&] { return window.DocumentPath() == newPath; }, 3000)) return false;
    const auto baseline = ReadKcd2(oldPath);
    if (!baseline.HasValue()) return false;
    controls.timer->setInterval(25);
    if (!Explain("Save As pauses auto writes and adopts the latest revision at the new path",
        entered && fresh && stableInDialog && ChangedOnDisk(newPath,{},window.Session().GetDocument().Revision())
        && !WaitFor([&] { return ReadKcd2(oldPath).Value() != baseline.Value(); },220))) return false;
    const auto originalNext = ReadKcd2(newPath);
    if (!originalNext.HasValue() || !AddWire(window, 53, "edited after Save As")) return false;
    window.RunCommand("file.save");
    return Explain("manual Save remains current through later timer ticks",
        ChangedOnDisk(newPath,originalNext.Value(),window.Session().GetDocument().Revision())
        && !WaitFor([&] { return ReadKcd2(oldPath).Value() != baseline.Value(); },180));
}

bool KeepFacePreview(V2MainWindow& window, const QString& path)
{
    const auto before = ReadKcd2(path);
    if (!before.HasValue()) return false;
    const geometry::Vector3 corners[]{{0,0,0},{10,0,0},{5,8,0}};
    std::vector<base::EntityId> wires;
    for (int i = 0; i < 3; ++i) {
        const auto edge = geometry::CurveSegment::MakeLine(corners[i],corners[(i+1)%3]);
        if (!edge.HasValue()) return false;
        wires.push_back(window.AddPlainWire({edge.Value()},"face preview boundary",false));
        if (wires.back().IsNil()) return false;
    }
    window.Viewport().SetSelection(app::SelectionSet{wires});
    window.RunCommand("surface.from_lines");
    auto& tool = window.LoopFacesTool();
    if (!tool.Active() || !tool.Plan().has_value() || tool.Plan()->faces.empty()) return false;
    const auto revision = window.Session().GetDocument().Revision();
    const auto faces = window.Session().GetDocument().EntitiesOfKind(domain::EntityKind::GuideSurface);
    return Explain("autosave publishes the wires while leaving the face preview pending",
        WaitFor([&] { return ChangedOnDisk(path,before.Value(),revision); },3000)
        && tool.Active() && tool.Plan().has_value() && window.Session().GetDocument().Revision() == revision
        && window.Session().GetDocument().EntitiesOfKind(domain::EntityKind::GuideSurface) == faces);
}

bool GeometryAndClose(V2MainWindow& window)
{
    QTemporaryDir files;
    if (!files.isValid() || !AddWire(window, 55, "save before computation")) return false;
    const auto path = files.filePath("while-calculating.kcd2");
    window.SetPathChooser([path](bool) { return path; });
    window.RunCommand("file.save_as");
    const auto before = ReadKcd2(path);
    const auto controls = Settings(window);
    if (!before.HasValue() || !Apply(controls, true, 1) || !AddWire(window, 56, "first pending revision")) return false;
    controls.timer->setInterval(20);
    int pulses = 0;
    bool earlyWrite = false;
    QTimer heartbeat;
    QObject::connect(&heartbeat,&QTimer::timeout,&window,[&] {
        ++pulses;
        earlyWrite |= ReadKcd2(path).Value() != before.Value();
    });
    heartbeat.start(15);
    (void)V2Calculation::Execute(&window,"計算とタイマーの試験", [] {
        std::this_thread::sleep_for(std::chrono::milliseconds(260));
    });
    heartbeat.stop();
    if (!Explain("the event loop responds and defers autosave while a worker is active",
        pulses >= 5 && !earlyWrite && WaitFor([&] {
            return ChangedOnDisk(path,before.Value(),window.Session().GetDocument().Revision());
        },3000))) return false;
    controls.dialog->hide();
    if (!KeepFacePreview(window,path)) return false;
    window.RunCommand("selection.activate");
    controls.timer->setInterval(60000);
    if (!AddWire(window, 57, "last unsaved edit before close")) return false;
    const auto previous = Copies(controls);
    const auto last = window.Session().GetDocument().Revision();
    const auto saved = ReadKcd2(path);
    const auto quitOnClose = QApplication::quitOnLastWindowClosed();
    QApplication::setQuitOnLastWindowClosed(false);
    const auto restoreQuit = qScopeGuard([&] { QApplication::setQuitOnLastWindowClosed(quitOnClose); });
    if (!window.close()) return false;
    const auto recovery = WaitForNewCopy(controls,previous,100);
    const bool preserved = saved.HasValue() && !recovery.isEmpty()
        && ChangedOnDisk(recovery,{},last) && ReadKcd2(path).Value() == saved.Value();
    window.show();
    return Explain("close preserves the last committed changes in recovery and stops the timer",
        preserved && !controls.timer->isActive()) && Apply(Settings(window),false,5);
}

bool UnwritableCopyDirectory(V2MainWindow& window)
{
    QTemporaryDir files;
    QDir parent(files.path());
    if (!files.isValid() || !parent.mkdir("active") || !AddWire(window,60,"source before failure")) return false;
    const auto path = parent.filePath("active/model.kcd2");
    window.SetPathChooser([path](bool) { return path; });
    window.RunCommand("file.save_as");
    const auto original = ReadKcd2(path);
    const auto controls = Settings(window);
    if (!original.HasValue() || !Apply(controls,true,1,1) || !parent.rename("active","parked")) return false;
    const auto disable = qScopeGuard([&] { Apply(Settings(window),false,5); });
    QFile block(parent.filePath("active"));
    if (!block.open(QIODevice::WriteOnly)) return false;
    block.close();
    const auto recovery = Copies(controls);
    controls.timer->setInterval(40);
    const bool failed = AddWire(window,61,"edit after folder failure")
        && WaitFor([&] { return controls.status->text().contains(QStringLiteral("失敗")); },3000);
    const auto old = ReadKcd2(parent.filePath("parked/model.kcd2"));
    if (!block.remove() || !parent.rename("parked","active")) return false;
    if (!Explain("a blocked copy folder leaves the work and recovery slot intact",
        failed && old.HasValue() && old.Value() == original.Value() && Copies(controls) == recovery)) return false;
    const auto next = WaitForDatedFile(QDir(parent.filePath("active")),{},3000);
    return Explain("a later interval retries the copy once the folder is available", !next.isEmpty()
        && ChangedOnDisk(next,{},window.Session().GetDocument().Revision())
        && ReadKcd2(path).Value() == original.Value());
}

#ifdef Q_OS_WIN
bool LongArchivePaths(V2MainWindow& window)
{
    QTemporaryDir files;
    if (!files.isValid()) return false;
    const QDir scratch(files.path());
    QString dir = "autosave";
    while (scratch.filePath(dir).size() < 285)
        dir += QStringLiteral("/深い場所の図面フォルダー");
    if (!scratch.mkpath(dir) || !AddWire(window,62,"original in a long folder")) return false;
    const QDir parent(scratch.filePath(dir));
    const auto path = parent.filePath("source.kcd2");
    window.SetPathChooser([path](bool) { return path; });
    window.RunCommand("file.save_as");
    const auto original = ReadKcd2(path);
    if (!Explain("ordinary save and reopen accept the long Unicode path",
        original.HasValue() && window.DocumentPath() == path && window.OpenDocumentFile(path))) return false;
    const auto controls = Settings(window);
    if (!Apply(controls,true,1,1) || !AddWire(window,63,"dated copy in a long folder")) return false;
    const auto disable = qScopeGuard([&] { Apply(Settings(window),false,5); });
    controls.timer->setInterval(40);
    const auto copy = WaitForDatedFile(parent,{},3000);
    const auto revision = window.Session().GetDocument().Revision();
    const auto before = Copies(controls);
    if (!Explain("a dated copy with a long path is readable without changing the source",
        !copy.isEmpty() && ChangedOnDisk(copy,{},revision) && ReadKcd2(path).Value() == original.Value()
        && window.OpenDocumentFile(copy) && window.DocumentPath() == copy)) return false;
    const auto recovery = WaitForNewCopy(controls,before,1000);
    return Explain("opening the copy also preserves the previous working edits in recovery",
        !recovery.isEmpty() && ChangedOnDisk(recovery,{},revision));
}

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
    const auto baseline = ReadKcd2(path);
    if (!baseline.HasValue()) return false;
    const auto native = QString::fromStdString(V2DocumentOpen::NativeArchivePath(path));
    const HANDLE lock = CreateFileW(reinterpret_cast<LPCWSTR>(native.utf16()), GENERIC_READ, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (lock == INVALID_HANDLE_VALUE) return false;
    const auto failed = AddWire(window, 40, "new edit during failed publication")
        && WaitFor([&] { return controls.status->text().contains(QStringLiteral("失敗")); }, 3000);
    const auto preserved = ReadKcd2(path);
    CloseHandle(lock);
    if (!Explain("the previous valid copy survives a denied file replacement", failed && preserved.HasValue()
        && preserved.Value() == baseline.Value())) return false;
    const auto revision = window.Session().GetDocument().Revision();
    return Explain("a later timer retries the same revision and publishes a valid copy", WaitFor([&] {
        const auto bytes = ReadKcd2(path);
        if (!bytes.HasValue() || bytes.Value() == baseline.Value()) return false;
        const auto loaded = io::LoadDocument(bytes.Value());
        return loaded.HasValue() && loaded.Value().snapshot.revision == revision;
    }, 3000));
}

bool LockedOverwrite(V2MainWindow& window)
{
    QTemporaryDir files;
    if (!files.isValid() || !AddWire(window, 57, "original for lock")) return false;
    const auto path = files.filePath("locked.kcd2");
    window.SetPathChooser([path](bool) { return path; });
    window.RunCommand("file.save_as");
    const auto original = ReadKcd2(path);
    const auto modified = QFileInfo(path).lastModified();
    const auto controls = Settings(window);
    if (!original.HasValue() || !Apply(controls,true,1)) return false;
    const auto disable = qScopeGuard([&] { Apply(controls,false,5); });
    const auto previous = Copies(controls);
    const auto native = QString::fromStdString(V2DocumentOpen::NativeArchivePath(path));
    const HANDLE lock = CreateFileW(reinterpret_cast<LPCWSTR>(native.utf16()), GENERIC_READ, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (lock == INVALID_HANDLE_VALUE) return false;
    controls.timer->setInterval(40);
    const auto failed = AddWire(window,58,"edit while the working KCD2 is locked")
        && WaitFor([&] { return controls.status->text().contains(QStringLiteral("失敗")); },3000);
    const auto preserved = ReadKcd2(path);
    const auto sameTime = QFileInfo(path).lastModified() == modified;
    CloseHandle(lock);
    return Explain("a locked overwrite retains the exact old file and creates no fallback copy",
        failed && sameTime && preserved.HasValue() && preserved.Value() == original.Value()
        && DatedFiles(QDir(files.path())).isEmpty() && Copies(controls) == previous)
        && Explain("the next interval publishes the still-unsaved revision",
        WaitFor([&] { return ChangedOnDisk(path,original.Value(),window.Session().GetDocument().Revision()); },3000));
}

#endif

int RequiredMode()
{
    return qEnvironmentVariable("KACHACAD_AUTOSAVE_REAL_MODE") == QStringLiteral("separate") ? 1 : 0;
}

bool RealMinute(V2MainWindow& window)
{
    const auto path = qEnvironmentVariable("KACHACAD_AUTOSAVE_OWNER_FILE");
    if (path.isEmpty() || !window.OpenDocumentFile(path)) return false;
    const auto original = ReadKcd2(path);
    if (!original.HasValue()) return false;
    const auto before = io::LoadDocument(original.Value());
    const auto modified = QFileInfo(path).lastModified();
    const auto controls = Settings(window);
    if (!before.HasValue() || !controls || !AddWire(window, 900, "owner model timer test")) return false;
    const auto count = window.Session().GetDocument().Snapshot().entities.size();
    const auto revision = window.Session().GetDocument().Revision();
    const QDir parent(QFileInfo(path).absolutePath());
    const auto previous = DatedFiles(parent);
    const int mode = RequiredMode();
    QElapsedTimer elapsed;
    elapsed.start();
    if (!Apply(controls, true, 1, mode)) return false;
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
    QString output;
    if (mode == 1) output = WaitForDatedFile(parent,previous,80000);
    else if (WaitFor([&] { return QFileInfo(path).lastModified() != modified
        && ChangedOnDisk(path,original.Value(),revision); },80000)) output = path;
    heartbeat.stop();
    longestGap = std::max(longestGap, elapsed.elapsed() - previousHeartbeat);
    Note(("real timer ms=" + std::to_string(elapsed.elapsed())
        + ", longest 100 ms heartbeat gap around publication=" + std::to_string(longestGap)).c_str());
    if (output.isEmpty()) Note(controls.status->text().toStdString().c_str());
    if (!Explain("one full real minute publishes the selected destination", !output.isEmpty()
        && elapsed.elapsed() >= 60000 && window.DocumentPath() == path)) return false;
    const auto bytes = ReadKcd2(output);
    const auto present = ReadKcd2(path);
    if (!bytes.HasValue() || !present.HasValue()) return false;
    const auto loaded = io::LoadDocument(bytes.Value());
    if (!loaded.HasValue()) return false;
    bool sideEntries = loaded.Value().sideEntries.size() == before.Value().sideEntries.size();
    for (const auto& entry : before.Value().sideEntries) {
        sideEntries &= std::any_of(loaded.Value().sideEntries.begin(), loaded.Value().sideEntries.end(),
            [&](const auto& other) { return other.path == entry.path && other.data == entry.data; });
    }
    const bool expectedSource = mode == 1
        ? present.Value() == original.Value() && QFileInfo(path).lastModified() == modified
        : present.Value() != original.Value() && QFileInfo(path).lastModified() != modified && DatedFiles(parent) == previous;
    if (!Explain("the real archive preserves unknown entries, source path and the intended revision",
        sideEntries && expectedSource && loaded.Value().snapshot.revision == revision
        && loaded.Value().snapshot.entities.size() == count)
        || !Explain("the event loop keeps responding during publication", longestGap > 0 && longestGap <= 500)) return false;
    const auto reference = parent.filePath("manual-reference.kcd2");
    window.SetPathChooser([reference](bool) { return reference; });
    window.RunCommand("file.save_as");
    const auto manual = ReadKcd2(reference);
    return Explain("the ordinary save path produces the same KCD2 bytes", manual.HasValue()
        && manual.Value() == bytes.Value());
}

bool PersistedAcrossProcess(V2MainWindow& window)
{
    const auto controls = Settings(window);
    return Explain("mode, enabled flag and interval survive a separate application process",
        controls && controls.enabled->isChecked() && controls.minutes->value() == 1 && controls.mode->currentIndex() == RequiredMode()
        && controls.timer->isActive() && controls.timer->interval() == 60000);
}

}

std::vector<SelfTestCase> AutosaveCases()
{
    std::vector<SelfTestCase> cases{
        {"HP-AS-01 settings apply and reload", Preferences},
        {"HP-AS-02 untitled autosave, preview, undo and recovery", Untitled},
        {"HP-AS-03 separate copies retain the original and preserve edits on switch", Named},
        {"HP-AS-06 default overwrite, undo branch, grid and archive extensions", Overwrite},
        {"HP-AS-07 manual Save and Save As around the timer", SaveAsRace},
        {"HP-AS-08 geometry worker deferral and safe close", GeometryAndClose},
        {"HP-AS-10 separate file write error and retry", UnwritableCopyDirectory},
        {"HP-AS-05 new document keeps unsaved edit without requiring the timer", PreserveOnNew}};
#ifdef Q_OS_WIN
    cases.push_back({"HP-AS-04 denied commit preserves copy and retries", LockedRecovery});
    cases.push_back({"HP-AS-09 locked working file preserves bytes and retries", LockedOverwrite});
    cases.push_back({"HP-AS-11 save and reopen below a long Windows path", LongArchivePaths});
#endif
    if (!QCoreApplication::arguments().contains(QStringLiteral("--self-test-all"))) {
        if (!qEnvironmentVariableIsEmpty("KACHACAD_AUTOSAVE_OWNER_FILE"))
            cases.push_back({"HP-AS-REAL owner KCD2 one-minute timer in selected mode", RealMinute});
        if (qEnvironmentVariableIsSet("KACHACAD_AUTOSAVE_REQUIRE_PERSISTENCE"))
            cases.push_back({"HP-AS-PERSIST settings survive application restart", PersistedAcrossProcess});
    }
    return cases;
}
}
