package com.melody.next.engine

import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.async
import kotlinx.coroutines.cancel
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.withTimeout
import org.json.JSONArray
import org.json.JSONObject
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test
import java.io.BufferedReader
import java.io.InputStreamReader
import java.io.PrintWriter
import java.net.ServerSocket
import java.net.Socket
import java.util.Base64
import java.util.concurrent.CopyOnWriteArrayList
import kotlin.concurrent.thread

/**
 * A stand-in engine on a local socket: answers what it is scripted to,
 * records what it was asked, and can push events -- enough to hold the
 * client to protocol v1 without a real engine.
 */
private class FakeEngine(private val password: String = "", port: Int = 0, private val engineId: String = "") : AutoCloseable {
    val server = ServerSocket().apply { reuseAddress = true; bind(java.net.InetSocketAddress("127.0.0.1", port)) }
    private val sockets = CopyOnWriteArrayList<Socket>()
    val asked = CopyOnWriteArrayList<JSONObject>()
    val clients = CopyOnWriteArrayList<PrintWriter>()
    var state = JSONObject().put("status", "stopped").put("queue_revision", 1).put("queue_size", 1)
    var queue = JSONArray().put(entry("a", "Alpha"))
    /** Up Next, as the engine holds it: only ids unless asked for details. */
    var requests = JSONArray()
    /** What `playback.now_playing` answers. */
    var nowPlaying: JSONObject? = null
    /** Playlists by id, as `list.get` answers them. */
    val lists = mutableMapOf<String, JSONObject>()
    /** `playback.play` plays, rather than finding no such entry. */
    var plays = false
    var outputs = JSONArray()

    init {
        thread(isDaemon = true) {
            while (!server.isClosed) {
                val socket = runCatching { server.accept() }.getOrNull() ?: break
                thread(isDaemon = true) { serve(socket) }
            }
        }
    }

    val endpoint get() = Endpoint("127.0.0.1", server.localPort, password)

    fun push(event: String, data: JSONObject) = clients.forEach {
        it.println(JSONObject().put("event", event).put("data", data)); it.flush()
    }

    private fun serve(socket: Socket) {
        sockets += socket
        val reader = BufferedReader(InputStreamReader(socket.getInputStream()))
        val writer = PrintWriter(socket.getOutputStream(), true)
        clients += writer
        var authenticated = password.isEmpty()
        while (true) {
            val line = runCatching { reader.readLine() }.getOrNull() ?: break
            val request = JSONObject(line)
            asked += request
            val id = request.getInt("id")
            val method = request.getString("method")
            val params = request.optJSONObject("params") ?: JSONObject()
            val answer = JSONObject().put("id", id)
            when {
                method == "session.authenticate" ->
                    if (params.optString("password") == password) {
                        authenticated = true
                        answer.put("result", JSONObject().put("authenticated", true))
                    } else {
                        answer.put("error", JSONObject().put("code", "unauthorized").put("message", "wrong password"))
                    }
                !authenticated -> answer.put("error", JSONObject().put("code", "unauthorized").put("message", "authenticate first"))
                method == "engine.info" -> answer.put("result", JSONObject().put("name", "fake").put("protocol", 1).put("id", engineId))
                method == "playback.state" -> answer.put("result", state)
                method == "playback.queue" -> answer.put("result", JSONObject().put("entries", queue))
                method == "playback.requests" -> answer.put(
                    "result",
                    JSONObject().put(
                        "entries",
                        if (params.optBoolean("details")) requests
                        else JSONArray((0 until requests.length()).map { requests.getJSONObject(it).getString("entry") }),
                    ),
                )
                method == "playback.now_playing" -> answer.put("result", JSONObject().put("track", nowPlaying ?: JSONObject.NULL))
                method == "outputs.select" -> answer.put("result", JSONObject().put("playback", params.getString("playback")))
                method == "outputs.control" -> answer.put("result", JSONObject().put("playback", "office"))
                method == "outputs.list" -> answer.put("result", JSONObject().put("outputs", outputs))
                method == "playback.play" && plays -> answer.put("result", state)
                method == "playback.play" -> answer.put("error", JSONObject().put("code", "not_found").put("message", "no such entry"))
                method == "list.save" -> answer.put("result", JSONObject().put("id", "new").put("revision", 1))
                method == "list.get" -> lists[params.optString("id")]?.let { answer.put("result", it) }
                    ?: answer.put("error", JSONObject().put("code", "not_found").put("message", "no such list"))
                method == "catalogue.artwork" -> answer.put("result", JSONObject().put("image", JSONObject.NULL))
                else -> answer.put("result", JSONObject.NULL)
            }
            writer.println(answer)
        }
        clients -= writer
    }

