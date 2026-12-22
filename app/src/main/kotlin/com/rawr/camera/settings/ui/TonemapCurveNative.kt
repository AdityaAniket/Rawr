package com.rawr.camera.settings.ui

/** CPU run of a look's tonemap on test colours, for the curve graph (cpp/jni/TonemapCurveJni.cpp). */
internal object TonemapCurveNative {
    init { System.loadLibrary("rawrcam_native") }

    /**
     * [rgb] is n scene-linear Rec.2020 colours (3 floats each); returns n sRGB-encoded results, or null when the look's
     * tonemap has no CPU curve (NTRL, Technical LUT). [agxControls] are the AgX controls when the tonemap is AgX.
     */
    external fun sample(controls: FloatArray, profileCurve: FloatArray?, agxControls: FloatArray?, rgb: FloatArray): FloatArray?
}
