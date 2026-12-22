// Reads a rawr-look JSON file into a FilmLook (bench-only helper).
#pragma once
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "spektrafilm/SpektraFilm.h"

// Decode the app's packed film look ("f0,f1,...|e0,e1,..."; field order is
// FilmSimLook.toFloatArray()/toIntArray(), mirrored by decodeFilmLook in
// NativeEngineJni.cpp) out of a rawr-look JSON file.
inline spektrafilm_native::FilmLook readFilmLookFile(const std::string& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot open film look file: " + path);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto key = text.find("\"look\"");
    const auto open = key == std::string::npos ? key : text.find('"', text.find(':', key));
    const auto close = open == std::string::npos ? open : text.find('"', open + 1);
    if (close == std::string::npos) throw std::runtime_error("film look file has no \"look\" string");
    const std::string packed = text.substr(open + 1, close - open - 1);
    const auto bar = packed.find('|');
    if (bar == std::string::npos) throw std::runtime_error("film look string has no '|'");
    const auto split = [](const std::string& list) {
        std::vector<std::string> out;
        std::stringstream ss(list);
        for (std::string item; std::getline(ss, item, ',');) out.push_back(item);
        return out;
    };
    const auto fs = split(packed.substr(0, bar));
    const auto es = split(packed.substr(bar + 1));
    if (fs.size() != 98 || es.size() != 27) throw std::runtime_error("film look needs 98 floats and 27 ints");
    float f[98];
    int e[27];
    for (size_t i = 0; i < 98; ++i) f[i] = std::stof(fs[i]);
    for (size_t i = 0; i < 27; ++i) e[i] = std::stoi(es[i]);
    spektrafilm_native::FilmLook look{};
    look.filmExposureEv = f[0]; look.printExposureEv = f[1]; look.filmPushPullStops = f[2]; look.filmGamma = f[3];
    look.printPushPullStops = f[4]; look.printGamma = f[5]; look.printShadowShape = f[6];
    look.printHighlightShape = f[7]; look.negativeBleachBypassAmount = f[8];
    look.negativeLeucoCyanCoupling = f[9]; look.printBleachBypassAmount = f[10];
    look.preflashExposure = f[11]; look.preflashMFilterShift = f[12]; look.preflashYFilterShift = f[13];
    look.filterC = f[14]; look.filterMShift = f[15]; look.filterYShift = f[16];
    look.printerLightsR = f[17]; look.printerLightsG = f[18]; look.printerLightsB = f[19];
    look.enlargerScale = f[20]; look.enlargerOffsetXPercent = f[21]; look.enlargerOffsetYPercent = f[22];
    look.grainAmount = f[23]; look.grainSaturation = f[24]; look.grainParticleAreaUm2 = f[25];
    look.grainParticleScaleR = f[26]; look.grainParticleScaleG = f[27]; look.grainParticleScaleB = f[28];
    look.grainParticleScaleLayer0 = f[29]; look.grainParticleScaleLayer1 = f[30];
    look.grainParticleScaleLayer2 = f[31];
    look.grainDensityMinR = f[32]; look.grainDensityMinG = f[33]; look.grainDensityMinB = f[34];
    look.grainUniformityR = f[35]; look.grainUniformityG = f[36]; look.grainUniformityB = f[37];
    look.grainFinalBlurUm = f[38]; look.grainBlurDyeCloudsUm = f[39];
    look.grainMicroStructureScale = f[40]; look.grainMicroStructureSigmaNm = f[41];
    look.cameraUvCutNm = f[42]; look.cameraIrCutNm = f[43];
    look.dirCouplersAmount = std::clamp(f[44], 0.0f, 1.0f); look.dirCouplersDiffusionUm = f[45];
    look.dirCouplersDiffusionTailUm = f[46]; look.dirCouplersDiffusionTailWeight = f[47];
    look.dirCouplersInhibitionSameLayer = f[48]; look.dirCouplersInhibitionInterlayer = f[49];
    look.dirCouplersGammaSameLayerR = f[50]; look.dirCouplersGammaSameLayerG = f[51];
    look.dirCouplersGammaSameLayerB = f[52]; look.dirCouplersGammaRToG = f[53];
    look.dirCouplersGammaRToB = f[54]; look.dirCouplersGammaGToR = f[55]; look.dirCouplersGammaGToB = f[56];
    look.dirCouplersGammaBToR = f[57]; look.dirCouplersGammaBToG = f[58];
    look.scannerWhiteLevel = f[59]; look.scannerBlackLevel = f[60]; look.glarePercent = f[61];
    look.glareRoughness = f[62]; look.glareBlur = f[63]; look.scannerMtf50LpMm = f[64];
    look.scannerUnsharpRadiusUm = f[65]; look.scannerUnsharpAmount = f[66];
    look.scatterAmount = f[67]; look.scatterScale = f[68]; look.halationAmount = f[69];
    look.halationScale = f[70]; look.halationStrengthR = f[71]; look.halationStrengthG = f[72];
    look.halationStrengthB = f[73]; look.halationFirstSigmaUmR = f[74]; look.halationFirstSigmaUmG = f[75];
    look.halationFirstSigmaUmB = f[76]; look.halationBoostEv = f[77]; look.halationBoostRange = f[78];
    look.halationProtectEv = f[79];
    look.cameraDiffusionStrength = f[80]; look.cameraDiffusionSpatialScale = f[81];
    look.cameraDiffusionHaloWarmth = f[82]; look.cameraDiffusionCoreIntensity = f[83];
    look.cameraDiffusionCoreSize = f[84]; look.cameraDiffusionHaloIntensity = f[85];
    look.cameraDiffusionHaloSize = f[86]; look.cameraDiffusionBloomIntensity = f[87];
    look.cameraDiffusionBloomSize = f[88];
    look.printDiffusionStrength = f[89]; look.printDiffusionSpatialScale = f[90];
    look.printDiffusionHaloWarmth = f[91]; look.printDiffusionCoreIntensity = f[92];
    look.printDiffusionCoreSize = f[93]; look.printDiffusionHaloIntensity = f[94];
    look.printDiffusionHaloSize = f[95]; look.printDiffusionBloomIntensity = f[96];
    look.printDiffusionBloomSize = f[97];
    look.film = e[0]; look.paper = e[1]; look.inputColorSpace = e[2]; look.outputColorSpace = e[3];
    look.rgbToRawMethod = e[4]; look.filmPushPullMode = e[5]; look.printerLightsGang = e[6] != 0;
    look.printerLightCalibration = e[7] != 0; look.grainEnabled = e[8] != 0; look.grainModel = e[9];
    look.filmFormat = e[10]; look.grainSublayersEnabled = e[11] != 0; look.grainSubLayerCount = e[12];
    look.grainSeed = static_cast<uint32_t>(e[13]); look.grainAnimate = e[14] != 0;
    look.cameraUvFilterEnabled = e[15] != 0; look.cameraIrFilterEnabled = e[16] != 0; look.process = e[17];
    look.scanNegativeInvert = e[18] != 0; look.scannerEnabled = e[19] != 0;
    look.scannerWhiteCorrection = e[20] != 0; look.scannerBlackCorrection = e[21] != 0;
    look.halationEnabled = e[22] != 0; look.cameraDiffusionEnabled = e[23] != 0;
    look.cameraDiffusionFamily = e[24]; look.printDiffusionEnabled = e[25] != 0;
    look.printDiffusionFamily = e[26];
    return look;
}
