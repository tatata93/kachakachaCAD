#pragma once
#include <QStringList>
class QMainWindow;
class V2MainWindow;
void PrepareDesktopLaunch(const QStringList& arguments);
void ObserveDesktopStartup(QMainWindow& window);
void StartDesktopDocument(V2MainWindow& window, const QString& path, int width, int height);
