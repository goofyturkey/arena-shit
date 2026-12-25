package com.dartloader.launcher.game

import android.app.Activity
import android.app.Application
import android.content.Context
import android.content.Intent
import android.content.pm.ApplicationInfo
import android.content.pm.PackageManager
import android.content.res.AssetManager
import android.content.res.Configuration
import android.content.res.Resources
import android.graphics.Color
import android.graphics.Typeface
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.util.Log
import android.util.Printer
import android.view.Choreographer
import android.view.Gravity
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.view.Window
import android.view.WindowManager
import android.widget.Button
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import com.dartloader.launcher.BuildConfig
import com.dartloader.launcher.MainActivity
import com.dartloader.launcher.data.CrashSentinel
import com.dartloader.launcher.data.ModRepository
import com.dartloader.launcher.data.PreferencesStore
import com.dartloader.launcher.nativebridge.NativeBridge
import java.lang.reflect.InvocationTargetException
import java.lang.reflect.Method
import java.lang.reflect.Modifier
import java.util.concurrent.atomic.AtomicInteger

/**
 * Geode-style host activity running in the isolated `:game` process.
 *
 * Loads the unmodified Bloons TD 6 APK (DEX, split-APK assets, and native `libmain.so` /
 * `libunity.so` / `libil2cpp.so`), initializes `libdartloader.so`, translates and maps enabled
 * MelonLoader `.dll` mods into native ARM64 or ARM32 code, attaches to `libil2cpp.so`, installs
 * Harmony patches, and hosts Unity's `UnityPlayer` (or Unity 6 `UnityPlayerForActivityOrService`)
 * view inside this activity.
 */
class GameHostActivity : Activity(), Choreographer.FrameCallback {
    companion object {
        private const val TAG = "DartLoader/GameHost"
        private const val UNITY_NATIVE_LOADER_CLASS = "com.unity3d.player.NativeLoader"
        private const val CRASHLYTICS_REQUIRE_BUILD_ID =
            "com.google.firebase.crashlytics.RequireBuildId"
        private const val LEGACY_CRASHLYTICS_REQUIRE_BUILD_ID = "com.crashlytics.RequireBuildId"
        const val EXTRA_SAFE_MODE = "extra_safe_mode"
        const val EXTRA_PACKAGE_NAME = "extra_package_name"

        private val UNITY_PLAYER_CLASSES = listOf(
            "com.unity3d.player.UnityPlayerForActivityOrService",
            "com.unity3d.player.UnityPlayer"
        )
    }

