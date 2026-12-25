# DartLoader

**DartLoader** is a Geode-style standalone Android launcher and native C++17 translation engine for **Bloons TD 6** (MelonLoader `.dll` mods). Instead of patching or re-signing the game APK, it hosts the unmodified installed Bloons TD 6 `UnityPlayer` activity in an isolated `:game` process and translates `.NET` CIL mod assemblies ahead of time into native **ARM64 (AArch64)** and **ARM32 (ARMv7-A + VFPv3-D16 softfp)** machine code.

## Architecture

```text
+-----------------------------------------------------------------------+
| DartLoader Android App (com.dartloader.launcher, Kotlin + Compose M3) |
|  - MainActivity: Launch, Mods, ARM Inspector, Logs, Settings          |
|    - Separate app/native log and Android Logcat tabs; copyable logs   |
|  - GameHostActivity (android:process=":game"):                        |
|      1. Locates unmodified BTD6 (Play Store / Netflix / custom pkg)   |
|      2. Stages matching ABI .so libs (libmain, libunity, libil2cpp)   |
|         as read-only into app-private files/copied_libs/              |
|      3. Mounts base + split APK DEX & AssetManager/Resources while    |
|         keeping writable storage in DartLoader's sandbox              |
|      4. Lets BTD6's NativeLoader load Unity .so files via its DEX     |
|         ClassLoader so JNI can resolve Unity classes                  |
|      5. Instantiates UnityPlayer / UnityPlayerForActivityOrService    |
|      6. Exposes UnityPlayer.currentActivity to native-attached JNI    |
|         threads with a minimal system-loader shim; real Unity classes  |
|         remain child-first in the BTD6 ClassLoader                    |
+-----------------------------------+-----------------------------------+
                                    | JNI (libdartloader.so)
+-----------------------------------v-----------------------------------+
| Shared C++17 Native Engine (native/core/)                             |
|  - pe_clr:       ECMA-335 PE32/PE32+ & CLR parser, [MelonInfo],       |
|                  [MelonGame], [MelonPriority], [MelonDependency],     |
|                  [HarmonyPatch/Prefix/Postfix/Transpiler], #US        |
|  - cil_decoder:  1-byte & 0xFE CIL decoder, switch tables, forward    |
|                  stack-type analyzer                                  |
|  - codegen_arm64: AArch64 encoder (AAPCS64, 16B-aligned frames,       |
|                  NaN-aware FCMP, direct sibling BL, native thunks)    |
|  - codegen_arm32: ARMv7-A A32 + VFPv3-D16 softfp encoder (8B-aligned  |
|                  frames, blx r12 interworking, MathOp helpers)        |
|  - elf_emitter:  ELF64 EM_AARCH64 / ELF32 EM_ARM ET_DYN .so emitter   |
|                  (e_flags=0x05000200) + cached .dmod container        |
|  - disasm:       Built-in ARM64/ARM32 disassembler (for UI & CLI)     |
|  - hook_engine:  Inline detour & instruction-relocating trampoline    |
|                  builder (ARM64 16B / ARM32 8B, W^X mapping)          |
|  - il2cpp_bridge: dlsym bridge over libil2cpp.so + metadata check     |
|  - melon_runtime: Priority/topo-sorted mod loader, W^X mmap(RW)->     |
|                  mprotect(RX) execution, 17-slot runtime vtable,      |
|                  Harmony Prefix/Original/Postfix hook chains,         |
|                  MelonLogger / MelonPreferences shims                 |
+-----------------------------------------------------------------------+
```

### Native-thread JNI class lookup

ART resolves `JNIEnv::FindClass` on native-attached threads through the process system ClassLoader, not the BTD6 ClassLoader that loaded Unity's native libraries. DartLoader therefore defines a minimal `com.unity3d.player.UnityPlayer` shim in the system loader containing only Unity's conventional `currentActivity` field, and mirrors the hosted Activity into it. The custom game loader is child-first for `com.unity3d.player.*`, so Java-side Unity code still uses BTD6's real `UnityPlayer` and `NativeLoader`; DartLoader does not append the full BTD6 APK to the system loader's search path.

## Runtime & Codegen ABI

Every translated method uses a canonical entry point:

```cpp
uint64_t fn(DartVmContext* ctx, const uint64_t* args);
```

