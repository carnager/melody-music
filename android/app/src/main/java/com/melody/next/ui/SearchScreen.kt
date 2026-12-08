package com.melody.next.ui

import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Clear
import androidx.compose.material.icons.filled.Search
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.unit.dp

/**
 * Words against artists (their name), albums (artist, title, year) and
 * tracks (title, artists, album, year) -- the quick pick's matching. A tap
 * on an artist or an album opens it; on a track, plays it with its album
 * around it.
 */
@Composable
fun SearchScreen(vm: MainViewModel) {
    val focus = LocalFocusManager.current
    val engine by vm.app.followed.collectAsState()
    val state by engine.state.collectAsState()
    val here = engine === vm.client
    Column(Modifier.fillMaxSize()) {
        OutlinedTextField(
            value = vm.searchText,
            onValueChange = vm::search,
            placeholder = { Text("Artists, albums, tracks, years") },
            leadingIcon = { Icon(Icons.Default.Search, null) },
            trailingIcon = {
                if (vm.searchText.isNotEmpty()) IconButton(onClick = { vm.search("") }) { Icon(Icons.Default.Clear, "Clear") }
            },
            singleLine = true,
            keyboardOptions = KeyboardOptions(imeAction = ImeAction.Search),
            keyboardActions = KeyboardActions(onSearch = { focus.clearFocus() }),
            modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp),
        )
        if (vm.searching) LinearProgressIndicator(Modifier.fillMaxWidth())
        LazyColumn(Modifier.fillMaxSize()) {
            if (vm.foundArtists.isNotEmpty()) {
                item { Section("Artists") }
                items(vm.foundArtists, key = { "artist:" + it.key }) { artist ->
                    Box(Modifier.padding(horizontal = 20.dp)) {
                        ArtistRow(vm, artist) { focus.clearFocus(); vm.open(LibraryLevel.Albums(artist)) }
                    }
                }
            }
            if (vm.foundAlbums.isNotEmpty()) {
                item { Section("Albums") }
                items(vm.foundAlbums, key = { "album:" + it.key }) { album -> LibraryAlbumRow(vm, album) }
            }
            if (vm.foundTracks.isNotEmpty()) {
                item { Section("Tracks") }
                items(vm.foundTracks, key = { "track:" + it.key }) { track ->
                    Box(Modifier.padding(horizontal = 20.dp)) {
                        TrackRow(
                            number = 0,
                            title = track.title.ifEmpty { track.label },
                            subtitle = listOf(track.artist, track.album, track.year).filter { it.isNotEmpty() }.joinToString(" · "),
                            durationMs = track.durationMs,
                            playing = here && track.key == state.path,
                            moving = state.playing,
                            cover = { Cover(trackCover(track), 40.dp, corner = 6.dp) },
                            onClick = { vm.playInAlbum(track) },
                            onLongClick = { vm.act(Target.Tracks(listOf(track))) },
                        )
                    }
                }
            }
            if (vm.searchText.isNotBlank() && !vm.searching && vm.foundArtists.isEmpty() && vm.foundAlbums.isEmpty() && vm.foundTracks.isEmpty()) {
                item { Centered("Nothing found for “${vm.searchText}”") }
            }
        }
    }
}
