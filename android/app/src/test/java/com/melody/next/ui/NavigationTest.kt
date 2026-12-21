// SPDX-License-Identifier: GPL-3.0-only
package com.melody.next.ui

import com.melody.next.engine.EngineList
import org.junit.Assert.*
import org.junit.Test

class NavigationTest {
    private val playlist = LibraryLevel.ListPage(EngineList("id", "Night", 5, 1))
    private val album = LibraryLevel.OfflineAlbum("A")

    @Test
    fun everyDestinationIsReachableFromEveryOtherIncludingDetails() {
        for (start in Destination.entries) {
            for (end in Destination.entries) {
                val nav = Navigation()
                nav.select(start)
                nav.open(album)
                nav.select(end)
                assertEquals(end, nav.destination)
                assertFalse(nav.inDetail)
                if (end == Destination.Queue || end == Destination.Search) assertNull(nav.page.level)
            }
        }
    }

    @Test
    fun backRetracesQueueLinksPlayerAndSearch() {
        val nav = Navigation()
        nav.select(Destination.Search)
        val results = nav.page
        nav.open(album)
        val found = nav.page
        nav.select(Destination.Player)
        nav.select(Destination.Queue)
        nav.open(playlist)
        nav.back()
        assertEquals(Destination.Queue, nav.destination)
        assertFalse(nav.inDetail)
        nav.back()
        assertEquals(Destination.Player, nav.destination)
        nav.back()
        assertEquals(found, nav.page)
        nav.back()
        assertEquals(results, nav.page)
        nav.back()
        assertEquals(Destination.Library, nav.destination)
        assertFalse(nav.canGoBack)
    }

    @Test
    fun libraryAndPlaylistsKeepTheirPagesUntilReselected() {
        val nav = Navigation()
        nav.browse(LibraryLevel.Offline)
        nav.open(album)
        val detail = nav.page
        nav.select(Destination.Playlists)
        nav.open(playlist)
        val list = nav.page
        nav.select(Destination.Library)
        assertEquals(detail, nav.page)
        nav.select(Destination.Library)
        assertEquals(LibraryLevel.Offline, nav.page.level)
        assertFalse(detail.id in nav.pageIds)
        nav.select(Destination.Playlists)
        assertEquals(list, nav.page)
        nav.select(Destination.Playlists)
        assertEquals(LibraryLevel.Lists, nav.page.level)
    }

    @Test
    fun alternatingTabsDoesNotBuildABackLoop() {
        val nav = Navigation()
        repeat(30) {
            nav.select(Destination.Queue)
            nav.select(Destination.Playlists)
        }
        nav.back()
        assertEquals(Destination.Queue, nav.destination)
        nav.back()
        assertEquals(Destination.Library, nav.destination)
        assertFalse(nav.canGoBack)
    }

    @Test
    fun anotherEngineGetsFreshPages() {
        val nav = Navigation()
        nav.select(Destination.Playlists)
        nav.open(playlist)
        nav.select(Destination.Settings)
        val old = nav.pageIds
        nav.reset()
        assertTrue(nav.pageIds.intersect(old).isEmpty())
        assertFalse(nav.canGoBack)
        assertEquals(LibraryLevel.Artists, nav.page.level)
        nav.select(Destination.Playlists)
        assertEquals(LibraryLevel.Lists, nav.page.level)
    }

    @Test
    fun metadataChangesPreserveThePageAndItsReturnPath() {
        val nav = Navigation()
        nav.select(Destination.Queue)
        nav.open(playlist)
        val id = nav.page.id
        val renamed = playlist.copy(list = playlist.list.copy(name = "Day"))
        nav.updateLevels { if (it == playlist) renamed else it }
        assertEquals(id, nav.page.id)
        assertEquals(renamed, nav.page.level)
        nav.back()
        assertEquals(Destination.Queue, nav.destination)
        assertFalse(nav.inDetail)
    }
}
