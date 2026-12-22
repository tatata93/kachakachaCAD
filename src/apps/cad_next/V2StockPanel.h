#pragma once
#include "kachakacha/kernel/OcctExtrude.h"
#include "kachakacha/kernel/OcctBoolean.h"
#include "kachakacha/document/Document.h"
#include <QWidget>
#include <functional>

class QComboBox;
class QLabel;
class V2MainWindow;
class V2StockPanel final : public QWidget {
public:
    using Id=kachakacha::v2::base::EntityId;
    using ShapeId=kachakacha::v2::modeling::KernelShapeHandle;
    using Result=kachakacha::v2::base::Result<kachakacha::v2::kernel::ExtrudeBuildResult>;
    V2StockPanel(QWidget* parent,QComboBox* operation);
    static V2StockPanel& Of(QWidget& shelf);
    void Bind(V2MainWindow& window,std::function<void()> changed);
    void Reset();
    bool Enabled() const;
    bool Subtract() const;
    std::string Key() const;
    std::vector<Id> stocks;
    Result Apply(const std::vector<ShapeId>& tools,const std::function<ShapeId(Id)>& lookup,double tolerance) const;
    bool HideInputs(kachakacha::v2::document::Document& doc) const;
private:
    void Refresh();
    V2MainWindow* window_=nullptr;
    QComboBox* mode_=nullptr;
    QLabel* names_=nullptr;
    std::function<void()> changed_;
    bool thickness_=false;
};
