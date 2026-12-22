// JNI for the Rextone curve graph: runs colours through the look's tonemap on the CPU, the same maths the shader
// evaluates per pixel (tonemap/look/LookTonemap.h), so the graph shows what the tonemap does.
#include <jni.h>

#include <algorithm>
#include <vector>

#include "tonemap/LookSpec.h"
#include <tonemap/Agx.h>
#include <tonemap/color/ColorSpace.h>
#include <tonemap/look/LookTonemap.h>

namespace {
namespace tmap = tonemap;
}

// controls: look_controls::kCount values; profileCurve: the camera profile's tone curve (x, y pairs) or null;
// agxControls: the AgX controls (tonemap::kAgxControlCount values) when the look's tonemap is AgX, else null.
// rgb: n scene-linear Rec.2020 colours (3 floats each). Returns n sRGB-encoded output colours, or null for a
// tonemap without a CPU curve (NTRL, Technical LUT).
extern "C" JNIEXPORT jfloatArray JNICALL Java_com_rawr_camera_settings_ui_TonemapCurveNative_sample(
    JNIEnv* env, jobject, jfloatArray controls, jfloatArray profileCurve, jfloatArray agxControls, jfloatArray rgb) {
    using namespace rawrcam::tonemap_integration;
    if (!controls || !rgb) return nullptr;
    LookSpec spec{};
    const jsize count = std::min<jsize>(env->GetArrayLength(controls), static_cast<jsize>(look_controls::kCount));
    spec.controls.resize(static_cast<size_t>(count));
    env->GetFloatArrayRegion(controls, 0, count, spec.controls.data());
    if (profileCurve) {
        spec.profileToneCurve.resize(static_cast<size_t>(env->GetArrayLength(profileCurve)));
        env->GetFloatArrayRegion(profileCurve, 0, static_cast<jsize>(spec.profileToneCurve.size()),
                                 spec.profileToneCurve.data());
    }
    const DecodedLook look = decodeLook(spec);
    const bool agx = agxControls && env->GetArrayLength(agxControls) == static_cast<jsize>(tmap::kAgxControlCount);
    if (look.tonemapper.kind == tmap::look::Tonemapper::None && !agx) return nullptr;
    const tmap::look::CompiledTonemapper compiled = tmap::look::compileTonemapper(look.tonemapper);
    tmap::AgxCurve agxCurve{};
    tmap::AgxMatrices agxMatrices{};
    if (agx) {
        float values[tmap::kAgxControlCount];
        env->GetFloatArrayRegion(agxControls, 0, static_cast<jsize>(tmap::kAgxControlCount), values);
        const tmap::AgxParams params = tmap::agxFromControls(values);
        if (!tmap::validAgx(params)) return nullptr;
        agxCurve = tmap::compileAgxCurve(params);
        agxMatrices = tmap::compileAgxMatrices(params.primaries);
    }

    const jsize n = env->GetArrayLength(rgb) / 3;
    std::vector<float> in(static_cast<size_t>(n) * 3);
    env->GetFloatArrayRegion(rgb, 0, n * 3, in.data());
    std::vector<float> out(in.size());
    for (jsize i = 0; i < n; ++i) {
        const tmap::color::Vec3 scene{in[i * 3], in[i * 3 + 1], in[i * 3 + 2]};
        const tmap::color::Vec3 linear =
            agx ? tmap::agxRender(tmap::color::convert(scene, {tmap::color::Gamut::Rec2020, tmap::color::TransferFunction::Linear},
                                                       {tmap::color::Gamut::AcesCgAp1, tmap::color::TransferFunction::Linear}),
                                  agxCurve, agxMatrices)
                : tmap::look::tonemapperOutput(compiled, scene, false);
        const tmap::color::Vec3 encoded = tmap::color::encodeTransfer(linear, tmap::color::TransferFunction::SRgb);
        for (int k = 0; k < 3; ++k) out[i * 3 + k] = encoded[k];
    }
    jfloatArray result = env->NewFloatArray(n * 3);
    if (!result) return nullptr;
    env->SetFloatArrayRegion(result, 0, n * 3, out.data());
    return result;
}
