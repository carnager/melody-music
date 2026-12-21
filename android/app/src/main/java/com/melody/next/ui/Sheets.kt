package com.melody.next.ui

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.PlaylistAdd
import androidx.compose.material.icons.automirrored.filled.QueueMusic
import androidx.compose.material.icons.automirrored.filled.PlaylistPlay
import androidx.compose.material.icons.filled.Add
import androidx.compose.material.icons.filled.Album
import androidx.compose.material.icons.filled.CheckCircle
import androidx.compose.material.icons.filled.ArrowDownward
import androidx.compose.material.icons.filled.ArrowUpward
import androidx.compose.material.icons.filled.Favorite
import androidx.compose.material.icons.filled.FavoriteBorder
import androidx.compose.material.icons.filled.Person
import androidx.compose.material.icons.filled.PhoneAndroid
import androidx.compose.material.icons.filled.RemoveCircleOutline
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.SkipNext
import androidx.compose.material.icons.filled.Speaker
import androidx.compose.material.icons.filled.Wifi
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.ListItem
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.ui.Alignment
import androidx.compose.ui.text.style.TextOverflow
import com.melody.next.engine.EngineList
import com.melody.next.engine.LibraryEntry
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun ActionSheet(vm: MainViewModel, target: Target) {
    val tracks = target as? Target.Tracks
    val single = tracks?.tracks?.singleOrNull()
    val queued = tracks?.queued
    // Another engine's list, or a queue there: its paths are that engine's,
    // so only edits addressed to that engine are offered.
    val elsewhere = tracks?.from?.engine != null || (queued != null && queued.engine !== vm.client)
    val playable = !elsewhere && queued == null
    ModalBottomSheet(onDismissRequest = vm::doneActing) {
        Column(Modifier.navigationBarsPadding().verticalScroll(rememberScrollState())) {
            Text(target.title, style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.Bold,
                maxLines = 1, overflow = TextOverflow.Ellipsis,
                modifier = Modifier.padding(horizontal = 24.dp, vertical = 8.dp))
            if (playable) {
                SheetAction(Icons.Default.PlayArrow, "Play", "Replace the queue") { vm.perform(MainViewModel.Action.Play, target) }
                SheetAction(Icons.Default.SkipNext, "Play next", "First in Up Next") { vm.perform(MainViewModel.Action.PlayNext, target) }
                SheetAction(Icons.AutoMirrored.Filled.PlaylistAdd, "Add to Up Next", "After what is waiting") {
                    vm.perform(MainViewModel.Action.UpNext, target)
                }
                SheetAction(Icons.AutoMirrored.Filled.QueueMusic, "Add to the queue", "At its end") {
                    vm.perform(MainViewModel.Action.Append, target)
                }
            }
            if (!elsewhere) {
                SheetAction(Icons.AutoMirrored.Filled.PlaylistPlay, "Add to a playlist…") { vm.chooseList(target) }
                if (single != null) FavouriteAction(vm, single)
                if (single != null && tracks.inAlbum.not()) {
                    SheetAction(Icons.Default.Album, "Go to the album") { vm.doneActing(); vm.openAlbumOf(single.key) }
                }
                val artist = (target as? Target.Album)?.album?.artist ?: single?.artist
                if (!artist.isNullOrEmpty()) {
                    SheetAction(Icons.Default.Person, "Go to $artist") { vm.doneActing(); vm.openArtist(artist) }
                }
            }
            tracks?.from?.let { from ->
                val index = vm.listEntries.indexOfFirst { it.entry == from.entries.singleOrNull() }
                if (index > 0) SheetAction(Icons.Default.ArrowUpward, "Move up") { vm.editListEntries(from, -1) }
                if (index in 0 until vm.listEntries.lastIndex) {
                    SheetAction(Icons.Default.ArrowDownward, "Move down") { vm.editListEntries(from, 1) }
                }
                SheetAction(Icons.Default.RemoveCircleOutline, "Remove from ${from.list.name}") { vm.editListEntries(from) }
            }
            if (queued != null) {
                SheetAction(Icons.Default.RemoveCircleOutline, if (queued.upNext) "Take out of Up Next" else "Remove from the queue") {
                    vm.doneActing()
                    if (queued.upNext) vm.removeRequest(queued.engine, queued.entry) else vm.removeFromQueue(queued.engine, queued.entry)
                }
            }
        }
    }
}

