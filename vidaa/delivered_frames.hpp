#pragma once
#include <cstdint>
#include <optional>

namespace hotaru_vidaa {

// Count missing picture indices at the input of the VIDAA client. This is
// independent of whether Core recovered a reference or requested an IDR.
class DeliveredFrames {
    std::optional<std::uint16_t> previous_;

public:
    void reset() noexcept { previous_.reset(); }

    std::int32_t observe(std::uint16_t index, std::int32_t reported, bool header) noexcept {
        if (header) return 0;
        if (!previous_) {
            previous_ = index;
            return reported > 0 ? reported : 0;
        }
        // Same serial arithmetic as Core's VideoAssembler. A duplicate,
        // late or unordered picture cannot move the baseline backwards.
        const auto step = static_cast<std::uint16_t>(index - *previous_);
        if (!step || step >= 0x8000u) return 0;
        previous_ = index;
        // FEC and dependency reports can overlap and omit frames discarded
        // during IDR wait. The observed gap already covers all of them.
        return step - 1;
    }
};

} // namespace hotaru_vidaa
