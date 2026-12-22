#pragma once
#include <tonemap/look/LookBake.h>
#include <tonemap/look/LookPixelStage.h>
#include <tonemap/look/LookTonemap.h>
#include <tonemap/lut/LutChain.h>

#include <cstddef>
#include <optional>
#include <vector>

#include "tonemap/LookSpec.h"

namespace rawrcam::tonemap_integration {

/**
 * What a tonemap engine needs for a render-transform LUT: the chain, plus, for the look engine
 * (tonemap/look/LookBake.h, LookTonemap.h), its per-pixel stage, the tonemap run in the shader and the look these
 * were built from. A look engine is kept in step with later looks by LookEngineSync.
 */
struct RenderTransformLut {
    tonemap::lut::LutChain chain;
    std::optional<tonemap::look::LookPixelStageGpu> lookStage;  // set for the look engine only

    // Look engine only.
    LookSpec spec{};
    bool exactEqualizer = false;  // the look engine runs the colour equalizer per pixel (stills), see decodeLook
    tonemap::lut::LutChain base{};                    // the stages after the look table: RAWR NTRL, a Technical
                                                      // LUT, or none (AgX and the shader tonemaps)
    std::optional<tonemap::lut::LutChain> lookLutSource;  // the imported Look LUT, rebaked when its strength moves
    tonemap::look::Tonemapper tonemapper = tonemap::look::Tonemapper::None;
    std::vector<std::byte> tonemapperData;  // look::packTonemapper; empty when not a look engine

    // Fields a TonemapCreateInfo copies (lookStage, tonemapper, tonemapperData, lookLut).
    bool lookEngine() const noexcept { return lookStage.has_value(); }
    bool hasLookLut() const noexcept { return lookLutSource.has_value(); }
};

}  // namespace rawrcam::tonemap_integration