/** A favourite, or not: asked of the engine as the sheet opens. */
@Composable
private fun FavouriteAction(vm: MainViewModel, track: LibraryEntry) {
    var favourite by remember(track.key) { mutableStateOf<Boolean?>(null) }
    LaunchedEffect(track.key) { favourite = vm.favorite(track.key) }
    val known = favourite ?: return
    val title = track.title.ifEmpty { track.label }
    SheetAction(
        if (known) Icons.Default.Favorite else Icons.Default.FavoriteBorder,
        if (known) "Remove from favourites" else "Add to favourites",
    ) { vm.setFavorite(track.key, title, !known) }
}

@Composable
private fun SheetAction(icon: ImageVector, title: String, detail: String? = null, onClick: () -> Unit) {
    ListItem(
        leadingContent = { Icon(icon, null) },
        headlineContent = { Text(title, maxLines = 1, overflow = TextOverflow.Ellipsis) },
        supportingContent = detail?.let { { Text(it) } },
        modifier = Modifier.clickable(onClick = onClick),
    )
}

/** Which of the main engine's lists to add to, or a new one. */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun AddToListSheet(vm: MainViewModel, target: Target) {
    val lists by produceState<List<EngineList>?>(null) { value = runCatching { vm.mainLists() }.getOrDefault(emptyList()) }
    var naming by remember { mutableStateOf(false) }
    ModalBottomSheet(onDismissRequest = vm::doneChoosingList) {
        Column(Modifier.navigationBarsPadding().verticalScroll(rememberScrollState())) {
            Text("Add ${target.title} to", style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.Bold,
                maxLines = 1, overflow = TextOverflow.Ellipsis,
                modifier = Modifier.padding(horizontal = 24.dp, vertical = 8.dp))
            SheetAction(Icons.Default.Add, "New playlist…") { naming = true }
            when (val shown = lists) {
                null -> Box(Modifier.fillMaxWidth().padding(16.dp), contentAlignment = Alignment.Center) {
                    CircularProgressIndicator(strokeWidth = 2.dp)
                }
                else -> shown.forEach { list ->
                    ListItem(
                        leadingContent = { Icon(Icons.AutoMirrored.Filled.QueueMusic, null) },
                        headlineContent = { Text(list.name, maxLines = 1, overflow = TextOverflow.Ellipsis) },
                        supportingContent = { Text(tracksCount(list.tracks)) },
                        modifier = Modifier.clickable { vm.addToList(target, list) },
                    )
                }
            }
        }
    }
    if (naming) {
        NameDialog("New playlist", confirm = "Create", onDone = { name -> naming = false; vm.addToNewList(target, name) }) { naming = false }
    }
}

/** Where the engine plays: its own speakers, or an agent's. */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun OutputsSheet(vm: MainViewModel, onDismiss: () -> Unit) {
    // The followed engine's outputs: the one whose music this is.
    val engine by vm.app.followed.collectAsState()
    val knownOutputs by engine.outputs.collectAsState()
    val outputs = knownOutputs.filter { it.online || it.selected }
    val name = (engine.connection.collectAsState().value as? com.melody.next.engine.ConnectionState.Connected)?.name
    ModalBottomSheet(onDismissRequest = onDismiss) {
        Column(Modifier.navigationBarsPadding().verticalScroll(rememberScrollState())) {
            Text(name?.let { "Play $it on" } ?: "Play on", style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.Bold,
                modifier = Modifier.padding(horizontal = 24.dp, vertical = 8.dp))
            if (outputs.isEmpty()) {
                Text("No outputs", color = MaterialTheme.colorScheme.onSurfaceVariant, modifier = Modifier.padding(24.dp))
            }
            outputs.forEach { output ->
                ListItem(
                    leadingContent = {
                        Icon(
                            when {
                                output.local -> Icons.Default.Speaker
                                output.isThisPhone(vm.app.settings.speakerName) -> Icons.Default.PhoneAndroid
                                else -> Icons.Default.Wifi
                            },
                            null,
                        )
                    },
                    headlineContent = { Text(output.name) },
                    supportingContent = {
                        Text(
                            when {
                                !output.online -> "Offline"
                                output.local -> "The engine's own speakers"
                                output.isThisPhone(vm.app.settings.speakerName) -> "This phone"
                                else -> "Agent"
                            }
                        )
                    },
                    trailingContent = {
                        if (output.selected) Icon(Icons.Default.CheckCircle, "Playing here", tint = MaterialTheme.colorScheme.primary)
                    },
                    modifier = Modifier.clickable(enabled = output.online && !output.selected) {
                        engine.selectOutput(output.id)
                        onDismiss()
                    },
                )
            }
        }
    }
}
