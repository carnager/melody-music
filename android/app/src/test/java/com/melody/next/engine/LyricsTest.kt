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
}
