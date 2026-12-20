package com.dartloader.launcher.game

import android.annotation.SuppressLint
import android.app.Activity
import android.content.Context
import android.content.ContextWrapper
import android.content.pm.ApplicationInfo
import android.content.pm.PackageManager
import android.content.res.AssetManager
import android.content.res.Resources
import android.os.Build
import com.dartloader.launcher.data.InstalledGameInfo
import dalvik.system.PathClassLoader
import java.io.File

/**
 * Bundles the ClassLoader, merged AssetManager/Resources (covering base + split APKs),
 * and overridden ApplicationInfo pointing Unity at unmodified BTD6 assets and native libs
 * while keeping writable app storage (`filesDir`, `cacheDir`, `externalFilesDir`) inside
 * DartLoader's own sandbox.
 */
data class GameEnvironment(
    val game: InstalledGameInfo,
    val extractedLibs: ExtractedLibs,
    val gameClassLoader: ClassLoader,
    val gameAssets: AssetManager,
    val gameResources: Resources,
    val gameAppInfo: ApplicationInfo
)

object GameEnvironmentBuilder {
    @SuppressLint("DiscouragedPrivateApi")
    fun build(hostContext: Context, game: InstalledGameInfo, libs: ExtractedLibs): GameEnvironment {
        val dexPaths = game.allApkPaths.joinToString(File.pathSeparator)
        val nativePaths = listOfNotNull(
            libs.directory.absolutePath,
            game.nativeLibraryDir,
            hostContext.applicationInfo.nativeLibraryDir
        ).distinct().joinToString(File.pathSeparator)

        NativeThreadUnityPlayerBridge.install(hostContext)
        (hostContext as? Activity)?.let(NativeThreadUnityPlayerBridge::setCurrentActivity)

        // Try createPackageContext first for optimal Android ART resource/split registration
        val pkgCtx = runCatching {
            hostContext.createPackageContext(
                game.packageName,
                Context.CONTEXT_INCLUDE_CODE or Context.CONTEXT_IGNORE_SECURITY
            )
        }.getOrNull()

        // The host APK includes a tiny system-loader UnityPlayer shim for JNI-created threads.
        // Prefer BTD6's real Unity classes here so UnityPlayer, NativeLoader, and their helpers
        // all retain one game-owned class identity.
        val classLoader = GamePathClassLoader(dexPaths, nativePaths, hostContext.classLoader)

        val resources: Resources
        val assets: AssetManager
        if (pkgCtx != null && pkgCtx.resources != null && pkgCtx.assets != null) {
            assets = pkgCtx.assets
            resources = pkgCtx.resources
        } else {
            val am = AssetManager::class.java.getDeclaredConstructor().newInstance()
            val addAssetPath = AssetManager::class.java.getMethod("addAssetPath", String::class.java)
            for (apk in game.allApkPaths) {
                addAssetPath.invoke(am, apk)
            }
            val hostRes = hostContext.resources
            @Suppress("DEPRECATION")
            resources = Resources(am, hostRes.displayMetrics, hostRes.configuration)
            assets = am
        }

        val packageManager = hostContext.packageManager
        val originalGameAppInfo = try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                packageManager.getApplicationInfo(
                    game.packageName,
                    PackageManager.ApplicationInfoFlags.of(PackageManager.GET_META_DATA.toLong())
                )
            } else {
                @Suppress("DEPRECATION")
                packageManager.getApplicationInfo(game.packageName, PackageManager.GET_META_DATA)
            }
        } catch (e: PackageManager.NameNotFoundException) {
            throw IllegalStateException("Could not read ApplicationInfo for ${game.packageName}", e)
        }

        val hostAppInfo = hostContext.applicationInfo
        val appInfo = ApplicationInfo(originalGameAppInfo).apply {
            packageName = game.packageName
            sourceDir = game.baseApkPath
            publicSourceDir = game.baseApkPath
            splitSourceDirs = game.splitApkPaths.toTypedArray().ifEmpty { null }
            splitPublicSourceDirs = game.splitApkPaths.toTypedArray().ifEmpty { null }
            nativeLibraryDir = libs.directory.absolutePath
            // Keep all writable app data paths inside DartLoader's own sandbox.
            dataDir = hostAppInfo.dataDir
            deviceProtectedDataDir = hostAppInfo.deviceProtectedDataDir
        }

        return GameEnvironment(
            game = game,
            extractedLibs = libs,
            gameClassLoader = classLoader,
            gameAssets = assets,
            gameResources = resources,
            gameAppInfo = appInfo
        )
    }
}

/** Loads Unity classes from BTD6 before delegating to the host/system loaders. */
private class GamePathClassLoader(
    dexPath: String,
    librarySearchPath: String,
    parent: ClassLoader
) : PathClassLoader(dexPath, librarySearchPath, parent) {
    override fun loadClass(name: String, resolve: Boolean): Class<*> {
        if (!name.startsWith(UNITY_PLAYER_PACKAGE_PREFIX)) {
            return super.loadClass(name, resolve)
        }

        synchronized(this) {
            findLoadedClass(name)?.let { return it }
            try {
                val gameClass = findClass(name)
                if (resolve) resolveClass(gameClass)
                return gameClass
            } catch (_: ClassNotFoundException) {
                // Preserve normal delegation for Unity package classes absent from this APK.
            }
        }
        return super.loadClass(name, resolve)
    }

    private companion object {
        const val UNITY_PLAYER_PACKAGE_PREFIX = "com.unity3d.player."
    }
}

class GameContextWrapper(
    base: Context,
    private val env: GameEnvironment
) : ContextWrapper(base) {
    // FirebaseApp retains getApplicationContext() and discovers component metadata from it. Keep
    // that context package-aware instead of handing Firebase DartLoader's Application/manifest.
    override fun getApplicationContext(): Context = this
    override fun getClassLoader(): ClassLoader = env.gameClassLoader
    override fun getPackageName(): String = env.game.packageName
    override fun getAssets(): AssetManager = env.gameAssets
    override fun getResources(): Resources = env.gameResources
    override fun getApplicationInfo(): ApplicationInfo = env.gameAppInfo
    override fun getPackageCodePath(): String = env.game.baseApkPath
    override fun getPackageResourcePath(): String = env.game.baseApkPath
}
