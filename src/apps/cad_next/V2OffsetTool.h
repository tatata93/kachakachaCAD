#pragma once
#include <QWidget>
#include <functional>
#include <memory>
#include <span>
#include "kachakacha/app/PlaneFocus.h"
namespace kachakacha::v2::domain { struct TransformWireDefinition; }
class V2MainWindow;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QCloseEvent;
struct V2DrawingProjectionStats;
class V2OffsetTool final:public QWidget {
public:
    static void Open(V2MainWindow&);
    static void Refresh(V2MainWindow&);
    static bool Key(V2MainWindow&,int);
    static void AdoptAddedWires(V2MainWindow&, std::span<const kachakacha::v2::base::EntityId>,
        const std::function<void()>& adopt);
    ~V2OffsetTool() override;
    static kachakacha::v2::base::Result<std::vector<kachakacha::v2::geometry::CurveSegment>> Evaluate(
        V2MainWindow&, const kachakacha::v2::domain::TransformWireDefinition&,
        const std::vector<kachakacha::v2::geometry::CurveSegment>&,
        const kachakacha::v2::geometry::GeometryTolerance&, V2DrawingProjectionStats* stats = nullptr);
    static kachakacha::v2::base::Result<kachakacha::v2::modeling::WorkPlaneFrame> PlaneFor(
        V2MainWindow&,const std::vector<kachakacha::v2::geometry::CurveSegment>&);
protected:
    void closeEvent(QCloseEvent*) override;
private:
    struct GeometryMemo;
    explicit V2OffsetTool(V2MainWindow&);
    kachakacha::v2::base::Result<kachakacha::v2::modeling::WorkPlaneFrame> TargetFrame() const;
    GeometryMemo& Prepare(const std::vector<kachakacha::v2::geometry::CurveSegment>&,
        const std::optional<kachakacha::v2::modeling::WorkPlaneFrame>&,
        const kachakacha::v2::geometry::GeometryTolerance&);
    void Preview();
    void Confirm();
    V2MainWindow& window_;
    QComboBox* plane_=nullptr;
    QDoubleSpinBox* distance_=nullptr;
    QLabel* status_=nullptr;
    std::unique_ptr<GeometryMemo> memo_;
    bool confirming_ = false;
};
