# SPDX-License-Identifier: GPL-3.0-only
"""The official About plugin's artist photo: fanart.tv's liked most, else
Discogs's, else Wikipedia's; kept a week for the keys set, an hour where a
better source did not answer.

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
        self.about.CACHE = self.cache.name
        self.asked = []
        # What each address answers: a value, or None for not found; a
        # missing address fails as fetch fails, by exiting.
        self.answers = {
            FANART: {"artistthumb": [{"url": "https://assets.fanart.tv/few.jpg", "likes": "2"},
                                     {"url": "https://assets.fanart.tv/most.jpg", "likes": "11"}]},
            DISCOGS: {"images": [{"type": "secondary", "uri": "https://i.discogs.com/b.jpg"},
                                 {"type": "primary", "uri": "https://i.discogs.com/a.jpg"}]},
            "https://assets.fanart.tv/most.jpg": b"fanart",
            "https://i.discogs.com/a.jpg": b"discogs",
            "https://upload.wikimedia.org/now.jpg": b"wikipedia",
        }

        def fetch(url, binary=False, headers=None):
            self.asked.append(url)
            if url not in self.answers:
                raise SystemExit(1)
            return self.answers[url]
        self.about.fetch = fetch

    def tearDown(self):
        self.cache.cleanup()

    def photo(self, fanart_key="", token=""):
        image = self.about.artist_photo(MBID, TOLD, fanart_key, token)
        if not image:
            return ""
        with open(image, "rb") as kept:
            return kept.read().decode()

    def test_the_photo_liked_most_on_fanart_tv_comes_first(self):
        self.assertEqual(self.photo("key", "token"), "fanart")

    def test_discogs_where_fanart_tv_has_none_and_wikipedia_without_keys(self):
        self.answers[FANART] = None
        self.assertEqual(self.photo("key", "token"), "discogs")
        self.assertEqual(self.photo(), "wikipedia")

    def test_kept_a_week_and_asked_anew_for_a_key_given(self):
        self.assertEqual(self.photo(), "wikipedia")
        self.asked.clear()
        self.assertEqual(self.photo(), "wikipedia")
        self.assertEqual(self.asked, [])
        self.assertEqual(self.photo("key"), "fanart")

    def test_a_source_that_did_not_answer_is_asked_again_after_an_hour(self):
        del self.answers[FANART]
        self.assertEqual(self.photo("key"), "wikipedia")
        self.asked.clear()
        self.assertEqual(self.photo("key"), "wikipedia")
        self.assertEqual(self.asked, [])
        self.answers[FANART] = {"artistthumb": [{"url": "https://assets.fanart.tv/most.jpg"}]}
        kept = os.path.join(self.cache.name, "photo-%s-f" % MBID)
        an_hour_ago = time.time() - self.about.RETRY - 1
        os.utime(kept, (an_hour_ago, an_hour_ago))
        self.assertEqual(self.photo("key"), "fanart")


if __name__ == "__main__":
    unittest.main()
