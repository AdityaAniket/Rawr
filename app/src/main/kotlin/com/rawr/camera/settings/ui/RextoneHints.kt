package com.rawr.camera.settings.ui

import com.rawr.camera.settings.model.AgxParameter

/** One-line explanations for the AgX sliders (darktable's AgX module reference, shortened). */
internal fun agxHint(parameter: AgxParameter): String? = when (parameter) {
    AgxParameter.WhiteEv -> "Where the curve ends on the bright side. Light brighter than this clips to white."
    AgxParameter.BlackEv -> "Where the curve ends on the dark side. Light darker than this clips to black."
    AgxParameter.Contrast -> "Steepness of the curve at the pivot."
    AgxParameter.PivotEv -> "The brightness, in stops from middle grey, where the curve is steepest."
    AgxParameter.PivotOutput -> "How bright the pivot comes out on screen. Change this to brighten or darken the picture without moving where contrast is highest."
    AgxParameter.ShoulderPower -> "How quickly contrast fades toward white. Higher is a sharper bend that keeps contrast longer."
    AgxParameter.ToePower -> "How quickly contrast fades toward black. Higher is a sharper bend that keeps contrast longer."
    AgxParameter.ShoulderStart -> "Where the straight part of the curve ends and the highlight roll-off begins. 0 % starts it at the pivot; high values can clip highlights."
    AgxParameter.ToeStart -> "Where the straight part of the curve ends and the shadow roll-off begins. 0 % starts it at the pivot; high values can clip shadows."
    AgxParameter.TargetWhite -> "The brightest level the curve reaches, as a percent of display white."
    AgxParameter.TargetBlack -> "The darkest level the curve reaches. Raising it gives a faded look."
    AgxParameter.Gamma -> "Advanced. Keeps the curve S-shaped so the toe and shoulder sliders keep working. It does not change the pivot's brightness."
    AgxParameter.LookSlope -> "Multiplies the output. Above 1 is brighter and punchier, below 1 darker and flatter."
    AgxParameter.LookLift -> "Moves the dark end. Negative crushes shadows, positive gives a faded look."
    AgxParameter.LookBrightness -> "A mid-tone curve that leaves black and white alone. Above 1 opens the shadows, below 1 darkens them."
    AgxParameter.LookSaturation -> "Colour intensity after the curve. 0 is black and white."
    AgxParameter.PreserveHue -> "Brings back the original hue after the curve, which otherwise pulls bright colours toward red, green, blue, yellow, cyan or magenta."
    AgxParameter.RedInset, AgxParameter.GreenInset, AgxParameter.BlueInset ->
        "How fast this colour fades toward white as it gets brighter. Higher is faster."
    AgxParameter.RedRotation, AgxParameter.GreenRotation, AgxParameter.BlueRotation ->
        "Turns this colour's hue before the curve, which changes which way it bends as it gets brighter."
    AgxParameter.MasterOutset -> "Scales the three purity boosts below at once. 0 turns them off."
    AgxParameter.MasterUnrotation -> "Scales the three reverse rotations below at once. 0 turns them off."
    AgxParameter.RedOutset, AgxParameter.GreenOutset, AgxParameter.BlueOutset ->
        "Brings back colour intensity after the curve. Together with attenuation, the net effect is paler highlights."
    AgxParameter.RedUnrotation, AgxParameter.GreenUnrotation, AgxParameter.BlueUnrotation ->
        "Undoes this colour's hue turn after the curve, mostly in the shadows and mid-tones."
}
