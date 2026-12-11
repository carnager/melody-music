// SPDX-License-Identifier: GPL-3.0-only
package com.melody.next.engine

import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.withContext
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder
import java.security.MessageDigest
import kotlin.math.abs
import kotlin.math.roundToInt

/**
 * Fallback lyrics lookup via LRCLIB (lrclib.net) when the engine has no local
 * `.lrc` or embedded lyrics for a track. Mirrors the desktop LRCLIB provider:
 * exact `/api/get` when duration is known (respecting confirmed instrumentals),
 * falling back to `/api/search` within ±5 s preferring synced lyrics, retrying
 * once without trailing edition/featuring suffixes, and caching hits for 30
 * days and misses for 24 hours.
 */
class LrcLib(
    private val cacheDir: File,
    private val fetch: suspend (String) -> HttpAnswer = ::defaultFetch,
    private val nowMs: () -> Long = System::currentTimeMillis,
) {
    data class HttpAnswer(val status: Int, val body: String, val retryAfterSeconds: Double? = null)

    suspend fun lookup(artist: String, title: String, album: String = "", durationMs: Long = -1L): Lyrics? {
        val cleanArtist = artist.trim()
        val cleanTitle = title.trim()
        val cleanAlbum = album.trim()
        if (cleanArtist.isEmpty() || cleanTitle.isEmpty()) return null
        val seconds = if (durationMs > 0L) (durationMs / 1000.0).roundToInt() else 0

        val cacheFile = File(cacheDir, cacheKey(cleanArtist, cleanTitle, cleanAlbum, seconds))
        readCache(cacheFile)?.let { cached ->
            return cached.text?.let { Lyrics.parseLrc(it, source = "LRCLIB") }
        }

        val (text, instrumental) = find(cleanArtist, cleanTitle, cleanAlbum, seconds)
        writeCache(cacheFile, text, instrumental)
        return text?.let { Lyrics.parseLrc(it, source = "LRCLIB") }
    }

    private data class CachedEntry(val text: String?, val instrumental: Boolean)

    private suspend fun readCache(file: File): CachedEntry? = withContext(Dispatchers.IO) {
        if (!file.isFile) return@withContext null
        runCatching {
            val json = JSONObject(file.readText(Charsets.UTF_8))
            val savedAt = json.optLong("saved_at", 0L)
            val text = if (json.isNull("lyrics")) null else json.optString("lyrics").ifEmpty { null }
            val instrumental = json.optBoolean("instrumental", false)
            val ageMs = nowMs() - savedAt
            val keepMs = if (text != null || instrumental) FOUND_KEPT_MS else MISSING_KEPT_MS
            if (ageMs in 0 until keepMs) CachedEntry(text, instrumental) else null
        }.getOrNull()
    }

    private suspend fun writeCache(file: File, text: String?, instrumental: Boolean) = withContext(Dispatchers.IO) {
        runCatching {
            cacheDir.mkdirs()
            val payload = JSONObject()
                .put("saved_at", nowMs())
                .put("lyrics", text ?: JSONObject.NULL)
                .put("instrumental", instrumental)
            val partial = File(cacheDir, "${file.name}.partial")
            partial.writeText(payload.toString(), Charsets.UTF_8)
            if (!partial.renameTo(file)) {
                file.writeText(payload.toString(), Charsets.UTF_8)
                partial.delete()
            }
        }
    }

    private suspend fun find(artist: String, title: String, album: String, seconds: Int): Pair<String?, Boolean> {
        if (seconds > 0) {
            val query = linkedMapOf(
                "artist_name" to artist,
                "track_name" to title,
                "duration" to seconds.toString(),
            )
            if (album.isNotEmpty()) query["album_name"] = album
            val exactBody = ask("get", query)
            if (exactBody != null) {
                val record = runCatching { JSONObject(exactBody) }.getOrNull()
                if (record != null) {
                    if (record.optBoolean("instrumental", false)) return null to true
                    lyricsOf(record)?.let { return it to false }
                }
            }
        }

        searchLyrics(artist, title, seconds)?.let { return it to false }
        val simplified = stripTitleSuffixes(title)
        if (simplified != title) {
            searchLyrics(artist, simplified, seconds)?.let { return it to false }
        }
        return null to false
    }

    private suspend fun searchLyrics(artist: String, title: String, seconds: Int): String? {
        val body = ask("search", linkedMapOf("artist_name" to artist, "track_name" to title)) ?: return null
        val array = runCatching { JSONArray(body) }.getOrNull() ?: return null
        val candidates = ArrayList<JSONObject>()
        for (i in 0 until array.length()) {
            val record = array.optJSONObject(i) ?: continue
            if (lyricsOf(record) == null) continue
            if (seconds > 0) {
                val duration = record.optDouble("duration", 0.0)
                if (duration.isNaN() || abs(duration - seconds) > DURATION_TOLERANCE_SECONDS) continue
            }
            candidates += record
        }
        if (candidates.isEmpty()) return null
        candidates.sortWith(
            compareBy<JSONObject> { it.optString("syncedLyrics").isBlank() }
                .thenBy { abs(it.optDouble("duration", 0.0) - seconds) },
        )
        return lyricsOf(candidates.first())
    }

    private suspend fun ask(path: String, params: Map<String, String>): String? {
        val encoded = params.entries.joinToString("&") { (k, v) ->
            "${URLEncoder.encode(k, "UTF-8")}=${URLEncoder.encode(v, "UTF-8")}"
        }
        val url = "$API$path?$encoded"
        for (attempt in 0 until MAX_TRIES) {
            val answer = fetch(url)
            when (answer.status) {
                in 200..299 -> return answer.body
                404 -> return null
                429, 503 -> {
                    if (attempt + 1 < MAX_TRIES) {
                        val waitSeconds = (answer.retryAfterSeconds ?: 0.0)
                            .coerceAtLeast(1.5 * (attempt + 1))
                            .coerceAtMost(8.0)
                        delay((waitSeconds * 1000).toLong())
                    } else {
                        throw IOException("LRCLIB busy (${answer.status})")
                    }
                }
                else -> throw IOException("LRCLIB answered ${answer.status}")
            }
        }
        return null
    }

    companion object {
        private const val API = "https://lrclib.net/api/"
        private const val USER_AGENT = "Melody-Android/1 (https://github.com/carnager/melody-music)"
        private const val FOUND_KEPT_MS = 30L * 24 * 3600 * 1000
        private const val MISSING_KEPT_MS = 24L * 3600 * 1000
        private const val MAX_TRIES = 3
        private const val DURATION_TOLERANCE_SECONDS = 5.0

        private val TITLE_SUFFIX = Regex(
            """\s*[(\[](?:feat\.?|ft\.?|featuring|with|(?:\d{4}\s+)?remaster(?:ed)?|live|radio\s+edit|album\s+version|single\s+version|acoustic|demo|bonus\s+track|explicit|clean)[^)\]]*[)\]]\s*$""",
            RegexOption.IGNORE_CASE,
        )

        internal fun stripTitleSuffixes(title: String): String {
            var current = title
            while (true) {
                val next = TITLE_SUFFIX.replace(current, "").trim()
                if (next == current || next.isEmpty()) return current
                current = next
            }
        }

        private fun lyricsOf(record: JSONObject): String? {
            if (record.optBoolean("instrumental", false)) return null
            val synced = if (record.isNull("syncedLyrics")) "" else record.optString("syncedLyrics")
            if (synced.isNotBlank()) return synced
            val plain = if (record.isNull("plainLyrics")) "" else record.optString("plainLyrics")
            return plain.takeIf { it.isNotBlank() }
        }

        private fun cacheKey(artist: String, title: String, album: String, seconds: Int): String {
            val raw = "${artist.lowercase()}\u001f${title.lowercase()}\u001f${album.lowercase()}\u001f$seconds"
            return MessageDigest.getInstance("SHA-1").digest(raw.toByteArray(Charsets.UTF_8))
                .joinToString("") { "%02x".format(it) }
        }

        private suspend fun defaultFetch(url: String): HttpAnswer = withContext(Dispatchers.IO) {
            val connection = (URL(url).openConnection() as HttpURLConnection).apply {
                requestMethod = "GET"
                connectTimeout = 10_000
                readTimeout = 15_000
                setRequestProperty("User-Agent", USER_AGENT)
                setRequestProperty("Accept", "application/json")
            }
            try {
                val status = connection.responseCode
                val stream = if (status in 200..299) connection.inputStream else connection.errorStream
                val body = stream?.bufferedReader(Charsets.UTF_8)?.use { it.readText() }.orEmpty()
                val retryAfter = connection.getHeaderField("Retry-After")?.toDoubleOrNull()
                HttpAnswer(status, body, retryAfter)
            } catch (cancelled: CancellationException) {
                throw cancelled
            } finally {
                connection.disconnect()
            }
        }
    }
}
