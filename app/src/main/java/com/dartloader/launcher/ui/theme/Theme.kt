package com.dartloader.launcher.ui.theme

import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Typography
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.sp

val ObsidianBg = Color(0xFF0E1117)
val SurfaceCard = Color(0xFF151B24)
val SurfaceElevated = Color(0xFF1C2431)
val BorderSubtle = Color(0xFF263142)

val AmberPrimary = Color(0xFFF59E0B)
val AmberPressed = Color(0xFFD97706)
val AmberSoft = Color(0xFFFDE68A)
val OnAmber = Color(0xFF1A1202)

val CyanAccent = Color(0xFF38BDF8)
val EmeraldOk = Color(0xFF10B981)
val CoralErr = Color(0xFFF87171)

val TextPrimary = Color(0xFFF1F5F9)
val TextSecondary = Color(0xFF94A3B8)
val TextMuted = Color(0xFF64748B)

private val DartColorScheme = darkColorScheme(
    primary = AmberPrimary,
    onPrimary = OnAmber,
    primaryContainer = Color(0xFF3B2806),
    onPrimaryContainer = AmberSoft,
    secondary = CyanAccent,
    onSecondary = Color(0xFF041D2A),
    secondaryContainer = Color(0xFF0C2D3F),
    onSecondaryContainer = Color(0xFFBAE6FD),
    tertiary = EmeraldOk,
    onTertiary = Color(0xFF032318),
    background = ObsidianBg,
    onBackground = TextPrimary,
    surface = SurfaceCard,
    onSurface = TextPrimary,
    surfaceVariant = SurfaceElevated,
    onSurfaceVariant = TextSecondary,
    outline = BorderSubtle,
    error = CoralErr,
    onError = Color(0xFF2B0909)
)

private val DartTypography = Typography(
    headlineLarge = TextStyle(fontWeight = FontWeight.Bold, fontSize = 28.sp, letterSpacing = (-0.5).sp, color = TextPrimary),
    headlineMedium = TextStyle(fontWeight = FontWeight.Bold, fontSize = 22.sp, letterSpacing = (-0.3).sp, color = TextPrimary),
    titleLarge = TextStyle(fontWeight = FontWeight.SemiBold, fontSize = 18.sp, color = TextPrimary),
    titleMedium = TextStyle(fontWeight = FontWeight.SemiBold, fontSize = 15.sp, color = TextPrimary),
    bodyLarge = TextStyle(fontWeight = FontWeight.Normal, fontSize = 15.sp, lineHeight = 22.sp, color = TextPrimary),
    bodyMedium = TextStyle(fontWeight = FontWeight.Normal, fontSize = 13.sp, lineHeight = 19.sp, color = TextSecondary),
    labelLarge = TextStyle(fontWeight = FontWeight.SemiBold, fontSize = 13.sp, letterSpacing = 0.2.sp),
    labelMedium = TextStyle(fontWeight = FontWeight.Medium, fontSize = 11.sp, letterSpacing = 0.3.sp),
    labelSmall = TextStyle(fontFamily = FontFamily.Monospace, fontSize = 11.sp, color = TextSecondary)
)

@Composable
fun DartLoaderTheme(content: @Composable () -> Unit) {
    MaterialTheme(
        colorScheme = DartColorScheme,
        typography = DartTypography,
        content = content
    )
}
