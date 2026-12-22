package com.rawr.camera.settings.ui

import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.clickable
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.border
import androidx.compose.foundation.selection.selectable
import androidx.compose.ui.draw.clip
import androidx.compose.ui.semantics.Role
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.foundation.background
import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.core.tween
import androidx.compose.foundation.relocation.BringIntoViewRequester
import androidx.compose.foundation.relocation.bringIntoViewRequester
import androidx.compose.ui.graphics.Color
import kotlinx.coroutines.delay
import com.rawr.camera.i18n.tr
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.gestures.detectHorizontalDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import com.rawr.camera.ui.icons.Icons
import com.rawr.camera.ui.icons.rounded.ArrowDropDown
import com.rawr.camera.ui.icons.rounded.Check
import com.rawr.camera.ui.icons.rounded.ChevronRight
import androidx.compose.material3.*
import com.rawr.camera.i18n.tr
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.compositionLocalOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.draw.scale
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.semantics.ProgressBarRangeInfo
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.disabled
import androidx.compose.ui.semantics.progressBarRangeInfo
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.setProgress
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.rawr.camera.settings.model.NumericSettingSpec
import java.util.Locale
import kotlin.math.roundToInt

internal val SettingsContentWidth = 720.dp
internal val SettingsSectionSpacing = 8.dp
internal val SettingsCardShape = RoundedCornerShape(12.dp)

/**
 * Single rhythm for every settings row. Every item in a card sits on the
 * same 16dp side / 12dp top-bottom inset, so rows, sliders, segment bars
 * and chip groups stack with even gaps; titles share bodyMedium and values share labelMedium/primary.
 * Help text lives behind an ⓘ dialog so rows stay one or two lines.
 */
internal val SettingsRowMinHeight = 56.dp
internal val SettingsRowHorizontalPadding = 16.dp
internal val SettingsRowVerticalPadding = 12.dp
internal val SettingsSliderHorizontalPadding = 16.dp
internal val SettingsSliderVerticalPadding = 12.dp

/**
 * In-memory scroll offsets per settings destination. Plain remember +
 * DisposableEffect (no SavedStateRegistry): navigate away saves, returning
 * restores. Survives recomposition and navigation; rotation resets to top.
 */
internal class SettingsScrollMemory {
    private val offsets = mutableMapOf<String, Int>()

    fun offsetFor(key: String): Int = offsets[key] ?: 0

    fun save(key: String, offset: Int) {
        offsets[key] = offset
    }
}

internal data class SettingsScrollSession(val key: String, val memory: SettingsScrollMemory)

internal val LocalSettingsScrollSession = compositionLocalOf<SettingsScrollSession?> { null }

/** True inside Rextone: rows, groups and sliders draw in the capture screen's compact style. */
internal val LocalCompactControls = compositionLocalOf { false }

/** Tag of the enclosing row or slider, so its ⓘ / −/+ / value children can derive `<tag>_info` etc. */
internal val LocalSettingsControlTag = compositionLocalOf<String?> { null }

/**
 * Automation tag for a control whose caller passed none: `settings_<kind>_<page>_<slug(name)>`, e.g.
 * `settings_row_Denoise_strength`. Explicit tags always win, so existing identifiers never change.
 */
@Composable
internal fun controlTag(kind: String, name: String, explicit: String? = null): String {
    if (explicit != null) return explicit
    val page = LocalSettingsScrollSession.current?.key?.substringAfter(':')
        ?.replace(Regex("[^A-Za-z0-9]+"), "_")?.trim('_').orEmpty().ifBlank { "page" }
    return "settings_${kind}_${page}_${SettingsTestTags.slug(name)}"
}

/**
 * Rawr 17U fork: tint and scroll into view the row a settings search result asked for ([LocalSettingsHighlight]),
 * then clear the request.
 */
@Composable
@OptIn(ExperimentalFoundationApi::class)
internal fun settingsHighlightModifier(title: String?): Modifier {
    val highlight = LocalSettingsHighlight.current
    val target = highlight?.title
    val on = title != null && target != null && target.equals(title, ignoreCase = true)
    val requester = remember { BringIntoViewRequester() }
    val color by animateColorAsState(
        if (on) MaterialTheme.colorScheme.primary.copy(alpha = .2f) else Color.Transparent,
        animationSpec = tween(durationMillis = 400)
    )
    LaunchedEffect(on) {
        if (on) {
            delay(150)
            requester.bringIntoView()
            delay(2600)
            if (highlight?.title.equals(title, ignoreCase = true)) highlight?.title = null
        }
    }
    return Modifier.bringIntoViewRequester(requester).background(color)
}

