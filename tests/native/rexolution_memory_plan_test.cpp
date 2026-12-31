// When a burst has the memory for Rexolution.
#include "capture/multiframe/RexolutionMemoryPlan.h"

#include <cstdio>

using namespace rawrcam::capture::multiframe;

int main() {
    int failures = 0;
    const auto expect = [&](bool ok, const char* what) {
        if (!ok) std::printf("FAIL: %s\n", what), ++failures;
    };
    constexpr std::uint64_t MB = 1024u * 1024u, arena = 696 * MB, refinement = 532 * MB;
    const auto plan = [&](std::uint64_t held, std::uint64_t frames, std::uint64_t available) {
        return planRexolutionMemory(arena, held * MB, frames * MB, refinement, available * MB);
    };
    expect(plan(0, 0, 4000).needed - plan(752, 0, 4000).needed == arena, "an arena that is held is not asked for again");
    expect(plan(300, 0, 4000).needed == plan(0, 0, 4000).needed - 300 * MB, "one held in part counts in part");
    expect(plan(752, 100, 4000).needed == plan(752, 0, 4000).needed + 100 * MB, "frames still to be loaded count");
    for (const std::uint64_t available : {1466, 1685, 1697, 1896})
        expect(plan(752, 0, available).run, "a 12 GB phone with the arena warm runs it");
    expect(!plan(752, 0, 1200).run, "not when the reserve would be used up");
    expect(!plan(0, 0, 1466).run, "not when the arena is still to come");
    expect(plan(0, 0, 0).run, "unknown memory does not stop it");
    return failures != 0;
}
