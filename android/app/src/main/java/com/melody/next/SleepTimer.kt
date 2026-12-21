// SPDX-License-Identifier: GPL-3.0-only
package com.melody.next

import android.os.SystemClock
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.launch

/**
 * Pauses what plays after a while: kept by the phone, since it is the
 * phone's owner who falls asleep. It counts on the monotonic clock, and
 * remembers what to pause when set, on the engine followed or the
 * phone's own player.
 */
class SleepTimer(
    private val scope: CoroutineScope,
    private val clock: () -> Long = { SystemClock.elapsedRealtime() },
    private val capture: () -> (() -> Unit),
) {
    private val _endsAt = MutableStateFlow<Long?>(null)
    /** When it runs out, on the monotonic clock; null when it is off. */
    val endsAt: StateFlow<Long?> = _endsAt
    private var running: Job? = null

    /** Minutes from now; null turns it off. */
    fun set(minutes: Int?) {
        running?.cancel()
        if (minutes == null || minutes <= 0) {
            _endsAt.value = null
            return
        }
        val pause = capture()
        val ends = clock() + minutes * 60_000L
        _endsAt.value = ends
        running = scope.launch {
            delay(ends - clock())
            _endsAt.value = null
            pause()
        }
    }

    /** Minutes left, rounded up; null when off. */
    fun minutesLeft(now: Long = clock()): Int? = _endsAt.value?.let { ((it - now + 59_999) / 60_000).toInt().coerceAtLeast(0) }
}
