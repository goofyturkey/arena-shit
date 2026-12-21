package com.dartloader.launcher.data

import android.Manifest
import android.content.Context
import android.os.Build
import android.os.Environment
import androidx.core.content.ContextCompat
import java.io.File

/**
 * On shared storage, keep DartLoader beside Android's Download(s) directory:
 * /storage/emulated/0/DartLoader/<package>/.
 *
 * Android 11+ requires the user to grant the special all-files permission before the launcher
 * can manage arbitrary .dll/.dmod files there. Until then, the same layout is kept privately so
 * importing and launching still work.
 */
data class ModStorageLocation(
    val gameDirectory: File,
    val modsDirectory: File,
    val translatedDirectory: File,
    val preferencesDirectory: File,
    val publicGameDirectory: File,
    val usingSharedStorage: Boolean
)

object ModStorage {
    const val ROOT_DIRECTORY = "DartLoader"

    fun hasSharedStorageAccess(context: Context): Boolean {
        if (Environment.getExternalStorageState() != Environment.MEDIA_MOUNTED) return false
        return when {
            Build.VERSION.SDK_INT >= Build.VERSION_CODES.R -> Environment.isExternalStorageManager()
            Build.VERSION.SDK_INT >= Build.VERSION_CODES.M ->
                ContextCompat.checkSelfPermission(
                    context,
                    Manifest.permission.WRITE_EXTERNAL_STORAGE
                ) == android.content.pm.PackageManager.PERMISSION_GRANTED
            else -> true
        }
    }

    fun location(
        context: Context,
        packageName: String,
        versionName: String = "unknown-version"
    ): ModStorageLocation = createLocation(
        context,
        packageName,
        versionName,
        hasSharedStorageAccess(context)
    )

    fun privateLocation(
        context: Context,
        packageName: String,
        versionName: String = "unknown-version"
    ): ModStorageLocation = createLocation(
        context,
        packageName,
        versionName,
        usingSharedStorage = false
    )

    private fun createLocation(
        context: Context,
        packageName: String,
        versionName: String,
        usingSharedStorage: Boolean
    ): ModStorageLocation {
        val publicGameDirectory = gameDirectory(Environment.getExternalStorageDirectory(), packageName)
        val privateGameDirectory = gameDirectory(context.filesDir, packageName)
        val activeGameDirectory = if (usingSharedStorage) publicGameDirectory else privateGameDirectory
        val safeVersion = safeSegment(versionName, "unknown-version")
        return ModStorageLocation(
            gameDirectory = activeGameDirectory,
            modsDirectory = File(activeGameDirectory, "Mods"),
            translatedDirectory = File(activeGameDirectory, "Translated"),
            preferencesDirectory = File(File(privateGameDirectory, safeVersion), "Prefs"),
            publicGameDirectory = publicGameDirectory,
            usingSharedStorage = usingSharedStorage
        )
    }

    private fun gameDirectory(parent: File, packageName: String): File {
        val safePackage = safeSegment(packageName, "unknown-game")
        return File(File(parent, ROOT_DIRECTORY), safePackage)
    }

    /** Earlier builds used a single combined package-version directory. */
    fun previousCombinedGameDirectory(parent: File, packageName: String, versionName: String): File {
        val safePackage = safeSegment(packageName, "unknown-game")
        val safeVersion = safeSegment(versionName, "unknown-version")
        return File(File(parent, ROOT_DIRECTORY), "$safePackage.$safeVersion")
    }

    /** The first versioned layout stored package and version as separate directory segments. */
    fun previousGameDirectory(parent: File, packageName: String, versionName: String): File {
        val safePackage = safeSegment(packageName, "unknown-game")
        val safeVersion = safeSegment(versionName, "unknown-version")
        return File(File(File(parent, ROOT_DIRECTORY), safePackage), safeVersion)
    }

    private fun safeSegment(value: String, fallback: String): String {
        val safe = value.trim().replace(Regex("[^A-Za-z0-9._-]+"), "_")
        return safe.takeIf { it.isNotBlank() && it != "." && it != ".." } ?: fallback
    }
}
