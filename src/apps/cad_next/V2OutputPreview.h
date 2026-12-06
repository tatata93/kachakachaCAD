#pragma once
#include <QWidget>
#include <QPointF>
#include "V2GpuRenderer.h"
#include "kachakacha/modeling/ShapeMesh.h"
#include "kachakacha/geometry/ScreenMapping.h"
#include <optional>
#include <vector>
class QPaintEvent;
class QMouseEvent;
class QWheelEvent;
class V2OutputPreview final:public QWidget {
public:
    explicit V2OutputPreview(QWidget* parent=nullptr);
    void SetModels(std::vector<kachakacha::v2::modeling::ShapeMesh> models);
    void SetInspectionHighlights(std::vector<std::size_t> faces,
        std::vector<std::vector<kachakacha::v2::geometry::Vector3>> edges,
        std::vector<kachakacha::v2::geometry::Vector3> vertices,
        std::optional<kachakacha::v2::geometry::Vector3> fold);
    void Fit();
protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void wheelEvent(QWheelEvent*) override;
private:
    std::vector<kachakacha::v2::modeling::ShapeMesh> models_;
    std::vector<std::size_t> inspectionFaces_;
    std::vector<std::vector<kachakacha::v2::geometry::Vector3>> inspectionEdges_;
    std::vector<kachakacha::v2::geometry::Vector3> inspectionVertices_;
    std::optional<kachakacha::v2::geometry::Vector3> inspectionFold_;
    kachakacha::v2::geometry::Bounds3 bounds_;
    kachakacha::v2::geometry::ScreenMapping mapping_;
    V2GpuRenderer renderer_;
    std::uint64_t sceneRevision_=0;
    double yaw_=-0.7853981634,pitch_=0.6154797087,zoom_=1;
    QPointF last_,pan_;
};
