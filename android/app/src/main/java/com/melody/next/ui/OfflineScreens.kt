package com.melody.next.ui

import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.grid.GridCells
import androidx.compose.foundation.lazy.grid.LazyVerticalGrid
import androidx.compose.foundation.lazy.grid.items
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Album
import androidx.compose.material.icons.filled.Delete
import androidx.compose.material.icons.filled.Download
import androidx.compose.material.icons.filled.DownloadDone
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import com.melody.next.engine.ConnectionState
import com.melody.next.engine.LibraryEntry
import com.melody.next.offline.OfflineAlbum
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

/** A kept album's cover, from its folder: no engine needed to show it. */
@Composable
fun KeptCover(album: OfflineAlbum, size: Dp, corner: Dp = 8.dp) {
    val image by produceState<ImageBitmap?>(null, album.cover) {
        value = withContext(Dispatchers.IO) {
            runCatching { android.graphics.BitmapFactory.decodeFile(album.cover.path)?.asImageBitmap() }.getOrNull()
        }
    }
    Box(
        Modifier.size(size).clip(RoundedCornerShape(corner)).background(MaterialTheme.colorScheme.surfaceVariant),
        contentAlignment = Alignment.Center,
    ) {
        val shown = image
        if (shown != null) Image(shown, null, contentScale = ContentScale.Crop, modifier = Modifier.fillMaxSize())
        else Icon(Icons.Default.Album, null, tint = MaterialTheme.colorScheme.onSurfaceVariant.copy(alpha = 0.5f), modifier = Modifier.size(size * 0.45f))
    }
}

/** How a kept copy is kept: still coming, or in what form. */
private fun keptAs(album: OfflineAlbum, going: com.melody.next.offline.Progress?): String = when {
    going != null -> "downloading ${going.done}/${going.total}"
    !album.complete -> "waiting to download"
    album.bitrateKbps > 0 -> "Opus ${album.bitrateKbps}"
    else -> "original files"
}

/** The albums kept on this phone, as covers, as the library shows its own. */
@Composable
fun OfflineAlbums(vm: MainViewModel) {
    val albums by vm.app.offline.albums.collectAsState()
    val progress by vm.app.offline.progress.collectAsState()
    if (albums.isEmpty()) {
        Centered("Nothing kept on this phone yet. An album's download button keeps it here for listening without the engine.")
        return
    }
    LazyVerticalGrid(
        columns = GridCells.Adaptive(150.dp),
        modifier = Modifier.fillMaxSize(),
        contentPadding = PaddingValues(start = 20.dp, end = 20.dp, top = 18.dp, bottom = 16.dp),
        horizontalArrangement = Arrangement.spacedBy(16.dp),
        verticalArrangement = Arrangement.spacedBy(20.dp),
    ) {
        items(albums, key = { it.album.key }) { album ->
            AlbumTile(
                title = album.album.album.ifEmpty { album.album.label },
                detail = album.album.artist,
                note = keptAs(album, progress[album.album.key]).replaceFirstChar { it.uppercase() },
                cover = { size -> KeptCover(album, size, corner = 10.dp) },
                onClick = { vm.open(LibraryLevel.OfflineAlbum(album.album.key)) },
            )
        }
    }
}

