package com.dartloader.launcher.game

import android.content.Context
import android.content.pm.PackageInfo
import android.content.pm.PackageManager
import android.os.Build
import com.dartloader.launcher.data.InstalledGameInfo
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.zip.ZipFile

object GamePackageLocator {
    private val SUPPORTED_ABIS = listOf("arm64-v8a", "armeabi-v7a")

    fun locate(context: Context, packageName: String, preferredAbi: String?): InstalledGameInfo? {
        if (packageName.isBlank()) return null
        val pm = context.packageManager
        val pkgInfo: PackageInfo = try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                pm.getPackageInfo(packageName, PackageManager.PackageInfoFlags.of(0))
            } else {
                @Suppress("DEPRECATION")
                pm.getPackageInfo(packageName, 0)
            }
        } catch (_: PackageManager.NameNotFoundException) {
            return null
        }

        val appInfo = pkgInfo.applicationInfo ?: return null
        val baseApk = appInfo.sourceDir ?: return null
        val splits = appInfo.splitSourceDirs?.toList() ?: emptyList()
        val nativeDir = appInfo.nativeLibraryDir
        val allApks = listOf(baseApk) + splits

        val foundAbis = linkedSetOf<String>()
        var hasUnity = false
        var hasIl2Cpp = false
        var hasMain = false
        var metadataVer: Int? = null

        // Check extracted nativeLibraryDir first
        if (!nativeDir.isNullOrBlank()) {
            val dir = File(nativeDir)
            if (File(dir, "libunity.so").exists()) hasUnity = true
            if (File(dir, "libil2cpp.so").exists()) hasIl2Cpp = true
            if (File(dir, "libmain.so").exists()) hasMain = true
            val inferredAbi = when {
                nativeDir.endsWith("/arm64") || nativeDir.contains("arm64-v8a") -> "arm64-v8a"
                nativeDir.endsWith("/arm") || nativeDir.contains("armeabi-v7a") -> "armeabi-v7a"
                else -> null
            }
            if (inferredAbi != null && (hasUnity || hasIl2Cpp || hasMain)) {
                foundAbis.add(inferredAbi)
            }
        }

        // Scan base & split APKs for native libraries and Unity IL2CPP global-metadata.dat
        for (apkPath in allApks) {
            runCatching {
                ZipFile(apkPath).use { zip ->
                    for (abi in SUPPORTED_ABIS) {
                        val u = zip.getEntry("lib/$abi/libunity.so") != null
                        val il = zip.getEntry("lib/$abi/libil2cpp.so") != null
                        val mn = zip.getEntry("lib/$abi/libmain.so") != null
                        if (u || il || mn) {
                            foundAbis.add(abi)
                            if (u) hasUnity = true
                            if (il) hasIl2Cpp = true
                            if (mn) hasMain = true
                        }
                    }
                    if (metadataVer == null) {
                        val entry = zip.getEntry("assets/bin/Data/Managed/Metadata/global-metadata.dat")
                        if (entry != null) {
                            zip.getInputStream(entry).use { ins ->
                                val hdr = ByteArray(8)
                                if (ins.read(hdr) == 8) {
                                    val bb = ByteBuffer.wrap(hdr).order(ByteOrder.LITTLE_ENDIAN)
                                    val sanity = bb.int
                                    val ver = bb.int
                                    if (sanity == 0xFAB11BAF.toInt()) {
                                        metadataVer = ver
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        val selected = when {
            preferredAbi != null && preferredAbi in foundAbis -> preferredAbi
            Build.SUPPORTED_64_BIT_ABIS.contains("arm64-v8a") && "arm64-v8a" in foundAbis -> "arm64-v8a"
            "armeabi-v7a" in foundAbis -> "armeabi-v7a"
            else -> foundAbis.firstOrNull()
        }

        val vCode = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            pkgInfo.longVersionCode
        } else {
            @Suppress("DEPRECATION")
            pkgInfo.versionCode.toLong()
        }

        return InstalledGameInfo(
            packageName = packageName,
            versionName = pkgInfo.versionName ?: "unknown",
            versionCode = vCode,
            baseApkPath = baseApk,
            splitApkPaths = splits,
            nativeLibraryDir = nativeDir,
            availableAbis = foundAbis.toList(),
            selectedAbi = selected,
            hasUnityLib = hasUnity,
            hasIl2CppLib = hasIl2Cpp,
            hasMainLib = hasMain,
            metadataVersion = metadataVer
        )
    }
}
