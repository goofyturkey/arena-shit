package com.dartloader.launcher.data

import android.content.Context
import android.net.Uri
import android.provider.OpenableColumns
import com.dartloader.launcher.nativebridge.NativeBridge
import java.io.File
import java.io.FileOutputStream

class ModRepository(
    private val context: Context,
    private val prefs: PreferencesStore
) {
    val modsDir: File get() = File(context.filesDir, "mods").apply { mkdirs() }
    val cacheDir: File get() = File(context.filesDir, "cache").apply { mkdirs() }
    val prefsDir: File get() = File(context.filesDir, "prefs").apply { mkdirs() }

    fun listMods(): List<InstalledMod> {
        val disabled = prefs.disabledModIds()
        val files = modsDir.listFiles { f -> f.isFile && f.name.endsWith(".dll", ignoreCase = true) }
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

    fun setEnabled(mod: InstalledMod, enabled: Boolean) {
        prefs.setModEnabled(mod.id, enabled)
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
        val disabled = prefs.disabledModIds()
        return modsDir.listFiles { f -> f.isFile && f.name.endsWith(".dll", ignoreCase = true) }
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
