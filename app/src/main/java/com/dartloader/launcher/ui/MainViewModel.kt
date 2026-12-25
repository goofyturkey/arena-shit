package com.dartloader.launcher.ui

import android.app.Application
import android.net.Uri
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.dartloader.launcher.data.BtdModCatalogEntry
import com.dartloader.launcher.data.BtdModCatalogRepository
import com.dartloader.launcher.data.CrashSentinel
import com.dartloader.launcher.data.GameVariant
import com.dartloader.launcher.data.InstalledGameInfo
import com.dartloader.launcher.data.InstalledMod
import com.dartloader.launcher.data.LauncherSettings
import com.dartloader.launcher.data.LogcatReader
import com.dartloader.launcher.data.ModRepository
import com.dartloader.launcher.data.ModStorage
import com.dartloader.launcher.data.PreferencesStore
import com.dartloader.launcher.data.RuntimeStatus
import com.dartloader.launcher.data.TargetArch
import com.dartloader.launcher.data.TranslationReport
import com.dartloader.launcher.game.GamePackageLocator
import com.dartloader.launcher.nativebridge.NativeBridge
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch

data class LauncherUiState(
    val settings: LauncherSettings = LauncherSettings(),
    val nativeVersion: String = "0.1.0",
    val hostAbi: String = "arm64-v8a",
    val nativeLoaded: Boolean = false,
    val nativeError: String? = null,
    val gameInfo: InstalledGameInfo? = null,
    val mods: List<InstalledMod> = emptyList(),
    val catalogVisible: Boolean = false,
    val catalogMods: List<BtdModCatalogEntry> = emptyList(),
    val catalogPage: Int = 0,
    val catalogHasMore: Boolean = false,
    val catalogTotalRepositories: Int = 0,
    val catalogForceVerifiedOnly: Boolean = false,
    val catalogLoading: Boolean = false,
    val catalogError: String? = null,
    val catalogSearchQuery: String = "",
    val catalogDownloadingId: String? = null,
    val runtimeStatus: RuntimeStatus = RuntimeStatus(),
    val sessionLogLines: List<String> = emptyList(),
    val logcatLines: List<String> = emptyList(),
    val logcatError: String? = null,
    val logcatCapturedAt: Long? = null,
    val previousCrashDetected: Boolean = false,
    val lastCrashReport: String? = null,
    val sharedModStorageAccess: Boolean = false,
    val modStoragePath: String = "",
    val publicModStoragePath: String = "",
    val selectedModId: String? = null,
    val inspectArch: TargetArch = TargetArch.ARM64,
    val isTranslating: Boolean = false,
    val translationReport: TranslationReport? = null,
    val isBusy: Boolean = false,
    val bannerMessage: String? = null,
    val currentRoute: String = "home"
) {
    val enabledModCount: Int get() = mods.count { it.enabled && it.inspection.ok && it.inspection.targetsBtd6 }
    val selectedMod: InstalledMod? get() = mods.firstOrNull { it.id == selectedModId } ?: mods.firstOrNull()
    val abiCompatible: Boolean
        get() = gameInfo == null || gameInfo.availableAbis.isEmpty() || hostAbi in gameInfo.availableAbis
}

private fun versionPrefixMatches(declared: String, installed: String): Boolean {
    val declaredParts = Regex("\\d+").findAll(declared).mapNotNull { it.value.toIntOrNull() }.toList()
    val installedParts = Regex("\\d+").findAll(installed).mapNotNull { it.value.toIntOrNull() }.toList()
    return declaredParts.isNotEmpty() && declaredParts.size <= installedParts.size &&
        declaredParts.indices.all { declaredParts[it] == installedParts[it] }
}

class MainViewModel(application: Application) : AndroidViewModel(application) {
    private val prefs = PreferencesStore(application)
    private val repo = ModRepository(application, prefs)
    private val catalog = BtdModCatalogRepository()
    private val sentinel = CrashSentinel(application)
    private var helperSetupJob: Job? = null

    private val _uiState = MutableStateFlow(LauncherUiState())
    val uiState: StateFlow<LauncherUiState> = _uiState.asStateFlow()

    init {
        refreshAll()
    }

    fun navigateTo(route: String) {
        _uiState.update { it.copy(currentRoute = route) }
    }

    fun dismissBanner() {
        _uiState.update { it.copy(bannerMessage = null) }
    }

