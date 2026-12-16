package com.dartloader.launcher.nativebridge

import android.util.Log
import com.dartloader.launcher.data.CompiledMethodReport
import com.dartloader.launcher.data.DiagnosticItem
import com.dartloader.launcher.data.HarmonyPatchInfo
import com.dartloader.launcher.data.LogEntry
import com.dartloader.launcher.data.MetadataSummary
import com.dartloader.launcher.data.ModInspection
import com.dartloader.launcher.data.RuntimeModStatus
import com.dartloader.launcher.data.RuntimeStatus
import com.dartloader.launcher.data.TranslationReport
import org.json.JSONArray
import org.json.JSONObject

object NativeBridge {
    private const val TAG = "DartLoader/NativeBridge"

    @Volatile
    var isLoaded: Boolean = false
        private set

    @Volatile
    var loadError: String? = null
        private set

    fun ensureLoaded(): Boolean {
        if (isLoaded) return true
        return synchronized(this) {
            if (isLoaded) return@synchronized true
            try {
                System.loadLibrary("dartloader")
                isLoaded = true
                loadError = null
                true
            } catch (t: Throwable) {
                loadError = t.message ?: t.javaClass.simpleName
                Log.e(TAG, "Failed to load libdartloader.so", t)
                false
            }
        }
    }

    external fun nativeGetVersion(): String
    external fun nativeGetHostAbi(): String
    external fun nativeConfigure(
        modsDir: String,
        cacheDir: String,
        prefsDir: String,
        safeMode: Boolean,
        emitAotElf: Boolean
    )
    external fun nativeInspectMod(dllPath: String): String
    external fun nativeTranslateMod(
        dllPath: String,
        archStr: String,
        outDmodPath: String,
        outElfPath: String,
        includeDisasm: Boolean
    ): String
    external fun nativeAttachIl2Cpp(libIl2CppPath: String): Boolean
    external fun nativeLoadMods(dllPaths: Array<String>): Boolean
    external fun nativeDispatchInitialize()
    external fun nativeDispatchLateInitialize()
    external fun nativeDispatchUpdate()
    external fun nativeDispatchSceneLoaded(buildIndex: Int, sceneName: String)
    external fun nativeDispatchQuit()
    external fun nativeGetStatusJson(): String
    external fun nativeClearLogs()
    external fun nativeInspectMetadata(metadataPath: String): String

    fun version(): String = if (ensureLoaded()) nativeGetVersion() else "unloaded"
    fun hostAbi(): String = if (ensureLoaded()) nativeGetHostAbi() else android.os.Build.SUPPORTED_ABIS.firstOrNull() ?: "arm64-v8a"

    fun inspectMod(dllPath: String): ModInspection {
        if (!ensureLoaded()) {
            return ModInspection(ok = false, error = "Native library unavailable: $loadError")
        }
        val raw = nativeInspectMod(dllPath)
        val obj = JSONObject(raw)
        if (!obj.optBoolean("ok", true)) {
            return ModInspection(ok = false, error = obj.optString("error", "Unknown parse error"))
        }
        val melon = obj.optJSONObject("melon") ?: JSONObject()
        return ModInspection(
            ok = true,
            assemblyName = obj.optString("assemblyName"),
            assemblyVersion = obj.optString("assemblyVersion"),
            runtimeVersion = obj.optString("runtimeVersion"),
            sha256 = obj.optString("sha256"),
            isPe32Plus = obj.optBoolean("isPe32Plus"),
            usesBtdModHelper = obj.optBoolean("usesBtdModHelper"),
            mainModType = obj.optString("mainModType"),
            melonFound = melon.optBoolean("found"),
            name = melon.optString("name").ifBlank { obj.optString("assemblyName") },
            version = melon.optString("version"),
            author = melon.optString("author"),
            downloadLink = melon.optString("downloadLink"),
            priority = melon.optInt("priority", 0),
            targetsBtd6 = melon.optBoolean("targetsBtd6", true),
            isUniversal = melon.optBoolean("isUniversal", false),
            dependencies = melon.optJSONArray("dependencies").toStringList(),
            lifecycleHooks = obj.optJSONArray("lifecycleHooks").toStringList(),
            harmonyPatches = parsePatches(obj.optJSONArray("harmonyPatches")),
            assemblyRefs = obj.optJSONArray("assemblyRefs").toStringList(),
            typeCount = obj.optInt("typeCount"),
            methodCount = obj.optInt("methodCount"),
            warnings = obj.optJSONArray("warnings").toStringList()
        )
    }

