package com.dartloader.launcher.data

/** A bounded snapshot of the Android log buffers available to this app UID. */
data class LogcatSnapshot(
    val lines: List<String>,
    val error: String? = null
)

/**
 * Reads recent Android logcat output without requesting READ_LOGS (a signature/privileged
 * permission). Android limits ordinary apps to logs belonging to their UID; DartLoader's
 * launcher and `:game` host share that UID, so this includes both processes when permitted.
 */
object LogcatReader {
    private const val MAX_LINES = 1200

    fun capture(): LogcatSnapshot {
        var runningProcess: Process? = null
        return try {
            val process = ProcessBuilder(
                "/system/bin/logcat",
                "-b", "main",
                "-b", "system",
                "-b", "crash",
                "-d",
                "-v", "threadtime",
                "-t", MAX_LINES.toString()
            ).redirectErrorStream(true).start()
            runningProcess = process

            val lines = process.inputStream.bufferedReader().use { reader ->
                reader.readLines().takeLast(MAX_LINES)
            }
            val exitCode = process.waitFor()
            if (exitCode == 0) {
                LogcatSnapshot(lines)
            } else {
                val details = lines.takeLast(12).joinToString("\n").ifBlank {
                    "logcat exited with code $exitCode."
                }
                LogcatSnapshot(emptyList(), details)
            }
        } catch (interrupted: InterruptedException) {
            Thread.currentThread().interrupt()
            LogcatSnapshot(emptyList(), "Reading logcat was interrupted.")
        } catch (error: Exception) {
            LogcatSnapshot(
                emptyList(),
                "Could not read Android logcat: ${error.message ?: error.javaClass.simpleName}"
            )
        } finally {
            runningProcess?.destroy()
        }
    }
}
