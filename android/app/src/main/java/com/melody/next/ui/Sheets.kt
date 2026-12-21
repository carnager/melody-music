package com.melody.next.ui

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.PlaylistAdd
import androidx.compose.material.icons.automirrored.filled.PlaylistPlay
import androidx.compose.material.icons.automirrored.filled.QueueMusic
import androidx.compose.material.icons.filled.Add
import androidx.compose.material.icons.filled.Album
import androidx.compose.material.icons.filled.CheckCircle
import androidx.compose.material.icons.filled.Favorite
import androidx.compose.material.icons.filled.FavoriteBorder
import androidx.compose.material.icons.filled.MoreVert
import androidx.compose.material.icons.filled.Person
import androidx.compose.material.icons.filled.PhoneAndroid
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.RemoveCircleOutline
import androidx.compose.material.icons.filled.SkipNext
import androidx.compose.material.icons.filled.Speaker
import androidx.compose.material.icons.filled.Wifi
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.ListItem
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.melody.next.engine.EngineList
import com.melody.next.engine.LibraryEntry
import com.melody.next.engine.Output

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun ActionSheet(vm: MainViewModel, target: Target) {
    val tracks = target as? Target.Tracks
    val single = tracks?.tracks?.singleOrNull()
    val queued = tracks?.queued
    // Another engine's list, or a queue there: its paths are that engine's,
    // so only taking the row out is offered -- the rest would ask this one.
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
                SheetAction(Icons.AutoMirrored.Filled.PlaylistPlay, "Add to a list…") { vm.chooseList(target) }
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
                SheetAction(Icons.Default.RemoveCircleOutline, "Remove from ${from.list.name}") { vm.removeFromList(from) }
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
    val favourite by produceState<Boolean?>(null, track.key) { value = vm.favorite(track.key) }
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
            SheetAction(Icons.Default.Add, "A new list…") { naming = true }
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
        NameDialog("A new list", confirm = "Create", onDone = { name -> naming = false; vm.addToNewList(target, name) }) { naming = false }
    }
}

internal val Output.speakerLabel: String get() = if (online) name else "$name (offline)"

/** Where the engine plays: its own speakers, or an agent's. */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun OutputsSheet(vm: MainViewModel, onDismiss: () -> Unit) {
    // The followed engine's outputs: the one whose music this is.
    val engine by vm.app.followed.collectAsState()
    val known by engine.outputs.collectAsState()
    val outputs = known.filter(Output::showInSelector)
    val source = outputs.firstOrNull { it.selected }
    var review by remember(engine) { mutableStateOf<Pair<Output, Output>?>(null) }
    LaunchedEffect(outputs) {
        val (from, to) = review ?: return@LaunchedEffect
        if (source?.id != from.id || outputs.none { it.id == to.id && it.online }) review = null
    }
    fun choose(output: Output, control: Boolean, from: Output? = source) {
        engine.selectOutput(output, from, control)
        onDismiss()
    }

    ModalBottomSheet(onDismissRequest = onDismiss) {
        Column(Modifier.navigationBarsPadding().verticalScroll(rememberScrollState())) {
            Text("Speakers", style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.Bold,
                modifier = Modifier.padding(horizontal = 24.dp, vertical = 8.dp))
            if (outputs.isEmpty()) {
                Text("No speakers online", color = MaterialTheme.colorScheme.onSurfaceVariant, modifier = Modifier.padding(24.dp))
            }
            outputs.forEach { output ->
                val phone = output.isThisPhone(vm.app.settings.speakerName)
                var expanded by remember(output.id) { mutableStateOf(false) }
                ListItem(
                    leadingContent = {
                        Icon(when {
                            output.local -> Icons.Default.Speaker
                            phone -> Icons.Default.PhoneAndroid
                            else -> Icons.Default.Wifi
                        }, null)
                    },
                    headlineContent = { Text(output.speakerLabel) },
                    supportingContent = if (output.occupied || phone) ({
                        Text(output.description().ifEmpty { "This phone" }, maxLines = 1, overflow = TextOverflow.Ellipsis)
                    }) else null,
                    trailingContent = {
                        if (output.selected) {
                            Icon(Icons.Default.CheckCircle, "Controlling", tint = MaterialTheme.colorScheme.primary)
                        } else Box {
                            IconButton(onClick = { expanded = true }) {
                                Icon(Icons.Default.MoreVert, "Control ${output.name}")
                            }
                            DropdownMenu(expanded = expanded, onDismissRequest = { expanded = false }) {
                                DropdownMenuItem(text = { Text("Control this output") }, onClick = {
                                    expanded = false
                                    choose(output, true)
                                })
                            }
                        }
                    },
                    modifier = Modifier.clickable(enabled = !output.selected) {
                        if (source != null && source.occupied && output.occupied) review = source to output
                        else choose(output, output.occupied)
                    },
                )
            }
        }
    }
    review?.let { (from, to) ->
        AlertDialog(
            onDismissRequest = { review = null },
            title = { Text("${to.name} · ${to.description()}") },
            text = { Text("Moving here will pause this queue and leave it in ${from.name}. You can resume it there.") },
            confirmButton = { TextButton(onClick = { choose(to, true) }) { Text("Control ${to.name}") } },
            dismissButton = {
                Row {
                    TextButton(onClick = { review = null }) { Text("Cancel") }
                    TextButton(onClick = { choose(to, false, from) }) { Text("Move here") }
                }
            },
        )
    }
}

private fun Output.description() = when {
    !occupied -> ""
    track.isEmpty() -> "Queued tracks"
    status == "playing" -> track
    status == "paused" -> "Paused · $track"
    else -> "Queued · $track"
}
