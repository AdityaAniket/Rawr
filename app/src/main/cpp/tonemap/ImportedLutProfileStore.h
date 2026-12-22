#pragma once
#include <tonemap/TonemapMath.h>
#include <tonemap/lut/LutChain.h>

#include <cstdint>

#include <optional>
#include <string>

#include "ColorRenderProfile.h"
#include "RenderTransformLut.h"

namespace rawrcam::tonemap_integration {

// Threads for a look engine bake (65^3: ~20-70 ms on 4 big cores, tonemap/look/LookBake.h).
inline constexpr uint32_t kLookBakeThreads = 4;

/**
 * Loads Rawr-owned persisted LUT-profile metadata and its ordered .cube chain.
 * look (Settings > Experimental > Look Engine; null: off): RawrBase, UserLut and AgX render through the look engine
 * (tonemap/look/LookBake.h, LookTonemap.h): the look table, then RAWR NTRL (RawrBase without a shader tonemap), the
 * Technical LUT (UserLut, importedProfileId) or nothing (AgX and the shader tonemaps), then the Look LUT when
 * look->lookLutId is set. Other profiles (direct sRGB / Rec.709, logs) ignore the look.
 */
[[nodiscard]] std::optional<RenderTransformLut> loadRenderTransformLut(ColorRenderProfile profile,
                                                                       const std::string& filesDir,
                                                                       const std::string& importedProfileId = {},
                                                                       const LookSpec* look = nullptr,
                                                                       bool exactEqualizer = false);

// The look engine chain of `lut` (a loadRenderTransformLut result with lookStage) for `decoded`.
[[nodiscard]] tonemap::lut::LutChain bakeLookEngineChain(const RenderTransformLut& lut, const DecodedLook& decoded);

}  // namespace rawrcam::tonemap_integration
