#include "imaging/FocusDetail.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace rawrcam::imaging {
namespace {

struct Planes {
    int width = 0, height = 0;
    std::vector<float> a, b;  // the two greens of each colour cell (a block's mean)
};

// Sums of s x s boxes, by running sums. out(x, y) covers x..x+s-1, y..y+s-1.
std::vector<float> boxes(const std::vector<float>& in, int w, int h, int s) {
    const int ow = w - s + 1, oh = h - s + 1;
    std::vector<float> rows(size_t(ow) * h), out(size_t(ow) * oh);
    const float scale = 1.0f / float(s * s);
    for (int y = 0; y < h; ++y) {
        const float* src = &in[size_t(y) * w];
        float* dst = &rows[size_t(y) * ow];
        float sum = 0;
        for (int x = 0; x < s; ++x) sum += src[x];
        dst[0] = sum;
        for (int x = 1; x < ow; ++x) dst[x] = sum += src[x + s - 1] - src[x - 1];
    }
    std::vector<float> column(size_t(ow), 0.0f);
    for (int y = 0; y < h; ++y) {
        const float* add = &rows[size_t(y) * ow];
        for (int x = 0; x < ow; ++x) column[x] += add[x];
        if (y >= s) {
            const float* drop = &rows[size_t(y - s) * ow];
            for (int x = 0; x < ow; ++x) column[x] -= drop[x];
        }
        if (y >= s - 1) {
            float* dst = &out[size_t(y - s + 1) * ow];
            for (int x = 0; x < ow; ++x) dst[x] = column[x] * scale;
        }
    }
    return out;
}

struct Product { double mean = 0, error = 0; };
// Mean product of the greens' differences between neighbouring s x s boxes, both directions, over a part of the area.
Product differences(const std::vector<float>& a, const std::vector<float>& b, int w, int h, int s, int x0, int y0, int x1,
                    int y1) {
    const int ow = w - s + 1, oh = h - s + 1;
    double sum = 0, noise = 0;
    int64_t n = 0;
    for (int pass = 0; pass < 2; ++pass) {
        const int dx = pass == 0 ? s : 0, dy = pass == 0 ? 0 : s;
        for (int y = y0; y < std::min(y1 - s + 1, oh) - dy; ++y) {
            const size_t row = size_t(y) * ow, next = size_t(y + dy) * ow + dx;
            for (int x = x0; x < std::min(x1 - s + 1, ow) - dx; ++x) {
                const float da = a[next + x] - a[row + x], db = b[next + x] - b[row + x];
                sum += da * db;
                noise += (da - db) * (da - db);
                ++n;
            }
        }
    }
    if (n < 64) return {};
    // What the greens disagree on is noise: half its power belongs to each. (Not the products' own spread: a clean edge
    // fills few of them and would pass for noise.) Overlapping boxes: about one independent value per box, and each box
    // takes part in two differences.
    return {sum / double(n), noise / double(n) * 0.5 * std::sqrt(2.0 * s * s / double(n))};
}

}  // namespace

