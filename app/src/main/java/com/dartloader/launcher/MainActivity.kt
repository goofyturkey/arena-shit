package com.dartloader.launcher

import android.content.Intent
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.viewModels
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.material3.Surface
import androidx.compose.ui.Modifier
import com.dartloader.launcher.ui.LauncherNavHost
import com.dartloader.launcher.ui.MainViewModel
import com.dartloader.launcher.ui.theme.DartLoaderTheme
import com.dartloader.launcher.ui.theme.ObsidianBg

class MainActivity : ComponentActivity() {
    private val viewModel: MainViewModel by viewModels()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        handleDeepLink(intent)

        setContent {
            DartLoaderTheme {
                Surface(modifier = Modifier.fillMaxSize(), color = ObsidianBg) {
                    LauncherNavHost(
                        viewModel = viewModel,
                        onLaunchGame = { safeMode -> launchGame(safeMode) }
                    )
                }
            }
        }
    }

    override fun onResume() {
        super.onResume()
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
