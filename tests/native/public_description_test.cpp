#include <cassert>
#include <cstdio>
#include <string>

#include "capture/single/TrailsNote.h"
#include "encoding/jpeg/JpegPublicDescription.h"
#include "encoding/jpeg/JpegTimingsDescription.h"

using namespace rawrcam;
using namespace rawrcam::encoding;

namespace {
bool contains(const std::string& text, const std::string& needle) { return text.find(needle) != std::string::npos; }
}  // namespace

int main() {
    // STAR TRAILS' line in place of "Single frame".
    assert(capture::trailsNote(120, 0, 10.0, 1415.0) == "Star trails: 120 frames x 10 s, 23.6 min");
    assert(capture::trailsNote(118, 2, 10.0, 1415.0) == "Star trails: 118 of 120 frames x 10 s, 23.6 min");
    assert(capture::trailsNote(1, 0, 2.5, 2.5) == "Star trails: 1 frame x 2.5 s, 2 s" ||
           capture::trailsNote(1, 0, 2.5, 2.5) == "Star trails: 1 frame x 2.5 s, 3 s");
    assert(capture::trailsNote(40, 0, 0.5, 80.0) == "Star trails: 40 frames x 1/2 s, 1.3 min");
    develop::DevelopSettings develop;
    develop.demosaicAlgorithm = develop::DemosaicAlgorithm::DualAmazeVng4;
    develop.dualAutoContrast = false;
    develop.dualContrastPercent = 25.0f;
    develop.fccSteps = 3;
    develop.lensShadingCorrectionEnabled = true;
    develop.highlightReconstructionMethod = 1;
    tonemap::TonemapParams tone{};
    tone.shadowLiftEV = 38.0f;

    const std::string neutral = jpeg::buildPublicDescription(develop, tone, "RAWR NTRL", 98,
                                                             jpeg::ChromaSubsampling::Yuv420, false, "");
    assert(neutral.rfind(std::string(kCapturedWith) + "\nSingle frame\n\nPARAMETERS\nJPEG output parameters:\n", 0) == 0);
    assert(contains(neutral, "Captured with Rawr v"));
    assert(contains(neutral, "- Demosaic: AMaZE+VNG4\n- Dual auto contrast: 25.0%\n"));
    assert(contains(neutral, "- FCC steps: 3\n- Vignette correction (LSC): on\n"));
    assert(contains(neutral, "- Highlight reconstruction: on (Inpaint Opposed)\n"));
    assert(contains(neutral, "- Capture sharpening: off\n"));
    for (bool rendererExport : {false, true}) {
        for (const auto iterations : {2u, 3u, 4u, 6u}) {
            develop.captureSharpenIterations = iterations;
            const auto description = jpeg::buildPublicDescription(
                develop, tone, "RAWR NTRL", 98, jpeg::ChromaSubsampling::Yuv420, false, "",
                0.0f, 0.0f, 0.0f, rendererExport);
            const char* level = iterations == 2 ? "Low" : iterations == 3 ? "Medium" :
                                iterations == 4 ? "Sharp" : "Sharpest";
            assert(contains(description, std::string("- Capture sharpening: ") + level +
                                         " (" + std::to_string(iterations) + " iterations)\n"));
        }
    }
    develop.captureSharpenFineDetail = true;
    for (const auto iterations : {2u, 3u, 4u, 6u}) {
        develop.captureSharpenIterations = iterations;
        const auto description = jpeg::buildPublicDescription(develop, tone, "RAWR NTRL", 98,
                                                              jpeg::ChromaSubsampling::Yuv420, false, "", 0.0f, 0.0f,
                                                              0.0f, false);
        const char* expected = iterations == 2 ? "Fine detail Low (strength 0.50)" :
                               iterations == 3 ? "Fine detail Medium (strength 0.75)" :
                               iterations == 4 ? "Fine detail Sharp (strength 1.00)" : "Fine detail Sharpest (strength 1.30)";
        assert(contains(description, std::string("- Capture sharpening: ") + expected + "\n"));
    }
    develop.captureSharpenFineDetail = false;
    develop.captureSharpenIterations = 0;
    assert(contains(neutral, "- JPEG quality: 98, 4:2:0\n- Color profile: RAWR NTRL\n"));
    assert(!contains(neutral, "Chroma denoise"));
    // Same slider format as the multiframe section.
    assert(contains(neutral, "Tonemap parameters:\n- Exposure: +0.00 EV\n- Blacks: +0.0\n- Shadows: +38.0\n"));
    assert(contains(neutral, "- AE post-gain: 1.00x\n"));
    assert(!contains(neutral, "AgX parameters"));
    assert(contains(neutral, "- Color profile: RAWR NTRL\n\nAdaptive tone:\n- Shadow lift: off\n\nTonemap parameters:\n"));
    assert(!contains(neutral, "Denoise"));

    // AgX profiles list every control before the shared sliders; the
    // profile is resolved from the develop settings, not the tone.
    develop.colorRenderProfile = tonemap_integration::ColorRenderProfile::AgX;
    tone.agx = tonemap::agxPreset(tonemap::AgxPreset::Sigmoid);
    tone.agx.primaries.rotation[0] = -0.1f;
    const std::string agx = jpeg::buildPublicDescription(develop, tone, "AgX Sigmoid", 98,
                                                         jpeg::ChromaSubsampling::Yuv420, false, "");
    assert(contains(agx, "- Color profile: AgX Sigmoid\n\nAdaptive tone:\n- Shadow lift: off\n\nAgX parameters:\n"
                            "- White Relative Exposure: 6.5 EV\n"));
    assert(contains(agx, "- Black Relative Exposure: -10.0 EV\n"));
    assert(contains(agx, "- Contrast: 3.07\n"));
    assert(contains(agx, "- Shoulder Power: 3.71\n"));
    assert(contains(agx, "- Pivot Relative Exposure: +0.00 EV\n"));
    assert(contains(agx, "- Pivot Target Output: 18.0%\n"));
    assert(contains(agx, "- Preserve Hue: 100%\n"));
    assert(contains(agx, "- Red Rotation: -5.7 deg\n"));
    assert(contains(agx, "- Blue Reverse Rotation: -3.6 deg\n\nTonemap parameters:\n"));

    // controls -> params -> controls round-trips every AgX control.
    const auto controls = tonemap::agxToControls(tone.agx);
    const auto back = tonemap::agxToControls(tonemap::agxFromControls(controls.data()));
    for (size_t i = 0; i < controls.size(); ++i) assert(controls[i] == back[i]);

    // The adaptive shadow lift feeds tone and film, so both print it.
    tone.adaptiveTone = {0.42f, -3.1f, 1.2f};
    const std::string lifted = jpeg::buildPublicDescription(develop, tone, "AgX Sigmoid", 98,
                                                            jpeg::ChromaSubsampling::Yuv420, false, "");
    assert(contains(lifted, "Adaptive tone:\n- Shadow lift: +0.42 EV\n- Scene key: -3.10 EV\n"
                            "- Highlight anchor: +1.20 EV\n\nAgX parameters:\n"));

    // Film renders keep the output block and replace the tonemap with film.
    const std::string film = jpeg::buildPublicDescription(develop, tone, "AgX Sigmoid", 98,
                                                          jpeg::ChromaSubsampling::Yuv420, true,
                                                          "Film simulation:\n- Stock: Gold 200");
    assert(contains(film, "- Highlight anchor: +1.20 EV\n\nFilm simulation:\n- Stock: Gold 200\n"));
    assert(!contains(film, "AgX parameters") && !contains(film, "Tonemap parameters"));

    // The denoise section prints only when the stage ran.
    const std::string denoised = jpeg::buildPublicDescription(develop, tone, "AgX Sigmoid", 98,
                                                              jpeg::ChromaSubsampling::Yuv420, false, "", 1.5f,
                                                              1e-4f, 2e-6f);
    assert(contains(denoised, "\nDenoise parameters:\n- Strength: 1.50\n- Detail: 1.00\n"));
    // Pipeline order: the denoise section precedes the AgX section.
    assert(denoised.find("Denoise parameters:") < denoised.find("AgX parameters:"));

    // Renderer exports swap the verb and the mode line, nothing else.
    const std::string rendered = jpeg::buildPublicDescription(develop, tone, "AgX Sigmoid", 98,
                                                              jpeg::ChromaSubsampling::Yuv420, false, "", 1.5f,
                                                              1e-4f, 2e-6f, /*rendererExport=*/true);
    assert(rendered.rfind(std::string(kRenderedWith) + "\nDNG re-render\n\nPARAMETERS\n", 0) == 0);
    assert(rendered.substr(rendered.find("\n\nPARAMETERS")) == denoised.substr(denoised.find("\n\nPARAMETERS")));

    // The sharpening wall time appears once in both section and overall totals.
    jpeg::JpegCaptureContext timings;
    timings.demosaicMs = 100.0;
    timings.renderSetupMs = 10.0;
    timings.captureSharpenMs = 25.0;
    const auto timed = jpeg::appendProcessingTimes(timings, 5.0);
    assert(contains(timed, "TIMINGS: 140.0 ms"));
    assert(contains(timed, "Image Processing: 135.0 ms"));
    assert(contains(timed, "- Capture sharpening (wall): 25.0 ms\n"));
    timings.hasMultiframeTimings = true;
    timings.multiframeTotalMs = 200.0;
    assert(contains(jpeg::appendProcessingTimes(timings, 5.0), "TIMINGS: 340.0 ms"));
    timings.hasMultiframeTimings = false;
    timings.captureSharpenMs = 0.0;
    timings.captureSharpenCached = true;
    const auto cached = jpeg::appendProcessingTimes(timings, 5.0);
    assert(contains(cached, "TIMINGS: 115.0 ms"));
    assert(contains(cached, "Image Processing: 110.0 ms"));
    assert(contains(cached, "- Capture sharpening: 0.0 ms (cached result reused)\n"));
    timings.captureSharpenCached = false;
    assert(!contains(jpeg::appendProcessingTimes(timings, 5.0), "Capture sharpening"));
    // Rawr 17U fork: how the shot was metered, ahead of the tone; nothing when unknown (a Renderer job, an old journal).
    {
        tonemap::TonemapParams shot{};
        const auto lines = [&] {
            return formatAdaptiveTone(jpeg::toneParametersFrom(shot, tonemap_integration::ColorRenderProfile::RawrBase));
        };
        assert(!contains(lines(), "Exposure:"));
        shot.exposureNote = {0, 0, 1, -0.5f};
        assert(lines().starts_with("Exposure:\n- Mode: Rawr AE, auto\n- Metering: Matrix, leaning to the focus area\n- EV: -0.50\n\n"));
        shot.exposureNote = {0, 4, 1, 0.0f};
        assert(contains(lines(), "- Metering: Spot\n- EV: +0.00\n"));
        shot.exposureNote = {3, 0, 0, 0.0f};
        assert(contains(lines(), "- Mode: manual\n\n"));
        shot.exposureNote = {0, 0, 0, 0.0f, 1, 0.5f, 45.0f};
        assert(contains(lines(), "- Mode: Rawr AE, auto\n- Metering: Matrix\n- EV: +0.00\n- RAWR 17U LUMA: exposure +0.50 EV, shadows +45\n"));
        shot.exposureNote = {0, 0, 0, 0.0f, 1, 0.7f, 25.0f, 2.52f, 48.0f, 1.0f};
        assert(contains(lines(), "- RAWR 17U LUMA: exposure +0.70 EV, shadows +25, range -2.5 stops, highlights -48, blacks -1.00 EV\n"));
        shot.exposureNote = {0, 0, 0, 0.0f, 1, 0.5f, 25.0f, 1.8f, 50.0f, 0.8f, 1.0f};
        assert(contains(lines(), "blacks -0.80 EV, blue +100%\n"));
    }
    std::puts("public_description_test ok");
    return 0;
}
