// SPDX-License-Identifier: GPL-3.0-only
package com.melody.next.engine

import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class LyricsTest {
    private fun read(json: String) = Lyrics.from(JSONObject(json))

    @Test
    fun syncedLinesSayWhichIsSungNow() {
        val lyrics = read("""{"source":"lrc","synced":true,"lines":[
            {"time_ms":1000,"text":"one"},{"time_ms":5000,"text":"two"},{"time_ms":9000,"text":"three"}]}""")!!
        assertTrue(lyrics.synced)
        assertEquals(-1, lyrics.lineAt(500))
        assertEquals(0, lyrics.lineAt(1000))
        assertEquals(1, lyrics.lineAt(8999))
        assertEquals(2, lyrics.lineAt(60_000))
    }

    @Test
    fun unsyncedWordsLightNoLine() {
        val lyrics = read("""{"source":"tag","synced":false,"lines":[{"text":"one"},{"text":"two"}]}""")!!
        assertFalse(lyrics.synced)
        assertEquals(-1, lyrics.lineAt(3000))
    }

    @Test
    fun saidToBeSyncedWithoutTimesIsShownAsPlainWords() {
        val lyrics = read("""{"source":"tag","synced":true,"lines":[{"text":"one"},{"time_ms":null,"text":"two"}]}""")!!
        assertFalse(lyrics.synced)
    }

    @Test
    fun noWordsAtAllAreNone() {
        assertNull(read("""{"source":"tag","synced":false,"lines":[{"text":"  "},{"text":""}]}"""))
        assertNull(read("""{"source":"tag","synced":false}"""))
    }

    @Test
    fun parsesSyncedLrcWithMultipleTimestampsAndMetadata() {
        val raw = """
            [ti:Test Song]
            [ar:Test Artist]
            [00:12.50]First line
            [00:05.00][01:02.125]Repeated hook
        """.trimIndent()
        val parsed = Lyrics.parseLrc(raw, source = "LRCLIB")!!
        assertTrue(parsed.synced)
        assertEquals("LRCLIB", parsed.source)
        assertEquals(3, parsed.lines.size)
        assertEquals(5_000L, parsed.lines[0].timeMs)
        assertEquals("Repeated hook", parsed.lines[0].text)
        assertEquals(12_500L, parsed.lines[1].timeMs)
        assertEquals("First line", parsed.lines[1].text)
        assertEquals(62_125L, parsed.lines[2].timeMs)
        assertEquals("Repeated hook", parsed.lines[2].text)
    }

    @Test
    fun parsesPlainTextWhenNoTimestampsPresent() {
        val parsed = Lyrics.parseLrc("Line one\nLine two\n", source = "LRCLIB")!!
        assertFalse(parsed.synced)
        assertEquals("LRCLIB", parsed.source)
        assertEquals(listOf("Line one", "Line two"), parsed.lines.map { it.text })
    }
}
