// Rawr 17U fork: rebuilds a NIGHT STAR TRAILS photo from its frames (the DNGs in Documents/Rawr Night/TRAILS_<date>),
// with the same combine the app uses (apos-fandango's TrailsStack, Rawr X14U) and the last frame's metadata. The result
// is a DNG for Settings > Renderer. Usage: trails_rebuild OUT.dng FRAME.dng... (in order)
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

extern "C" {
#include <tinydng.h>
}
#include "rawr/astro_stack/Trails.h"

using rawr::astro_stack::TrailsConfig;
using rawr::astro_stack::TrailsStack;

namespace {
struct Frame {
    tinydng_context* ctx = nullptr;
    tinydng_document* doc = nullptr;
    const tinydng_image_info* img = nullptr;
    tinydng_pixels px{};
    Frame() = default;
    Frame(const Frame&) = delete;
    Frame& operator=(const Frame&) = delete;
    ~Frame() {
        if (px.owns_memory) tinydng_pixels_free(ctx, &px);
        if (doc) tinydng_document_destroy(ctx, doc);
        if (ctx) tinydng_context_destroy(ctx);
    }
    bool open(const char* path, std::string& why) {
        tinydng_error err{};
        tinydng_config cfg{};
        ctx = tinydng_context_create(&cfg, &err);
        if (!ctx || tinydng_open_file(ctx, path, nullptr, &doc, &err) != TINYDNG_OK) return why = err.message, false;
        for (std::size_t i = 0; i < tinydng_image_count(doc); ++i) {
            const tinydng_image_info* c = tinydng_image_get(doc, i);
            if (!c->cfa.present || c->samples_per_pixel != 1) continue;
            img = c;
            if (tinydng_decode_image(ctx, doc, i, nullptr, &px, &err) != TINYDNG_OK) return why = err.message, false;
            if (px.bits_per_sample != 16 || px.size < std::size_t(px.width) * px.height * 2)
                return why = "not 16-bit samples", false;
            return true;
        }
        return why = "no RAW picture in it", false;
    }
};
}  // namespace

int main(int argc, char** argv) try {
    if (argc < 4) {
        std::fprintf(stderr, "usage: %s OUT.dng FRAME.dng FRAME.dng...\n", argv[0]);
        return 2;
    }
    std::unique_ptr<TrailsStack> stack;
    std::unique_ptr<Frame> last;
    std::uint32_t w = 0, h = 0;
    int skipped = 0;
    for (int i = 2; i < argc; ++i) {
        auto f = std::make_unique<Frame>();
        std::string why;
        if (!f->open(argv[i], why)) {
            std::printf("  skipped %s: %s\n", argv[i], why.c_str());
            ++skipped;
            continue;
        }
        const tinydng_raw_info& r = f->img->raw;
        if (!stack) {
            w = f->px.width;
            h = f->px.height;
            TrailsConfig cfg;
            cfg.width = w;
            cfg.height = h;
            for (int j = 0; j < 4; ++j) {
                cfg.colorAt[j] = f->img->cfa.pattern[j];
                if (cfg.colorAt[j] > 2) throw std::runtime_error("unknown colour filter pattern");
                cfg.black[j] = r.has_black_level_exact ? float(r.black_level_exact[j]) : float(r.black_level[j]);
                const double n = r.has_as_shot_neutral ? r.as_shot_neutral[cfg.colorAt[j]] : 1.0;
                cfg.wbGains[j] = n > 0 ? float(r.as_shot_neutral[1] / n) : 1.0f;
            }
            cfg.white = r.white_level_present ? float(r.white_level[0]) : 16383.0f;
            std::printf("%u x %u, black %.1f %.1f %.1f %.1f, white %.0f, colours %d%d%d%d, gains %.2f %.2f %.2f %.2f\n", w, h,
                        double(cfg.black[0]), double(cfg.black[1]), double(cfg.black[2]), double(cfg.black[3]),
                        double(cfg.white), cfg.colorAt[0], cfg.colorAt[1], cfg.colorAt[2], cfg.colorAt[3],
                        double(cfg.wbGains[0]), double(cfg.wbGains[1]), double(cfg.wbGains[2]), double(cfg.wbGains[3]));
            // STAR TRAILS runs on the 1x lens, 23 mm (the reader does not give the DNG's own focal length).
            cfg.focalPx = float(23.0 / std::hypot(36.0, 24.0) * std::hypot(double(w), double(h)));
            std::printf("lens %.0f px\n", double(cfg.focalPx));
            const bool verbose = std::getenv("TRAILS_LOG") != nullptr;
            stack = std::make_unique<TrailsStack>(cfg, [verbose](const std::string& line) {
                if (verbose) std::printf("  %s\n", line.c_str());
            });
        }
        if (f->px.width != w || f->px.height != h) {
            std::printf("  skipped %s: another size\n", argv[i]);
            ++skipped;
            continue;
        }
        stack->add(reinterpret_cast<const std::uint16_t*>(f->px.data));
        std::printf("frame %d of %d: %s, sharpness %.2f\n", i - 1, argc - 2, stack->lastFrame().used ? "used" : "left out",
                    double(stack->lastFrame().sharpness));
        std::fflush(stdout);
        last = std::move(f);
    }
    if (!stack || stack->frames() == 0) throw std::runtime_error("no frame could be used");
    const auto r = stack->render();
    std::printf("%u frames used, %u left out (%u rebuilt), %d unreadable\n", r.frames, r.dropped, r.filled, skipped);

    tinydng_write_image img{};
    img.width = w;
    img.height = h;
    img.samples_per_pixel = 1;
    img.bits_per_sample = 16;
    img.data = reinterpret_cast<const std::uint8_t*>(r.cfa.data());
    img.data_size = r.cfa.size() * 2;
    img.cfa = &last->img->cfa;
    img.raw = &last->img->raw;
    img.exif = &last->img->exif;
    img.gps = last->img->has_gps_directory ? &last->img->gps : nullptr;
    tinydng_write_options opt{};
    opt.as_dng = 1;
    opt.compression = 7;
    tinydng_error err{};
    if (tinydng_write_file(last->ctx, argv[1], &img, &opt, &err) != TINYDNG_OK) throw std::runtime_error(err.message);
    std::printf("Written: %s\n", argv[1]);
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "Failed: %s\n", e.what());
    return 1;
}
