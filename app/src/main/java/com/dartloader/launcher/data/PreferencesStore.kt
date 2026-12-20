package com.dartloader.launcher.data

import android.content.Context

class PreferencesStore(context: Context) {
    private val prefs = context.getSharedPreferences("dartloader_prefs", Context.MODE_PRIVATE)

    fun load(): LauncherSettings {
        val variantName = prefs.getString("variant", GameVariant.PLAY_STORE.name)
        val variant = runCatching { GameVariant.valueOf(variantName ?: "") }.getOrDefault(GameVariant.PLAY_STORE)
        val archName = prefs.getString("inspect_arch", TargetArch.ARM64.name)
        val arch = runCatching { TargetArch.valueOf(archName ?: "") }.getOrDefault(TargetArch.ARM64)
        return LauncherSettings(
            variant = variant,
            customPackageName = prefs.getString("custom_pkg", "") ?: "",
            safeMode = prefs.getBoolean("safe_mode", false),
            autoLaunch = prefs.getBoolean("auto_launch", false),
            emitAotElf = prefs.getBoolean("emit_aot_elf", true),
            inspectArch = arch,
            precompileOnLaunch = prefs.getBoolean("precompile_on_launch", true)
        )
    }

    fun save(settings: LauncherSettings) {
        prefs.edit()
            .putString("variant", settings.variant.name)
            .putString("custom_pkg", settings.customPackageName)
            .putBoolean("safe_mode", settings.safeMode)
            .putBoolean("auto_launch", settings.autoLaunch)
            .putBoolean("emit_aot_elf", settings.emitAotElf)
            .putString("inspect_arch", settings.inspectArch.name)
            .putBoolean("precompile_on_launch", settings.precompileOnLaunch)
            .apply()
    }

    fun disabledModIds(scope: String? = null): Set<String> {
        val key = disabledModsKey(scope)
        if (scope.isNullOrBlank()) {
            return prefs.getStringSet(key, emptySet())?.toSet() ?: emptySet()
        }
        if (prefs.contains(key)) return prefs.getStringSet(key, emptySet())?.toSet() ?: emptySet()

        // Seed each game's first version-specific set from the pre-folder global preference.
        val legacy = prefs.getStringSet("disabled_mods", emptySet())?.toSet() ?: emptySet()
        prefs.edit().putStringSet(key, legacy).apply()
        return legacy
    }

    fun setModEnabled(id: String, enabled: Boolean, scope: String? = null) {
        val key = disabledModsKey(scope)
        val next = disabledModIds(scope).toMutableSet()
        if (enabled) next.remove(id) else next.add(id)
        prefs.edit().putStringSet(key, next).apply()
    }

    private fun disabledModsKey(scope: String?): String =
        if (scope.isNullOrBlank()) "disabled_mods"
        else "disabled_mods.${scope.replace(Regex("[^A-Za-z0-9._-]"), "_")}"
}
