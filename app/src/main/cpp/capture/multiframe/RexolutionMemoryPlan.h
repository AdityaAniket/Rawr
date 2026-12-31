#pragma once
// Whether a burst has the memory for Rexolution; without it the shot is an ordinary merge.
#include <algorithm>
#include <cstdint>

namespace rawrcam::capture::multiframe {

struct RexolutionMemoryPlan {
    // Left to the system, the viewfinder and the 24 MP outputs.
    static constexpr std::uint64_t kReserveBytes = 768ull * 1024u * 1024u;
    std::uint64_t needed = 0;
    bool run = false;
};

// `arena`: what the merge arena takes; `heldArena`: what of it is allocated already (the camera keeps one warm), which
// `available` no longer contains; `frames`: raw frames still to be loaded; `available` 0 = unknown, not gated on.
constexpr RexolutionMemoryPlan planRexolutionMemory(std::uint64_t arena, std::uint64_t heldArena, std::uint64_t frames,
                                                    std::uint64_t refinement, std::uint64_t available) noexcept {
    const std::uint64_t needed =
        arena - std::min(arena, heldArena) + frames + refinement + RexolutionMemoryPlan::kReserveBytes;
    return {needed, available == 0 || available >= needed};
}

}  // namespace rawrcam::capture::multiframe
