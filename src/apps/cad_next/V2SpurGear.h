#pragma once
#include <functional>
class V2MainWindow;
void OpenSpurGear(V2MainWindow& window, std::function<void(double)> refresh);
