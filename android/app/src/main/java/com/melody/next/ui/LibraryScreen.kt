package com.melody.next.ui

import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.grid.GridCells
import androidx.compose.foundation.lazy.grid.GridItemSpan
import androidx.compose.foundation.lazy.grid.LazyVerticalGrid
import androidx.compose.foundation.lazy.grid.items
import androidx.compose.foundation.lazy.grid.rememberLazyGridState
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.PlaylistAdd
import androidx.compose.material.icons.filled.AutoAwesome
import androidx.compose.material.icons.filled.MoreVert
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.Shuffle
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.derivedStateOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.melody.next.CoverKey
import com.melody.next.engine.ConnectionState
import com.melody.next.engine.EngineList
import com.melody.next.engine.Endpoint
import com.melody.next.engine.LibraryEntry
import com.melody.next.engine.RawPath

@Composable
fun LibraryScreen(vm: MainViewModel) {
    Column(Modifier.fillMaxSize()) {
        val level = vm.level
        val top = topLevels.indexOf(level)
        if (top >= 0) {
            TextTabs(listOf("Artists", "Newest", "Played", "Lists", "On this phone"), top) { vm.showTop(topLevels[it]) }
        }
        Box(Modifier.fillMaxSize()) {
            when {
                level == LibraryLevel.Offline -> OfflineAlbums(vm)
                level is LibraryLevel.OfflineAlbum -> OfflineAlbumPage(vm, level.key)
                vm.libraryError.isNotEmpty() -> Unreachable(vm, vm.libraryError)
                level == LibraryLevel.Lists -> ListsPage(vm)
                level is LibraryLevel.ListPage -> ListPage(vm, level.list, level.engine)
                vm.loading && vm.entries.isEmpty() -> Box(Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
                    CircularProgressIndicator(strokeWidth = 2.dp)
                }
                vm.entries.isEmpty() && !vm.loading -> {
                    val connection by vm.client.connection.collectAsState()
                    if (connection !is ConnectionState.Connected) Unreachable(vm, null)
                    else Centered(if (level == LibraryLevel.Played) "Nothing played yet. What plays on this engine shows here." else "Nothing here")
                }
                else -> when (level) {
                    LibraryLevel.Artists -> ArtistList(vm)
                    LibraryLevel.Latest -> AlbumGrid(vm, vm.entries, newest = true)
                    LibraryLevel.Played -> PlayedList(vm)
                    is LibraryLevel.Albums -> AlbumGrid(vm, vm.entries, newest = false, artist = level.artist)
                    is LibraryLevel.Tracks -> AlbumPage(vm, level.album, vm.entries)
                    else -> Unit
                }
            }
        }
    }
}

@Composable
fun Centered(text: String) {
    Box(Modifier.fillMaxSize().padding(32.dp), contentAlignment = Alignment.Center) {
        Text(text, color = LocalTones.current.secondary, style = MaterialTheme.typography.bodyMedium)
    }
}

