# SPDX-License-Identifier: GPL-3.0-only
"""The official About plugin's artist photo, cover fallbacks, edition-suffix
folding, and graceful partial failures.

    python3 -m unittest discover -s tests/plugin-scripts
"""
import importlib.machinery
import importlib.util
import os
import tempfile
import time
import unittest

PLUGIN = os.path.join(os.path.dirname(__file__), "..", "..", "plugins", "about", "about")
MBID = "05106775-5d45-4131-aecc-1177f813ba11"
TOLD = {"discogs": "250001", "wikipedia_photo": "https://upload.wikimedia.org/now.jpg"}
FANART = "https://webservice.fanart.tv/v3/music/%s?api_key=key" % MBID
DISCOGS = "https://api.discogs.com/artists/250001"


def load():
    loader = importlib.machinery.SourceFileLoader("about_plugin", PLUGIN)
    spec = importlib.util.spec_from_loader("about_plugin", loader)
    module = importlib.util.module_from_spec(spec)
    loader.exec_module(module)
    return module


class ArtistPhoto(unittest.TestCase):
    def setUp(self):
        self.about = load()
        self.cache = tempfile.TemporaryDirectory()
        self.state = tempfile.TemporaryDirectory()
        self.about.CACHE = self.cache.name
        self.about.STATE = self.state.name
        self.asked = []
        self.answers = {
            FANART: {"artistthumb": [{"url": "https://assets.fanart.tv/few.jpg", "likes": "2"},
                                     {"url": "https://assets.fanart.tv/most.jpg", "likes": "11"}]},
            DISCOGS: {"images": [{"type": "secondary", "uri": "https://i.discogs.com/b.jpg"},
                                 {"type": "primary", "uri": "https://i.discogs.com/a.jpg"}]},
        }

        def fetch(url, binary=False, headers=None):
            self.asked.append(url)
            if url not in self.answers:
                raise self.about.FetchError("unreachable: " + url)
            return self.answers[url]
        self.about.fetch = fetch

    def tearDown(self):
        self.cache.cleanup()
        self.state.cleanup()

    def photo(self, fanart_key="", token=""):
        return self.about.artist_photo(MBID, TOLD, fanart_key, token)

    def test_the_photo_liked_most_on_fanart_tv_comes_first_with_wiki_fallback(self):
        self.assertEqual(
            self.photo("key", "token"),
            ["https://assets.fanart.tv/most.jpg", "https://upload.wikimedia.org/now.jpg"],
        )

    def test_discogs_where_fanart_tv_has_none_and_wikipedia_without_keys(self):
        self.answers[FANART] = None
        self.assertEqual(
            self.photo("key", "token"),
            ["https://i.discogs.com/a.jpg", "https://upload.wikimedia.org/now.jpg"],
        )
        self.assertEqual(self.photo(), "https://upload.wikimedia.org/now.jpg")

    def test_kept_a_week_and_asked_anew_for_a_key_given(self):
        self.assertEqual(self.photo(), "https://upload.wikimedia.org/now.jpg")
        self.asked.clear()
        self.assertEqual(self.photo(), "https://upload.wikimedia.org/now.jpg")
        self.assertEqual(self.asked, [])
        self.assertEqual(
            self.photo("key"),
            ["https://assets.fanart.tv/most.jpg", "https://upload.wikimedia.org/now.jpg"],
        )

    def test_a_source_that_did_not_answer_is_asked_again_after_an_hour(self):
        del self.answers[FANART]
        self.assertEqual(self.photo("key"), "https://upload.wikimedia.org/now.jpg")
        self.asked.clear()
        self.assertEqual(self.photo("key"), "https://upload.wikimedia.org/now.jpg")
        self.assertEqual(self.asked, [])
        self.answers[FANART] = {"artistthumb": [{"url": "https://assets.fanart.tv/most.jpg"}]}
        kept = os.path.join(self.cache.name, "photo-url-%s-f" % MBID)
        an_hour_ago = time.time() - self.about.RETRY - 1
        os.utime(kept, (an_hour_ago, an_hour_ago))
        self.assertEqual(
            self.photo("key"),
            ["https://assets.fanart.tv/most.jpg", "https://upload.wikimedia.org/now.jpg"],
        )

    def test_edition_suffixes_fold_to_base_title_and_cover_fallbacks_work(self):
        self.assertEqual(
            self.about.folded("Master of Puppets (2017 Remastered Deluxe Edition)"),
            self.about.folded("Master of Puppets"),
        )
        self.assertEqual(
            self.about.folded("Lateralus [Bonus Track Version]"),
            self.about.folded("Lateralus"),
        )
        self.assertEqual(
            self.about.cover_value("group-1", "https://i.discogs.com/t.jpg"),
            ["https://coverartarchive.org/release-group/group-1/front-250",
             "https://i.discogs.com/t.jpg"],
        )
        self.assertEqual(
            self.about.cover_value("group-1", ""),
            "https://coverartarchive.org/release-group/group-1/front-250",
        )

    def test_wikipedia_failure_does_not_break_artist_section(self):
        self.answers["https://musicbrainz.org/ws/2/artist/%s?inc=url-rels&fmt=json" % MBID] = {
            "name": "Band",
            "type": "Group",
            "relations": [{"type": "wikidata", "url": {"resource": "https://www.wikidata.org/wiki/Q42"}}],
        }
        told = self.about.about_artist(MBID, "en")
        self.assertEqual(told["name"], "Band")
        self.assertEqual(told["summary"], "")
        self.assertIn("MusicBrainz", told["links"])

    def test_missing_albums_hide_and_unhide(self):
        told = {"source": "dropwatch", "albums": [
            {"id": "g1", "title": "First", "date": "2020-01-01", "kind": "Album",
             "url": "https://musicbrainz.org/release-group/g1"},
            {"id": "g2", "title": "Second (Deluxe Edition)", "date": "2022-01-01", "kind": "Album",
             "url": "https://musicbrainz.org/release-group/g2"},
        ]}
        owned = [{"album": "Second", "tags": {}}]
        parts = self.about.missing_albums(MBID, "Band", owned, {}, told)
        rows = [p for p in parts if "track" in p]
        self.assertEqual([r["track"] for r in rows], ["First"])
        hide_btn = next(b for b in rows[0]["buttons"] if b.get("action") == "hide")
        self.about.handle_action({"id": "hide", "value": hide_btn["value"]}, "Band", owned, {}, told)
        parts_after = self.about.missing_albums(MBID, "Band", owned, {}, told)
        self.assertEqual([p for p in parts_after if "track" in p], [])
        self.assertTrue(any(p.get("status") == "All 1 hidden" for p in parts_after))
        self.about.handle_action({"id": "unhide-artist", "value": "band"}, "Band", owned, {}, told)
        parts_restored = self.about.missing_albums(MBID, "Band", owned, {}, told)
        self.assertEqual([p["track"] for p in parts_restored if "track" in p], ["First"])

    def test_emits_three_clear_sections_with_empty_body_title(self):
        import io
        import json
        import sys

        group = "rg-now"
        self.about.keep("artist-told-%s-en" % MBID, {
            "name": "Prong",
            "kind": "Group",
            "where": "New York, United States",
            "when": "since 1986",
            "summary": "American metal band.",
            "page": "https://en.wikipedia.org/wiki/Prong",
            "wikipedia_photo": "",
            "discogs": "",
            "links": {"MusicBrainz": "https://musicbrainz.org/artist/" + MBID},
        })
        self.about.keep("album-%s-en" % group, {
            "title": "Prong",
            "artist": "Prong",
            "kind": "Album",
            "date": "2026-01-01",
            "label": "Steamhammer",
            "summary": "Self-titled album.",
            "links": {"MusicBrainz": "https://musicbrainz.org/release-group/" + group},
        })
        payload = {
            "playing": {
                "title": "Our Continuance",
                "artist": "Prong",
                "album": "Prong",
                "album_artist": "Prong",
                "tags": {
                    "albumartist": ["Prong"],
                    "musicbrainzalbumartistid": [MBID],
                    "musicbrainzreleasegroupid": [group],
                },
            },
            "artist_albums": [{"album": "Prong", "tags": {"musicbrainzreleasegroupid": [group]}}],
            "discography": {
                "source": "dropwatch",
                "albums": [
                    {"id": group, "title": "Prong", "date": "2026-01-01", "kind": "Album",
                     "url": "https://musicbrainz.org/release-group/" + group},
                    {"id": "rg-old", "title": "Cleansing", "date": "1994-01-25", "kind": "Album",
                     "url": "https://musicbrainz.org/release-group/rg-old"},
                ],
            },
            "settings": {},
        }
        old_in, old_out = sys.stdin, sys.stdout
        sys.stdin = io.StringIO(json.dumps(payload))
        sys.stdout = out = io.StringIO()
        try:
            self.about.main()
        finally:
            sys.stdin, sys.stdout = old_in, old_out
        response = json.loads(out.getvalue())
        self.assertEqual(response["title"], "")
        headings = [p["heading"] for p in response["parts"] if "heading" in p]
        self.assertEqual(headings, ["Artist", "Album", "Missing albums (1)"])
        artist_item = next(p for p in response["parts"] if "text" in p)
        self.assertEqual(artist_item["text"], "Prong")
        self.assertEqual(artist_item["detail"], "Group from New York, United States · since 1986")


if __name__ == "__main__":
    unittest.main()
