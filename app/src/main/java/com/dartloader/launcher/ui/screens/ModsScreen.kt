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
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material.icons.rounded.Search
import androidx.compose.material3.Button
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import com.dartloader.launcher.data.BtdModCatalogEntry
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
    onRequestStorageAccess: () -> Unit,
    onOpenCatalog: () -> Unit,
    onCloseCatalog: () -> Unit,
    onCatalogSearchChange: (String) -> Unit,
    onRefreshCatalog: () -> Unit,
    onLoadMoreCatalog: () -> Unit,
    onDownloadCatalogMod: (BtdModCatalogEntry) -> Unit
) {
    var pendingDownload by remember { mutableStateOf<BtdModCatalogEntry?>(null) }
    val picker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) onImport(uri)
    }
    val catalogResults = remember(state.catalogMods, state.catalogSearchQuery) {
        val query = state.catalogSearchQuery.trim().lowercase()
        if (query.isBlank()) state.catalogMods else state.catalogMods.filter { entry ->
            listOf(entry.name, entry.author, entry.description, entry.identifier, entry.topics.joinToString(" "))
                .any { it.lowercase().contains(query) }
        }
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
            OutlinedButton(
                onClick = if (state.catalogVisible) onCloseCatalog else onOpenCatalog,
                modifier = Modifier.fillMaxWidth(),
                shape = RoundedCornerShape(12.dp)
            ) {
                Icon(Icons.Rounded.Search, contentDescription = null, modifier = Modifier.size(18.dp))
                Spacer(Modifier.width(8.dp))
                Text(if (state.catalogVisible) "Hide BTD Mod Helper catalog" else "Browse BTD Mod Helper catalog")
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

        if (state.catalogVisible) {
            item {
                DartCard {
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.SpaceBetween,
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        SectionHeader(
                            title = "BTD Mod Helper",
                            subtitle = "Browse GitHub mod metadata",
                            modifier = Modifier.weight(1f)
                        )
                        IconButton(onClick = onRefreshCatalog, enabled = !state.catalogLoading) {
                            Icon(Icons.Rounded.Refresh, contentDescription = "Refresh catalog")
                        }
                    }
                    Text(
                        "Searches GitHub repositories tagged btd6-mod and btd6-mods, then reads ModHelperData and ModHelperMods.json. No separate catalog API exists. Entries targeting BTD6 versions before 40 are hidden; search filters loaded results, so use Load more to extend them.",
                        style = MaterialTheme.typography.bodySmall,
                        color = TextSecondary
                    )
                    if (state.catalogForceVerifiedOnly) {
                        Text(
                            "BTD Mod Helper's current policy requires verified authors; other entries are hidden.",
                            style = MaterialTheme.typography.bodySmall,
                            color = AmberSoft
                        )
                    }
                    OutlinedTextField(
                        value = state.catalogSearchQuery,
                        onValueChange = onCatalogSearchChange,
                        modifier = Modifier.fillMaxWidth(),
                        singleLine = true,
                        label = { Text("Filter loaded mods") },
                        leadingIcon = { Icon(Icons.Rounded.Search, contentDescription = null) }
                    )
                    if (state.catalogLoading) {
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.Center,
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            CircularProgressIndicator(modifier = Modifier.size(20.dp), strokeWidth = 2.dp)
                            Spacer(Modifier.width(8.dp))
                            Text("Loading catalog from GitHub…", style = MaterialTheme.typography.bodySmall)
                        }
                    }
                    state.catalogError?.let { error ->
                        Text(error, style = MaterialTheme.typography.bodySmall, color = CoralErr)
                        Text(
                            "GitHub's unauthenticated Search API has a low request limit; retry after it resets if you see a 403, 429, or rate-limit response.",
                            style = MaterialTheme.typography.bodySmall,
                            color = TextSecondary
                        )
                        OutlinedButton(
                            onClick = onRefreshCatalog,
                            modifier = Modifier.fillMaxWidth(),
                            enabled = !state.catalogLoading,
                            shape = RoundedCornerShape(12.dp)
                        ) {
                            Text("Retry catalog")
                        }
                    }
                    if (!state.catalogLoading && state.catalogError == null && catalogResults.isEmpty()) {
                        Text(
                            if (state.catalogMods.isEmpty()) "No catalog entries loaded yet." else "No mods match this search.",
                            style = MaterialTheme.typography.bodySmall,
                            color = TextSecondary
                        )
                    }
                    if (state.catalogMods.isNotEmpty()) {
                        Text(
                            "${catalogResults.size} matching mod(s) · ${state.catalogMods.size} loaded; ${state.catalogTotalRepositories} btd6-mod repositories in GitHub search",
                            style = MaterialTheme.typography.labelSmall,
                            color = TextSecondary
                        )
                    }
                }
            }

            items(catalogResults, key = { it.identifier }) { entry ->
                CatalogModCard(
                    entry = entry,
                    installedGameVersion = state.gameInfo?.versionName,
                    downloading = state.catalogDownloadingId == entry.identifier,
                    anyDownloadInProgress = state.catalogDownloadingId != null,
                    onDownload = { pendingDownload = entry }
                )
            }

            if (state.catalogHasMore) {
                item {
                    OutlinedButton(
                        onClick = onLoadMoreCatalog,
                        enabled = !state.catalogLoading,
                        modifier = Modifier.fillMaxWidth(),
                        shape = RoundedCornerShape(12.dp)
                    ) {
                        Text(if (state.catalogLoading) "Loading…" else "Load more catalog results")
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

    pendingDownload?.let { entry ->
        AlertDialog(
            onDismissRequest = { pendingDownload = null },
            title = { Text("Install executable mod?") },
            text = {
                Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    Text("${entry.name} v${entry.version} · ${entry.identifier}")
                    Text(
                        "This downloads a DLL from GitHub into the active game's Mods folder and runs it in the game process. Mod Helper verification is a community-list marker, not a security review; DartLoader's native check validates the .NET assembly/metadata, not its behavior.",
                        style = MaterialTheme.typography.bodySmall
                    )
                    Text(
                        "Loader/runtime compatibility is not guaranteed by catalog metadata. Dependencies are not installed automatically; check the mod page and install any required mods separately.",
                        style = MaterialTheme.typography.bodySmall,
                        color = AmberSoft
                    )
                }
            },
            confirmButton = {
                TextButton(onClick = {
                    pendingDownload = null
                    onDownloadCatalogMod(entry)
                }) { Text("Download & validate") }
            },
            dismissButton = {
                TextButton(onClick = { pendingDownload = null }) { Text("Cancel") }
            }
        )
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun CatalogModCard(
    entry: BtdModCatalogEntry,
    installedGameVersion: String?,
    downloading: Boolean,
    anyDownloadInProgress: Boolean,
    onDownload: () -> Unit
) {
    val declaredGameVersion = entry.worksOnVersion.trim()
    val installedVersion = installedGameVersion?.takeIf { it.isNotBlank() }
    val compatibility = when {
        declaredGameVersion.isBlank() -> "BTD6 version: not declared"
        installedVersion == null -> "Targets BTD6 $declaredGameVersion · installed game not detected"
        versionPrefixMatches(declaredGameVersion, installedVersion) ->
            "Targets BTD6 $declaredGameVersion · installed $installedVersion"
        else -> "Targets BTD6 $declaredGameVersion · installed $installedVersion (may not match)"
    }
    val compatibilityColor = when {
        declaredGameVersion.isBlank() || installedVersion == null -> AmberSoft
        versionPrefixMatches(declaredGameVersion, installedVersion) -> EmeraldOk
        else -> CoralErr
    }

    DartCard(
        borderColor = if (entry.verified) EmeraldOk.copy(alpha = 0.35f) else MaterialTheme.colorScheme.outline
    ) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.Top
        ) {
            Column(modifier = Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(3.dp)) {
                Text(entry.name, style = MaterialTheme.typography.titleMedium)
                Text(
                    "v${entry.version} · by ${entry.author} · ${entry.stars} stars",
                    style = MaterialTheme.typography.bodySmall,
                    color = TextSecondary
                )
            }
            if (downloading) {
                CircularProgressIndicator(modifier = Modifier.size(22.dp), strokeWidth = 2.dp)
            }
        }
        Text(entry.description.ifBlank { "No description provided." }, style = MaterialTheme.typography.bodyMedium)
        FlowRow(
            horizontalArrangement = Arrangement.spacedBy(6.dp),
            verticalArrangement = Arrangement.spacedBy(6.dp)
        ) {
            StatusPill(
                text = if (entry.verified) "Mod Helper verified" else "Unverified author",
                color = if (entry.verified) EmeraldOk else AmberSoft
            )
            StatusPill(text = compatibility, color = compatibilityColor)
            StatusPill(text = "MelonLoader mod · DartLoader unverified", color = AmberSoft)
            if (entry.manualDownload) StatusPill(text = "Manual download", color = AmberSoft)
            entry.topics.take(4).forEach { topic -> StatusPill(text = topic, color = CyanAccent) }
        }
        if (entry.dependencies.isNotEmpty()) {
            Text(
                "Dependencies (not fetched automatically): ${entry.dependencies.joinToString(", ")}",
                style = MaterialTheme.typography.bodySmall,
                color = AmberSoft
            )
        }
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically
        ) {
            Text(entry.identifier, style = MaterialTheme.typography.labelSmall, color = TextSecondary)
            OutlinedButton(
                onClick = onDownload,
                enabled = !anyDownloadInProgress,
                shape = RoundedCornerShape(12.dp)
            ) {
                Text(if (downloading) "Downloading…" else "Download")
            }
        }
    }
}

private fun versionPrefixMatches(declared: String, installed: String): Boolean {
    val declaredParts = Regex("\\d+").findAll(declared).mapNotNull { it.value.toIntOrNull() }.toList()
    val installedParts = Regex("\\d+").findAll(installed).mapNotNull { it.value.toIntOrNull() }.toList()
    return declaredParts.isNotEmpty() && declaredParts.size <= installedParts.size &&
        declaredParts.indices.all { declaredParts[it] == installedParts[it] }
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
