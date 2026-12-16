package com.dartloader.launcher.ui.screens

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Memory
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.FilterChip
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.dartloader.launcher.data.CompiledMethodReport
import com.dartloader.launcher.data.TargetArch
import com.dartloader.launcher.ui.LauncherUiState
import com.dartloader.launcher.ui.components.DartCard
import com.dartloader.launcher.ui.components.EmptyStateBox
import com.dartloader.launcher.ui.components.MetricTile
import com.dartloader.launcher.ui.components.SectionHeader
import com.dartloader.launcher.ui.components.StatusPill
import com.dartloader.launcher.ui.theme.AmberPrimary
import com.dartloader.launcher.ui.theme.AmberSoft
import com.dartloader.launcher.ui.theme.CoralErr
import com.dartloader.launcher.ui.theme.CyanAccent
import com.dartloader.launcher.ui.theme.EmeraldOk
import com.dartloader.launcher.ui.theme.ObsidianBg
import com.dartloader.launcher.ui.theme.OnAmber
import com.dartloader.launcher.ui.theme.TextPrimary
import com.dartloader.launcher.ui.theme.TextSecondary

@Composable
fun InspectorScreen(
    state: LauncherUiState,
    onSelectMod: (String) -> Unit,
    onSelectArch: (TargetArch) -> Unit,
    onTranslate: () -> Unit
) {
    var expandedMethodIdx by remember { mutableStateOf<Int?>(null) }

    LazyColumn(
        modifier = Modifier.fillMaxSize(),
        contentPadding = PaddingValues(16.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp)
    ) {
        item {
            SectionHeader(
                title = "ARM Translation Inspector",
                subtitle = "Translate any .dll mod to ARM64 or ARM32 and inspect generated instructions"
            )
        }

        if (state.mods.isEmpty()) {
            item {
                EmptyStateBox(
                    icon = Icons.Rounded.Memory,
                    title = "No mod selected",
                    body = "Import a MelonLoader .dll in the Mods tab to inspect its CIL bytecode and emitted ARM64 / ARM32 assembly."
                )
            }
            return@LazyColumn
        }

        item {
            LazyRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                items(state.mods, key = { it.id }) { mod ->
                    FilterChip(
                        selected = state.selectedMod?.id == mod.id,
                        onClick = { onSelectMod(mod.id) },
                        label = { Text(mod.displayName) }
                    )
                }
            }
        }

        item {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(8.dp),
                verticalAlignment = Alignment.CenterVertically
            ) {
                TargetArch.entries.forEach { arch ->
                    FilterChip(
                        selected = state.inspectArch == arch,
                        onClick = { onSelectArch(arch) },
                        label = { Text(arch.cliName.uppercase()) }
                    )
                }
                Spacer(Modifier.weight(1f))
                Button(
                    onClick = onTranslate,
                    enabled = !state.isTranslating && state.selectedMod != null,
                    shape = RoundedCornerShape(12.dp),
                    colors = ButtonDefaults.buttonColors(containerColor = AmberPrimary, contentColor = OnAmber)
                ) {
                    if (state.isTranslating) {
                        CircularProgressIndicator(strokeWidth = 2.dp, color = OnAmber, modifier = Modifier.size(16.dp))
                    } else {
                        Text("Translate")
                    }
                }
            }
        }

        val report = state.translationReport
        if (report != null && !report.ok) {
            item {
                DartCard(borderColor = CoralErr.copy(alpha = 0.5f)) {
                    Text("Translation failed: ${report.error}", color = CoralErr)
                }
            }
        } else if (report != null) {
            item {
                Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    MetricTile(
                        label = "IL Coverage",
                        value = "${"%.0f".format(report.coveragePercent)}%",
                        accent = if (report.coveragePercent >= 95.0) EmeraldOk else AmberPrimary,
                        modifier = Modifier.weight(1f)
                    )
                    MetricTile(
                        label = "Methods",
                        value = "${report.compiledMethods}",
                        accent = CyanAccent,
                        modifier = Modifier.weight(1f)
                    )
                    MetricTile(
                        label = ".text Size",
                        value = "${report.textBytes} B",
                        accent = AmberSoft,
                        modifier = Modifier.weight(1f)
                    )
                }
            }

            if (report.harmonyPatches.isNotEmpty()) {
                item {
                    DartCard {
                        Text("Harmony Patches (${report.harmonyPatches.size})", style = MaterialTheme.typography.titleMedium)
                        report.harmonyPatches.forEach { p ->
                            Text(
                                "[${p.kind}] ${p.patchClass}::${p.patchMethod} -> ${p.targetType}::${p.targetMethod}",
                                style = MaterialTheme.typography.labelSmall,
                                color = AmberSoft
                            )
                        }
                    }
                }
            }

            items(report.methods, key = { it.index }) { method ->
                val isExpanded = expandedMethodIdx == method.index
                MethodDisasmCard(
                    method = method,
                    archLabel = report.androidAbi,
                    expanded = isExpanded,
                    onToggle = { expandedMethodIdx = if (isExpanded) null else method.index }
                )
            }
        }
    }
}

@Composable
private fun MethodDisasmCard(
    method: CompiledMethodReport,
    archLabel: String,
    expanded: Boolean,
    onToggle: () -> Unit
) {
    DartCard(modifier = Modifier.clickable(onClick = onToggle)) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically
        ) {
            Column(modifier = Modifier.weight(1f)) {
                Text(method.name, style = MaterialTheme.typography.titleMedium)
                Text(method.fullName, style = MaterialTheme.typography.labelSmall, color = TextSecondary)
            }
            StatusPill(
                text = if (method.compiled) "${method.codeBytes} B" else "Skipped",
                color = if (method.compiled) EmeraldOk else CoralErr
            )
        }
        Text(
            "argc=${method.argc} · ret=${method.returnType} · frame=${method.frameSize} B · IL=${method.supportedIlCount}/${method.ilInsnCount} · offset=0x${method.linkedOffset.toString(16)}",
            style = MaterialTheme.typography.labelSmall
        )

        if (expanded) {
            if (method.cil.isNotEmpty()) {
                Text("CIL Bytecode", style = MaterialTheme.typography.labelLarge, color = AmberPrimary)
                CodeBlock(lines = method.cil, textColor = AmberSoft)
            }
            if (method.asm.isNotEmpty()) {
                Text("Generated $archLabel", style = MaterialTheme.typography.labelLarge, color = CyanAccent)
                CodeBlock(lines = method.asm, textColor = TextPrimary)
            }
        } else {
            Text("Tap to expand CIL & $archLabel disassembly", style = MaterialTheme.typography.bodyMedium)
        }
    }
}

@Composable
private fun CodeBlock(lines: List<String>, textColor: androidx.compose.ui.graphics.Color) {
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(10.dp))
            .background(ObsidianBg)
            .horizontalScroll(rememberScrollState())
            .padding(10.dp),
        verticalArrangement = Arrangement.spacedBy(2.dp)
    ) {
        lines.forEach { line ->
            Text(
                text = line,
                color = textColor,
                fontFamily = FontFamily.Monospace,
                fontSize = 11.sp,
                lineHeight = 16.sp
            )
        }
    }
}
