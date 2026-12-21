package com.melody.next.ui

import androidx.compose.animation.core.tween
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.gestures.scrollBy
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyListState
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.DragHandle
import androidx.compose.material.icons.outlined.Delete
import androidx.compose.material3.Button
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.SwipeToDismissBox
import androidx.compose.material3.SwipeToDismissBoxValue
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.rememberSwipeToDismissBoxState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.zIndex
import com.melody.next.CoverKey
import com.melody.next.engine.QueueEntry
import kotlinx.coroutines.delay

/**
 * The engine's queue and Up Next. Up Next plays before the queue goes on;
 * the queue is shown by album, as the desktop app groups it, with what has
 * already played dimmed. A row goes with a swipe, moves by its handle, and
 * offers the rest on a long press.
 */
@Composable
fun QueueScreen(vm: MainViewModel, onBrowse: () -> Unit) {
    val engine by vm.app.followed.collectAsState()
    val covers = vm.app.coversOf(engine)
    val queue by engine.queue.collectAsState()
    val upNext by engine.upNext.collectAsState()
    val state by engine.state.collectAsState()
    val tones = LocalTones.current
    if (queue.isEmpty() && upNext.isEmpty()) {
        Column(
            Modifier.fillMaxSize().padding(32.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
            verticalArrangement = Arrangement.Center,
        ) {
            Text("Nothing queued", style = MaterialTheme.typography.titleMedium)
            Spacer(Modifier.height(4.dp))
            Text("Play an album, or add one to Up Next.", style = MaterialTheme.typography.bodySmall, color = tones.secondary)
            Spacer(Modifier.height(16.dp))
            Button(onClick = onBrowse) { Text("Browse the library") }
        }
        return
    }
    val list = rememberLazyListState()
    val reorder = remember(engine) { Reorder(list) }
    // While a row is dragged it moves in a copy of the queue; the engine
    // hears of it once it is let go.
    val shown = reorder.order ?: queue
    val playingRow = shown.indexOfFirst { it.entry == state.entry }
    // Opened on what plays, not on the top of a long queue.
    var positioned by rememberSaveable { mutableStateOf<String?>(null) }
    LaunchedEffect(state.listId) {
        if (positioned != state.listId) {
            val first = if (playingRow > 2) playingRow + (if (upNext.isEmpty()) 0 else upNext.size + 2) - 1 else 0
            list.scrollToItem(first)
            positioned = state.listId
        }
    }
    LaunchedEffect(reorder.dragged) { reorder.keepInView() }
    LazyColumn(state = list, modifier = Modifier.fillMaxSize(), contentPadding = PaddingValues(bottom = 16.dp)) {
        if (upNext.isNotEmpty()) {
            item(key = "up-next") {
                Section("Up Next") {
                    TextButton(onClick = { vm.clearRequests(engine) }) { Text("Clear", color = tones.secondary) }
                }
            }
            items(upNext, key = { "ask:" + it.entry }) { entry ->
                Swipeable(Modifier.animateItem(), onRemove = { vm.removeRequest(engine, entry) }) {
                    Box(Modifier.padding(horizontal = 20.dp)) {
                        TrackRow(
                            number = 0,
                            title = entry.title,
                            subtitle = entry.artist,
                            durationMs = entry.durationMs,
                            playing = entry.entry == state.entry,
                            moving = state.playing,
                            cover = { Cover(CoverKey(path = entry.path, group = entry.albumGroup), 40.dp, corner = 6.dp, covers = covers) },
                            onClick = { engine.playEntry(entry.entry) },
                            onLongClick = { vm.act(Target.Tracks(listOf(entry.toLibraryEntry()), queued = Queued(engine, entry, upNext = true))) },
                        )
                    }
                }
            }
            item(key = "queue-head") { Section("Queue") }
        }
        itemsIndexed(shown, key = { _, entry -> entry.entry }) { index, entry ->
            val dragging = reorder.dragged == entry.entry
            Column(
                Modifier
                    .animateItem(placementSpec = if (dragging) null else tween(180))
                    .zIndex(if (dragging) 1f else 0f)
                    .graphicsLayer { translationY = if (dragging) reorder.offset else 0f }
                    .background(if (dragging) tones.raised else MaterialTheme.colorScheme.surface),
            ) {
                // Album heads come and go as rows move; while one is dragged
                // they stand aside, and the rows are one list.
                if (reorder.dragged == null && (index == 0 || shown[index - 1].albumGroup != entry.albumGroup)) {
                    val link = if (engine === vm.client) Modifier.clickable(onClickLabel = "Open album") {
                        vm.openAlbumOf(entry.path)
                    } else Modifier
                    AlbumHeader(entry, covers, link)
                }
                Swipeable(onRemove = { vm.removeFromQueue(engine, entry) }) {
                    Box(Modifier.padding(start = 20.dp, end = 4.dp)) {
                        TrackRow(
                            number = numberInAlbum(shown, index),
                            title = entry.title,
                            subtitle = if (entry.artist != entry.albumArtist) entry.artist else null,
                            durationMs = entry.durationMs,
                            playing = entry.entry == state.entry,
                            moving = state.playing,
                            dimmed = playingRow >= 0 && index < playingRow,
                            onClick = { engine.playEntry(entry.entry) },
                            onLongClick = { vm.act(Target.Tracks(listOf(entry.toLibraryEntry()), queued = Queued(engine, entry, upNext = false))) },
                            trailing = {
                                Box(
                                    Modifier.size(40.dp).pointerInput(entry.entry) {
                                        detectDragGestures(
                                            onDragStart = { reorder.start(entry.entry, queue) },
                                            onDrag = { change, amount ->
                                                change.consume()
                                                reorder.drag(amount.y)
                                            },
                                            onDragEnd = { reorder.finish(queue)?.let { (from, to) -> engine.moveInQueue(from, to) } },
                                            onDragCancel = { reorder.finish(queue)?.let { (from, to) -> engine.moveInQueue(from, to) } },
                                        )
                                    },
                                    contentAlignment = Alignment.Center,
                                ) { Icon(Icons.Default.DragHandle, "Move", tint = tones.muted, modifier = Modifier.size(20.dp)) }
                            },
                        )
                    }
                }
            }
        }
    }
}

/**
 * A queue row being dragged by its handle: which, how far from where the
 * list puts it, and the order it makes. As its middle passes another row,
 * the two change places.
 */
private class Reorder(private val list: LazyListState) {
    var dragged by mutableStateOf<String?>(null)
        private set
    var offset by mutableFloatStateOf(0f)
        private set
    var order by mutableStateOf<List<QueueEntry>?>(null)
        private set
    private var from by mutableIntStateOf(-1)

    fun start(entry: String, queue: List<QueueEntry>) {
        order = queue
        from = queue.indexOfFirst { it.entry == entry }
        dragged = entry
        offset = 0f
    }

    fun drag(by: Float) {
        offset += by
        settle()
    }

    private fun settle() {
        val key = dragged ?: return
        val rows = order ?: return
        val visible = list.layoutInfo.visibleItemsInfo
        val here = visible.firstOrNull { it.key == key } ?: return
        val middle = here.offset + offset + here.size / 2
        val over = visible.firstOrNull { it.key != key && it.key is String && middle.toInt() in it.offset until it.offset + it.size } ?: return
        val to = rows.indexOfFirst { it.entry == over.key }
        if (to < 0) return
        val moved = rows.toMutableList()
        moved.add(to, moved.removeAt(moved.indexOfFirst { it.entry == key }))
        order = moved
        // Laid out at the other row's place now: the finger stays where it is.
        offset -= (over.offset - here.offset)
    }

    /** Let go: where it went from and to in the queue, if it moved. */
    fun finish(queue: List<QueueEntry>): Pair<Int, Int>? {
        val key = dragged
        val to = order?.indexOfFirst { it.entry == key } ?: -1
        val moved = from
        dragged = null
        order = null
        offset = 0f
        return if (key != null && moved >= 0 && to >= 0 && moved != to && moved < queue.size) moved to to else null
    }

    /** Near the top or the foot of the screen, the list scrolls on under the row. */
    suspend fun keepInView() {
        while (dragged != null) {
            val info = list.layoutInfo
            val here = info.visibleItemsInfo.firstOrNull { it.key == dragged }
            if (here != null) {
                val top = here.offset + offset
                val bottom = top + here.size
                val step = when {
                    bottom > info.viewportEndOffset - EDGE -> SPEED
                    top < info.viewportStartOffset + EDGE -> -SPEED
                    else -> 0f
                }
                if (step != 0f) {
                    val scrolled = list.scrollBy(step)
                    offset += scrolled
                    settle()
                }
            }
            delay(16)
        }
    }

    private companion object {
        const val EDGE = 120
        const val SPEED = 18f
    }
}

/** A row's number within its album group, as it shows in the album. */
private fun numberInAlbum(queue: List<QueueEntry>, index: Int): Int {
    var start = index
    while (start > 0 && queue[start - 1].albumGroup == queue[index].albumGroup) start--
    return index - start + 1
}

@Composable
private fun AlbumHeader(entry: QueueEntry, covers: com.melody.next.Covers, modifier: Modifier) {
    Row(
        modifier.fillMaxWidth().padding(start = 20.dp, end = 20.dp, top = 18.dp, bottom = 6.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        Cover(CoverKey(path = entry.path, group = entry.albumGroup), 44.dp, covers = covers)
        Column {
            Text(entry.album.ifEmpty { "—" }, style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.ExtraBold,
                maxLines = 1, overflow = TextOverflow.Ellipsis)
            Text(listOf(entry.albumArtist, entry.date.take(4)).filter { it.isNotEmpty() }.joinToString(" · "),
                style = MaterialTheme.typography.bodySmall, color = LocalTones.current.muted, maxLines = 1, overflow = TextOverflow.Ellipsis)
        }
    }
}

/** A row that goes when swiped away, showing what that does as it moves. */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun Swipeable(
    modifier: Modifier = Modifier,
    onRemove: () -> Unit,
    background: androidx.compose.ui.graphics.Color = MaterialTheme.colorScheme.surface,
    content: @Composable () -> Unit,
) {
    val swipe = rememberSwipeToDismissBoxState(confirmValueChange = { value ->
        if (value != SwipeToDismissBoxValue.Settled) onRemove()
        value != SwipeToDismissBoxValue.Settled
    })
    SwipeToDismissBox(
        modifier = modifier,
        state = swipe,
        backgroundContent = {
            Row(
                Modifier.fillMaxSize().background(MaterialTheme.colorScheme.errorContainer).padding(horizontal = 22.dp),
                horizontalArrangement = Arrangement.End,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Icon(Icons.Outlined.Delete, null, tint = MaterialTheme.colorScheme.onErrorContainer, modifier = Modifier.size(18.dp))
                Spacer(Modifier.width(6.dp))
                Text("Remove", style = MaterialTheme.typography.labelMedium, color = MaterialTheme.colorScheme.onErrorContainer)
            }
        },
        enableDismissFromStartToEnd = false,
    ) {
        Box(Modifier.background(background)) { content() }
    }
}
