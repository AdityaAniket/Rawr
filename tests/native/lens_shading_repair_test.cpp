#include "camera/LensShadingRepair.h"

#include <algorithm>
#include <cassert>
#include <iostream>

using namespace rawrcam::camera;

int main() {
    const std::vector<float> normal(kDaylightShading1x.begin(), kDaylightShading1x.end());
    const std::vector<float> flat(884, 1.14f);
    // Whole-field lenses only.
    assert(LensShadingRepair::slot("2", "1x Normal") == 0 && LensShadingRepair::slot("4", "Tele 50MP Q") == 1);
    assert(LensShadingRepair::slot("2", "1x ISZ") == 2 && LensShadingRepair::slot("4", "Tele ISZ Zoom") == 3);
    assert(LensShadingRepair::slot("2", "1x LOFIC") < 0 && LensShadingRepair::slot("3", "0.6 Normal") < 0);
    LensShadingRepair repair;
    // By day a flat map takes the built-in one until the camera has sent its own.
    auto map = flat;
    assert(repair.apply(0, map, 17, 13, 121000, 50) == 1.0f && std::abs(map[0] - normal[0]) < 1e-4f);
    // A normal map is left alone and remembered.
    auto own = normal;
    for (float& v : own) v = 1.0f + (v - 1.0f) * 0.9f;
    map = own;
    assert(repair.apply(0, map, 17, 13, 121000, 50) == 0.0f && map == own && repair.hasLast(0) && !repair.hasLast(1));
    map = flat;
    assert(repair.apply(0, map, 17, 13, 121000, 50) == 1.0f && std::abs(map[0] - own[0]) < 1e-4f);
    // An in-sensor zoom takes the middle half of its lens's map; its own normal one (up to 1.6 to 1.9) stays.
    map = flat;
    assert(repair.apply(2, map, 17, 13, 108000, 50) == 1.0f);
    const auto at = [](const auto& m, size_t y, size_t x) { return m[(y * 17 + x) * 4]; };
    assert(std::abs(at(map, 6, 8) - at(normal, 6, 8)) < 1e-4f && std::abs(at(map, 0, 0) - at(normal, 3, 4)) < 1e-4f);
    assert(std::abs(at(map, 12, 16) - at(normal, 9, 12)) < 1e-4f);
    const float isz = *std::max_element(map.begin(), map.end());
    assert(isz > 1.5f && isz < 2.0f);
    const auto iszOwn = map;
    assert(repair.apply(2, map, 17, 13, 108000, 50) == 0.0f && map == iszOwn && repair.hasLast(2) && !repair.hasLast(3));
    // In the dark the camera's map stays, flat or not.
    map = flat;
    assert(repair.apply(0, map, 17, 13, 66666666, 797) == 0.0f && map == flat);
    // Between the two, a part of it.
    map = flat;
    const float some = repair.apply(0, map, 17, 13, 6000000, 50);
    assert(some > 0.4f && some < 0.6f && map[0] > flat[0] && map[0] < own[0]);
    // The camera's weaker real maps (dusk) stay, and so does a map of another size or with holes.
    auto weak = normal;
    for (float& v : weak) v = 1.0f + (v - 1.0f) * 0.4f;
    map = weak;
    assert(repair.apply(0, map, 17, 13, 121000, 50) == 0.0f && map == weak);
    map = flat;
    assert(repair.apply(0, map, 13, 17, 121000, 50) == 0.0f && repair.apply(-1, map, 17, 13, 121000, 50) == 0.0f);
    map[5] = 0.0f;
    assert(repair.apply(0, map, 17, 13, 121000, 50) == 0.0f);
    std::cout << "lens_shading_repair_test passed\n";
    return 0;
}
