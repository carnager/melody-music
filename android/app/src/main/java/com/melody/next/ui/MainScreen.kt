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
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.automirrored.filled.PlaylistAdd
import androidx.compose.material.icons.filled.Clear
import androidx.compose.material.icons.filled.DeleteSweep
import androidx.compose.material.icons.filled.KeyboardArrowDown
import androidx.compose.material.icons.filled.Search
import androidx.compose.material.icons.filled.Speaker
import androidx.compose.material.icons.filled.Tune
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.SnackbarDuration
import androidx.compose.material3.SnackbarHost
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.SnackbarResult
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.flow.onStart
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
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.melody.next.engine.ConnectionState

/**
 * One screen: the library, with search at its head, and what plays docked
 * at its foot. Now Playing opens over it, and the queue over Now Playing.
 */
@Composable
fun MainScreen(vm: MainViewModel, onChangeEngine: () -> Unit) {
    var settings by rememberSaveable { mutableStateOf(false) }
    var savingQueue by remember { mutableStateOf(false) }
    val connection by vm.client.connection.collectAsState()
    val followed by vm.app.followed.collectAsState()
    val known by vm.client.outputs.collectAsState()
    val phone = vm.app.settings.speakerName
    val offered = phone.takeIf { vm.app.settings.speaker }
    LaunchedEffect(connection, known, offered, followed) {
        if (followed === vm.client && !vm.app.offlinePlayer.state.value.active &&
            vm.client.chooseInitialSpeaker(offered)) vm.speakerSheet = vm.client
    }
    val snackbar = remember { SnackbarHostState() }
    val drilling = vm.levels.size > 1

    // Back leaves a page first -- to wherever it was opened from -- then search.
    BackHandler(enabled = drilling) { vm.back() }
    BackHandler(enabled = !drilling && vm.searchOpen) { vm.closeSearch() }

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
                        Row(
                            Modifier.fillMaxWidth().padding(start = 16.dp, end = 4.dp, top = 10.dp, bottom = 2.dp),
                            verticalAlignment = Alignment.CenterVertically,
                        ) {
                            SearchField(vm, engineName, Modifier.weight(1f))
                            if (!vm.searchOpen) {
                                val tones = LocalTones.current
                                IconButton(onClick = { vm.speakerSheet = followed }) { Icon(Icons.Default.Speaker, "Speakers", tint = tones.secondary) }
                                IconButton(onClick = { settings = true }) { Icon(Icons.Default.Tune, "Settings", tint = tones.secondary) }
                            } else {
                                Spacer(Modifier.width(12.dp))
                            }
                        }
                    }
                }
            },
            bottomBar = {
                Column(Modifier.navigationBarsPadding()) {
                    ConnectionBanner(connection)
                    BackgroundBanner(vm)
                    MiniPlayer(vm) { vm.nowPlaying = true }
                }
            },
            snackbarHost = { SnackbarHost(snackbar) },
            // The lists' own colour, so headers and rows sit on one ground.
            containerColor = MaterialTheme.colorScheme.surface,
        ) { padding ->
            Box(Modifier.padding(padding).consumeWindowInsets(padding)) {
                if (vm.searchOpen && !drilling) SearchScreen(vm) else LibraryScreen(vm)
            }
        }

        if (savingQueue) {
            NameDialog("Save the queue as a list", onDone = { name -> savingQueue = false; vm.saveQueue(followed, name) }) { savingQueue = false }
        }
        vm.acting?.let { ActionSheet(vm, it) }
        vm.addingToList?.let { AddToListSheet(vm, it) }
        vm.speakerSheet?.let { engine -> OutputsSheet(engine, phone) { vm.speakerSheet = null } }

        AnimatedVisibility(vm.nowPlaying, enter = slideInVertically { it }, exit = slideOutVertically { it }) {
            NowPlayingScreen(vm, onOutputs = { vm.speakerSheet = followed }) { vm.nowPlaying = false }
        }
        AnimatedVisibility(vm.queueOpen, enter = slideInVertically { it }, exit = slideOutVertically { it }) {
            QueuePage(vm, onSave = { savingQueue = true }) { vm.queueOpen = false }
        }
        AnimatedVisibility(settings, enter = slideInVertically { it }, exit = slideOutVertically { it }) {
            SettingsScreen(vm, onChangeEngine = { settings = false; onChangeEngine() }) { settings = false }
        }
    }
}

/**
 * The library's search, at the head of its home: tapped, the screen below
 * becomes the results; the arrow, or back, returns to browsing.
 */
