package com.rawr.camera.settings.model

import com.rawr.camera.model.ControlSurfaceStyle
import com.rawr.camera.model.ImageToneState

/**
 * Static capability catalog and initial-state factory.
 *
 * Catalog lists (choices, presets, specs) and the default SettingsUiState
 * assembly live here. Persisted value types live in SettingsModels;
 * DataStore IO lives in preferences/.
 */

object SettingsCatalog {
    const val DEFAULT_OUTPUT_COLOR_SPACE_ID = "output.displayp3"
    const val OUTPUT_DISPLAY_P3_ID = "output.displayp3"
    const val DEFAULT_TRANSFER_FUNCTION_ID = "transfer.srgb"
    const val PNG_444_16_ID = "png.444_16"
    const val DNG_LINEAR_16_ID = "dng.linear16"

    fun capabilities(fullySupported: Boolean = true) = SettingsCapabilities(
        saveLocationChoices =
            listOf(
                ChoiceCandidate("storage.dcim_camera", "Internal storage / DCIM/Camera", "Default storage target"),
                ChoiceCandidate("storage.pictures_raw", "Pictures / RAW Camera", "Default storage target")
            ),
        falseColorPresets =
            listOf(
                FalseColorPresetCandidate(
                    "monitor.falsecolor.standard",
                    "Standard",
                    "General exposure visualization"
                )
            ),
        peakingSensitivityChoices =
            listOf(
                ChoiceCandidate("peaking.low", "Low"),
                ChoiceCandidate("peaking.normal", "Normal"),
                ChoiceCandidate("peaking.high", "High")
            ),
        outputColorSpaces =
            listOf(
                ChoiceCandidate("output.srgb", "sRGB", "Works everywhere"),
                ChoiceCandidate(
                    OUTPUT_DISPLAY_P3_ID,
                    "Display P3",
                    "Wider colors; viewers that ignore profiles show it dull"
                )
            ),
        transferFunctions = listOf(ChoiceCandidate("transfer.srgb", "sRGB")),
        jpegChromaSubsamplingChoices =
            listOf(
                ChoiceCandidate(PNG_444_16_ID, "PNG 48-bit (Lossless)", "16-bit/ch lossless RGB, pairs with Display P3"),
                ChoiceCandidate("jpeg.444", "4:4:4", "Maximum chroma detail / largest files"),
                ChoiceCandidate("jpeg.422", "4:2:2", "Balanced chroma detail and size"),
                ChoiceCandidate("jpeg.420", "4:2:0", "Smallest files / broadest compatibility")
            ),
        dngCompressionChoices =
            listOf(
                ChoiceCandidate(
                    DNG_LINEAR_16_ID,
                    "Processed 16-bit (Linear)",
                    "Denoised & defringed lossless Linear DNG; color & exposure stay editable"
                ),
                ChoiceCandidate("dng.lossless", "Lossless", "Compressed CFA DNG, smaller files"),
                ChoiceCandidate("dng.uncompressed", "Uncompressed", "Legacy CFA layout, largest files")
            ),
        maxPostGainChoices =
            listOf(
                ChoiceCandidate("gain.100", "1x", "Never boosted; darkest in low light"),
                ChoiceCandidate("gain.200", "2x", "Up to +1 EV, then rolls off"),
                ChoiceCandidate("gain.400", "4x", "Up to +2 EV, then rolls off")
            ),
        autoMinFpsChoices =
            listOf(
                ChoiceCandidate("fps.30", "30 fps", "Template default; shortest exposure, most boost"),
                ChoiceCandidate("fps.24", "24 fps"),
                ChoiceCandidate("fps.20", "20 fps"),
                ChoiceCandidate("fps.15", "15 fps", "Longer exposure preferred over digital boost"),
                ChoiceCandidate("fps.12", "12 fps"),
                ChoiceCandidate("fps.8", "8 fps", "Longest exposure; motion blur risk")
            ),
        oisSupported = fullySupported,
        cameraInformation =
            CameraInformation(
                displayName = if (fullySupported) "Rear camera" else "Alternate camera",
                lensSummary = if (fullySupported) "Primary camera" else "Camera without OIS",
                sensorSummary = "RAW-capable sensor",
                capabilitySummary = if (fullySupported) "OIS · AF · MF" else "AF · MF"
            )
    )

    fun initialState(
        fullySupported: Boolean = true,
        controlSurfaceStyle: ControlSurfaceStyle = ControlSurfaceStyle.Basic
    ): SettingsUiState {
        val c = capabilities(fullySupported)
        val values =
            SettingsValues(
                saveLocationId = c.saveLocationChoices.first().id,
                falseColorPresetId = c.falseColorPresets.first().id,
                peakingSensitivityId = "peaking.high",
                imageTone =
                    ImageToneState(
                        outputColorSpaceId = DEFAULT_OUTPUT_COLOR_SPACE_ID,
                        transferFunctionId = DEFAULT_TRANSFER_FUNCTION_ID
                    ),
                controlSurfaceStyle = controlSurfaceStyle
            )
        return SettingsUiState(
            capabilities = c,
            values = values,
            runtime =
                SettingsRuntimeState(
                    effective = c.resolveEffective(values),
                    application =
                        SettingsApplicationState(
                            ois =
                                if (c.oisSupported) {
                                    SettingApplicationState(
                                        values.oisEnabledPreference,
                                        SettingApplicationStatus.Applied
                                    )
                                } else {
                                    SettingApplicationState(status = SettingApplicationStatus.Unsupported)
                                },
                            antiFlicker =
                                SettingApplicationState(
                                    values.antiFlicker,
                                    SettingApplicationStatus.Applied
                                ),
                            imageTone = SettingApplicationState(
                                values.imageTone,
                                SettingApplicationStatus.Applied
                            )
                        )
                )
        )
    }
}
