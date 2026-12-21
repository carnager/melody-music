package com.melody.next.ui

import android.os.SystemClock
import androidx.activity.compose.BackHandler
import androidx.compose.animation.core.Animatable
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.Orientation
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.gestures.detectHorizontalDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.gestures.draggable
import androidx.compose.foundation.gestures.rememberDraggableState
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.QueueMusic
import androidx.compose.material.icons.automirrored.filled.VolumeDown
import androidx.compose.material.icons.automirrored.filled.VolumeUp
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.Favorite
import androidx.compose.material.icons.filled.FavoriteBorder
import androidx.compose.material.icons.filled.KeyboardArrowDown
import androidx.compose.material.icons.filled.Lyrics
import androidx.compose.material.icons.filled.Pause
import androidx.compose.material.icons.filled.PhoneAndroid
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.Repeat
import androidx.compose.material.icons.filled.Shuffle
import androidx.compose.material.icons.filled.SkipNext
import androidx.compose.material.icons.filled.SkipPrevious
import androidx.compose.material.icons.filled.Speaker
import androidx.compose.material.icons.filled.Stop
import androidx.compose.material.icons.filled.Tune
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.FilterChip
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.rememberModalBottomSheetState
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableLongStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.min
import com.melody.next.CoverKey
import com.melody.next.engine.ConnectionState
import com.melody.next.engine.EngineClient
import com.melody.next.engine.LibraryEntry
import com.melody.next.engine.Lyrics
import com.melody.next.engine.PlaybackState
import com.melody.next.engine.QueueEntry
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONObject
import kotlin.math.abs
import kotlin.math.roundToInt

/** The entry playing, as the engine client resolves it: queue, Up Next, or described. */
@Composable
fun currentEntry(vm: MainViewModel): QueueEntry? {
    val engine by vm.app.followed.collectAsState()
    val playing by engine.playing.collectAsState()
    return playing
}

/** The position now, ticking while it plays: counted here, corrected by the engine. */
@Composable
fun livePosition(state: PlaybackState): Long {
    val now by produceState(SystemClock.elapsedRealtime(), state) {
        while (state.playing) {
            value = SystemClock.elapsedRealtime()
            delay(250)
        }
        value = SystemClock.elapsedRealtime()
    }
    return state.positionAt(now)
}

/**
 * What a player shows and does, whichever plays: the engine the phone
 * follows, or the phone's own player for albums kept on it. One screen and
 * one mini player are made of it, so the two look and work alike.
 */
class Face(
    val title: String,
    val artist: String,
    val album: String,
    val year: String,
    val playing: Boolean,
    val positionMs: Long,
    val durationMs: Long,
    /** Names the cover, for its colours; null with none. */
    val coverIdentity: String?,
    val loadCover: suspend () -> ImageBitmap?,
    val cover: @Composable (size: Dp, corner: Dp) -> Unit,
    val toggle: () -> Unit,
    val next: () -> Unit,
    val previous: () -> Unit,
    val seek: (Long) -> Unit,
    /** Said under the title in the mini player instead of the artist, when there is something to say. */
    val note: String? = null,
    val error: String? = null,
    /** The engine playing; null for the phone's own player. */
    val engine: EngineClient? = null,
    /** The file playing on the engine, for its words, rating and favourite. */
    val path: String? = null,
)

/** The engine's player as a face; null when it has nothing to show. */
@Composable
private fun engineFace(vm: MainViewModel): Face? {
    val engine by vm.app.followed.collectAsState()
    val state by engine.state.collectAsState()
    val entry = currentEntry(vm)
    if (state.entry.isEmpty() && state.error.isEmpty()) return null
    val covers = vm.app.coversOf(engine)
    val cover = entry?.let { CoverKey(path = it.path, group = it.albumGroup) }
    return Face(
        title = entry?.title ?: "—",
        artist = entry?.artist.orEmpty(),
        album = entry?.album.orEmpty(),
        year = entry?.date?.take(4).orEmpty(),
        playing = state.playing,
        positionMs = livePosition(state),
        durationMs = state.durationMs.takeIf { it > 0 } ?: entry?.durationMs ?: -1,
        coverIdentity = cover?.identity,
        loadCover = { cover?.let { covers.load(it, 128) } },
        cover = { size, corner -> Cover(cover, size, corner = corner, covers = covers) },
        toggle = engine::togglePlay,
        next = engine::next,
        previous = engine::previous,
        seek = engine::seek,
        note = state.speakersTakenBy.takeIf { it.isNotEmpty() && !state.playing }?.let { "Paused · $it is playing on these speakers" },
        error = state.error.takeIf { it.isNotEmpty() && !state.playing },
        engine = engine,
        path = entry?.path,
    )
}