@Composable
internal fun SettingsPageContainer(
    modifier: Modifier = Modifier,
    testTag: String? = null,
    content: @Composable ColumnScope.() -> Unit
) {
    // Inside Rextone the page is part of a panel that scrolls itself.
    if (LocalCompactControls.current) {
        Column(
            modifier = modifier.fillMaxWidth().then(if (testTag != null) Modifier.testTag(testTag) else Modifier),
            verticalArrangement = Arrangement.spacedBy(SettingsSectionSpacing),
            content = content
        )
        return
    }
    val session = LocalSettingsScrollSession.current
    val scrollState =
        if (session != null) {
            remember(session.key) {
                androidx.compose.foundation.ScrollState(session.memory.offsetFor(session.key))
            }.also { state ->
                androidx.compose.runtime.DisposableEffect(session.key) {
                    onDispose { session.memory.save(session.key, state.value) }
                }
            }
        } else {
            androidx.compose.foundation.rememberScrollState()
        }
    Column(
        modifier =
            modifier
                .fillMaxWidth()
                .then(if (testTag != null) Modifier.testTag(testTag) else Modifier)
                .widthIn(max = SettingsContentWidth)
                .verticalScroll(scrollState)
                .padding(horizontal = 16.dp, vertical = 12.dp),
        verticalArrangement = Arrangement.spacedBy(SettingsSectionSpacing),
        content = content
    )
}

@Composable
internal fun SettingsGroup(
    title: String? = null,
    description: String? = null,
    content: @Composable ColumnScope.() -> Unit
) {
    if (LocalCompactControls.current) {
        Column(Modifier.fillMaxWidth().padding(bottom = 6.dp)) {
            if (title != null) {
                Row(
                    verticalAlignment = Alignment.CenterVertically,
                    modifier = Modifier.fillMaxWidth().then(settingsHighlightModifier(title)).padding(top = 10.dp, bottom = 2.dp)
                ) {
                    Text(
                        tr(title).uppercase(),
                        style = MaterialTheme.typography.labelSmall,
                        color = MaterialTheme.colorScheme.primary,
                        letterSpacing = 1.2.sp
                    )
                    if (description != null) SettingsInfoButton(title, description)
                }
            }
            Column(content = content)
        }
        return
    }
    Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
        if (title != null) {
            Row(
                verticalAlignment = Alignment.CenterVertically,
                modifier = Modifier.fillMaxWidth().then(settingsHighlightModifier(title)).padding(start = SettingsRowHorizontalPadding)
            ) {
                // Rawr 17U fork: section titles in the accent (the new layout's tone when it is on; Paulo, Dec 6); values grey
                Text(
                    tr(title).uppercase(),
                    style = MaterialTheme.typography.labelSmall,
                    color = com.rawr.camera.ui.CaptureColors.Accent,
                    fontWeight = FontWeight.SemiBold
                )
                if (description != null) SettingsInfoButton(title, description)
            }
        } else if (description != null) {
            Text(
                tr(description),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.padding(horizontal = SettingsRowHorizontalPadding)
            )
        }
        Surface(
            shape = SettingsCardShape,
            color = MaterialTheme.colorScheme.surfaceContainerLow,
            tonalElevation = 0.dp
        ) {
            Column(content = content)
        }
    }
}

/** Something drawn right after a row's title (the editor's "?"); the row it wraps picks it up. */
internal val LocalTitleSuffix = androidx.compose.runtime.compositionLocalOf<(@Composable () -> Unit)?> { null }

@Composable
internal fun SettingsRow(
    title: String,
    value: String? = null,
    supportingText: String? = null,
    enabled: Boolean = true,
    testTag: String? = null,
    onClick: (() -> Unit)? = null,
    leadingIcon: ImageVector? = null,
    trailing: @Composable (() -> Unit)? = null
) {
    val tag = controlTag("row", title, testTag)
    val compact = LocalCompactControls.current
    CompositionLocalProvider(LocalSettingsControlTag provides tag) {
    Row(
        modifier =
            Modifier
                .fillMaxWidth()
                .then(settingsHighlightModifier(title))
                .testTag(tag)
                .then(if (onClick != null && enabled) Modifier.clickable(onClick = onClick) else Modifier)
                .heightIn(min = if (compact) 40.dp else SettingsRowMinHeight)
                .padding(
                    horizontal = if (compact) 0.dp else SettingsRowHorizontalPadding,
                    vertical = if (compact) 4.dp else SettingsRowVerticalPadding
                ),
        verticalAlignment = Alignment.CenterVertically
    ) {
        if (leadingIcon != null) {
            Icon(
                imageVector = leadingIcon,
                contentDescription = null,
                // Rawr 17U fork: the icons in the accent (the new layout's tone when it is on); the text stays neutral.
                tint = com.rawr.camera.ui.CaptureColors.Accent,
                modifier = Modifier.padding(end = SettingsRowHorizontalPadding)
            )
        }
        Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(1.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text(
                    tr(title).let { if (compact) it.uppercase() else it },
                    style = if (compact) MaterialTheme.typography.labelMedium else MaterialTheme.typography.bodyMedium,
                    color =
                        if (enabled) {
                            MaterialTheme.colorScheme.onSurface
                        } else {
                            MaterialTheme.colorScheme.onSurface.copy(
                                alpha = .38f
                            )
                        },
                    modifier = Modifier.weight(1f, fill = false)
                )
                if (supportingText != null) SettingsInfoButton(title, supportingText)
                LocalTitleSuffix.current?.invoke()
            }
            if (value != null) {
                Text(
                    tr(value).let { if (compact) it.uppercase() else it },
                    style = MaterialTheme.typography.labelMedium,
                    color =
                        if (enabled) {
                            MaterialTheme.colorScheme.onSurfaceVariant
                        } else {
                            MaterialTheme.colorScheme.onSurfaceVariant
                                .copy(
                                    alpha = .45f
                                )
                        },
                    maxLines = 2,
                    overflow = TextOverflow.Ellipsis
                )
            }
        }
        if (trailing != null) {
            Spacer(Modifier.width(8.dp))
            trailing()
        } else if (onClick != null) {
            Spacer(Modifier.width(12.dp))
            Icon(
                Icons.Rounded.ChevronRight,
                contentDescription = null,
                tint = MaterialTheme.colorScheme.onSurfaceVariant.copy(alpha = if (enabled) .65f else .3f)
            )
        }
    }
    }
}

