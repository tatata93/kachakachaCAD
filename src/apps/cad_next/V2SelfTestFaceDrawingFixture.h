#pragma once
#include "kachakacha/base/Ids.h"
#include "kachakacha/geometry/Vector3.h"
#include <QPointF>
class QWidget;
class V2MainWindow;
namespace kachakacha::v2::selftest::facefixture {
base::EntityId MakeGuide(V2MainWindow&,double height=12,bool tilted=false,bool holes=false);
void Setup(V2MainWindow&);
void Click(QWidget&, QPointF);
bool ClickWorld(V2MainWindow&, geometry::Vector3);
bool DrawOnGrid(V2MainWindow&);
bool OffsetUsesCurrentInputs(V2MainWindow&);
}