@Composable
fun OfflineAlbumPage(vm: MainViewModel, key: String) {
    val albums by vm.app.offline.albums.collectAsState()
    val progress by vm.app.offline.progress.collectAsState()
    val album = albums.firstOrNull { it.album.key == key } ?: run {
        Centered("No longer kept on this phone")
        return
    }
    val playing by vm.app.offlinePlayer.state.collectAsState()
    var removing by remember { mutableStateOf(false) }
    val total = album.tracks.sumOf { it.entry.durationMs.coerceAtLeast(0) }
    val colours = coverColours("kept:$key") {
        withContext(Dispatchers.IO) { runCatching { android.graphics.BitmapFactory.decodeFile(album.cover.path)?.asImageBitmap() }.getOrNull() }
    }
    LazyColumn(Modifier.fillMaxSize(), contentPadding = PaddingValues(bottom = 16.dp)) {
        item(key = "head") {
            AlbumHead(
                title = album.album.album.ifEmpty { album.album.label },
                artist = album.album.artist,
                facts = listOfNotNull(
                    album.album.year.ifEmpty { null }, tracksCount(album.tracks.size),
                    total.takeIf { it > 0 }?.let(::formatMinutes), keptAs(album, progress[key]),
                ).joinToString(" · "),
                cover = { size -> KeptCover(album, size, corner = 10.dp) },
                colours = colours,
            ) {
                Button(
                    onClick = { vm.app.offlinePlayer.play(album) },
                    enabled = album.tracks.any { it.file.isFile },
                    contentPadding = PaddingValues(start = 16.dp, end = 22.dp),
                ) {
                    Icon(Icons.Default.PlayArrow, null)
                    Spacer(Modifier.width(4.dp))
                    Text("Play on this phone", fontWeight = FontWeight.ExtraBold)
                }
                Spacer(Modifier.weight(1f))
                IconButton(onClick = { removing = true }) { Icon(Icons.Default.Delete, "Remove from this phone", tint = LocalTones.current.secondary) }
            }
        }
        itemsIndexed(album.tracks, key = { _, track -> track.entry.key }) { index, track ->
            val current = playing.album?.album?.key == key && playing.track?.entry?.key == track.entry.key
            Box(Modifier.padding(horizontal = 20.dp)) { TrackRow(
                number = if (track.entry.trackNumber > 0) track.entry.trackNumber else index + 1,
                title = track.entry.title.ifEmpty { track.entry.label },
                subtitle = null,
                durationMs = track.entry.durationMs,
                playing = current,
                moving = playing.playing,
                dimmed = !track.file.isFile,
                onClick = {
                    val kept = album.tracks.filter { it.file.isFile }
                    vm.app.offlinePlayer.play(album, kept.indexOfFirst { it.entry.key == track.entry.key }.coerceAtLeast(0))
                },
            ) }
        }
    }
    if (removing) {
        AlertDialog(
            onDismissRequest = { removing = false },
            title = { Text("Remove from this phone?") },
            text = { Text("${album.album.album} stays in the library; only the copy here goes.") },
            confirmButton = {
                TextButton(onClick = {
                    removing = false
                    vm.app.offline.remove(key)
                    vm.back()
                }) { Text("Remove", color = MaterialTheme.colorScheme.error) }
            },
            dismissButton = { TextButton(onClick = { removing = false }) { Text("Cancel") } },
        )
    }
}

/** Keep this album on the phone, see how far that is, or that it is. */
@Composable
fun DownloadButton(vm: MainViewModel, album: LibraryEntry) {
    val albums by vm.app.offline.albums.collectAsState()
    val progress by vm.app.offline.progress.collectAsState()
    val connection by vm.client.connection.collectAsState()
    val kept = albums.firstOrNull { it.album.key == album.key }
    val going = progress[album.key]
    when {
        going != null -> Box(contentAlignment = Alignment.Center, modifier = Modifier.size(48.dp)) {
            CircularProgressIndicator(progress = { going.done.toFloat() / going.total.coerceAtLeast(1) }, modifier = Modifier.size(28.dp), strokeWidth = 3.dp)
        }
        kept != null && kept.complete -> IconButton(onClick = { vm.open(LibraryLevel.OfflineAlbum(album.key)) }) {
            Icon(Icons.Default.DownloadDone, "Kept on this phone", tint = MaterialTheme.colorScheme.primary)
        }
        kept != null -> IconButton(onClick = {}) { Icon(Icons.Default.Download, "Waiting to download", tint = MaterialTheme.colorScheme.onSurfaceVariant) }
        else -> IconButton(onClick = {
            val engine = (connection as? ConnectionState.Connected)?.name ?: return@IconButton
            vm.app.offline.download(engine, album)
            vm.say("${album.album.ifEmpty { album.label }}: kept on this phone once downloaded")
        }) { Icon(Icons.Default.Download, "Keep on this phone") }
    }
}