@Composable
internal fun SettingsSelectionRow(
    title: String,
    selected: Boolean,
    supportingText: String? = null,
    enabled: Boolean = true,
    testTag: String? = null,
    onClick: () -> Unit
) {
    SettingsRow(
        title = title,
        supportingText = supportingText,
        enabled = enabled,
        testTag = testTag,
        onClick = onClick,
        trailing = {
            SelectedCheck(selected, enabled)
        }
    )
}

@Composable
internal fun SettingDivider() {
    if (LocalCompactControls.current) return
    HorizontalDivider(
        modifier = Modifier.padding(start = SettingsRowHorizontalPadding),
        color = MaterialTheme.colorScheme.outlineVariant.copy(alpha = .36f)
    )
}

@Composable
internal fun SettingsSwitchRow(
    title: String,
    checked: Boolean,
    value: String? = null,
    supportingText: String? = null,
    enabled: Boolean = true,
    testTag: String? = null,
    onCheckedChange: (Boolean) -> Unit
) {
    SettingsRow(
        title = title,
        value = value,
        supportingText = supportingText,
        enabled = enabled,
        testTag = testTag,
        onClick = { onCheckedChange(!checked) },
        trailing = {
            CompactSwitch(checked, onCheckedChange, enabled)
        }
    )
}

/** Typing a value whose text is not the slider position: [toText] shows the current one, [parse] gives the position or null. */
internal class SliderTextEntry(
    val prefix: String,
    val hint: String,
    val toText: (Float) -> String,
    val parse: (String) -> Float?
)

@Composable
internal fun NumericSliderRow(
    spec: NumericSettingSpec,
    value: Float,
    enabled: Boolean = true,
    onValueChange: (Float) -> Unit
) {
    StandaloneNumericSliderRow(
        identity = spec.parameter.name,
        label = spec.label,
        minimum = spec.minimum,
        maximum = spec.maximum,
        step = spec.step,
        decimals = spec.decimals,
        value = value,
        enabled = enabled,
        defaultValue = spec.defaultValue,
        valueFormatter = { formatNumericValue(spec, it) },
        dimDisabledText = false,
        onValueChange = onValueChange
    )
}

