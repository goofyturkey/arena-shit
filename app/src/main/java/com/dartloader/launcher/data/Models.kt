package com.dartloader.launcher.data

enum class GameVariant(val label: String, val packageName: String) {
    PLAY_STORE("Bloons TD 6 (Google Play)", "com.ninjakiwi.bloonstd6"),
    NETFLIX("Bloons TD 6 (Netflix)", "com.ninjakiwi.bloonstd6netflix"),
    CUSTOM("Custom Package", "")
}

enum class TargetArch(val cliName: String, val abi: String, val label: String) {
    ARM64("arm64", "arm64-v8a", "ARM64 (AArch64)"),
    ARM32("arm32", "armeabi-v7a", "ARM32 (ARMv7-A)")
}

data class InstalledGameInfo(
    val packageName: String,
    val versionName: String,
    val versionCode: Long,
    val baseApkPath: String,
    val splitApkPaths: List<String>,
    val nativeLibraryDir: String?,
    val availableAbis: List<String>,
    val selectedAbi: String?,
    val hasUnityLib: Boolean,
    val hasIl2CppLib: Boolean,
    val hasMainLib: Boolean,
    val metadataVersion: Int? = null
) {
    val allApkPaths: List<String> get() = listOf(baseApkPath) + splitApkPaths
}

data class HarmonyPatchInfo(
    val patchClass: String,
    val patchMethod: String,
    val kind: String,
    val targetType: String,
    val targetMethod: String,
    val priority: Int = 400
)

data class ModInspection(
    val ok: Boolean,
    val error: String = "",
    val assemblyName: String = "",
    val assemblyVersion: String = "",
    val runtimeVersion: String = "",
    val sha256: String = "",
    val isPe32Plus: Boolean = false,
    val usesBtdModHelper: Boolean = false,
    val mainModType: String = "",
    val melonFound: Boolean = false,
    val name: String = "",
    val version: String = "",
    val author: String = "",
    val downloadLink: String = "",
    val priority: Int = 0,
    val targetsBtd6: Boolean = true,
    val isUniversal: Boolean = false,
    val dependencies: List<String> = emptyList(),
    val lifecycleHooks: List<String> = emptyList(),
    val harmonyPatches: List<HarmonyPatchInfo> = emptyList(),
    val assemblyRefs: List<String> = emptyList(),
    val typeCount: Int = 0,
    val methodCount: Int = 0,
    val warnings: List<String> = emptyList()
)

data class InstalledMod(
    val id: String,
    val fileName: String,
    val filePath: String,
    val sizeBytes: Long,
    val enabled: Boolean,
    val inspection: ModInspection,
    val cachedArm64: Boolean = false,
    val cachedArm32: Boolean = false
) {
    val displayName: String
        get() = inspection.name.ifBlank { fileName.removeSuffix(".dll") }
}

data class CompiledMethodReport(
    val index: Int,
    val name: String,
    val fullName: String,
    val symbol: String,
    val compiled: Boolean,
    val hasUnsupportedOpcodes: Boolean,
    val ilInsnCount: Int,
    val supportedIlCount: Int,
    val argc: Int,
    val frameSize: Int,
    val returnType: String,
    val codeBytes: Int,
    val linkedOffset: Int,
    val thunkBytes: Int,
    val cil: List<String>,
    val asm: List<String>
)

data class DiagnosticItem(
    val severity: String,
    val method: String,
    val ilOffset: Int,
    val message: String
)

data class TranslationReport(
    val ok: Boolean,
    val error: String = "",
    val arch: String = "arm64",
    val androidAbi: String = "arm64-v8a",
    val modName: String = "",
    val modVersion: String = "",
    val modAuthor: String = "",
    val compiledMethods: Int = 0,
    val skippedMethods: Int = 0,
    val totalIlInsns: Int = 0,
    val supportedIlInsns: Int = 0,
    val coveragePercent: Double = 0.0,
    val textBytes: Int = 0,
    val stringCount: Int = 0,
    val callSiteCount: Int = 0,
    val fieldSiteCount: Int = 0,
    val harmonyPatches: List<HarmonyPatchInfo> = emptyList(),
    val methods: List<CompiledMethodReport> = emptyList(),
    val userStrings: List<String> = emptyList(),
    val diagnostics: List<DiagnosticItem> = emptyList()
)

data class RuntimeModStatus(
    val name: String,
    val version: String,
    val author: String,
    val loadedExecutable: Boolean,
    val compiledMethods: Int,
    val textBytes: Int,
    val coveragePercent: Double,
    val hooksInstalled: Int,
    val hooksPending: Int,
    val error: String
)

data class LogEntry(
    val seq: Long,
    val level: String,
    val tag: String,
    val message: String
)

data class RuntimeStatus(
    val version: String = "",
    val hostArch: String = "",
    val hostAbi: String = "",
    val safeMode: Boolean = false,
    val il2cppAttached: Boolean = false,
    val il2cppStatus: String = "detached",
    val activeHooks: Int = 0,
    val mods: List<RuntimeModStatus> = emptyList(),
    val logs: List<LogEntry> = emptyList()
)

data class MetadataSummary(
    val valid: Boolean,
    val version: Int = 0,
    val stringLiteralCount: Int = 0,
    val typeDefsCount: Int = 0,
    val error: String = ""
)

data class LauncherSettings(
    val variant: GameVariant = GameVariant.PLAY_STORE,
    val customPackageName: String = "",
    val safeMode: Boolean = false,
    val autoLaunch: Boolean = false,
    val emitAotElf: Boolean = true,
    val inspectArch: TargetArch = TargetArch.ARM64,
    val precompileOnLaunch: Boolean = true
) {
    val activePackageName: String
        get() = if (variant == GameVariant.CUSTOM) customPackageName.trim() else variant.packageName
}
