package com.dartloader.launcher.ui

import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.padding
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Extension
import androidx.compose.material.icons.rounded.Memory
import androidx.compose.material.icons.rounded.PlayArrow
import androidx.compose.material.icons.rounded.Settings
import androidx.compose.material.icons.rounded.Terminal
import androidx.compose.material3.Icon
import androidx.compose.material3.NavigationBar
import androidx.compose.material3.NavigationBarItem
import androidx.compose.material3.NavigationBarItemDefaults
import androidx.compose.material3.Scaffold
import androidx.compose.material3.SnackbarHost
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.vector.ImageVector
import com.dartloader.launcher.ui.screens.HomeScreen
import com.dartloader.launcher.ui.screens.InspectorScreen
import com.dartloader.launcher.ui.screens.LogsScreen
import com.dartloader.launcher.ui.screens.ModsScreen
import com.dartloader.launcher.ui.screens.SettingsScreen
import com.dartloader.launcher.ui.theme.AmberPrimary
import com.dartloader.launcher.ui.theme.ObsidianBg
import com.dartloader.launcher.ui.theme.SurfaceCard
import com.dartloader.launcher.ui.theme.SurfaceElevated
import com.dartloader.launcher.ui.theme.TextSecondary

private data class NavTab(val route: String, val label: String, val icon: ImageVector)

private val NAV_TABS = listOf(
    NavTab("home", "Launch", Icons.Rounded.PlayArrow),
    NavTab("mods", "Mods", Icons.Rounded.Extension),
    NavTab("inspector", "ARM", Icons.Rounded.Memory),
    NavTab("logs", "Logs", Icons.Rounded.Terminal),
    NavTab("settings", "Settings", Icons.Rounded.Settings)
)

@Composable
fun LauncherNavHost(
    viewModel: MainViewModel,
    onLaunchGame: (safeMode: Boolean) -> Unit,
    onRequestModStorageAccess: () -> Unit
) {
    val state by viewModel.uiState.collectAsState()
    val snackbarHostState = remember { SnackbarHostState() }

    LaunchedEffect(state.bannerMessage) {
        val msg = state.bannerMessage ?: return@LaunchedEffect
        snackbarHostState.showSnackbar(msg)
        viewModel.dismissBanner()
    }

    Scaffold(
        containerColor = ObsidianBg,
        snackbarHost = { SnackbarHost(snackbarHostState) },
        bottomBar = {
            NavigationBar(containerColor = SurfaceCard) {
                NAV_TABS.forEach { tab ->
                    val selected = state.currentRoute == tab.route
                    NavigationBarItem(
                        selected = selected,
                        onClick = { viewModel.navigateTo(tab.route) },
                        icon = { Icon(tab.icon, contentDescription = tab.label) },
                        label = { Text(tab.label) },
                        colors = NavigationBarItemDefaults.colors(
                            selectedIconColor = AmberPrimary,
                            selectedTextColor = AmberPrimary,
                            indicatorColor = SurfaceElevated,
                            unselectedIconColor = TextSecondary,
                            unselectedTextColor = TextSecondary
                        )
                    )
                }
            }
        }
    ) { padding ->
        Box(modifier = Modifier.padding(padding)) {
            when (state.currentRoute) {
                "home" -> HomeScreen(
                    state = state,
                    onLaunch = { onLaunchGame(state.settings.safeMode) },
                    onLaunchSafeMode = { onLaunchGame(true) },
                    onPrecompile = viewModel::precompileAllEnabled,
                    onOpenMods = { viewModel.navigateTo("mods") },
                    onOpenLogs = { viewModel.navigateTo("logs") },
                    onDismissCrash = viewModel::clearCrashFlag,
                    onRefresh = viewModel::refreshAll
                )
                "mods" -> ModsScreen(
                    state = state,
                    onImport = viewModel::importMod,
                    onToggle = viewModel::toggleMod,
                    onInspect = { viewModel.inspectMod(it) },
                    onDelete = viewModel::deleteMod,
                    onPrecompileAll = viewModel::precompileAllEnabled,
                    onRequestStorageAccess = onRequestModStorageAccess,
                    onOpenCatalog = viewModel::openModCatalog,
                    onCloseCatalog = viewModel::closeModCatalog,
                    onCatalogSearchChange = viewModel::setCatalogSearchQuery,
                    onRefreshCatalog = viewModel::refreshModCatalog,
                    onLoadMoreCatalog = viewModel::loadMoreCatalogMods,
                    onDownloadCatalogMod = viewModel::downloadCatalogMod
                )
                "inspector" -> InspectorScreen(
                    state = state,
                    onSelectMod = viewModel::selectInspectMod,
                    onSelectArch = viewModel::selectInspectArch,
                    onTranslate = { viewModel.runTranslation() }
                )
                "logs" -> LogsScreen(
                    state = state,
                    onRefresh = viewModel::refreshAll,
                    onClear = viewModel::clearLogs,
                    onClearCrash = viewModel::clearCrashFlag
                )
                "settings" -> SettingsScreen(
                    state = state,
                    onSelectVariant = viewModel::setVariant,
                    onUpdateSettings = viewModel::updateSettings,
                    onClearCache = viewModel::clearCache,
                    onRequestModStorageAccess = onRequestModStorageAccess
                )
            }
        }
    }
}
