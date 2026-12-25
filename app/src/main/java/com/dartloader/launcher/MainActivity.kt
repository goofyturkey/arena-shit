package com.dartloader.launcher

import android.Manifest
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.provider.Settings
import android.util.Log
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.activity.viewModels
import androidx.compose.foundation.layout.fillMaxSize
import com.dartloader.launcher.data.CrashSentinel
import androidx.compose.material3.Surface
import androidx.compose.ui.Modifier
import com.dartloader.launcher.ui.LauncherNavHost
import com.dartloader.launcher.ui.MainViewModel
import com.dartloader.launcher.ui.theme.DartLoaderTheme
import com.dartloader.launcher.ui.theme.ObsidianBg

class MainActivity : ComponentActivity() {
    private val viewModel: MainViewModel by viewModels()
    private val crashSentinel by lazy { CrashSentinel(applicationContext) }
    private val allFilesAccessLauncher = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult()
    ) { viewModel.onModStoragePermissionResult() }
    private val legacyStoragePermissionLauncher = registerForActivityResult(
        ActivityResultContracts.RequestPermission()
    ) { viewModel.onModStoragePermissionResult() }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        handleDeepLink(intent)

        setContent {
            DartLoaderTheme {
                Surface(modifier = Modifier.fillMaxSize(), color = ObsidianBg) {
                    LauncherNavHost(
                        viewModel = viewModel,
                        onLaunchGame = { safeMode -> launchGame(safeMode) },
                        onRequestModStorageAccess = ::requestModStorageAccess
                    )
                }
            }
        }
    }

    override fun onResume() {
        super.onResume()
        val message = "MainActivity became visible; route=${viewModel.uiState.value.currentRoute}"
        Log.i("DartLoader/Launcher", message)
        crashSentinel.appendSessionLog("INFO", "LauncherLifecycle", message)
        viewModel.refreshAll()
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        handleDeepLink(intent)
    }

    private fun handleDeepLink(intent: Intent?) {
        val uri = intent?.data ?: return
        if (uri.scheme != "dartloader") return
        when (uri.host) {
            "main" -> {
                if (uri.path == "/launch") {
                    val safe = uri.getBooleanQueryParameter("safe-mode", false)
                    launchGame(safe)
                } else {
                    viewModel.navigateTo("home")
                }
            }
            "mods" -> viewModel.navigateTo("mods")
            "inspector", "compiler" -> viewModel.navigateTo("inspector")
            "logs", "crashes" -> viewModel.navigateTo("logs")
            "settings" -> viewModel.navigateTo("settings")
        }
    }

    private fun requestModStorageAccess() {
        when {
            Build.VERSION.SDK_INT >= Build.VERSION_CODES.R -> {
                val appSettings = Intent(
                    Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                    Uri.parse("package:$packageName")
                )
                runCatching { allFilesAccessLauncher.launch(appSettings) }
                    .onFailure {
                        runCatching {
                            allFilesAccessLauncher.launch(
                                Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION)
                            )
                        }.onFailure { viewModel.refreshAll() }
                    }
            }
            Build.VERSION.SDK_INT >= Build.VERSION_CODES.M ->
                legacyStoragePermissionLauncher.launch(Manifest.permission.WRITE_EXTERNAL_STORAGE)
            else -> viewModel.refreshAll()
        }
    }

    private fun launchGame(safeMode: Boolean) {
        val settings = viewModel.uiState.value.settings
        val intent = Intent(this, com.dartloader.launcher.game.GameHostActivity::class.java).apply {
            putExtra(com.dartloader.launcher.game.GameHostActivity.EXTRA_SAFE_MODE, safeMode)
            putExtra(com.dartloader.launcher.game.GameHostActivity.EXTRA_PACKAGE_NAME, settings.activePackageName)
            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        }
        startActivity(intent)
    }
}
