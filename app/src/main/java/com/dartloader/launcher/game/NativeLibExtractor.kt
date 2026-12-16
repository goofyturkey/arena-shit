package com.dartloader.launcher.game

import android.content.Context
import com.dartloader.launcher.data.InstalledGameInfo
import java.io.File
import java.io.FileOutputStream
import java.util.zip.ZipFile

data class ExtractedLibs(
    val directory: File,
    val abi: String,
    val libFiles: Map<String, File>
) {
    fun file(name: String): File? = libFiles[name]
}

/**
 * Stages unmodified BTD6 native libraries (`libmain.so`, `libunity.so`, `libil2cpp.so`,
 * `libc++_shared.so`, and companion SDK `.so`s) into a read-only version-stamped directory
 * matching the launcher process ABI, following Geode's Android hosting model.
 */
object NativeLibExtractor {
    fun prepare(context: Context, game: InstalledGameInfo, targetAbi: String, onLog: (String) -> Unit): ExtractedLibs {
        val root = File(context.filesDir, "copied_libs").apply { mkdirs() }
        val stamp = "${game.packageName}_${game.versionCode}_${targetAbi}"
        val destDir = File(root, stamp).apply { mkdirs() }

        // Remove stale versions for the same package to save storage
        root.listFiles()?.forEach { child ->
            if (child.isDirectory && child.name.startsWith("${game.packageName}_") && child.name != stamp) {
                child.deleteRecursively()
            }
        }

        val staged = linkedMapOf<String, File>()

        // 1. Copy from BTD6's nativeLibraryDir when already extracted on disk
        val srcNativeDir = game.nativeLibraryDir?.let(::File)
        val dirMatchesAbi = srcNativeDir != null && srcNativeDir.isDirectory && when (targetAbi) {
            "arm64-v8a" -> srcNativeDir.path.contains("arm64")
            "armeabi-v7a" -> srcNativeDir.path.endsWith("/arm") || srcNativeDir.path.contains("armeabi-v7a")
            else -> false
        }
        if (dirMatchesAbi && srcNativeDir != null) {
            srcNativeDir.listFiles { f -> f.isFile && f.name.endsWith(".so") }?.forEach { src ->
                val dst = File(destDir, src.name)
                if (!dst.exists() || dst.length() != src.length()) {
                    copyReadOnly(src.inputStream(), dst)
                    onLog("Staged ${src.name} from nativeLibraryDir (${src.length() / 1024} KB)")
                }
                staged[src.name] = dst
            }
        }

        // 2. Extract any missing `.so` entries from base & split APKs
        val prefix = "lib/$targetAbi/"
        for (apkPath in game.allApkPaths) {
            runCatching {
                ZipFile(apkPath).use { zip ->
                    val entries = zip.entries()
                    while (entries.hasMoreElements()) {
                        val entry = entries.nextElement()
                        if (entry.isDirectory || !entry.name.startsWith(prefix) || !entry.name.endsWith(".so")) continue
                        val fileName = entry.name.removePrefix(prefix)
                        if (fileName.contains('/')) continue
                        if (staged.containsKey(fileName)) continue
                        val dst = File(destDir, fileName)
                        if (!dst.exists() || (entry.size > 0 && dst.length() != entry.size)) {
                            copyReadOnly(zip.getInputStream(entry), dst)
                            onLog("Extracted $fileName ($targetAbi) from ${File(apkPath).name}")
                        }
                        staged[fileName] = dst
                    }
                }
            }
        }

        return ExtractedLibs(destDir, targetAbi, staged)
    }

    private fun copyReadOnly(input: java.io.InputStream, dest: File) {
        if (dest.exists()) {
            dest.setWritable(true, true)
            dest.delete()
        }
        input.use { ins ->
            FileOutputStream(dest).use { out ->
                val buf = ByteArray(64 * 1024)
                while (true) {
                    val n = ins.read(buf)
                    if (n <= 0) break
                    out.write(buf, 0, n)
                }
            }
        }
        // Mark read-only before dynamic loading (Android 14+ safer DCL requirement)
        dest.setReadable(true, true)
        dest.setWritable(false, false)
    }
}
