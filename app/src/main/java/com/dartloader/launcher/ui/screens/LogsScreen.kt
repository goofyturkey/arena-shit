package com.dartloader.launcher.ui.screens

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.widget.Toast
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.ContentCopy
import androidx.compose.material.icons.rounded.DeleteSweep
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material.icons.rounded.Terminal
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Tab
import androidx.compose.material3.TabRow
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.TextUnit
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.dartloader.launcher.ui.LauncherUiState
import com.dartloader.launcher.ui.components.DartCard
import com.dartloader.launcher.ui.components.EmptyStateBox
import com.dartloader.launcher.ui.components.SectionHeader
import com.dartloader.launcher.ui.theme.AmberPrimary
import com.dartloader.launcher.ui.theme.AmberSoft
import com.dartloader.launcher.ui.theme.CoralErr
import com.dartloader.launcher.ui.theme.CyanAccent
import com.dartloader.launcher.ui.theme.ObsidianBg
import com.dartloader.launcher.ui.theme.TextPrimary
import com.dartloader.launcher.ui.theme.TextSecondary
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

@Composable
fun LogsScreen(
    state: LauncherUiState,
    onRefresh: () -> Unit,
    onClear: () -> Unit,
    onClearCrash: () -> Unit
) {
    var selectedTab by rememberSaveable { mutableStateOf(0) }
    val context = LocalContext.current
    val crash = state.lastCrashReport
    val appLogLines = remember(state.sessionLogLines, state.runtimeStatus.logs) {
        buildList {
            state.sessionLogLines.forEach(::add)
            state.runtimeStatus.logs.forEach { log ->
                add("[#${log.seq}][${log.level}][${log.tag}] ${log.message}")
            }
        }
    }
    val appCopyText = remember(crash, appLogLines) {
        buildString {
            if (!crash.isNullOrBlank()) {
                appendLine("===== Last Crash Report =====")
                appendLine(crash.trimEnd())
            }
            if (appLogLines.isNotEmpty()) {
                appendLine("===== App / Native Runtime Log =====")
                append(appLogLines.joinToString("\n"))
            }
        }.trim()
    }
    val logcatCopyText = remember(state.logcatLines) { state.logcatLines.joinToString("\n") }
    val copyText = if (selectedTab == 0) appCopyText else logcatCopyText
    val copiedLabel = if (selectedTab == 0) "App log" else "Logcat"

    LazyColumn(
        modifier = Modifier.fillMaxSize(),
        contentPadding = PaddingValues(16.dp),
        verticalArrangement = Arrangement.spacedBy(4.dp)
    ) {
        item {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically
            ) {
                SectionHeader(
                    title = "Logs & Diagnostics",
                    subtitle = if (selectedTab == 0) {
                        "DartLoader session and native runtime logs"
                    } else {
                        "Android logcat from the launcher and :game process"
                    },
                    modifier = Modifier.weight(1f)
                )
                Row {
                    IconButton(onClick = onRefresh) {
                        Icon(Icons.Rounded.Refresh, contentDescription = "Refresh logs", tint = TextSecondary)
                    }
                    IconButton(
                        onClick = {
                            copyLogsToClipboard(context, copiedLabel, copyText)
                        },
                        enabled = copyText.isNotBlank()
                    ) {
                        Icon(Icons.Rounded.ContentCopy, contentDescription = "Copy $copiedLabel", tint = TextSecondary)
                    }
                    if (selectedTab == 0) {
                        IconButton(onClick = onClear) {
                            Icon(Icons.Rounded.DeleteSweep, contentDescription = "Clear app logs", tint = TextSecondary)
                        }
                    }
                }
            }
        }

        item {
            TabRow(
                selectedTabIndex = selectedTab,
                containerColor = ObsidianBg,
                contentColor = AmberPrimary
            ) {
                Tab(
                    selected = selectedTab == 0,
                    onClick = { selectedTab = 0 },
                    text = {
                        Text("App Log", color = if (selectedTab == 0) AmberPrimary else TextSecondary)
                    }
                )
                Tab(
                    selected = selectedTab == 1,
                    onClick = { selectedTab = 1 },
                    text = {
                        Text("Logcat", color = if (selectedTab == 1) AmberPrimary else TextSecondary)
                    }
                )
            }
        }

        item {
            DartCard {
                Text("Capture a Unity startup/exit trace", style = MaterialTheme.typography.titleSmall)
                Text(
                    "Reproduce the loading stall or exit, then open Logs & Diagnostics → Logcat → Refresh → Copy. These diagnostics are mirrored to Logcat if the saved App/Native Runtime Log is cleared. Include the first GameHost line (DartLoader build revision), GameManifest, GameManifestComponents, GameApplicationProbe, ActivityLaunch/ActivityResult, UnityMainMessage, any Unity AndroidJavaException, and Lifecycle entries—especially onUserLeaveHint, onPause, onStop, and onRestart—or FinishRequest entries.",
                    style = MaterialTheme.typography.bodySmall,
                    color = TextSecondary
                )
            }
        }

        if (selectedTab == 0) {
            if (!crash.isNullOrBlank()) {
                item {
                    DartCard(borderColor = CoralErr.copy(alpha = 0.5f)) {
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.SpaceBetween,
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            Text("Last Crash Report", style = MaterialTheme.typography.titleMedium, color = CoralErr)
                            Row {
                                TextButton(onClick = { copyLogsToClipboard(context, "Crash report", crash) }) {
                                    Text("Copy")
                                }
                                TextButton(onClick = onClearCrash) { Text("Clear") }
                            }
                        }
                        SelectionContainer {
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
            }

            if (appLogLines.isEmpty()) {
                item {
                    EmptyStateBox(
                        icon = Icons.Rounded.Terminal,
                        title = "No app log entries yet",
                        body = "Launch Bloons TD 6 or translate a mod to record DartLoader diagnostics here."
                    )
                }
            } else {
                item {
                    DartCard {
                        Text("App / Native Runtime Log", style = MaterialTheme.typography.titleSmall, color = TextSecondary)
                        Text("Use Copy above to copy the full log.", style = MaterialTheme.typography.bodySmall, color = TextSecondary)
                    }
                }
                itemsIndexed(
                    items = appLogLines,
                    key = { index, line -> "app-log-$index-${line.hashCode()}" }
                ) { _, line ->
                    LogLineItem(line = line, fontSize = 11.sp, lineHeight = 15.sp)
                }
            }
        } else {
            item {
                DartCard {
                    Text("Recent Android Logcat", style = MaterialTheme.typography.titleSmall)
                    val captured = state.logcatCapturedAt?.let { timestamp ->
                        SimpleDateFormat("HH:mm:ss", Locale.getDefault()).format(Date(timestamp))
                    }
                    Text(
                        text = buildString {
                            append("Most recent ${state.logcatLines.size} entries")
                            if (captured != null) append(" · captured at $captured")
                            append(". Android may limit results to DartLoader's app UID.")
                        },
                        style = MaterialTheme.typography.bodySmall,
                        color = TextSecondary
                    )
                }
            }

            when {
                state.logcatError != null -> item {
                    DartCard(borderColor = AmberSoft.copy(alpha = 0.55f)) {
                        Text("Logcat could not be read", style = MaterialTheme.typography.titleMedium, color = AmberSoft)
                        SelectionContainer {
                            Text(
                                state.logcatError,
                                fontFamily = FontFamily.Monospace,
                                fontSize = 12.sp,
                                color = TextPrimary
                            )
                        }
                        Text(
                            "Android restricts log access for regular apps. No privileged READ_LOGS permission is requested.",
                            style = MaterialTheme.typography.bodySmall,
                            color = TextSecondary
                        )
                    }
                }
                state.logcatLines.isEmpty() -> item {
                    EmptyStateBox(
                        icon = Icons.Rounded.Terminal,
                        title = "No logcat entries captured",
                        body = "Launch the game, return here after a crash, then tap Refresh."
                    )
                }
                else -> itemsIndexed(
                    items = state.logcatLines,
                    key = { index, line -> "logcat-$index-${line.hashCode()}" }
                ) { _, line ->
                    LogLineItem(line = line, fontSize = 10.sp, lineHeight = 14.sp)
                }
            }
        }
    }
}

@Composable
private fun LogLineItem(
    line: String,
    fontSize: TextUnit,
    lineHeight: TextUnit
) {
    Text(
        text = line,
        color = logLineColor(line),
        fontFamily = FontFamily.Monospace,
        fontSize = fontSize,
        lineHeight = lineHeight,
        maxLines = 5,
        overflow = TextOverflow.Ellipsis,
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(8.dp))
            .background(ObsidianBg)
            .padding(horizontal = 10.dp, vertical = 4.dp)
    )
}

private fun copyLogsToClipboard(context: Context, label: String, text: String) {
    if (text.isBlank()) return
    val result = runCatching {
        val clipboard = context.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        clipboard.setPrimaryClip(ClipData.newPlainText(label, text))
    }
    Toast.makeText(
        context,
        if (result.isSuccess) "$label copied to clipboard" else "Could not copy $label",
        Toast.LENGTH_SHORT
    ).show()
}

private fun logLineColor(line: String): Color = when {
    "[ERROR]" in line || " E " in line -> CoralErr
    "[WARN]" in line || " W " in line -> AmberSoft
    "[IL2CPP]" in line || "[Harmony]" in line -> CyanAccent
    else -> TextPrimary
}
