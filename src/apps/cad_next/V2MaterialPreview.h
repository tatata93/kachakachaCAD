#pragma once
#include "kachakacha/geometry/ScreenMapping.h"
#include "kachakacha/modeling/ShapeMesh.h"
#include <QString>
#include <algorithm>
#include <vector>

class QPainter;
namespace v2preview {
using Point = kachakacha::v2::geometry::Vector3;
using Paths = std::vector<std::vector<Point>>;

// Both drawing passes must agree which layer owns the thickness preview.
inline bool HasThicknessArrow(const auto& labels)
{
    return std::any_of(labels.begin(), labels.end(), [](const auto& label) {
        return label.arrowToward && label.text.startsWith(QStringLiteral("SURFACE"));
    });
}

// Only the live wire drag lacks a kernel mesh. Keep each set of coplanar
// contours together so counters in letters and nested loops remain open.
void AppendCaps(const Paths& contours, Paths& faces);
void DrawMaterial(QPainter& painter, const kachakacha::v2::geometry::ScreenMapping& mapping,
    Point forward, const Paths& edges, const Paths& faces,
    const kachakacha::v2::modeling::ShapeMesh* smooth = nullptr);
}
