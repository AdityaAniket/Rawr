#pragma once
#include <tonemap/TonemapEngine.h>

#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "tonemap/RenderTransformLut.h"

namespace rawrcam::tonemap_integration {

// Copies the look engine fields of `lut` into `create` (no-op for a null or non-look-engine lut): the per-pixel
// stage, an updatable chain (LookEngineSync rebakes it), the shader tonemap and the Look LUT flag. `lut` must
// outlive the engine's construction.
inline void applyLookEngine(const RenderTransformLut* lut, tonemap::TonemapCreateInfo& create) {
    if (!lut || !lut->lookStage) return;
    create.lookStage = &*lut->lookStage;
    create.updatableUserLut = true;
    create.tonemapper = lut->tonemapper;
    create.tonemapperData = &lut->tonemapperData;
    create.lookLut = lut->hasLookLut();
}

/**
 * Keeps a look engine in step with the look it renders (LookSpec). A look-table change (colour tools, Look LUT
 * strength) is a rebake + TonemapEngine::updateLookStage / updateUserLut; a shader tonemap setting change is
 * TonemapEngine::updateTonemapper. A different tonemap kind or Look LUT needs a new engine (sameLookStructure):
 * sync() ignores such a spec and reports it.
 * Worker: bakes on its own thread, latest request wins; frames keep the previous table until the new one is
 * installed (one bake, ~20-70 ms). Inline: bakes inside sync() (stills, where the next record must match).
 * Destroy before the engine.
 */
class LookEngineSync final {
   public:
    enum class Mode { Inline, Worker };
    using Diagnostic = std::function<void(const std::string&)>;
    // engine: created from `lut` (lookStage set, updatableUserLut on).
    LookEngineSync(tonemap::TonemapEngine& engine, const RenderTransformLut& lut, Mode mode, Diagnostic diagnostic = {});
    ~LookEngineSync();
    LookEngineSync(const LookEngineSync&) = delete;
    LookEngineSync& operator=(const LookEngineSync&) = delete;

    // Call with the look the next record() uses. Cheap when it did not change.
    void sync(const LookSpec& spec);

   private:
    void install(const LookSpec& spec);
    void loop();

    tonemap::TonemapEngine& engine_;
    RenderTransformLut lut_;  // chain unused; spec = the installed look (install() only)
    Mode mode_;
    Diagnostic diagnostic_;
    LookSpec requested_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::optional<LookSpec> pending_;
    bool stop_ = false;
    std::thread worker_;
};

}  // namespace rawrcam::tonemap_integration
