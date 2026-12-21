package com.melody.next.ui

import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.lifecycle.ViewModel
import androidx.lifecycle.viewModelScope
import com.melody.next.MelodyApp
import com.melody.next.engine.ConnectionState
import com.melody.next.engine.DynamicRule
import com.melody.next.engine.EngineClient
import com.melody.next.engine.EngineList
import com.melody.next.engine.Endpoint
import com.melody.next.engine.EntryKind
import com.melody.next.engine.LibraryEntry
import com.melody.next.engine.ListEntry
import com.melody.next.engine.QueueEntry
import com.melody.next.engine.toQueueEntry
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.collectLatest
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.flow.map
import kotlinx.coroutines.launch

/** Where the library is: its levels, as a back stack. */
sealed interface LibraryLevel {
    data object Artists : LibraryLevel
    /** Newest first, across the whole library. */
    data object Latest : LibraryLevel
    /** The albums played last, newest first. */
    data object Played : LibraryLevel
    data class Albums(val artist: LibraryEntry) : LibraryLevel
    data class Tracks(val album: LibraryEntry) : LibraryLevel
    /** Albums kept on the phone: there with no engine in reach. */
    data object Offline : LibraryLevel
    /** The engine's lists, and one of them. */
    data object Lists : LibraryLevel
    /** `engine`: one of the other engines'; null, the main one's. */
    data class ListPage(val list: EngineList, val engine: Endpoint? = null) : LibraryLevel
    data class OfflineAlbum(val key: String) : LibraryLevel
}

/** The library's ways in, in the order its tabs show them. */
val topLevels = listOf(LibraryLevel.Artists, LibraryLevel.Latest, LibraryLevel.Played, LibraryLevel.Lists, LibraryLevel.Offline)

/** A list some tracks were picked from: what "Remove from this list" takes them out of. */
data class FromList(val list: EngineList, val engine: Endpoint?, val entries: List<String>)

/** A row of the queue or of Up Next, on the engine it is on. */
data class Queued(val engine: EngineClient, val entry: QueueEntry, val upNext: Boolean)

/** What an action applies to: an album, or some tracks. */
sealed interface Target {
    val title: String
    data class Album(val album: LibraryEntry) : Target {
        override val title get() = album.album.ifEmpty { album.label }
    }
    data class Tracks(
        val tracks: List<LibraryEntry>,
        val albumArtist: String = "",
        /** Picked from a list, not from the library. */
        val from: FromList? = null,
        /** Picked from its own album's page: "Go to album" would go nowhere. */
        val inAlbum: Boolean = false,
        /** A row of an engine's queue or Up Next, which "Remove" takes out. */
        val queued: Queued? = null,
    ) : Target {
        override val title get() = tracks.singleOrNull()?.let { it.title.ifEmpty { it.label } } ?: "${tracks.size} tracks"
    }
}

/** Where a library page was opened from: back returns there. */
enum class Origin { Library, Search, Queue }

/** A list entry as a library track: what the actions take. */
fun ListEntry.toLibraryEntry() = LibraryEntry(
    kind = EntryKind.Track, key = path, label = title, artist = artist, album = album, title = title, date = "",
    tracks = 1, albums = 0, trackNumber = 0, ratingHash = "", rating = 0, added = 0, durationMs = durationMs,
)

/** A queue entry as a library track, for the same. */
fun QueueEntry.toLibraryEntry() = LibraryEntry(
    kind = EntryKind.Track, key = path, label = title, artist = artist, album = album, title = title, date = date,
    tracks = 1, albums = 0, trackNumber = 0, ratingHash = "", rating = 0, added = 0, durationMs = durationMs,
)

class MainViewModel : ViewModel() {
    val app = MelodyApp.instance
    val client = app.client
    var speakerSheet by mutableStateOf<EngineClient?>(null)

    // --- Where the screen is ---
    /** The library's home shows search -- its field has been tapped. */
    var searchOpen by mutableStateOf(false)
    /** Now Playing is open over everything. */
    var nowPlaying by mutableStateOf(false)
    /** The queue is open, over Now Playing when it was opened from there. */
    var queueOpen by mutableStateOf(false)