@Composable
@OptIn(ExperimentalFoundationApi::class, ExperimentalMaterial3Api::class)
internal fun StandaloneNumericSliderRow(
    identity: String,
    label: String,
    supportingText: String? = null,
    minimum: Float,
    maximum: Float,
    step: Float,
    decimals: Int,
    value: Float,
    enabled: Boolean = true,
    defaultValue: Float? = null,
    unit: String = "",
    valueFormatter: ((Float) -> String)? = null,
    dimDisabledText: Boolean = true,
    /** How to type a value when the number shown is not the slider's own position (e.g. a shutter 1/x); null = type the number. */
    textEntry: SliderTextEntry? = null,
    /** Explicit test tag; null derives one from the page and label. */
    testTag: String? = null,
    /** Colours the track runs through, left to right, instead of the plain fill (compact style only). */
    trackColors: List<Color>? = null,
    onValueChange: (Float) -> Unit
) {
    require(maximum > minimum && step > 0f)
    val stepCount = ((maximum - minimum) / step).roundToInt().coerceAtLeast(1)
    val haptics = LocalSettingsHaptics.current

    fun stepIndex(v: Float): Int = ((v.coerceIn(minimum, maximum) - minimum) / step).roundToInt()
    val currentStepIndex = stepIndex(value)
    // Compare on the step grid so float noise never reads as "changed".
    val modified = defaultValue != null && currentStepIndex != stepIndex(defaultValue)
    var entry by remember(identity) { mutableStateOf<String?>(null) }
    fun snapped(v: Float) = (minimum + stepIndex(v) * step).coerceIn(minimum, maximum)
    var lastHapticStep by remember(identity) { mutableIntStateOf(currentStepIndex) }
    LaunchedEffect(currentStepIndex) { lastHapticStep = currentStepIndex }
    val tag = controlTag("slider", label, testTag)
    val compact = LocalCompactControls.current

    CompositionLocalProvider(LocalSettingsControlTag provides tag) {
    Column(
        Modifier.fillMaxWidth()
            .then(settingsHighlightModifier(label))
            .testTag(tag)
            .padding(
                start = if (compact) 0.dp else SettingsSliderHorizontalPadding,
                end = if (compact) 0.dp else SettingsSliderHorizontalPadding,
                top = if (compact) 3.dp else SettingsSliderVerticalPadding,
                // The 20dp thumb sits centred in the 32dp track, so 6dp here
                // reads as the same 12dp gap as above the label.
                bottom = if (compact) 0.dp else SettingsSliderVerticalPadding - 6.dp
            )
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Row(Modifier.weight(1f), verticalAlignment = Alignment.CenterVertically) {
                Text(
                    tr(label).let { if (compact) it.uppercase() else it },
                    style = if (compact) MaterialTheme.typography.labelMedium else MaterialTheme.typography.bodyMedium,
                    color =
                        if (enabled || !dimDisabledText) {
                            MaterialTheme.colorScheme.onSurface
                        } else {
                            MaterialTheme.colorScheme.onSurface.copy(
                                alpha = .38f
                            )
                        },
                    modifier =
                        Modifier.weight(1f, fill = false).testTag("${tag}_label").combinedClickable(
                            enabled = enabled && defaultValue != null,
                            onClick = {},
                            onDoubleClick = { defaultValue?.let(onValueChange) }
                        )
                )
                if (supportingText != null) SettingsInfoButton(label, supportingText)
                LocalTitleSuffix.current?.invoke()
            }
            Spacer(Modifier.width(12.dp))
            if (modified && !compact) {
                Box(
                    Modifier.padding(end = 6.dp).size(6.dp)
                        .background(MaterialTheme.colorScheme.primary.copy(alpha = if (enabled) 1f else .38f), CircleShape)
                )
            }
            Text(
                tr(valueFormatter?.invoke(value)
                    ?: (
                        (
                            if (decimals ==
                                0
                            ) {
                                value.roundToInt().toString()
                            } else {
                                String.format(Locale.US, "%.${decimals}f", value)
                            }
                            ) +
                            unit
                        )),
                style = MaterialTheme.typography.labelMedium,
                fontWeight = if (modified) FontWeight.SemiBold else null,
                // Rawr 17U fork: a double tap on the value resets it too; a tap still opens the entry.
                modifier = Modifier
                    .testTag("${tag}_value")
                    .combinedClickable(
                        enabled = enabled,
                        onClickLabel = "Enter $label",
                        onDoubleClick = if (defaultValue != null) { { onValueChange(defaultValue) } } else null
                    ) {
                        entry = textEntry?.toText?.invoke(value)
                            ?: if (decimals == 0) value.roundToInt().toString()
                            else String.format(Locale.US, "%.${decimals}f", value)
                    },
                color =
                    if (!enabled && dimDisabledText) {
                        MaterialTheme.colorScheme.onSurfaceVariant.copy(alpha = .45f)
                    } else if (modified || defaultValue == null) {
                        MaterialTheme.colorScheme.primary
                    } else {
                        MaterialTheme.colorScheme.onSurfaceVariant
                    }
            )
        }
        Row(verticalAlignment = Alignment.CenterVertically) {
            SettingsSliderTrack(
                label = label,
                value = value,
                minimum = minimum,
                maximum = maximum,
                defaultValue = defaultValue,
                enabled = enabled,
                trackColors = trackColors,
                modifier = Modifier.weight(1f).height(if (compact) 22.dp else 32.dp).testTag("${tag}_track")
            ) { candidate ->
                val nextStep = stepIndex(candidate)
                if (nextStep != lastHapticStep) {
                    haptics.sliderTick()
                    lastHapticStep = nextStep
                }
                onValueChange((minimum + nextStep * step).coerceIn(minimum, maximum))
            }
            SliderNudge("−", compact, enabled && currentStepIndex > 0, Modifier.testTag("${tag}_minus")) {
                haptics.sliderTick()
                onValueChange((minimum + (currentStepIndex - 1) * step).coerceIn(minimum, maximum))
            }
            SliderNudge("+", compact, enabled && currentStepIndex < stepCount, Modifier.testTag("${tag}_plus")) {
                haptics.sliderTick()
                onValueChange((minimum + (currentStepIndex + 1) * step).coerceIn(minimum, maximum))
            }
        }
    }
    }
    entry?.let { text ->
        val parsed = textEntry?.parse?.invoke(text)
            ?: if (textEntry != null) null else text.replace(',', '.').toFloatOrNull()?.takeIf { it.isFinite() }
        AlertDialog(
            onDismissRequest = { entry = null },
            title = { Text(tr(label)) },
            text = {
                OutlinedTextField(
                    value = text,
                    onValueChange = { entry = it },
                    singleLine = true,
                    isError = text.isNotEmpty() && parsed == null,
                    prefix = textEntry?.prefix?.let { { Text(tr(it)) } },
                    supportingText = {
                        Text(tr(textEntry?.hint ?: (String.format(Locale.US, "%.${decimals}f – %.${decimals}f", minimum, maximum) + unit)))
                    },
                    keyboardOptions = KeyboardOptions(keyboardType = if (textEntry != null) KeyboardType.Number else KeyboardType.Decimal)
                )
            },
            confirmButton = {
                TextButton(
                    enabled = parsed != null,
                    onClick = { parsed?.let { onValueChange(snapped(it)) }; entry = null }
                ) { Text(tr("Set")) }
            },
            dismissButton = {
                if (defaultValue != null) {
                    TextButton(onClick = { onValueChange(defaultValue); entry = null }) { Text(tr("Reset")) }
                }
            }
        )
    }
}

