// SPDX-License-Identifier: GPL-3.0-only
package com.melody.next.engine

import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.nio.file.Files

class LrcLibTest {
    private fun tempDir(): File = Files.createTempDirectory("melody-lrclib-test-").toFile().apply { deleteOnExit() }

    @Test
    fun exactMatchIsParsedAndCachedOnDisk() = runBlocking {
        val dir = tempDir()
        val asked = ArrayList<String>()
        val client = LrcLib(dir, fetch = { url ->
            asked += url
            LrcLib.HttpAnswer(
                200,
                """{"syncedLyrics":"[00:10.00]Hello world\n[00:20.00]Second line","instrumental":false}""",
            )
        })

        val first = client.lookup("Testament", "Low", "Low", 213_000L)!!
        assertTrue(first.synced)
        assertEquals("LRCLIB", first.source)
        assertEquals(2, first.lines.size)
        assertEquals(1, asked.size)
        assertTrue(asked.first().contains("/api/get?"))

        asked.clear()
        val cached = client.lookup("Testament", "Low", "Low", 213_000L)!!
        assertEquals(first, cached)
        assertTrue("second lookup must hit disk cache", asked.isEmpty())
    }

    @Test
    fun confirmedInstrumentalSkipsFuzzySearchAndCaches() = runBlocking {
        val dir = tempDir()
        val asked = ArrayList<String>()
        val client = LrcLib(dir, fetch = { url ->
            asked += url
            LrcLib.HttpAnswer(200, """{"instrumental":true,"plainLyrics":null,"syncedLyrics":null}""")
        })

        assertNull(client.lookup("Artist", "Orion", "Master", 507_000L))
        assertEquals(1, asked.size)
        assertTrue(asked.first().contains("/api/get?"))

        asked.clear()
        assertNull(client.lookup("Artist", "Orion", "Master", 507_000L))
        assertTrue("confirmed instrumental must be cached", asked.isEmpty())
    }

    @Test
    fun fallsBackToSearchPreferringSyncedWithinDurationAndStrippingSuffix() = runBlocking {
        val dir = tempDir()
        val asked = ArrayList<String>()
        val client = LrcLib(dir, fetch = { url ->
            asked += url
            when {
                url.contains("/api/get?") -> LrcLib.HttpAnswer(404, "")
                url.contains("Remastered") -> LrcLib.HttpAnswer(200, "[]")
                else -> LrcLib.HttpAnswer(
                    200,
                    """[
                        {"duration":200.0,"plainLyrics":"plain match","syncedLyrics":null,"instrumental":false},
                        {"duration":203.0,"plainLyrics":"synced plain","syncedLyrics":"[00:04.00]Synced match","instrumental":false},
                        {"duration":250.0,"plainLyrics":"wrong length","syncedLyrics":"[00:01.00]Too far","instrumental":false}
                    ]""",
                )
            }
        })

        val result = client.lookup("Band", "Song Name (2020 Remastered)", "Album", 200_000L)!!
        assertTrue(result.synced)
        assertEquals("Synced match", result.lines.single().text)
        assertEquals(3, asked.size)
        assertFalse(asked.last().contains("Remastered"))
    }
}
