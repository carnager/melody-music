package com.melody.next

import android.app.PendingIntent
import android.content.Intent
import android.os.Looper
import android.os.SystemClock
import androidx.media3.common.DeviceInfo
import androidx.media3.common.MediaItem
import androidx.media3.common.MediaMetadata
import androidx.media3.common.Player
import androidx.media3.common.SimpleBasePlayer
import androidx.media3.common.util.UnstableApi
import androidx.media3.session.MediaSession
import androidx.media3.session.MediaSessionService
import com.google.common.util.concurrent.Futures
import com.google.common.util.concurrent.ListenableFuture
import com.melody.next.engine.EngineClient
import com.melody.next.engine.PlaybackState
import com.melody.next.engine.QueueEntry
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.flow.flatMapLatest
import kotlinx.coroutines.launch

/**
 * The engine, as Android's media controls see a player: the notification,
 * the lock screen, a headset's buttons. It plays nothing on this phone; what
 * it is asked, it asks the engine.
 */
/** What the notification is made from, as one value. */
private data class Playing(
    val state: PlaybackState,
    val queue: List<QueueEntry>,
    val upNext: List<QueueEntry>,
    val playing: QueueEntry?,
    val outputs: List<com.melody.next.engine.Output>,
)

/**
 * Whether hardware volume keys should control the engine's remote volume
 * (exposed to Android as a cast/remote session) instead of this phone's own
 * media volume. Only true when a track is playing on another output -- never
 * while idle, while outputs are still unknown, or while this phone's speaker
 * is selected or loaded locally.
 */
internal fun isRemoteOutput(
    outputs: List<com.melody.next.engine.Output>,
    speakerName: String,
    phoneLoaded: Boolean,
    hasTrack: Boolean,
): Boolean {
    if (!hasTrack || phoneLoaded) return false
    val selected = outputs.firstOrNull { it.selected } ?: return false
    return !selected.isThisPhone(speakerName)
}