/** The phone's own player, for an album kept on it, as a face. */
@Composable
private fun offlineFace(vm: MainViewModel): Face? {
    val offline by vm.app.offlinePlayer.state.collectAsState()
    val player = vm.app.offlinePlayer
    val album = offline.album ?: return null
    // ExoPlayer has no flow for its position: polled while shown.
    val position by produceState(0L to 0L, offline) {
        while (true) {
            value = player.player.currentPosition to player.player.duration.coerceAtLeast(0)
            delay(250)
        }
    }
    val file = album.cover
    return Face(
        title = offline.track?.entry?.title?.ifEmpty { offline.track?.entry?.label } ?: "—",
        artist = offline.track?.entry?.artist?.ifEmpty { null } ?: album.album.artist,
        album = album.album.album,
        year = album.album.year,
        playing = offline.playing,
        positionMs = position.first,
        durationMs = position.second.takeIf { it > 0 } ?: -1,
        coverIdentity = "kept:" + album.album.key,
        loadCover = {
            withContext(Dispatchers.IO) { runCatching { android.graphics.BitmapFactory.decodeFile(file.path)?.asImageBitmap() }.getOrNull() }
        },
        cover = { size, corner -> KeptCover(album, size, corner) },
        toggle = player::toggle,
        next = player::next,
        previous = player::previous,
        seek = player::seek,
        note = "On this phone, from its own copy",
    )
}

/** Whichever plays now: the phone's own player while it has an album, else the engine. */
@Composable
private fun currentFace(vm: MainViewModel): Face? {
    val offline by vm.app.offlinePlayer.state.collectAsState()
    return if (offline.active) offlineFace(vm) else engineFace(vm)
}

@Composable
fun ConnectionBanner(connection: ConnectionState) {
    val text = when (connection) {
        is ConnectionState.Connecting -> "Connecting to ${connection.endpoint}…" +
            if (connection.lastError.isNotEmpty()) " (${connection.lastError})" else ""
        is ConnectionState.Refused -> "${connection.endpoint}: ${connection.reason}"
        else -> return
    }
    Surface(color = MaterialTheme.colorScheme.errorContainer) {
        Text(
            text, style = MaterialTheme.typography.labelMedium,
            color = MaterialTheme.colorScheme.onErrorContainer,
            maxLines = 1, overflow = TextOverflow.Ellipsis,
            modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 6.dp),
        )
    }
}

/**
 * Whether Melody may run in the background unrestricted, asked again each
 * time the app comes to the front -- the setting is changed outside it.
 */
@Composable
fun rememberUnrestricted(): Boolean {
    val context = androidx.compose.ui.platform.LocalContext.current
    var unrestricted by remember { mutableStateOf(com.melody.next.Background.unrestricted(context)) }
    androidx.lifecycle.compose.LifecycleResumeEffect(Unit) {
        unrestricted = com.melody.next.Background.unrestricted(context)
        onPauseOrDispose {}
    }
    return unrestricted
}

/**
 * This phone is a speaker, and Android may stop it in the background: said
 * once, with the way out, until put away -- Settings keeps saying it.
 */
