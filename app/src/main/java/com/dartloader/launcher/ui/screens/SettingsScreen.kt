package com.dartloader.launcher.ui.screens

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.RadioButton
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import com.dartloader.launcher.data.GameVariant
import com.dartloader.launcher.data.LauncherSettings
import com.dartloader.launcher.ui.LauncherUiState
import com.dartloader.launcher.ui.components.DartCard
import com.dartloader.launcher.ui.components.SectionHeader
import com.dartloader.launcher.ui.theme.CoralErr
import com.dartloader.launcher.ui.theme.TextSecondary

@Composable
fun SettingsScreen(
    state: LauncherUiState,
    onSelectVariant: (GameVariant) -> Unit,
    onUpdateSettings: ((LauncherSettings) -> LauncherSettings) -> Unit,
    onClearCache: () -> Unit,
    onRequestModStorageAccess: () -> Unit
) {
    val s = state.settings
    var customPkg by remember(s.customPackageName) { mutableStateOf(s.customPackageName) }

    LazyColumn(
        modifier = Modifier.fillMaxSize(),
        contentPadding = PaddingValues(16.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp)
    ) {
        item {
            SectionHeader(title = "Settings", subtitle = "Target BTD6 installation, compiler & hosting options")
        }

        item {
            DartCard {
                Text("Target Game Package", style = MaterialTheme.typography.titleMedium)
                GameVariant.entries.forEach { variant ->
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        RadioButton(
                            selected = s.variant == variant,
                            onClick = { onSelectVariant(variant) }
                        )
                        Column {
                            Text(variant.label, style = MaterialTheme.typography.bodyLarge)
                            if (variant.packageName.isNotEmpty()) {
                                Text(variant.packageName, style = MaterialTheme.typography.labelSmall, color = TextSecondary)
                            }
                        }
                    }
                }
                if (s.variant == GameVariant.CUSTOM) {
                    OutlinedTextField(
                        value = customPkg,
                        onValueChange = {
                            customPkg = it
                            onUpdateSettings { cur -> cur.copy(customPackageName = it) }
                        },
                        label = { Text("Android Package ID") },
                        placeholder = { Text("com.ninjakiwi.bloonstd6") },
                        singleLine = true,
                        modifier = Modifier.fillMaxWidth()
                    )
                }
            }
        }

        item {
            DartCard {
                Text("Loader & Translation", style = MaterialTheme.typography.titleMedium)
                SettingToggleRow(
                    title = "Safe Mode",
                    subtitle = "Launch unmodified BTD6 without loading or translating any mods",
                    checked = s.safeMode,
                    onCheckedChange = { v -> onUpdateSettings { it.copy(safeMode = v) } }
                )
                SettingToggleRow(
                    title = "Emit Standalone ELF .so",
                    subtitle = "In addition to the cached .dmod executable image, export an ELF64 (AArch64) / ELF32 (ARM) ET_DYN shared object",
                    checked = s.emitAotElf,
                    onCheckedChange = { v -> onUpdateSettings { it.copy(emitAotElf = v) } }
                )
                SettingToggleRow(
                    title = "Precompile Before Launch",
                    subtitle = "Translate updated .dll assemblies ahead of time inside the game host",
                    checked = s.precompileOnLaunch,
                    onCheckedChange = { v -> onUpdateSettings { it.copy(precompileOnLaunch = v) } }
                )
            }
        }

        item {
            DartCard {
                Text("Mod Storage", style = MaterialTheme.typography.titleMedium)
                Text(
                    if (state.sharedModStorageAccess) {
                        "Shared folder beside Downloads: ${state.modStoragePath}"
                    } else {
                        "Private fallback: ${state.modStoragePath}\nGrant access to use ${state.publicModStoragePath} beside Downloads."
                    },
                    style = MaterialTheme.typography.bodyMedium
                )
                if (!state.sharedModStorageAccess) {
                    OutlinedButton(
                        onClick = onRequestModStorageAccess,
                        modifier = Modifier.fillMaxWidth(),
                        shape = RoundedCornerShape(12.dp)
                    ) {
                        Text("Grant shared storage access")
                    }
                }
            }
        }

        item {
            DartCard {
                Text("Maintenance", style = MaterialTheme.typography.titleMedium)
                Text(
                    "Deep links supported: dartloader://main/launch, dartloader://main/launch?safe-mode=true, dartloader://mods, dartloader://logs",
                    style = MaterialTheme.typography.labelSmall
                )
                OutlinedButton(
                    onClick = onClearCache,
                    modifier = Modifier.fillMaxWidth(),
                    shape = RoundedCornerShape(12.dp)
                ) {
                    Text("Clear Translated ARM Cache", color = CoralErr)
                }
            }
        }
    }
}

@Composable
private fun SettingToggleRow(
    title: String,
    subtitle: String,
    checked: Boolean,
    onCheckedChange: (Boolean) -> Unit
) {
    Row(
        modifier = Modifier.fillMaxWidth(),
        horizontalArrangement = Arrangement.SpaceBetween,
        verticalAlignment = Alignment.CenterVertically
    ) {
        Column(modifier = Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
            Text(title, style = MaterialTheme.typography.bodyLarge)
            Text(subtitle, style = MaterialTheme.typography.bodyMedium)
        }
        Switch(checked = checked, onCheckedChange = onCheckedChange)
    }
}
