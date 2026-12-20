package com.dartloader.launcher.ui.screens

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Build
import androidx.compose.material.icons.rounded.PlayArrow
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material.icons.rounded.Shield
import androidx.compose.material.icons.rounded.Warning
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.dartloader.launcher.ui.LauncherUiState
import com.dartloader.launcher.ui.components.DartCard
import com.dartloader.launcher.ui.components.MetricTile
import com.dartloader.launcher.ui.components.StatusPill
import com.dartloader.launcher.ui.theme.AmberPrimary
import com.dartloader.launcher.ui.theme.AmberSoft
import com.dartloader.launcher.ui.theme.CoralErr
import com.dartloader.launcher.ui.theme.CyanAccent
import com.dartloader.launcher.ui.theme.EmeraldOk
import com.dartloader.launcher.ui.theme.OnAmber
import com.dartloader.launcher.ui.theme.SurfaceElevated
import com.dartloader.launcher.ui.theme.TextSecondary

@Composable
fun HomeScreen(
    state: LauncherUiState,
    onLaunch: () -> Unit,
    onLaunchSafeMode: () -> Unit,
    onPrecompile: () -> Unit,
    onOpenMods: () -> Unit,
    onOpenLogs: () -> Unit,
    onDismissCrash: () -> Unit,
    onRefresh: () -> Unit
) {
    LazyColumn(
        modifier = Modifier.fillMaxSize(),
        contentPadding = PaddingValues(16.dp),
        verticalArrangement = Arrangement.spacedBy(14.dp)
    ) {
        item {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically
            ) {
                Column {
                    Text("DartLoader", style = MaterialTheme.typography.headlineLarge)
                    Text(
                        "Native MelonLoader host for Bloons TD 6",
                        style = MaterialTheme.typography.bodyMedium
                    )
                }
                IconButton(onClick = onRefresh) {
                    Icon(Icons.Rounded.Refresh, contentDescription = "Refresh", tint = TextSecondary)
                }
            }
        }

        if (state.previousCrashDetected) {
            item {
                DartCard(
                    containerColor = CoralErr.copy(alpha = 0.09f),
                    borderColor = CoralErr.copy(alpha = 0.45f)
                ) {
                    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        Icon(Icons.Rounded.Warning, contentDescription = null, tint = CoralErr)
                        Text("Game session ended unexpectedly", style = MaterialTheme.typography.titleMedium, color = CoralErr)
                    }
                    Text(
                        "Unity did not report a clean exit. Check Android Logcat for a native crash, or try Safe Mode (0 mods).",
                        style = MaterialTheme.typography.bodyMedium
                    )
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        OutlinedButton(onClick = onLaunchSafeMode) {
                            Text("Safe Mode")
                        }
                        TextButton(onClick = onOpenLogs) { Text("View Logs") }
                        TextButton(onClick = onDismissCrash) { Text("Dismiss") }
                    }
                }
            }
        }

        item {
            DartCard(containerColor = SurfaceElevated) {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Text(state.settings.variant.label, style = MaterialTheme.typography.titleMedium)
                    val detected = state.gameInfo != null
                    StatusPill(
                        text = if (detected) "Installed" else "Not found",
                        color = if (detected) EmeraldOk else CoralErr,
                        leadingDot = true
                    )
                }

                val game = state.gameInfo
                if (game != null) {
                    Text(
                        text = "${game.packageName} · v${game.versionName} (${game.versionCode})",
                        style = MaterialTheme.typography.labelSmall
                    )
                    Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                        StatusPill(text = "Host: ${state.hostAbi}", color = CyanAccent)
                        if (game.availableAbis.isNotEmpty()) {
                            StatusPill(
                                text = "APK: ${game.availableAbis.joinToString("/")}",
                                color = if (state.abiCompatible) EmeraldOk else CoralErr
                            )
                        }
                        game.metadataVersion?.let {
                            StatusPill(text = "IL2CPP v$it", color = AmberSoft)
                        }
                    }
                    if (!state.abiCompatible) {
                        Text(
                            "ABI mismatch: this launcher runs as ${state.hostAbi}, while the installed BTD6 provides ${game.availableAbis.joinToString(", ")}.",
                            style = MaterialTheme.typography.bodyMedium,
                            color = CoralErr
                        )
                    }
                } else {
                    Text(
                        "Could not find ${state.settings.activePackageName.ifBlank { "a target package" }}. " +
                            "Install unmodified Bloons TD 6 from Google Play or choose a variant in Settings.",
                        style = MaterialTheme.typography.bodyMedium
                    )
                }

                Spacer(Modifier.height(4.dp))

                Button(
                    onClick = onLaunch,
                    enabled = game != null && state.abiCompatible && state.nativeLoaded && !state.isBusy,
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(54.dp),
                    shape = RoundedCornerShape(14.dp),
                    colors = ButtonDefaults.buttonColors(
                        containerColor = AmberPrimary,
                        contentColor = OnAmber
                    )
                ) {
                    Icon(Icons.Rounded.PlayArrow, contentDescription = null, modifier = Modifier.size(22.dp))
                    Spacer(Modifier.width(8.dp))
                    Text(
                        text = if (state.settings.safeMode) "Launch BTD6 (Safe Mode)" else "Launch Bloons TD 6",
                        fontSize = 16.sp,
                        fontWeight = FontWeight.Bold
                    )
                }

                Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    OutlinedButton(
                        onClick = onLaunchSafeMode,
                        enabled = game != null && state.abiCompatible && state.nativeLoaded,
                        modifier = Modifier.weight(1f),
                        shape = RoundedCornerShape(12.dp)
                    ) {
                        Icon(Icons.Rounded.Shield, contentDescription = null, modifier = Modifier.size(16.dp))
                        Spacer(Modifier.width(6.dp))
                        Text("Safe Mode")
                    }
                    OutlinedButton(
                        onClick = onPrecompile,
                        enabled = state.enabledModCount > 0 && !state.isBusy && state.nativeLoaded,
                        modifier = Modifier.weight(1f),
                        shape = RoundedCornerShape(12.dp)
                    ) {
                        Icon(Icons.Rounded.Build, contentDescription = null, modifier = Modifier.size(16.dp))
                        Spacer(Modifier.width(6.dp))
                        Text("Precompile")
                    }
                }
            }
        }

        item {
            Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                MetricTile(
                    label = "Enabled Mods",
                    value = "${state.enabledModCount}",
                    accent = AmberPrimary,
                    modifier = Modifier.weight(1f)
                )
                MetricTile(
                    label = "Total Installed",
                    value = "${state.mods.size}",
                    accent = CyanAccent,
                    modifier = Modifier.weight(1f)
                )
                val cached = state.mods.count { it.cachedArm64 || it.cachedArm32 }
                MetricTile(
                    label = "AOT Cached",
                    value = "$cached",
                    accent = EmeraldOk,
                    modifier = Modifier.weight(1f)
                )
            }
        }

        item {
            DartCard {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Text("Native Translation Engine", style = MaterialTheme.typography.titleMedium)
                    StatusPill(
                        text = if (state.nativeLoaded) "v${state.nativeVersion}" else "Unavailable",
                        color = if (state.nativeLoaded) EmeraldOk else CoralErr,
                        leadingDot = true
                    )
                }
                Text(
                    "Translates MelonLoader .NET CIL assemblies directly to native ARM64 (AArch64) and ARM32 (ARMv7-A + VFPv3-D16) machine code, " +
                        "mapped via strict W^X memory without modifying or re-signing the Bloons TD 6 APK.",
                    style = MaterialTheme.typography.bodyMedium
                )
                if (state.nativeError != null) {
                    Text("Error: ${state.nativeError}", style = MaterialTheme.typography.labelSmall, color = CoralErr)
                }
                TextButton(
                    onClick = onOpenMods,
                    contentPadding = PaddingValues(0.dp)
                ) {
                    Text("Manage installed .dll mods →", color = AmberPrimary)
                }
            }
        }
    }
}
