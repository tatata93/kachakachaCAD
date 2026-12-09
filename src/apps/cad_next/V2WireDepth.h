#pragma once
#include "kachakacha/geometry/ScreenMapping.h"
#include "kachakacha/modeling/ShapeMesh.h"
#include <span>
#include <vector>

// Display-only occlusion: identical pixel centers, depth and coverage rules to
// SurfaceRaster, without allocating colors or calculating lighting per pixel.
class V2WireDepth {
public:
    V2WireDepth(int width,int height);
    void Draw(const kachakacha::v2::modeling::MeshTriangle& triangle,
        const kachakacha::v2::geometry::ScreenMapping& mapping,
        const kachakacha::v2::geometry::Vector3& forward,bool closed);
    void DrawMeshes(std::span<const kachakacha::v2::modeling::ShapeMesh* const> meshes,
        const kachakacha::v2::geometry::ScreenMapping& mapping,
        const kachakacha::v2::geometry::Vector3& forward);
    const std::vector<double>& Depths() const {return depths_;}
private:
    int width_,height_;
    std::vector<double> depths_;
};
