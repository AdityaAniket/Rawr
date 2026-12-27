#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>

#include "capture/multiframe/LadderPlan.h"
#include "capture/multiframe/MergeExposure.h"

using namespace rawrcam::capture::multiframe;

namespace {
// The vivo main camera's limits.
constexpr LadderLimits kPhone{34'592, 201'349'441, 50, 1600, 0};
bool near(double a, double b, double tolerance = 0.02) { return std::abs(a - b) <= tolerance; }
}  // namespace

// The step rule: a step with no usable frame ends the bracket there.
void stepRule() {
    const std::vector<LadderFrame> plan{{8'000'000, 100, -2.0}, {8'000'000, 100, -2.0}, {2'000'000, 100, -4.0},
                                        {500'000, 100, -6.0},   {60'000'000, 100, 3.0}};
    const auto frame = [](std::int64_t ns, double gain) { return LadderReceived{ns, 100, gain}; };
    const auto all = selectLadderShorts(plan, {frame(500'000, 64), frame(8'000'000, 4), frame(2'000'000, 16),
                                               frame(60'000'000, 0.125)});
    assert((all.frames == std::vector<std::size_t>{1, 2, 0}) && all.headroom == 16.0);
    const auto middleLost = selectLadderShorts(plan, {frame(8'000'000, 4), frame(500'000, 64)});
    assert((middleLost.frames == std::vector<std::size_t>{0}) && middleLost.headroom == 0.97 * 4);
    const auto guardLost = selectLadderShorts(plan, {frame(8'000'000, 4), frame(2'000'000, 16)});
    assert((guardLost.frames == std::vector<std::size_t>{0, 1}) && guardLost.headroom == 0.97 * 4);
    const auto firstLost = selectLadderShorts(plan, {frame(2'000'000, 16), frame(500'000, 64)});
    assert(firstLost.frames.empty() && firstLost.headroom == 1.0);
}

int main() {
    stepRule();
    // Dim room, 1/50 s ISO 400: ISO drops to base before the shutter shortens. Two steps of three, one guard frame.
    const auto dim = planLadder(20'000'000, 400, kPhone, kMaxLadderFrames);
    assert(dim.size() == kMaxLadderFrames);
    assert(dim[0].sensitivity == 100 && dim[0].exposureTimeNs == 20'000'000 && near(dim[0].ev, -2.0));
    assert(dim[3].sensitivity == 50 && dim[3].exposureTimeNs == 10'000'000 && near(dim[3].ev, -4.0));
    assert(dim[6].exposureTimeNs == 2'500'000 && near(dim[6].ev, -6.0));
    assert(dim[7].sensitivity == 400 && dim[7].exposureTimeNs == 66'666'667 && near(dim[7].ev, 1.737));
    assert(dim[8].exposureTimeNs == 66'666'667);

    // Daylight, 1/1000 s ISO 50: the guard stops at the fastest shutter.
    const auto day = planLadder(1'000'000, 50, kPhone, kMaxLadderFrames);
    assert(day.size() == kMaxLadderFrames);
    assert(day[0].exposureTimeNs == 250'000 && near(day[0].ev, -2.0));
    assert(day[3].exposureTimeNs == 62'500 && near(day[3].ev, -4.0) && day[5].exposureTimeNs == 62'500);
    assert(day[6].exposureTimeNs == 34'592 && near(day[6].ev, std::log2(34'592.0 / 1'000'000.0)));
    assert(day[7].exposureTimeNs == 8'000'000 && near(day[7].ev, 3.0) && day[8].exposureTimeNs == 8'000'000);

    // Without room, the frames per step are cut back evenly and no step is lost.
    assert(planLadder(30'000'000, 1600, kPhone, 7).size() == 7u);
    assert(planLadder(30'000'000, 1600, kPhone, 6).size() == 4u);

    // Already at the fastest shutter and base ISO: only the long step is left.
    const auto bright = planLadder(34'592, 50, kPhone, kMaxLadderFrames);
    assert(bright.size() == 2u && near(bright[0].ev, 3.0));

    // Already at the long cap: no long step.
    for (const auto& f : planLadder(66'666'667, 1600, kPhone, 14)) assert(f.ev < 0.0);

    // 50 Hz mains: shutters of a period or more are whole periods; a short step keeps its exposure through ISO.
    auto mains = kPhone;
    mains.flickerPeriodNs = 10'000'000;
    const auto lit = planLadder(30'000'000, 1600, mains, kMaxLadderFrames);
    assert(lit[0].exposureTimeNs == 30'000'000 && lit[0].sensitivity == 400 && near(lit[0].ev, -2.0));
    assert(lit[3].exposureTimeNs == 30'000'000 && lit[3].sensitivity == 100 && near(lit[3].ev, -4.0));
    assert(lit[6].exposureTimeNs < 30'000'000);
    assert(lit.size() == 9u && lit[7].exposureTimeNs == 60'000'000 && lit[7].sensitivity == 1600);

    // Short of ring slots: one frame per step first, then the last steps go.
    const auto five = planLadder(20'000'000, 400, kPhone, 5);
    assert(five.size() == 4u && five[0].exposureTimeNs != five[1].exposureTimeNs);
    const auto two = planLadder(20'000'000, 400, kPhone, 2);
    assert(two.size() == 2u && near(two[0].ev, -2.0) && near(two[1].ev, -4.0));
    assert(planLadder(20'000'000, 400, kPhone, 0).empty());
    assert(planLadder(0, 400, kPhone, 8).empty());
    assert(planLadder(20'000'000, 400, LadderLimits{}, 8).empty());
    // A sensor that reports 8 x the request. The normal frames' 1600 is capped (reported 3200 = 8 x 400): the report
    // stands. A short exposure reported at 800 was asked for 50 and is taken from the request.
    const auto frame = [](std::int64_t time, std::int32_t asked, std::int32_t reported) {
        rawrcam::metadata::FrameMetadataSnapshot m{};
        m.exposureTimeNs = time;
        m.requestedSensitivity = asked;
        m.sensitivity = reported;
        return m;
    };
    const auto exposures = ladderExposures(std::vector{frame(30'000'000, 1600, 3200), frame(10'000'000, 75, 600),
                                                       frame(34'592, 50, 800), frame(60'000'000, 400, 3200)});
    assert(exposures[0] == 30'000'000.0 * 3200.0);
    assert(exposures[1] == 10'000'000.0 * 600.0);
    assert(exposures[2] == 34'592.0 * 400.0);
    assert(exposures[3] == 60'000'000.0 * 3200.0);
    // A short exposure can also read low: the scale comes from the longest low request.
    const auto low = ladderExposures(std::vector{frame(30'000'000, 50, 400), frame(83'200, 50, 378)});
    assert(low[1] == 83'200.0 * 400.0);
    // Without requests the reports stand.
    const auto unasked = ladderExposures(std::vector<rawrcam::metadata::FrameMetadataSnapshot>{frame(1'000, 0, 100)});
    assert(unasked[0] == 100'000.0);

    // Three copies of a short step start at well separated points of the pulse on either mains frequency.
    for (const double pulseNs : {1.0e9 / 100.0, 1.0e9 / 120.0}) {
        std::array<double, 3> phase{};
        for (int i = 0; i < 3; ++i) phase[i] = std::fmod(i * double(kLadderShortFrameSpacingNs) / pulseNs, 1.0);
        std::sort(phase.begin(), phase.end());
        const double widest = std::max({phase[1] - phase[0], phase[2] - phase[1], 1.0 + phase[0] - phase[2]});
        assert(widest < 0.41);   // a lamp lit for that share of the pulse is caught by one of them
    }

    // The DNG's share of the headroom: all of it for bright scenes, 2 stops on a dark night, never more than there is.
    assert(ladderDngHeadroom(16.0f, 0.0f) == 16.0f);
    assert(ladderDngHeadroom(16.0f, 1.47f) == 8.0f);
    assert(ladderDngHeadroom(16.0f, 2.9f) == 4.0f);
    assert(ladderDngHeadroom(16.0f, 6.0f) == 4.0f);
    assert(ladderDngHeadroom(3.0f, 2.9f) == 3.0f);
    assert(ladderDngHeadroom(1.0f, 0.0f) == 1.0f);

    std::puts("ladder_plan_test OK");
    return 0;
}
