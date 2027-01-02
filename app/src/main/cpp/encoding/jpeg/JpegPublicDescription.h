#pragma once

#include <algorithm>
#include <iomanip>
#include <sstream>
#include <string>

#include "develop/DevelopSettings.h"
#include "encoding/ProcessingParameters.h"
#include "encoding/SoftwareName.h"
#include "encoding/jpeg/AgxDescription.h"
#include "encoding/jpeg/JpegCaptureContext.h"
#include "tonemap/ColorRenderProfile.h"
#include "tonemap/TonemapMath.h"

namespace rawrcam::encoding::jpeg {

inline const char* demosaicLabel(develop::DemosaicAlgorithm algorithm) {
    switch (algorithm) {
        case develop::DemosaicAlgorithm::Rcd: return "RCD";
        case develop::DemosaicAlgorithm::Vng4: return "VNG4";
        case develop::DemosaicAlgorithm::DualRcdVng4: return "RCD+VNG4";
        case develop::DemosaicAlgorithm::Amaze: return "AMaZE";
        case develop::DemosaicAlgorithm::DualAmazeVng4: return "AMaZE+VNG4";
    }
    return "n/a";
}

inline const char* subsamplingLabel(ChromaSubsampling subsampling) {
    return subsampling == ChromaSubsampling::Png444_16 ? "PNG-48"
           : subsampling == ChromaSubsampling::Yuv444 ? "4:4:4"
           : subsampling == ChromaSubsampling::Yuv422 ? "4:2:2"
                                                      : "4:2:0";
}

// JPEG output parameters from the develop settings a still renders with.
inline OutputParameters outputParametersFrom(const develop::DevelopSettings& develop, int jpegQuality,
                                             ChromaSubsampling subsampling, const std::string& colorProfile) {
    OutputParameters out;
    out.demosaicLabel = demosaicLabel(develop.demosaicAlgorithm);
    const bool dual = develop.demosaicAlgorithm == develop::DemosaicAlgorithm::DualRcdVng4 ||
                      develop.demosaicAlgorithm == develop::DemosaicAlgorithm::DualAmazeVng4;
    if (dual) {
        std::ostringstream percent;
        percent << std::fixed << std::setprecision(1) << develop.dualContrastPercent << '%';
        out.dualLabel = develop.dualAutoContrast ? "auto" : percent.str();
    }
    out.fccSteps = develop.fccSteps;
    out.captureSharpenIterations = develop.captureSharpenIterations;
    out.captureSharpenFineDetail = develop.captureSharpenFineDetail;
    out.lscEnabled = develop.lensShadingCorrectionEnabled;
    out.highlightReconstructionEnabled = develop.highlightReconstructionEnabled;
    out.highlightMethodLabel = highlightMethodLabel(develop.highlightReconstructionMethod, develop.highlightThreshold, develop.highlightCompression);
    out.jpegQuality = jpegQuality;
    out.subsampling = subsamplingLabel(subsampling);
    out.colorProfile = colorProfile.empty() ? "RAWR NTRL" : colorProfile;
    return out;
}

// Rawr 17U fork (Paulo, Dec 23: two builds gave half a stop apart and the files could not say why): the exposure mode,
// metering and EV of the shot.
inline std::string formatExposureNote(const tonemap::ExposureNote& note) {
    // The Renderer does not know the mode, only what RAWR 17U LUMA did.
    if (note.mode < 0 && note.tuned17u == 0) return {};
    static constexpr const char* kModes[] = {", auto", ", shutter priority", ", ISO priority", "manual", "device AE"};
    static constexpr const char* kMetering[] = {"Matrix", "Centre", "Average", "Highlight", "Spot"};
    std::ostringstream out;
    out << "Exposure:\n";
    if (note.mode >= 0) {
        out << "- Mode: ";
        if (note.mode <= 2) out << "Rawr AE";
        out << kModes[std::clamp(note.mode, 0, 4)] << '\n';
    }
    if (note.mode >= 0 && note.mode <= 2) {
        out << "- Metering: " << kMetering[std::clamp(note.metering, 0, 4)];
        if (note.metering == 0 && note.focusArea != 0) out << ", leaning to the focus area";
        out << '\n';
    }
    if (note.mode >= 0 && note.mode != 3) out << "- EV: " << std::showpos << std::fixed << std::setprecision(2) << note.userEv << '\n';
    if (note.mode <= 2 && note.tuned17u != 0) {
        out << "- RAWR 17U LUMA: exposure " << std::showpos << std::fixed << std::setprecision(2) << note.brightLiftEv
            << " EV, shadows " << std::setprecision(0) << note.sceneShadows;
        if (note.sceneRangeCut >= 0.05f) out << ", range " << std::setprecision(1) << -note.sceneRangeCut << " stops";
        if (note.sceneHighlightsCut >= 0.5f) out << ", highlights " << std::setprecision(0) << -note.sceneHighlightsCut;
        if (note.sceneBlacksEv >= 0.005f) out << ", blacks " << std::setprecision(2) << -note.sceneBlacksEv << " EV";
        if (note.sceneBlue >= 0.005f) out << ", blue " << std::setprecision(0) << 100.0f * note.sceneBlue << "%";
        out << '\n';
    }
    return out.str();
}

// Tonemap sliders plus the AgX block when the colour render profile renders
// through AgX (resolved here, so callers pass the tone as frozen).
inline ToneParameters toneParametersFrom(const tonemap::TonemapParams& tone,
                                         tonemap_integration::ColorRenderProfile profile,
                                         const std::string& lookDescription = {},
                                         const std::string& lookDescriptionFilm = {}) {
    ToneParameters out;
    out.lookDescription = lookDescription;
    out.lookDescriptionFilm = lookDescriptionFilm;
    out.exposureNote = formatExposureNote(tone.exposureNote);
    out.exposureEV = tone.exposureEV;
    out.blacks = tone.blackPointEV;
    out.shadows = tone.shadowLiftEV;
    out.midtones = tone.midtoneLiftEV;
    out.contrast = tone.contrast;
    out.whites = tone.whitePointEV;
    out.highlights = tone.highlightBiasEV;
    out.saturation = tone.saturation;
    out.vibrance = tone.vibrance;
    out.aePostGain = tone.aePostGain;
    out.adaptiveLiftEv = tone.adaptiveTone.liftEv;
    out.adaptiveKeyEv = tone.adaptiveTone.keyEv;
    out.adaptiveHighlightEv = tone.adaptiveTone.highlightEv;
    if (tonemap_integration::isAgxProfile(profile)) out.agxControls = formatAgxControls(tone.agx, "- ");
    return out;
}

// Human-readable settings block stamped into JPEG/DNG ImageDescription and
// XMP. Single owner for still captures and Renderer exports, laid out like
// the multiframe one: header and mode line, then PARAMETERS in pipeline
// order (output, denoise, adaptive tone, AgX, tonemap or film). A film
// render reports the film block instead of a tonemap that never touched the
// pixels; denoise sections print only for stages that ran.
inline std::string buildPublicDescription(const develop::DevelopSettings& develop, const tonemap::TonemapParams& tone,
                                          const std::string& colorProfile, int jpegQuality,
                                          ChromaSubsampling subsampling, bool filmRendered,
                                          const std::string& filmDescription, float denoiseStrength = 0.0f,
                                          float denoiseNoiseA = 0.0f, float denoiseNoiseB = 0.0f,
                                          bool rendererExport = false, bool chromaDenoise = false) {
    std::ostringstream out;
    out << (rendererExport ? kRenderedWith : kCapturedWith) << '\n'
        << (rendererExport ? "DNG re-render" : "Single frame") << "\n\nPARAMETERS\n"
        << formatOutputParameters(outputParametersFrom(develop, jpegQuality, subsampling, colorProfile));
    out << std::fixed << std::setprecision(2);
    if (chromaDenoise) {
        out << "\nDenoise parameters:\n- Chroma denoise (noise level measured from the image, luma untouched)\n";
    } else if (denoiseStrength > 0.0f) {  // Profiled wavelet denoise (pre-WB linear).
        out << "\nDenoise parameters:\n"
            << "- Strength: " << denoiseStrength << '\n'
            << "- Detail: " << develop.denoiseDetail << '\n'
            << std::setprecision(9) << "- Noise A: " << denoiseNoiseA << '\n'
            << "- Noise B: " << denoiseNoiseB << '\n'
            << std::setprecision(2);
    }
    const ToneParameters described = toneParametersFrom(tone, develop.colorRenderProfile, develop.lookDescription,
                                                        develop.lookDescriptionFilm);
    out << '\n' << formatAdaptiveTone(described) << '\n';
    out << formatLookParameters(described, filmRendered);
    if (filmRendered)
        out << (filmDescription.empty() ? std::string("Film simulation") : filmDescription) << '\n';
    else if (described.lookDescription.empty())
        out << formatToneParameters(described);
    return out.str();
}

}  // namespace rawrcam::encoding::jpeg
