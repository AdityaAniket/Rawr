// The light meter reads a recording's picture (camera colour before white balance) as it reads the viewfinder's.
#include <cassert>
#include <cmath>
#include <cstdio>

#include "color/SceneMeterColor.h"

using rawrcam::color::sceneMeterColor;

namespace {
bool near(float a, float b) { return std::abs(a - b) <= 1e-5f * (1.0f + std::abs(b)); }
}  // namespace

int main() {
    // A warm lamp on the 1x: camera -> linear sRGB -> AP1, column-major, and its white balance.
    const std::array<float, 9> cameraToAp1{0.8360f, 0.0070f, 0.0896f, -0.0983f, 0.8245f, -0.9199f, 0.2632f, 0.1687f, 1.8322f};
    const std::array<float, 4> wb{1.8643f, 1.0f, 1.0f, 2.2480f};
    const auto view = sceneMeterColor(cameraToAp1, wb, true), take = sceneMeterColor(cameraToAp1, wb, false);
    const std::array<float, 3> gains{wb[0], 1.0f, wb[3]};
    const std::array<float, 3> pixels[] = {{0.1f, 0.19f, 0.08f}, {0.5f, 0.2f, 0.05f}, {0.02f, 0.1f, 0.3f}, {1.0f, 1.0f, 1.0f}};
    for (const auto& camera : pixels) {
        float viewLuma = 0.0f, takeLuma = 0.0f;
        for (std::size_t c = 0; c < 3; ++c) {
            viewLuma += view.luma[c] * camera[c] * gains[c];
            takeLuma += take.luma[c] * camera[c];
            // How near a channel is to clipping.
            assert(near(camera[c] * gains[c] / view.ceilings[c], camera[c] / take.ceilings[c]));
        }
        assert(near(viewLuma, takeLuma));
    }
    assert(near(view.whiteLuma, take.whiteLuma));
    // The WB sampler's sums get the same gains, so a pick in a take sees what a pick in the viewfinder sees.
    for (std::size_t c = 0; c < 3; ++c) assert(view.toBalanced[c] == 1.0f && near(take.toBalanced[c], gains[c]));
    // What it was before: a grey pixel of the take read as if it were balanced.
    float grey = 0.0f, wrong = 0.0f;
    for (std::size_t c = 0; c < 3; ++c) {
        grey += take.luma[c] * 0.18f / gains[c];
        wrong += view.luma[c] * 0.18f / gains[c];
    }
    assert(std::log2(wrong / grey) < -0.3f);
    std::puts("SCENE_METER_COLOR_PASS");
}
