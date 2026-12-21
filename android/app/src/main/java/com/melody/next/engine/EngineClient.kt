package com.melody.next.engine

import android.os.SystemClock
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.TimeoutCancellationException
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import org.json.JSONArray
import org.json.JSONObject
import java.io.IOException
import java.util.UUID

sealed interface ConnectionState {
    data object Idle : ConnectionState
    data class Connecting(val endpoint: Endpoint, val lastError: String = "") : ConnectionState
    /** [notice]: what the engine's version means for working with it, if anything. */
    data class Connected(val endpoint: Endpoint, val name: String, val notice: String = "") : ConnectionState
    /** Refused -- a wrong password, another protocol -- and not retried until changed. */
    data class Refused(val endpoint: Endpoint, val reason: String) : ConnectionState
}

data class LibraryPage(val entries: List<LibraryEntry>, val more: Boolean)

/**
 * The phone's view of one engine. The engine owns the queue, Up Next and
 * playback; this mirrors them -- from the state it is sent and the events it
 * hears -- and turns what the user does into requests. Nothing is decided
 * here that the engine decides.
 */
/** The protocol level that brought favourites. */
const val FAVORITES_LEVEL = 20

/** The level from which dynamic playlists are the engine's. */
const val DYNAMIC_LEVEL = 29

/** The level that brought library artist artwork and fetch jobs. */
const val ARTIST_ARTWORK_LEVEL = 43

