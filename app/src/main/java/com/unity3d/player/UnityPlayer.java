package com.unity3d.player;

import android.app.Activity;

/**
 * Minimal system-class-loader bridge for native-attached threads.
 *
 * <p>The real UnityPlayer is loaded child-first from the game APK by DartLoader's game class
 * loader. Android's JNI FindClass on a native-attached thread uses the system class loader, so
 * this class exposes only Unity's conventional currentActivity field to native SDKs that look it
 * up from such a thread. Do not add game implementation here.</p>
 */
public final class UnityPlayer {
    public static volatile Activity currentActivity;

    private UnityPlayer() {}
}
