package com.melody.next.ui

import androidx.activity.compose.BackHandler
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.slideInVertically
import androidx.compose.animation.slideOutVertically
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.consumeWindowInsets
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.automirrored.filled.PlaylistAdd
import androidx.compose.material.icons.automirrored.filled.QueueMusic
import androidx.compose.material.icons.filled.DeleteSweep
import androidx.compose.material.icons.filled.LibraryMusic
import androidx.compose.material.icons.filled.Search
import androidx.compose.material.icons.filled.Speaker
import androidx.compose.material.icons.filled.Tune
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.NavigationBar
import androidx.compose.material3.NavigationBarItem
import androidx.compose.material3.NavigationBarItemDefaults
import androidx.compose.material3.Scaffold
import androidx.compose.material3.SnackbarDuration
import androidx.compose.material3.SnackbarHost
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.SnackbarResult
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.melody.next.engine.ConnectionState

@Composable
fun MainScreen(vm: MainViewModel, onChangeEngine: () -> Unit) {
    var settings by rememberSaveable { mutableStateOf(false) }
    var outputs by remember { mutableStateOf(false) }
    var savingQueue by remember { mutableStateOf(false) }
    val connection by vm.client.connection.collectAsState()
    // The queue is the followed engine's: where the music is.
    val followed by vm.app.followed.collectAsState()
    val queue by followed.queue.collectAsState()
    val snackbar = remember { SnackbarHostState() }
    val tab = vm.tab

    // Back leaves a drill-down first -- to the tab it was opened from -- then goes home to the library.
    BackHandler(enabled = tab == Tabs.LIBRARY && vm.levels.size > 1) { vm.back() }
    BackHandler(enabled = tab != Tabs.LIBRARY) { vm.tab = Tabs.LIBRARY }

    LaunchedEffect(vm.message) {
        val text = vm.message ?: return@LaunchedEffect
        val undo = vm.undo
        val result = snackbar.showSnackbar(
            text,
            actionLabel = if (undo != null) "Undo" else null,
            duration = if (undo != null) SnackbarDuration.Long else SnackbarDuration.Short,
        )
        if (result == SnackbarResult.ActionPerformed) undo?.invoke()
        vm.messageShown()
    }

    val engineName = (connection as? ConnectionState.Connected)?.name
    val upNext by followed.upNext.collectAsState()
    val tones = LocalTones.current
    val drilling = tab == Tabs.LIBRARY && vm.levels.size > 1

    Box(Modifier.fillMaxSize()) {
        Scaffold(
            topBar = {
                Column(Modifier.statusBarsPadding()) {
                    if (drilling) {
                        // Inside the library: back, and the artist's name
                        // when it is their albums; an album shows its own.
                        Row(Modifier.fillMaxWidth().padding(start = 4.dp, end = 8.dp, top = 6.dp), verticalAlignment = Alignment.CenterVertically) {
                            IconButton(onClick = { vm.back() }) { Icon(Icons.AutoMirrored.Filled.ArrowBack, "Back") }
                            val level = vm.level
                            if (level is LibraryLevel.Albums) {
                                Text(level.artist.label, style = MaterialTheme.typography.titleLarge, maxLines = 1, overflow = TextOverflow.Ellipsis,
                                    modifier = Modifier.weight(1f).padding(start = 4.dp))
                            } else {
                                Spacer(Modifier.weight(1f))
                            }
                        }
                    } else {
                        val all = queue.size + upNext.size
                        ScreenHeader(
                            title = when (tab) { Tabs.LIBRARY -> "Library"; Tabs.SEARCH -> "Search"; else -> "Queue" },
                            subtitle = when (tab) {
                                Tabs.LIBRARY -> engineName
                                Tabs.QUEUE -> if (all == 0) null else "$all tracks · ${formatMinutes((queue + upNext).sumOf { it.durationMs.coerceAtLeast(0) })}"
                                else -> null
                            },
                        ) {
                            if (tab == Tabs.QUEUE && queue.isNotEmpty()) {
                                IconButton(onClick = { savingQueue = true }) { Icon(Icons.AutoMirrored.Filled.PlaylistAdd, "Save as a list", tint = tones.secondary) }
                                IconButton(onClick = { vm.clearQueue(followed) }) { Icon(Icons.Default.DeleteSweep, "Clear the queue", tint = tones.secondary) }
                            }
                            IconButton(onClick = { outputs = true }) { Icon(Icons.Default.Speaker, "Where it plays", tint = tones.secondary) }
                            IconButton(onClick = { settings = true }) { Icon(Icons.Default.Tune, "Settings", tint = tones.secondary) }
                        }
                    }
                }
            },
            bottomBar = {
                Column {
                    ConnectionBanner(connection)
                    BackgroundBanner(vm)
                    MiniPlayer(vm) { vm.nowPlaying = true }
                    Box(Modifier.fillMaxWidth().height(1.dp).background(MaterialTheme.colorScheme.outlineVariant))
                    NavigationBar(containerColor = MaterialTheme.colorScheme.surface, tonalElevation = 0.dp) {
                        val colors = NavigationBarItemDefaults.colors(
                            selectedIconColor = MaterialTheme.colorScheme.onSurface,
                            selectedTextColor = MaterialTheme.colorScheme.onSurface,
                            unselectedIconColor = tones.muted,
                            unselectedTextColor = tones.muted,
                            indicatorColor = Color.Transparent,
                        )
                        NavigationBarItem(
                            selected = tab == Tabs.LIBRARY,
                            onClick = { if (tab == Tabs.LIBRARY) vm.showTop(vm.levels.first()) else vm.tab = Tabs.LIBRARY },
                            icon = { Icon(Icons.Default.LibraryMusic, null) },
                            label = { Text("Library", style = MaterialTheme.typography.labelMedium) },
                            colors = colors,
                        )
                        NavigationBarItem(
                            selected = tab == Tabs.SEARCH, onClick = { vm.tab = Tabs.SEARCH },
                            icon = { Icon(Icons.Default.Search, null) },
                            label = { Text("Search", style = MaterialTheme.typography.labelMedium) },
                            colors = colors,
                        )
                        NavigationBarItem(
                            selected = tab == Tabs.QUEUE, onClick = { vm.tab = Tabs.QUEUE },
                            icon = { Icon(Icons.AutoMirrored.Filled.QueueMusic, null) },
                            label = { Text("Queue", style = MaterialTheme.typography.labelMedium) },
                            colors = colors,
                        )
                    }
                }
            },
            snackbarHost = { SnackbarHost(snackbar) },
            // The lists' own colour, so headers and rows sit on one ground.
            containerColor = MaterialTheme.colorScheme.surface,
        ) { padding ->
            Box(Modifier.padding(padding).consumeWindowInsets(padding)) {
                when (tab) {
                    Tabs.LIBRARY -> LibraryScreen(vm)
                    Tabs.SEARCH -> SearchScreen(vm)
                    else -> QueueScreen(vm, onBrowse = { vm.tab = Tabs.LIBRARY })
                }
            }
        }

        if (savingQueue) {
            NameDialog("Save the queue as a list", onDone = { name -> savingQueue = false; vm.saveQueue(followed, name) }) { savingQueue = false }
        }
        vm.acting?.let { ActionSheet(vm, it) }
        vm.addingToList?.let { AddToListSheet(vm, it) }
        if (outputs) OutputsSheet(vm) { outputs = false }

        AnimatedVisibility(vm.nowPlaying, enter = slideInVertically { it }, exit = slideOutVertically { it }) {
            NowPlayingScreen(vm, onOutputs = { outputs = true }) { vm.nowPlaying = false }
        }
        AnimatedVisibility(settings, enter = slideInVertically { it }, exit = slideOutVertically { it }) {
            SettingsScreen(vm, onChangeEngine = { settings = false; onChangeEngine() }) { settings = false }
        }
    }
}
