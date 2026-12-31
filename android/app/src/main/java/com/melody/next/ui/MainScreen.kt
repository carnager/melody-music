// SPDX-License-Identifier: GPL-3.0-only
package com.melody.next.ui

import androidx.activity.compose.BackHandler
import androidx.compose.animation.AnimatedContent
import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.animateContentSize
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.slideInVertically
import androidx.compose.animation.slideOutVertically
import androidx.compose.animation.togetherWith
import androidx.compose.animation.core.Animatable
import androidx.compose.animation.core.tween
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
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.platform.LocalSoftwareKeyboardController
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.melody.next.engine.ConnectionState
import com.melody.next.engine.EngineList
import com.melody.next.engine.OutputNotice
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.flow.onStart

@Composable
fun MainScreen(vm: MainViewModel, onChangeEngine: () -> Unit) {
    val nav = vm.navigation
    val current = nav.destination
    val screen = Screen(current, nav.page, nav.inDetail)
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
    LaunchedEffect(followed) {
        followed.outputNotices.collect { notice ->
            when (notice) {
                OutputNotice.Choose -> onOutputs()
                is OutputNotice.Switched -> vm.say(
                    if (notice.from.isEmpty()) "Playing on ${notice.to}"
                    else "${notice.from} is offline. Playing on ${notice.to} instead.",
                )
            }
        }
    }
    PhoneLayout(screen, select) { shown, short ->
        Scaffold(
            contentWindowInsets = WindowInsets(0),
            topBar = { if (!shown.player) Header(vm, shown, short, requester, select, onOutputs) },
            bottomBar = {
                if (!shown.player && !short) {
                    Column(Modifier.animateContentSize(tween(200))) {
                        ConnectionBanner(connection)
                        BackgroundBanner(vm)
                        MiniPlayer(vm) { select(Destination.Player) }
                    }
                }
            },
            snackbarHost = { if (shown.player == screen.player) SnackbarHost(snackbar) },
            containerColor = MaterialTheme.colorScheme.surface,
        ) { padding ->
            Box(Modifier.fillMaxSize().padding(padding).clipToBounds()) {
                if (shown.player) {
                    pages.SaveableStateProvider(shown.page.id) {
                        NowPlayingScreen(vm, onOutputs) {
                            // A stop while sliding out must not pop the page below.
                            if (nav.page.id == shown.page.id) vm.back()
                        }
                    }
                } else {
                    PageContent(shown) {
                        pages.SaveableStateProvider(shown.page.id) {
                            when {
                                shown.page.level != null -> LibraryScreen(vm, shown.page.level)
                                shown.destination == Destination.Search -> SearchScreen(vm, compact = short)
                                shown.destination == Destination.Queue -> QueuePage(vm) { savingQueue = true }
                                shown.destination == Destination.Settings -> SettingsScreen(vm, onChangeEngine)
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

private data class Screen(val destination: Destination, val page: Navigation.Page, val detail: Boolean) {
    val player get() = destination == Destination.Player && !detail
}

// Keep the navigation bar in place as the player slides over the page.
@Composable
private fun PhoneLayout(
    screen: Screen,
    select: (Destination) -> Unit,
    content: @Composable (Screen, Boolean) -> Unit,
) {
    Surface(Modifier.fillMaxSize()) {
        BoxWithConstraints(Modifier.safeDrawingPadding()) {
            val wide = maxWidth > maxHeight && maxWidth >= 520.dp
            // A landscape IME can leave barely enough height for two rows.
            val short = wide && maxHeight < 250.dp
            Row(Modifier.fillMaxSize()) {
                if (wide && !short) Destinations(screen.destination, rail = true, select)
                Column(Modifier.weight(1f)) {
                    AnimatedContent(
                        targetState = screen,
                        contentKey = { it.player },
                        modifier = Modifier.weight(1f).fillMaxWidth().clipToBounds(),
                        transitionSpec = {
                            if (targetState.player) {
                                slideInVertically(tween(300)) { it } togetherWith fadeOut(tween(300), targetAlpha = 0.6f)
                            } else {
                                (fadeIn(tween(240), initialAlpha = 0.6f) togetherWith
                                    slideOutVertically(tween(240)) { it }).apply { targetContentZIndex = -1f }
                            }
                        },
                        label = "Now playing",
                    ) { shown ->
                        content(shown, short)
                    }
                    if (!wide) Destinations(screen.destination, rail = false, select)
                }
            }
        }
    }
}

// Library pages share one set of results. Retire the old page immediately
// so it never renders the next page's rows during the transition.
@Composable
private fun PageContent(screen: Screen, content: @Composable () -> Unit) {
    var previous by remember { mutableStateOf(screen) }
    val direction = remember(screen.page.id) {
        when {
            previous.destination != screen.destination -> screen.destination.ordinal.compareTo(previous.destination.ordinal)
            !previous.detail && !screen.detail -> topLevels.indexOf(screen.page.level).compareTo(topLevels.indexOf(previous.page.level))
            else -> screen.page.id.compareTo(previous.page.id)
        }
    }
    SideEffect { previous = screen }
    val progress = remember(screen.page.id) { Animatable(if (direction == 0) 1f else 0f) }
    LaunchedEffect(progress) { if (direction != 0) progress.animateTo(1f, tween(210)) }
    Box(Modifier.fillMaxSize().graphicsLayer {
        alpha = progress.value
        translationX = direction * 32.dp.toPx() * (1f - progress.value)
    }) { content() }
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
        val color by animateColorAsState(
            if (selected) MaterialTheme.colorScheme.primary else LocalTones.current.secondary, tween(160), label = "Tab tint",
        )
        val highlight by animateColorAsState(
            MaterialTheme.colorScheme.primary.copy(alpha = if (selected) 0.13f else 0f), tween(180), label = "Tab selection",
        )
        Column(
            modifier.selectable(selected, role = Role.Tab) { select(tab.destination) }.padding(vertical = 4.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
            verticalArrangement = Arrangement.Center,
        ) {
            val shape = Modifier.background(highlight, RoundedCornerShape(16.dp))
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
private fun Header(
    vm: MainViewModel,
    screen: Screen,
    short: Boolean,
    requester: FocusRequester,
    select: (Destination) -> Unit,
    onOutputs: () -> Unit,
) {
    val engine by vm.app.followed.collectAsState()
    val detail = screen.detail
    val search = screen.destination == Destination.Search && !detail
    val settings = screen.destination == Destination.Settings
    val arrow = settings || detail
    Row(Modifier.fillMaxWidth().padding(start = if (arrow || short) 4.dp else 16.dp, end = 4.dp, top = 6.dp, bottom = 4.dp),
        verticalAlignment = Alignment.CenterVertically) {
        if (short) {
            Row(Modifier.selectableGroup()) {
                tabs.forEach { tab ->
                    IconButton(onClick = { select(tab.destination) }) {
                        Icon(tab.icon, tab.destination.name,
                            tint = if (screen.destination == tab.destination) MaterialTheme.colorScheme.primary else LocalTones.current.secondary)
                    }
                }
            }
            MiniPlayer(vm, compact = true) { select(Destination.Player) }
        }
        if (arrow) {
            IconButton(onClick = vm::back) { Icon(Icons.AutoMirrored.Filled.ArrowBack, "Back") }
        }
        if (search) {
            val connection by vm.client.connection.collectAsState()
            SearchField(vm, (connection as? ConnectionState.Connected)?.name, requester, Modifier.weight(1f))
        } else {
            val title = when (val level = screen.page.level) {
                is LibraryLevel.Albums -> level.artist.label
                is LibraryLevel.Tracks -> "Album"
                is LibraryLevel.OfflineAlbum -> "On this phone"
                is LibraryLevel.ListPage -> "Playlist"
                else -> screen.destination.name
            }
            Text(title, style = MaterialTheme.typography.titleLarge, maxLines = 1, overflow = TextOverflow.Ellipsis,
                modifier = Modifier.weight(1f).padding(start = 4.dp))
        }
        OutputButton(engine, onOutputs, Modifier.padding(start = 6.dp).widthIn(max = if (search || detail) 124.dp else 160.dp))
        if (!settings) {
            IconButton(onClick = { select(Destination.Settings) }) { Icon(Icons.Default.Settings, "Settings", tint = LocalTones.current.secondary) }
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
    val listId = state.playlistId.ifEmpty { state.listId }
    var playlist by remember(followed, listId) { mutableStateOf<EngineList?>(null) }
    LaunchedEffect(followed, listId) {
        if (listId.isEmpty()) return@LaunchedEffect
        followed.listsChanged.onStart { emit(listId) }.collect { id ->
            if (id == listId) {
                try {
                    playlist = followed.listOf(listId)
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
                val link = if (list == null || state.playlistId.isEmpty()) Modifier else Modifier.clickable(onClickLabel = "Open playlist") {
                    vm.openPlaylist(followed, list)
                }
                Column(Modifier.weight(1f).then(link)) {
                    if (list != null) {
                        Text(list.name, style = MaterialTheme.typography.titleMedium, color = MaterialTheme.colorScheme.primary,
                            maxLines = 1, overflow = TextOverflow.Ellipsis)
                    }
                    val duration = remember(queue, upNext) { (queue + upNext).sumOf { it.durationMs.coerceAtLeast(0) } }
                    // What is changed here changes in that window too.
                    val tab = if (state.listId.isEmpty()) "" else "Open in a window · "
                    Text("$tab${tracksCount(queue.size + upNext.size)} · ${formatMinutes(duration)}",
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
