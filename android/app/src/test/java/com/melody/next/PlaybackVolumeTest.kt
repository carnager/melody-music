// SPDX-License-Identifier: GPL-3.0-only
package com.melody.next

import com.melody.next.engine.Output
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class PlaybackVolumeTest {
    private val phone = Output(
        id = "agent:Pixel 10 Pro",
        name = "Pixel 10 Pro",
        local = false,
        online = true,
        selected = true,
    )
    private val engineSpeakers = Output(
        id = "local",
        name = "gemenon",
        local = true,
        online = true,
        selected = true,
    )
    private val receiver = Output(
        id = "upnp:uuid:marantz",
        name = "Marantz CINEMA 70s",
        local = false,
        online = true,
        selected = true,
    )

    @Test
    fun onlyTheControlledSpeakerStaysInTheSelectorWhileOffline() {
        val away = phone.copy(online = false, occupied = true)
        assertTrue(away.showInSelector)
        assertFalse(away.copy(selected = false).showInSelector)
        assertTrue(away.copy(selected = false, online = true).showInSelector)
    }

    @Test
    fun staysLocalBeforeOutputsArrive() {
        assertFalse(
            isRemoteOutput(
                outputs = emptyList(),
                speakerName = "Pixel 10 Pro",
                phoneLoaded = false,
                hasTrack = true,
            ),
        )
    }

    @Test
    fun staysLocalWhenIdle() {
        assertFalse(
            isRemoteOutput(
                outputs = listOf(receiver),
                speakerName = "Pixel 10 Pro",
                phoneLoaded = false,
                hasTrack = false,
            ),
        )
    }

    @Test
    fun staysLocalWhenThisPhoneIsSelected() {
        assertFalse(
            isRemoteOutput(
                outputs = listOf(engineSpeakers.copy(selected = false), phone),
                speakerName = "Pixel 10 Pro",
                phoneLoaded = false,
                hasTrack = true,
            ),
        )
    }

    @Test
    fun staysLocalWhenThisPhoneWasRenamedOnTheEngine() {
        val renamed = phone.copy(name = "My Phone")
        assertTrue(renamed.isThisPhone("Pixel 10 Pro"))
        assertFalse(
            isRemoteOutput(
                outputs = listOf(renamed),
                speakerName = "Pixel 10 Pro",
                phoneLoaded = false,
                hasTrack = true,
            ),
        )
    }

    @Test
    fun staysLocalWhileThePhonePlayerItselfIsLoaded() {
        assertFalse(
            isRemoteOutput(
                outputs = listOf(receiver),
                speakerName = "Pixel 10 Pro",
                phoneLoaded = true,
                hasTrack = true,
            ),
        )
    }

    @Test
    fun volumeFollowsTheControlledRoomWhenThisPhoneHasItsOwnQueue() {
        val here = phone.copy(selected = false, playback = "phone", status = "playing")
        val room = receiver.copy(playback = "main", status = "playing")
        assertTrue(isRemoteOutput(listOf(here, room), phone.name, phoneLoaded = true, hasTrack = true))
        assertFalse(isRemoteOutput(listOf(here, room.copy(online = false)), phone.name, phoneLoaded = true, hasTrack = true))
    }

    @Test
    fun usesRemoteVolumeWhenPlayingOnAnotherOutput() {
        assertTrue(
            isRemoteOutput(
                outputs = listOf(phone.copy(selected = false), receiver),
                speakerName = "Pixel 10 Pro",
                phoneLoaded = false,
                hasTrack = true,
            ),
        )
        assertTrue(
            isRemoteOutput(
                outputs = listOf(engineSpeakers, phone.copy(selected = false)),
                speakerName = "Pixel 10 Pro",
                phoneLoaded = false,
                hasTrack = true,
            ),
        )
    }
}
