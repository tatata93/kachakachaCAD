#pragma once

#include "kachakacha/modeling/ShapeMesh.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <utility>
#include <vector>

// Only the temporary illustration imported into the instruction editor.
// Never use the result to alter a CAD edge, a fold definition or the model mesh.
namespace instruction_detail {
using Edges = decltype(kachakacha::v2::modeling::ShapeMesh::edges);

inline Edges VisibleCreases(const kachakacha::v2::modeling::ShapeMesh& mesh)
{
    using namespace kachakacha::v2::geometry;
    using Point = std::array<double, 3>;
    const auto key = [](Vector3 a, Vector3 b) {
        Point p{a.x, a.y, a.z}, q{b.x, b.y, b.z};
        return p < q ? std::make_pair(p, q) : std::make_pair(q, p);
    };
    struct Adjacent {
        int count = 0;
        Vector3 first{};
        bool shallow = false;
    };
    // Exact edges only. A nearby wire, an open boundary, a curved polyline or
    // a non-manifold junction is not evidence of a shared straight edge.
    std::map<std::pair<Point, Point>, Adjacent> candidates;
    for (const auto& edge : mesh.edges) {
        if (edge.size() == 2 && edge[0].IsFinite() && edge[1].IsFinite())
            candidates.try_emplace(key(edge[0], edge[1]));
    }
    if (candidates.empty() || mesh.triangles.empty()) return mesh.edges;
    constexpr double threshold = 0.9986295347545738; // cos(3 degrees)
    for (const auto& tri : mesh.triangles) {
        const auto& p = tri.points;
        if (!p[0].IsFinite() || !p[1].IsFinite() || !p[2].IsFinite()) return mesh.edges;
        const auto normal = Cross(p[1] - p[0], p[2] - p[0]);
        for (int i = 0; i < 3; ++i) {
            const auto found = candidates.find(key(p[i], p[(i + 1) % 3]));
            if (found == candidates.end()) continue;
            auto& pair = found->second;
            if (++pair.count == 1) pair.first = normal;
            else if (pair.count == 2) {
                const double lengths = pair.first.Length() * normal.Length();
                pair.shallow = lengths > 0 && Dot(pair.first, normal) > (threshold + 1.e-14) * lengths;
            }
        }
    }
    Edges result;
    result.reserve(mesh.edges.size());
    for (const auto& edge : mesh.edges) {
        if (edge.size() == 2 && edge[0].IsFinite() && edge[1].IsFinite()) {
            const auto& pair = candidates.at(key(edge[0], edge[1]));
            if (pair.count == 2 && pair.shallow) continue;
        }
        result.push_back(edge);
    }
    return result;
}
} // namespace instruction_detail