@UnstableApi
@OptIn(kotlinx.coroutines.ExperimentalCoroutinesApi::class)
private class EnginePlayer(
    // The engine the phone follows, whichever that is now.
    private val followed: kotlinx.coroutines.flow.StateFlow<EngineClient>,
    private val coversOf: (EngineClient) -> Covers,
    // This phone's speaker lost the engine mid-track and is getting it back.
    private val speakerReconnecting: kotlinx.coroutines.flow.StateFlow<Boolean>,
    // This phone's own player currently has a track loaded from an engine.
    private val phoneActive: kotlinx.coroutines.flow.StateFlow<Boolean>,
    private val stopWaiting: () -> Unit,
    // This phone's name as a speaker: while the engine plays on it, the
    // phone's own volume is the one the keys change.
    private val speakerName: () -> String,
) : SimpleBasePlayer(Looper.getMainLooper()) {
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main.immediate)
    private var state = PlaybackState()
    private var current: QueueEntry? = null
    private var hasBefore = false
    private var hasAfter = false
    private var remoteVolume = false
    private var artwork: Pair<String, ByteArray>? = null
    private var fetching: Job? = null

    private val client get() = followed.value

    init {
        scope.launch {
            val phoneState = combine(speakerReconnecting, phoneActive) { reconnecting, active -> reconnecting to active }
            followed.flatMapLatest { engine ->
                combine(engine.state, engine.queue, engine.upNext, engine.playing, engine.outputs) {
                        state, queue, upNext, playing, outputs ->
                    Playing(state, queue, upNext, playing, outputs)
                }.combine(phoneState) { playing, phone -> playing to phone }
            }
                .collect { (playingData, phone) ->
                    val (next, queue, upNext, playing, outputs) = playingData
                    val (reconnecting, active) = phone
                    state = next
                    current = playing
                    val nextRemote = isRemoteOutput(
                        outputs = outputs,
                        speakerName = speakerName(),
                        phoneLoaded = active || reconnecting,
                        hasTrack = playing != null,
                    )
                    if (nextRemote != remoteVolume) {
                        remoteVolume = nextRemote
                        Diagnostics.note(if (nextRemote) "volume keys: remote" else "volume keys: local")
                    }
                    val row = queue.indexOfFirst { it.entry == next.entry }
                    // The engine decides what is next -- Up Next, random,
                    // repeat -- so these only say whether skipping means
                    // anything, which is what enables the buttons.
                    hasBefore = row > 0 || next.modes.repeat
                    hasAfter = upNext.isNotEmpty() || (row >= 0 && row < queue.lastIndex) || next.modes.repeat ||
                        (next.modes.random && queue.size > 1)
                    fetchArtwork()
                    invalidateState()
                }
        }
    }

    private fun fetchArtwork() {
        val entry = current ?: return
        if (artwork?.first == entry.albumGroup) return
        fetching?.cancel()
        fetching = scope.launch {
            val bytes = coversOf(client).bytes(CoverKey(path = entry.path, group = entry.albumGroup), 512) ?: return@launch
            artwork = entry.albumGroup to bytes
            invalidateState()
        }
    }

    override fun getState(): State {
        val entry = current
        val commands = Player.Commands.Builder().addAll(
            COMMAND_PLAY_PAUSE, COMMAND_STOP, COMMAND_GET_CURRENT_MEDIA_ITEM, COMMAND_GET_METADATA,
            COMMAND_GET_TIMELINE, COMMAND_SEEK_IN_CURRENT_MEDIA_ITEM,
        )
        if (hasAfter) commands.addAll(COMMAND_SEEK_TO_NEXT, COMMAND_SEEK_TO_NEXT_MEDIA_ITEM)
        if (entry != null) commands.addAll(COMMAND_SEEK_TO_PREVIOUS, COMMAND_SEEK_TO_PREVIOUS_MEDIA_ITEM)
        // The engine's volume is what the phone's volume keys change, as
        // they would a cast device's -- only when the engine plays on another
        // speaker, never when this phone plays locally or outputs are unknown.
        val remote = remoteVolume
        if (remote) {
            commands.addAll(COMMAND_GET_DEVICE_VOLUME, COMMAND_SET_DEVICE_VOLUME_WITH_FLAGS, COMMAND_ADJUST_DEVICE_VOLUME_WITH_FLAGS)
        }
        // The engine paused because this phone's speaker dropped away; it
        // resumes once the speaker is back. Shown as buffering, wanting to
        // play -- which keeps this service in front, and with it the network
        // the speaker needs to get back at all.
        val waiting = speakerReconnecting.value
        val builder = State.Builder()
            .setAvailableCommands(commands.build())
            .setPlayWhenReady(state.playing || waiting, PLAY_WHEN_READY_CHANGE_REASON_REMOTE)
        if (remote) {
            builder.setDeviceInfo(DeviceInfo.Builder(DeviceInfo.PLAYBACK_TYPE_REMOTE).setMinVolume(0).setMaxVolume(VOLUME_STEPS).build())
                .setDeviceVolume((state.volume + VOLUME_STEP / 2) / VOLUME_STEP)
        } else {
            builder.setDeviceInfo(DeviceInfo.Builder(DeviceInfo.PLAYBACK_TYPE_LOCAL).build())
        }
        if (entry == null) {
            return builder.setPlaybackState(STATE_IDLE).setPlaylist(emptyList()).build()
        }
        val metadata = MediaMetadata.Builder()
            .setTitle(entry.title)
            .setArtist(entry.artist)
            .setAlbumTitle(entry.album)
            .setAlbumArtist(entry.albumArtist)
        artwork?.takeIf { it.first == entry.albumGroup }?.let {
            metadata.setArtworkData(it.second, MediaMetadata.PICTURE_TYPE_FRONT_COVER)
        }
        val duration = state.durationMs.takeIf { it > 0 } ?: entry.durationMs
        val item = MediaItemData.Builder(entry.entry)
            .setMediaItem(MediaItem.Builder().setMediaId(entry.entry).setMediaMetadata(metadata.build()).build())
            .setDurationUs(if (duration > 0) duration * 1_000 else androidx.media3.common.C.TIME_UNSET)
            .setIsSeekable(duration > 0)
            .build()
        // Neighbours stand in for "there is something before, after": the
        // controls skip by index, and the engine is asked instead.
        val playlist = buildList {
            if (hasBefore) add(MediaItemData.Builder("before").build())
            add(item)
            if (hasAfter) add(MediaItemData.Builder("after").build())
        }
        val shown = state
        return builder
            .setPlaybackState(if (waiting && !state.playing) STATE_BUFFERING else STATE_READY)
            .setPlaylist(playlist)
            .setCurrentMediaItemIndex(if (hasBefore) 1 else 0)
            .setContentPositionMs { shown.positionAt(SystemClock.elapsedRealtime()) }
            .build()
    }

    override fun handleSetPlayWhenReady(playWhenReady: Boolean): ListenableFuture<*> {
        // Paused by hand while waiting for the speaker: it plays on from its
        // buffer meanwhile, so it is paused here, and the waiting
        // stops; the engine hears it when the speaker is back.
        if (!playWhenReady && speakerReconnecting.value) {
            stopWaiting()
            return Futures.immediateVoidFuture()
        }
        if (playWhenReady != state.playing) client.togglePlay()
        return Futures.immediateVoidFuture()
    }

    override fun handleSeek(mediaItemIndex: Int, positionMs: Long, seekCommand: Int): ListenableFuture<*> {
        when (seekCommand) {
            COMMAND_SEEK_TO_NEXT, COMMAND_SEEK_TO_NEXT_MEDIA_ITEM -> client.next()
            COMMAND_SEEK_TO_PREVIOUS, COMMAND_SEEK_TO_PREVIOUS_MEDIA_ITEM -> client.previous()
            else -> client.seek(positionMs.coerceAtLeast(0))
        }
        return Futures.immediateVoidFuture()
    }

    override fun handleSetDeviceVolume(deviceVolume: Int, flags: Int): ListenableFuture<*> {
        client.setVolume(deviceVolume * VOLUME_STEP)
        return Futures.immediateVoidFuture()
    }

    override fun handleIncreaseDeviceVolume(flags: Int): ListenableFuture<*> {
        client.setVolume(state.volume + VOLUME_STEP)
        return Futures.immediateVoidFuture()
    }

    override fun handleDecreaseDeviceVolume(flags: Int): ListenableFuture<*> {
        client.setVolume(state.volume - VOLUME_STEP)
        return Futures.immediateVoidFuture()
    }

    override fun handleStop(): ListenableFuture<*> {
        client.stop()
        return Futures.immediateVoidFuture()
    }

    override fun handleRelease(): ListenableFuture<*> {
        scope.cancel()
        return Futures.immediateVoidFuture()
    }

    private companion object {
        /** A press of a volume key: 5 %, twenty steps from silent to full. */
        const val VOLUME_STEP = 5
        const val VOLUME_STEPS = 100 / VOLUME_STEP
    }
}

