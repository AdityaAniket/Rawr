#include "camera/SunlightWhiteBalance.h"

#include <cassert>
#include <iostream>

using namespace rawrcam::camera;

static bool near(float a, float b) { return std::abs(a - b) < 0.002f; }

int main() {
    const auto main1x = sunlightWhiteBalance("2"), tele = sunlightWhiteBalance("4");
    // The photo of 12:43 (1/6300 at ISO 50): full strength, red to the ceiling, blue a little up.
    const float sun = sunlightWeight(159000, 50, main1x.aperture);
    assert(sun == 1.0f);
    std::array<float, 4> gains{2.775f, 1.0f, 1.0f, 1.403f};
    assert(limitSunlightRed(gains, main1x, sun) && near(gains[0], 2.42f) && near(gains[3], 1.449f));
    // A held still comes back with the limited gains: nothing more to do.
    const auto once = gains;
    assert(!limitSunlightRed(gains, main1x, sun) && gains == once);
    // Sunlight as it should be, and any other camera, stay.
    gains = {2.22f, 1.0f, 1.0f, 1.54f};
    assert(!limitSunlightRed(gains, main1x, sun) && gains[0] == 2.22f);
    gains = {2.775f, 1.0f, 1.0f, 1.403f};
    assert(!limitSunlightRed(gains, sunlightWhiteBalance("3"), sun) && gains[0] == 2.775f);
    // The tele, by its own ceiling (12:48, 1/934 at ISO 20).
    gains = {2.23f, 1.0f, 1.0f, 1.511f};
    assert(sunlightWeight(1071000, 20, tele.aperture) == 1.0f);
    assert(limitSunlightRed(gains, tele, 1.0f) && near(gains[0], 2.10f));
    // Closed clouds, shade and night: as the camera says.
    assert(sunlightWeight(1000000, 50, main1x.aperture) == 0.0f);
    assert(sunlightWeight(66666666, 797, main1x.aperture) == 0.0f);
    std::cout << "sunlight_white_balance_test passed\n";
    return 0;
}
