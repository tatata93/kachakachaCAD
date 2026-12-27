#pragma once
#include <QStringList>
#include <optional>
class QMainWindow;
class V2MainWindow;
std::optional<QStringList> DesktopLaunchArguments(int argc, char** argv);
void PrepareDesktopLaunch(const QStringList& arguments);
void ObserveDesktopStartup(QMainWindow& window);
void StartDesktopDocument(V2MainWindow& window, const QString& path, int width, int height);
