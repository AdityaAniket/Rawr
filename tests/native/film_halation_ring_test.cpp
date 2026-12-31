// Rawr 17U fork: the ring halo of CineStill 800T (native/spektrafilm/include/spektrafilm/HalationRing.h): the way
// SpektraHalation.comp draws it (on a reduced picture, the wide ones from the first stage's result in wide steps)
// against the four Gaussians themselves, its shape around a point light, and the room its reduced picture needs.
#include <algorithm>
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

// One blur pass as the shader does it (ringBlur), along one axis.
static Line pass(const Line& in, double sigma, int step) {
    const int count = static_cast<int>(std::ceil(3.0 * sigma)) / step, n = static_cast<int>(in.size());
    const double inv = double(step) * step / (sigma * sigma);
    Line out(in.size());
    for (int x = 0; x < n; ++x) {
        double sum = 1.0, value = in[x];
        for (int i = 1; i <= count; ++i) {
            const double w = std::exp(-0.5 * i * i * inv);
            value += w * (in[std::max(x - i * step, 0)] + in[std::min(x + i * step, n - 1)]);
            sum += 2.0 * w;
        }
        out[x] = value / sum;
    }
    return out;
}

// The halo of one layer, along one axis, as the shader's passes 10 to 13 draw it.
static Line halo(const Line& in, const ring::Geometry& g, int c) {
    const int n = static_cast<int>(in.size()), s = static_cast<int>(g.scale);
    const int cells = static_cast<int>(ring::cellCount(static_cast<unsigned>(n), g.scale));
    assert(3 * cells * cells <= n * n);  // its three planes share one full-size buffer
    Line reduced(cells, 0.0), first, sum(cells, 0.0), out(in.size());
    for (int i = 0; i < cells; ++i) {
        const int from = i * s, to = std::min(from + s, n);
        for (int x = from; x < to; ++x) reduced[i] += in[x] / (to - from);
    }
    for (int k = 0; k < ring::kComponents; ++k) {
        const bool wide = k > ring::kFirstStage;
        const double sigma = std::max(double(ring::stageSigma(k, c, g.basePx, g.scale)), 1e-6);
        const Line blurred = k == 0 ? reduced
                                    : pass(wide ? first : reduced, sigma, wide ? ring::wideStep(g.basePx, g.scale) : 1);
        if (k == ring::kFirstStage) first = blurred;
        for (int i = 0; i < cells; ++i) sum[i] += ring::kWeight[k][c] * blurred[i];
    }
    for (int x = 0; x < n; ++x) {
        const double at = (x + 0.5) / s - 0.5, low = std::floor(at), part = at - low;
        const auto cell = [&](int i) { return sum[std::clamp(i, 0, cells - 1)]; };
        out[x] = cell(int(low)) * (1.0 - part) + cell(int(low) + 1) * part;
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
    // The viewfinder (34 um a pixel), 12 MP, 24 MP and 50 MP: a small light in the dark, through the shader's passes and
    // through the Gaussians themselves, compared in the exposure the film ends up with.
    for (const auto& [pixelUm, longEdge] :
         {std::pair{34.2f, 1024u}, std::pair{8.8f, 4096u}, std::pair{6.2f, 5792u}, std::pair{4.4f, 8192u}}) {
        const ring::Geometry g = ring::geometry(pixelUm, 1.0f, longEdge);
        assert(g.scale == (longEdge > 6000u ? 8u : longEdge > 2048u ? 4u : 2u));
        const int lamp = std::max(static_cast<int>(g.basePx * 0.5f), 2);
        for (int c = 0; c < 3; ++c) {
            Line light(2003, 0.01);
            for (int x = 0; x < lamp; ++x) light[1001 + x] = 4.0;
            const Line drawn = halo(light, g, c);
            double worst = 0.0;
            for (int x = 0; x < 2003; ++x) {
                double exact = 0.01;
                for (int k = 0; k < ring::kComponents; ++k) {
                    const double r = std::sqrt(2.0) * ring::kSigmaOverBase[k][c] * g.basePx;
                    exact += ring::kWeight[k][c] * 3.99 * 0.5 *
                             (std::erf((x - 1001 + 0.5) / r) - std::erf((x - 1001 - lamp + 0.5) / r));
                }
                const double a = ring::kStrength[c];
                worst = std::max(worst, std::fabs(std::log2((light[x] + a * drawn[x]) / (light[x] + a * exact))));
            }
            assert(worst < 0.2);
        }
    }
    // The buffer made for the largest picture holds the cells of every smaller one, whatever the film's format or scale.
    for (const unsigned edge : {1024u, 3000u, 3001u, 4096u, 5680u, 6001u, 8192u})
        for (unsigned w = 64u; w <= edge; w += 61u)
            for (const float um : {1.4f, 4.4f, 8.8f, 34.0f, 120.0f}) {
                const unsigned scale = ring::geometry(um, 1.0f, edge).scale, h = std::max(w * 3u / 4u, 64u);
                assert(std::uint64_t(ring::cellCount(w, scale)) * ring::cellCount(h, scale) * 48u <=
                       ring::cellBytes(edge, edge * 3u / 4u));
                assert(8u % scale == 0u);  // the pieces it is drawn in are whole cells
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
    assert(shader.find("kRingWideStep = 0.9;") != std::string::npos && ring::kWideStepOverBase == 0.9f);
    std::puts("film_halation_ring_test: ok");
}