@Composable
fun BackgroundBanner(vm: MainViewModel) {
    val settings = vm.app.settings
    if (!settings.speaker || settings.backgroundBannerDismissed || rememberUnrestricted()) return
    val context = androidx.compose.ui.platform.LocalContext.current
    Surface(color = MaterialTheme.colorScheme.surfaceContainerHigh) {
        Row(
            Modifier.fillMaxWidth().clickable { com.melody.next.Background.ask(context) }.padding(start = 16.dp, end = 4.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(
                "Android may stop this speaker in the background",
                style = MaterialTheme.typography.labelMedium,
                maxLines = 1, overflow = TextOverflow.Ellipsis,
                modifier = Modifier.weight(1f),
            )
            Text(
                "Allow", style = MaterialTheme.typography.labelLarge, color = MaterialTheme.colorScheme.primary,
                modifier = Modifier.padding(horizontal = 8.dp),
            )
            IconButton(onClick = settings::dismissBackgroundBanner) {
                Icon(Icons.Default.Close, "Not now", Modifier.size(18.dp), tint = LocalTones.current.muted)
            }
        }
    }
}

/**
 * What plays, along the foot of the screen: a tap or a swipe up opens the
 * player, a swipe sideways skips.
 */
@Composable
fun MiniPlayer(vm: MainViewModel, onOpen: () -> Unit) {
    val face = currentFace(vm)
    val engine by vm.app.followed.collectAsState()
    val outputs by engine.outputs.collectAsState()
    val selected = outputs.firstOrNull { it.selected }
    val phone = vm.app.settings.speakerName
    val openSpeakers = { vm.speakerSheet = engine }
    if (face == null || face.engine != null) OtherSpeakers(engine, outputs, phone, openSpeakers)
    if (face == null) {
        if (outputs.any { it.showInSelector }) {
            Surface(Modifier.fillMaxWidth().padding(start = 10.dp, end = 10.dp, bottom = 8.dp),
                shape = RoundedCornerShape(16.dp), color = MaterialTheme.colorScheme.surfaceContainer) {
                SpeakerButton(selected, phone, openSpeakers, idle = true)
            }
        }
        return
    }
    // Now Playing in small, in its colours: the cover's dark tone, light text.
    val colours = coverColours(face.coverIdentity, face.loadCover)
    val density = LocalDensity.current
    val threshold = with(density) { 72.dp.toPx() }
    var shift by remember { mutableStateOf(0f) }
    Surface(
        Modifier
            .fillMaxWidth()
            .padding(start = 10.dp, end = 10.dp, bottom = 8.dp)
            .clip(RoundedCornerShape(16.dp))
            .pointerInput(face.engine) {
                var dx = 0f
                var dy = 0f
                detectDragGestures(
                    onDragStart = { dx = 0f; dy = 0f },
                    onDragEnd = {
                        when {
                            dy < -threshold && abs(dy) > abs(dx) -> onOpen()
                            dx < -threshold -> face.next()
                            dx > threshold -> face.previous()
                        }
                        shift = 0f
                    },
                    onDragCancel = { shift = 0f },
                ) { change, amount ->
                    change.consume()
                    dx += amount.x
                    dy += amount.y
                    shift = if (abs(dx) > abs(dy)) dx / 3 else 0f
                }
            }
            .clickable(onClick = onOpen),
        color = colours.ground,
        contentColor = colours.text,
    ) {
        Column {
            if (face.engine != null) SpeakerButton(selected, phone, openSpeakers)
            Row(
                Modifier.padding(start = 8.dp, end = 4.dp, top = if (face.engine == null) 8.dp else 0.dp, bottom = 8.dp).graphicsLayer { translationX = shift },
                verticalAlignment = Alignment.CenterVertically,
            ) {
                face.cover(40.dp, 8.dp)
                Spacer(Modifier.width(12.dp))
                Column(Modifier.weight(1f)) {
                    if (face.error != null) {
                        Text("Could not play", style = MaterialTheme.typography.bodyMedium, fontWeight = FontWeight.Medium,
                            color = MaterialTheme.colorScheme.error, maxLines = 1)
                        Text(face.error, style = MaterialTheme.typography.bodySmall, maxLines = 1,
                            overflow = TextOverflow.Ellipsis, color = colours.muted)
                    } else {
                        Text(face.title, style = MaterialTheme.typography.bodyMedium, fontWeight = FontWeight.Medium,
                            maxLines = 1, overflow = TextOverflow.Ellipsis)
                        Text(
                            face.note ?: face.artist,
                            style = MaterialTheme.typography.bodySmall, maxLines = 1, overflow = TextOverflow.Ellipsis,
                            color = if (face.engine == null) colours.accent else colours.soft,
                        )
                    }
                }
                IconButton(onClick = face.toggle) {
                    Icon(if (face.playing) Icons.Default.Pause else Icons.Default.PlayArrow, "Play or pause", Modifier.size(28.dp))
                }
                IconButton(onClick = face.next) { Icon(Icons.Default.SkipNext, "Next") }
                if (face.engine != null) {
                    IconButton(onClick = face.engine::stop) { Icon(Icons.Default.Stop, "Stop") }
                }
            }
            MiniProgress(if (face.durationMs > 0) (face.positionMs.toFloat() / face.durationMs).coerceIn(0f, 1f) else 0f, colours)
        }
    }
}

/**
 * The player, whole screen: the cover -- or the words -- what plays and
 * where, and the controls. Pulled down, it closes; the cover swiped
 * sideways skips. Wide, the cover stands beside the controls.
 */
@Composable
fun NowPlayingScreen(vm: MainViewModel, onOutputs: () -> Unit, onClose: () -> Unit) {
    BackHandler(onBack = onClose)
    val face = currentFace(vm)
    if (face == null) {
        LaunchedEffect(Unit) { onClose() }
        return
    }
    val colours = coverColours(face.coverIdentity, face.loadCover)
    var words by rememberSaveable { mutableStateOf(false) }
    val canShowWords = face.engine != null || (face.artist.isNotEmpty() && face.title.isNotEmpty())
    val showWords = words && canShowWords
    val scope = rememberCoroutineScope()
    val pull = remember { Animatable(0f) }
    val density = LocalDensity.current
    val closeAt = with(density) { 160.dp.toPx() }

    Surface(
        Modifier
            .fillMaxSize()
            .offset { IntOffset(0, pull.value.roundToInt()) }
            .draggable(
                orientation = Orientation.Vertical,
                state = rememberDraggableState { delta -> scope.launch { pull.snapTo((pull.value + delta).coerceAtLeast(0f)) } },
                onDragStopped = { velocity ->
                    if (pull.value > closeAt || velocity > 2_500f) onClose() else pull.animateTo(0f)
                },
            ),
        color = colours.ground,
        contentColor = colours.text,
    ) {
        BoxWithConstraints(Modifier.fillMaxSize().statusBarsPadding().navigationBarsPadding()) {
            val wide = maxWidth > maxHeight
            val width = maxWidth
            val height = maxHeight
            if (wide) {
                Row(Modifier.fillMaxSize().padding(horizontal = 24.dp, vertical = 12.dp), horizontalArrangement = Arrangement.spacedBy(28.dp)) {
                    Box(Modifier.fillMaxHeight().weight(1f), contentAlignment = Alignment.Center) {
                        if (showWords) LyricsView(face, colours, Modifier.fillMaxSize())
                        else SwipeableCover(face, min(height - 24.dp, width / 2 - 40.dp))
                    }
                    Column(Modifier.weight(1f).fillMaxHeight().verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.Center) {
                        TopBar(vm, face, colours, words, onWords = { words = !words }, onOutputs = onOutputs, onClose = onClose)
                        Details(vm, face, colours)
                        Controls(vm, face, colours, compact = height < 480.dp)
                    }
                }
            } else {
                Column(Modifier.fillMaxSize().padding(horizontal = 28.dp), horizontalAlignment = Alignment.CenterHorizontally) {
                    TopBar(vm, face, colours, words, onWords = { words = !words }, onOutputs = onOutputs, onClose = onClose)
                    if (showWords) {
                        LyricsView(face, colours, Modifier.fillMaxWidth().weight(1f).padding(vertical = 12.dp))
                    } else {
                        Spacer(Modifier.weight(0.35f))
                        // As wide as the screen, unless that leaves the controls no room.
                        SwipeableCover(face, min(width - 56.dp, height * 0.46f))
                        Spacer(Modifier.weight(0.3f))
                    }
                    Details(vm, face, colours)
                    Controls(vm, face, colours)
                    Spacer(Modifier.weight(if (showWords) 0.05f else 0.35f))
                }
            }
        }
    }
}

@Composable
private fun TopBar(
    vm: MainViewModel,
    face: Face,
    colours: CoverColours,
    words: Boolean,
    onWords: () -> Unit,
    onOutputs: () -> Unit,
    onClose: () -> Unit,
) {
    Row(Modifier.fillMaxWidth().padding(top = 8.dp), verticalAlignment = Alignment.CenterVertically) {
        IconButton(onClick = onClose, modifier = Modifier.offset(x = (-12).dp)) {
            Icon(Icons.Default.KeyboardArrowDown, "Close", Modifier.size(30.dp))
        }
        Spacer(Modifier.weight(1f))
        if (face.engine != null || (face.artist.isNotEmpty() && face.title.isNotEmpty())) {
            IconButton(onClick = onWords) {
                Icon(Icons.Default.Lyrics, if (words) "Show the cover" else "Show the words", tint = if (words) colours.accent else colours.soft)
            }
        }
        if (face.engine != null) {
            IconButton(onClick = { vm.queueOpen = true }) {
                Icon(Icons.AutoMirrored.Filled.QueueMusic, "The queue", tint = colours.soft)
            }
            val outputs by face.engine.outputs.collectAsState()
            // Where it plays, as a chip: tapping it is how to change it.
            Chip(
                Icons.Default.Speaker,
                outputs.firstOrNull { it.selected }?.speakerLabel(vm.app.settings.speakerName) ?: "Speakers",
                colours,
                onOutputs,
            )
        } else {
            var menu by remember { mutableStateOf(false) }
            Box {
                Chip(Icons.Default.PhoneAndroid, "This phone", colours) { menu = true }
                DropdownMenu(expanded = menu, onDismissRequest = { menu = false }) {
                    DropdownMenuItem(
                        text = { Text("Stop, and back to the engine") },
                        onClick = { menu = false; vm.app.offlinePlayer.close(); onClose() },
                    )
                }
            }
        }
    }
}

@Composable
private fun Chip(icon: androidx.compose.ui.graphics.vector.ImageVector, label: String, colours: CoverColours, onClick: () -> Unit) {
    Row(
        Modifier
            .widthIn(max = 180.dp)
            .clip(RoundedCornerShape(18.dp))
            .background(colours.text.copy(alpha = 0.08f))
            .clickable(onClick = onClick)
            .padding(start = 10.dp, end = 14.dp, top = 8.dp, bottom = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Icon(icon, null, Modifier.size(18.dp), tint = colours.soft)
        Spacer(Modifier.width(6.dp))
        Text(label, style = MaterialTheme.typography.labelMedium, fontWeight = FontWeight.Bold, color = colours.soft,
            maxLines = 1, overflow = TextOverflow.Ellipsis)
    }
}

/** The cover, which follows a sideways swipe a little and skips when it is long enough. */
@Composable
private fun SwipeableCover(face: Face, side: Dp) {
    val threshold = with(LocalDensity.current) { 80.dp.toPx() }
    var shift by remember { mutableStateOf(0f) }
    Box(
        Modifier
            .graphicsLayer { translationX = shift; alpha = 1f - (abs(shift) / (threshold * 4)).coerceAtMost(0.4f) }
            .pointerInput(face.engine) {
                var moved = 0f
                detectHorizontalDragGestures(
                    onDragStart = { moved = 0f },
                    onDragEnd = {
                        if (moved < -threshold) face.next() else if (moved > threshold) face.previous()
                        shift = 0f
                    },
                    onDragCancel = { shift = 0f },
                ) { change, amount ->
                    change.consume()
                    moved += amount
                    shift = moved / 2
                }
            }
            .shadow(28.dp, RoundedCornerShape(16.dp)),
    ) { face.cover(side, 16.dp) }
}

/**
 * The title, then the artist and the album -- each a way to the library --
 * with the heart and the rating beside them, and what plays next.
 */
@Composable
private fun Details(vm: MainViewModel, face: Face, colours: CoverColours) {
    val engine = face.engine
    val scope = rememberCoroutineScope()
    // The library's view of this file: its rating and the key to set one.
    var facts by remember { mutableStateOf<LibraryEntry?>(null) }
    var favorite by remember { mutableStateOf<Boolean?>(null) }
    if (engine != null) {
        LaunchedEffect(face.path, engine) { facts = face.path?.let { engine.track(it) } }
        // Rated elsewhere -- in the desktop app, from a script -- while it plays.
        LaunchedEffect(engine) {
            engine.ratings.collect { change ->
                facts?.let { if (it.ratingHash == change.hash) facts = it.copy(rating = change.rating) }
            }
        }
        // Whether it is a favourite -- asked again when any list on the
        // engine changes, the Favorites playlist among them. Null: an engine
        // without favourites.
        val level by engine.level.collectAsState()
        LaunchedEffect(face.path, engine, level) {
            val path = face.path
            favorite = path?.let { runCatching { engine.favorite(it) }.getOrNull() }
            engine.listsChanged.collect {
                if (path != null) runCatching { engine.favorite(path) }.getOrNull()?.let { favorite = it }
            }
        }
    }
    // The library pages are the main engine's: another engine's track is
    // looked up there by its path, which may well be the same files.
    val toLibrary = engine != null
    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.Bottom) {
        Column(Modifier.weight(1f)) {
            Text(face.title, style = MaterialTheme.typography.headlineSmall, maxLines = 2, overflow = TextOverflow.Ellipsis)
            if (face.artist.isNotEmpty()) {
                Text(
                    face.artist, style = MaterialTheme.typography.bodyMedium, color = colours.soft,
                    maxLines = 1, overflow = TextOverflow.Ellipsis,
                    modifier = if (toLibrary) Modifier.clickable { vm.openArtist(face.artist) } else Modifier,
                )
            }
            val album = listOf(face.album, face.year).filter { it.isNotEmpty() }.joinToString(" · ")
            if (album.isNotEmpty()) {
                Text(
                    album, style = MaterialTheme.typography.bodySmall, color = colours.muted,
                    maxLines = 1, overflow = TextOverflow.Ellipsis,
                    modifier = if (toLibrary && face.path != null) Modifier.clickable { vm.openAlbumOf(face.path) } else Modifier,
                )
            }
        }
        val path = face.path
        val isFavorite = favorite
        if (engine != null && path != null && isFavorite != null) {
            IconButton(
                onClick = {
                    // Shown at once; put back if the engine refuses.
                    favorite = !isFavorite
                    scope.launch {
                        runCatching { engine.setFavorite(path, !isFavorite) }
                            .onSuccess { favorite = it }
                            .onFailure {
                                favorite = isFavorite
                                vm.say("Could not change the favourite: ${it.message}")
                            }
                    }
                },
            ) {
                Icon(
                    if (isFavorite) Icons.Default.Favorite else Icons.Default.FavoriteBorder,
                    if (isFavorite) "Remove from favourites" else "Add to favourites",
                    Modifier.size(24.dp),
                    tint = if (isFavorite) colours.accent else colours.muted,
                )
            }
        }
        val track = facts
        if (engine != null && track != null) {
            RatingStars(track.rating, face.title, onRate = { rating ->
                scope.launch {
                    runCatching { engine.setRating(track.ratingHash, false, rating) }
                        .onSuccess { facts = track.copy(rating = rating) }
                        .onFailure { vm.say("Could not rate: ${it.message}") }
                }
            }, starSize = 15.dp, tint = colours.accent, idle = colours.muted)
        }
    }
    if (face.error != null) {
        Spacer(Modifier.height(8.dp))
        Text("Could not play: ${face.error}", color = MaterialTheme.colorScheme.error, style = MaterialTheme.typography.bodySmall,
            modifier = Modifier.fillMaxWidth())
    }
    if (engine != null) NextUp(vm, engine, colours)
}

/** What plays next, said small -- a way to the queue. */
@Composable
private fun NextUp(vm: MainViewModel, engine: EngineClient, colours: CoverColours) {
    val state by engine.state.collectAsState()
    val queue by engine.queue.collectAsState()
    val upNext by engine.upNext.collectAsState()
    // Up Next first; then the queue's next row, unless Random or Single
    // leave what is next to the engine.
    val next = upNext.firstOrNull { it.entry != state.entry } ?: run {
        if (state.modes.random || state.modes.single != 0) return@run null
        val row = queue.indexOfFirst { it.entry == state.entry }
        queue.getOrNull(row + 1) ?: if (state.modes.repeat) queue.firstOrNull() else null
    } ?: return
    Row(
        Modifier.fillMaxWidth().padding(top = 10.dp).clip(RoundedCornerShape(8.dp))
            .clickable { vm.queueOpen = true }
            .padding(vertical = 4.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text("Next", style = MaterialTheme.typography.labelMedium, fontWeight = FontWeight.Bold, color = colours.accent)
        Spacer(Modifier.width(8.dp))
        Text(
            listOf(next.title, next.artist).filter { it.isNotEmpty() }.joinToString(" · "),
            style = MaterialTheme.typography.labelMedium, color = colours.muted, maxLines = 1, overflow = TextOverflow.Ellipsis,
        )
    }
}

/** The seek bar, the transport, the modes at hand and the volume. */
/**
 * The seek bar, the transport, the modes and the volume. [compact], for a
 * screen too low for all of it (a phone on its side): the modes join the
 * transport's row and the volume is left to the phone's keys.
 */
@Composable
private fun ColumnScope.Controls(vm: MainViewModel, face: Face, colours: CoverColours, compact: Boolean = false) {
    val engine = face.engine
    var options by remember { mutableStateOf(false) }
    val sleepEnds by vm.app.sleep.endsAt.collectAsState()
    val modes = engine?.state?.collectAsState()?.value?.modes

    @Composable
    fun Repeat() {
        if (engine != null && modes != null) ModeToggle(Icons.Default.Repeat, "Repeat", modes.repeat, colours, engine::toggleRepeat)
    }

    @Composable
    fun Random() {
        if (engine != null && modes != null) ModeToggle(Icons.Default.Shuffle, "Random", modes.random, colours, engine::toggleRandom)
    }

    @Composable
    fun Options() {
        sleepEnds?.let { SleepLeft(it, colours) { options = true } }
        // The rest -- Single, Consume, ReplayGain, the sleep timer -- named, in a sheet.
        val busy = modes != null && (modes.single != 0 || modes.consume != 0)
        Box {
            IconButton(onClick = { options = true }) {
                Icon(Icons.Default.Tune, "Playback options", Modifier.size(22.dp), tint = if (busy) colours.accent else colours.muted)
            }
            if (busy) Box(Modifier.align(Alignment.BottomCenter).offset(y = (-6).dp).size(4.dp).clip(CircleShape).background(colours.accent))
        }
    }

    Spacer(Modifier.height(if (compact) 8.dp else 18.dp))
    SeekBar(face, colours)
    Spacer(Modifier.height(if (compact) 4.dp else 10.dp))
    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.Center, verticalAlignment = Alignment.CenterVertically) {
        // Each side as wide as the other, so the transport keeps the middle.
        if (compact) Row(Modifier.weight(1f)) { Repeat(); Random() }
        IconButton(onClick = face.previous, modifier = Modifier.size(60.dp)) {
            Icon(Icons.Default.SkipPrevious, "Previous", Modifier.size(34.dp))
        }
        Spacer(Modifier.width(if (compact) 12.dp else 24.dp))
        Box(
            Modifier.size(if (compact) 64.dp else 76.dp).clip(CircleShape).background(colours.text).clickable(onClick = face.toggle),
            contentAlignment = Alignment.Center,
        ) {
            Icon(if (face.playing) Icons.Default.Pause else Icons.Default.PlayArrow, "Play or pause",
                Modifier.size(36.dp), tint = colours.ground)
        }
        Spacer(Modifier.width(if (compact) 12.dp else 24.dp))
        IconButton(onClick = face.next, modifier = Modifier.size(60.dp)) {
            Icon(Icons.Default.SkipNext, "Next", Modifier.size(34.dp))
        }
        if (compact) Row(Modifier.weight(1f), horizontalArrangement = Arrangement.End, verticalAlignment = Alignment.CenterVertically) { Options() }
    }
    if (!compact) {
        Spacer(Modifier.height(10.dp))
        Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
            Repeat()
            Random()
            Spacer(Modifier.weight(1f))
            if (engine != null) IconButton(onClick = engine::stop) { Icon(Icons.Default.Stop, "Stop") }
            Options()
        }
        if (engine != null) {
            val state by engine.state.collectAsState()
            Spacer(Modifier.height(4.dp))
            VolumeBar(state.volume, colours, engine::setVolume)
        }
    }
    if (options) PlaybackSheet(vm, engine) { options = false }
}