    // --- The library ---
    val levels = mutableStateListOf<LibraryLevel>(LibraryLevel.Artists)
    /** Where each level beyond the first was opened from: back returns there. */
    private val origins = mutableListOf<Origin>()
    val level: LibraryLevel get() = levels.last()
    var entries by mutableStateOf<List<LibraryEntry>>(emptyList())
        private set
    /** More of the newest albums there are to ask for. */
    var more by mutableStateOf(false)
        private set
    var loading by mutableStateOf(false)
        private set
    var libraryError by mutableStateOf("")
        private set
    private var loadingJob: Job? = null

    /** One engine's lists, under its name. `engine` null: the main one. */
    data class ListGroup(
        val name: String,
        val engine: Endpoint?,
        val lists: List<EngineList>,
        val problem: String = "",
    )

    /** Every engine's lists: the main one's first, then the others'. */
    var listGroups by mutableStateOf<List<ListGroup>>(emptyList())
        private set
    /** The main engine's dynamic playlists. */
    var dynamicRules by mutableStateOf<List<DynamicRule>>(emptyList())
        private set
    var listEntries by mutableStateOf<List<ListEntry>>(emptyList())
        private set

    /** The connection a list's engine is reached by: the main one's, or another's. */
    fun clientFor(engine: Endpoint?): EngineClient? =
        if (engine == null) client
        else app.otherClients.value.getOrNull(app.settings.otherEngines.indexOf(engine))

    private fun nameOf(connection: EngineClient, fallback: String): String =
        (connection.connection.value as? ConnectionState.Connected)?.name ?: fallback

    // --- Search ---
    var searchText by mutableStateOf("")
        private set
    var foundArtists by mutableStateOf<List<LibraryEntry>>(emptyList())
        private set
    var foundAlbums by mutableStateOf<List<LibraryEntry>>(emptyList())
        private set
    var foundTracks by mutableStateOf<List<LibraryEntry>>(emptyList())
        private set
    var searching by mutableStateOf(false)
        private set
    private var searchJob: Job? = null

    /** The action sheet's subject, when it is open. */
    var acting by mutableStateOf<Target?>(null)
        private set
    /** What "Add to list" was asked for, while its sheet is open. */
    var addingToList by mutableStateOf<Target?>(null)
        private set

    /** What to say at the foot of the screen, and how to take it back, if it can be. */
    var message by mutableStateOf<String?>(null)
        private set
    var undo by mutableStateOf<(() -> Unit)?>(null)
        private set

    init {
        // A connection made -- or made again, to another engine -- starts
        // the library afresh; what was shown belongs to the old one.
        viewModelScope.launch {
            client.connection
                .map { (it as? ConnectionState.Connected)?.name }
                .distinctUntilChanged()
                .collect { name ->
                    if (name != null) {
                        app.covers.forgetMissing()
                        reload()
                        if (searchText.isNotBlank()) search(searchText)
                    }
                }
        }
        viewModelScope.launch { client.problems.collect { say(it) } }
        // A list changed anywhere -- a window saved it, another phone -- shows
        // as it is now, if it is what is open.
        viewModelScope.launch {
            client.listsChanged.collect { id -> listChanged(id) }
        }
        // The other engines' too, whichever are connected now -- and the list
        // of them shown again as each is reached, or the set of them changes.
        viewModelScope.launch {
            app.otherClients.collectLatest { others ->
                if (level == LibraryLevel.Lists) reload()
                kotlinx.coroutines.coroutineScope {
                    others.forEach { other ->
                        launch { other.problems.collect { say(it) } }
                        launch { other.listsChanged.collect { id -> listChanged(id) } }
                        launch {
                            other.connection.collect { state ->
                                if (state is ConnectionState.Connected && level == LibraryLevel.Lists) reload()
                            }
                        }
                    }
                }
            }
        }
        // A rating set anywhere shows on what is open.
        viewModelScope.launch {
            client.ratings.collect { change ->
                entries = entries.map { if (it.ratingHash == change.hash) it.copy(rating = change.rating) else it }
                levels.replaceAll { level ->
                    if (level is LibraryLevel.Tracks && level.album.ratingHash == change.hash) {
                        LibraryLevel.Tracks(level.album.copy(rating = change.rating))
                    } else {
                        level
                    }
                }
            }
        }
        viewModelScope.launch {
            app.offline.problems.collect { problem ->
                if (problem != null) {
                    say(problem)
                    app.offline.problems.value = null
                }
            }
        }
    }