/**
 * Single-Canvas slider (same drawing as the Renderer editor). Material's
 * Slider lays out thumb, track and tick children per row, which makes
 * slider-heavy pages stutter while scrolling.
 */
@Composable
private fun SettingsSliderTrack(
    label: String,
    value: Float,
    minimum: Float,
    maximum: Float,
    defaultValue: Float?,
    enabled: Boolean,
    modifier: Modifier,
    trackColors: List<Color>? = null,
    onValueChange: (Float) -> Unit
) {
    val latestChange by rememberUpdatedState(onValueChange)
    val compact = LocalCompactControls.current
    val active = MaterialTheme.colorScheme.primary.copy(alpha = if (enabled) 1f else .38f)
    val inactive = MaterialTheme.colorScheme.onSurfaceVariant.copy(alpha = if (enabled) .3f else .15f)
    val defaultMark = MaterialTheme.colorScheme.onSurfaceVariant.copy(alpha = if (enabled) .6f else .25f)
    Canvas(
        modifier
            .semantics {
                contentDescription = label
                progressBarRangeInfo = ProgressBarRangeInfo(value.coerceIn(minimum, maximum), minimum..maximum)
                if (enabled) setProgress { latestChange(it); true } else disabled()
            }
            .pointerInput(enabled, minimum, maximum, defaultValue) {
                if (!enabled) return@pointerInput
                val inset = 2.dp.toPx()
                fun at(x: Float) =
                    minimum + ((x - inset) / (size.width - inset * 2).coerceAtLeast(1f)).coerceIn(0f, 1f) *
                        (maximum - minimum)
                // Rawr 17U fork (Paulo, Dec 10: a double tap reset only on the name, so it seemed not to work): a
                // double tap on the slider puts its default back too.
                val reset = defaultValue
                detectTapGestures(
                    onDoubleTap = if (reset != null) { _ -> latestChange(reset) } else null
                ) { latestChange(at(it.x)) }
            }
            .pointerInput(enabled, minimum, maximum) {
                if (!enabled) return@pointerInput
                val inset = 2.dp.toPx()
                fun at(x: Float) =
                    minimum + ((x - inset) / (size.width - inset * 2).coerceAtLeast(1f)).coerceIn(0f, 1f) *
                        (maximum - minimum)
                // Fine adjustment: while the finger is held away from the track (up or down), the same sideways travel
                // moves the value a quarter (past 48 dp) or a twentieth (past 120 dp) as far, as in a video scrubber.
                // Each change of speed rebases on the current value, so the thumb never jumps.
                var lastX = 0f
                var current = 0f
                fun speed(y: Float): Float {
                    val away = kotlin.math.abs(y - size.height / 2f) / density
                    return if (away > 120f) 0.05f else if (away > 48f) 0.25f else 1f
                }
                detectHorizontalDragGestures(onDragStart = {
                    lastX = it.x
                    current = at(it.x)
                    latestChange(current)
                }) { change, _ ->
                    change.consume()
                    val span = (size.width - inset * 2).coerceAtLeast(1f)
                    current = (current + (change.position.x - lastX) / span * (maximum - minimum) * speed(change.position.y))
                        .coerceIn(minimum, maximum)
                    lastX = change.position.x
                    latestChange(current)
                }
            }
    ) {
        val inset = 2.dp.toPx()
        val y = size.height / 2
        val x = inset + ((value - minimum) / (maximum - minimum)).coerceIn(0f, 1f) * (size.width - inset * 2)
        val compactTrack = compact
        val stroke = if (compactTrack) 2.dp.toPx() else 4.dp.toPx()
        val colours = trackColors?.takeIf { compactTrack && it.size >= 2 }
        if (colours != null) {
            val track = androidx.compose.ui.graphics.Brush.horizontalGradient(colours, startX = inset, endX = size.width - inset)
            drawLine(track, Offset(inset, y), Offset(size.width - inset, y), 4.dp.toPx(), StrokeCap.Round, alpha = if (enabled) 1f else .4f)
        } else {
            drawLine(inactive, Offset(inset, y), Offset(size.width - inset, y), stroke, StrokeCap.Round)
            drawLine(active, Offset(inset, y), Offset(x, y), stroke, StrokeCap.Round)
        }
        if (defaultValue != null) {
            val dx = inset + ((defaultValue - minimum) / (maximum - minimum)).coerceIn(0f, 1f) * (size.width - inset * 2)
            drawLine(defaultMark, Offset(dx, y - 7.dp.toPx()), Offset(dx, y + 7.dp.toPx()), 1.5.dp.toPx())
        }
        if (colours != null) {
            drawCircle(Color.Black.copy(alpha = .55f), 7.5.dp.toPx(), Offset(x, y))
            drawCircle(Color.White, 6.dp.toPx(), Offset(x, y))
        } else if (compactTrack) {
            drawCircle(active, 5.dp.toPx(), Offset(x, y))
        } else drawRoundRect(
            active,
            topLeft = Offset(x - 2.dp.toPx(), y - 10.dp.toPx()),
            size = Size(4.dp.toPx(), 20.dp.toPx()),
            cornerRadius = CornerRadius(2.dp.toPx())
        )
    }
}

