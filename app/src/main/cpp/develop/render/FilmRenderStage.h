#pragma once
#include <optional>

#include "develop/render/RenderCommandSession.h"
#include "develop/render/RenderResources.h"
namespace rawrcam::develop::rendered {
struct FilmRenderOutcome {
    bool rendered = false;
    bool usedGlow = false;
    bool memoryRejected = false;
    // Ultra HDR + a Look LUT: the tonemap dispatch above left the Look LUT out (the gain map is measured on that
    // picture); this is the same dispatch with the Look LUT on, which the gain map stage records
    // after it has read the picture, so the base JPEG ends with the Look LUT as before.
    std::optional<tonemap::TonemapRecordInfo> deferredLookLut;
};
FilmRenderOutcome renderFilmOrTone(RenderResources& resources, RenderCommandSession& commands,
                                   const RenderedStillContext& rendered, VkImageView sourceView,
                                   const std::string& filesDir, const RenderResources::Diagnostic& emit);
}  // namespace rawrcam::develop::rendered