    fun openModCatalog() {
        _uiState.update { it.copy(catalogVisible = true) }
        val state = _uiState.value
        if (state.catalogPage == 0 && !state.catalogLoading) loadCatalogPage(1, replace = true)
    }

    fun closeModCatalog() {
        _uiState.update { it.copy(catalogVisible = false) }
    }

    fun setCatalogSearchQuery(query: String) {
        _uiState.update { it.copy(catalogSearchQuery = query) }
    }

    fun refreshModCatalog() {
        loadCatalogPage(1, replace = true)
    }

    fun loadMoreCatalogMods() {
        val state = _uiState.value
        if (state.catalogHasMore && !state.catalogLoading) {
            loadCatalogPage(state.catalogPage + 1, replace = false)
        }
    }

    private fun loadCatalogPage(page: Int, replace: Boolean) {
        if (_uiState.value.catalogLoading) return
        _uiState.update { it.copy(catalogLoading = true, catalogError = null) }
        viewModelScope.launch(Dispatchers.IO) {
            try {
                val result = catalog.loadPage(page)
                _uiState.update { current ->
                    val entries = if (replace) result.mods else current.catalogMods + result.mods
                    current.copy(
                        catalogMods = entries.distinctBy { it.identifier.lowercase() },
                        catalogPage = result.currentPage,
                        catalogHasMore = result.hasMore,
                        catalogTotalRepositories = result.totalRepositories,
                        catalogForceVerifiedOnly = result.forceVerifiedOnly,
                        catalogLoading = false,
                        catalogError = null
                    )
                }
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (error: Exception) {
                val message = error.message.orEmpty()
                val userMessage = when {
                    message.contains("rate limit", ignoreCase = true) ||
                        message.contains("HTTP 403", ignoreCase = true) ||
                        message.contains("HTTP 429", ignoreCase = true) ->
                        "GitHub's unauthenticated API limit was reached or access was refused. Wait and retry. $message"
                    message.isNotBlank() -> message
                    else -> "Could not load the BTD Mod Helper catalog. Check your connection and retry."
                }
                _uiState.update { it.copy(catalogLoading = false, catalogError = userMessage) }
            }
        }
    }

    fun downloadCatalogMod(entry: BtdModCatalogEntry) {
        if (_uiState.value.catalogDownloadingId != null) return
        _uiState.update { it.copy(catalogDownloadingId = entry.identifier, catalogError = null) }
        viewModelScope.launch(Dispatchers.IO) {
            try {
                val downloaded = catalog.download(entry)
                val installed = repo.importDownloadedMod(downloaded.fileName, downloaded.bytes).getOrThrow()
                val targetVersion = entry.worksOnVersion.ifBlank { "not declared" }
                val installedVersion = _uiState.value.gameInfo?.versionName?.takeIf { it.isNotBlank() } ?: "unknown"
                val compatibility = if (entry.worksOnVersion.isBlank()) {
                    "Game version is not declared in catalog metadata."
                } else if (versionPrefixMatches(entry.worksOnVersion, installedVersion)) {
                    "Catalog target matches installed game $installedVersion."
                } else {
                    "Catalog target $targetVersion may not match installed game $installedVersion."
                }
                val message = "Downloaded and native-validated ${installed.displayName}. $compatibility " +
                    "Review dependencies and loader compatibility before launching."
                _uiState.update { it.copy(catalogDownloadingId = null, bannerMessage = message) }
                refreshAll()
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (error: Exception) {
                val detail = error.message.orEmpty()
                val message = if (detail.contains("rate limit", ignoreCase = true) ||
                    detail.contains("HTTP 403", ignoreCase = true) ||
                    detail.contains("HTTP 429", ignoreCase = true)) {
                    "GitHub rate limit/access error while downloading. Wait and retry. $detail"
                } else {
                    "Download failed: ${detail.ifBlank { "unknown error" }}"
                }
                _uiState.update { it.copy(catalogDownloadingId = null, bannerMessage = message) }
            }
        }
    }

    /** Check the real permission result before setting up the helper in the shared Mods folder. */
    fun onModStoragePermissionResult() {
        val context = getApplication<Application>()
        if (!ModStorage.hasSharedStorageAccess(context)) {
            refreshAll()
            return
        }
        if (helperSetupJob?.isActive == true) return

        helperSetupJob = viewModelScope.launch(Dispatchers.IO) {
            try {
                val settings = prefs.load()
                val packageName = settings.activePackageName
                if (packageName.isBlank()) {
                    _uiState.update {
                        it.copy(bannerMessage = "Select an active game package before setting up BTD Mod Helper.")
                    }
                    return@launch
                }

                val game = GamePackageLocator.locate(context, packageName, _uiState.value.hostAbi)
                repo.selectGame(game, packageName)
                val storage = repo.storageLocation()
                if (!storage.usingSharedStorage) {
                    _uiState.update {
                        it.copy(
                            bannerMessage = "Shared storage is not writable, so BTD Mod Helper was not downloaded. " +
                                "The launcher is still using its private Mods folder."
                        )
                    }
                    return@launch
                }

                if (repo.findBtdModHelper() != null) {
                    _uiState.update {
                        it.copy(
                            bannerMessage = "BTD Mod Helper is already in ${storage.modsDirectory.absolutePath}; " +
                                "no download was needed."
                        )
                    }
                    return@launch
                }

                _uiState.update {
                    it.copy(bannerMessage = "BTD Mod Helper is missing. Checking the latest GitHub release…")
                }
                val download = catalog.downloadLatestBtdModHelper()
                check(ModStorage.hasSharedStorageAccess(context)) {
                    "Shared storage permission was revoked before BTD Mod Helper could be installed"
                }
                check(prefs.load().activePackageName == packageName) {
                    "The active game changed before BTD Mod Helper could be installed"
                }
                val currentStorage = repo.storageLocation()
                check(currentStorage.usingSharedStorage &&
                    currentStorage.modsDirectory.absolutePath == storage.modsDirectory.absolutePath) {
                    "The active shared Mods folder changed before BTD Mod Helper could be installed"
                }
                val installed = repo.installBtdModHelperIfMissing(download).getOrThrow()
                val message = if (installed == null) {
                    "BTD Mod Helper appeared while the latest release was downloading; the existing copy was kept."
                } else {
                    "Installed ${installed.fileName} from the latest GitHub release to ${storage.modsDirectory.absolutePath}."
                }
                _uiState.update { it.copy(bannerMessage = message) }
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (error: Exception) {
                val detail = error.message.orEmpty()
                val message = if (detail.contains("rate limit", ignoreCase = true) ||
                    detail.contains("HTTP 403", ignoreCase = true) ||
                    detail.contains("HTTP 429", ignoreCase = true)) {
                    "GitHub rate-limited or refused the BTD Mod Helper setup request. $detail"
                } else {
                    "Automatic BTD Mod Helper setup failed: ${detail.ifBlank { "unknown error" }}"
                }
                _uiState.update { it.copy(bannerMessage = message) }
            } finally {
                helperSetupJob = null
                refreshAll()
            }
        }
    }

    fun refreshAll() {
        viewModelScope.launch(Dispatchers.IO) {
            val loaded = NativeBridge.ensureLoaded()
            val settings = prefs.load()
            val hostAbi = NativeBridge.hostAbi()
            val version = NativeBridge.version()
            val game = GamePackageLocator.locate(getApplication(), settings.activePackageName, hostAbi)
            repo.selectGame(game, settings.activePackageName)
            val storageLocation = repo.storageLocation()
            if (loaded) {
                NativeBridge.nativeConfigure(
                    storageLocation.modsDirectory.absolutePath,
                    storageLocation.translatedDirectory.absolutePath,
                    storageLocation.preferencesDirectory.absolutePath,
                    settings.safeMode,
                    settings.emitAotElf
                )
            }
            val mods = repo.listMods()
            val status = NativeBridge.getStatus()
            val logs = sentinel.readSessionLog()
            val crashed = sentinel.didPreviousLaunchCrash()
            val crashText = sentinel.readLastCrash()
            val logcat = LogcatReader.capture()

            _uiState.update { prev ->
                val keptSelection = prev.selectedModId?.takeIf { id -> mods.any { it.id == id } }
                    ?: mods.firstOrNull()?.id
                prev.copy(
                    settings = settings,
                    nativeVersion = version,
                    hostAbi = hostAbi,
                    nativeLoaded = loaded,
                    nativeError = NativeBridge.loadError,
                    gameInfo = game,
                    mods = mods,
                    runtimeStatus = status,
                    sessionLogLines = logs,
                    logcatLines = logcat.lines,
                    logcatError = logcat.error,
                    logcatCapturedAt = System.currentTimeMillis(),
                    previousCrashDetected = crashed,
                    lastCrashReport = crashText,
                    sharedModStorageAccess = storageLocation.usingSharedStorage,
                    modStoragePath = storageLocation.gameDirectory.absolutePath,
                    publicModStoragePath = storageLocation.publicGameDirectory.absolutePath,
                    selectedModId = keptSelection,
                    inspectArch = settings.inspectArch
                )
            }
        }
    }

    fun importMod(uri: Uri) {
        viewModelScope.launch(Dispatchers.IO) {
            _uiState.update { it.copy(isBusy = true) }
            val result = repo.importMod(uri)
            val msg = result.fold(
                onSuccess = { "Imported ${it.displayName} (${it.inspection.methodCount} methods)" },
                onFailure = { "Import failed: ${it.message}" }
            )
            _uiState.update { it.copy(isBusy = false, bannerMessage = msg) }
            refreshAll()
        }
    }

    fun toggleMod(mod: InstalledMod, enabled: Boolean) {
        repo.setEnabled(mod, enabled)
        refreshAll()
    }

    fun deleteMod(mod: InstalledMod) {
        viewModelScope.launch(Dispatchers.IO) {
            repo.deleteMod(mod)
            _uiState.update {
                it.copy(
                    bannerMessage = "Removed ${mod.displayName}",
                    translationReport = if (it.selectedModId == mod.id) null else it.translationReport
                )
            }
            refreshAll()
        }
    }

    fun inspectMod(mod: InstalledMod, arch: TargetArch = _uiState.value.inspectArch) {
        _uiState.update {
            it.copy(selectedModId = mod.id, inspectArch = arch, currentRoute = "inspector")
        }
        runTranslation(mod, arch)
    }

    fun selectInspectMod(modId: String) {
        _uiState.update { it.copy(selectedModId = modId, translationReport = null) }
    }

    fun selectInspectArch(arch: TargetArch) {
        _uiState.update { it.copy(inspectArch = arch) }
        val updated = _uiState.value.settings.copy(inspectArch = arch)
        prefs.save(updated)
        _uiState.value.selectedMod?.let { runTranslation(it, arch) }
    }

    fun runTranslation(mod: InstalledMod? = _uiState.value.selectedMod, arch: TargetArch = _uiState.value.inspectArch) {
        val target = mod ?: return
        viewModelScope.launch(Dispatchers.IO) {
            _uiState.update { it.copy(isTranslating = true) }
            val report = repo.compileMod(
                mod = target,
                arch = arch,
                emitElf = _uiState.value.settings.emitAotElf,
                includeDisasm = true
            )
            val mods = repo.listMods()
            _uiState.update {
                it.copy(
                    isTranslating = false,
                    translationReport = report,
                    mods = mods,
                    bannerMessage = if (report.ok) {
                        "Translated ${target.displayName} -> ${arch.abi} (${report.compiledMethods} methods, ${"%.0f".format(report.coveragePercent)}% IL)"
                    } else {
                        "Translation error: ${report.error}"
                    }
                )
            }
        }
    }

    fun precompileAllEnabled() {
        viewModelScope.launch(Dispatchers.IO) {
            _uiState.update { it.copy(isBusy = true) }
            val hostArch = if (_uiState.value.hostAbi == "armeabi-v7a") TargetArch.ARM32 else TargetArch.ARM64
            val enabled = _uiState.value.mods.filter { it.enabled && it.inspection.ok }
            var okCount = 0
            for (m in enabled) {
                val r = repo.compileMod(m, hostArch, _uiState.value.settings.emitAotElf, includeDisasm = false)
                if (r.ok) ++okCount
            }
            _uiState.update {
                it.copy(
                    isBusy = false,
                    bannerMessage = "Compiled $okCount/${enabled.size} enabled mod(s) for ${hostArch.abi}"
                )
            }
            refreshAll()
        }
    }

    fun updateSettings(transform: (LauncherSettings) -> LauncherSettings) {
        val next = transform(_uiState.value.settings)
        prefs.save(next)
        _uiState.update { it.copy(settings = next, inspectArch = next.inspectArch) }
        refreshAll()
    }

    fun setVariant(variant: GameVariant) = updateSettings { it.copy(variant = variant) }

    fun clearCache() {
        viewModelScope.launch(Dispatchers.IO) {
            repo.clearCache()
            _uiState.update { it.copy(bannerMessage = "Cleared translated ARM64/ARM32 cache") }
            refreshAll()
        }
    }

    fun clearCrashFlag() {
        sentinel.clearCrashFlag()
        refreshAll()
    }

    fun clearLogs() {
        NativeBridge.nativeClearLogs()
        sentinel.resetSessionLog()
        refreshAll()
    }
}
