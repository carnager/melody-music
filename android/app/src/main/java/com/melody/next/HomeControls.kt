// SPDX-License-Identifier: GPL-3.0-only
package com.melody.next

import android.app.PendingIntent
import android.appwidget.AppWidgetManager
import android.appwidget.AppWidgetProvider
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.os.Build
import android.service.quicksettings.Tile
import android.service.quicksettings.TileService
import android.widget.RemoteViews
import androidx.media3.common.util.UnstableApi
import com.melody.next.engine.ConnectionState
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.Job
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.flow.flatMapLatest
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeoutOrNull

/**
 * What plays, for the controls outside the app -- the home screen's widget
 * and the quick settings tile: the phone's own player while it has an
 * album, else the engine the phone follows.
 */
data class Glance(
    val title: String,
    val artist: String,
    val playing: Boolean,
    /** Names the cover, so it is fetched once per album. */
    val coverIdentity: String?,
)

/** The widget's and the tile's way to what plays: kept up to date while the app runs. */
@UnstableApi
@OptIn(ExperimentalCoroutinesApi::class)
class HomeControls(private val app: MelodyApp) {
    private var cover: Pair<String, Bitmap?>? = null
    private var fetching: Job? = null

    @Volatile
    var glance = Glance("", "", false, null)
        private set

    fun start() {
        app.scope.launch {
            app.followed.flatMapLatest { engine ->
                combine(engine.state, engine.playing, app.offlinePlayer.state) { state, playing, offline ->
                    val kept = offline.album
                    if (kept != null) {
                        Glance(
                            offline.track?.entry?.title?.ifEmpty { null } ?: kept.album.album,
                            offline.track?.entry?.artist?.ifEmpty { null } ?: kept.album.artist,
                            offline.playing,
                            "kept:" + kept.album.key,
                        )
                    } else {
                        Glance(playing?.title.orEmpty(), playing?.artist.orEmpty(), state.playing, playing?.albumGroup)
                    }
                }
            }
                .distinctUntilChanged()
                .collect { next ->
                    glance = next
                    fetchCover(next)
                    show()
                }
        }
    }

    /** What the buttons do: the phone's own player while it has an album, else the engine -- once it is reached. */
    suspend fun act(action: String) {
        val offline = app.offlinePlayer
        if (offline.state.value.active) {
            when (action) {
                TOGGLE -> offline.toggle()
                NEXT -> offline.next()
                PREVIOUS -> offline.previous()
            }
            return
        }
        val engine = app.followed.value
        // Started for the press, the app has yet to reach the engine.
        withTimeoutOrNull(5_000) { engine.connection.first { it is ConnectionState.Connected } } ?: return
        withTimeoutOrNull(2_000) { engine.queue.first { it.isNotEmpty() } }
        when (action) {
            TOGGLE -> engine.togglePlay()
            NEXT -> engine.next()
            PREVIOUS -> engine.previous()
        }
    }

    private fun fetchCover(now: Glance) {
        val identity = now.coverIdentity
        if (identity == null || cover?.first == identity) return
        fetching?.cancel()
        fetching = app.scope.launch {
            val bitmap = withContext(Dispatchers.IO) {
                val kept = app.offlinePlayer.state.value.album
                if (identity.startsWith("kept:") && kept != null) {
                    BitmapFactory.decodeFile(kept.cover.path)
                } else {
                    val engine = app.followed.value
                    val entry = engine.playing.value ?: return@withContext null
                    app.coversOf(engine).bytes(CoverKey(path = entry.path, group = entry.albumGroup), 256)
                        ?.let { BitmapFactory.decodeByteArray(it, 0, it.size) }
                }
            }
            cover = identity to bitmap
            show()
        }
    }

    private fun show() {
        showWidgets()
        TileService.requestListeningState(app, ComponentName(app, PlayTile::class.java))
    }

    private fun showWidgets() {
        val manager = AppWidgetManager.getInstance(app)
        val ids = manager.getAppWidgetIds(ComponentName(app, PlayerWidget::class.java))
        if (ids.isEmpty()) return
        manager.updateAppWidget(ids, views())
    }

    /** The widget as it should look now. */
    fun views(): RemoteViews {
        val now = glance
        return RemoteViews(app.packageName, R.layout.widget_player).apply {
            setTextViewText(R.id.widget_title, now.title.ifEmpty { app.getString(R.string.app_name) })
            setTextViewText(R.id.widget_artist, now.artist)
            setImageViewResource(R.id.widget_toggle, if (now.playing) R.drawable.widget_pause else R.drawable.widget_play)
            val shown = cover?.takeIf { it.first == now.coverIdentity }?.second
            if (shown != null) setImageViewBitmap(R.id.widget_cover, shown)
            else setImageViewResource(R.id.widget_cover, R.drawable.ic_launcher_monochrome)
            setOnClickPendingIntent(R.id.widget_toggle, press(TOGGLE))
            setOnClickPendingIntent(R.id.widget_next, press(NEXT))
            setOnClickPendingIntent(R.id.widget_previous, press(PREVIOUS))
            setOnClickPendingIntent(
                R.id.widget_root,
                PendingIntent.getActivity(
                    app, 0, Intent(app, MainActivity::class.java),
                    PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
                ),
            )
        }
    }

    private fun press(action: String): PendingIntent = PendingIntent.getBroadcast(
        app, action.hashCode(), Intent(app, PlayerWidget::class.java).setAction(action),
        PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
    )

    companion object {
        const val TOGGLE = "com.melody.next.TOGGLE"
        const val NEXT = "com.melody.next.NEXT"
        const val PREVIOUS = "com.melody.next.PREVIOUS"
    }
}

/** What plays, on the home screen, with play, pause and skip. */
@UnstableApi
class PlayerWidget : AppWidgetProvider() {
    override fun onUpdate(context: Context, manager: AppWidgetManager, ids: IntArray) {
        manager.updateAppWidget(ids, MelodyApp.instance.controls.views())
    }

    override fun onReceive(context: Context, intent: Intent) {
        when (val action = intent.action) {
            HomeControls.TOGGLE, HomeControls.NEXT, HomeControls.PREVIOUS -> {
                val pending = goAsync()
                val app = MelodyApp.instance
                app.scope.launch {
                    try {
                        app.controls.act(action)
                    } finally {
                        pending.finish()
                    }
                }
            }
            else -> super.onReceive(context, intent)
        }
    }
}

/** Play and pause from quick settings, what plays named under it. */
@UnstableApi
class PlayTile : TileService() {
    override fun onStartListening() {
        val tile = qsTile ?: return
        val now = MelodyApp.instance.controls.glance
        tile.state = if (now.playing) Tile.STATE_ACTIVE else Tile.STATE_INACTIVE
        tile.label = now.title.ifEmpty { getString(R.string.tile_label) }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) tile.subtitle = now.artist
        tile.updateTile()
    }

    override fun onClick() {
        val app = MelodyApp.instance
        app.scope.launch {
            app.controls.act(HomeControls.TOGGLE)
            onStartListening()
        }
    }
}