/** The minutes the sleep timer has left, counting down. */
@Composable
private fun SleepLeft(endsAt: Long, colours: CoverColours, onClick: () -> Unit) {
    val now by produceState(SystemClock.elapsedRealtime(), endsAt) {
        while (true) {
            value = SystemClock.elapsedRealtime()
            delay(15_000)
        }
    }
    val minutes = ((endsAt - now + 59_999) / 60_000).coerceAtLeast(0)
    Text(
        "Sleep in $minutes min", style = MaterialTheme.typography.labelMedium, color = colours.accent,
        modifier = Modifier.clip(RoundedCornerShape(8.dp)).clickable(onClick = onClick).padding(8.dp),
    )
}

/** A mode: its icon in the accent when on. */
@Composable
private fun ModeToggle(icon: androidx.compose.ui.graphics.vector.ImageVector, label: String, on: Boolean, colours: CoverColours, onClick: () -> Unit) {
    IconButton(onClick = onClick) {
        Box(contentAlignment = Alignment.Center) {
            Icon(icon, label, Modifier.size(22.dp), tint = if (on) colours.accent else colours.muted)
            if (on) Box(Modifier.offset(y = 16.dp).size(4.dp).clip(CircleShape).background(colours.accent))
        }
    }
}

/**
 * What the player's row has no room for, each by name: stopping after a
 * track, taking played tracks away, ReplayGain, and the sleep timer.
 */