- **Evaluation stack**: contiguous 8-byte slots (`I32` sign-extended, `I64`/`Ptr`/`ByRef` 64-bit, `F32` low 32 bits, `F64` 64 bits).
- **Runtime vtable** (`native/core/include/dartloader/runtime_abi.hpp`): 17 pointer-sized helper slots (`VtableSlot::0..16`). Every helper takes at most 4 integer/pointer arguments and returns `uint64_t` in `x0` (ARM64) or `r0:r1` (ARM32 softfp), passing pointers into the caller's eval stack for wider/multi-slot operations so no stack arguments cross the boundary.
- **ARM64 registers**: `x19 = ctx`, `x20 = args/locals`, `x21 = eval_sp`; saves `x29, x30, x19-x22` (48 bytes), 16-byte stack alignment.
- **ARM32 registers**: `r4 = ctx`, `r5 = args/locals`, `r6 = eval_sp`, `r11 = fp`; saves `{r4-r8, r10, r11, lr}` (32 bytes), 8-byte stack alignment, softfp ABI (`EF_ARM_ABI_FLOAT_SOFT`).
- **Execution model**: Translated mods are cached as `.dmod` images keyed by SHA-256 + arch + ABI version and mapped via strict W^X (`mmap(RW)` -> copy & relocate -> `mprotect(RX)`), avoiding `dlopen` from writable app-private directories on Android 10+. Standalone ELF64/ELF32 `ET_DYN` `.so` libraries can also be exported for inspection or tooling.

## Repository Layout

| Path | Description |
| --- | --- |
| `app/` | Android launcher (`com.dartloader.launcher`, minSdk 24, targetSdk 35, `arm64-v8a` + `armeabi-v7a`) |
| `native/core/` | Zero-dependency C++17 parser, CIL decoder, ARM64/ARM32 codegen, ELF/DMOD emitter, hook engine, IL2CPP bridge, MelonLoader runtime, and JNI bridge |
| `native/cli/` | Standalone host CLI (`dartloader-cli`) sharing `dartloader_core` |
| `tools/build_sample_mods.py` | Pure-Python ECMA-335 `.dll` builder generating 4 test mods in `samples/` |
| `tests/test_core.cpp` | C++17 unit test suite (12 suites covering PE/CLR, ELF/DMOD, hooks, math ops, runtime, Safe Mode) |
| `tests/verify_arm.py` | End-to-end `readelf` + Capstone + Unicorn emulator verifier for generated ARM64 & ARM32 machine code |
| `.github/workflows/android-build.yml` | GitHub Actions workflow building/testing the native engine and assembling the debug APK |

## Building & Testing the Native Engine (Host)

Requirements: `g++` (C++17), `make`, `python3`, `binutils` (`readelf`), and optionally `capstone` + `unicorn` for full ARM64/ARM32 emulation checks.

```bash
# 1. Generate the 4 sample MelonLoader .dll mods
python3 tools/build_sample_mods.py

# 2. Build dartloader-cli and run C++ unit tests
make -C native -j$(nproc) test

# 3. Verify emitted ELF headers, Capstone disassembly, and Unicorn execution (ARM64 + ARM32)
python3 -m pip install capstone unicorn
python3 tests/verify_arm.py
```

### Host CLI Examples

```bash
# Inspect a MelonLoader mod and its CIL bytecode
./native/build/dartloader-cli inspect samples/DoubleCashMod.dll --cil

# Translate to ARM64 ELF .so + .dmod with inline disassembly
./native/build/dartloader-cli translate samples/DoubleCashMod.dll \
  --arch arm64 --out-elf /tmp/doublecash_arm64.so --out-dmod /tmp/doublecash_arm64.dmod --disasm

# Translate to ARM32 (armeabi-v7a) ELF .so
./native/build/dartloader-cli translate samples/MathBenchMod.dll \
  --arch arm32 --out-elf /tmp/math_arm32.so --json

# Validate a Unity IL2CPP global-metadata.dat header
./native/build/dartloader-cli verify-metadata /path/to/global-metadata.dat
```

## Building the Android APK

Open the repository root in **Android Studio** (JDK 17, Android SDK 35, NDK `27.2.12479018`, CMake `3.22.1`) or run via Gradle 8.11.1 / GitHub Actions (`.github/workflows/android-build.yml`):

```bash
gradle assembleDebug
```

*(Note: `gradle/wrapper/gradle-wrapper.jar` is intentionally omitted from git; Android Studio and `gradle/actions/setup-gradle` supply Gradle 8.11.1 using `gradle/wrapper/gradle-wrapper.properties`.)*

### Mod storage

Original `.dll` files and translated outputs are stored outside `Downloads`, in a folder beside it. Each installed BTD6 package uses one directory named for its dotted package identifier; game updates reuse the same folders, for example:

