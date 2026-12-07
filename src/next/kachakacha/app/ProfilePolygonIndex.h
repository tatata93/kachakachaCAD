#pragma once

#include "kachakacha/geometry/CurveSampling.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <vector>

namespace kachakacha::v2::app::detail {

// Restrict ray crossing tests to edges spanning the query's v coordinate.
// The crossing expression and half-open endpoint convention are identical to
// ContainsPoint; this index changes neither the sampled boundary nor tolerance.
class ProfilePolygonIndex {
public:
    explicit ProfilePolygonIndex(const std::vector<geometry::Point2>& loop)
        : loop_(loop), order_(loop.size())
    {
        std::iota(order_.begin(), order_.end(), 0);
        for (const auto& p : loop)
            finite_ &= std::isfinite(p.u) && std::isfinite(p.v);
        nodes_.reserve(loop.size() * 2);
        if (finite_ && loop.size() >= 3) Build(0, loop.size());
    }

    [[nodiscard]] bool Contains(const geometry::Point2& point) const
    {
        if (!finite_ || !std::isfinite(point.u) || !std::isfinite(point.v))
            return geometry::ContainsPoint(loop_, point);
        return !nodes_.empty() && Crosses(0, point);
    }

private:
    struct Node {
        double low = 0, high = 0;
        std::size_t begin = 0, end = 0, left = 0, right = 0;
        bool leaf = true;
    };

    const geometry::Point2& Previous(std::size_t i) const
    {
        return loop_[i == 0 ? loop_.size() - 1 : i - 1];
    }

    double Low(std::size_t i) const { return std::min(loop_[i].v, Previous(i).v); }

    std::size_t Build(std::size_t begin, std::size_t end)
    {
        Node node;
        node.begin = begin; node.end = end;
        node.low = Low(order_[begin]);
        node.high = std::max(loop_[order_[begin]].v, Previous(order_[begin]).v);
        for (auto i = begin + 1; i < end; ++i) {
            node.low = std::min(node.low, Low(order_[i]));
            node.high = std::max({node.high, loop_[order_[i]].v, Previous(order_[i]).v});
        }
        const auto at = nodes_.size();
        nodes_.push_back(node);
        if (end - begin <= 16) return at;
        const auto middle = begin + (end - begin) / 2;
        std::nth_element(order_.begin() + begin, order_.begin() + middle, order_.begin() + end,
            [&](auto a, auto b) { return Low(a) < Low(b) || (Low(a) == Low(b) && a < b); });
        const auto left = Build(begin, middle), right = Build(middle, end);
        nodes_[at].left = left; nodes_[at].right = right; nodes_[at].leaf = false;
        return at;
    }

    bool Crosses(std::size_t at, const geometry::Point2& point) const
    {
        const auto& node = nodes_[at];
        if (point.v < node.low || point.v >= node.high) return false;
        if (!node.leaf) return Crosses(node.left, point) != Crosses(node.right, point);
        bool inside = false;
        for (auto i = node.begin; i < node.end; ++i) {
            const auto& a = loop_[order_[i]];
            const auto& b = Previous(order_[i]);
            if ((a.v > point.v) == (b.v > point.v)) continue;
            const double denominator = b.v - a.v;
            if (denominator == 0.0) continue;
            const double crossU = a.u + (point.v - a.v) / denominator * (b.u - a.u);
            if (point.u < crossU) inside = !inside;
        }
        return inside;
    }

    const std::vector<geometry::Point2>& loop_;
    std::vector<std::size_t> order_;
    std::vector<Node> nodes_;
    bool finite_ = true;
};

} // namespace kachakacha::v2::app::detail