/** One-step fine adjustment beside a slider. */
@Composable
private fun SliderNudge(symbol: String, compact: Boolean, enabled: Boolean, tag: Modifier, onClick: () -> Unit) {
    TextButton(
        onClick = onClick,
        enabled = enabled,
        contentPadding = PaddingValues(0.dp),
        modifier = tag.size(if (compact) 26.dp else 36.dp, if (compact) 22.dp else 32.dp)
    ) {
        Text(tr(symbol), style = MaterialTheme.typography.titleSmall)
    }
}

/** Switch at 75% so it sits inside a compact row; the row keeps the touch target. */
@Composable
internal fun CompactSwitch(checked: Boolean, onCheckedChange: ((Boolean) -> Unit)?, enabled: Boolean = true) {
    CompositionLocalProvider(LocalMinimumInteractiveComponentSize provides Dp.Unspecified) {
        Box(Modifier.size(40.dp, 24.dp), contentAlignment = Alignment.Center) {
            Switch(
                checked = checked,
                onCheckedChange = onCheckedChange,
                enabled = enabled,
                modifier = Modifier
                    .then(LocalSettingsControlTag.current?.let { Modifier.testTag("${it}_switch") } ?: Modifier)
                    .scale(.75f)
            )
        }
    }
}

/** Single-choice marker: a check on the selected row, nothing elsewhere. */
@Composable
internal fun SelectedCheck(selected: Boolean, enabled: Boolean = true) {
    Box(Modifier.size(24.dp), contentAlignment = Alignment.Center) {
        if (selected) {
            Icon(
                Icons.Rounded.Check,
                contentDescription = "Selected",
                tint = MaterialTheme.colorScheme.primary.copy(alpha = if (enabled) 1f else .38f),
                modifier = Modifier.size(20.dp)
            )
        }
    }
}

/** Small ⓘ that shows a row's help text in a dialog instead of inline. */
@Composable
internal fun SettingsInfoButton(title: String, text: String) {
    var open by remember { mutableStateOf(false) }
    val tag = LocalSettingsControlTag.current ?: controlTag("row", title)
    Text(
        "ⓘ",
        style = MaterialTheme.typography.labelLarge,
        color = MaterialTheme.colorScheme.onSurfaceVariant.copy(alpha = .7f),
        modifier = Modifier
            .testTag("${tag}_info")
            .clickable(onClickLabel = "About $title") { open = true }
            .padding(horizontal = 6.dp, vertical = 2.dp)
    )
    if (open) {
        AlertDialog(
            onDismissRequest = { open = false },
            title = { Text(tr(title)) },
            text = { Text(tr(text)) },
            confirmButton = { TextButton(onClick = { open = false }) { Text(tr("OK")) } }
        )
    }
}