```text
/storage/emulated/0/DartLoader/com.ninjakiwi.bloonstd6/Mods/
/storage/emulated/0/DartLoader/com.ninjakiwi.bloonstd6/Translated/
```

Mod and translated-output folders are package-only and are reused across game updates. Native preferences stay private and version-specific under the app's internal `DartLoader/<package>/<version>/Prefs` path; disabled-mod preferences are also scoped by package and version. On Android 11 and newer, grant DartLoader **All files access** from the Mods or Settings screen to use the shared folders. Until permission is granted, the launcher uses a private package-only fallback and displays the current and public paths. Existing files are migrated from both earlier versioned layouts on first access. Shared-storage access must be verified on-device; the launcher reports whether it actually selected the shared path. After shared access is granted, DartLoader checks the active package's shared `Mods` folder for `Btd6ModHelper.dll`; only when it is absent does DartLoader resolve the latest `gurrenm3/BTD-Mod-Helper` GitHub release at runtime, download that DLL, and validate it before installation. An existing copy is left untouched.

### In-app BTD Mod Helper catalog

The Mods screen can browse the BTD Mod Helper catalog without leaving DartLoader. It searches GitHub repositories tagged `btd6-mod` and `btd6-mods`, reads `ModHelperData.cs`/`.json`/`.txt` and monorepo `ModHelperMods.json`, and applies the helper's `modders.json` verified/banned policy. Entries explicitly targeting a BTD6 major version below 40 are hidden; entries with no parseable target remain visible. DLLs or ZIP release assets are downloaded in-app and passed through the same native .NET/MelonLoader validation as local imports before they are saved in the active package's `Mods` folder. Catalog search uses GitHub's unauthenticated API and can be rate-limited.

Catalog metadata can be stale or incomplete: game-version targets are advisory, a mod's MelonLoader metadata does not prove DartLoader runtime compatibility, and dependencies are not fetched automatically. A downloaded DLL is executable code inside the game process. Mod Helper's verified-author marker is not a security audit, and native validation checks assembly/metadata rather than behavior; only install mods from authors and repositories you trust. After reproducing a startup stall or exit, use **Logs & Diagnostics → Logcat → Refresh → Copy** and include the first `GameHost` line (it identifies the DartLoader build revision), `GameManifest`, `GameManifestComponents`, `GameApplicationProbe`, `ActivityLaunch`/`ActivityResult`, `UnityMainMessage`, any Unity `AndroidJavaException`, and nearby `Lifecycle` entries—especially `onUserLeaveHint`, `onPause`, `onStop`, and `onRestart`—or `FinishRequest` entries. These key diagnostics are mirrored to Android Logcat, so they remain available if the saved App/Native Runtime Log is cleared.

### Deep Links

- `dartloader://main/launch` — Launch Bloons TD 6 directly
- `dartloader://main/launch?safe-mode=true` — Launch in Safe Mode (0 mods)
- `dartloader://mods` — Open the Mods screen
- `dartloader://inspector` — Open the ARM Translation Inspector
- `dartloader://logs` — Open Logs & Crash reports
- `dartloader://settings` — Open Settings

## Current Scope & Limitations

- **Unmodified APK hosting constraints**: Hosting BTD6 under `com.dartloader.launcher` uses DartLoader's own app sandbox for saves/prefs and does not replicate Ninja Kiwi's signing certificate, so Google Play Services / Play Integrity checks and Netflix licensing checks may block online features or require linking a Ninja Kiwi account.
- **Android W^X & SELinux**: On some devices/Android versions (e.g. Android 14+ or strict SELinux/CFI policies), `System.load` of third-party APK `.so`s or `mprotect(PROT_READ | PROT_EXEC)` on anonymous memory may be restricted.
- **Harmony & CIL coverage**: Covers core numeric/branch/switch/call/ref/field/array/string/object CIL instructions plus `Prefix`/`Postfix` Harmony hooks; `Transpiler` patches, generic runtime instantiation, managed exception dispatch (`try`/`catch`), and ARM64 floating-point-argument Harmony trampoline forwarding (`d0..d7`) are not yet implemented (ARM32 softfp passes floats in `r0..r3`, and Thumb-2 hook targets are rejected).
- **External mod dependencies**: Mods referencing `Btd6ModHelper.dll` (or PC-only Win32/Mono APIs) require those managed assemblies and corresponding runtime shims to be imported alongside the mod.

## License

MIT — see [LICENSE](LICENSE).
