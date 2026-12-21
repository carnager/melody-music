// SPDX-License-Identifier: GPL-3.0-only
package com.melody.next.ui

import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue

enum class Destination { Library, Search, Playlists, Queue, Player, Settings }

/**
 * Each tab keeps its place. Visiting it again moves it to the front of the
 * history, so alternating tabs never builds a loop. A link belongs to the
 * screen it came from, even when that screen is the player or the queue.
 */
class Navigation {
    data class Page(val id: Int, val level: LibraryLevel?)

    private var nextId = 0
    private fun root(destination: Destination) = Page(++nextId, when (destination) {
        Destination.Library -> LibraryLevel.Artists
        Destination.Playlists -> LibraryLevel.Lists
        else -> null
    })

    private var paths by mutableStateOf(Destination.entries.associateWith { listOf(root(it)) })
    private var history by mutableStateOf(listOf(Destination.Library))
    val destination get() = history.last()
    private val path get() = paths.getValue(destination)
    val page get() = path.last()
    val inDetail get() = path.size > 1
    val canGoBack get() = inDetail || history.size > 1
    val pageIds get() = paths.values.flatten().map { it.id }.toSet()

    fun reset() {
        paths = Destination.entries.associateWith { listOf(root(it)) }
        history = listOf(Destination.Library)
    }

    private fun replacePath(pages: List<Page>) {
        paths = paths + (destination to pages)
    }

    fun select(target: Destination) {
        if (target == destination) {
            replacePath(path.take(1))
            return
        }
        // Links opened from a transient surface go back there with Back.
        // Its own shortcut always opens the surface itself.
        if (target != Destination.Library && target != Destination.Playlists) {
            paths = paths + (target to paths.getValue(target).take(1))
        }
        history = if (target == Destination.Library) listOf(target) else history - target + target
    }

    fun browse(top: LibraryLevel) {
        require(top in topLevels)
        select(Destination.Library)
        replacePath(listOf(Page(++nextId, top)))
    }

    fun open(level: LibraryLevel) {
        replacePath(path + Page(++nextId, level))
    }

    fun back() {
        if (inDetail) replacePath(path.dropLast(1))
        else if (history.size > 1) history = history.dropLast(1)
    }

    fun updateLevels(change: (LibraryLevel) -> LibraryLevel) {
        paths = paths.mapValues { (_, pages) ->
            pages.map { page -> page.copy(level = page.level?.let(change)) }
        }
    }
}