class EngineClient(
    private val scope: CoroutineScope,
    private val clock: () -> Long = { SystemClock.elapsedRealtime() },
    /** Engines on this network, to reach this one the nearer way. */
    private val nearby: Nearby = Nearby(),
) {
    private val _connection = MutableStateFlow<ConnectionState>(ConnectionState.Idle)
    private val _state = MutableStateFlow(PlaybackState())
    private val _queue = MutableStateFlow<List<QueueEntry>>(emptyList())
    private val _upNext = MutableStateFlow<List<QueueEntry>>(emptyList())
    private val _playing = MutableStateFlow<QueueEntry?>(null)
    private val _outputs = MutableStateFlow<List<Output>>(emptyList())
    private val _problems = MutableSharedFlow<String>(extraBufferCapacity = 8)
    private val _ratings = MutableSharedFlow<RatingChange>(extraBufferCapacity = 16)
    private val _listsChanged = MutableSharedFlow<String>(extraBufferCapacity = 16)
    private val _artistImageChanged = MutableSharedFlow<String>(extraBufferCapacity = 16)
    private val _jobFinished = MutableSharedFlow<JSONObject>(extraBufferCapacity = 16)

    val connection: StateFlow<ConnectionState> = _connection
    val state: StateFlow<PlaybackState> = _state
    val queue: StateFlow<List<QueueEntry>> = _queue
    val upNext: StateFlow<List<QueueEntry>> = _upNext
    /**
     * The entry playing: found in the queue or Up Next, or -- a track from Up
     * Next, which leaves Up Next as it starts -- as the engine describes it.
     * Null only when nothing plays. What the player and the notification show.
     */
    val playing: StateFlow<QueueEntry?> = _playing
    val outputs: StateFlow<List<Output>> = _outputs
    /** Something asked for that failed, said for a person. */
    val problems: SharedFlow<String> = _problems
    /** A rating set on the engine, by any client: this one, the desktop app, a script. */
    val ratings: SharedFlow<RatingChange> = _ratings
    /** A list on the engine was written or deleted, by anyone: its id. */
    val listsChanged: SharedFlow<String> = _listsChanged
    /** An artist's photo was cached or saved on the engine: the artist's name. */
    val artistImageChanged: SharedFlow<String> = _artistImageChanged

    private val _engineId = MutableStateFlow<String?>(null)
    /**
     * The engine's id, as its engine.info gives it: known from the last
     * time, or learnt on connecting -- what it is found by on this network.
     */
    val engineId: StateFlow<String?> = _engineId

    private val _level = MutableStateFlow(0)
    /** The engine's protocol level, from engine.info: what it can be asked. */
    val level: StateFlow<Int> = _level

    @Volatile private var control: EngineConnection? = null
    @Volatile private var covers: EngineConnection? = null
    private val coversOpening = Mutex()
    private var session: Job? = null
    private var endpoint: Endpoint? = null
    var playback = "main"
        private set
    private enum class SpeakerChoice { Pending, Automatic, Explicit }
    private var speakerChoice = SpeakerChoice.Pending
    val speakerChosen get() = speakerChoice == SpeakerChoice.Explicit
    private var changingOutput = false
    private var queueRevision = -1L
    private var requestsRevision = -1L

    /**
     * Connects, and keeps reconnecting until told otherwise -- at `to`, or
     * where the engine with `id` is found on this network.
     */
    fun connect(to: Endpoint, id: String? = null) {
        session?.cancel()
        if (id?.let { it != _engineId.value } ?: (endpoint?.sameAddress(to) != true)) {
            playback = "main"
            speakerChoice = SpeakerChoice.Pending
            _outputs.value = emptyList()
        }
        if (endpoint?.sameAddress(to) != true || id != null) _engineId.value = id
        endpoint = to
        covers?.close()
        covers = null
        session = scope.launch { run(to) }
    }

    fun disconnect() {
        session?.cancel()
        session = null
        control?.close()
        covers?.close()
        control = null
        covers = null
        _connection.value = ConnectionState.Idle
    }

    /** Asks again at once: back in the foreground, or the network changed. */
    fun reconnectNow() {
        val current = endpoint ?: return
        if (control?.isOpen != true) connect(current)
    }

    /**
     * The phone changed networks: a connection made the nearer way is made
     * again -- left home, the engine is not there any more.
     */
    fun networkChanged() {
        val saved = endpoint ?: return
        val reached = engineEndpoint() ?: return
        if (!reached.sameAddress(saved)) control?.close()
    }

    private suspend fun run(to: Endpoint) {
        var lastError = ""
        while (true) {
            _connection.value = ConnectionState.Connecting(to, lastError)
            var switching = false
            try {
                val (via, opened) = nearby.reach(to, _engineId.value, CONNECT_TIMEOUT_MS) { at, timeoutMs ->
                    EngineConnection.open(at, scope, timeoutMs)
                }
                control = opened
                val listening = scope.launch { opened.events.collect { handle(it) } }
                var nearer: Job? = null
                try {
                    val info = opened.call("engine.info")
                    val name = info.optString("name").ifEmpty { via.host }
                    info.optString("id").takeIf { it.isNotEmpty() }?.let { _engineId.value = it }
                    _level.value = info.optInt("level", 0)
                    // Another protocol is not used, nor asked again
                    // until the app is; an older engine is, and said so.
                    val verdict = ProtocolVersion.of(info, name)
                    if (verdict.incompatible) {
                        _connection.value = ConnectionState.Refused(via, verdict.message)
                        return
                    }
                    queueRevision = -1
                    requestsRevision = -1
                    sequence = 0
                    val state = try {
                        opened.call("playback.state", JSONObject().put("playback", playback))
                    } catch (failure: EngineError) {
                        if (failure.code != "not_found") throw failure
                        playback = "main"
                        opened.call("playback.state")
                    }
                    adoptState(state)
                    refreshOutputs()
                    _connection.value = ConnectionState.Connected(via, name, verdict.message)
                    lastError = ""
                    // Reached the long way, and the engine turns up here --
                    // come home: connected again, the nearer way.
                    if (via === to) {
                        nearer = scope.launch {
                            nearby.awaitNearer(to) { _engineId.value }
                            switching = true
                            opened.close()
                        }
                    }
                    val polling = scope.launch { keepTime(opened) }
                    val why = opened.awaitClosed()
                    polling.cancel()
                    lastError = if (switching) "" else why.message ?: "connection lost"
                } finally {
                    nearer?.cancel()
                    listening.cancel()
                    opened.close()
                }
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                lastError = failure.message ?: failure.javaClass.simpleName
                // A wrong password will not get better by asking again.
                if (failure is EngineError && failure.code == "unauthorized") {
                    _connection.value = ConnectionState.Refused(to, lastError)
                    return
                }
            }
            control = null
            if (!switching) delay(RETRY_MS)
        }
    }

    /**
     * The engine does not send position -- it moves continuously.
     * The clock here counts on from the last state; this corrects it now and
     * then, and notices a track ending on its own.
     */
    private suspend fun keepTime(connection: EngineConnection) {
        while (connection.isOpen) {
            delay(if (_state.value.playing) 5_000 else 15_000)
            try {
                adoptState(connection.call("playback.state", JSONObject().put("playback", playback)))
                if (_outputs.value.isEmpty()) refreshOutputs()
            } catch (unanswered: TimeoutCancellationException) {
                connection.close()
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (refused: EngineError) {
                // Answered, if not as hoped: still there.
            } catch (gone: Throwable) {
                // Unanswered: a network left behind breaks a connection
                // without closing it. Made again, the way there is now.
                connection.close()
            }
        }
    }

    private suspend fun handle(event: EngineEvent) {
        when (event.name) {
            "playback.changed" -> adoptState(event.data)
            "outputs.changed" -> adoptOutputs(event.data)
            "catalogue.rating_changed" -> event.data.optString("hash").takeIf { it.isNotEmpty() }?.let { hash ->
                _ratings.tryEmit(RatingChange(hash, event.data.optInt("rating")))
            }
            "list.changed" -> _listsChanged.tryEmit(event.data.optString("id"))
            "artist_image.changed" -> event.data.optString("artist").takeIf { it.isNotEmpty() }?.let { _artistImageChanged.tryEmit(it) }
            "job.finished" -> _jobFinished.tryEmit(event.data)
        }
    }

    /**
     * The engine's number of the state adopted last. States come as events,
     * as answers and as polls, so one made earlier can arrive later; it is
     * dropped rather than put back over a newer one. Per connection: an
     * engine started again counts from one. An engine without numbers: all taken.
     */
    private var sequence = 0L

    private suspend fun adoptState(json: JSONObject) {
        if (!json.has("status") || json.optString("playback", "main") != playback) return
        if (json.has("sequence")) {
            val made = json.optLong("sequence")
            if (made <= sequence) return
            sequence = made
        }
        val next = PlaybackState.from(json, clock())
        _state.value = next
        // The queue is fetched when it changed, anyone's change: the
        // revision says so, including another client's edit.
        if (next.queueRevision != queueRevision || next.requestsRevision != requestsRevision) {
            queueRevision = next.queueRevision
            requestsRevision = next.requestsRevision
            refreshQueue()
        } else {
            resolvePlaying()
        }
    }

    private suspend fun refreshQueue() {
        val connection = control ?: return
        val target = playback
        val revision = queueRevision to requestsRevision
        runCatching {
            val queue = connection.call("playback.queue", JSONObject().put("playback", target))
                .optJSONArray("entries").objects().map(::QueueEntry)
            val requests = connection.call("playback.requests", JSONObject().put("details", true).put("playback", target))
                .optJSONArray("entries").objects().map(::QueueEntry)
            if (connection !== control || playback != target || revision != (queueRevision to requestsRevision)) return
            _queue.value = queue
            _upNext.value = requests
        }
        resolvePlaying()
    }

    /** What plays, found or described (see [playing]). */
    private suspend fun resolvePlaying() {
        val target = playback
        val now = _state.value
        if (now.entry.isEmpty() || now.path.isEmpty()) {
            _playing.value = null
            return
        }
        val known = _queue.value.firstOrNull { it.entry == now.entry }
            ?: _upNext.value.firstOrNull { it.entry == now.entry }
        if (known != null) {
            _playing.value = known
            return
        }
        if (_playing.value?.entry == now.entry) return
        // Named by its file meanwhile, and should the engine not say more.
        _playing.value = QueueEntry(JSONObject().put("entry", now.entry).put("path", now.path))
        val described = runCatching {
            control?.call("playback.now_playing", JSONObject().put("playback", target))?.optJSONObject("track")
        }.getOrNull()
        if (target == playback && described != null && described.text("entry") == _state.value.entry) {
            _playing.value = QueueEntry.described(described)
        }
    }

    private fun adoptOutputs(answer: JSONObject) {
        _outputs.value = answer.optJSONArray("outputs").objects().map { json ->
            val output = Output.from(json)
            if (output.playback.isEmpty()) output else output.copy(selected = output.playback == playback)
        }
    }

    private suspend fun refreshOutputs() {
        val connection = control ?: return
        runCatching {
            val answer = connection.call("outputs.list")
            if (control === connection) adoptOutputs(answer)
        }
    }

    /** The engine's lists, saved ones first, each by name. */
    suspend fun lists(): List<EngineList> =
        call("list.all").optJSONArray("lists").objects().map(EngineList::from)
            .sortedWith(compareByDescending<EngineList> { it.saved }.thenBy { it.name.lowercase() })

    suspend fun playlist(id: String): Pair<EngineList, List<ListEntry>> {
        val list = call("list.get", JSONObject().put("id", id))
        return EngineList.from(list) to list.optJSONArray("items").objects().map(ListEntry::from)
    }

    /** The list becomes the queue and plays -- from the entry named, or its first. */
    fun playList(id: String, entry: String? = null) {
        val params = JSONObject().put("id", id)
        if (entry != null) params.put("entry", entry)
        command("list.play", params)
    }

    /** The engine's address as this phone reaches it: where its stream port is too. */
    fun engineHost(): String? = engineEndpoint()?.host

    /** The engine as this phone reached it, while connected. */
    fun engineEndpoint(): Endpoint? = (_connection.value as? ConnectionState.Connected)?.endpoint

    /** A request whose answer is wanted; throws when not connected or refused. */
    suspend fun call(method: String, params: JSONObject? = null): JSONObject {
        val connection = control ?: throw IOException("not connected to an engine")
        if (method.startsWith("playback.") || method in listOf("dynamic.play", "list.play", "favorites.toggle")) {
            val targeted = (params ?: JSONObject()).put("playback", playback)
            val current = _state.value
            if ((method == "playback.replace_queue" || method == "list.play" || method == "dynamic.play") &&
                current.queueSize == 0 && current.requests == 0 && current.entry.isEmpty()) {
                targeted.put("require_empty", true)
            }
            return connection.call(method, targeted)
        }
        return connection.call(method, params)
    }

    /**
     * A request made for its effect. A playback answer is the new state,
     * adopted at once rather than waiting for the event; a refusal is said.
     */
    private fun editPlayback(block: suspend (suspend (String, JSONObject?) -> JSONObject) -> Unit) {
        val target = playback
        val connection = control
        if (changingOutput) {
            _problems.tryEmit("Switching speakers, try again in a moment")
            return
        }
        if (speakerChoice == SpeakerChoice.Pending) speakerChoice = SpeakerChoice.Automatic
        scope.launch {
            if (target != playback || control !== connection) return@launch
            block { method, params ->
                if (target != playback || control !== connection) throw CancellationException("Playback switched")
                call(method, params)
            }
        }
    }

    fun command(method: String, params: JSONObject? = null, after: suspend () -> Unit = {}) {
        editPlayback { call ->
            try {
                adoptState(call(method, params))
                after()
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                _problems.tryEmit(failure.message ?: "the engine refused")
            }
        }
    }

    // --- Transport ---------------------------------------------------------

    fun playEntry(entry: String) = command("playback.play", JSONObject().put("entry", entry))

    fun togglePlay() {
        val current = _state.value
        when {
            current.playing -> command("playback.pause")
            current.status == "paused" -> command("playback.resume")
            current.entry.isNotEmpty() && _queue.value.any { it.entry == current.entry } -> playEntry(current.entry)
            _queue.value.isNotEmpty() -> playEntry(_queue.value.first().entry)
        }
    }

    fun next() = command("playback.next")
    fun previous() = command("playback.previous")
    fun stop() = command("playback.stop")
    fun seek(positionMs: Long) = command("playback.seek", JSONObject().put("position_ms", positionMs.coerceAtLeast(0)))
    fun setVolume(percent: Int) = command("playback.set_volume", JSONObject().put("percent", percent.coerceIn(0, 100)))

    fun setModes(change: JSONObject) = command("playback.set_modes", change)
    fun toggleRepeat() = setModes(JSONObject().put("repeat", !_state.value.modes.repeat))
    fun toggleRandom() = setModes(JSONObject().put("random", !_state.value.modes.random))

    /** "off", "track" or "album": the engine's, for every output it plays on. */
    fun setReplayGain(mode: String) = command("playback.set_replay_gain", JSONObject().put("mode", mode))
    fun cycleSingle() = setModes(JSONObject().put("single", (_state.value.modes.single + 1) % 3))
    fun cycleConsume() = setModes(JSONObject().put("consume", (_state.value.modes.consume + 1) % 3))

    /**
     * Once per engine, when the library first opens. True asks the user to
     * choose between several playing rooms. The agent can register after
     * the first outputs.list, so wait for it when the house is quiet.
     */
    fun chooseInitialSpeaker(phone: String?): Boolean {
        if (speakerChoice != SpeakerChoice.Pending || connection.value !is ConnectionState.Connected) return false
        val online = outputs.value.filter { it.online }
        if (online.isEmpty()) return false
        val playing = online.filter { it.status == "playing" }
        val here = online.firstOrNull { phone != null && it.isThisPhone(phone) }
        if (playing.isEmpty() && here == null && phone != null) return false
        speakerChoice = SpeakerChoice.Automatic
        val target = when {
            here?.status == "playing" -> here
            playing.size > 1 -> return true
            else -> playing.singleOrNull() ?: here
        }
        if (target != null) switchSpeaker(target, null)
        return false
    }

    /** Address this row's queue without adopting it or changing the sleep timer. */
    fun roomTransport(output: Output, stop: Boolean = false) {
        val connection = control ?: return
        if (!output.hasTransport || !output.online) return
        val method = when {
            stop -> "playback.stop"
            output.status == "playing" -> "playback.pause"
            else -> "playback.resume"
        }
        scope.launch {
            val current = outputs.value.firstOrNull { it.id == output.id }
            if (control !== connection || current?.online != true ||
                current.playback != output.playback || current.status != output.status) return@launch
            try {
                val answer = connection.call(method, JSONObject().put("playback", output.playback))
                if (control === connection && playback == output.playback) adoptState(answer)
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                _problems.tryEmit(failure.message ?: "Could not control ${output.name}")
            }
        }
    }

    /** Tapping a name only takes control. A move supplies the reviewed source. */
    fun selectOutput(output: Output, source: Output? = null) {
        speakerChoice = SpeakerChoice.Explicit
        switchSpeaker(output, source)
    }

    private fun switchSpeaker(output: Output, source: Output?) {
        val connection = control ?: return
        if (changingOutput || output.selected || !output.online) return
        changingOutput = true
        val params = JSONObject().put("id", output.id).put("playback", playback)
        if (source != null) {
            params.put("source", source.stamp)
            if (output.occupied) params.put("destination", output.stamp)
        }
        scope.launch {
            try {
                val result = connection.call(if (source == null) "outputs.control" else "outputs.select", params)
                val target = result.getString("playback")
                val state = connection.call("playback.state", JSONObject().put("playback", target))
                if (control !== connection) return@launch
                if (target != playback) {
                    playback = target
                    sequence = 0
                    queueRevision = -1
                    requestsRevision = -1
                    _queue.value = emptyList()
                    _upNext.value = emptyList()
                    _playing.value = null
                    _outputs.value = _outputs.value.map { it.copy(selected = it.playback == target) }
                }
                adoptState(state)
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                _problems.tryEmit(failure.message ?: "Could not switch speakers")
            } finally {
                changingOutput = false
                refreshOutputs()
            }
        }
    }

    fun pauseAtExpiry(): () -> Unit {
        val target = playback
        val owner = _engineId.value
        return {
            if (_engineId.value == owner) scope.launch {
                runCatching { control?.call("playback.pause", JSONObject().put("playback", target)) }
            }
        }
    }

    // --- The queue and Up Next ---------------------------------------------

    private fun entries(list: List<QueueEntry>) = JSONArray().apply { list.forEach { put(it.json) } }

    /**
     * Replaces the queue with these and plays one -- the first, or the track
     * tapped, with the rest of its album around it.
     */
    fun play(entries: List<QueueEntry>, startAt: Int = 0) = selectPlaylist(entries, startAt, start = true)

    private fun selectPlaylist(entries: List<QueueEntry>, startAt: Int, start: Boolean) {
        val first = entries.getOrNull(startAt) ?: return
        editPlayback { call ->
            try {
                val name = first.album.takeIf { it.isNotBlank() && entries.all { track -> track.album == it } }
                    ?: first.title.ifBlank { "Selection" }
                val list = call("list.save", JSONObject().put("kind", "working").put("name", name).put("items", entries(entries)))
                val params = JSONObject().put("id", list.getString("id")).put("start", start)
                if (start) params.put("entry", first.entry) else params.put("require_empty", true)
                call("list.play", params)
                adoptState(call("playback.state", null))
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                _problems.tryEmit(failure.message ?: "could not play")
            }
        }
    }

    /** After what is there, which keeps its identities: what plays, plays on. */
    fun append(entries: List<QueueEntry>) {
        if (_queue.value.isEmpty() && _state.value.listId.isEmpty()) {
            selectPlaylist(entries, 0, start = false)
        } else {
            replaceQueue(_queue.value + entries)
        }
    }

    /** Up Next: handed to the engine to hold, then asked for, first or last. */
    fun request(entries: List<QueueEntry>, first: Boolean) {
        if (entries.isEmpty()) return
        editPlayback { call ->
            try {
                val waiting = _upNext.value.map { it.entry }
                call("playback.enqueue", JSONObject().put("entries", entries(entries)))
                val asked = entries.map { it.entry }
                val order = if (first) asked + waiting else waiting + asked
                adoptState(call("playback.set_requests", JSONObject().put("entries", JSONArray(order))))
                refreshQueue()
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                _problems.tryEmit(failure.message ?: "could not add to Up Next")
            }
        }
    }

    fun replaceQueue(entries: List<QueueEntry>) {
        val id = _state.value.listId
        if (id.isEmpty()) {
            command("playback.replace_queue", JSONObject().put("entries", entries(entries)), after = { refreshQueue() })
            return
        }
        val before = _queue.value.map { it.entry }
        editPlayback { call ->
            try {
                val list = call("list.get", JSONObject().put("id", id))
                val current = list.optJSONArray("items").objects().map { it.text("entry") }
                if (before != current) {
                    // Consume can leave this speaker with only a subsequence
                    // of the playlist. Check that the view is still current.
                    val visible = before.toHashSet()
                    val live = call("playback.queue", null)
                    if (live.text("list") != id || live.optJSONArray("entries").objects().map { it.text("entry") } != before ||
                        current.filter { it in visible } != before
                    ) throw IOException("The playlist changed. Check it before editing again.")
                }
                if (id != _state.value.listId) throw IOException("The speaker changed playlists.")
                val edits = playlistEdits(before, entries, current)
                if (edits.length() > 0) {
                    call("list.edit", JSONObject().put("id", id).put("revision", list.getLong("revision")).put("edits", edits))
                }
                adoptState(call("playback.state", null))
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                _problems.tryEmit(failure.message ?: "Could not edit the playlist")
                refreshQueue()
            }
        }
    }

    fun removeFromQueue(entry: String) = replaceQueue(_queue.value.filterNot { it.entry == entry })

    fun moveInQueue(from: Int, to: Int) {
        val list = _queue.value.toMutableList()
        if (from !in list.indices || to !in list.indices || from == to) return
        list.add(to, list.removeAt(from))
        replaceQueue(list)
    }

    fun clearQueue() {
        editPlayback { call ->
            try {
                call("playback.stop", null)
                adoptState(call("playback.replace_queue", JSONObject().put("entries", JSONArray())))
                refreshQueue()
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                _problems.tryEmit(failure.message ?: "could not clear the queue")
            }
        }
    }

    fun removeRequest(entry: String) {
        val order = _upNext.value.map { it.entry }.filterNot { it == entry }
        command("playback.set_requests", JSONObject().put("entries", JSONArray(order)), after = { refreshQueue() })
    }

    fun clearRequests() = command("playback.clear_requests", after = { refreshQueue() })

    // --- The library -------------------------------------------------------

    suspend fun query(
        kind: EntryKind,
        text: String = "",
        artist: String? = null,
        albumKey: String? = null,
        path: String? = null,
        newestFirst: Boolean = false,
        offset: Int = 0,
        limit: Int = 500,
    ): LibraryPage {
        val params = JSONObject()
            .put("kind", kind.wire)
            .put("text", text)
            .put("offset", offset)
            .put("limit", limit)
            .put("newest_first", newestFirst)
        artist?.let { params.put("artist", it) }
        albumKey?.let { params.put("album_key", it) }
        path?.let { params.put("path", it) }
        val answer = call("catalogue.query", params)
        return LibraryPage(answer.optJSONArray("entries").objects().map(LibraryEntry::from), answer.optBoolean("more"))
    }

    suspend fun tracksOf(album: LibraryEntry): List<LibraryEntry> =
        query(EntryKind.Track, albumKey = album.key, limit = 5_000).entries

    /** What the library knows of a file: its title, rating, rating key. */
    suspend fun track(path: String): LibraryEntry? =
        runCatching { query(EntryKind.Track, path = path, limit = 1).entries.firstOrNull() }.getOrNull()

    suspend fun setRating(hash: String, album: Boolean, rating: Int) {
        call("catalogue.set_rating", JSONObject().put("hash", hash).put("album", album).put("rating", rating.coerceIn(0, 10)))
    }

    /**
     * Whether a file is a favourite -- in the engine's Favorites
     * playlist. Null from an engine too old to have them (level 20).
     */
    suspend fun favorite(path: String): Boolean? {
        if (_level.value < FAVORITES_LEVEL) return null
        return call("favorites.state", JSONObject().put("paths", JSONArray().put(path)))
            .optJSONArray("favorites")?.optBoolean(0)
    }

    /**
     * The file made a favourite, or no longer one: into the Favorites
     * playlist or out of it, and loved on Last.fm where the engine scrobbles.
     * What it is now.
     */
    suspend fun setFavorite(path: String, favorite: Boolean): Boolean =
        call("favorites.toggle", JSONObject().put("path", path).put("favorite", favorite))
            .optBoolean("favorite", favorite)

    /** The words of a track, as the engine reads them beside the file; null when it has none. */
    suspend fun lyrics(path: String): Lyrics? =
        call("catalogue.lyrics", JSONObject().put("path", path)).optJSONObject("lyrics")?.let(Lyrics::from)

    /** Every track of an artist, album by album as the library orders them. */
    suspend fun tracksBy(artist: LibraryEntry): List<LibraryEntry> =
        query(EntryKind.Track, artist = artist.key, limit = 20_000).entries

    /**
     * The tracks played last, newest first: the engine's listening history,
     * asked as a search sorted by it.
     */
    suspend fun recentlyPlayed(limit: Int = 200): List<LibraryEntry> =
        call(
            "catalogue.filter",
            JSONObject().put("query", "HISTORY(lastplayed) PRESENT SORT DESCENDING HISTORY(lastplayed)").put("limit", limit),
        ).optJSONArray("entries").objects().map(LibraryEntry::from)

    // --- Saved lists -------------------------------------------------------

    private fun items(paths: List<String>) = JSONArray().apply {
        paths.forEach { put(JSONObject().put("path", it).put("entry", UUID.randomUUID().toString())) }
    }

    /** Append to the latest revision, after its last entry. */
    suspend fun addToList(id: String, paths: List<String>) {
        val list = call("list.get", JSONObject().put("id", id))
        val last = list.optJSONArray("items").objects().lastOrNull()?.text("entry")?.ifEmpty { null }
        val insert = JSONObject().put("insert", items(paths))
        if (last != null) insert.put("after", last)
        call(
            "list.edit",
            JSONObject().put("id", id).put("revision", list.optLong("revision")).put("edits", JSONArray().put(insert)),
        )
    }

    suspend fun editListEntries(list: EngineList, entries: List<String>, move: Boolean, after: String? = null) {
        val edit = JSONObject().put(if (move) "move" else "remove", JSONArray(entries))
        if (after != null) edit.put("after", after)
        call("list.edit", JSONObject().put("id", list.id).put("revision", list.revision)
            .put("edits", JSONArray().put(edit)))
    }

    suspend fun createList(name: String, paths: List<String>, saved: Boolean = false): EngineList =
        EngineList.from(call("list.save", JSONObject().put("name", name)
            .put("kind", if (saved) "saved" else "working").put("items", items(paths))))

    suspend fun saveList(list: EngineList, name: String = list.name) {
        call("list.edit", JSONObject().put("id", list.id).put("revision", list.revision)
            .put("name", name).put("kind", "saved").put("edits", JSONArray()))
    }

    suspend fun renameList(list: EngineList, name: String) {
        call("list.rename", JSONObject().put("id", list.id).put("revision", list.revision).put("name", name))
    }

    suspend fun deleteList(list: EngineList) {
        call("list.delete", JSONObject().put("id", list.id).put("revision", list.revision))
    }

    // --- Dynamic playlists -------------------------------------------------

    suspend fun dynamicRules(): List<DynamicRule> =
        if (_level.value < DYNAMIC_LEVEL) emptyList()
        else call("dynamic.rules").optJSONArray("rules").objects().map(DynamicRule::from)

    /** The queue made of what the rule picks, playing. A Last.fm rule is the engine's job, and takes a moment. */
    fun playDynamic(id: String) = command("dynamic.play", JSONObject().put("id", id))

    // --- Undo --------------------------------------------------------------

    /** The queue and what plays in it, to be put back as it was. */
    fun snapshot(): QueueSnapshot {
        val now = _state.value
        return QueueSnapshot(_queue.value, now.entry, now.positionAt(clock()), now.playing, playback, now.listId)
    }

    /** The queue as it was taken, and playing again where it was, if it played. */
    fun restore(snapshot: QueueSnapshot) {
        if (snapshot.playback != playback) return
        editPlayback { call ->
            try {
                if (snapshot.listId.isNotEmpty()) {
                    val params = JSONObject().put("id", snapshot.listId)
                    if (snapshot.entry.isNotEmpty()) params.put("entry", snapshot.entry)
                    else params.put("start", false)
                    call("list.play", params)
                    if (!snapshot.playing && snapshot.entry.isNotEmpty()) call("playback.pause", null)
                    if (snapshot.entry.isNotEmpty()) call("playback.seek", JSONObject().put("position_ms", snapshot.positionMs.coerceAtLeast(0)))
                    adoptState(call("playback.state", null))
                    return@editPlayback
                }
                adoptState(call("playback.replace_queue", JSONObject().put("entries", entries(snapshot.queue))))
                if (snapshot.playing && snapshot.queue.any { it.entry == snapshot.entry }) {
                    call("playback.play", JSONObject().put("entry", snapshot.entry))
                    adoptState(call("playback.seek", JSONObject().put("position_ms", snapshot.positionMs.coerceAtLeast(0))))
                }
                refreshQueue()
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                _problems.tryEmit(failure.message ?: "could not put the queue back")
            }
        }
    }

    /** Entries put back into Up Next where they were. */
    fun restoreRequests(entries: List<QueueEntry>) {
        if (entries.isEmpty()) return
        editPlayback { call ->
            try {
                val known = _upNext.value.map { it.entry }.toSet()
                val missing = entries.filter { it.entry !in known }
                if (missing.isNotEmpty()) call("playback.enqueue", JSONObject().put("entries", entries(missing)))
                adoptState(call("playback.set_requests", JSONObject().put("entries", JSONArray(entries.map { it.entry }))))
                refreshQueue()
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (failure: Throwable) {
                _problems.tryEmit(failure.message ?: "could not put Up Next back")
            }
        }
    }

    /**
     * A cover, scaled by the engine to `size` pixels. Over a connection of
     * its own: a cover is the one slow answer, and the control connection
     * serves requests in order.
     */
    suspend fun cover(albumKey: String? = null, path: String? = null, size: Int): ByteArray? {
        val params = JSONObject().put("size", size)
        when {
            albumKey != null -> params.put("album_key", albumKey)
            path != null -> params.put("path", path)
            else -> return null
        }
        val connection = coverConnection() ?: throw IOException("not connected to an engine")
        val answer = connection.call("catalogue.artwork", params, timeoutMs = 30_000)
        if (answer.isNull("image")) return null
        return RawPath.decode(answer.getString("image")).takeIf { it.isNotEmpty() }
    }

    /**
     * An artist's local or cached photo, scaled by the engine to `size` pixels.
     * Never hits the network; returns null when none is stored or cached, or
     * when talking to an engine below [ARTIST_ARTWORK_LEVEL].
     */
    suspend fun artistArtwork(artist: String, size: Int): ByteArray? {
        if (artist.isBlank() || _level.value < ARTIST_ARTWORK_LEVEL) return null
        val params = JSONObject().put("artist", artist).put("size", size)
        val connection = coverConnection() ?: throw IOException("not connected to an engine")
        val answer = connection.call("catalogue.artist_artwork", params, timeoutMs = 30_000)
        if (answer.isNull("image")) return null
        return RawPath.decode(answer.getString("image")).takeIf { it.isNotEmpty() }
    }

    /**
     * Asks the engine to resolve one artist's photo (including online sources
     * such as fanart.tv, Discogs, and Wikipedia). Returns true when a photo is
     * available.
     */
    suspend fun fetchArtistImage(artist: String, force: Boolean = true): Boolean {
        if (artist.isBlank() || _level.value < ARTIST_ARTWORK_LEVEL) return false
        val params = JSONObject().put("artist", artist).put("force", force)
        val finished = kotlinx.coroutines.CompletableDeferred<JSONObject>()
        var wantedId: String? = null
        val buffered = ArrayList<JSONObject>()
        val lock = Any()
        val collector = scope.launch {
            _jobFinished.collect { data ->
                val matches = synchronized(lock) {
                    val id = wantedId
                    if (id == null) {
                        buffered += data
                        false
                    } else {
                        data.optString("job_id") == id
                    }
                }
                if (matches) finished.complete(data)
            }
        }
        try {
            val submitted = call(
                "job.submit",
                JSONObject().put("job", "artist.image").put("params", params),
            )
            val jobId = submitted.optString("job_id")
            if (jobId.isEmpty()) return false
            val already = synchronized(lock) {
                wantedId = jobId
                buffered.firstOrNull { it.optString("job_id") == jobId }
            }
            val data = already ?: kotlinx.coroutines.withTimeout(30_000L) { finished.await() }
            val outcome = data.optJSONObject("outcome") ?: return false
            if (outcome.has("error") && !outcome.isNull("error")) {
                val err = outcome.optJSONObject("error")?.optString("message")
                    ?: outcome.optString("error", "artist image lookup failed")
                throw IOException(err)
            }
            val result = outcome.optJSONObject("result") ?: return false
            return !result.isNull("image") && result.optString("image").isNotEmpty()
        } finally {
            collector.cancel()
        }
    }

    private suspend fun coverConnection(): EngineConnection? {
        covers?.takeIf { it.isOpen }?.let { return it }
        // Where the engine was reached: the nearer way, when it was.
        val to = engineEndpoint() ?: return null
        return coversOpening.withLock {
            covers?.takeIf { it.isOpen } ?: EngineConnection.open(to, scope).also { covers = it }
        }
    }

    companion object {
        private const val RETRY_MS = 2_000L
        private const val CONNECT_TIMEOUT_MS = 5_000
    }
}

/** Edits keep surviving entries intact, including metadata only the engine knows. */
internal fun playlistEdits(before: List<String>, wanted: List<QueueEntry>, playlist: List<String>): JSONArray {
    val old = before.toHashSet()
    val ids = wanted.map { it.entry }
    val kept = ids.toHashSet()
    val edits = JSONArray()
    val removed = before.filterNot { it in kept }
    if (removed.isNotEmpty()) edits.put(JSONObject().put("remove", JSONArray(removed)))
    val existing = ids.filter { it in old }
    if (existing != before.filter { it in kept }) {
        // Keep consumed entries in their original slots for other speakers.
        val reordered = existing.iterator()
        val order = playlist.mapNotNull { id ->
            when {
                id !in old -> id
                id in kept -> reordered.next()
                else -> null
            }
        }
        edits.put(JSONObject().put("move", JSONArray(order)))
    }
    var index = 0
    while (index < wanted.size) {
        if (ids[index] in old) {
            index++
            continue
        }
        val first = index
        val insert = JSONArray()
        while (index < wanted.size && ids[index] !in old) insert.put(wanted[index++].json)
        val edit = JSONObject().put("insert", insert)
        if (first > 0) edit.put("after", ids[first - 1])
        edits.put(edit)
    }
    return edits
}