internal fun numericStepIndex(spec: NumericSettingSpec, value: Float): Int =
    ((value.coerceIn(spec.minimum, spec.maximum) - spec.minimum) / spec.step).roundToInt()

internal fun formatNumericValue(spec: NumericSettingSpec, value: Float): String {
    val number =
        if (spec.decimals == 0) {
            value.roundToInt().toString()
        } else {
            String.format(Locale.US, "%.${spec.decimals}f", value)
        }
    val prefix = if (spec.minimum < 0f && value > 0f) "+" else ""
    return prefix + number + spec.unit
}

@Composable
internal fun <T> CompactChoiceRow(values: List<T>, selected: T, label: (T) -> String, onSelected: (T) -> Unit) {
    CompactSegments(
        labels = values.map(label),
        isSelected = { values[it] == selected },
        onClick = { onSelected(values[it]) }
    )
}

/**
 * 28dp joined segment bar in the Renderer's boxed style: thin outline,
 * tinted fill + accent text on selected segments. Stands in for Material
 * segmented buttons, chips and button rows, which run 36-40dp tall.
 */
@Composable
internal fun CompactSegments(
    labels: List<String>,
    isSelected: (Int) -> Boolean,
    onClick: (Int) -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true
) {
    val shape = RoundedCornerShape(6.dp)
    val outline = MaterialTheme.colorScheme.outlineVariant
    // Segment bars have no title of their own, so the group is identified by its labels.
    val tag = controlTag("seg", labels.joinToString("_"))
    Row(
        modifier
            .testTag(tag)
            .fillMaxWidth()
            .padding(horizontal = SettingsSliderHorizontalPadding, vertical = SettingsSliderVerticalPadding)
            .height(28.dp)
            .clip(shape)
            .border(1.dp, outline, shape)
    ) {
        labels.forEachIndexed { index, text ->
            if (index > 0) Box(Modifier.width(1.dp).fillMaxHeight().background(outline))
            CompactSegmentCell(text, isSelected(index), enabled, Modifier.weight(1f).testTag("${tag}_${SettingsTestTags.slug(text)}")) { onClick(index) }
        }
    }
}

/** Standalone 28dp pill for wrapped chip groups (film stocks, presets). */
@Composable
internal fun CompactPill(text: String, selected: Boolean, modifier: Modifier = Modifier, onClick: () -> Unit) {
    val shape = RoundedCornerShape(6.dp)
    CompactSegmentCell(
        text,
        selected,
        true,
        modifier
            .testTag(controlTag("pill", text))
            .height(28.dp)
            .clip(shape)
            .border(
                1.dp,
                if (selected) MaterialTheme.colorScheme.primary.copy(alpha = .6f) else MaterialTheme.colorScheme.outlineVariant,
                shape
            ),
        horizontalPadding = 10.dp,
        onClick = onClick
    )
}

@Composable
private fun CompactSegmentCell(
    text: String,
    selected: Boolean,
    enabled: Boolean,
    modifier: Modifier,
    horizontalPadding: Dp = 4.dp,
    onClick: () -> Unit
) {
    val primary = MaterialTheme.colorScheme.primary
    Box(
        modifier
            .fillMaxHeight()
            .background(if (selected) primary.copy(alpha = .16f) else androidx.compose.ui.graphics.Color.Transparent)
            .selectable(selected = selected, enabled = enabled, role = Role.Tab, onClick = onClick)
            .padding(horizontal = horizontalPadding),
        contentAlignment = Alignment.Center
    ) {
        Text(
            tr(text),
            style = MaterialTheme.typography.labelMedium,
            fontWeight = if (selected) FontWeight.SemiBold else null,
            color = when {
                !enabled -> MaterialTheme.colorScheme.onSurface.copy(alpha = .38f)
                selected -> primary
                else -> MaterialTheme.colorScheme.onSurfaceVariant
            },
            maxLines = 1,
            overflow = TextOverflow.Ellipsis
        )
    }
}

@Composable
internal fun ToggleSubmenuRow(
    title: String,
    checked: Boolean,
    supportingText: String? = null,
    value: String? = null,
    enabled: Boolean = true,
    testTag: String? = null,
    onOpen: () -> Unit,
    onCheckedChange: (Boolean) -> Unit
) {
    // Android Wireless-debugging pattern: row tap navigates, switch tap toggles.
    // Switch consumes its own gesture so the row navigation does not fire.
    // Rawr 17U fork (iG0Lka_ru on Telegram, Dec 10: nothing showed that Multiframe opens more settings): a divider
    // between the name, which opens the page, and the switch, as Android's own settings mark these rows.
    SettingsRow(
        title = title,
        value = value,
        supportingText = supportingText,
        enabled = enabled,
        testTag = testTag,
        onClick = onOpen,
        trailing = {
            Box(
                Modifier.padding(end = 12.dp).width(1.dp).height(28.dp)
                    .background(MaterialTheme.colorScheme.onSurfaceVariant.copy(alpha = if (enabled) .35f else .15f))
            )
            CompactSwitch(checked, onCheckedChange, enabled)
        }
    )
}

