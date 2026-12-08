package com.melody.next.ui

import android.os.Build
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Typography
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.dynamicDarkColorScheme
import androidx.compose.material3.dynamicLightColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.ExperimentalTextApi
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.Font
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontVariation
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.em
import androidx.compose.ui.unit.sp
import com.melody.next.R
import com.melody.next.Settings

/**
 * The few colours the screens use by name, beyond Material's roles: the
 * quiet text tones and the hairlines between rows.
 */
data class Tones(
    val secondary: Color,
    val muted: Color,
    val faint: Color,
    val hairline: Color,
    val raised: Color,
)

val LocalTones = staticCompositionLocalOf {
    Tones(Color(0xFFA9A194), Color(0xFF7A746A), Color(0xFF4E4A44), Color(0xFF2A2825), Color(0xFF242320))
}

// Melody's colours are its icon's: a black record with an orange label, on
// cream sleeve paper. The dark theme is the record -- warm black, cream
// text; the light one the sleeve -- cream, record-black text. Both have
// the label's orange as their one accent, for what plays and what to press.
private val record = darkColorScheme(
    primary = Color(0xFFF47B42),
    onPrimary = Color(0xFF201F1D),
    primaryContainer = Color(0xFF4A2616),
    onPrimaryContainer = Color(0xFFFFDCCB),
    secondary = Color(0xFFA9A194),
    onSecondary = Color(0xFF171614),
    secondaryContainer = Color(0xFF2A2825),
    onSecondaryContainer = Color(0xFFF3EBDA),
    background = Color(0xFF171614),
    onBackground = Color(0xFFF3EBDA),
    surface = Color(0xFF171614),
    onSurface = Color(0xFFF3EBDA),
    surfaceVariant = Color(0xFF2A2825),
    onSurfaceVariant = Color(0xFFA9A194),
    surfaceContainerLowest = Color(0xFF110F0E),
    surfaceContainerLow = Color(0xFF1C1B19),
    surfaceContainer = Color(0xFF201F1D),
    surfaceContainerHigh = Color(0xFF2A2825),
    surfaceContainerHighest = Color(0xFF33312E),
    outline = Color(0xFF4A4741),
    outlineVariant = Color(0xFF2A2825),
    error = Color(0xFFF2B8B5),
    errorContainer = Color(0xFF5B2A2A),
    onErrorContainer = Color(0xFFF3D6D2),
)
private val recordTones = Tones(Color(0xFFA9A194), Color(0xFF7A746A), Color(0xFF4E4A44), Color(0xFF2A2825), Color(0xFF242320))

private val sleeve = lightColorScheme(
    primary = Color(0xFFC4460C),
    onPrimary = Color(0xFFFFF8F0),
    primaryContainer = Color(0xFFFBDCC9),
    onPrimaryContainer = Color(0xFF4A1A04),
    secondary = Color(0xFF5F5A51),
    secondaryContainer = Color(0xFFEDE3CF),
    onSecondaryContainer = Color(0xFF201F1D),
    background = Color(0xFFF8F2E6),
    onBackground = Color(0xFF201F1D),
    surface = Color(0xFFF8F2E6),
    onSurface = Color(0xFF201F1D),
    surfaceVariant = Color(0xFFEDE3CF),
    onSurfaceVariant = Color(0xFF5F5A51),
    surfaceContainerLowest = Color(0xFFFFFCF6),
    surfaceContainerLow = Color(0xFFF3ECDE),
    surfaceContainer = Color(0xFFEEE6D6),
    surfaceContainerHigh = Color(0xFFE8DFCC),
    surfaceContainerHighest = Color(0xFFE1D7C2),
    outline = Color(0xFFCDC2AC),
    outlineVariant = Color(0xFFE6DCC8),
    errorContainer = Color(0xFFF6D9D6),
    onErrorContainer = Color(0xFF5B1A16),
)
private val sleeveTones = Tones(Color(0xFF5F5A51), Color(0xFF8C8475), Color(0xFFB9AF9C), Color(0xFFE6DCC8), Color(0xFFEEE6D6))

@OptIn(ExperimentalTextApi::class)
private fun manrope(weight: Int) = Font(
    R.font.manrope,
    weight = FontWeight(weight),
    variationSettings = FontVariation.Settings(FontVariation.weight(weight)),
)

val Manrope = FontFamily(manrope(400), manrope(500), manrope(600), manrope(700), manrope(800))

private fun style(size: Int, weight: Int, tracking: Double = 0.0, line: Int = 0) = TextStyle(
    fontFamily = Manrope,
    fontWeight = FontWeight(weight),
    fontSize = size.sp,
    letterSpacing = tracking.em,
    lineHeight = if (line > 0) line.sp else (size * 1.3).sp,
)

private val type = Typography(
    displaySmall = style(28, 800, -0.02),
    headlineMedium = style(28, 800, -0.02, 34),
    headlineSmall = style(24, 800, -0.02, 30),
    titleLarge = style(20, 800, -0.01),
    titleMedium = style(16, 700),
    titleSmall = style(15, 700),
    bodyLarge = style(16, 600),
    bodyMedium = style(15, 600),
    bodySmall = style(13, 500),
    labelLarge = style(15, 700),
    labelMedium = style(13, 600),
    labelSmall = style(12, 700, 0.06),
)

@Composable
fun MelodyTheme(settings: Settings, content: @Composable () -> Unit) {
    val dark = when (settings.theme) {
        "dark" -> true
        "light" -> false
        else -> isSystemInDarkTheme()
    }
    val context = LocalContext.current
    val scheme = when {
        settings.dynamicColor && Build.VERSION.SDK_INT >= Build.VERSION_CODES.S ->
            if (dark) dynamicDarkColorScheme(context) else dynamicLightColorScheme(context)
        dark -> record
        else -> sleeve
    }
    CompositionLocalProvider(LocalTones provides if (dark) recordTones else sleeveTones) {
        MaterialTheme(colorScheme = scheme, typography = type, content = content)
    }
}
