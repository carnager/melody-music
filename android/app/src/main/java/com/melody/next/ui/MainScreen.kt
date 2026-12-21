// SPDX-License-Identifier: GPL-3.0-only
package com.melody.next.ui

import androidx.activity.compose.BackHandler
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.selection.selectableGroup
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.automirrored.filled.PlaylistAdd
import androidx.compose.material.icons.automirrored.filled.QueueMusic
import androidx.compose.material.icons.filled.Clear
import androidx.compose.material.icons.filled.DeleteSweep
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.LibraryMusic
import androidx.compose.material.icons.filled.Album
import androidx.compose.material.icons.filled.Search
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material.icons.filled.Speaker
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveableStateHolder
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.platform.LocalSoftwareKeyboardController
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.melody.next.engine.ConnectionState
import com.melody.next.engine.EngineList
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.flow.onStart

@Composable
fun MainScreen(vm: MainViewModel, onChangeEngine: () -> Unit) {
    val nav = vm.navigation
    val current = nav.destination
    val playing = current == Destination.Player && !nav.inDetail
    val searching = current == Destination.Search && !nav.inDetail
    val connection by vm.client.connection.collectAsState()
    val followed by vm.app.followed.collectAsState()
    val snackbar = remember { SnackbarHostState() }
    var outputs by remember { mutableStateOf(false) }
    var savingQueue by remember(followed) { mutableStateOf(false) }
    val focus = LocalFocusManager.current
    val keyboard = LocalSoftwareKeyboardController.current
    val requester = remember { FocusRequester() }
    var focusSearch by remember { mutableStateOf(false) }
    val select: (Destination) -> Unit = { target ->
        if (target == Destination.Search && searching) {
            requester.requestFocus()
            keyboard?.show()
        } else {
            focus.clearFocus()
            focusSearch = target == Destination.Search
            vm.select(target)
        }
    }
    BackHandler(enabled = nav.canGoBack, onBack = vm::back)
    LaunchedEffect(searching, focusSearch) {
        if (searching && focusSearch) {
            requester.requestFocus()
            focusSearch = false
        }
    }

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

    // Lazy lists and grids already know how to save their scroll positions.
    // Keep them for a page's lifetime, including trips to another tab.
    val pages = rememberSaveableStateHolder()
    val retained = remember { mutableSetOf<Int>() }
    val ids = nav.pageIds
    SideEffect {
        (retained - ids).forEach { pages.removeState(it) }
        retained.retainAll(ids)
        retained.add(nav.page.id)
    }
    val onOutputs = {
        focus.clearFocus()
        outputs = true
    }
    val onSettings = { select(Destination.Settings) }
    Surface(Modifier.fillMaxSize()) {
        BoxWithConstraints(Modifier.safeDrawingPadding()) {
            val wide = maxWidth > maxHeight && maxWidth >= 520.dp
            // A landscape IME can leave barely enough height for two rows.
            val short = wide && maxHeight < 250.dp
            Row(Modifier.fillMaxSize()) {
                if (wide && !short) Destinations(current, rail = true, select)
                Scaffold(
                    modifier = Modifier.weight(1f),
                    contentWindowInsets = WindowInsets(0),
                    topBar = {
                        if (!playing) {
                            Row(verticalAlignment = Alignment.CenterVertically) {
                                if (short) {
                                    Row(Modifier.selectableGroup()) {
                                        tabs.forEach { tab ->
                                            IconButton(onClick = { select(tab.destination) }) {
                                                Icon(tab.icon, tab.destination.name,
                                                    tint = if (current == tab.destination) MaterialTheme.colorScheme.primary else LocalTones.current.secondary)
                                            }
                                        }
                                    }
                                    MiniPlayer(vm, compact = true) { select(Destination.Player) }
                                }
                                Header(vm, requester, onOutputs, onSettings)
                            }
                        }
                    },
                    bottomBar = {
                        Column {
                            if (!playing && !short) {
                                ConnectionBanner(connection)
                                BackgroundBanner(vm)
                                MiniPlayer(vm) { select(Destination.Player) }
                            }
                            if (!wide) Destinations(current, rail = false, select)
                        }
                    },
                    snackbarHost = { SnackbarHost(snackbar) },
                    containerColor = MaterialTheme.colorScheme.surface,
                ) { padding ->
                    Box(Modifier.fillMaxSize().padding(padding).clipToBounds()) {
                        pages.SaveableStateProvider(nav.page.id) {
                            when {
                                nav.page.level != null -> LibraryScreen(vm)
                                searching -> SearchScreen(vm, compact = short)
                                playing -> NowPlayingScreen(vm, onOutputs, vm::back)
                                current == Destination.Queue -> QueuePage(vm) { savingQueue = true }
                                current == Destination.Settings -> SettingsScreen(vm, onChangeEngine)
                            }
                        }
                    }
                }
            }
        }
    }

    if (savingQueue) {
        NameDialog("Save the queue as a playlist", onDone = { name -> savingQueue = false; vm.saveQueue(followed, name) }) { savingQueue = false }
    }
    vm.acting?.let { ActionSheet(vm, it) }
    vm.addingToList?.let { AddToListSheet(vm, it) }
    if (outputs) OutputsSheet(vm) { outputs = false }
}

