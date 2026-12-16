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

    fun disabledModIds(): Set<String> =
        prefs.getStringSet("disabled_mods", emptySet())?.toSet() ?: emptySet()

    fun setModEnabled(id: String, enabled: Boolean) {
        val next = disabledModIds().toMutableSet()
        if (enabled) next.remove(id) else next.add(id)
        prefs.edit().putStringSet("disabled_mods", next).apply()
    }
}
