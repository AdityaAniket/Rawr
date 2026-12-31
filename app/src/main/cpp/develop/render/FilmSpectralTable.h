#pragma once
// Rawr 17U fork: the film's reflectance tables (Spectral model: Arctic 2026 by Andrea Volpato, Athanor 2027 by Paulo
// Cunha Martins - Alchemy Color; CC BY-SA 4.0). Read only when one of them is chosen: both are packed in the APK.
#include <android/asset_manager.h>

#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <vector>

namespace rawrcam::develop::rendered {

[[nodiscard]] inline std::vector<std::uint16_t> loadFilmReflectance(AAssetManager* assets, int rgbToRawMethod) {
    const char* path = rgbToRawMethod == 3   ? "spektrafilm/SpektraArctic2026.f16"
                       : rgbToRawMethod == 4 ? "spektrafilm/SpektraAthanor2027.f16"
                                             : nullptr;
    if (!path) return {};
    const std::unique_ptr<AAsset, decltype(&AAsset_close)> file(AAssetManager_open(assets, path, AASSET_MODE_BUFFER),
                                                                AAsset_close);
    const void* data = file ? AAsset_getBuffer(file.get()) : nullptr;
    if (!data) throw std::runtime_error("FilmSim: missing APK asset (film reflectance table)");
    std::vector<std::uint16_t> table(static_cast<std::size_t>(AAsset_getLength64(file.get())) / sizeof(std::uint16_t));
    std::memcpy(table.data(), data, table.size() * sizeof(std::uint16_t));
    return table;
}

}  // namespace rawrcam::develop::rendered
