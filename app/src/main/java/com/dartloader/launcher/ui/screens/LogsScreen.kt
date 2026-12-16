package com.dartloader.launcher.ui.screens

import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.DeleteSweep
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material.icons.rounded.Terminal
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.dartloader.launcher.ui.LauncherUiState
import com.dartloader.launcher.ui.components.DartCard
import com.dartloader.launcher.ui.components.EmptyStateBox
import com.dartloader.launcher.ui.components.SectionHeader
import com.dartloader.launcher.ui.theme.AmberSoft
import com.dartloader.launcher.ui.theme.CoralErr
import com.dartloader.launcher.ui.theme.CyanAccent
import com.dartloader.launcher.ui.theme.ObsidianBg
import com.dartloader.launcher.ui.theme.TextPrimary
import com.dartloader.launcher.ui.theme.TextSecondary

@Composable
fun LogsScreen(
    state: LauncherUiState,
    onRefresh: () -> Unit,
    onClear: () -> Unit,
    onClearCrash: () -> Unit
) {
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
                SectionHeader(title = "Logs & Diagnostics", subtitle = "Session trace from :game host and native runtime")
                Row {
                    IconButton(onClick = onRefresh) {
                        Icon(Icons.Rounded.Refresh, contentDescription = "Refresh", tint = TextSecondary)
                    }
                    IconButton(onClick = onClear) {
                        Icon(Icons.Rounded.DeleteSweep, contentDescription = "Clear logs", tint = TextSecondary)
                    }
                }
            }
        }

        val crash = state.lastCrashReport
        if (!crash.isNullOrBlank()) {
            item {
                DartCard(borderColor = CoralErr.copy(alpha = 0.5f)) {
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.SpaceBetween,
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        Text("Last Crash Report", style = MaterialTheme.typography.titleMedium, color = CoralErr)
                        TextButton(onClick = onClearCrash) { Text("Clear") }
                    }
                    Text(
                        text = crash,
                        fontFamily = FontFamily.Monospace,
                        fontSize = 11.sp,
                        lineHeight = 16.sp,
                        color = CoralErr,
                        modifier = Modifier
                            .fillMaxWidth()
                            .clip(RoundedCornerShape(10.dp))
                            .background(ObsidianBg)
                            .padding(10.dp)
                    )
                }
            }
        }

        val combined = buildList {
            state.sessionLogLines.forEach { add(it) }
            state.runtimeStatus.logs.forEach { l ->
                add("[#${l.seq}][${l.level}][${l.tag}] ${l.message}")
            }
        }

        if (combined.isEmpty()) {
            item {
                EmptyStateBox(
                    icon = Icons.Rounded.Terminal,
                    title = "No log entries yet",
                    body = "Launch Bloons TD 6 or translate a mod to record native engine diagnostics here."
                )
            }
        } else {
            item {
                DartCard {
                    Column(
                        modifier = Modifier
                            .fillMaxWidth()
                            .clip(RoundedCornerShape(10.dp))
                            .background(ObsidianBg)
                            .padding(10.dp),
                        verticalArrangement = Arrangement.spacedBy(3.dp)
                    ) {
                        combined.forEach { line ->
                            val color = when {
                                "[ERROR]" in line -> CoralErr
                                "[WARN]" in line -> AmberSoft
                                "[IL2CPP]" in line || "[Harmony]" in line -> CyanAccent
                                else -> TextPrimary
                            }
                            Text(
                                text = line,
                                color = color,
                                fontFamily = FontFamily.Monospace,
                                fontSize = 11.sp,
                                lineHeight = 15.sp
                            )
                        }
                    }
                }
            }
        }
    }
}
