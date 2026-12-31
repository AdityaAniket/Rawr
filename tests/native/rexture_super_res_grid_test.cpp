// Which part of the frame Rexolution refines, and at what scale.
#include <rawr/raw_gpu_pipeline/RextureSuperRes.h>

#include <cmath>
#include <cstdio>

using Sr = rawr::raw_gpu_pipeline::RextureSuperRes;

int main() {
    int failures = 0;
    const auto expect = [&](bool ok, const char* what) {
        if (!ok) std::printf("FAIL: %s\n", what), ++failures;
    };
    constexpr std::uint32_t w = 4080, h = 3064;
    const auto whole = Sr::wholeFrame(w, h);
    expect(whole.fits(w, h) && whole.extent().width == 5648 && whole.extent().height == 4242, "whole frame: 24 MP");
    for (std::uint32_t n = 512; n < 5000; n += 2)
        expect(Sr::wholeFrame(n, n).extent().width == n * 18u / 13u / 2u * 2u, "18/13 of a side, whole and even");
    for (const double target : {12.5e6, 24e6})
        for (double zoom = 0.5; zoom < 6.0; zoom += 0.01) {
            const auto g = Sr::zoomed(w, h, zoom, std::uint64_t(target));
            const auto out = g.extent();
            const double z = std::max(zoom, 1.0), pixels = double(out.width) * out.height;
            expect(g.fits(w, h), "inside the frame, even");
            expect(std::fabs(g.width - w / z) <= 2.0 && std::fabs(g.height - h / z) <= 2.0, "field of view");
            expect(std::fabs(2.0 * g.x + g.width - w) <= 4.0 && std::fabs(2.0 * g.y + g.height - h) <= 4.0, "centred");
            if (g.scale > 1.0 && g.scale < Sr::kMaxScale) expect(std::fabs(pixels / target - 1.0) < 0.005, "output size");
            else if (g.scale >= Sr::kMaxScale) expect(pixels <= target * 1.005, "past the largest scale: smaller, never larger");
        }
    auto outside = whole;
    outside.x = 2;
    expect(!outside.fits(w, h), "reaches outside");
    auto tooFine = whole;
    tooFine.scale = 2.1;
    expect(!tooFine.fits(w, h), "past the largest scale");
    std::printf("%s\n", failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