/** No engine in reach: said, and what still plays offered. */
@Composable
private fun Unreachable(vm: MainViewModel, detail: String?) {
    val kept by vm.app.offline.albums.collectAsState()
    Column(
        Modifier.fillMaxSize().padding(32.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.Center,
    ) {
        Text("No engine in reach", style = MaterialTheme.typography.titleMedium)
        Spacer(Modifier.height(4.dp))
        Text(
            detail ?: if (kept.isEmpty()) "The library shows once the engine can be reached." else "Albums kept on this phone still play.",
            color = LocalTones.current.secondary,
            style = MaterialTheme.typography.bodySmall,
        )
        if (kept.isNotEmpty()) {
            Spacer(Modifier.height(16.dp))
            Button(onClick = { vm.showTop(LibraryLevel.Offline) }) { Text("Albums on this phone") }
        }
    }
}

/** Artists by letter, with the letters down the side to get anywhere fast. */
@Composable
private fun ArtistList(vm: MainViewModel) {
    val list = rememberLazyListState()
    val tones = LocalTones.current
    // Rows and the letter heads between them, and where each letter starts.
    val rows = remember(vm.entries) {
        buildList<Pair<Char?, LibraryEntry?>> {
            var last: Char? = null
            vm.entries.forEach { artist ->
                val letter = sectionLetter(artist.label)
                if (letter != last) {
                    add(letter to null)
                    last = letter
                }
                add(null to artist)
            }
        }
    }
    val sections = remember(rows) { rows.mapIndexedNotNull { index, (letter, _) -> letter?.let { it to index } } }
    Box(Modifier.fillMaxSize()) {
        LazyColumn(state = list, modifier = Modifier.fillMaxSize(), contentPadding = PaddingValues(start = 20.dp, end = 40.dp, bottom = 12.dp)) {
            itemsIndexed(rows, key = { index, (letter, artist) -> artist?.key ?: "letter:$letter:$index" }) { _, (letter, artist) ->
                if (letter != null) {
                    // A divider in a record crate: the letter, large.
                    Text(
                        letter.toString(),
                        style = MaterialTheme.typography.headlineSmall,
                        color = MaterialTheme.colorScheme.primary,
                        modifier = Modifier.padding(top = 22.dp, bottom = 6.dp),
                    )
                } else if (artist != null) {
                    ArtistRow(
                        artist = artist,
                        onClick = { vm.open(LibraryLevel.Albums(artist)) },
                        onLongClick = { vm.fetchArtistImage(artist) },
                    )
                }
            }
        }
        AlphabetRail(
            sections, list,
            Modifier.align(Alignment.CenterEnd).fillMaxHeight().padding(vertical = 8.dp, horizontal = 2.dp),
        )
    }
}

/** An artist: circular photo or initials, their name, and how many albums. */
@Composable
fun ArtistRow(artist: LibraryEntry, onLongClick: (() -> Unit)? = null, onClick: () -> Unit) {
    val name = artist.label.ifEmpty { "Unknown artist" }
    Row(
        Modifier.fillMaxWidth().height(56.dp).combinedClickableCompat(onClick = onClick, onLongClick = onLongClick),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(14.dp),
    ) {
        ArtistAvatar(artist.artist.ifEmpty { artist.label }, 38.dp)
        Text(
            name,
            style = MaterialTheme.typography.bodyLarge,
            maxLines = 1, overflow = TextOverflow.Ellipsis,
            modifier = Modifier.weight(1f),
        )
        Text(
            if (artist.albums == 1) "1 album" else "${artist.albums} albums",
            style = MaterialTheme.typography.bodySmall, color = LocalTones.current.muted,
        )
    }
}

/** Albums as covers, two across: the newest, or one artist's -- with everything of theirs to play. */
@Composable
private fun AlbumGrid(vm: MainViewModel, albums: List<LibraryEntry>, newest: Boolean, artist: LibraryEntry? = null) {
    val grid = rememberLazyGridState()
    // The next page of the newest, asked for as the end comes into sight.
    if (newest) {
        val nearEnd by remember {
            derivedStateOf { (grid.layoutInfo.visibleItemsInfo.lastOrNull()?.index ?: 0) >= grid.layoutInfo.totalItemsCount - 8 }
        }
        LaunchedEffect(nearEnd, albums.size) { if (nearEnd) vm.loadMore() }
    }
    LazyVerticalGrid(
        state = grid,
        columns = GridCells.Adaptive(150.dp),
        modifier = Modifier.fillMaxSize(),
        contentPadding = PaddingValues(start = 20.dp, end = 20.dp, top = 18.dp, bottom = 16.dp),
        horizontalArrangement = Arrangement.spacedBy(16.dp),
        verticalArrangement = Arrangement.spacedBy(20.dp),
    ) {
        if (artist != null) {
            item(span = { GridItemSpan(maxLineSpan) }) {
                Row(horizontalArrangement = Arrangement.spacedBy(12.dp), verticalAlignment = Alignment.CenterVertically) {
                    ArtistAvatar(
                        artist = artist.artist.ifEmpty { artist.label },
                        size = 52.dp,
                        modifier = Modifier.combinedClickableCompat(
                            onClick = { vm.fetchArtistImage(artist) },
                            onLongClick = { vm.fetchArtistImage(artist) },
                        ),
                    )
                    Button(onClick = { vm.playArtist(artist, shuffle = false) }, contentPadding = PaddingValues(start = 16.dp, end = 22.dp)) {
                        Icon(Icons.Default.PlayArrow, null)
                        Spacer(Modifier.width(4.dp))
                        Text("Play", fontWeight = FontWeight.ExtraBold)
                    }
                    FilledTonalButton(
                        onClick = { vm.playArtist(artist, shuffle = true) },
                        contentPadding = PaddingValues(start = 14.dp, end = 18.dp),
                        colors = ButtonDefaults.filledTonalButtonColors(containerColor = LocalTones.current.raised),
                    ) {
                        Icon(Icons.Default.Shuffle, null)
                        Spacer(Modifier.width(6.dp))
                        Text("Shuffle")
                    }
                    Spacer(Modifier.weight(1f))
                    Text(
                        if (albums.size == 1) "1 album" else "${albums.size} albums",
                        style = MaterialTheme.typography.bodySmall, color = LocalTones.current.muted,
                    )
                }
            }
        }
        items(albums, key = { it.key }) { album ->
            AlbumTile(
                title = album.album.ifEmpty { album.label },
                detail = if (newest) album.artist else listOf(album.year, tracksCount(album.tracks)).filter { it.isNotEmpty() }.joinToString(" · "),
                note = if (newest) formatAdded(album.added).replaceFirstChar { it.uppercase() } else null,
                cover = { size -> Cover(CoverKey(albumKey = album.key), size, corner = 10.dp) },
                onClick = { vm.open(LibraryLevel.Tracks(album)) },
                onLongClick = { vm.act(Target.Album(album)) },
            )
        }
        if (newest && vm.more) {
            item(span = { GridItemSpan(maxLineSpan) }) {
                Box(Modifier.fillMaxWidth().padding(8.dp), contentAlignment = Alignment.Center) { CircularProgressIndicator(strokeWidth = 2.dp) }
            }
        }
    }
}

/** An album as a cover with its name under it: the library's, or one kept on the phone. */
@Composable
fun AlbumTile(
    title: String,
    detail: String,
    note: String?,
    cover: @Composable (androidx.compose.ui.unit.Dp) -> Unit,
    onClick: () -> Unit,
    onLongClick: (() -> Unit)? = null,
) {
    val tones = LocalTones.current
    Column(
        Modifier.combinedClickableCompat(onClick = onClick, onLongClick = onLongClick),
        verticalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        BoxWithConstraints(Modifier.fillMaxWidth()) { cover(maxWidth) }
        Column(verticalArrangement = Arrangement.spacedBy(1.dp)) {
            Text(title, style = MaterialTheme.typography.titleSmall, maxLines = 1, overflow = TextOverflow.Ellipsis)
            Text(detail, style = MaterialTheme.typography.bodySmall, color = tones.secondary, maxLines = 1, overflow = TextOverflow.Ellipsis)
            if (note != null) Text(note, style = MaterialTheme.typography.bodySmall, color = tones.muted, maxLines = 1, overflow = TextOverflow.Ellipsis)
        }
    }
}

/** One album as a row: what search and Played list. Its options are one tap away, not a long press. */
@Composable
fun AlbumRow(
    title: String,
    detail: String,
    cover: CoverKey,
    onClick: () -> Unit,
    onMore: (() -> Unit)?,
) {
    val tones = LocalTones.current
    Row(
        Modifier
            .fillMaxWidth()
            .combinedClickableCompat(onClick = onClick, onLongClick = onMore)
            .padding(start = 20.dp, end = 4.dp, top = 8.dp, bottom = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(14.dp),
    ) {
        Cover(cover, 52.dp)
        Column(Modifier.weight(1f)) {
            Text(title, style = MaterialTheme.typography.titleSmall, maxLines = 1, overflow = TextOverflow.Ellipsis)
            Text(detail, style = MaterialTheme.typography.bodySmall, color = tones.secondary, maxLines = 1, overflow = TextOverflow.Ellipsis)
        }
        if (onMore != null) IconButton(onClick = onMore) { Icon(Icons.Default.MoreVert, "More", tint = tones.secondary) }
    }
}

/** An album of the library as search lists it. */
@Composable
fun LibraryAlbumRow(vm: MainViewModel, album: LibraryEntry) {
    AlbumRow(
        title = album.album.ifEmpty { album.label },
        detail = listOf(album.artist, album.year, tracksCount(album.tracks))
            .filter { it.isNotEmpty() }.joinToString(" · "),
        cover = CoverKey(albumKey = album.key),
        onClick = { vm.open(LibraryLevel.Tracks(album)) },
        onMore = { vm.act(Target.Album(album)) },
    )
}

/** What a track's cover is asked for by when its album key is not at hand. */
fun trackCover(track: LibraryEntry) = CoverKey(path = track.key, group = "${track.artist}\u0000${track.album}\u0000${track.date}")

/**
 * The albums played last, newest first: the history's tracks gathered by
 * the folder and album they came from, each album once.
 */
@Composable
private fun PlayedList(vm: MainViewModel) {
    val albums = remember(vm.entries) {
        vm.entries
            .groupBy { track -> String(RawPath.decode(track.key), Charsets.UTF_8).substringBeforeLast('/') + "\u0000" + track.album }
            .values.toList()
    }
    LazyColumn(Modifier.fillMaxSize(), contentPadding = PaddingValues(top = 8.dp, bottom = 12.dp)) {
        items(albums, key = { it.first().key }) { tracks ->
            val first = tracks.first()
            AlbumRow(
                title = first.album.ifEmpty { first.title.ifEmpty { first.label } },
                detail = listOf(first.artist, first.year, if (tracks.size == 1) "1 track played" else "${tracks.size} tracks played")
                    .filter { it.isNotEmpty() }.joinToString(" · "),
                cover = trackCover(first),
                onClick = { vm.openAlbumOf(first.key) },
                onMore = { vm.act(Target.Tracks(tracks)) },
            )
        }
    }
}

/** An album: its cover and facts, what to do with it, and its tracks. */
@Composable
private fun AlbumPage(vm: MainViewModel, album: LibraryEntry, tracks: List<LibraryEntry>) {
    // What plays is marked only when it plays from this library's engine:
    // another engine's paths are its own.
    val engine by vm.app.followed.collectAsState()
    val state by engine.state.collectAsState()
    val here = engine === vm.client
    val outputs by vm.client.outputs.collectAsState()
    val destination = outputs.firstOrNull { it.selected }?.speakerLabel(vm.app.settings.speakerName)
    val tones = LocalTones.current
    // Artists named per track only when they differ from the album's:
    // a compilation shows them, a band's album does not repeat itself.
    val mixed = tracks.map { it.artist }.distinct().size > 1
    val total = tracks.sumOf { it.durationMs.coerceAtLeast(0) }
    val key = CoverKey(albumKey = album.key)
    LazyColumn(Modifier.fillMaxSize(), contentPadding = PaddingValues(bottom = 16.dp)) {
        item(key = "head") {
            AlbumHead(
                title = album.album.ifEmpty { album.label },
                artist = album.artist,
                facts = listOfNotNull(album.year.ifEmpty { null }, tracksCount(tracks.size), total.takeIf { it > 0 }?.let(::formatMinutes)).joinToString(" · "),
                cover = { size -> Cover(key, size, corner = 10.dp) },
                colours = coverColours(key),
                onArtist = { vm.openArtist(album.artist) },
                rating = { RatingStars(album.rating, album.album.ifEmpty { album.label }, onRate = { vm.rateAlbum(album, it) }) },
            ) {
                Button(
                    onClick = { vm.perform(MainViewModel.Action.Play, Target.Album(album)) },
                    modifier = Modifier.weight(1f),
                    contentPadding = PaddingValues(horizontal = 6.dp),
                ) {
                    Icon(Icons.Default.PlayArrow, null)
                    Spacer(Modifier.width(4.dp))
                    Column {
                        Text("Play", fontWeight = FontWeight.ExtraBold)
                        if (destination != null) Text(destination, style = MaterialTheme.typography.labelSmall,
                            maxLines = 1, overflow = TextOverflow.Ellipsis)
                    }
                }
                FilledTonalButton(
                    onClick = { vm.perform(MainViewModel.Action.UpNext, Target.Album(album)) },
                    contentPadding = PaddingValues(horizontal = 8.dp),
                    colors = ButtonDefaults.filledTonalButtonColors(containerColor = tones.raised),
                ) {
                    Icon(Icons.AutoMirrored.Filled.PlaylistAdd, null)
                    Spacer(Modifier.width(6.dp))
                    Text("Up Next")
                }
                DownloadButton(vm, album)
                IconButton(onClick = { vm.act(Target.Album(album)) }) { Icon(Icons.Default.MoreVert, "More", tint = tones.secondary) }
            }
        }
        itemsIndexed(tracks, key = { _, track -> track.key }) { index, track ->
            Box(Modifier.padding(horizontal = 20.dp)) {
                TrackRow(
                    number = if (track.trackNumber > 0) track.trackNumber else index + 1,
                    title = track.title.ifEmpty { track.label },
                    subtitle = if (mixed) track.artist else null,
                    durationMs = track.durationMs,
                    playing = here && track.key == state.path,
                    moving = state.playing,
                    onClick = { vm.playFrom(tracks, index, album.artist) },
                    onLongClick = { vm.act(Target.Tracks(listOf(track), album.artist, inAlbum = true)) },
                )
            }
        }
    }
}

/** "1 track", "12 tracks". */
fun tracksCount(count: Int): String = if (count == 1) "1 track" else "$count tracks"

/** "40 min", "1 h 23 min": how long an album or a queue is. */
fun formatMinutes(ms: Long): String {
    val minutes = (ms + 30_000) / 60_000
    return if (minutes >= 60) "${minutes / 60} h ${minutes % 60} min" else "$minutes min"
}

@OptIn(ExperimentalFoundationApi::class)
fun Modifier.combinedClickableCompat(onClick: () -> Unit, onLongClick: (() -> Unit)? = null): Modifier =
    combinedClickable(onClick = onClick, onLongClick = onLongClick)

/** The engine's dynamic playlists, then every engine's playlists. */
@Composable
private fun ListsPage(vm: MainViewModel) {
    val tones = LocalTones.current
    val groups = vm.listGroups
    val rules = vm.dynamicRules
    if (vm.loading && groups.all { it.lists.isEmpty() } && rules.isEmpty()) {
        Box(Modifier.fillMaxSize(), contentAlignment = Alignment.Center) { CircularProgressIndicator(strokeWidth = 2.dp) }
        return
    }
    // Each engine's lists under its name, the main one's first;
    // named only when there is more than one.
    val named = groups.size > 1
    LazyColumn(Modifier.fillMaxSize(), contentPadding = PaddingValues(bottom = 12.dp)) {
        if (rules.isNotEmpty()) {
            item(key = "dynamic") { Section("Dynamic") }
            items(rules, key = { "rule:${it.id}" }) { rule ->
                Row(
                    Modifier.fillMaxWidth().combinedClickableCompat(onClick = { vm.playDynamic(rule) })
                        .padding(horizontal = 20.dp, vertical = 10.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(14.dp),
                ) {
                    Icon(Icons.Default.AutoAwesome, null, tint = tones.muted)
                    Column(Modifier.weight(1f)) {
                        Text(rule.name, style = MaterialTheme.typography.bodyLarge, maxLines = 1, overflow = TextOverflow.Ellipsis)
                        if (rule.fromLastFm) Text("From Last.fm", style = MaterialTheme.typography.bodySmall, color = tones.muted)
                    }
                    Icon(Icons.Default.PlayArrow, "Play", tint = tones.secondary)
                }
            }
        }
        groups.forEachIndexed { index, group ->
            if (named || rules.isNotEmpty()) {
                item(key = "engine:${group.engine ?: "main"}") { Section(if (named) group.name else "Playlists") }
            } else if (index == 0) {
                item(key = "top") { Spacer(Modifier.height(8.dp)) }
            }
            if (group.problem.isEmpty()) {
                item(key = "create:${group.engine ?: "main"}") {
                    var creating by remember { mutableStateOf(false) }
                    TextButton(onClick = { creating = true }, modifier = Modifier.padding(horizontal = 10.dp)) {
                        Text("New playlist")
                    }
                    if (creating) NameDialog("New playlist", confirm = "Create", onDone = {
                        creating = false
                        vm.createPlaylist(group.engine, it)
                    }, onDismiss = { creating = false })
                }
            }
            if (group.lists.isEmpty()) {
                item(key = "none:${group.engine ?: "main"}") {
                    Text(
                        if (group.problem.isEmpty()) "No lists" else "Not reached: ${group.problem}",
                        style = MaterialTheme.typography.bodySmall, color = tones.muted,
                        modifier = Modifier.padding(horizontal = 20.dp, vertical = 6.dp),
                    )
                }
            }
            items(group.lists, key = { list -> "${group.engine ?: "main"}:${list.id}" }) { list ->
                ListRow(vm, list, group.engine)
            }
        }
    }
}

/** A playlist: opened by a tap, renamed or deleted from its menu. */
@Composable
private fun ListRow(vm: MainViewModel, list: EngineList, engine: Endpoint?) {
    val tones = LocalTones.current
    var menu by remember { mutableStateOf(false) }
    var renaming by remember { mutableStateOf(false) }
    var deleting by remember { mutableStateOf(false) }
    Row(
        Modifier.fillMaxWidth()
            .combinedClickableCompat(onClick = { vm.open(LibraryLevel.ListPage(list, engine)) }, onLongClick = { menu = true })
            .padding(start = 20.dp, end = 4.dp, top = 4.dp, bottom = 4.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Column(Modifier.weight(1f).padding(vertical = 6.dp)) {
            Text(list.name, style = MaterialTheme.typography.bodyLarge, maxLines = 1, overflow = TextOverflow.Ellipsis)
            val outputs by (vm.clientFor(engine) ?: vm.client).outputs.collectAsState()
            val rooms = outputs.filter { it.hasTransport && it.listId == list.id }.joinToString { it.name }
            val details = listOfNotNull(tracksCount(list.tracks), "Working".takeUnless { list.saved }, rooms.takeIf { it.isNotEmpty() })
            Text(details.joinToString(" · "), style = MaterialTheme.typography.bodySmall, color = tones.muted)
        }
        Box {
            IconButton(onClick = { menu = true }) { Icon(Icons.Default.MoreVert, "More", tint = tones.secondary) }
            ListMenu(menu, onSave = if (list.saved) null else ({ vm.savePlaylist(list, engine) }), onDismiss = { menu = false }, onRename = { renaming = true }, onDelete = { deleting = true })
        }
    }
    ListDialogs(vm, list, engine, renaming, deleting, onDone = { renaming = false; deleting = false })
}

@Composable
private fun ListMenu(open: Boolean, onSave: (() -> Unit)?, onDismiss: () -> Unit, onRename: () -> Unit, onDelete: () -> Unit) {
    DropdownMenu(expanded = open, onDismissRequest = onDismiss) {
        if (onSave != null) DropdownMenuItem(text = { Text("Save as playlist file") }, onClick = { onDismiss(); onSave() })
        DropdownMenuItem(text = { Text("Rename") }, onClick = { onDismiss(); onRename() })
        DropdownMenuItem(text = { Text("Delete", color = MaterialTheme.colorScheme.error) }, onClick = { onDismiss(); onDelete() })
    }
}

@Composable
private fun ListDialogs(vm: MainViewModel, list: EngineList, engine: Endpoint?, renaming: Boolean, deleting: Boolean, onDone: () -> Unit) {
    if (renaming) {
        NameDialog("Rename the list", initial = list.name, confirm = "Rename", onDone = { name -> onDone(); vm.renameList(list, engine, name) }, onDismiss = onDone)
    }
    if (deleting) {
        AlertDialog(
            onDismissRequest = onDone,
            title = { Text("Delete ${list.name}?") },
            text = { Text("Delete this playlist for everyone on this engine? The music files stay in place.") },
            confirmButton = {
                TextButton(onClick = { onDone(); vm.deleteList(list, engine) }) { Text("Delete", color = MaterialTheme.colorScheme.error) }
            },
            dismissButton = { TextButton(onClick = onDone) { Text("Cancel") } },
        )
    }
}

/** One of the engine's lists: played whole, or from a track. */
@Composable
private fun ListPage(vm: MainViewModel, list: EngineList, engine: Endpoint?) {
    // Played by the engine it is on: another engine's list plays there.
    val owner = vm.clientFor(engine) ?: vm.client
    // What plays there, for the row it is.
    val followed by vm.app.followed.collectAsState()
    val state by owner.state.collectAsState()
    val tones = LocalTones.current
    val entries = vm.listEntries
    val total = entries.sumOf { it.durationMs.coerceAtLeast(0) }
    var menu by remember { mutableStateOf(false) }
    var renaming by remember { mutableStateOf(false) }
    var deleting by remember { mutableStateOf(false) }
    // Still on its way: not an empty list.
    if (vm.loading && entries.isEmpty()) {
        Box(Modifier.fillMaxSize(), contentAlignment = Alignment.Center) { CircularProgressIndicator(strokeWidth = 2.dp) }
        return
    }
    LazyColumn(Modifier.fillMaxSize(), contentPadding = PaddingValues(start = 20.dp, end = 20.dp, bottom = 16.dp)) {
        item(key = "head") {
            Column(Modifier.fillMaxWidth().padding(top = 4.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                Text(list.name, style = MaterialTheme.typography.headlineSmall, maxLines = 3, overflow = TextOverflow.Ellipsis)
                Text(
                    listOfNotNull(tracksCount(entries.size), total.takeIf { it > 0 }?.let(::formatMinutes))
                        .joinToString(" · "),
                    style = MaterialTheme.typography.bodySmall, color = tones.muted,
                )
                Row(Modifier.padding(top = 14.dp, bottom = 10.dp), verticalAlignment = Alignment.CenterVertically) {
                    Button(
                        onClick = { vm.playList(list, engine) },
                        enabled = entries.isNotEmpty(),
                        contentPadding = PaddingValues(start = 16.dp, end = 22.dp),
                    ) {
                        Icon(Icons.Default.PlayArrow, null)
                        Spacer(Modifier.width(4.dp))
                        Text("Play", fontWeight = FontWeight.ExtraBold)
                    }
                    Spacer(Modifier.weight(1f))
                    Box {
                        IconButton(onClick = { menu = true }) { Icon(Icons.Default.MoreVert, "More", tint = tones.secondary) }
                        ListMenu(menu, onSave = if (list.saved) null else ({ vm.savePlaylist(list, engine) }), onDismiss = { menu = false }, onRename = { renaming = true }, onDelete = { deleting = true })
                    }
                }
            }
        }
        itemsIndexed(entries, key = { _, entry -> entry.entry }) { index, entry ->
            TrackRow(
                number = index + 1,
                title = entry.title,
                subtitle = listOf(entry.artist, entry.album).filter { it.isNotEmpty() }.joinToString(" · ").ifEmpty { null },
                durationMs = entry.durationMs,
                playing = followed === owner && list.id == state.listId && entry.entry == state.entry,
                moving = state.playing,
                onClick = { vm.playList(list, engine, entry.entry) },
                onLongClick = { vm.act(Target.Tracks(listOf(entry.toLibraryEntry()), from = FromList(list, engine, listOf(entry.entry)))) },
            )
        }
    }
    ListDialogs(vm, list, engine, renaming, deleting, onDone = { renaming = false; deleting = false })
}
