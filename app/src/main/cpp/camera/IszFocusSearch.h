#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "imaging/FocusDetail.h"

namespace rawrcam::camera {

// Rawr 17U fork (Paulo's sun lounger, Dec 29): on the fixed in-sensor zooms the camera calls the background focused, with a tap on
// the subject too. The app looks itself, as in Steve's patch (v57, TapFocusCheck.h: the detail of the area's tiles in the RAW, each
// against its own best, the middle first, of two subjects the nearer): there only when the camera's own place is not crisp and for
// large errors, here always and in steps fine enough for a subject a few metres away before the sea. From far to near, the
// steps growing, until the detail has clearly passed its best; then finely around that, once down and once up: the lens is behind
// the distance the camera reports while it moves (Paulo's roof, Dec 29: held at 0.52 for 0.34), and what one way adds the other
// takes away. One frame at a time, no camera calls.
class IszFocusSearch {
   public:
    using Detail = imaging::FocusDetail;
    struct Step {
        float target = 0.0f;  // where the lens goes now (diopters)
        bool done = false;
        bool found = false;   // done: the area's best; else where the camera had left it
    };

    // [pixels]: blur in RAW pixels per diopter; [nearest]: the lens's near limit (diopters).
    static bool useful(float pixels, float nearest) {
        return std::isfinite(pixels) && std::isfinite(nearest) && nearest > 0.0f && pixels * nearest >= 30.0f;
    }
    Step start(float pixels, float nearest, float camera, int64_t nowMs) {
        *this = IszFocusSearch{};
        pixels_ = pixels;
        nearest_ = nearest;
        camera_ = camera;
        startedMs_ = nowMs;
        float step = kStepPixels / pixels;
        for (float d = 0.0f; d < nearest - 0.3f * step; d += step, step *= kGrowth) route_.push_back(d);
        route_.push_back(nearest);
        return {route_[0], false, false};
    }
    Step feed(float diopters, const Detail& detail, int64_t nowMs) {
        const bool late = nowMs - startedMs_ > kLimitMs;
        const float tolerance = 0.4f * kStepPixels / pixels_;
        // The camera does not report the very ends of the range (the 1x's 0 as 0.05): a reading that stays is an arrival too.
        same_ = diopters == last_ ? same_ + 1 : 0;
        last_ = diopters;
        if (phase_ == Phase::Settle) {
            if (std::abs(diopters - target_) <= std::max(tolerance, 0.004f) || same_ >= 3) ++settled_;
            return {target_, settled_ >= 1 || ++waited_ > 10 || late, found_};
        }
        // The way to a pass's first position is not part of it, nor the moment the lens needs to stand there.
        if (lead_ > 0) {
            const bool there = std::abs(diopters - route_[0]) <= std::max(tolerance, 0.02f);
            if (there || same_ >= 3 || ++waited_ > 12) --lead_;
            if (lead_ > 0) return {route_[0], false, false};
            waited_ = 0;
        }
        samples_.emplace_back(diopters, detail);
        const bool arrived = std::abs(diopters - route_.back()) <= std::max(0.5f * tolerance, 0.03f * route_.back()) || (next_ >= route_.size() && same_ >= 2);
        if (arrived) ++stood_;
        // At the ends of the lens's range the last position is seen until the lens has come to it.
        const bool limit = route_.back() <= 0.0f || route_.back() >= nearest_;
        const bool over = late || stood_ > (limit ? kLagFrames : 0) || (next_ >= route_.size() && ++waited_ > 12);
        if (phase_ == Phase::Look && (over || passed())) {
            const auto p = peak();
            if (!p) return settle(camera_, false);
            if (late) return settle(*p, true);
            // Behind by up to kLagFrames of its own steps: the true place is below it.
            const float spacing = kStepPixels / pixels_ + (kGrowth - 1.0f) * *p;
            fine_ = spacing / 2.0f;
            // From here on only the part of the area that is at its best there: not the background beside the subject.
            const auto v = votes();
            float chosen = 0.0f;
            for (int t = 0; t < kTiles; ++t)
                if (v.weight[size_t(t)] > 0.0f && std::abs(v.at[size_t(t)] - *p) <= 2.6f * spacing) {
                    chosen_[size_t(t)] = true;
                    chosen += v.weight[size_t(t)];
                }
            if (chosen < 0.4f * v.total) chosen_.fill(true);  // too few to go by
            return pass(Phase::Down, *p + 0.7f * spacing, *p - (float(kLagFrames) + 0.4f) * spacing);
        }
        if (phase_ == Phase::Down && over) {
            down_ = top();
            if (late) return settle(down_, true);
            return pass(Phase::Up, down_ - 3.0f * fine_, down_ + (2.0f * float(kLagFrames) + 3.0f) * fine_);
        }
        if (phase_ == Phase::Up && over) return settle(0.5f * (down_ + (up_ = top())), true);
        if (next_ < route_.size()) return {route_[next_++], false, false};
        return {route_.back(), false, false};
    }
    [[nodiscard]] size_t frames() const { return samples_.size(); }
    // What each way found, for the log: their difference is the lens's delay.
    [[nodiscard]] std::pair<float, float> ways() const { return {down_, up_}; }
    [[nodiscard]] bool expired(int64_t nowMs) const { return nowMs - startedMs_ > kLimitMs + 1000; }