private data class Tab(val destination: Destination, val icon: ImageVector)

private val tabs = listOf(
    Tab(Destination.Library, Icons.Default.Album),
    Tab(Destination.Search, Icons.Default.Search),
    Tab(Destination.Playlists, Icons.Default.LibraryMusic),
    Tab(Destination.Queue, Icons.AutoMirrored.Filled.QueueMusic),
)

@Composable
private fun Destinations(current: Destination, rail: Boolean, select: (Destination) -> Unit) {
    @Composable
    fun Item(tab: Tab, modifier: Modifier) {
        val selected = current == tab.destination
        val color = if (selected) MaterialTheme.colorScheme.primary else LocalTones.current.secondary
        Column(
            modifier.selectable(selected, role = Role.Tab) { select(tab.destination) }.padding(vertical = 4.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
            verticalArrangement = Arrangement.Center,
        ) {
            val shape = if (selected) Modifier.background(color.copy(alpha = 0.13f), RoundedCornerShape(16.dp)) else Modifier
            Box(shape.size(56.dp, 30.dp), contentAlignment = Alignment.Center) {
                Icon(tab.icon, null, tint = color, modifier = Modifier.size(22.dp))
            }
            Text(tab.destination.name, color = color, style = MaterialTheme.typography.labelMedium, maxLines = 1,
                overflow = TextOverflow.Ellipsis, modifier = Modifier.padding(top = 2.dp))
        }
    }

    if (rail) {
        Column(Modifier.width(88.dp).fillMaxHeight().selectableGroup(), verticalArrangement = Arrangement.Center) {
            tabs.forEach { Item(it, Modifier.fillMaxWidth().weight(1f, fill = false).height(80.dp)) }
        }
    } else {
        HorizontalDivider(color = LocalTones.current.hairline)
        Row(Modifier.fillMaxWidth().selectableGroup()) {
            tabs.forEach { Item(it, Modifier.weight(1f).heightIn(min = 64.dp)) }
        }
    }
}

@Composable
private fun Header(vm: MainViewModel, requester: FocusRequester, onOutputs: () -> Unit, onSettings: () -> Unit) {
    val nav = vm.navigation
    val engine by vm.app.followed.collectAsState()
    val outputs by engine.outputs.collectAsState()
    val speaker = outputs.firstOrNull { it.selected }?.name ?: "Outputs"
    val detail = nav.inDetail
    val search = nav.destination == Destination.Search && !detail
    val settings = nav.destination == Destination.Settings
    val arrow = settings || detail
    Row(Modifier.fillMaxWidth().padding(start = if (arrow) 4.dp else 16.dp, end = 4.dp, top = 6.dp, bottom = 4.dp),
        verticalAlignment = Alignment.CenterVertically) {
        if (arrow) {
            IconButton(onClick = vm::back) { Icon(Icons.AutoMirrored.Filled.ArrowBack, "Back") }
        }
        if (search) {
            val connection by vm.client.connection.collectAsState()
            SearchField(vm, (connection as? ConnectionState.Connected)?.name, requester, Modifier.weight(1f))
        } else {
            val title = when (val level = nav.page.level) {
                is LibraryLevel.Albums -> level.artist.label
                is LibraryLevel.Tracks -> "Album"
                is LibraryLevel.OfflineAlbum -> "On this phone"
                is LibraryLevel.ListPage -> "Playlist"
                else -> nav.destination.name
            }
            Text(title, style = MaterialTheme.typography.titleLarge, maxLines = 1, overflow = TextOverflow.Ellipsis,
                modifier = Modifier.weight(1f).padding(start = 4.dp))
        }
        if (search || detail) {
            IconButton(onClick = onOutputs) { Icon(Icons.Default.Speaker, "Output, $speaker", tint = LocalTones.current.secondary) }
        } else {
            Row(
                Modifier.widthIn(max = 160.dp).heightIn(min = 48.dp).clip(RoundedCornerShape(16.dp))
                    .clickable(onClick = onOutputs).padding(horizontal = 10.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(7.dp),
            ) {
                Icon(Icons.Default.Speaker, "Output", Modifier.size(19.dp), tint = MaterialTheme.colorScheme.primary)
                Text(speaker, style = MaterialTheme.typography.labelLarge, maxLines = 1, overflow = TextOverflow.Ellipsis)
            }
        }
        if (!settings) {
            IconButton(onClick = onSettings) { Icon(Icons.Default.Settings, "Settings", tint = LocalTones.current.secondary) }
        }
    }
}

@Composable
private fun SearchField(vm: MainViewModel, engineName: String?, requester: FocusRequester, modifier: Modifier = Modifier) {
    val focus = LocalFocusManager.current
    val tones = LocalTones.current
    BasicTextField(
        value = vm.searchText,
        onValueChange = vm::search,
        singleLine = true,
        textStyle = MaterialTheme.typography.bodyLarge.copy(color = MaterialTheme.colorScheme.onSurface),
        cursorBrush = SolidColor(MaterialTheme.colorScheme.primary),
        keyboardOptions = KeyboardOptions(imeAction = ImeAction.Search),
        keyboardActions = KeyboardActions(onSearch = { focus.clearFocus() }),
        modifier = modifier
            .focusRequester(requester),
        decorationBox = { field ->
            Row(
                Modifier
                    .height(48.dp)
                    .clip(RoundedCornerShape(12.dp))
                    .background(MaterialTheme.colorScheme.surfaceContainer)
                    .padding(start = 4.dp, end = 4.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Icon(Icons.Default.Search, null, tint = tones.muted, modifier = Modifier.padding(horizontal = 8.dp))
                Box(Modifier.weight(1f).padding(start = 4.dp), contentAlignment = Alignment.CenterStart) {
                    if (vm.searchText.isEmpty()) {
                        Text(
                            if (engineName != null) "Search $engineName" else "Search the library",
                            style = MaterialTheme.typography.bodyLarge, color = tones.muted, maxLines = 1, overflow = TextOverflow.Ellipsis,
                        )
                    }
                    field()
                }
                if (vm.searchText.isNotEmpty()) {
                    IconButton(onClick = { vm.search(""); requester.requestFocus() }, modifier = Modifier.size(40.dp)) {
                        Icon(Icons.Default.Clear, "Clear")
                    }
                }
            }
        },
    )
}

@Composable
private fun QueuePage(vm: MainViewModel, onSave: () -> Unit) {
    val followed by vm.app.followed.collectAsState()
    val queue by followed.queue.collectAsState()
    val upNext by followed.upNext.collectAsState()
    val state by followed.state.collectAsState()
    val listId = state.listId
    var playlist by remember(followed, listId) { mutableStateOf<EngineList?>(null) }
    LaunchedEffect(followed, listId) {
        if (listId.isEmpty()) return@LaunchedEffect
        followed.listsChanged.onStart { emit(listId) }.collect { id ->
            if (id == listId) {
                try {
                    playlist = followed.lists().firstOrNull { it.id == listId }
                } catch (cancelled: CancellationException) {
                    throw cancelled
                } catch (_: Exception) {
                    playlist = null
                }
            }
        }
    }
    val tones = LocalTones.current
    Column(Modifier.fillMaxSize()) {
        if (queue.isNotEmpty() || upNext.isNotEmpty()) {
            Row(Modifier.fillMaxWidth().padding(start = 20.dp, end = 4.dp, bottom = 8.dp), verticalAlignment = Alignment.CenterVertically) {
                val list = playlist
                val link = if (list == null) Modifier else Modifier.clickable(onClickLabel = "Open playlist") {
                    vm.openPlaylist(followed, list)
                }
                Column(Modifier.weight(1f).then(link)) {
                    if (list != null) {
                        Text(list.name, style = MaterialTheme.typography.titleMedium, color = MaterialTheme.colorScheme.primary,
                            maxLines = 1, overflow = TextOverflow.Ellipsis)
                    }
                    val duration = remember(queue, upNext) { (queue + upNext).sumOf { it.durationMs.coerceAtLeast(0) } }
                    val shared = if (listId.isEmpty()) "" else "Shared playlist · "
                    Text("$shared${tracksCount(queue.size + upNext.size)} · ${formatMinutes(duration)}",
                        style = MaterialTheme.typography.bodySmall, color = tones.secondary)
                }
                if (queue.isNotEmpty()) {
                    if (state.status == "stopped") {
                        IconButton(onClick = followed::togglePlay) {
                            Icon(Icons.Default.PlayArrow, "Play queue", tint = MaterialTheme.colorScheme.primary)
                        }
                    }
                    IconButton(onClick = onSave) { Icon(Icons.AutoMirrored.Filled.PlaylistAdd, "Save as a playlist", tint = tones.secondary) }
                    IconButton(onClick = { vm.clearQueue(followed) }) { Icon(Icons.Default.DeleteSweep, "Clear the queue", tint = tones.secondary) }
                }
            }
        }
        QueueScreen(vm, onBrowse = { vm.select(Destination.Library) })
    }
}