@androidx.annotation.OptIn(UnstableApi::class)
class PlaybackService : MediaSessionService() {
    private var session: MediaSession? = null
    private var offlineSession: MediaSession? = null

    override fun onCreate() {
        super.onCreate()
        Diagnostics.note("playback service created")
        val app = application as MelodyApp
        val open = PendingIntent.getActivity(
            this, 0, Intent(this, MainActivity::class.java),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
        )
        session = MediaSession.Builder(
            this,
            EnginePlayer(
                app.followed,
                app::coversOf,
                app.speakerReconnecting,
                app.audition.active,
                app::stopWaitingForSpeaker,
            ) { app.settings.speakerName },
        )
            .setSessionActivity(open)
            .build()
            // Nothing binds to this service -- no controller asks for the
            // session -- so it is handed over here; without it Media3 never
            // takes charge of the notification.
            .also(::addSession)
        // Albums kept on the phone, played on it: their own controls.
        offlineSession = MediaSession.Builder(this, app.offlinePlayer.player)
            .setId("offline")
            .setSessionActivity(open)
            .build()
            .also(::addSession)
    }

    override fun onGetSession(controllerInfo: MediaSession.ControllerInfo): MediaSession? = session

    override fun onTaskRemoved(rootIntent: Intent?) {
        Diagnostics.note("task removed")
        // Swiped away while the engine is not playing: nothing to control.
        val playing = session?.player?.playWhenReady == true || offlineSession?.player?.playWhenReady == true
        if (!playing) stopSelf()
    }

    override fun onDestroy() {
        Diagnostics.note("playback service destroyed")
        session?.run {
            player.release()
            release()
        }
        session = null
        // The offline player belongs to the app, not to this service.
        offlineSession?.release()
        offlineSession = null
        super.onDestroy()
    }
}
