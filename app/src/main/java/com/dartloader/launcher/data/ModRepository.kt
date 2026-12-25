package com.dartloader.launcher.data

import android.content.Context
import android.net.Uri
import android.content.pm.PackageManager
import android.os.Build
import android.os.Environment
import android.provider.OpenableColumns
import com.dartloader.launcher.nativebridge.NativeBridge
import java.io.File
import java.io.FileOutputStream

class ModRepository(
    private val context: Context,
    private val prefs: PreferencesStore
) {
    private var activePackageName = prefs.load().activePackageName.ifBlank { "unknown-game" }
    private var activeVersionName = resolvePackageVersion(activePackageName)
    private val preparedLayouts = mutableSetOf<String>()
    private val activeModScope: String get() = "$activePackageName.$activeVersionName"

    /** Select the installed game's package/version; preferences remain scoped by game version. */
    @Synchronized
    fun selectGame(game: InstalledGameInfo?, requestedPackageName: String = prefs.load().activePackageName) {
        activePackageName = game?.packageName?.takeIf { it.isNotBlank() }
            ?: requestedPackageName.ifBlank { "unknown-game" }
        activeVersionName = game?.versionName?.takeIf { it.isNotBlank() }
            ?: resolvePackageVersion(activePackageName)
    }

    val modsDir: File get() = currentStorageLocation().modsDirectory
    val cacheDir: File get() = currentStorageLocation().translatedDirectory
    val prefsDir: File get() = currentStorageLocation().preferencesDirectory

    fun storageLocation(): ModStorageLocation = currentStorageLocation()

    @Synchronized
    fun findBtdModHelper(): File? = modsDir.listFiles()?.firstOrNull { file ->
        file.isFile && file.name.equals(BTD_MOD_HELPER_DLL_NAME, ignoreCase = true)
    }

    @Synchronized
    private fun currentStorageLocation(): ModStorageLocation {
        var location = ModStorage.location(context, activePackageName, activeVersionName)
        try {
            prepareStorageLocation(location)
        } catch (sharedStorageError: Exception) {
            if (!location.usingSharedStorage) throw sharedStorageError
            location = ModStorage.privateLocation(context, activePackageName, activeVersionName)
            prepareStorageLocation(location)
        }
        return location
    }

    private fun prepareStorageLocation(location: ModStorageLocation) {
        val key = "${location.gameDirectory.absolutePath}|${location.preferencesDirectory.absolutePath}"
        if (key in preparedLayouts) return
        listOf(
            location.modsDirectory,
            location.translatedDirectory,
            location.preferencesDirectory
        ).forEach { directory ->
            check((directory.isDirectory || directory.mkdirs()) && directory.canWrite()) {
                "Could not create writable mod storage directory: ${directory.absolutePath}"
            }
        }
        migrateLegacyFiles(File(context.filesDir, "mods"), location.modsDirectory)
        migrateLegacyFiles(File(context.filesDir, "cache"), location.translatedDirectory)
        val privatePackageDirectory =
            ModStorage.privateLocation(context, activePackageName, activeVersionName).gameDirectory
        val previousPackageOnlyPrefs = File(privatePackageDirectory, "Prefs")
        val preferenceMigrationMarker = File(privatePackageDirectory, ".preferences-versioned-v1")
        if (activeVersionName != "unknown-version" && !preferenceMigrationMarker.exists()) {
            migrateLegacyFiles(File(context.filesDir, "prefs"), location.preferencesDirectory)
            migrateLegacyFiles(previousPackageOnlyPrefs, location.preferencesDirectory)
            runCatching {
                preferenceMigrationMarker.parentFile?.mkdirs()
                preferenceMigrationMarker.writeText(activeVersionName)
            }
        }

        // Carry forward files created by earlier builds that used package/version folders.
        val previousLocations = buildList {
            if (location.usingSharedStorage) {
                val sharedRoot = Environment.getExternalStorageDirectory()
                add(ModStorage.previousCombinedGameDirectory(sharedRoot, activePackageName, activeVersionName))
                add(ModStorage.previousGameDirectory(sharedRoot, activePackageName, activeVersionName))
            }
            add(ModStorage.previousCombinedGameDirectory(context.filesDir, activePackageName, activeVersionName))
            add(ModStorage.previousGameDirectory(context.filesDir, activePackageName, activeVersionName))
        }.distinctBy { it.absolutePath }
        previousLocations.forEach { previousGameDirectory ->
            migrateLegacyFiles(File(previousGameDirectory, "Mods"), location.modsDirectory)
            migrateLegacyFiles(File(previousGameDirectory, "Translated"), location.translatedDirectory)
            migrateLegacyFiles(File(previousGameDirectory, "Prefs"), location.preferencesDirectory)
        }

        if (location.usingSharedStorage) {
            // Preserve mods imported while the shared-storage permission was unavailable.
            // Preferences intentionally remain private and are never copied into public storage.
            val privateLocation = ModStorage.privateLocation(context, activePackageName, activeVersionName)
            migrateLegacyFiles(privateLocation.modsDirectory, location.modsDirectory)
            migrateLegacyFiles(privateLocation.translatedDirectory, location.translatedDirectory)
        }
        preparedLayouts.add(key)
    }

    private fun migrateLegacyFiles(source: File, destination: File) {
        if (!source.isDirectory || source.canonicalFile == destination.canonicalFile) return
        source.walkTopDown().filter { it.isFile }.forEach { oldFile ->
            val newFile = File(destination, oldFile.relativeTo(source).path)
            if (!newFile.exists()) {
                runCatching {
                    newFile.parentFile?.mkdirs()
                    oldFile.copyTo(newFile, overwrite = false)
                }
            }
        }
    }

    private fun resolvePackageVersion(packageName: String): String {
        if (packageName.isBlank() || packageName == "unknown-game") return "unknown-version"
        val packageInfo = runCatching {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                context.packageManager.getPackageInfo(
                    packageName,
                    PackageManager.PackageInfoFlags.of(0)
                )
            } else {
                @Suppress("DEPRECATION")
                context.packageManager.getPackageInfo(packageName, 0)
            }
        }.getOrNull()
        return packageInfo?.versionName?.takeIf { it.isNotBlank() } ?: "unknown-version"
    }

    fun listMods(): List<InstalledMod> {
        val disabled = prefs.disabledModIds(activeModScope)
        val files = modsDir.listFiles { f ->
            f.isFile && !f.name.startsWith(".") && f.name.endsWith(".dll", ignoreCase = true)
        }
            ?.sortedBy { it.name.lowercase() }
            ?: emptyList()
        return files.map { file ->
            val inspection = NativeBridge.inspectMod(file.absolutePath)
            val hashPrefix = inspection.sha256.take(16)
            val has64 = hashPrefix.isNotEmpty() && File(cacheDir, "${hashPrefix}_arm64.dmod").exists()
            val has32 = hashPrefix.isNotEmpty() && File(cacheDir, "${hashPrefix}_arm32.dmod").exists()
            InstalledMod(
                id = file.name,
                fileName = file.name,
                filePath = file.absolutePath,
                sizeBytes = file.length(),
                enabled = file.name !in disabled,
                inspection = inspection,
                cachedArm64 = has64,
                cachedArm32 = has32
            )
        }
    }

    fun importMod(uri: Uri): Result<InstalledMod> = runCatching {
        val rawName = resolveDisplayName(uri) ?: "imported_${System.currentTimeMillis()}.dll"
        val safeName = rawName.replace(Regex("[^A-Za-z0-9._-]"), "_").let {
            if (it.endsWith(".dll", ignoreCase = true)) it else "$it.dll"
        }
        val dest = File(modsDir, safeName)
        context.contentResolver.openInputStream(uri)?.use { input ->
            FileOutputStream(dest).use { output -> input.copyTo(output) }
        } ?: error("Could not read selected file")

        val inspection = NativeBridge.inspectMod(dest.absolutePath)
        if (!inspection.ok) {
            dest.delete()
            error("Not a valid .NET MelonLoader DLL: ${inspection.error}")
        }
        InstalledMod(
            id = dest.name,
            fileName = dest.name,
            filePath = dest.absolutePath,
            sizeBytes = dest.length(),
            enabled = true,
            inspection = inspection
        )
    }

    /** Save a catalog download through the same native .NET/BTD6 validation as local imports. */
    @Synchronized
    fun importDownloadedMod(fileName: String, bytes: ByteArray): Result<InstalledMod> = runCatching {
        require(bytes.isNotEmpty()) { "Downloaded file is empty" }
        require(bytes.size <= 96 * 1024 * 1024) { "Downloaded DLL exceeds the 96 MB limit" }
        val rawName = fileName.substringAfterLast('/').substringAfterLast('\\')
        val safeName = rawName.replace(Regex("[^A-Za-z0-9._-]"), "_")
            .take(180)
            .takeIf { it.isNotBlank() && it != ".dll" }
            ?.let { if (it.endsWith(".dll", ignoreCase = true)) "${it.dropLast(4)}.dll" else "$it.dll" }
            ?: "downloaded_mod.dll"
        val directory = modsDir
        val baseName = safeName.removeSuffix(".dll")
        var destination = File(directory, safeName)
        var duplicate = 2
        while (destination.exists()) {
            destination = File(directory, "${baseName}_$duplicate.dll")
            duplicate++
        }

        val temporary = File(directory, ".${destination.name}.${System.nanoTime()}.pending.dll")
        try {
            FileOutputStream(temporary).use { output ->
                output.write(bytes)
                output.fd.sync()
            }
            val inspection = NativeBridge.inspectMod(temporary.absolutePath)
            if (!inspection.ok) {
                error("Not a valid .NET MelonLoader DLL: ${inspection.error}")
            }
            check(temporary.renameTo(destination)) { "Could not save the validated DLL to mod storage" }
            InstalledMod(
                id = destination.name,
                fileName = destination.name,
                filePath = destination.absolutePath,
                sizeBytes = destination.length(),
                enabled = true,
                inspection = inspection
            )
        } finally {
            temporary.delete()
        }
    }

    /** Keep the automatic helper setup idempotent if a copy appears while GitHub is queried. */
    @Synchronized
    fun installBtdModHelperIfMissing(download: BtdModDownload): Result<InstalledMod?> = runCatching {
        require(download.fileName.equals(BTD_MOD_HELPER_DLL_NAME, ignoreCase = true)) {
            "Unexpected BTD Mod Helper release asset: ${download.fileName}"
        }
        if (findBtdModHelper() != null) {
            null
        } else {
            importDownloadedMod(download.fileName, download.bytes).getOrThrow()
        }
    }

    fun setEnabled(mod: InstalledMod, enabled: Boolean) {
        prefs.setModEnabled(mod.id, enabled, activeModScope)
    }

    fun deleteMod(mod: InstalledMod): Boolean {
        val hashPrefix = mod.inspection.sha256.take(16)
        if (hashPrefix.isNotEmpty()) {
            listOf("arm64", "arm32").forEach { arch ->
                File(cacheDir, "${hashPrefix}_${arch}.dmod").delete()
                File(cacheDir, "${hashPrefix}_${arch}.so").delete()
            }
        }
        return File(mod.filePath).delete()
    }

    fun compileMod(mod: InstalledMod, arch: TargetArch, emitElf: Boolean, includeDisasm: Boolean): TranslationReport {
        val hashPrefix = mod.inspection.sha256.take(16).ifBlank { mod.id.removeSuffix(".dll") }
        val dmodPath = File(cacheDir, "${hashPrefix}_${arch.cliName}.dmod").absolutePath
        val elfPath = if (emitElf) File(cacheDir, "${hashPrefix}_${arch.cliName}.so").absolutePath else ""
        return NativeBridge.translateMod(mod.filePath, arch.cliName, dmodPath, elfPath, includeDisasm)
    }

    fun enabledModPaths(): List<String> {
        val disabled = prefs.disabledModIds(activeModScope)
        return modsDir.listFiles { f ->
            f.isFile && !f.name.startsWith(".") && f.name.endsWith(".dll", ignoreCase = true)
        }
            ?.filter { it.name !in disabled }
            ?.map { it.absolutePath }
            ?.sorted()
            ?: emptyList()
    }

    fun clearCache() {
        cacheDir.listFiles()?.forEach { it.delete() }
    }

    private fun resolveDisplayName(uri: Uri): String? {
        context.contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { c ->
            if (c.moveToFirst()) return c.getString(0)
        }
        return uri.lastPathSegment?.substringAfterLast('/')
    }
}