   private:
    static constexpr float kStepPixels = 3.0f, kGrowth = 1.12f;
    static constexpr int64_t kLimitMs = 3500;
    static constexpr int kTiles = Detail::kTiles;
    static constexpr int kLagFrames = 3;
    enum class Phase { Look, Down, Up, Settle };

    // The middle 2x2 tiles hold a third of the vote (Steve's weights).
    static float weightOf(int tile) {
        constexpr float kLine[Detail::kSide] = {1, 2, 4, 4, 2, 1};
        return kLine[tile % Detail::kSide] * kLine[tile / Detail::kSide] / 196.0f;
    }
    // Detail with an edge to it: the slope a blurred background spreads over the subject has differences too (Steve's value()).
    static float value(const imaging::DetailLevel& l, bool fine) {
        if (!(l.coarse > 0.0f)) return 0.0f;
        const auto ramp = [](float v, float from, float to) { return std::clamp((v - from) / (to - from), 0.0f, 1.0f); };
        const float coarse = l.coarse + l.midError;
        return fine ? l.fine * ramp(l.fine / coarse, 0.1f, 0.25f) : l.mid * ramp(l.mid / coarse, 0.3f, 0.45f);
    }
    struct Votes {
        std::array<float, kTiles> top{}, at{}, weight{};
        std::array<bool, kTiles> fine{};
        float total = 0.0f;
    };
    [[nodiscard]] Votes votes() const {
        Votes v;
        std::vector<float> seen(samples_.size());
        for (int t = 0; t < kTiles; ++t) {
            for (const bool fine : {true, false}) {
                float top = 0.0f, at = 0.0f;
                bool visible = false;
                for (size_t i = 0; i < samples_.size(); ++i) {
                    const auto& l = samples_[i].second.tiles[size_t(t)];
                    seen[i] = value(l, fine);
                    if (seen[i] > top) { top = seen[i]; at = samples_[i].first; visible = fine ? l.fineVisible() : l.midVisible(); }
                }
                if (!visible || !(top > 0.0f)) continue;
                // A tile that looks the same at every distance has nothing to say.
                auto sorted = seen;
                std::nth_element(sorted.begin(), sorted.begin() + long(sorted.size() / 4), sorted.end());
                if (top < 1.25f * sorted[sorted.size() / 4]) continue;
                v.fine[size_t(t)] = fine;
                v.top[size_t(t)] = top;
                v.at[size_t(t)] = at;
                v.weight[size_t(t)] = weightOf(t);
                v.total += weightOf(t);
                break;
            }
        }
        return v;
    }
    static float score(const Votes& v, const Detail& d) {
        float sum = 0.0f;
        for (int t = 0; t < kTiles; ++t)
            if (v.weight[size_t(t)] > 0.0f)
                sum += v.weight[size_t(t)] * std::clamp(value(d.tiles[size_t(t)], v.fine[size_t(t)]) / v.top[size_t(t)], 0.0f, 1.0f);
        return sum;
    }
    // Of two subjects the nearer one, unless it is much the smaller.
    [[nodiscard]] std::optional<float> peak() const {
        const auto v = votes();
        if (v.total < 0.06f || samples_.size() < 4) return std::nullopt;
        std::vector<std::pair<float, float>> curve;
        for (const auto& [d, detail] : samples_) curve.emplace_back(d, score(v, detail));
        std::sort(curve.begin(), curve.end());
        float top = 0.0f;
        for (const auto& c : curve) top = std::max(top, c.second);
        for (size_t i = curve.size(); i-- > 0;) {
            const bool best = (i == 0 || curve[i].second >= curve[i - 1].second) && (i + 1 == curve.size() || curve[i].second >= curve[i + 1].second);
            if (best && curve[i].second >= 0.75f * top) return curve[i].first;
        }
        return std::nullopt;
    }
    // Enough of the area has had its best and lost it, and hardly any of it is still getting better.
    [[nodiscard]] bool passed() const {
        if (samples_.size() < 8) return false;
        const auto v = votes();
        const float last = samples_.back().first;
        float gone = 0.0f, rising = 0.0f;
        for (int t = 0; t < kTiles; ++t)
            if (v.weight[size_t(t)] > 0.0f) {
                const float past = (last - v.at[size_t(t)]) * pixels_;
                if (past > 14.0f && value(samples_.back().second.tiles[size_t(t)], v.fine[size_t(t)]) < 0.5f * v.top[size_t(t)])
                    gone += v.weight[size_t(t)];
                else rising += v.weight[size_t(t)];
            }
        return gone >= 0.35f && rising <= 0.1f;
    }
    Step pass(Phase phase, float from, float to) {
        phase_ = phase;
        route_.clear();
        const int n = std::max(1, int(std::lround(std::abs(to - from) / fine_)));
        for (int i = 0; i <= n; ++i) {
            const float d = std::clamp(from + (to - from) * float(i) / float(n), 0.0f, nearest_);
            if (route_.empty() || d != route_.back()) route_.push_back(d);
        }
        passFrom_ = samples_.size();
        next_ = 1;
        waited_ = stood_ = 0;
        lead_ = kLagFrames;
        return {route_[0], false, false};
    }
    // The centre of this pass's top, steadier than its highest reading in a hand that shakes.
    [[nodiscard]] float top() const {
        const auto all = votes();
        auto subject = all;
        for (int t = 0; t < kTiles; ++t)
            if (!chosen_[size_t(t)]) subject.weight[size_t(t)] = 0.0f;
        const auto centreOf = [&](const Votes& v, float* whole) {
            float best = 0.0f, at = route_.back();
            size_t bestAt = passFrom_;
            for (size_t i = passFrom_; i < samples_.size(); ++i)
                if (const float s = score(v, samples_[i].second); s > best) { best = s; at = samples_[i].first; bestAt = i; }
            if (whole) *whole = samples_.size() > bestAt ? score(all, samples_[bestAt].second) : 0.0f;
            float weight = 0.0f, centre = 0.0f;
            for (size_t i = passFrom_; i < samples_.size(); ++i)
                if (const float w = score(v, samples_[i].second) - 0.8f * best; w > 0.0f && std::abs(samples_[i].first - at) <= 4.1f * fine_) {
                    weight += w;
                    centre += w * samples_[i].first;
                }
            return weight > 0.0f ? centre / weight : at;
        };
        // The subject's part by itself, unless the area as a whole is clearly worse there: then that part was chance.
        float whole = 0.0f, best = 0.0f;
        const float bySubject = centreOf(subject, &whole);
        for (size_t i = passFrom_; i < samples_.size(); ++i) best = std::max(best, score(all, samples_[i].second));
        return whole >= 0.6f * best ? bySubject : centreOf(all, nullptr);
    }
    Step settle(float target, bool found) {
        phase_ = Phase::Settle;
        target_ = target;
        found_ = found;
        waited_ = settled_ = 0;
        return {target, false, found};
    }

    Phase phase_ = Phase::Look;
    float pixels_ = 0.0f, nearest_ = 0.0f, camera_ = 0.0f, fine_ = 0.0f, down_ = -1.0f, up_ = -1.0f, target_ = 0.0f;
    int64_t startedMs_ = 0;
    std::vector<float> route_;
    size_t next_ = 1, passFrom_ = 0;
    int waited_ = 0, settled_ = 0, stood_ = 0, lead_ = kLagFrames, same_ = 0;
    float last_ = -1.0f;
    bool found_ = false;
    std::array<bool, kTiles> chosen_{};
    std::vector<std::pair<float, Detail>> samples_;
};

}  // namespace rawrcam::camera