    /** Something to say from a screen. */
    fun say(text: String?) {
        message = text
        undo = null
    }

    /** Something done that Undo takes back. */
    fun offerUndo(text: String, takeBack: () -> Unit) {
        message = text
        undo = takeBack
    }

    fun messageShown() {
        message = null
        undo = null
    }

    // --- Moving around ---

    /** A library page, shown wherever it was asked for; back returns there. */
    fun open(next: LibraryLevel) {
        // Another list's tracks are never shown under this one's name.
        if (next is LibraryLevel.ListPage) listEntries = emptyList()
        origins.add(
            when {
                queueOpen -> Origin.Queue
                searchOpen -> Origin.Search
                else -> Origin.Library
            },
        )
        levels.add(next)
        searchOpen = false
        queueOpen = false
        nowPlaying = false
        reload()
    }

    fun back(): Boolean {
        if (levels.size <= 1) return false
        levels.removeAt(levels.lastIndex)
        when (origins.removeLastOrNull()) {
            Origin.Search -> searchOpen = true
            Origin.Queue -> queueOpen = true
            else -> Unit
        }
        reload()
        return true
    }

    /** Back from search to the library, the words forgotten. */
    fun closeSearch() {
        searchOpen = false
        search("")
    }

    /** The library's ways in: artists, the newest albums, or what is kept here. */
    fun showTop(top: LibraryLevel) {
        levels.clear()
        origins.clear()
        levels.add(top)
        reload()
    }

    /** The album a file is on, opened -- from the player, a list, the queue. */
    fun openAlbumOf(path: String) = viewModelScope.launch {
        try {
            val album = client.query(EntryKind.Album, path = path, limit = 1).entries.firstOrNull()
            if (album == null) say("This track is not in the library") else open(LibraryLevel.Tracks(album))
        } catch (cancelled: CancellationException) {
            throw cancelled
        } catch (failure: Throwable) {
            say(failure.message)
        }
    }

    /** An artist's albums, found by name. */
    fun openArtist(name: String) = viewModelScope.launch {
        try {
            val artist = client.query(EntryKind.Artist, text = name, limit = 50).entries
                .firstOrNull { it.label.equals(name, ignoreCase = true) }
            if (artist == null) say("$name is not in the library") else open(LibraryLevel.Albums(artist))
        } catch (cancelled: CancellationException) {
            throw cancelled
        } catch (failure: Throwable) {
            say(failure.message)
        }
    }

    private fun listChanged(id: String) {
        val shown = level
        if (shown == LibraryLevel.Lists || (shown is LibraryLevel.ListPage && shown.list.id == id)) {
            reload()
        }
    }

    fun reload() {
        loadingJob?.cancel()
        val shown = level
        loadingJob = viewModelScope.launch {
            loading = true
            libraryError = ""
            try {
                when (shown) {
                    LibraryLevel.Lists -> {
                        val groups = mutableListOf(ListGroup(nameOf(client, "This engine"), null, client.lists()))
                        dynamicRules = runCatching { client.dynamicRules() }.getOrDefault(emptyList())
                        app.settings.otherEngines.forEachIndexed { index, endpoint ->
                            val other = app.otherClients.value.getOrNull(index) ?: return@forEachIndexed
                            groups += try {
                                ListGroup(nameOf(other, endpoint.host), endpoint, other.lists())
                            } catch (cancelled: CancellationException) {
                                throw cancelled
                            } catch (failure: Throwable) {
                                ListGroup(nameOf(other, endpoint.host), endpoint, emptyList(), failure.message ?: "not reached")
                            }
                        }
                        listGroups = groups
                    }
                    is LibraryLevel.ListPage -> {
                        val page = clientFor(shown.engine)?.playlist(shown.list.id)
                        listEntries = page?.second.orEmpty()
                        if (page != null && level == shown) levels[levels.lastIndex] = shown.copy(list = page.first)
                    }
                    else -> Unit
                }
                more = false
                entries = when (shown) {
                    LibraryLevel.Artists -> client.query(EntryKind.Artist, limit = 20_000).entries
                    LibraryLevel.Latest -> client.query(EntryKind.Album, newestFirst = true, limit = PAGE).also { more = it.more }.entries
                    LibraryLevel.Played -> client.recentlyPlayed()
                    is LibraryLevel.Albums -> client.query(EntryKind.Album, artist = shown.artist.key, limit = 2_000).entries
                    is LibraryLevel.Tracks -> client.tracksOf(shown.album)
                    // Kept on the phone: read from there, not asked for.
                    LibraryLevel.Offline, is LibraryLevel.OfflineAlbum -> emptyList()
                    LibraryLevel.Lists, is LibraryLevel.ListPage -> emptyList()
                }
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                entries = emptyList()
                libraryError = failure.message ?: "the library could not be read"
            } finally {
                loading = false
            }
        }
    }

