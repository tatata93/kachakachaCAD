#pragma once

#include <QObject>
#include <QString>
#include <memory>
#include <string_view>

class V2MainWindow;

class V2Autosave final : public QObject {
public:
    static void Attach(V2MainWindow& window);
    static void Adopted(V2MainWindow& window);
    static void PathChanged(V2MainWindow& window);
    static void SetManualSaveActive(V2MainWindow& window, bool active);
    static void ManuallySaved(V2MainWindow& window, std::string_view archive);
    static void HistoryMoved(V2MainWindow& window);
    static bool PreserveBeforeReplace(V2MainWindow& window);
    static void ShowSettings(V2MainWindow& window);
    static bool IsRecoveryPath(const QString& path);

    ~V2Autosave() override;

private:
    explicit V2Autosave(V2MainWindow& window);
    bool eventFilter(QObject* watched, QEvent* event) override;
    static V2Autosave* Find(V2MainWindow& window);

    struct State;
    std::unique_ptr<State> state_;
};
