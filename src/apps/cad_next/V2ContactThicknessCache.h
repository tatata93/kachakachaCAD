#pragma once

#include "kachakacha/kernel/OcctContactStop.h"

#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <vector>

class V2ContactThicknessCache {
public:
    V2ContactThicknessCache() = default;
    ~V2ContactThicknessCache();
    V2ContactThicknessCache(const V2ContactThicknessCache&) = delete;
    V2ContactThicknessCache& operator=(const V2ContactThicknessCache&) = delete;

    using ThicknessPlacement = kachakacha::v2::fabrication::ThicknessPlacement;
    using Targets = std::vector<kachakacha::v2::kernel::ContactStopTarget>;
    using Result = kachakacha::v2::base::Result<kachakacha::v2::kernel::ContactThicknessBuild>;

    struct Request {
        std::uint64_t revision;
        std::uint64_t sourceHandle;
        std::string pickedFace;
        Targets targets;
        double thickness;
        ThicknessPlacement placement;
        bool correctOpposite;
        kachakacha::v2::geometry::GeometryTolerance tolerance;
        kachakacha::v2::domain::ThickenSideMethod sideMethod = kachakacha::v2::domain::ThickenSideMethod::Legacy;
    };

    std::optional<Result> Find(const Request& request);
    void Remember(Request request,const Result& result);
    void Clear();

private:
    struct Entry {
        Request request;
        kachakacha::v2::kernel::ContactThicknessBuild result;
        std::vector<kachakacha::v2::base::Diagnostic> notes;
        std::size_t bytes;
    };
    struct Rejection {
        Request request;
        kachakacha::v2::base::Diagnostic reason;
    };

    std::deque<Entry> entries_;
    std::optional<Rejection> separatedStart_;
};
