package com.dartloader.launcher.game

import android.app.Activity
import android.content.Context
import android.util.Log
import dalvik.system.DexFile
import java.lang.reflect.Field
import java.lang.reflect.Modifier

/**
 * Makes Unity's public `currentActivity` field visible to JNI calls made by native-attached
 * threads. ART resolves FindClass on those threads with the process system ClassLoader, not the
 * ClassLoader that loaded libFirebaseCppApp or the game's DEX. Keep this shim deliberately small:
 * the real UnityPlayer implementation must continue to come from the BTD6 ClassLoader.
 */
internal object NativeThreadUnityPlayerBridge {
    private const val TAG = "DartLoader/JniLoader"
    private const val UNITY_PLAYER_CLASS = "com.unity3d.player.UnityPlayer"
    private const val CURRENT_ACTIVITY_FIELD = "currentActivity"

    @Volatile
    private var currentActivityField: Field? = null

    // Keep the DexFile alive for as long as ART can use classes defined from it.
    @Suppress("unused")
    @Volatile
    private var shimDexFile: DexFile? = null

    @Suppress("DEPRECATION")
    @Synchronized
    fun install(context: Context) {
        if (currentActivityField != null) return

        val systemLoader = ClassLoader.getSystemClassLoader()
        var dexFile: DexFile? = null
        val shimClass = runCatching { systemLoader.loadClass(UNITY_PLAYER_CLASS) }
            .getOrNull()
            ?: run {
                // DexFile.loadClass defines just the shim in the system loader; unlike adding the
                // full BTD6 APK to the system search path, this does not expose or shadow the
                // game's other classes in DartLoader's host process.
                val sourceDex = DexFile(context.applicationInfo.sourceDir)
                dexFile = sourceDex
                sourceDex.loadClass(UNITY_PLAYER_CLASS, systemLoader)
                    ?: throw IllegalStateException(
                        "Could not define $UNITY_PLAYER_CLASS in the system ClassLoader from " +
                            context.applicationInfo.sourceDir
                    )
            }

        check(shimClass.classLoader === systemLoader) {
            "$UNITY_PLAYER_CLASS was not defined by the system ClassLoader"
        }
        check(systemLoader.loadClass(UNITY_PLAYER_CLASS) === shimClass) {
            "$UNITY_PLAYER_CLASS cannot be resolved through the system ClassLoader"
        }
        val field = shimClass.getField(CURRENT_ACTIVITY_FIELD)
        check(Modifier.isStatic(field.modifiers) && field.type == Activity::class.java) {
            "$UNITY_PLAYER_CLASS.$CURRENT_ACTIVITY_FIELD has an unexpected signature"
        }

        currentActivityField = field
        shimDexFile = dexFile
        Log.i(TAG, "Registered $UNITY_PLAYER_CLASS.$CURRENT_ACTIVITY_FIELD for native-thread JNI lookups")
    }

    fun setCurrentActivity(activity: Activity?) {
        val field = currentActivityField
            ?: error("Native-thread UnityPlayer bridge was not installed")
        field.set(null, activity)
    }
}
