// SPDX-License-Identifier: GPL-3.0-only
package com.melody.next

import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.test.StandardTestDispatcher
import kotlinx.coroutines.test.TestScope
import kotlinx.coroutines.test.advanceTimeBy
import kotlinx.coroutines.test.runCurrent
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

@OptIn(ExperimentalCoroutinesApi::class)
class SleepTimerTest {
    private val scope = TestScope(StandardTestDispatcher())
    private var paused = 0
    private val timer = SleepTimer(scope, clock = { scope.testScheduler.currentTime }) { { paused++ } }

    @Test
    fun pausesOnceWhenTheTimeIsUp() {
        timer.set(30)
        assertEquals(30, timer.minutesLeft())
        scope.advanceTimeBy(29 * 60_000L)
        scope.runCurrent()
        assertEquals(0, paused)
        assertEquals(1, timer.minutesLeft())
        scope.advanceTimeBy(60_001L)
        scope.runCurrent()
        assertEquals(1, paused)
        assertNull(timer.endsAt.value)
    }

    @Test
    fun setAgainStartsOverAndOffPausesNothing() {
        timer.set(15)
        scope.advanceTimeBy(10 * 60_000L)
        timer.set(15)
        scope.advanceTimeBy(10 * 60_000L)
        scope.runCurrent()
        assertEquals(0, paused)
        timer.set(null)
        scope.advanceTimeBy(60 * 60_000L)
        scope.runCurrent()
        assertEquals(0, paused)
        assertNull(timer.minutesLeft())
    }
}