    fun translateMod(
        dllPath: String,
        arch: String,
        outDmodPath: String = "",
        outElfPath: String = "",
        includeDisasm: Boolean = true
    ): TranslationReport {
        if (!ensureLoaded()) {
            return TranslationReport(ok = false, error = "Native library unavailable: $loadError")
        }
        val obj = JSONObject(nativeTranslateMod(dllPath, arch, outDmodPath, outElfPath, includeDisasm))
        if (!obj.optBoolean("ok", false)) {
            return TranslationReport(ok = false, error = obj.optString("error", "Translation failed"))
        }
        val methodsArr = obj.optJSONArray("methods") ?: JSONArray()
        val methods = buildList {
            for (i in 0 until methodsArr.length()) {
                val m = methodsArr.getJSONObject(i)
                add(
                    CompiledMethodReport(
                        index = m.optInt("index"),
                        name = m.optString("name"),
                        fullName = m.optString("fullName"),
                        symbol = m.optString("symbol"),
                        compiled = m.optBoolean("compiled"),
                        hasUnsupportedOpcodes = m.optBoolean("hasUnsupportedOpcodes"),
                        ilInsnCount = m.optInt("ilInsnCount"),
                        supportedIlCount = m.optInt("supportedIlCount"),
                        argc = m.optInt("argc"),
                        frameSize = m.optInt("frameSize"),
                        returnType = m.optString("returnType"),
                        codeBytes = m.optInt("codeBytes"),
                        linkedOffset = m.optInt("linkedOffset"),
                        thunkBytes = m.optInt("thunkBytes"),
                        cil = m.optJSONArray("cil").toStringList(),
                        asm = m.optJSONArray("asm").toStringList()
                    )
                )
            }
        }
        val diagArr = obj.optJSONArray("diagnostics") ?: JSONArray()
        val diags = buildList {
            for (i in 0 until diagArr.length()) {
                val d = diagArr.getJSONObject(i)
                add(
                    DiagnosticItem(
                        severity = d.optString("severity", "info"),
                        method = d.optString("method"),
                        ilOffset = d.optInt("ilOffset"),
                        message = d.optString("message")
                    )
                )
            }
        }
        return TranslationReport(
            ok = true,
            arch = obj.optString("arch", arch),
            androidAbi = obj.optString("androidAbi"),
            modName = obj.optString("modName"),
            modVersion = obj.optString("modVersion"),
            modAuthor = obj.optString("modAuthor"),
            compiledMethods = obj.optInt("compiledMethods"),
            skippedMethods = obj.optInt("skippedMethods"),
            totalIlInsns = obj.optInt("totalIlInsns"),
            supportedIlInsns = obj.optInt("supportedIlInsns"),
            coveragePercent = obj.optDouble("coveragePercent", 0.0),
            textBytes = obj.optInt("textBytes"),
            stringCount = obj.optInt("stringCount"),
            callSiteCount = obj.optInt("callSiteCount"),
            fieldSiteCount = obj.optInt("fieldSiteCount"),
            harmonyPatches = parsePatches(obj.optJSONArray("harmonyPatches")),
            methods = methods,
            userStrings = obj.optJSONArray("userStrings").toStringList(),
            diagnostics = diags
        )
    }

    fun getStatus(): RuntimeStatus {
        if (!ensureLoaded()) return RuntimeStatus()
        val obj = JSONObject(nativeGetStatusJson())
        val modsArr = obj.optJSONArray("mods") ?: JSONArray()
        val mods = buildList {
            for (i in 0 until modsArr.length()) {
                val m = modsArr.getJSONObject(i)
                add(
                    RuntimeModStatus(
                        name = m.optString("name"),
                        version = m.optString("version"),
                        author = m.optString("author"),
                        loadedExecutable = m.optBoolean("loadedExecutable"),
                        compiledMethods = m.optInt("compiledMethods"),
                        textBytes = m.optInt("textBytes"),
                        coveragePercent = m.optDouble("coveragePercent"),
                        hooksInstalled = m.optInt("hooksInstalled"),
                        hooksPending = m.optInt("hooksPending"),
                        error = m.optString("error")
                    )
                )
            }
        }
        val logsArr = obj.optJSONArray("logs") ?: JSONArray()
        val logs = buildList {
            for (i in 0 until logsArr.length()) {
                val l = logsArr.getJSONObject(i)
                add(
                    LogEntry(
                        seq = l.optLong("seq"),
                        level = l.optString("level", "INFO"),
                        tag = l.optString("tag"),
                        message = l.optString("message")
                    )
                )
            }
        }
        return RuntimeStatus(
            version = obj.optString("version"),
            hostArch = obj.optString("hostArch"),
            hostAbi = obj.optString("hostAbi"),
            safeMode = obj.optBoolean("safeMode"),
            il2cppAttached = obj.optBoolean("il2cppAttached"),
            il2cppStatus = obj.optString("il2cppStatus"),
            activeHooks = obj.optInt("activeHooks"),
            mods = mods,
            logs = logs
        )
    }

    fun inspectMetadata(path: String): MetadataSummary {
        if (!ensureLoaded()) return MetadataSummary(valid = false, error = loadError ?: "unloaded")
        val obj = JSONObject(nativeInspectMetadata(path))
        return MetadataSummary(
            valid = obj.optBoolean("valid"),
            version = obj.optInt("version"),
            stringLiteralCount = obj.optInt("stringLiteralCount"),
            typeDefsCount = obj.optInt("typeDefsCount"),
            error = obj.optString("error")
        )
    }

    private fun parsePatches(arr: JSONArray?): List<HarmonyPatchInfo> {
        if (arr == null) return emptyList()
        return buildList {
            for (i in 0 until arr.length()) {
                val p = arr.getJSONObject(i)
                add(
                    HarmonyPatchInfo(
                        patchClass = p.optString("patchClass"),
                        patchMethod = p.optString("patchMethod"),
                        kind = p.optString("kind"),
                        targetType = p.optString("targetType"),
                        targetMethod = p.optString("targetMethod"),
                        priority = p.optInt("priority", 400)
                    )
                )
            }
        }
    }

    private fun JSONArray?.toStringList(): List<String> {
        if (this == null) return emptyList()
        return buildList(length()) {
            for (i in 0 until length()) add(optString(i))
        }
    }
}
