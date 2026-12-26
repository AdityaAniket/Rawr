#pragma once
#include "develop/DevelopSettings.h"
#include "jni/JsonObject.h"
namespace rawrcam::jni {
struct DenoiseIntent {
    bool master = false;
    float waveletStrength = 0.0f;
    float waveletDetail = 1.0f;
    float waveletForceY = 0.25f;
    int waveletMaxScale = 7;
};
DenoiseIntent parseDenoiseSpec(JNIEnv* env, jintArray modes, jfloatArray strengths);
struct CaptureDevelopInput {
    jboolean pipelineDiagnosticsEnabled;
    jint colorRenderProfile;
    std::string importedLutProfileId;
    jboolean dualAutoContrast;
    jfloat dualContrastPercent;
    jint fccSteps;
    jboolean defringeEnabled;
    jfloat defringeStrength, defringeEdgeThreshold, defringeLumaFloor;
    DenoiseIntent denoise;
    jboolean lensShadingCorrectionEnabled, highlightReconstructionEnabled, distortionCorrectionEnabled;
    jint demosaicAlgorithm;
};
develop::DevelopSettings readCaptureDevelopSettings(const CaptureDevelopInput& input);
develop::DevelopSettings readRendererDevelopSettings(Json& json);
// Recipe keys captureSharpeningEnabled / captureSharpeningLevel (Low, Medium, Sharp,
// Sharpest) as Richardson-Lucy iterations; 0 = off.
std::uint32_t captureSharpenIterations(Json& recipe);
// Recipe key captureSharpeningMethod: "FineDetail" selects the experimental fine-detail stage.
bool captureSharpenFineDetail(Json& recipe);
// The look engine's look from a recipe ("lookEngine", "lookControls", "lookLut"); null when the engine is off.
std::optional<rawrcam::tonemap_integration::LookSpec> readLook(Json& recipe);
// The look's description text for the JPEG / DNG metadata (recipe "lookDescription"); left empty when the engine is off.
void readLookDescription(Json& recipe, develop::DevelopSettings& out);
}  // namespace rawrcam::jni