bool measureFocusDetail(const RawView& raw, const std::array<float, 4>& rect, FocusDetail& out, bool tiles) {
    if (!raw.data || raw.width < 64 || raw.height < 64 || raw.strideBytes < raw.width * 2) return false;
    if (raw.block != 1 && raw.block != 2) return false;
    // A colour cell is 2 blocks wide. With 2x2 blocks it is 4 pixels, and a green's mean over its block has the noise and
    // the scale of a 2 x 2 box of Bayer cells: the same pixel distances take boxes half as many cells wide.
    const int block = int(raw.block), cell = 2 * block;
    const auto cells = [cell](float v, uint32_t size) {
        return int(std::lround(std::clamp(v, 0.0f, 1.0f) * float(size / uint32_t(cell))));
    };
    const int x0 = cells(rect[0], raw.width), y0 = cells(rect[1], raw.height);
    const int w = cells(rect[2], raw.width) - x0, h = cells(rect[3], raw.height) - y0;
    if (w * block < 48 || h * block < 48 || w > 2048 || h > 2048) return false;
    // The greens: on the diagonal without red and blue.
    const bool greenFirst = raw.cfa == 1 || raw.cfa == 2;
    const int ax = greenFirst ? 0 : 1, bx = 1 - ax;
    Planes p{w, h, std::vector<float>(size_t(w) * h), std::vector<float>(size_t(w) * h)};
    const auto line = [&](int row) { return reinterpret_cast<const uint16_t*>(raw.data + size_t(row) * raw.strideBytes); };
    for (int y = 0; y < h; ++y) {
        float* a = &p.a[size_t(y) * w];
        float* b = &p.b[size_t(y) * w];
        if (block == 2) {
            const uint16_t *a0 = line((y0 + y) * 4), *a1 = line((y0 + y) * 4 + 1), *b0 = line((y0 + y) * 4 + 2),
                           *b1 = line((y0 + y) * 4 + 3);
            for (int x = 0; x < w; ++x) {
                const int l = (x0 + x) * 4 + 2 * ax, r = (x0 + x) * 4 + 2 * bx;
                a[x] = 0.25f * float(a0[l] + a0[l + 1] + a1[l] + a1[l + 1]) - raw.black;
                b[x] = 0.25f * float(b0[r] + b0[r + 1] + b1[r] + b1[r + 1]) - raw.black;
            }
            continue;
        }
        const uint16_t *top = line((y0 + y) * 2), *bottom = line((y0 + y) * 2 + 1);
        for (int x = 0; x < w; ++x) {
            a[x] = float(top[(x0 + x) * 2 + ax]) - raw.black;
            b[x] = float(bottom[(x0 + x) * 2 + bx]) - raw.black;
        }
    }
    const int s2 = 2 / block, s4 = 4 / block, s8 = 8 / block;
    const auto a2 = boxes(p.a, w, h, s2), b2 = boxes(p.b, w, h, s2);
    const auto a4 = boxes(p.a, w, h, s4), b4 = boxes(p.b, w, h, s4);
    const auto a8 = boxes(p.a, w, h, s8), b8 = boxes(p.b, w, h, s8);
    // One brightness for all: the exposure cancels out, while a tile's own brightness changes with the blur around it.
    double sa = 0, sb = 0;
    for (size_t i = 0; i < p.a.size(); ++i) { sa += p.a[i]; sb += p.b[i]; }
    const double count = double(p.a.size()), mean = std::max(1.0, sa / count) * std::max(1.0, sb / count);
    const auto level = [&](int l, int t, int r, int b) {
        const auto fine = differences(a2, b2, w, h, s2, l, t, r, b), mid = differences(a4, b4, w, h, s4, l, t, r, b),
                   coarse = differences(a8, b8, w, h, s8, l, t, r, b);
        return DetailLevel{float(fine.mean / mean), float(fine.error / mean), float(mid.mean / mean), float(mid.error / mean),
                           float(coarse.mean / mean)};
    };
    constexpr int n = FocusDetail::kSide;
    // Wide differences need room: tiles smaller than 48 pixels borrow from their neighbours.
    const int room = 24 / block, growX = std::max(0, (room - w / n + 1) / 2), growY = std::max(0, (room - h / n + 1) / 2);
    for (int j = 0; tiles && j < n; ++j)
        for (int i = 0; i < n; ++i)
            out.tiles[size_t(j * n + i)] = level(std::max(0, i * w / n - growX), std::max(0, j * h / n - growY),
                                                 std::min(w, (i + 1) * w / n + growX), std::min(h, (j + 1) * h / n + growY));
    out.whole = level(w / n, h / n, w - w / n, h - h / n);  // without its rim
    return true;
}

FocusGauge& FocusGauge::instance() {
    static FocusGauge gauge;
    return gauge;
}

void FocusGauge::watch(const std::array<float, 4>& rect, uint32_t cfa, uint32_t block, float black, uint32_t every) {
    std::lock_guard<std::mutex> lock(mutex_);
    rect_ = rect;
    cfa_ = cfa;
    block_ = block;
    black_ = black;
    every_ = std::max(1u, every);
    tick_ = 0;
    ++serial_;
    readings_.clear();
    on_.store(true, std::memory_order_relaxed);
}

void FocusGauge::stop() {
    if (!on_.exchange(false, std::memory_order_relaxed)) return;
    std::lock_guard<std::mutex> lock(mutex_);
    ++serial_;
    readings_.clear();
}

bool FocusGauge::wanted() {
    if (!on_.load(std::memory_order_relaxed)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    return tick_++ % every_ == 0;
}

void FocusGauge::offer(int64_t timestampNs, const uint8_t* data, uint32_t width, uint32_t height, uint32_t strideBytes) {
    RawView view{data, width, height, strideBytes, 0, 0};
    std::array<float, 4> rect{};
    uint64_t serial = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        rect = rect_;
        view.cfa = cfa_;
        view.black = black_;
        view.block = block_;
        serial = serial_;
    }
    Reading reading{timestampNs, {}};
    if (!measureFocusDetail(view, rect, reading.detail)) return;
    std::lock_guard<std::mutex> lock(mutex_);
    if (serial != serial_) return;  // another tap meanwhile
    if (readings_.size() >= 32) readings_.erase(readings_.begin());
    readings_.push_back(reading);
}

std::vector<FocusGauge::Reading> FocusGauge::take() {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::exchange(readings_, {});
}

}  // namespace rawrcam::imaging