    private lateinit var sentinel: CrashSentinel
    private var gameEnv: GameEnvironment? = null
    private var unityPlayer: Any? = null
    private var unityClass: Class<*>? = null
    private var hostView: View? = null
    private var frameLoopActive = false
    private var runtimeBooted = false
    private var il2cppAttached = false
    private var extractedIl2CppPath: String = ""
    private val mainHandler = Handler(Looper.getMainLooper())
    private var attachAttempts = 0
    private var unityHandlerMessageTracing = false
    private var unityMainLooperMessageTracing = false
    private var unityMainLooper: Looper? = null
    private val unityMainMessageCount = AtomicInteger()
    @Volatile private var lastUnityMainDispatchLine: String? = null
    private val unityHandlerMessagePrinter = Printer { line ->
        if (line.startsWith(">>>>> Dispatching to") && line.contains("com.unity3d.player.")) {
            val message = "Main looper: $line"
            Log.d(TAG, message)
            if (::sentinel.isInitialized) sentinel.appendSessionLog("DEBUG", "UnityMessage", message)
        }
    }
    private val unityMainLooperMessagePrinter = Printer { line ->
        if (line.startsWith(">>>>> Dispatching to") && line.contains("com.unity3d.player.")) {
            lastUnityMainDispatchLine = line
            val count = unityMainMessageCount.incrementAndGet()
            if (count <= 32 || count % 60 == 0) {
                val message = "UnityMain looper #$count: $line"
                Log.d(TAG, message)
                if (::sentinel.isInitialized) sentinel.appendSessionLog("DEBUG", "UnityMainMessage", message)
            }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        requestWindowFeature(Window.FEATURE_NO_TITLE)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        super.onCreate(savedInstanceState)

        sentinel = CrashSentinel(this)
        sentinel.resetSessionLog()
        sentinel.markLaunchStarted()

        val prevHandler = Thread.getDefaultUncaughtExceptionHandler()
        Thread.setDefaultUncaughtExceptionHandler { thread, throwable ->
            sentinel.recordCrash("Uncaught exception on ${thread.name}: ${throwable.message}", throwable)
            prevHandler?.uncaughtException(thread, throwable)
        }

        val prefs = PreferencesStore(this)
        val settings = prefs.load()
        val safeMode = intent.getBooleanExtra(EXTRA_SAFE_MODE, settings.safeMode)
        val pkgName = intent.getStringExtra(EXTRA_PACKAGE_NAME)?.ifBlank { null }
            ?: settings.activePackageName

        showStatusOverlay("Booting DartLoader", "Locating $pkgName...")

        Thread({
            try {
                bootGame(pkgName, safeMode, settings.emitAotElf, prefs)
            } catch (t: Throwable) {
                Log.e(TAG, "Game host boot failed", t)
                sentinel.recordCrash("Boot failed: ${t.message}", t)
                mainHandler.post {
                    showErrorOverlay("Failed to launch Bloons TD 6", t)
                }
            }
        }, "DartLoader-Boot").start()
    }

    private fun logStep(msg: String) {
        Log.i(TAG, msg)
        sentinel.appendSessionLog("INFO", "GameHost", msg)
        mainHandler.post {
            if (unityPlayer == null) {
                showStatusOverlay("Booting DartLoader", msg)
            }
        }
    }

    private fun logDiagnostic(level: String, category: String, message: String) {
        if (::sentinel.isInitialized) sentinel.appendSessionLog(level, category, message)
        val line = "[$category] $message"
        when (level) {
            "ERROR" -> Log.e(TAG, line)
            "WARN" -> Log.w(TAG, line)
            "DEBUG" -> Log.d(TAG, line)
            else -> Log.i(TAG, line)
        }
    }

    @Suppress("DEPRECATION")
    private fun logGameManifest(packageName: String) {
        try {
            val appInfo = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                packageManager.getApplicationInfo(
                    packageName,
                    PackageManager.ApplicationInfoFlags.of(PackageManager.GET_META_DATA.toLong())
                )
            } else {
                packageManager.getApplicationInfo(packageName, PackageManager.GET_META_DATA)
            }
            val manifestFlags = PackageManager.GET_ACTIVITIES or PackageManager.GET_PROVIDERS or
                PackageManager.GET_SERVICES or PackageManager.GET_RECEIVERS or PackageManager.GET_META_DATA
            val packageInfo = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                packageManager.getPackageInfo(
                    packageName,
                    PackageManager.PackageInfoFlags.of(manifestFlags.toLong())
                )
            } else {
                packageManager.getPackageInfo(packageName, manifestFlags)
            }
            val appClass = appInfo.className?.takeIf { it.isNotBlank() } ?: "<default Application>"
            val metadataKeys = appInfo.metaData?.keySet()?.sorted()?.take(32).orEmpty()
            val activities = packageInfo.activities
                ?.take(16)
                ?.joinToString { "${it.name}[enabled=${it.enabled},exported=${it.exported}]" }
                .orEmpty()
            val providers = packageInfo.providers
                ?.take(24)
                ?.joinToString {
                    "${it.name}[enabled=${it.enabled},exported=${it.exported}," +
                        "authority=${it.authority},initOrder=${it.initOrder}," +
                        "metadata=${it.metaData?.keySet()?.sorted().orEmpty()}]"
                }
                .orEmpty()
            val services = packageInfo.services
                ?.take(24)
                ?.joinToString {
                    "${it.name}[enabled=${it.enabled},exported=${it.exported}," +
                        "metadata=${it.metaData?.keySet()?.sorted().orEmpty()}]"
                }
                .orEmpty()
            val receivers = packageInfo.receivers
                ?.take(24)
                ?.joinToString { "${it.name}[enabled=${it.enabled},exported=${it.exported}]" }
                .orEmpty()
            logDiagnostic(
                "INFO",
                "GameManifest",
                "declaredApplication=$appClass; metadataKeys=$metadataKeys; " +
                    "activities=[$activities]; hostApplication=${application.javaClass.name}; " +
                    "gameApplicationLifecycle=not-invoked-by-host"
            )
            logDiagnostic(
                "INFO",
                "GameManifestComponents",
                "providers=[$providers]; services=[$services]; receivers=[$receivers]"
            )
        } catch (error: Exception) {
            logDiagnostic(
                "WARN",
                "GameManifest",
                "Could not inspect installed manifest components: ${error.javaClass.simpleName}: ${error.message}"
            )
        }
    }

    /** Inspect the manifest Application class shape without initializing it or invoking game code. */
    private fun logGameApplicationShape(env: GameEnvironment) {
        val className = env.gameAppInfo.className?.takeIf { it.isNotBlank() }
        if (className == null) {
            logDiagnostic(
                "INFO",
                "GameApplicationProbe",
                "declaredApplication=<default Application>; no custom class to inspect; lifecycle=not-invoked-by-host"
            )
            return
        }

        try {
            val appClass = Class.forName(className, false, env.gameClassLoader)
            val isApplicationSubclass = Application::class.java.isAssignableFrom(appClass)
            val hierarchy = mutableListOf<String>()
            val callbacks = mutableListOf<String>()
            var current: Class<*>? = appClass
            while (current != null) {
                hierarchy += current.name
                if (current != Application::class.java && Application::class.java.isAssignableFrom(current)) {
                    val owner = current.name
                    if (hasDeclaredMethod(current, "attachBaseContext", Context::class.java)) {
                        callbacks += "$owner.attachBaseContext"
                    }
                    if (hasDeclaredMethod(current, "onCreate")) callbacks += "$owner.onCreate"
                    if (hasDeclaredMethod(current, "onTerminate")) callbacks += "$owner.onTerminate"
                    if (hasDeclaredMethod(current, "onConfigurationChanged", Configuration::class.java)) {
                        callbacks += "$owner.onConfigurationChanged"
                    }
                    if (hasDeclaredMethod(current, "onLowMemory")) callbacks += "$owner.onLowMemory"
                    if (hasDeclaredMethod(current, "onTrimMemory", Int::class.javaPrimitiveType!!)) {
                        callbacks += "$owner.onTrimMemory"
                    }
                }
                if (current == Application::class.java) break
                current = current.superclass
            }
            logDiagnostic(
                "INFO",
                "GameApplicationProbe",
                "class=${appClass.name}; applicationSubclass=$isApplicationSubclass; " +
                    "hierarchy=${hierarchy.joinToString(" -> ")}; " +
                    "declaredLifecycleOverrides=${callbacks.ifEmpty { listOf("<none>") }}; " +
                    "inspection=without-class-initialization; lifecycle=not-invoked-by-host"
            )
        } catch (error: Exception) {
            logDiagnostic(
                "WARN",
                "GameApplicationProbe",
                "Could not inspect $className without initialization: ${error.javaClass.simpleName}: ${error.message}"
            )
        } catch (error: LinkageError) {
            logDiagnostic(
                "WARN",
                "GameApplicationProbe",
                "Could not link $className for non-initializing inspection: ${error.javaClass.simpleName}: ${error.message}"
            )
        }
    }

    private fun hasDeclaredMethod(owner: Class<*>, name: String, vararg parameterTypes: Class<*>): Boolean =
        try {
            owner.getDeclaredMethod(name, *parameterTypes)
            true
        } catch (_: NoSuchMethodException) {
            false
        }

    private fun bootGame(pkgName: String, safeMode: Boolean, emitAotElf: Boolean, prefs: PreferencesStore) {
        if (!NativeBridge.ensureLoaded()) {
            error("Could not load libdartloader.so: ${NativeBridge.loadError}")
        }
        val hostAbi = NativeBridge.hostAbi()
        logStep(
            "DartLoader ${BuildConfig.VERSION_NAME} (${BuildConfig.BUILD_TYPE}, " +
                "${BuildConfig.BUILD_REVISION}); runtime v${NativeBridge.version()} active ($hostAbi)"
        )

        val game = GamePackageLocator.locate(this, pkgName, hostAbi)
            ?: error("Package '$pkgName' is not installed. Install Bloons TD 6 or pick a variant in Settings.")
        logGameManifest(game.packageName)

        if (hostAbi !in game.availableAbis && game.availableAbis.isNotEmpty()) {
            error(
                "ABI mismatch: DartLoader is running as $hostAbi, while $pkgName provides " +
                    "${game.availableAbis.joinToString(", ")}. Install the matching split/ABI APK."
            )
        }
        logStep("Found ${game.packageName} v${game.versionName} (${game.versionCode}), ${game.splitApkPaths.size} split APK(s)")

        val libs = NativeLibExtractor.prepare(this, game, hostAbi) { logStep(it) }
        val libMain = libs.file("libmain.so")
        val libUnity = libs.file("libunity.so")
        val libIl2Cpp = libs.file("libil2cpp.so")
        if (libUnity == null || libIl2Cpp == null) {
            error(
                "Missing required Unity IL2CPP libraries for $hostAbi in ${libs.directory.absolutePath}. " +
                    "Found: ${libs.libFiles.keys.sorted().joinToString(", ")}"
            )
        }
        extractedIl2CppPath = libIl2Cpp.absolutePath

        // Keep Mods/Translated package-shared while native preferences stay private and version-specific.
        val repo = ModRepository(this, prefs)
        repo.selectGame(game, pkgName)
        val modStorage = repo.storageLocation()
        sentinel.appendSessionLog(
            "INFO",
            "Storage",
            "Game mod folders: package=${game.packageName}, version=${game.versionName}, " +
                "shared=${modStorage.usingSharedStorage}, root=${modStorage.gameDirectory.absolutePath}"
        )

        // Configure DartLoader native runtime and translate enabled mods before game startup
        NativeBridge.nativeConfigure(
            modStorage.modsDirectory.absolutePath,
            modStorage.translatedDirectory.absolutePath,
            modStorage.preferencesDirectory.absolutePath,
            safeMode,
            emitAotElf
        )
        val enabledMods = if (safeMode) emptyList() else repo.enabledModPaths()
        logStep(if (safeMode) "Safe Mode enabled — 0 mods loaded" else "Translating ${enabledMods.size} enabled mod(s) to $hostAbi")
        NativeBridge.nativeLoadMods(enabledMods.toTypedArray())

        // Build the game ClassLoader before any Unity libraries are loaded. In particular,
        // libmain.so's JNI_OnLoad resolves com.unity3d.player.NativeLoader; loading it with
        // GameHostActivity's app ClassLoader first causes ART to abort on a pending JNI exception.
        logStep("Mounting BTD6 APK resources & DEX...")
        val env = GameEnvironmentBuilder.build(this, game, libs)
        gameEnv = env
        logGameApplicationShape(env)
        logStep("Registered UnityPlayer.currentActivity in the system ClassLoader for native-thread JNI lookups")
        if (libMain != null) {
            try {
                env.gameClassLoader.loadClass(UNITY_NATIVE_LOADER_CLASS)
                sentinel.appendSessionLog(
                    "INFO",
                    "Loader",
                    "Resolved $UNITY_NATIVE_LOADER_CLASS via BTD6 ClassLoader"
                )
            } catch (_: ClassNotFoundException) {
                error(
                    "${game.packageName} includes libmain.so, which requires $UNITY_NATIVE_LOADER_CLASS, " +
                        "but that class is missing from the game APK classpath. Refusing to load libmain.so " +
                        "with DartLoader's ClassLoader."
                )
            }
        }
        if (libMain == null) {
            sentinel.appendSessionLog("WARN", "Loader", "libmain.so not present; relying on UnityPlayer's loader")
        }
        logStep("Game ClassLoader ready; UnityPlayer will load native libraries from ${libs.directory.name}")

        mainHandler.post {
            try {
                attachUnityPlayer(env)
            } catch (t: Throwable) {
                val cause = unwrapInvocationTarget(t)
                Log.e(TAG, "UnityPlayer host failed", cause)
                val summary = cause.message ?: cause.javaClass.simpleName
                sentinel.recordCrash("UnityPlayer initialization failed: $summary", cause)
                showErrorOverlay("Failed to start UnityPlayer", cause)
            }
        }
    }

    private fun attachUnityPlayer(env: GameEnvironment) {
        startUnityHandlerMessageTracing()
        // Firebase's JNI helpers may look up UnityPlayer from native-created threads, whose
        // FindClass path is the system loader. Keep its activity bridge current before any Unity
        // class initialization can spawn those threads.
        NativeThreadUnityPlayerBridge.setCurrentActivity(this)
        initializeGameFirebase(env)

        var resolvedClass: Class<*>? = null
        for (candidate in UNITY_PLAYER_CLASSES) {
            resolvedClass = runCatching { env.gameClassLoader.loadClass(candidate) }.getOrNull()
            if (resolvedClass != null) break
        }
        val cls = resolvedClass
            ?: error("Could not locate UnityPlayer class inside ${env.game.packageName}")

        // Invoke Unity's loader from the BTD6 class, not GameHostActivity. Its JNI_OnLoad
        // needs to resolve classes such as com.unity3d.player.NativeLoader in the game APK.
        val usedUnityLoader = invokeStaticIfPresent(
            cls,
            "loadNative",
            arrayOf(String::class.java),
            arrayOf(env.extractedLibs.directory.absolutePath)
        )
        if (!usedUnityLoader) {
            sentinel.appendSessionLog(
                "INFO",
                "Loader",
                "${cls.name}.loadNative(String) not found; using UnityPlayer's built-in library loader"
            )
        }

        val instance = instantiateUnityPlayer(cls, this)
        startUnityMainLooperTracing(instance)
        val unityActivityField = cls.getField("currentActivity")
        check(
            Modifier.isStatic(unityActivityField.modifiers) &&
                Activity::class.java.isAssignableFrom(unityActivityField.type) &&
                unityActivityField.get(null) === this
        ) {
            "${cls.name} did not retain GameHostActivity in its currentActivity field; " +
                "Unity must be constructed with an Activity, not a ContextWrapper"
        }
        sentinel.appendSessionLog(
            "INFO",
            "GameHost",
            "${cls.name}.currentActivity points to the active GameHostActivity"
        )
        unityClass = cls
        unityPlayer = instance

        // Unity 6 exposes getFrameLayout() / getView(); classic Unity extends FrameLayout directly
        val view: View = when (instance) {
            is View -> instance
            else -> {
                val v = invokeIfPresent(cls, instance, "getFrameLayout")
                    ?: invokeIfPresent(cls, instance, "getView")
                (v as? View) ?: error("Resolved ${cls.name} does not expose a host View")
            }
        }
        hostView = view

        val root = FrameLayout(this).apply {
            setBackgroundColor(Color.BLACK)
            addView(
                view,
                FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.MATCH_PARENT
                )
            )
        }
        setContentView(root)
        view.requestFocus()
        applyImmersiveMode()

        invokeIfPresent(cls, instance, "resume")
        invokeIfPresent(cls, instance, "onResume")
        invokeIfPresent(cls, instance, "windowFocusChanged", arrayOf(Boolean::class.javaPrimitiveType!!), arrayOf(true))

        sentinel.appendSessionLog("INFO", "GameHost", "Hosted ${cls.name} successfully")
        sentinel.markGameReady()

        scheduleIl2CppAttach()
        startFrameLoop()
    }

    private fun instantiateUnityPlayer(cls: Class<*>, activity: Activity): Any {
        // Unity 6's Context constructor only initializes mActivity/currentActivity when its
        // Context is actually an Activity. GameHostActivity already overrides package/resource
        // accessors with BTD6's identity, so passing it directly preserves those resources too.
        val activityConstructor = runCatching { cls.getConstructor(Activity::class.java) }.getOrNull()
        if (activityConstructor != null) return activityConstructor.newInstance(activity)

        val contextConstructor = runCatching { cls.getConstructor(Context::class.java) }.getOrNull()
        if (contextConstructor != null) return contextConstructor.newInstance(activity)

        // Unity 6 commonly uses (Context, IUnityPlayerLifecycleEvents). Never pass a
        // ContextWrapper here: UnityPlayer's Activity fields would remain null.
        val twoArg = cls.constructors.firstOrNull { constructor ->
            constructor.parameterTypes.size == 2 &&
                Context::class.java.isAssignableFrom(constructor.parameterTypes[0]) &&
                constructor.parameterTypes[0].isInstance(activity)
        }
        if (twoArg != null) return twoArg.newInstance(activity, null)
        error("No Activity-compatible constructor found on ${cls.name}")
    }

    /**
     * FirebaseInitProvider does not run for BTD6 inside DartLoader's process. Read BTD6's
     * FirebaseOptions from its resources, but initialize FirebaseApp with the real DartLoader
     * Application so Google services validate the package against our UID. The host manifest
     * declares the Crashlytics, NDK, and Installations registrars needed by Firebase C++.
     */
    private fun initializeGameFirebase(env: GameEnvironment) {
        if (env.extractedLibs.libFiles.keys.none { it.startsWith("libFirebaseCppApp") }) return

        try {
            val gameContext = GameContextWrapper(applicationContext, env)
            val firebaseOptionsClass = env.gameClassLoader.loadClass("com.google.firebase.FirebaseOptions")
            val fromResource = firebaseOptionsClass.getMethod("fromResource", Context::class.java)
            check(Modifier.isStatic(fromResource.modifiers)) {
                "FirebaseOptions.fromResource(Context) is not static"
            }
            val options = fromResource.invoke(null, gameContext)
                ?: error("Could not read FirebaseOptions from ${env.game.packageName} resources")

            val firebaseAppClass = env.gameClassLoader.loadClass("com.google.firebase.FirebaseApp")
            val initializeApp = firebaseAppClass.getMethod(
                "initializeApp",
                Context::class.java,
                firebaseOptionsClass
            )
            check(Modifier.isStatic(initializeApp.modifiers)) {
                "FirebaseApp.initializeApp(Context, FirebaseOptions) is not static"
            }
            val hostApplication = applicationContext
            check(hostApplication is Application) {
                "Expected DartLoader Application for Firebase, got ${hostApplication.javaClass.name}"
            }
            check(hostApplication.applicationInfo.uid == android.os.Process.myUid()) {
                "Firebase Application UID ${hostApplication.applicationInfo.uid} does not match " +
                    "the current process UID ${android.os.Process.myUid()}"
            }
            logDiagnostic("INFO", "Firebase", describeCrashlyticsBuildIdPolicy(hostApplication))
            val firebaseApp = initializeApp.invoke(null, hostApplication, options)
                ?: error("FirebaseApp.initializeApp(Context, FirebaseOptions) returned null")

            val firebaseAppName = firebaseAppClass.getMethod("getName").invoke(firebaseApp) as? String
            check(firebaseAppName == "[DEFAULT]") {
                "Expected BTD6 Firebase default app, got ${firebaseAppName ?: "null"}"
            }
            val storedContext = firebaseAppClass.getMethod("getApplicationContext")
                .invoke(firebaseApp) as? Context
                ?: error("FirebaseApp did not retain an Android Context")
            check(storedContext.packageName == hostApplication.packageName) {
                "FirebaseApp retained ${storedContext.packageName}, not the host package " +
                    hostApplication.packageName
            }

            val crashlyticsClass = env.gameClassLoader
                .loadClass("com.google.firebase.crashlytics.FirebaseCrashlytics")
            val getCrashlytics = crashlyticsClass.getMethod("getInstance")
            check(Modifier.isStatic(getCrashlytics.modifiers)) {
                "FirebaseCrashlytics.getInstance() is not static"
            }
            val crashlytics = getCrashlytics.invoke(null)
                ?: error("FirebaseCrashlytics.getInstance() returned null")

            // Firebase C++ 13.10.0 reads these exact Java fields with GetObjectField. Verify both
            // receivers are non-null now, before UnityMain reaches nativeRender().
            val core = readInstanceField(crashlytics, "core")
                ?: error("FirebaseCrashlytics.core is null")
            check(readInstanceField(core, "dataCollectionArbiter") != null) {
                "CrashlyticsCore.dataCollectionArbiter is null"
            }

            logDiagnostic(
                "INFO",
                "Firebase",
                "Initialized BTD6 Firebase options with host context=${storedContext.packageName}; " +
                    "Crashlytics instance, core, and dataCollectionArbiter are non-null"
            )
        } catch (t: Throwable) {
            val cause = unwrapInvocationTarget(t)
            logDiagnostic(
                "ERROR",
                "Firebase",
                "BTD6 Firebase preflight failed: ${cause.javaClass.simpleName}: ${cause.message}"
            )
            throw IllegalStateException(
                "Could not initialize BTD6 Firebase components before Unity startup: " +
                    (cause.message ?: cause.javaClass.simpleName),
                cause
            )
        }
    }

    /**
     * Report the exact resource values Crashlytics consults before Firebase eagerly builds its
     * registrar. The resource lookup is package-sensitive, so include that package and both the
     * current and legacy keys to distinguish a missing/packaged resource from a stale APK.
     */
    private fun describeCrashlyticsBuildIdPolicy(context: Application): String {
        val resources = context.resources
        val iconId = context.applicationInfo.icon
        val resourcePackage = if (iconId > 0) {
            runCatching { resources.getResourcePackageName(iconId) }
                .getOrNull()
                ?.takeIf { it != "android" }
        } else {
            null
        } ?: context.packageName

        fun inspect(key: String): Pair<Boolean?, String> {
            val boolId = resources.getIdentifier(key, "bool", resourcePackage)
            val stringId = resources.getIdentifier(key, "string", resourcePackage)
            val boolValue = if (boolId > 0) resources.getBoolean(boolId) else null
            val stringValue = if (stringId > 0) {
                java.lang.Boolean.parseBoolean(resources.getString(stringId))
            } else {
                null
            }
            val value = boolValue ?: stringValue
            return value to "boolId=$boolId${boolValue?.let { "($it)" } ?: ""}, " +
                "stringId=$stringId${stringValue?.let { "($it)" } ?: ""}"
        }

        val legacy = inspect(LEGACY_CRASHLYTICS_REQUIRE_BUILD_ID)
        val current = inspect(CRASHLYTICS_REQUIRE_BUILD_ID)
        val effectiveValue = current.first ?: legacy.first ?: true
        return "Crashlytics RequireBuildId policy: package=${context.packageName}, " +
            "resourcePackage=$resourcePackage, current{${current.second}}, " +
            "legacy{${legacy.second}}, effective=$effectiveValue"
    }

    private fun readInstanceField(instance: Any, name: String): Any? {
        var owner: Class<*>? = instance.javaClass
        while (true) {
            val current = owner ?: break
            val field = current.declaredFields.firstOrNull { it.name == name }
            if (field != null) {
                field.isAccessible = true
                return field.get(instance)
            }
            owner = current.superclass
        }
        error("Field $name was not found on ${instance.javaClass.name} or its superclasses")
    }

    private fun scheduleIl2CppAttach() {
        if (il2cppAttached || attachAttempts >= 10) {
            if (!runtimeBooted) {
                runtimeBooted = true
                NativeBridge.nativeDispatchInitialize()
                NativeBridge.nativeDispatchLateInitialize()
                sentinel.appendSessionLog("INFO", "MelonRuntime", "Dispatched OnInitializeMelon (il2cpp=$il2cppAttached)")
            }
            return
        }
        ++attachAttempts
        val ok = NativeBridge.nativeAttachIl2Cpp(extractedIl2CppPath)
        if (ok) {
            il2cppAttached = true
            sentinel.appendSessionLog("INFO", "IL2CPP", "Attached to libil2cpp.so on attempt #$attachAttempts")
            // Re-run mod initialization & hook binding now that IL2CPP exports are live
            val prefs = PreferencesStore(this)
            val safeMode = intent.getBooleanExtra(EXTRA_SAFE_MODE, prefs.load().safeMode)
            if (!safeMode) {
                NativeBridge.nativeLoadMods(ModRepository(this, prefs).enabledModPaths().toTypedArray())
            }
            runtimeBooted = true
            NativeBridge.nativeDispatchInitialize()
            NativeBridge.nativeDispatchLateInitialize()
        } else {
            mainHandler.postDelayed({ scheduleIl2CppAttach() }, 350L)
        }
    }

    private fun startFrameLoop() {
        if (!frameLoopActive) {
            frameLoopActive = true
            Choreographer.getInstance().postFrameCallback(this)
        }
    }

    private fun stopFrameLoop() {
        frameLoopActive = false
        Choreographer.getInstance().removeFrameCallback(this)
    }

    override fun doFrame(frameTimeNanos: Long) {
        if (!frameLoopActive) return
        if (runtimeBooted) {
            NativeBridge.nativeDispatchUpdate()
        }
        Choreographer.getInstance().postFrameCallback(this)
    }

    @Suppress("DEPRECATION")
    private fun applyImmersiveMode() {
        window.decorView.systemUiVisibility = (
            View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                or View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                or View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                or View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                or View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                or View.SYSTEM_UI_FLAG_FULLSCREEN
            )
    }

    // Present BTD6's package identity/resources to Unity while retaining DartLoader's sandbox.
    override fun getClassLoader(): ClassLoader = gameEnv?.gameClassLoader ?: super.getClassLoader()
    override fun getPackageName(): String = gameEnv?.game?.packageName ?: super.getPackageName()
    override fun getPackageCodePath(): String = gameEnv?.game?.baseApkPath ?: super.getPackageCodePath()
    override fun getPackageResourcePath(): String = gameEnv?.game?.baseApkPath ?: super.getPackageResourcePath()
    override fun getAssets(): AssetManager = gameEnv?.gameAssets ?: super.getAssets()
    override fun getResources(): Resources = gameEnv?.gameResources ?: super.getResources()
    override fun getApplicationInfo(): ApplicationInfo = gameEnv?.gameAppInfo ?: super.getApplicationInfo()

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        logLifecycleEvent("onNewIntent(action=${intent.action})")
        invokeIfPresent(unityClass, unityPlayer, "newIntent", arrayOf(Intent::class.java), arrayOf(intent))
    }

    private fun recordActivityLaunch(api: String, intent: Intent, requestCode: Int? = null) {
        val target = intent.component?.flattenToShortString() ?: intent.`package` ?: "<implicit>"
        val action = intent.action?.let { "; action=$it" }.orEmpty()
        val request = requestCode?.let { "; requestCode=$it" }.orEmpty()
        logDiagnostic("INFO", "ActivityLaunch", "$api; target=$target$action$request")
    }

    private fun recordActivityLaunchFailure(api: String, intent: Intent, error: Exception) {
        val target = intent.component?.flattenToShortString() ?: intent.`package` ?: "<implicit>"
        logDiagnostic(
            "ERROR",
            "ActivityLaunch",
            "$api failed; target=$target; ${error.javaClass.simpleName}: ${error.message}"
        )
    }

    override fun startActivity(intent: Intent) {
        recordActivityLaunch("startActivity", intent)
        try {
            super.startActivity(intent)
        } catch (error: Exception) {
            recordActivityLaunchFailure("startActivity", intent, error)
            throw error
        }
    }

    override fun startActivity(intent: Intent, options: Bundle?) {
        recordActivityLaunch("startActivity", intent)
        try {
            super.startActivity(intent, options)
        } catch (error: Exception) {
            recordActivityLaunchFailure("startActivity", intent, error)
            throw error
        }
    }

    @Suppress("DEPRECATION")
    override fun startActivityForResult(intent: Intent, requestCode: Int) {
        recordActivityLaunch("startActivityForResult", intent, requestCode)
        try {
            super.startActivityForResult(intent, requestCode)
        } catch (error: Exception) {
            recordActivityLaunchFailure("startActivityForResult", intent, error)
            throw error
        }
    }

    override fun startActivityForResult(intent: Intent, requestCode: Int, options: Bundle?) {
        recordActivityLaunch("startActivityForResult", intent, requestCode)
        try {
            super.startActivityForResult(intent, requestCode, options)
        } catch (error: Exception) {
            recordActivityLaunchFailure("startActivityForResult", intent, error)
            throw error
        }
    }

    @Suppress("DEPRECATION")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        logDiagnostic(
            "INFO",
            "ActivityResult",
            "requestCode=$requestCode; resultCode=$resultCode; action=${data?.action}"
        )
        invokeIfPresent(
            unityClass,
            unityPlayer,
            "onActivityResult",
            arrayOf(Int::class.javaPrimitiveType!!, Int::class.javaPrimitiveType!!, Intent::class.java),
            arrayOf(requestCode, resultCode, data)
        )
        super.onActivityResult(requestCode, resultCode, data)
    }

    @Suppress("DEPRECATION")
    override fun onRequestPermissionsResult(
        requestCode: Int,
        permissions: Array<out String>,
        grantResults: IntArray
    ) {
        logDiagnostic(
            "INFO",
            "ActivityResult",
            "permission requestCode=$requestCode; permissions=${permissions.joinToString()}; results=${grantResults.joinToString()}"
        )
        invokeIfPresent(
            unityClass,
            unityPlayer,
            "onRequestPermissionsResult",
            arrayOf(Int::class.javaPrimitiveType!!, emptyArray<String>().javaClass, IntArray::class.java),
            arrayOf(requestCode, permissions, grantResults)
        )
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
    }

    private fun startUnityHandlerMessageTracing() {
        if (!BuildConfig.DEBUG || unityHandlerMessageTracing) return
        // GameHostActivity runs in its own process. Filter the main looper printer to Unity's
        // Handler dispatch starts so the opaque `handleMessage` caller can be paired with what.
        Looper.getMainLooper().setMessageLogging(unityHandlerMessagePrinter)
        unityHandlerMessageTracing = true
        sentinel.appendSessionLog(
            "INFO",
            "UnityMessage",
            "Tracing main-looper dispatches to com.unity3d.player handlers (debug builds only)"
        )
    }

    private fun startUnityMainLooperTracing(instance: Any) {
        if (!BuildConfig.DEBUG || unityMainLooperMessageTracing) return
        try {
            val unityThread = findUnityThread(instance)
            if (unityThread == null) {
                sentinel.appendSessionLog("WARN", "UnityMainMessage", "Could not locate Unity's message-loop thread")
                return
            }
            val handler = findThreadHandler(unityThread)
            if (handler == null) {
                sentinel.appendSessionLog(
                    "WARN",
                    "UnityMainMessage",
                    "Could not locate a Handler on Unity thread ${unityThread.name}"
                )
                return
            }
            val looper = handler.looper
            if (looper === Looper.getMainLooper()) {
                sentinel.appendSessionLog(
                    "INFO",
                    "UnityMainMessage",
                    "Unity Handler uses the Android main looper; existing trace covers it"
                )
                return
            }
            unityMainLooper = looper
            looper.setMessageLogging(unityMainLooperMessagePrinter)
            unityMainLooperMessageTracing = true
            sentinel.appendSessionLog(
                "INFO",
                "UnityMainMessage",
                "Tracing sampled Unity Handler dispatches on ${unityThread.name} (first 32, then every 60)"
            )
        } catch (error: Exception) {
            sentinel.appendSessionLog(
                "WARN",
                "UnityMainMessage",
                "Could not attach Unity Handler trace: ${error.javaClass.simpleName}: ${error.message}"
            )
        }
    }

    private fun findUnityThread(instance: Any): Thread? {
        var owner: Class<*>? = instance.javaClass
        while (owner != null) {
            for (field in owner.declaredFields) {
                if (!Thread::class.java.isAssignableFrom(field.type)) continue
                val thread = runCatching {
                    field.isAccessible = true
                    field.get(instance) as? Thread
                }.getOrNull() ?: continue
                if (thread.name.contains("Unity", ignoreCase = true)) return thread
            }
            owner = owner.superclass
        }
        return null
    }

    private fun findThreadHandler(thread: Thread): Handler? {
        var owner: Class<*>? = thread.javaClass
        while (owner != null) {
            for (field in owner.declaredFields) {
                if (!Handler::class.java.isAssignableFrom(field.type)) continue
                val handler = runCatching {
                    field.isAccessible = true
                    field.get(thread) as? Handler
                }.getOrNull() ?: continue
                return handler
            }
            owner = owner.superclass
        }
        return null
    }

    private fun stopUnityHandlerMessageTracing() {
        if (unityHandlerMessageTracing) {
            Looper.getMainLooper().setMessageLogging(null)
            unityHandlerMessageTracing = false
        }
        if (unityMainLooperMessageTracing) {
            unityMainLooper?.setMessageLogging(null)
            unityMainLooper = null
            unityMainLooperMessageTracing = false
        }
    }

    private fun logLifecycleEvent(event: String) {
        val message = "$event: finishing=$isFinishing, " +
            "changingConfigurations=$isChangingConfigurations, unityHosted=${unityPlayer != null}, " +
            "taskId=$taskId, isTaskRoot=$isTaskRoot"
        Log.i(TAG, message)
        sentinel.appendSessionLog("INFO", "Lifecycle", message)
    }

    private fun logFinishRequest(method: String) {
        val caller = Throwable().stackTrace
            .drop(3)
            .take(8)
            .joinToString(" <- ") { "${it.className}.${it.methodName}:${it.lineNumber}" }
            .ifBlank { "caller unavailable" }
        val threadName = Thread.currentThread().name
        val unityDispatch = lastUnityMainDispatchLine
            ?.takeIf { threadName.contains("Unity", ignoreCase = true) }
            ?.let { "; UnityMainDispatch=$it" }
            .orEmpty()
        val message = "$method requested; thread=$threadName; caller=$caller$unityDispatch"
        Log.i(TAG, message)
        if (::sentinel.isInitialized) sentinel.appendSessionLog("INFO", "FinishRequest", message)
    }

    override fun finish() {
        logFinishRequest("finish()")
        super.finish()
    }

    override fun finishAffinity() {
        logFinishRequest("finishAffinity()")
        super.finishAffinity()
    }

    override fun finishAndRemoveTask() {
        logFinishRequest("finishAndRemoveTask()")
        super.finishAndRemoveTask()
    }

    override fun finishAfterTransition() {
        logFinishRequest("finishAfterTransition()")
        super.finishAfterTransition()
    }

    @Suppress("DEPRECATION")
    override fun onBackPressed() {
        logLifecycleEvent("onBackPressed")
        super.onBackPressed()
    }

    override fun onStart() {
        super.onStart()
        logLifecycleEvent("onStart")
    }

    override fun onRestart() {
        super.onRestart()
        logLifecycleEvent("onRestart")
    }

    override fun onUserLeaveHint() {
        logLifecycleEvent("onUserLeaveHint")
        super.onUserLeaveHint()
    }

    override fun onResume() {
        super.onResume()
        logLifecycleEvent("onResume")
        if (gameEnv != null) NativeThreadUnityPlayerBridge.setCurrentActivity(this)
        invokeIfPresent(unityClass, unityPlayer, "resume")
        invokeIfPresent(unityClass, unityPlayer, "onResume")
        if (unityPlayer != null) startFrameLoop()
    }

    override fun onPause() {
        logLifecycleEvent("onPause")
        stopFrameLoop()
        invokeIfPresent(unityClass, unityPlayer, "pause")
        invokeIfPresent(unityClass, unityPlayer, "onPause")
        super.onPause()
    }

    override fun onStop() {
        logLifecycleEvent("onStop")
        super.onStop()
    }

    override fun onDestroy() {
        logLifecycleEvent("onDestroy")
        stopFrameLoop()
        if (runtimeBooted) {
            NativeBridge.nativeDispatchQuit()
        }
        invokeIfPresent(unityClass, unityPlayer, "destroy")
        invokeIfPresent(unityClass, unityPlayer, "quit")
        if (isFinishing && !isChangingConfigurations) {
            sentinel.markCleanExit()
        } else {
            sentinel.appendSessionLog(
                "WARN",
                "Lifecycle",
                "Leaving unclean-exit marker: Activity was destroyed without a normal finish"
            )
        }
        if (gameEnv != null) NativeThreadUnityPlayerBridge.setCurrentActivity(null)
        stopUnityHandlerMessageTracing()
        super.onDestroy()
    }

    override fun onLowMemory() {
        super.onLowMemory()
        invokeIfPresent(unityClass, unityPlayer, "lowMemory")
    }

    override fun onTrimMemory(level: Int) {
        super.onTrimMemory(level)
        if (level == TRIM_MEMORY_RUNNING_CRITICAL) {
            invokeIfPresent(unityClass, unityPlayer, "lowMemory")
        }
    }

    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)
        invokeIfPresent(unityClass, unityPlayer, "configurationChanged", arrayOf(Configuration::class.java), arrayOf(newConfig))
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        logLifecycleEvent("onWindowFocusChanged(hasFocus=$hasFocus)")
        if (hasFocus) applyImmersiveMode()
        invokeIfPresent(unityClass, unityPlayer, "windowFocusChanged", arrayOf(Boolean::class.javaPrimitiveType!!), arrayOf(hasFocus))
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if (event.action == KeyEvent.ACTION_MULTIPLE) {
            val handled = invokeIfPresent(unityClass, unityPlayer, "injectEvent", arrayOf(android.view.InputEvent::class.java), arrayOf(event))
            if (handled == true) return true
        }
        return super.dispatchKeyEvent(event)
    }

    override fun onKeyUp(keyCode: Int, event: KeyEvent): Boolean =
        (invokeIfPresent(unityClass, unityPlayer, "onKeyUp", arrayOf(Int::class.javaPrimitiveType!!, KeyEvent::class.java), arrayOf(keyCode, event)) as? Boolean)
            ?: super.onKeyUp(keyCode, event)

    override fun onKeyDown(keyCode: Int, event: KeyEvent): Boolean =
        (invokeIfPresent(unityClass, unityPlayer, "onKeyDown", arrayOf(Int::class.javaPrimitiveType!!, KeyEvent::class.java), arrayOf(keyCode, event)) as? Boolean)
            ?: super.onKeyDown(keyCode, event)

    override fun onTouchEvent(event: MotionEvent): Boolean =
        (invokeIfPresent(unityClass, unityPlayer, "onTouchEvent", arrayOf(MotionEvent::class.java), arrayOf(event)) as? Boolean)
            ?: super.onTouchEvent(event)

    override fun onGenericMotionEvent(event: MotionEvent): Boolean =
        (invokeIfPresent(unityClass, unityPlayer, "onGenericMotionEvent", arrayOf(MotionEvent::class.java), arrayOf(event)) as? Boolean)
            ?: super.onGenericMotionEvent(event)

    private fun unwrapInvocationTarget(error: Throwable): Throwable {
        var cause = error
        while (cause is InvocationTargetException && cause.targetException != null) {
            cause = cause.targetException
        }
        return cause
    }

    private fun invokeIfPresent(
        cls: Class<*>?,
        target: Any?,
        name: String,
        paramTypes: Array<Class<*>> = emptyArray(),
        args: Array<Any?> = emptyArray()
    ): Any? {
        if (cls == null || target == null) return null
        return runCatching {
            val m: Method = cls.getMethod(name, *paramTypes)
            m.invoke(target, *args)
        }.getOrNull()
    }

    private fun invokeStaticIfPresent(
        cls: Class<*>,
        name: String,
        paramTypes: Array<Class<*>>,
        args: Array<Any?>
    ): Boolean {
        val method = try {
            cls.getMethod(name, *paramTypes)
        } catch (_: NoSuchMethodException) {
            return false
        }
        if (!Modifier.isStatic(method.modifiers)) return false
        try {
            method.invoke(null, *args)
        } catch (e: InvocationTargetException) {
            throw (e.targetException ?: e)
        }
        return true
    }

    private fun showStatusOverlay(title: String, subtitle: String) {
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
            setBackgroundColor(Color.parseColor("#0E1117"))
            setPadding(64, 64, 64, 64)
            addView(TextView(context).apply {
                text = title
                textSize = 22f
                setTypeface(null, Typeface.BOLD)
                setTextColor(Color.parseColor("#F59E0B"))
                gravity = Gravity.CENTER
            })
            addView(TextView(context).apply {
                text = subtitle
                textSize = 14f
                setTextColor(Color.parseColor("#CBD5E1"))
                gravity = Gravity.CENTER
                setPadding(0, 20, 0, 0)
            })
        }
        setContentView(box)
    }

    private fun showErrorOverlay(title: String, error: Throwable) {
        val scroll = ScrollView(this).apply {
            setBackgroundColor(Color.parseColor("#0E1117"))
            setPadding(48, 48, 48, 48)
        }
        val col = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            addView(TextView(context).apply {
                text = title
                textSize = 20f
                setTypeface(null, Typeface.BOLD)
                setTextColor(Color.parseColor("#F87171"))
            })
            addView(TextView(context).apply {
                text = error.message ?: error.javaClass.simpleName
                textSize = 15f
                setTextColor(Color.WHITE)
                setPadding(0, 16, 0, 16)
            })
            addView(TextView(context).apply {
                text = error.stackTraceToString().take(4000)
                textSize = 11f
                typeface = Typeface.MONOSPACE
                setTextColor(Color.parseColor("#94A3B8"))
                setPadding(0, 0, 0, 24)
            })
            addView(Button(context).apply {
                text = "Return to DartLoader"
                setOnClickListener {
                    // This Activity intentionally overrides getPackageName() to expose BTD6 to
                    // Unity. Build the launcher intent from the real host Application context.
                    startActivity(
                        Intent(this@GameHostActivity.applicationContext, MainActivity::class.java)
                            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP)
                    )
                    finish()
                }
            })
        }
        scroll.addView(col)
        setContentView(scroll)
    }
}
