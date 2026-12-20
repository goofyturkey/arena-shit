package com.dartloader.launcher

import android.app.Application
import com.dartloader.launcher.nativebridge.NativeBridge
import java.io.File

class DartLoaderApp : Application() {
    override fun onCreate() {
        super.onCreate()
        ensureWorkspaceDirs()
        NativeBridge.ensureLoaded()
    }

    private fun ensureWorkspaceDirs() {
        listOf("mods", "cache", "prefs", "logs", "copied_libs").forEach { name ->
            File(filesDir, name).mkdirs()
        }
    }
}
