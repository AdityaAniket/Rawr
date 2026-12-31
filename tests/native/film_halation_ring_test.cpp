// Rawr 17U fork: the ring halo of CineStill 800T (native/spektrafilm/include/spektrafilm/HalationRing.h): the way
// SpektraHalation.comp draws it (wide steps from the first stage's result) against the four Gaussians themselves,
// its shape around a point light, and the room it asks for around a tile.
#include <cassert>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "spektrafilm/HalationRing.h"

namespace ring = spektrafilm_native::ring;
using Line = std::vector<double>;

// One blur pass as the shader does it (ringSample), along one axis.
static Line pass(const Line& in, double sigma, int step, double cap) {
    const double reach = std::ceil(3.0 * sigma);
    const int count = static_cast<int>(std::min(reach, cap)) / step, n = static_cast<int>(in.size());
    const double inv = double(step) * step / (sigma * sigma);
    const double floorWeight = reach > cap ? std::exp(-0.5 * (count + 1.0) * (count + 1.0) * inv) : 0.0;
    Line out(in.size());
    for (int x = 0; x < n; ++x) {
        double sum = 1.0 - floorWeight, value = in[x] * sum;
        for (int i = 1; i <= count; ++i) {
            const double w = std::max(std::exp(-0.5 * i * i * inv) - floorWeight, 0.0);
            value += w * (in[std::max(x - i * step, 0)] + in[std::min(x + i * step, n - 1)]);
            sum += 2.0 * w;
        }
        out[x] = value / sum;
    }
    return out;
}

int main() {
    for (int c = 0; c < 3; ++c) {
        double sum = 0.0;
        for (int k = 0; k < ring::kComponents; ++k) sum += ring::kWeight[k][c];
        assert(std::fabs(sum - 1.0) < 1e-4);
        for (int k = ring::kFirstStage + 1; k < ring::kComponents; ++k)
            assert(ring::kSigmaOverBase[k][c] > ring::kSigmaOverBase[ring::kFirstStage][c]);
    }
    // 12 MP (8.8 um a pixel), 24 MP and 50 MP: a point's profile through the shader's steps, and the Gaussians' own.
    for (const auto& [pixelUm, longEdge] : {std::pair{8.8f, 4096u}, std::pair{6.2f, 5792u}, std::pair{4.4f, 8192u}}) {
        const ring::Geometry g = ring::geometry(pixelUm, 1.0f, longEdge, 10u);
        assert(g.reach[1] + std::max(g.reach[2], g.reach[3]) + 2u + 10u + 8u <= ring::overlap(longEdge) + 2u);
        for (int c = 0; c < 3; ++c) {
            Line point(2001, 0.0);
            point[1000] = 1.0;
            const int step = std::max(static_cast<int>(std::floor(ring::kWideStepOverBase * g.basePx)), 1);
            Line first, sum(point.size(), 0.0), exact(point.size(), 0.0);
            for (int k = 0; k < ring::kComponents; ++k) {
                const bool wide = k > ring::kFirstStage;
                const double sigma = double(ring::stageSigma(k, c)) * g.basePx;
                const Line blurred = pass(wide ? first : point, sigma, wide ? step : 1, wide ? g.wideCap : g.reach[1]);
                if (k == ring::kFirstStage) first = blurred;
                const double own = double(ring::kSigmaOverBase[k][c]) * g.basePx;
                for (int x = 0; x < 2001; ++x) {
                    const double d = x - 1000.0;
                    sum[x] += ring::kWeight[k][c] * blurred[x];
                    exact[x] += ring::kWeight[k][c] * std::exp(-0.5 * d * d / (own * own)) / (own * std::sqrt(2.0 * M_PI));
                }
            }
            double peak = 0.0, worst = 0.0, total = 0.0;
            for (int x = 0; x < 2001; ++x) {
                peak = std::max(peak, exact[x]);
                worst = std::max(worst, std::fabs(sum[x] - exact[x]));
                total += sum[x];
            }
            assert(std::fabs(total - 1.0) < 0.01);
            assert(worst < 0.03 * peak);
        }
    }
    // Around a point light red shows a rim: brighter at about two base thicknesses than at one.
    const auto red = [](double r) {
        double v = 0.0;
        for (int k = 0; k < ring::kComponents; ++k) {
            const double s = ring::kSigmaOverBase[k][0];
            v += ring::kWeight[k][0] * std::exp(-0.5 * r * r / (s * s)) / (s * s);
        }
        return v;
    };
    assert(red(2.0) > red(0.9) && red(2.0) > red(5.0));
    // The shader repeats the header's numbers.
    std::ifstream file(RAWR_SOURCE_ROOT "/native/spektrafilm/shaders/SpektraHalation.comp");
    const std::string shader{std::istreambuf_iterator<char>(file), {}};
    assert(!shader.empty());
    for (const auto& table : {ring::kSigmaOverBase, ring::kWeight})
        for (int k = 0; k < ring::kComponents; ++k) {
            char row[96];
            std::snprintf(row, sizeof row, "vec3(%.6f, %.6f, %.6f)", double(table[k][0]), double(table[k][1]),
                          double(table[k][2]));
            assert(shader.find(row) != std::string::npos);
        }
    assert(shader.find("kRingBaseUm = 120.0;") != std::string::npos && ring::kBaseThicknessUm == 120.0f);
    assert(shader.find("kRingWideStep = 0.8;") != std::string::npos && ring::kWideStepOverBase == 0.8f);
    std::puts("film_halation_ring_test: ok");
}
