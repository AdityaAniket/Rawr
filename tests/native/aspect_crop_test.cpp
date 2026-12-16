// Aspect crops: video frames (VideoCrop.h videoAspectFit, mirrored by Kotlin's VideoCropRequest.aspectFit; the
// same table is in VideoAspectTest.kt) and the JPEG window (JpegAspectCrop.h).
#include <cassert>
#include <cstdint>
#include <iostream>

#include "encoding/jpeg/JpegAspectCrop.h"
#include "video_pipeline/VideoCrop.h"

using rawrcam::encoding::jpeg::aspectCrop;
using rawrcam::encoding::jpeg::cropPlanes;
using rawrcam::encoding::jpeg::scaledCrop;
using rawrcam::video::videoAspectFit;

namespace {
void fit(uint32_t w, uint32_t h, uint32_t n, uint32_t d, uint32_t ew, uint32_t eh) {
    videoAspectFit(w, h, n, d);
    assert(w == ew && h == eh);
}
}  // namespace

int main() {
    fit(3840, 2160, 239, 100, 3840, 1600);  // scope: height floored to 16
    fit(1920, 1080, 2, 1, 1920, 960);
    fit(1920, 1080, 143, 100, 1536, 1080);  // taller than the frame: width is cropped
    fit(4000, 3000, 16, 9, 4000, 2240);
    fit(1920, 1080, 16, 9, 1920, 1080);     // already that ratio
    fit(1920, 1080, 0, 0, 1920, 1080);      // none

    auto c = aspectCrop(4000, 3000, 3, 2);
    assert(c.x == 0 && c.y == 166 && c.width == 4000 && c.height == 2666);
    c = aspectCrop(4000, 3000, 1, 1);
    assert(c.x == 500 && c.y == 0 && c.width == 3000 && c.height == 3000);
    c = aspectCrop(4000, 3000, 16, 9);
    assert(c.x == 0 && c.y == 374 && c.width == 4000 && c.height == 2250);
    c = aspectCrop(4000, 3000, 4, 3);
    assert(c.x == 0 && c.y == 0 && c.width == 4000 && c.height == 3000);
    c = aspectCrop(4000, 3000, 0, 0);
    assert(c.width == 4000 && c.height == 3000);

    // The gain map (a quarter size) gets the same window, scaled, and stays inside its image.
    const auto m = scaledCrop(aspectCrop(4000, 3000, 3, 2), 4000, 3000, 1000, 750);
    assert(m.x == 0 && m.y == 42 && m.width == 1000 && m.height == 667);
    assert(m.x + m.width <= 1000 && m.y + m.height <= 750);

    // Two planes are cropped together, each plane from its own rows.
    const std::uint32_t w = 4, h = 4;
    std::vector<unsigned char> src(w * h * 4 * 2);
    for (std::size_t i = 0; i < src.size(); ++i) src[i] = static_cast<unsigned char>(i < w * h * 4 ? 1 : 2);
    const auto out = cropPlanes(src.data(), w, h, 2, {0, 1, 4, 2});
    assert(out.size() == std::size_t(4) * 2 * 4 * 2);
    assert(out.front() == 1 && out.back() == 2);

    // Rawr 17U fork: Open Gate's stabilisation crop (Kotlin's VideoStabCropTest has the same table).
    {
        std::uint32_t cw = 4096, ch = 3072;
        rawrcam::video::videoStabCrop(cw, ch, 58);
        assert(cw == 3712 && ch == 2784);
        cw = 4096; ch = 3072;
        rawrcam::video::videoStabCrop(cw, ch, 52);
        assert(cw == 3328 && ch == 2496);
        // Both crops stay under the fractional reduction (Xiaomi 15): no resample rect, a 1:1 crop.
        for (const std::uint32_t n : {58u, 52u}) {
            std::uint32_t sw = 4096, sh = 3072;
            rawrcam::video::videoStabCrop(sw, sh, n);
            assert(rawrcam::video::videoResampleRect(4096, 3072, sw, sh).width == 0);
        }
        cw = 3408; ch = 2560;
        rawrcam::video::videoStabCrop(cw, ch, 58);
        assert(cw == 3088 && ch == 2320);
        cw = 4096; ch = 3072;
        rawrcam::video::videoStabCrop(cw, ch, 0);
        assert(cw == 4096 && ch == 3072);
    }

    // Rawr 17U fork: the idle viewfinder's stabilisation zoom - the 4K window's margins and the window zoomed 1.1x.
    {
        const rawrcam::video::VideoSourceRect window{128, 456, 3840, 2160, false};
        float mx = 0.0f, my = 0.0f;
        rawrcam::video::videoWindowMargins(window, {0, 0, 4096, 3072}, 4096, 3072, mx, my);
        assert(mx == 120.0f && my == 448.0f);
        const auto z = rawrcam::video::zoomVideoSourceRect(window, 1.1f);
        assert(z.width == 3490 && z.height == 1962 && z.x == 302 && z.y == 554);
        const auto same = rawrcam::video::zoomVideoSourceRect(window, 1.0f);
        assert(same.width == 3840 && same.x == 128);
    }

    std::cout << "aspect_crop_test ok\n";
}
