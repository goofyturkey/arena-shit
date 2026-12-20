package com.dartloader.launcher.ui.screens

import android.net.Uri
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Add
import androidx.compose.material.icons.rounded.DeleteOutline
import androidx.compose.material.icons.rounded.Extension
import androidx.compose.material.icons.rounded.Memory
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import com.dartloader.launcher.data.InstalledMod
import com.dartloader.launcher.ui.LauncherUiState
import com.dartloader.launcher.ui.components.DartCard
import com.dartloader.launcher.ui.components.EmptyStateBox
import com.dartloader.launcher.ui.components.SectionHeader
import com.dartloader.launcher.ui.components.StatusPill
import com.dartloader.launcher.ui.theme.AmberPrimary
import com.dartloader.launcher.ui.theme.AmberSoft
import com.dartloader.launcher.ui.theme.CoralErr
import com.dartloader.launcher.ui.theme.CyanAccent
import com.dartloader.launcher.ui.theme.EmeraldOk
import com.dartloader.launcher.ui.theme.OnAmber
import com.dartloader.launcher.ui.theme.TextSecondary

@Composable
fun ModsScreen(
    state: LauncherUiState,
    onImport: (Uri) -> Unit,
    onToggle: (InstalledMod, Boolean) -> Unit,
    onInspect: (InstalledMod) -> Unit,
    onDelete: (InstalledMod) -> Unit,
    onPrecompileAll: () -> Unit,
    onRequestStorageAccess: () -> Unit
) {
    val picker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) onImport(uri)
    }

    LazyColumn(
        modifier = Modifier.fillMaxSize(),
        contentPadding = PaddingValues(16.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp)
    ) {
        item {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically
            ) {
                SectionHeader(
                    title = "Mods",
                    subtitle = "${state.enabledModCount} enabled · ${state.mods.size} installed"
                )
                Button(
                    onClick = { picker.launch(arrayOf("*/*")) },
                    shape = RoundedCornerShape(12.dp),
                    colors = ButtonDefaults.buttonColors(containerColor = AmberPrimary, contentColor = OnAmber)
                ) {
                    Icon(Icons.Rounded.Add, contentDescription = null, modifier = Modifier.size(18.dp))
                    Spacer(Modifier.width(4.dp))
                    Text("Import .dll")
                }
            }
        }

        item {
            DartCard {
                Text(
                    if (state.sharedModStorageAccess) "Shared mod folders (beside Downloads)"
                    else "Private mod storage (temporary fallback)",
                    style = MaterialTheme.typography.titleSmall
                )
                Text(
                    "Original .dll: ${state.modStoragePath}/Mods\n" +
                        "Translated .dmod/.so: ${state.modStoragePath}/Translated",
                    style = MaterialTheme.typography.bodySmall
                )
                if (!state.sharedModStorageAccess) {
                    Text(
                        "Grant storage access to use ${state.publicModStoragePath} in shared storage.",
                        style = MaterialTheme.typography.bodySmall,
                        color = TextSecondary
                    )
                    OutlinedButton(
                        onClick = onRequestStorageAccess,
                        modifier = Modifier.fillMaxWidth(),
                        shape = RoundedCornerShape(12.dp)
                    ) {
                        Text("Grant shared storage access")
                    }
                }
            }
        }

        if (state.mods.isNotEmpty()) {
            item {
                OutlinedButton(
                    onClick = onPrecompileAll,
                    enabled = state.enabledModCount > 0 && !state.isBusy,
                    modifier = Modifier.fillMaxWidth(),
                    shape = RoundedCornerShape(12.dp)
                ) {
                    Icon(Icons.Rounded.Memory, contentDescription = null, modifier = Modifier.size(16.dp))
                    Spacer(Modifier.width(8.dp))
                    Text("Precompile All Enabled for ${state.hostAbi}")
                }
            }
        }

        if (state.mods.isEmpty()) {
            item {
                EmptyStateBox(
                    icon = Icons.Rounded.Extension,
                    title = "No MelonLoader mods yet",
                    body = "Tap \"Import .dll\" to add a Bloons TD 6 MelonLoader assembly. DartLoader parses its [MelonInfo] / [HarmonyPatch] attributes and translates its CIL to native ARM64 & ARM32."
                )
            }
        } else {
            items(state.mods, key = { it.id }) { mod ->
                ModRowCard(
                    mod = mod,
                    onToggle = { onToggle(mod, it) },
                    onInspect = { onInspect(mod) },
                    onDelete = { onDelete(mod) }
                )
            }
        }
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun ModRowCard(
    mod: InstalledMod,
    onToggle: (Boolean) -> Unit,
    onInspect: () -> Unit,
    onDelete: () -> Unit
) {
    val info = mod.inspection
    DartCard(
        borderColor = if (!info.ok || !info.targetsBtd6) CoralErr.copy(alpha = 0.45f) else MaterialTheme.colorScheme.outline
    ) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically
        ) {
            Column(modifier = Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
                Text(mod.displayName, style = MaterialTheme.typography.titleMedium)
                val meta = buildString {
                    if (info.version.isNotBlank()) append("v${info.version}")
                    if (info.author.isNotBlank()) {
                        if (isNotEmpty()) append(" · ")
                        append("by ${info.author}")
                    }
                    if (isNotEmpty()) append(" · ")
                    append("${(mod.sizeBytes / 1024).coerceAtLeast(1)} KB")
                }
                Text(meta, style = MaterialTheme.typography.bodyMedium)
            }
            Switch(checked = mod.enabled, onCheckedChange = onToggle)
        }

        if (!info.ok) {
            Text("Parse error: ${info.error}", style = MaterialTheme.typography.labelSmall, color = CoralErr)
        } else {
            FlowRow(
                horizontalArrangement = Arrangement.spacedBy(6.dp),
                verticalArrangement = Arrangement.spacedBy(6.dp)
            ) {
                StatusPill(
                    text = if (info.targetsBtd6) "BTD6" else if (info.isUniversal) "Universal" else "Other Game",
                    color = if (info.targetsBtd6 || info.isUniversal) EmeraldOk else CoralErr
                )
                StatusPill(text = "${info.methodCount} methods", color = CyanAccent)
                if (info.harmonyPatches.isNotEmpty()) {
                    StatusPill(text = "${info.harmonyPatches.size} Harmony", color = AmberPrimary)
                }
                if (info.usesBtdModHelper) {
                    StatusPill(text = "ModHelper", color = AmberSoft)
                }
                if (mod.cachedArm64) StatusPill(text = "ARM64 cached", color = EmeraldOk)
                if (mod.cachedArm32) StatusPill(text = "ARM32 cached", color = EmeraldOk)
            }

            if (info.dependencies.isNotEmpty()) {
                Text(
                    "Requires: ${info.dependencies.joinToString(", ")}",
                    style = MaterialTheme.typography.labelSmall,
                    color = TextSecondary
                )
            }
            if (info.usesBtdModHelper) {
                Text(
                    "Note: references Btd6ModHelper.dll — make sure the dependency assembly is also imported.",
                    style = MaterialTheme.typography.bodyMedium,
                    color = AmberSoft
                )
            }
        }

        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically
        ) {
            TextButton(onClick = onInspect, enabled = info.ok, contentPadding = PaddingValues(0.dp)) {
                Icon(Icons.Rounded.Memory, contentDescription = null, modifier = Modifier.size(16.dp), tint = CyanAccent)
                Spacer(Modifier.width(6.dp))
                Text("Inspect ARM Translation", color = CyanAccent)
            }
            IconButton(onClick = onDelete) {
                Icon(Icons.Rounded.DeleteOutline, contentDescription = "Delete mod", tint = CoralErr)
            }
        }
    }
}
