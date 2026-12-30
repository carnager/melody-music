# SPDX-License-Identifier: GPL-3.0-only
"""The official About plugin's engine artist photo URL, cover fallbacks,
edition-suffix folding, and graceful partial failures.

    python3 -m unittest discover -s tests/plugin-scripts
"""
import importlib.machinery
import importlib.util
import io
import json
import os
import sys
import tempfile
import unittest
from unittest import mock

PLUGIN = os.path.join(os.path.dirname(__file__), "..", "..", "plugins", "about", "about")
MBID = "05106775-5d45-4131-aecc-1177f813ba11"


def load():
    loader = importlib.machinery.SourceFileLoader("about_plugin", PLUGIN)
    spec = importlib.util.spec_from_loader("about_plugin", loader)
    module = importlib.util.module_from_spec(spec)
    loader.exec_module(module)
    return module


class OwnServer(unittest.TestCase):
    def test_it_is_asked_in_musicbrainz_orgs_place_without_waiting(self):
        about = load()
        asked = []

        def urlopen(request, timeout):
            asked.append(request.full_url)
            return io.BytesIO(b"{}")

        def turn():
            asked.append("turn")
        about.musicbrainz_turn = turn
        path = "/ws/2/artist/%s?fmt=json" % MBID
        with mock.patch.object(about.urllib.request, "urlopen", urlopen):
            with mock.patch.dict(os.environ, {"MELODY_MUSICBRAINZ": "http://server:5000"}):
                about.fetch("https://musicbrainz.org" + path)
            with mock.patch.dict(os.environ):
                os.environ.pop("MELODY_MUSICBRAINZ", None)
                about.fetch("https://musicbrainz.org" + path)
        self.assertEqual(asked, ["http://server:5000" + path,
                                 "turn", "https://musicbrainz.org" + path])


class ArtistPhoto(unittest.TestCase):
    def setUp(self):
        self.about = load()
        self.cache = tempfile.TemporaryDirectory()
        self.state = tempfile.TemporaryDirectory()
        self.about.CACHE = self.cache.name
        self.about.STATE = self.state.name
        self.asked = []
        self.answers = {}

        def fetch(url, binary=False, headers=None):
            self.asked.append(url)
            if url not in self.answers:
                raise self.about.FetchError("unreachable: " + url)
            return self.answers[url]
        self.about.fetch = fetch

    def tearDown(self):
        self.cache.cleanup()
        self.state.cleanup()

    def test_engine_artist_image_comes_first_with_wikipedia_fallback(self):
        sources = self.about.artist_photo_sources(
            "/srv/music/Testament/Low/01.flac", "Testament", MBID,
            "https://upload.wikimedia.org/now.jpg",
        )
        self.assertIsInstance(sources, list)
        self.assertEqual(len(sources), 2)
        self.assertTrue(sources[0].startswith("melody://artist-image?"))
        self.assertIn("artist=Testament", sources[0])
        self.assertIn("mbid=" + MBID, sources[0])
        self.assertIn("path=%2Fsrv%2Fmusic%2FTestament%2FLow%2F01.flac", sources[0])
        self.assertEqual(sources[1], "https://upload.wikimedia.org/now.jpg")

    def test_engine_artist_image_alone_without_wikipedia_photo(self):
        source = self.about.artist_photo_sources("", "Testament", MBID, "")
        self.assertIsInstance(source, str)
        self.assertTrue(source.startswith("melody://artist-image?"))
        self.assertIn("artist=Testament", source)
        self.assertIn("mbid=" + MBID, source)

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
        group = "rg-now"
        self.about.keep("artist-told-%s-en" % MBID, {
            "name": "Prong (MusicBrainz)",
            "kind": "Group",
            "where": "New York, United States",
            "when": "since 1986",
            "summary": "American metal band.",
            "page": "https://en.wikipedia.org/wiki/Prong",
            "wikipedia_photo": "",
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
                "path": "/srv/music/Prong/Prong/01.flac",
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
        image_part = next(p for p in response["parts"] if "image" in p)
        self.assertTrue(image_part["image"].startswith("melody://artist-image?"))
        self.assertIn("artist=Prong&", image_part["image"])
        artist_item = next(p for p in response["parts"] if "text" in p)
        self.assertEqual(artist_item["text"], "Prong (MusicBrainz)")
        self.assertEqual(artist_item["detail"], "Group from New York, United States · since 1986")

    def test_wikipedia_skips_redirect_to_another_wikidata_item(self):
        self.answers["https://www.wikidata.org/wiki/Special:EntityData/Q7730588.json"] = {
            "entities": {
                "Q7730588": {
                    "sitelinks": {"enwiki": {"title": "The Dom Years"}},
                }
            }
        }
        self.answers["https://en.wikipedia.org/api/rest_v1/page/summary/The_Dom_Years"] = {
            "title": "88 Fingers Louie",
            "wikibase_item": "Q274379",
            "extract": "88 Fingers Louie is an American punk rock band.",
            "content_urls": {"desktop": {"page": "https://en.wikipedia.org/wiki/88_Fingers_Louie"}},
        }
        self.assertIsNone(self.about.wikipedia("Q7730588", "en"))

    def test_album_section_omits_cached_artist_summary_duplicate(self):
        group = "rg-dom"
        bio = "88 Fingers Louie is an American punk rock band."
        page = "https://en.wikipedia.org/wiki/88_Fingers_Louie"
        self.about.keep("artist-told-%s-en" % MBID, {
            "name": "88 Fingers Louie",
            "kind": "Group",
            "where": "Chicago, United States",
            "when": "since 1993",
            "summary": bio,
            "page": page,
            "wikipedia_photo": "",
            "links": {"Wikipedia": page, "MusicBrainz": "https://musicbrainz.org/artist/" + MBID},
        })
        self.about.keep("album-%s-en" % group, {
            "title": "The Dom Years",
            "artist": "88 Fingers Louie",
            "kind": "EP",
            "date": "1997-02-11",
            "label": "Fat Wreck Chords",
            "summary": bio,
            "links": {
                "Wikipedia": page,
                "MusicBrainz": "https://musicbrainz.org/release-group/" + group,
            },
        })
        payload = {
            "playing": {
                "path": "/srv/music/88 Fingers Louie/The Dom Years/01.flac",
                "title": "Song",
                "artist": "88 Fingers Louie",
                "album": "The Dom Years",
                "album_artist": "88 Fingers Louie",
                "tags": {
                    "albumartist": ["88 Fingers Louie"],
                    "musicbrainzalbumartistid": [MBID],
                    "musicbrainzreleasegroupid": [group],
                },
            },
            "settings": {"missing": False},
        }
        old_in, old_out = sys.stdin, sys.stdout
        sys.stdin = io.StringIO(json.dumps(payload))
        sys.stdout = out = io.StringIO()
        try:
            self.about.main()
        finally:
            sys.stdin, sys.stdout = old_in, old_out
        response = json.loads(out.getvalue())
        paragraphs = [p["paragraph"] for p in response["parts"] if "paragraph" in p]
        self.assertEqual(paragraphs, [bio])
        wiki_links = [p for p in response["parts"] if p.get("link") == "Wikipedia"]
        self.assertEqual(len(wiki_links), 1)
        self.assertEqual(wiki_links[0]["detail"], "88 Fingers Louie")


if __name__ == "__main__":
    unittest.main()