@OptIn(ExperimentalMaterial3Api::class, androidx.compose.foundation.layout.ExperimentalLayoutApi::class)
@Composable
private fun PlaybackSheet(vm: MainViewModel, engine: EngineClient?, onDismiss: () -> Unit) {
    val sleepEnds by vm.app.sleep.endsAt.collectAsState()
    // Open in full: the sleep timer is the last choice, and should not start under the edge.
    ModalBottomSheet(onDismissRequest = onDismiss, sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true)) {
        Column(Modifier.navigationBarsPadding().verticalScroll(rememberScrollState()).padding(bottom = 16.dp)) {
            if (engine != null) {
                val state by engine.state.collectAsState()
                val modes = state.modes
                Choices(
                    "Stop after a track", "Off: play on. Once: stop after this one.",
                    listOf(0 to "Off", 1 to "Always", 2 to "Once"), modes.single,
                ) { engine.setModes(JSONObject().put("single", it)) }
                Choices(
                    "Take played tracks out", "Consume: what has played leaves the queue.",
                    listOf(0 to "Off", 1 to "Always", 2 to "Once"), modes.consume,
                ) { engine.setModes(JSONObject().put("consume", it)) }
                val gain = if (vm.app.settings.replayGainAuto) "auto" else state.replayGain
                Choices(
                    "ReplayGain", "Automatic: the track's with Random, the album's otherwise.",
                    listOf("off" to "Off", "track" to "Track", "album" to "Album", "auto" to "Automatic"), gain,
                ) { vm.app.chooseReplayGain(it) }
            }
            val left = sleepEnds?.let { vm.app.sleep.minutesLeft() }
            Choices(
                "Sleep timer", left?.let { "Pauses in $it min." } ?: "Pauses what plays after a while.",
                listOf(0 to "Off", 15 to "15 min", 30 to "30 min", 45 to "45 min", 60 to "1 h", 90 to "1½ h"),
                if (sleepEnds == null) 0 else -1,
            ) { vm.app.sleep.set(it) }
        }
    }
}

