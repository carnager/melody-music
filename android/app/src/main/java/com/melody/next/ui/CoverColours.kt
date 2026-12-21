package com.melody.next.ui

import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.core.tween
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.asAndroidBitmap
import androidx.compose.ui.graphics.toArgb
import androidx.core.graphics.ColorUtils
import androidx.palette.graphics.Palette
import com.melody.next.CoverKey
import com.melody.next.MelodyApp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

/** Now playing's colours, taken from the cover: a dark ground and a light accent. */
data class CoverColours(
    val ground: Color,
    val text: Color,
    val soft: Color,
    val muted: Color,
    val accent: Color,
)

private val cache = HashMap<String, CoverColours>()

private val recordColours = CoverColours(
    ground = Color(0xFF201F1D),
    text = Color(0xFFF3EBDA),
    soft = Color(0xFFCFC6B5),
    muted = Color(0x99F3EBDA),
    accent = Color(0xFFF47B42),
)

/**
 * The cover's colours, worked out off the main thread: its darkest usable
 * tone, darkened further, as the ground, and its lightest muted tone as the
 * accent. Until they are known, and for an album with no cover, the theme's.
 */
@Composable
fun coverColours(key: CoverKey?, covers: com.melody.next.Covers = MelodyApp.instance.covers): CoverColours =
    coverColours(key?.identity) { key?.let { covers.load(it, 128) } }

/** The same, for a cover however it is had: `identity` names it, `load` fetches it. */
@Composable
fun coverColours(identity: String?, load: suspend () -> androidx.compose.ui.graphics.ImageBitmap?): CoverColours {
    // No cover (yet): the record itself -- warm black, cream, the label's orange.
    var colours by remember(identity) { mutableStateOf(synchronized(cache) { cache[identity] }) }
    LaunchedEffect(identity) {
        if (identity == null || colours != null) return@LaunchedEffect
        val bitmap = load() ?: return@LaunchedEffect
        val made = withContext(Dispatchers.Default) { fromPalette(Palette.from(bitmap.asAndroidBitmap()).generate()) } ?: return@LaunchedEffect
        synchronized(cache) { cache[identity] = made }
        colours = made
    }
    val palette = colours ?: recordColours
    val ground by animateColorAsState(palette.ground, tween(320), label = "Cover background")
    val accent by animateColorAsState(palette.accent, tween(320), label = "Cover accent")
    return palette.copy(ground = ground, accent = accent)
}

private fun fromPalette(palette: Palette): CoverColours? {
    val base = palette.darkMutedSwatch ?: palette.mutedSwatch ?: palette.darkVibrantSwatch ?: palette.dominantSwatch ?: return null
    val light = palette.lightMutedSwatch ?: palette.lightVibrantSwatch ?: palette.vibrantSwatch ?: palette.mutedSwatch
    // Dark enough for white text whatever the cover: its hue, little light.
    val hsl = FloatArray(3).also { ColorUtils.colorToHSL(base.rgb, it) }
    hsl[1] = hsl[1].coerceAtMost(0.35f)
    hsl[2] = 0.13f
    val ground = Color(ColorUtils.HSLToColor(hsl))
    val accentHsl = FloatArray(3).also { ColorUtils.colorToHSL(light?.rgb ?: base.rgb, it) }
    accentHsl[1] = accentHsl[1].coerceIn(0.2f, 0.55f)
    accentHsl[2] = accentHsl[2].coerceIn(0.66f, 0.78f)
    val accent = Color(ColorUtils.HSLToColor(accentHsl))
    val text = Color(0xFFEEF0EC)
    return CoverColours(
        ground = ground,
        text = text,
        soft = Color(ColorUtils.blendARGB(text.toArgb(), accent.toArgb(), 0.35f)).copy(alpha = 0.85f),
        muted = text.copy(alpha = 0.5f),
        accent = accent,
    )
}