@Composable
private fun SearchField(vm: MainViewModel, engineName: String?, modifier: Modifier = Modifier) {
    val focus = LocalFocusManager.current
    val requester = remember { FocusRequester() }
    val tones = LocalTones.current
    // Opened by back from an album found here: the keyboard stays away.
    LaunchedEffect(vm.searchOpen) { if (!vm.searchOpen) focus.clearFocus() }
    BasicTextField(
        value = vm.searchText,
        onValueChange = vm::search,
        singleLine = true,
        textStyle = MaterialTheme.typography.bodyLarge.copy(color = MaterialTheme.colorScheme.onSurface),
        cursorBrush = SolidColor(MaterialTheme.colorScheme.primary),
        keyboardOptions = KeyboardOptions(imeAction = ImeAction.Search),
        keyboardActions = KeyboardActions(onSearch = { focus.clearFocus() }),
        modifier = modifier
            .focusRequester(requester)
            .onFocusChanged { if (it.isFocused) vm.searchOpen = true },
        decorationBox = { field ->
            Row(
                Modifier
                    .height(48.dp)
                    .clip(RoundedCornerShape(12.dp))
                    .background(MaterialTheme.colorScheme.surfaceContainer)
                    .padding(start = 4.dp, end = 4.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                if (vm.searchOpen) {
                    IconButton(onClick = { vm.closeSearch() }, modifier = Modifier.size(40.dp)) {
                        Icon(Icons.AutoMirrored.Filled.ArrowBack, "Back to the library")
                    }
                } else {
                    Icon(Icons.Default.Search, null, tint = tones.muted, modifier = Modifier.padding(horizontal = 8.dp))
                }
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

/**
 * The queue, whole screen: over Now Playing when opened from there, which
 * it returns to when closed.
 */
@Composable
private fun QueuePage(vm: MainViewModel, onSave: () -> Unit, onClose: () -> Unit) {
    BackHandler(onBack = onClose)
    val followed by vm.app.followed.collectAsState()
    val queue by followed.queue.collectAsState()
    val upNext by followed.upNext.collectAsState()
    val state by followed.state.collectAsState()
    val listId = state.listId
    var name by remember(followed, listId) { mutableStateOf("") }
    LaunchedEffect(followed, listId) {
        if (listId.isEmpty()) return@LaunchedEffect
        followed.listsChanged.onStart { emit(listId) }.collect { id ->
            if (id == listId) {
                try {
                    name = followed.lists().firstOrNull { it.id == listId }?.name.orEmpty()
                } catch (cancelled: CancellationException) {
                    throw cancelled
                } catch (_: Exception) {
                    name = ""
                }
            }
        }
    }
    val tones = LocalTones.current
    Surface(Modifier.fillMaxSize(), color = MaterialTheme.colorScheme.surface) {
        Column(Modifier.statusBarsPadding().navigationBarsPadding()) {
            Row(Modifier.fillMaxWidth().padding(start = 4.dp, end = 8.dp, top = 6.dp, bottom = 10.dp), verticalAlignment = Alignment.CenterVertically) {
                IconButton(onClick = onClose) { Icon(Icons.Default.KeyboardArrowDown, "Close", Modifier.size(30.dp)) }
                Column(Modifier.weight(1f).offset(x = 4.dp)) {
                    Text(name.ifBlank { "Queue" }, style = MaterialTheme.typography.titleLarge,
                        maxLines = 1, overflow = TextOverflow.Ellipsis)
                    if (listId.isNotEmpty()) {
                        Text("Shared playlist", style = MaterialTheme.typography.bodySmall, color = tones.secondary)
                    }
                    val all = queue.size + upNext.size
                    if (all > 0) {
                        Text(
                            "${tracksCount(all)} · ${formatMinutes((queue + upNext).sumOf { it.durationMs.coerceAtLeast(0) })}",
                            style = MaterialTheme.typography.bodySmall, color = tones.muted,
                        )
                    }
                }
                if (queue.isNotEmpty()) {
                    IconButton(onClick = onSave) { Icon(Icons.AutoMirrored.Filled.PlaylistAdd, "Save as a list", tint = tones.secondary) }
                    IconButton(onClick = { vm.clearQueue(followed) }) { Icon(Icons.Default.DeleteSweep, "Clear the queue", tint = tones.secondary) }
                }
            }
            // Clipped: a row scrolled half past the top would show through the header.
            Box(Modifier.weight(1f).clipToBounds()) {
                QueueScreen(vm, onBrowse = { vm.queueOpen = false; vm.nowPlaying = false })
            }
        }
    }
}