@OptIn(androidx.compose.foundation.layout.ExperimentalLayoutApi::class)
@Composable
private fun <T> Choices(title: String, detail: String, options: List<Pair<T, String>>, chosen: T, onChoose: (T) -> Unit) {
    Column(Modifier.padding(horizontal = 24.dp, vertical = 8.dp)) {
        Text(title, style = MaterialTheme.typography.titleSmall)
        Text(detail, style = MaterialTheme.typography.bodySmall, color = LocalTones.current.muted)
        androidx.compose.foundation.layout.FlowRow(
            Modifier.padding(top = 6.dp),
            horizontalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            options.forEach { (value, label) ->
                FilterChip(selected = value == chosen, onClick = { onChoose(value) }, label = { Text(label) })
            }
        }
    }
}

/**
 * The track's words in place of the cover: the line sung now lit and kept
 * in view when they are synced -- a tap on one goes there -- or simply
 * scrolled when not.
 */
@Composable
private fun LyricsView(face: Face, colours: CoverColours, modifier: Modifier) {
    val engine = face.engine
    val path = face.path
    val artist = face.artist
    val title = face.title
    val album = face.album
    val durationMs = face.durationMs
    // null: still asked for; Result: what came. Local engine lyrics always win;
    // when none exist (or when playing an offline album), fall back to LRCLIB.
    val asked by produceState<Result<Lyrics?>?>(null, path, engine, artist, title, album) {
        value = null
        value = runCatching {
            val local = if (engine != null && path != null) {
                try {
                    engine.lyrics(path)
                } catch (cancelled: kotlinx.coroutines.CancellationException) {
                    throw cancelled
                } catch (_: Exception) {
                    null
                }
            } else {
                null
            }
            local ?: com.melody.next.MelodyApp.instance.lrcLib.lookup(artist, title, album, durationMs)
        }
    }
    Box(modifier, contentAlignment = Alignment.Center) {
        val result = asked
        when {
            result == null -> Text("…", color = colours.muted)
            result.isFailure -> Text("The words could not be read: ${result.exceptionOrNull()?.message}", color = colours.muted,
                style = MaterialTheme.typography.bodyMedium)
            result.getOrNull() == null -> Text("No words for this track", color = colours.muted, style = MaterialTheme.typography.bodyMedium)
            else -> {
                val lyrics = result.getOrThrow()!!
                val current = lyrics.lineAt(face.positionMs)
                val list = rememberLazyListState()
                LaunchedEffect(current) { if (current >= 0) list.animateScrollToItem((current - 2).coerceAtLeast(0)) }
                LazyColumn(state = list, modifier = Modifier.fillMaxSize(), contentPadding = PaddingValues(vertical = 24.dp)) {
                    itemsIndexed(lyrics.lines) { index, line ->
                        val time = line.timeMs
                        Text(
                            line.text.ifBlank { "♪" },
                            style = MaterialTheme.typography.titleLarge,
                            color = when {
                                !lyrics.synced -> colours.text
                                index == current -> colours.text
                                else -> colours.muted
                            },
                            modifier = Modifier
                                .fillMaxWidth()
                                .then(if (lyrics.synced && time != null) Modifier.clickable { face.seek(time) } else Modifier)
                                .padding(vertical = 6.dp),
                        )
                    }
                    if (lyrics.source == "LRCLIB") {
                        item {
                            Text(
                                "Lyrics from LRCLIB",
                                style = MaterialTheme.typography.labelSmall,
                                color = colours.muted,
                                modifier = Modifier.padding(top = 16.dp),
                            )
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun SeekBar(face: Face, colours: CoverColours) {
    val duration = face.durationMs
    var dragging by remember { mutableStateOf<Float?>(null) }
    // Held after a seek until the player catches up, or the thumb would
    // jump back for a moment.
    var sought by remember { mutableLongStateOf(-1L) }
    LaunchedEffect(face.positionMs / 1000, face.title) { if (sought >= 0 && abs(face.positionMs - sought) < 2_000) sought = -1L }
    LaunchedEffect(sought) { if (sought >= 0) { delay(3_000); sought = -1L } }
    val fraction = when {
        dragging != null -> dragging!!
        sought >= 0 && duration > 0 -> sought.toFloat() / duration
        duration > 0 -> face.positionMs.toFloat() / duration
        else -> 0f
    }.coerceIn(0f, 1f)
    ThinSlider(
        value = fraction,
        enabled = duration > 0,
        fill = colours.accent,
        track = colours.text.copy(alpha = 0.14f),
        thumb = colours.text,
        onChange = { dragging = it },
        onDone = {
            dragging?.let { chosen ->
                sought = (chosen * duration).toLong()
                face.seek(sought)
            }
            dragging = null
        },
    )
    Row(Modifier.fillMaxWidth().padding(top = 6.dp)) {
        Text(formatTime(if (duration > 0) (fraction * duration).toLong() else face.positionMs),
            style = MaterialTheme.typography.labelMedium, color = colours.muted)
        Spacer(Modifier.weight(1f))
        Text(formatTime(duration), style = MaterialTheme.typography.labelMedium, color = colours.muted)
    }
}

/** The engine's volume, heard while it is dragged: sent a few times a second, and where it is let go. */
@Composable
private fun VolumeBar(volume: Int, colours: CoverColours, onVolume: (Int) -> Unit) {
    var dragging by remember { mutableStateOf<Float?>(null) }
    var sentAt by remember { mutableLongStateOf(0L) }
    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
        Icon(Icons.AutoMirrored.Filled.VolumeDown, "Volume", Modifier.size(18.dp), tint = colours.muted)
        Spacer(Modifier.width(12.dp))
        Box(Modifier.weight(1f)) {
            ThinSlider(
                value = dragging ?: (volume / 100f),
                enabled = true,
                fill = colours.soft,
                track = colours.text.copy(alpha = 0.14f),
                thumb = null,
                height = 3.dp,
                onChange = {
                    dragging = it
                    val now = SystemClock.elapsedRealtime()
                    if (now - sentAt >= 120) {
                        sentAt = now
                        onVolume((it * 100).roundToInt())
                    }
                },
                onDone = {
                    dragging?.let { onVolume((it * 100).roundToInt()) }
                    dragging = null
                },
            )
        }
        Spacer(Modifier.width(12.dp))
        Icon(Icons.AutoMirrored.Filled.VolumeUp, null, Modifier.size(18.dp), tint = colours.muted)
    }
}

/**
 * A thin line to drag along, with a small round thumb: the seek and volume
 * bars. Material's slider is thicker than this screen wants.
 */
@Composable
private fun ThinSlider(
    value: Float,
    enabled: Boolean,
    fill: Color,
    track: Color,
    thumb: Color?,
    height: Dp = 4.dp,
    onChange: (Float) -> Unit,
    onDone: () -> Unit,
) {
    var width by remember { mutableStateOf(1) }
    Box(
        Modifier
            .fillMaxWidth()
            .height(28.dp)
            .onSizeChanged { width = it.width.coerceAtLeast(1) }
            .pointerInput(enabled) {
                if (!enabled) return@pointerInput
                detectTapGestures { offset ->
                    onChange((offset.x / width).coerceIn(0f, 1f))
                    onDone()
                }
            }
            .pointerInput(enabled) {
                if (!enabled) return@pointerInput
                detectHorizontalDragGestures(
                    onDragStart = { onChange((it.x / width).coerceIn(0f, 1f)) },
                    onDragEnd = onDone,
                    onDragCancel = onDone,
                ) { change, _ ->
                    change.consume()
                    onChange((change.position.x / width).coerceIn(0f, 1f))
                }
            },
        contentAlignment = Alignment.CenterStart,
    ) {
        Box(Modifier.fillMaxWidth().height(height).clip(RoundedCornerShape(2.dp)).background(track))
        Box(Modifier.fillMaxWidth(value).height(height).clip(RoundedCornerShape(2.dp)).background(fill))
        if (thumb != null && enabled) {
            val offset = with(LocalDensity.current) { (value * width).toDp() - 7.dp }
            Box(Modifier.offset(x = offset.coerceAtLeast(0.dp)).size(14.dp).clip(CircleShape).background(thumb))
        }
    }
}

/** The thin line along the mini player's bottom edge. */
@Composable
private fun MiniProgress(fraction: Float, colours: CoverColours) {
    Box(Modifier.fillMaxWidth().height(2.dp).background(colours.text.copy(alpha = 0.15f))) {
        Box(Modifier.fillMaxWidth(fraction).height(2.dp).background(colours.accent))
    }
}