    /** The next page of the newest albums, as the grid nears its end. */
    fun loadMore() {
        if (!more || loading || level != LibraryLevel.Latest) return
        loadingJob = viewModelScope.launch {
            loading = true
            try {
                val page = client.query(EntryKind.Album, newestFirst = true, offset = entries.size, limit = PAGE)
                entries = entries + page.entries
                more = page.more
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                more = false
                say(failure.message)
            } finally {
                loading = false
            }
        }
    }

    /** Artists, albums by their artist, title or year, and tracks by theirs -- as the quick pick finds them. */
    fun search(text: String) {
        searchText = text
        searchJob?.cancel()
        if (text.isBlank()) {
            foundArtists = emptyList()
            foundAlbums = emptyList()
            foundTracks = emptyList()
            searching = false
            return
        }
        searchJob = viewModelScope.launch {
            delay(250)
            searching = true
            try {
                // The engine finds an artist by their albums' words too; only
                // those whose own name has every word are shown as artists.
                val words = text.lowercase().split(Regex("\\s+")).filter { it.isNotEmpty() }
                foundArtists = client.query(EntryKind.Artist, text = text, limit = 100).entries
                    .filter { artist -> words.all { it in artist.label.lowercase() } }
                    .take(12)
                foundAlbums = client.query(EntryKind.Album, text = text, limit = 50).entries
                foundTracks = client.query(EntryKind.Track, text = text, limit = 100).entries
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                say(failure.message)
            } finally {
                searching = false
            }
        }
    }

    // --- Actions ---

    fun act(on: Target) {
        acting = on
    }

    fun doneActing() {
        acting = null
    }

    fun chooseList(on: Target) {
        acting = null
        addingToList = on
    }

    fun doneChoosingList() {
        addingToList = null
    }

    enum class Action { Play, PlayNext, UpNext, Append }

    fun perform(action: Action, on: Target) {
        acting = null
        viewModelScope.launch {
            val entries = try {
                entriesOf(on)
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                say(failure.message)
                return@launch
            }
            when (action) {
                Action.Play -> replaceAndPlay(entries, 0, on.title)
                Action.PlayNext -> client.request(entries, first = true)
                Action.UpNext -> client.request(entries, first = false)
                Action.Append -> client.append(entries)
            }
            when (action) {
                Action.PlayNext -> say("${on.title}: plays next")
                Action.UpNext -> say("${on.title}: added to Up Next")
                Action.Append -> say("${on.title}: added to the queue")
                Action.Play -> Unit
            }
        }
    }

    /** A tapped track plays in its album, from where it is. */
    fun playFrom(tracks: List<LibraryEntry>, index: Int, albumArtist: String) {
        replaceAndPlay(tracks.map { it.toQueueEntry(albumArtist) }, index, null)
    }

    /**
     * The queue replaced, and played from `index`. What was there can be put
     * back -- unless it was these same tracks, played again from elsewhere.
     */
    private fun replaceAndPlay(entries: List<QueueEntry>, index: Int, title: String?) {
        val before = client.snapshot()
        app.playOn(client)
        client.play(entries, startAt = index)
        val same = before.queue.map { it.path } == entries.map { it.path }
        if (before.queue.isNotEmpty() && !same) {
            offerUndo(title?.let { "Playing $it" } ?: "The queue was replaced") { client.restore(before) }
        }
    }

    /** A track found on its own plays in its album, from where it is there. */
    fun playInAlbum(track: LibraryEntry) {
        viewModelScope.launch {
            try {
                val album = client.query(EntryKind.Album, path = track.key, limit = 1).entries.firstOrNull()
                val tracks = album?.let { client.tracksOf(it) }.orEmpty()
                val index = tracks.indexOfFirst { it.key == track.key }
                if (album == null || index < 0) {
                    playFrom(listOf(track), 0, track.artist)
                } else {
                    playFrom(tracks, index, album.artist)
                }
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                say(failure.message)
            }
        }
    }

