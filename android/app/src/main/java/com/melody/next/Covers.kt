package com.melody.next

import android.content.Context
import android.graphics.BitmapFactory
import android.util.LruCache
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import com.melody.next.engine.EngineClient
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.sync.Semaphore
import kotlinx.coroutines.sync.withPermit
import kotlinx.coroutines.withContext
import java.io.File
import java.security.MessageDigest

/** Which artwork: an album by its key, a track's album, or an artist's photo. */
data class CoverKey(
    val albumKey: String? = null,
    val path: String? = null,
    val artist: String? = null,
    val group: String = "",
) {
    /** One album or artist, one image, however it was asked for. */
    val identity: String
        get() = albumKey ?: artist?.let { "artist:$it" } ?: group.ifEmpty { path ?: "" }
}

/**
 * Covers and artist photos, scaled by the engine and kept here: in memory for
 * what is on screen, on disk so scrolling back past an item -- or opening the
 * app tomorrow -- costs nothing on the network. Kept per engine, since the same
 * key on another engine is another album or artist.
 */
class Covers(context: Context, val client: EngineClient) {
    private val memory = object : LruCache<String, ImageBitmap>(48 * 1024 * 1024) {
        override fun sizeOf(key: String, value: ImageBitmap) = value.width * value.height * 4
    }
    private val directory = File(context.cacheDir, "covers").apply { mkdirs() }
    private val missing = HashSet<String>()
    // A grid asks for a screenful at once; the engine answers one at a time
    // per connection anyway, so a few in flight is plenty.
    private val fetching = Semaphore(4)
    private val _artistRevision = MutableStateFlow(0)
    /** Increments whenever an artist's photo changes on the engine so avatars reload. */
    val artistRevision: StateFlow<Int> = _artistRevision
    var engine: String = ""

    fun cached(key: CoverKey, size: Int): ImageBitmap? = memory.get(name(key, size))

    suspend fun load(key: CoverKey, size: Int): ImageBitmap? {
        val name = name(key, size)
        memory.get(name)?.let { return it }
        if (synchronized(missing) { name in missing }) return null
        return withContext(Dispatchers.IO) {
            val file = File(directory, digest(name))
            val bytes = if (file.isFile) {
                file.readBytes()
            } else {
                // Not reachable is not "no cover": only the engine's answer
                // that there is none is remembered.
                val fetched = try {
                    fetching.withPermit {
                        if (key.artist != null) client.artistArtwork(key.artist, size)
                        else client.cover(key.albumKey, key.path, size)
                    }
                } catch (failure: Exception) {
                    if (failure is kotlinx.coroutines.CancellationException) throw failure
                    return@withContext null
                }
                if (fetched == null) {
                    synchronized(missing) { missing += name }
                    return@withContext null
                }
                runCatching { file.writeBytes(fetched) }
                fetched
            }
            val bitmap = BitmapFactory.decodeByteArray(bytes, 0, bytes.size)?.asImageBitmap()
            bitmap?.also { memory.put(name, it) }
        }
    }

    /** The encoded cover, for what wants bytes -- the media notification. */
    suspend fun bytes(key: CoverKey, size: Int): ByteArray? {
        if (load(key, size) == null) return null
        return withContext(Dispatchers.IO) {
            File(directory, digest(name(key, size))).takeIf { it.isFile }?.readBytes()
        }
    }

    /** Covers may have changed: forget the ones that were not there. */
    fun forgetMissing() = synchronized(missing) { missing.clear() }

    /** An artist's photo changed on the engine: drop cached copies so views reload it. */
    fun forgetArtist(artist: String) {
        if (artist.isBlank()) return
        val key = CoverKey(artist = artist)
        for (size in listOf(128, 256, 512, 1024)) {
            val entry = name(key, size)
            memory.remove(entry)
            synchronized(missing) { missing.remove(entry) }
            runCatching { File(directory, digest(entry)).delete() }
        }
        _artistRevision.value = _artistRevision.value + 1
    }

    private fun name(key: CoverKey, size: Int) = "$engine\u0000${key.identity}\u0000$size"

    private fun digest(text: String): String =
        MessageDigest.getInstance("SHA-1").digest(text.toByteArray()).joinToString("") { "%02x".format(it) }
}
