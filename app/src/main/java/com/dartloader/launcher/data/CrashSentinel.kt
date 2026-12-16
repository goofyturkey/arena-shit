package com.dartloader.launcher.data

import android.content.Context
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * Tracks whether the dedicated `:game` host process terminated unexpectedly before
 * signaling startup readiness (Geode-style automatic Safe Mode prompt on repeat launch).
 */
class CrashSentinel(private val context: Context) {
    private val sentinelFile: File get() = File(context.filesDir, "logs/launch_in_progress.flag")
    private val crashFile: File get() = File(context.filesDir, "logs/last_crash.txt")
    val sessionLogFile: File get() = File(context.filesDir, "logs/game_session.log")

    fun markLaunchStarted() {
        sentinelFile.parentFile?.mkdirs()
        sentinelFile.writeText(System.currentTimeMillis().toString())
    }

    fun markGameReady() {
        if (sentinelFile.exists()) sentinelFile.delete()
    }

    fun markCleanExit() {
        if (sentinelFile.exists()) sentinelFile.delete()
    }

    fun recordCrash(summary: String, throwable: Throwable? = null) {
        crashFile.parentFile?.mkdirs()
        val ts = SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).format(Date())
        val body = buildString {
            appendLine("DartLoader Crash Report — $ts")
            appendLine(summary)
            if (throwable != null) {
                appendLine()
                appendLine(throwable.stackTraceToString())
            }
        }
        crashFile.writeText(body)
        appendSessionLog("ERROR", "Crash", summary)
    }

    fun didPreviousLaunchCrash(): Boolean = sentinelFile.exists()

    fun readLastCrash(): String? = if (crashFile.exists()) crashFile.readText() else null

    fun clearCrashFlag() {
        if (sentinelFile.exists()) sentinelFile.delete()
        if (crashFile.exists()) crashFile.delete()
    }

    fun resetSessionLog() {
        sessionLogFile.parentFile?.mkdirs()
        sessionLogFile.writeText("")
    }

    fun appendSessionLog(level: String, tag: String, message: String) {
        runCatching {
            sessionLogFile.parentFile?.mkdirs()
            val ts = SimpleDateFormat("HH:mm:ss", Locale.US).format(Date())
            sessionLogFile.appendText("[$ts][$level][$tag] $message\n")
        }
    }

    fun readSessionLog(): List<String> =
        if (sessionLogFile.exists()) sessionLogFile.readLines().takeLast(300) else emptyList()
}