    /** Everything by an artist, in the library's order or shuffled. */
    fun playArtist(artist: LibraryEntry, shuffle: Boolean) {
        viewModelScope.launch {
            try {
                val tracks = client.tracksBy(artist)
                if (tracks.isEmpty()) return@launch
                val entries = tracks.map { it.toQueueEntry() }
                replaceAndPlay(if (shuffle) entries.shuffled() else entries, 0, artist.label)
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                say(failure.message)
            }
        }
    }

    /** Asks the engine to fetch or refresh one artist's photo. */
    fun fetchArtistImage(artist: LibraryEntry) {
        val name = artist.artist.ifEmpty { artist.label }.trim()
        if (name.isEmpty()) return
        viewModelScope.launch {
            try {
                say("Fetching image for $name…")
                val found = client.fetchArtistImage(name, force = true)
                if (found) {
                    app.covers.forgetArtist(name)
                    say("Updated image for $name")
                } else {
                    say("No artist image found for $name")
                }
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                say(failure.message ?: "Could not fetch artist image")
            }
        }
    }

    /** A playlist played on the engine it is on -- another engine's list plays there. */
    fun playList(list: EngineList, engine: Endpoint?, entry: String? = null) {
        val owner = clientFor(engine) ?: return
        val before = owner.snapshot()
        app.playOn(owner)
        owner.playList(list.id, entry)
        if (before.queue.isNotEmpty() && entry == null) offerUndo("Playing ${list.name}") { owner.restore(before) }
    }

    fun playDynamic(rule: DynamicRule) {
        val before = client.snapshot()
        app.playOn(client)
        client.playDynamic(rule.id)
        val what = if (rule.fromLastFm) "${rule.name}: asking Last.fm…" else "Playing ${rule.name}"
        if (before.queue.isNotEmpty()) offerUndo(what) { client.restore(before) } else say(what.takeIf { rule.fromLastFm })
    }

    private suspend fun entriesOf(on: Target): List<QueueEntry> = when (on) {
        is Target.Album -> client.tracksOf(on.album).map { it.toQueueEntry(on.album.artist) }
        is Target.Tracks -> on.tracks.map { it.toQueueEntry(on.albumArtist.ifEmpty { it.artist }) }
    }

    private suspend fun pathsOf(on: Target): List<String> = when (on) {
        is Target.Album -> client.tracksOf(on.album).map { it.key }
        is Target.Tracks -> on.tracks.map { it.key }
    }

    // --- The queue ---

    fun removeFromQueue(engine: EngineClient, entry: QueueEntry) {
        val playback = engine.playback
        val before = engine.queue.value
        val playlist = engine.state.value.listId
        engine.removeFromQueue(entry.entry)
        offerUndo("${entry.title}: removed") {
            if (engine.playback == playback && engine.state.value.listId == playlist &&
                engine.queue.value.map { it.entry } == before.map { it.entry }.filterNot { it == entry.entry }
            ) engine.replaceQueue(before)
        }
    }

    fun clearQueue(engine: EngineClient) {
        val before = engine.snapshot()
        engine.clearQueue()
        offerUndo("The queue was cleared") { engine.restore(before) }
    }

    fun removeRequest(engine: EngineClient, entry: QueueEntry) {
        val playback = engine.playback
        val before = engine.upNext.value
        engine.removeRequest(entry.entry)
        offerUndo("${entry.title}: taken out of Up Next") { if (engine.playback == playback) engine.restoreRequests(before) }
    }

    fun clearRequests(engine: EngineClient) {
        val playback = engine.playback
        val before = engine.upNext.value
        engine.clearRequests()
        offerUndo("Up Next was cleared") { if (engine.playback == playback) engine.restoreRequests(before) }
    }

    /** The queue kept as a saved list on its engine. */
    fun saveQueue(engine: EngineClient, name: String) {
        val paths = engine.queue.value.map { it.path }
        val id = engine.state.value.listId
        viewModelScope.launch {
            try {
                val list = if (id.isEmpty()) null else engine.playlist(id).first
                if (list != null && !list.saved) engine.saveList(list, name)
                else engine.createList(name, paths, saved = true)
                say("Saved as $name")
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                say(failure.message)
            }
        }
    }

    // --- Lists ---