@Composable
internal fun CapabilityUnavailableText(feature: String) {
    Text(
        "${tr(feature)}: ${tr("not on this camera (setting kept)")}",
        style = MaterialTheme.typography.bodySmall,
        color = MaterialTheme.colorScheme.onSurfaceVariant,
        modifier = Modifier.padding(horizontal = SettingsRowHorizontalPadding, vertical = SettingsSliderVerticalPadding)
    )
}

/**
 * MD3 multi-select segmented on/off toggle for one processing stage.
 * Photo and Video check independently: either, both, or neither can be on.
 * Strength sliders live in separate Photo/Video groups below; each group is
 * enabled only while its segment is checked.
 */
@Composable
internal fun PhotoVideoTargetSelector(
    photoOn: Boolean,
    videoOn: Boolean,
    onPhotoChange: (Boolean) -> Unit,
    onVideoChange: (Boolean) -> Unit,
    modifier: Modifier = Modifier
) {
    CompactSegments(
        labels = listOf(if (photoOn) "✓ Photo" else "Photo", if (videoOn) "✓ Video" else "Video"),
        isSelected = { if (it == 0) photoOn else videoOn },
        onClick = { if (it == 0) onPhotoChange(!photoOn) else onVideoChange(!videoOn) },
        modifier = modifier
    )
}

/** One-line summary of a Photo/Video enable pair for hub rows. */
internal fun photoVideoSummary(photoOn: Boolean, videoOn: Boolean): String = when {
    photoOn && videoOn -> "Photo + Video"
    photoOn -> "Photo only"
    videoOn -> "Video only"
    else -> "Off"
}

/**
 * MD3 single-choice segmented row for tiny discrete lists (2-4 short
 * options, inline). Replaces radio rows where the options fit side by side.
 */
@Composable
internal fun SegmentedOptionRow(
    options: List<String>,
    selected: Int,
    onSelect: (Int) -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true
) {
    CompactSegments(options, { it == selected }, onSelect, modifier, enabled)
}

/**
 * One-line choice: title left, current value + ⌄ right; tap opens a menu.
 * [optionText] puts a one-line explanation under each menu option.
 */
@Composable
internal fun <T> DropdownChoiceRow(
    title: String,
    selected: T,
    values: List<T>,
    label: (T) -> String,
    enabled: Boolean = true,
    supportingText: String? = null,
    optionText: ((T) -> String?)? = null,
    testTag: String? = null,
    onSelect: (T) -> Unit
) {
    var expanded by remember { mutableStateOf(false) }
    SettingsRow(
        title,
        supportingText = supportingText,
        enabled = enabled,
        testTag = testTag,
        onClick = { expanded = true },
        trailing = {
            // Menu anchors to the value, so it opens under the arrow at the row's end.
            Box {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    // Rawr 17U fork: capped, so a long (translated) value never squeezes the row title to a column.
                    Text(
                        tr(label(selected)).let { if (LocalCompactControls.current) it.uppercase() else it },
                        style = MaterialTheme.typography.labelMedium,
                        color = MaterialTheme.colorScheme.onSurfaceVariant.copy(alpha = if (enabled) 1f else .45f),
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                        modifier = Modifier.widthIn(max = 150.dp)
                    )
                    Icon(
                        Icons.Rounded.ArrowDropDown,
                        contentDescription = null,
                        tint = MaterialTheme.colorScheme.onSurfaceVariant.copy(alpha = if (enabled) .8f else .3f)
                    )
                }
                DropdownMenu(expanded = expanded && enabled, onDismissRequest = { expanded = false }) {
                    values.forEach { value ->
                        val isSelected = value == selected
                        val detail = optionText?.invoke(value)
                        DropdownMenuItem(
                            text = {
                                Column(Modifier.widthIn(max = 280.dp)) {
                                    Text(
                                        tr(label(value)),
                                        style = MaterialTheme.typography.bodyMedium,
                                        color =
                                            if (isSelected) {
                                                MaterialTheme.colorScheme.primary
                                            } else {
                                                MaterialTheme.colorScheme.onSurface
                                            }
                                    )
                                    if (detail != null) {
                                        Text(
                                            tr(detail),
                                            style = MaterialTheme.typography.bodySmall,
                                            color = MaterialTheme.colorScheme.onSurfaceVariant
                                        )
                                    }
                                }
                            },
                            trailingIcon = { SelectedCheck(isSelected) },
                            onClick = {
                                onSelect(value)
                                expanded = false
                            }
                        )
                    }
                }
            }
        }
    )
}