    override fun close() {
        server.close()
        sockets.forEach { runCatching { it.close() } }
    }

    companion object {
        fun entry(id: String, title: String): JSONObject = JSONObject()
            .put("entry", "00000000-0000-0000-0000-00000000000$id".takeLast(36).padStart(36, '0'))
            .put("path", Base64.getEncoder().encodeToString("/music/$title.flac".toByteArray()))
            .put("title", title)
            .put("duration_ms", 1000)
            .put("group", JSONObject().put("album", "Album").put("artist", "Artist"))
            .put("segment", JSONObject().put("start_sample", 5))
    }
}

class EngineClientTest {
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)

    @After
    fun tearDown() = scope.cancel()

    private suspend fun <T> eventually(what: String, read: () -> T, done: (T) -> Boolean): T {
        return try {
            withTimeout(5_000) {
                while (true) {
                    val value = read()
                    if (done(value)) return@withTimeout value
                    delay(20)
                }
                @Suppress("UNREACHABLE_CODE") read()
            }
        } catch (_: Throwable) {
            fail("never: $what (last ${read()})"); throw IllegalStateException()
        }
    }

    private fun room(id: String, playback: String, status: String) = JSONObject()
        .put("id", "agent:$id").put("name", id).put("online", true).put("playback", playback)
        .put("status", status).put("occupied", status != "stopped").put("stamp", "$id-$status")

    @Test
    fun firstSpeakerFollowsThePhoneOrTheOnlyPlayingRoomWithoutMovingAnything() = runBlocking {
        suspend fun check(phone: String, office: String, expected: String, ask: Boolean = false) {
            FakeEngine().use { engine ->
                engine.outputs = JSONArray().put(room("Office", "office", office))
                    .put(room("Living room", "main", "stopped"))
                    .put(room("Pixel", "phone", phone).put("name", "Renamed"))
                if (ask) engine.outputs.getJSONObject(1).put("status", "playing")
                val client = EngineClient(scope, clock = { 0L })
                client.connect(engine.endpoint)
                eventually("connected", { client.connection.value }) { it is ConnectionState.Connected }
                assertEquals(ask, client.chooseInitialSpeaker("Pixel"))
                assertFalse(client.chooseInitialSpeaker("Pixel"))
                if (ask) {
                    assertFalse(engine.asked.any { it.getString("method") == "outputs.control" })
                } else {
                    val request = eventually("initial control", {
                        engine.asked.firstOrNull { it.getString("method") == "outputs.control" }
                    }) { it != null }
                    assertEquals("agent:$expected", request!!.getJSONObject("params").getString("id"))
                }
                assertFalse(engine.asked.any { it.getString("method") == "outputs.select" })
                client.disconnect()
            }
        }
        check("stopped", "paused", "Pixel")
        check("playing", "playing", "Pixel")
        check("stopped", "playing", "Office")
        check("stopped", "playing", "", ask = true)
    }

    @Test
    fun explicitChoiceSurvivesLatePhoneRegistration() = runBlocking {
        FakeEngine().use { engine ->
            engine.outputs = JSONArray().put(room("Office", "main", "stopped"))
            val client = EngineClient(scope, clock = { 0L })
            client.connect(engine.endpoint)
            eventually("connected", { client.connection.value }) { it is ConnectionState.Connected }
            assertFalse(client.chooseInitialSpeaker("Pixel"))
            client.selectOutput(client.outputs.value.single())
            val both = JSONArray().put(engine.outputs.get(0)).put(room("Pixel", "phone", "playing"))
            engine.push("outputs.changed", JSONObject().put("outputs", both))
            eventually("phone", { client.outputs.value.size }) { it == 2 }
            assertFalse(client.chooseInitialSpeaker("Pixel"))
            assertTrue(client.speakerChosen)
            assertEquals("main", client.playback)
            assertFalse(engine.asked.any { it.getString("method") == "outputs.control" })
            client.disconnect()
        }
    }

    @Test
    fun quickControlsTargetOnlyTheOtherQueueAndMovesCarryBothStamps() = runBlocking {
        FakeEngine().use { engine ->
            val home = room("Home", "main", "playing")
            val office = room("Office", "office", "playing")
            engine.outputs = JSONArray().put(home).put(office)
            val client = EngineClient(scope, clock = { 0L })
            client.connect(engine.endpoint)
            eventually("connected", { client.connection.value }) { it is ConnectionState.Connected }
            val row = client.outputs.value.last()
            client.roomTransport(row)
            client.roomTransport(row, stop = true)
            eventually("both taps arrived", { engine.asked.count {
                it.getString("method") in listOf("playback.pause", "playback.stop")
            } }) { it == 2 }
            val paused = JSONArray().put(home).put(room("Office", "office", "paused"))
            engine.push("outputs.changed", JSONObject().put("outputs", paused))
            eventually("paused", { client.outputs.value.last().status }) { it == "paused" }
            val now = client.outputs.value.last()
            client.roomTransport(now)
            for (method in listOf("playback.pause", "playback.resume", "playback.stop")) {
                val request = eventually(method, { engine.asked.firstOrNull { it.getString("method") == method } }) { it != null }
                assertEquals("office", request!!.getJSONObject("params").getString("playback"))
            }
            assertEquals("main", client.playback)
            assertTrue(client.outputs.value.first().selected)
            assertFalse(engine.asked.any { it.getString("method") in listOf("outputs.control", "outputs.select") })
            client.selectOutput(now, client.outputs.value.first())
            val move = eventually("move", { engine.asked.firstOrNull { it.getString("method") == "outputs.select" } }) { it != null }
            val params = move!!.getJSONObject("params")
            assertEquals("Home-playing", params.getString("source"))
            assertEquals("Office-paused", params.getString("destination"))
            client.disconnect()
        }
    }

    @Test
    fun switchingSpeakersIsolatesTransportAndKeepsTheOriginalTimerTarget() = runBlocking {
        FakeEngine(engineId = "E1").use { engine ->
            val client = EngineClient(scope, clock = { 0L })
            client.connect(engine.endpoint)
            eventually("connected", { client.connection.value }) { it is ConnectionState.Connected }
            val pause = client.pauseAtExpiry()
            engine.state = JSONObject().put("status", "paused").put("playback", "office").put("sequence", 1)
            engine.queue = JSONArray().put(FakeEngine.entry("b", "Beta"))
            client.selectOutput(Output("agent:Office", "Office", false, true, false))
            eventually("office queue", { client.queue.value.firstOrNull()?.title }) { it == "Beta" }
            assertEquals("office", client.playback)
            engine.push("playback.changed", JSONObject().put("status", "playing").put("playback", "main").put("sequence", 200))
            client.next()
            pause()
            fun target(method: String) = engine.asked.lastOrNull { it.optString("method") == method }
                ?.optJSONObject("params")?.optString("playback")
            eventually("transport targets office", { target("playback.next") }) { it == "office" }
            eventually("timer targets original", { target("playback.pause") }) { it == "main" }
            assertEquals("paused", client.state.value.status)
            assertFalse(engine.asked.any { it.optString("method") == "outputs.select" })
            client.disconnect()
        }
    }

    @Test
    fun anEngineFoundHereUnderItsIdIsReachedDirectly() = runBlocking {
        // One engine twice: through the proxy (far) and on this network (near).
        FakeEngine(password = "pw", engineId = "E1").use { far ->
            FakeEngine(password = "pw", engineId = "E1").use { near ->
                val found = MutableStateFlow<List<FoundEngine>>(emptyList())
                val client = EngineClient(scope, clock = { 0L }, nearby = Nearby(found))
                client.connect(far.endpoint)
                val first = eventually("connected", { client.connection.value }) { it is ConnectionState.Connected }
                assertEquals(far.endpoint.port, (first as ConnectionState.Connected).endpoint.port)
                assertEquals("E1", client.engineId.value)

                // Another engine found here is not this one.
                found.value = listOf(FoundEngine("other", "127.0.0.1", 1, true, "E2"))
                delay(300)
                assertEquals(far.endpoint.port, client.engineEndpoint()?.port)

                // Home: the same id found here -- reached there, with the password.
                found.value = listOf(FoundEngine("fake", "127.0.0.1", near.server.localPort, true, "E1"))
                eventually("reached nearer", { client.engineEndpoint()?.port }) { it == near.server.localPort }
                assertEquals("pw", client.engineEndpoint()?.password)
                assertTrue(near.asked.any { it.getString("method") == "session.authenticate" })

                // Left home: gone from here -- the saved way again.
                near.close()
                client.networkChanged()
                eventually("back the long way", { client.engineEndpoint()?.port }) { it == far.endpoint.port }
                client.disconnect()
            }
        }
    }

    @Test
    fun anEngineFoundButNotThereIsPassedOver() = runBlocking {
        FakeEngine(engineId = "E1").use { far ->
            val gone = ServerSocket(0).let { val port = it.localPort; it.close(); port }
            val found = MutableStateFlow(listOf(FoundEngine("fake", "127.0.0.1", gone, false, "E1")))
            val client = EngineClient(scope, clock = { 0L }, nearby = Nearby(found))
            // Known from the last time: the nearer way is tried first, and fails.
            client.connect(far.endpoint, id = "E1")
            eventually("connected", { client.connection.value }) { it is ConnectionState.Connected }
            assertEquals(far.endpoint.port, client.engineEndpoint()?.port)
            // Still announced, still not there: passed over, not tried again and again.
            delay(1_000)
            assertEquals(1, far.asked.count { it.getString("method") == "engine.info" })
            client.disconnect()
        }
    }

    @Test
    fun theSavedAddressIsNotItsOwnNearerWay() {
        val saved = Endpoint("127.0.0.1", 6603, "pw")
        val nearby = Nearby(MutableStateFlow(listOf(FoundEngine("e", "127.0.0.1", 6603, true, "E1"))))
        assertEquals(null, nearby.nearer(saved, "E1"))
        assertEquals(null, nearby.nearer(saved.copy(host = "10.0.0.1"), null))
        assertEquals(saved, nearby.nearer(Endpoint("music.example", 443, "pw", Transport.WSS), "E1"))
    }

    // Up Next is asked for whole, not as ids; and a track from Up Next, gone
    // from it as it plays, is what the engine describes -- so the player and
    // the notification always know what plays.
    @Test
    fun upNextIsShownAndATrackPlayedFromItIsDescribed() = runBlocking {
        FakeEngine().use { engine ->
            val beta = FakeEngine.entry("b", "Beta")
            engine.requests = JSONArray().put(beta)
            engine.state = JSONObject(engine.state.toString()).put("requests_revision", 1).put("requests", 1)
            val client = EngineClient(scope, clock = { 0L })
            client.connect(engine.endpoint)
            eventually("Up Next", { client.upNext.value.map { it.title } }) { it == listOf("Beta") }

            // Alpha plays from the queue: found there.
            val alpha = FakeEngine.entry("a", "Alpha")
            engine.push(
                "playback.changed",
                JSONObject(engine.state.toString()).put("status", "playing").put("sequence", 1)
                    .put("entry", alpha.getString("entry")).put("path", alpha.getString("path")),
            )
            eventually("Alpha playing", { client.playing.value?.title }) { it == "Alpha" }

            // Beta's turn: it leaves Up Next and is in neither list.
            engine.requests = JSONArray()
            engine.nowPlaying = JSONObject().put("entry", beta.getString("entry")).put("path", beta.getString("path"))
                .put("title", "Beta").put("artist", "Band").put("album", "Record").put("album_artist", JSONObject.NULL)
                .put("date", "1999").put("duration_ms", 2000)
            engine.push(
                "playback.changed",
                JSONObject(engine.state.toString()).put("status", "playing").put("sequence", 2)
                    .put("requests_revision", 2).put("requests", 0)
                    .put("entry", beta.getString("entry")).put("path", beta.getString("path")),
            )
            val described = eventually("Beta described", { client.playing.value }) { it?.title == "Beta" }!!
            assertEquals("Band", described.artist)
            assertEquals("Record", described.album)
            assertEquals("Band", described.albumArtist)
            assertTrue(client.upNext.value.isEmpty())

            // Stopped: nothing plays.
            engine.push(
                "playback.changed",
                JSONObject(engine.state.toString()).put("status", "stopped").put("sequence", 3)
                    .put("requests_revision", 2).put("entry", JSONObject.NULL).put("path", JSONObject.NULL),
            )
            eventually("nothing playing", { client.playing.value }) { it == null }
            client.disconnect()
        }
    }

    @Test
    fun anAddressIsReadAsTyped() {
        assertEquals(Endpoint("gemenon", 6603), Endpoint.parse("gemenon"))
        assertEquals(Endpoint("10.0.0.2", 7000), Endpoint.parse(" 10.0.0.2:7000 "))
        assertEquals(Endpoint("fe80::1", 6603), Endpoint.parse("fe80::1"))
        assertEquals(Endpoint("fe80::1", 7000), Endpoint.parse("[fe80::1]:7000"))
        assertEquals(null, Endpoint.parse("host:notaport"))
    }

    @Test
    fun requestsAreLinesAnsweredByIdAndErrorsAreThrown() = runBlocking {
        FakeEngine().use { engine ->
            val connection = EngineConnection.open(engine.endpoint, scope)
            assertEquals("fake", connection.call("engine.info").getString("name"))
            // A void answer is an empty object, not null.
            assertEquals(0, connection.call("playback.stop").length())
            try {
                connection.call("playback.play", JSONObject().put("entry", "x"))
                fail("an error must be thrown")
            } catch (error: EngineError) {
                assertEquals("not_found", error.code)
            }
            assertEquals(3, engine.asked.size)
            assertEquals(listOf(1, 2, 3), engine.asked.map { it.getInt("id") })
            connection.close()
        }
    }

    @Test
    fun aPasswordIsGivenFirstAndAWrongOneIsNotRetried() = runBlocking {
        FakeEngine(password = "correct horse").use { engine ->
            val connection = EngineConnection.open(engine.endpoint, scope)
            assertEquals("session.authenticate", engine.asked.first().getString("method"))
            assertEquals("fake", connection.call("engine.info").getString("name"))
            connection.close()

            val client = EngineClient(scope, clock = { 0L })
            client.connect(engine.endpoint.copy(password = "wrong"))
            eventually("refused", { client.connection.value }) { it is ConnectionState.Refused }
            val tries = engine.asked.count { it.getString("method") == "session.authenticate" }
            delay(2_500)
            assertEquals("a refused password is not tried again", tries,
                engine.asked.count { it.getString("method") == "session.authenticate" })
            client.disconnect()
        }
    }

    @Test
    fun theClientMirrorsStateAndRefetchesTheQueueWhenItChanged() = runBlocking {
        FakeEngine().use { engine ->
            val client = EngineClient(scope, clock = { 0L })
            client.connect(engine.endpoint)
            eventually("connected", { client.connection.value }) { it is ConnectionState.Connected }
            eventually("the queue", { client.queue.value }) { it.size == 1 }
            assertEquals("Alpha", client.queue.value.first().title)

            // Another client changed the queue: the revision says so.
            engine.queue = JSONArray().put(FakeEngine.entry("a", "Alpha")).put(FakeEngine.entry("b", "Beta"))
            engine.push("playback.changed", JSONObject().put("status", "playing").put("queue_revision", 2).put("position_ms", 500))
            eventually("the new queue", { client.queue.value }) { it.size == 2 }
            assertTrue(client.state.value.playing)
            assertEquals(500, client.state.value.positionMs)

            // An edit sends back the engine's own entries, whole: what this
            // client does not show -- a segment -- survives it.
            client.removeFromQueue(client.queue.value.last().entry)
            val sent = eventually("the edit", { engine.asked.lastOrNull { it.getString("method") == "playback.replace_queue" } }) { it != null }!!
            val entries = sent.getJSONObject("params").getJSONArray("entries")
            assertEquals(1, entries.length())
            assertEquals(5, entries.getJSONObject(0).getJSONObject("segment").getInt("start_sample"))
            client.disconnect()
        }
    }

    @Test
    fun anOlderStateIsNotTakenOverANewerOne() = runBlocking {
        FakeEngine().use { engine ->
            engine.state = JSONObject().put("status", "paused").put("queue_revision", 1).put("sequence", 5)
            val client = EngineClient(scope, clock = { 0L })
            client.connect(engine.endpoint)
            eventually("connected", { client.connection.value }) { it is ConnectionState.Connected }
            engine.push("playback.changed", JSONObject().put("status", "playing").put("queue_revision", 1).put("sequence", 7))
            eventually("the newer state", { client.state.value.playing }) { it }
            val heard = scope.async { client.ratings.first() }
            delay(100)
            // Made before the one just taken, arriving after it -- and then
            // something else, handled after it, to know it has been.
            engine.push("playback.changed", JSONObject().put("status", "stopped").put("queue_revision", 1).put("sequence", 6))
            engine.push("catalogue.rating_changed", JSONObject().put("hash", "abc").put("album", false).put("rating", 8))
            withTimeout(5_000) { heard.await() }
            assertTrue("the older state was dropped", client.state.value.playing)
            client.disconnect()
        }
    }

    @Test
    fun aRatingSetElsewhereIsPassedOn() = runBlocking {
        FakeEngine().use { engine ->
            val client = EngineClient(scope, clock = { 0L })
            client.connect(engine.endpoint)
            eventually("connected", { client.connection.value }) { it is ConnectionState.Connected }
            val heard = scope.async { client.ratings.first() }
            // Subscribed before the engine speaks, as the screens are.
            delay(100)
            engine.push("catalogue.rating_changed", JSONObject().put("hash", "abc").put("album", false).put("rating", 8))
            assertEquals(RatingChange("abc", 8), withTimeout(5_000) { heard.await() })
        }
    }

    @Test
    fun aDroppedConnectionIsMadeAgain() = runBlocking {
        val engine = FakeEngine()
        val client = EngineClient(scope, clock = { 0L })
        client.connect(engine.endpoint)
        eventually("connected", { client.connection.value }) { it is ConnectionState.Connected }
        val port = engine.server.localPort
        engine.close()
        eventually("noticed", { client.connection.value }) { it is ConnectionState.Connecting }
        // The engine is back, on the same port: found again without asking.
        FakeEngine(port = port).use {
            eventually("connected again", { client.connection.value }) { it is ConnectionState.Connected }
        }
        client.disconnect()
    }

    @Test
    fun theClockCountsOnWhilePlaying() {
        val state = PlaybackState(status = "playing", positionMs = 1_000, durationMs = 3_000, receivedAtMs = 10_000)
        assertEquals(1_500, state.positionAt(10_500))
        assertEquals("never past the end", 3_000, state.positionAt(20_000))
        assertEquals("paused stays put", 1_000, state.copy(status = "paused").positionAt(20_000))
    }

    private fun asked(engine: FakeEngine, method: String) = engine.asked.filter { it.getString("method") == method }

    @Test
    fun playingASelectionCreatesAWorkingPlaylistAtTheTappedEntry() = runBlocking {
        FakeEngine().use { engine ->
            val client = EngineClient(scope, clock = { 0L })
            client.connect(engine.endpoint)
            eventually("connected", { client.connection.value }) { it is ConnectionState.Connected }
            client.play(listOf(QueueEntry(FakeEngine.entry("a", "Alpha")), QueueEntry(FakeEngine.entry("b", "Beta"))), 1)
            val play = eventually("play working playlist", { asked(engine, "list.play").firstOrNull() }) { it != null }!!
            val save = asked(engine, "list.save").single().getJSONObject("params")
            assertEquals("working", save.getString("kind"))
            assertEquals(2, save.getJSONArray("items").length())
            assertEquals("new", play.getJSONObject("params").getString("id"))
            assertEquals(save.getJSONArray("items").getJSONObject(1).getString("entry"), play.getJSONObject("params").getString("entry"))
            assertTrue(asked(engine, "playback.replace_queue").isEmpty())
            client.disconnect()
        }
    }

    @Test
    fun reorderingAfterConsumeKeepsHiddenEntriesForOtherSpeakers() {
        val a = QueueEntry(FakeEngine.entry("a", "Alpha"))
        val b = QueueEntry(FakeEngine.entry("b", "Beta"))
        val edits = playlistEdits(listOf(a.entry, b.entry), listOf(b, a), listOf("earlier", a.entry, "consumed", b.entry))
        val move = edits.getJSONObject(0).getJSONArray("move")
        assertEquals(listOf("earlier", b.entry, "consumed", a.entry), (0 until move.length()).map(move::getString))
    }

    @Test
    fun editingThePlayingPlaylistUsesItsRevisionAndKeepsEntryIds() = runBlocking {
        FakeEngine().use { engine ->
            engine.queue = JSONArray().put(FakeEngine.entry("a", "Alpha")).put(FakeEngine.entry("b", "Beta"))
            engine.state.put("list", "shared").put("queue_size", 2)
            engine.lists["shared"] = JSONObject().put("id", "shared").put("revision", 7).put("items", engine.queue)
            val client = EngineClient(scope, clock = { 0L })
            client.connect(engine.endpoint)
            eventually("playlist loaded", { client.queue.value }) { it.size == 2 }
            client.moveInQueue(1, 0)
            val sent = eventually("checked edit", { asked(engine, "list.edit").firstOrNull() }) { it != null }!!
            val params = sent.getJSONObject("params")
            assertEquals("shared", params.getString("id"))
            assertEquals(7, params.getLong("revision"))
            val moved = params.getJSONArray("edits").getJSONObject(0).getJSONArray("move")
            assertEquals(engine.queue.getJSONObject(1).getString("entry"), moved.getString(0))
            assertEquals(engine.queue.getJSONObject(0).getString("entry"), moved.getString(1))
            assertTrue(asked(engine, "playback.replace_queue").isEmpty())
            client.disconnect()
        }
    }

    @Test
    fun tracksAddedToAListGoAfterItsLastWithFreshIdentities() = runBlocking {
        FakeEngine().use { engine ->
            engine.lists["L"] = JSONObject().put("id", "L").put("revision", 7)
                .put("items", JSONArray().put(JSONObject().put("entry", "first").put("path", "cA==")).put(JSONObject().put("entry", "last").put("path", "cQ==")))
            val client = EngineClient(scope, clock = { 0L })
            client.connect(engine.endpoint)
            eventually("connected", { client.connection.value }) { it is ConnectionState.Connected }
            client.addToList("L", listOf("eA==", "eQ=="))
            val edit = asked(engine, "list.edit").single().getJSONObject("params")
            assertEquals("L", edit.getString("id"))
            assertEquals(7, edit.getLong("revision"))
            val insert = edit.getJSONArray("edits").getJSONObject(0)
            assertEquals("last", insert.getString("after"))
            val items = insert.getJSONArray("insert")
            assertEquals(listOf("eA==", "eQ=="), (0 until items.length()).map { items.getJSONObject(it).getString("path") })
            val ids = (0 until items.length()).map { items.getJSONObject(it).getString("entry") }
            assertEquals(2, ids.toSet().size)
            assertFalse(ids.any { it == "first" || it == "last" })
            client.disconnect()
        }
    }

    @Test
    fun aQueuePutBackKeepsItsIdentitiesAndPlaysOnWhereItWas() = runBlocking {
        FakeEngine().use { engine ->
            engine.plays = true
            val client = EngineClient(scope, clock = { 0L })
            client.connect(engine.endpoint)
            eventually("connected", { client.connection.value }) { it is ConnectionState.Connected }
            eventually("queue read", { client.queue.value.size }) { it == 1 }
            val before = QueueSnapshot(client.queue.value, client.queue.value.first().entry, 42_000, playing = true)
            client.restore(before)
            eventually("sought", { asked(engine, "playback.seek").size }) { it == 1 }
            val replaced = asked(engine, "playback.replace_queue").single().getJSONObject("params").getJSONArray("entries")
            assertEquals(before.queue.first().entry, replaced.getJSONObject(0).getString("entry"))
            // What the client does not show -- a CUE segment -- goes back too.
            assertEquals(5, replaced.getJSONObject(0).getJSONObject("segment").getInt("start_sample"))
            assertEquals(before.entry, asked(engine, "playback.play").single().getJSONObject("params").getString("entry"))
            assertEquals(42_000, asked(engine, "playback.seek").single().getJSONObject("params").getLong("position_ms"))
            client.disconnect()
        }
    }
}
