#include "tonemap/LookEngineSync.h"

#include <chrono>
#include <exception>
#include <stdexcept>
#include <utility>

#include "tonemap/ImportedLutProfileStore.h"

namespace rawrcam::tonemap_integration {

LookEngineSync::LookEngineSync(tonemap::TonemapEngine& engine, const RenderTransformLut& lut, Mode mode,
                               Diagnostic diagnostic)
    : engine_(engine), lut_(lut), mode_(mode), diagnostic_(std::move(diagnostic)), requested_(lut.spec) {
    if (!lut.lookStage || lut.chain.stages.empty()) throw std::invalid_argument("LookEngineSync: not a look engine chain");
    lut_.chain = {};
    if (mode_ == Mode::Worker) worker_ = std::thread([this] { loop(); });
}

LookEngineSync::~LookEngineSync() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void LookEngineSync::sync(const LookSpec& spec) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (spec == requested_) return;
        const bool structural = !sameLookStructure(spec, requested_);
        requested_ = spec;  // reported once
        if (structural) {
            if (diagnostic_) diagnostic_("LOOK_ENGINE_SYNC_SKIP reason=structure");
            return;
        }
        if (mode_ == Mode::Worker) {
            pending_ = spec;
            cv_.notify_one();
            return;
        }
    }
    install(spec);
}

void LookEngineSync::install(const LookSpec& spec) {
    try {
        const auto t0 = std::chrono::steady_clock::now();
        const DecodedLook decoded = decodeLook(spec, lut_.exactEqualizer);
        bool ok = true;
        const bool table = !sameLookTable(spec, lut_.spec);
        if (table) {
            auto chain = bakeLookEngineChain(lut_, decoded);
            ok = engine_.updateLookStage(tonemap::look::packEngineStage(decoded.look, lut_.base)) && engine_.updateUserLut(chain);
        }
        auto tonemapper = decoded.tonemapper, installed = decodeLook(lut_.spec).tonemapper;
        tonemapper.kind = installed.kind = lut_.tonemapper;  // AgX / Technical LUT engines carry none
        if (lut_.tonemapper != tonemap::look::Tonemapper::None && tonemapper != installed) {
            lut_.tonemapperData = tonemap::look::packTonemapper(tonemapper);
            ok = engine_.updateTonemapper(lut_.tonemapperData) && ok;
        }
        lut_.spec = spec;
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (diagnostic_)
            diagnostic_(std::string("LOOK_ENGINE_SYNC ok=") + (ok ? "1" : "0") + " rebake=" + (table ? "1" : "0") +
                        " ms=" + std::to_string(int(ms + 0.5)));
    } catch (const std::exception& e) {
        if (diagnostic_) diagnostic_(std::string("LOOK_ENGINE_SYNC_FAIL error=") + e.what());
    }
}

void LookEngineSync::loop() {
    for (;;) {
        LookSpec next;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this] { return stop_ || pending_.has_value(); });
            if (stop_) return;
            next = std::move(*pending_);
            pending_.reset();
        }
        install(next);
    }
}

}  // namespace rawrcam::tonemap_integration