    /** The main engine's playlists, for choosing one to add to. */
    suspend fun mainLists(): List<EngineList> = client.lists()

    fun addToList(on: Target, list: EngineList) {
        addingToList = null
        viewModelScope.launch {
            try {
                client.addToList(list.id, pathsOf(on))
                say("${on.title}: added to ${list.name}")
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                say(failure.message)
            }
        }
    }

    fun addToNewList(on: Target, name: String) {
        addingToList = null
        viewModelScope.launch {
            try {
                client.createList(name, pathsOf(on))
                say("${on.title}: added to $name")
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                say(failure.message)
            }
        }
    }

    fun editListEntries(from: FromList, moveBy: Int = 0) {
        acting = null
        if ((level as? LibraryLevel.ListPage)?.list != from.list) {
            say("The playlist changed. Check it before editing again.")
            return
        }
        val moving = moveBy != 0
        val after = if (moving) {
            val index = listEntries.indexOfFirst { it.entry == from.entries.singleOrNull() }
            val destination = index + moveBy
            if (index < 0 || destination !in listEntries.indices) return
            // After removing the source, moving down lands after the old
            // destination. Moving up lands after its predecessor.
            listEntries.getOrNull(if (moveBy > 0) destination else destination - 1)?.entry
        } else null
        val owner = clientFor(from.engine) ?: return
        viewModelScope.launch {
            try {
                owner.editListEntries(from.list, from.entries, moving, after)
                if ((level as? LibraryLevel.ListPage)?.list?.id == from.list.id) reload()
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                say(failure.message)
            }
        }
    }

    fun createPlaylist(engine: Endpoint?, name: String) {
        val owner = clientFor(engine) ?: return
        viewModelScope.launch {
            try {
                val created = owner.createList(name, emptyList())
                open(LibraryLevel.ListPage(created, engine))
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                say(failure.message)
            }
        }
    }

    fun savePlaylist(list: EngineList, engine: Endpoint?) {
        val owner = clientFor(engine) ?: return
        viewModelScope.launch {
            try {
                owner.saveList(list)
                reload()
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                say(failure.message)
            }
        }
    }

    fun renameList(list: EngineList, engine: Endpoint?, name: String) {
        val owner = clientFor(engine) ?: return
        viewModelScope.launch {
            try {
                owner.renameList(list, name)
                levels.replaceAll { if (it is LibraryLevel.ListPage && it.list.id == list.id) it.copy(list = it.list.copy(name = name)) else it }
                reload()
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                say(failure.message)
            }
        }
    }

    fun deleteList(list: EngineList, engine: Endpoint?) {
        val owner = clientFor(engine) ?: return
        viewModelScope.launch {
            try {
                owner.deleteList(list)
                if ((level as? LibraryLevel.ListPage)?.list?.id == list.id) back() else reload()
                say("${list.name} was deleted")
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                say(failure.message)
            }
        }
    }

    // --- Ratings and favourites ---

    fun rateAlbum(album: LibraryEntry, rating: Int) = rate(album.ratingHash, true, rating) {
        levels.replaceAll { level ->
            if (level is LibraryLevel.Tracks && level.album.key == album.key) LibraryLevel.Tracks(album.copy(rating = rating)) else level
        }
    }

    fun rateTrack(track: LibraryEntry, rating: Int) = rate(track.ratingHash, false, rating) {
        entries = entries.map { if (it.key == track.key) it.copy(rating = rating) else it }
    }

    private fun rate(hash: String, album: Boolean, rating: Int, shown: () -> Unit) {
        if (hash.isEmpty()) {
            say("The library has no rating key for this yet")
            return
        }
        viewModelScope.launch {
            try {
                client.setRating(hash, album, rating)
                shown()
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                say(failure.message)
            }
        }
    }

    /** Whether a file is a favourite on the main engine; null when it cannot say. */
    suspend fun favorite(path: String): Boolean? = runCatching { client.favorite(path) }.getOrNull()

    fun setFavorite(path: String, title: String, favorite: Boolean) {
        acting = null
        viewModelScope.launch {
            try {
                client.setFavorite(path, favorite)
                say(if (favorite) "$title: a favourite" else "$title: no longer a favourite")
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                say(failure.message)
            }
        }
    }

    private companion object {
        /** Newest albums asked for at a time. */
        const val PAGE = 120
    }
}
