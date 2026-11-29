# SPDX-License-Identifier: GPL-3.0-only
"""The official dropwatch plugin against a fake dropwatch (ADR-0364): New
releases, the unread first, the kinds chosen, one read and all; the status;
the playing artist's missing albums, worked out against the library Melody
tells; and Find handed on to the Karma plugin.

    python3 -m unittest discover -s tests/plugin-scripts
"""
import datetime
import hashlib
import http.server
import json
import os
import subprocess
import tempfile
import threading
import unittest
import urllib.parse

PLUGIN = os.path.join(os.path.dirname(__file__), "..", "..", "plugins", "dropwatch",
                      "dropwatch-plugin")
TOKEN = "secret"
GROUP = "8393e4d2-550f-4ce7-9258-f298facdd50c"
ARTIST = "9d8d4bb2-8e2c-4b9e-a0b4-4a8e5f0f3c11"
OWNED = "11111111-2222-3333-4444-555555555555"
MISSING = "66666666-7777-8888-9999-000000000000"


def release(number, artist, title, kind="new", primary="Album", unread=True):
    return {"id": number, "artistId": "a", "artistName": artist, "releaseId": GROUP,
            "title": title, "releaseDate": "2026-11-27", "kind": kind, "primaryType": primary,
            "unread": unread}


class FakeDropwatch(http.server.BaseHTTPRequestHandler):
    releases = []
    asked = []

    def log_message(self, *args):
        pass

    def answer(self, code, body):
        payload = json.dumps(body).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

    def types(self, url):
        given = urllib.parse.parse_qs(url.query).get("types", [""])[0]
        return [t for t in given.split(",") if t] or ["Album", "EP", "Single"]

    def do_GET(self):
        if self.headers.get("Authorization") != "Bearer " + TOKEN:
            return self.answer(401, {"error": "unauthorized"})
        url = urllib.parse.urlparse(self.path)
        FakeDropwatch.asked.append(("GET", self.path))
        if url.path == "/api/artists":
            return self.answer(200, {"artists": [{"id": ARTIST, "name": "Testament"}]})
        if url.path == "/api/artists/%s/releases" % ARTIST:
            return self.answer(200, {"releases": [
                {"title": "The Legacy", "firstReleaseDate": "1987-04-21",
                 "primaryType": "Album", "mbid": OWNED},
                {"title": "Souls of Black", "firstReleaseDate": "1990-10-04",
                 "primaryType": "Album", "mbid": "a-group-not-told"},
                {"title": "Practice What You Preach", "firstReleaseDate": "1989-08-08",
                 "primaryType": "Album", "mbid": MISSING},
                {"title": "Trial by Fire", "firstReleaseDate": "1988", "primaryType": "EP",
                 "discogsMasterId": 42},
                {"title": "Para Bellum", "firstReleaseDate": "2099-01-01",
                 "primaryType": "Album", "mbid": "b-group"},
                {"title": "Dark Roots", "firstReleaseDate": "2012", "primaryType": "Album",
                 "mbid": "c-group", "state": "ignored"},
                {"title": "Live at Eindhoven", "firstReleaseDate": "1987",
                 "primaryType": "Single", "mbid": "d-group"}]})
        types = self.types(url)
        shown = [r for r in FakeDropwatch.releases if r["primaryType"] in types]
        return self.answer(200, {"notifications": shown,
                                 "unread": sum(1 for r in shown if r["unread"])})

    def do_POST(self):
        url = urllib.parse.urlparse(self.path)
        FakeDropwatch.asked.append(("POST", self.path))
        if url.path == "/api/notifications/read":
            for r in FakeDropwatch.releases:
                if r["primaryType"] in self.types(url):
                    r["unread"] = False
        else:
            number = int(url.path.split("/")[3])
            for r in FakeDropwatch.releases:
                if r["id"] == number:
                    r["unread"] = False
        return self.answer(200, {"ok": True})


class DropwatchPluginTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), FakeDropwatch)
        threading.Thread(target=cls.server.serve_forever, daemon=True).start()
        cls.base = "http://127.0.0.1:%d" % cls.server.server_address[1]

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()

    def setUp(self):
        self.home = tempfile.TemporaryDirectory()
        FakeDropwatch.asked.clear()
        FakeDropwatch.releases = [
            release(3, "Ulver", "Neverland II", kind="upcoming"),
            release(2, "DEAFCULT", "Collapsing Empires"),
            release(5, "Samael", "Europa", primary="Single"),
            release(1, "Oathbreaker", "Rheia", unread=False),
        ]
        # Every cover known to be missing: nothing is fetched from the
        # Cover Art Archive, and the panel is not asked again for covers.
        covers = os.path.join(self.home.name, "cache", "melody", "plugins", "dropwatch", "covers")
        os.makedirs(covers)
        for group in (GROUP, MISSING, "a-group-not-told", "b-group"):
            url = "https://coverartarchive.org/release-group/%s/front-250" % group
            open(os.path.join(covers, hashlib.sha1(url.encode()).hexdigest() + ".none"),
                 "w").close()

    def tearDown(self):
        self.home.cleanup()

    def run_plugin(self, what, action=None, karma=True, url=None, **more):
        given = {"schema": 1, "panel": "releases", "status": "new", "playing": None,
                 "settings": {"url": url or self.base, "token": TOKEN, "karma": karma}}
        given.update(more)
        if action:
            given["action"] = action
            given["inputs"] = {}
        done = subprocess.run([PLUGIN, what], input=json.dumps(given), capture_output=True,
                              text=True, timeout=30, check=True,
                              env=dict(os.environ, HOME=self.home.name,
                                       XDG_CACHE_HOME=os.path.join(self.home.name, "cache"),
                                       XDG_STATE_HOME=os.path.join(self.home.name, "state")))
        return json.loads(done.stdout)

    def rows(self, answer):
        return [p for p in answer["parts"] if "track" in p]

    def test_new_releases_the_unread_first_and_the_kinds_chosen(self):
        answer = self.run_plugin("releases")
        # Albums and EPs, until Singles are chosen too.
        self.assertIn(("GET", "/api/notifications?types=Album%2CEP"), FakeDropwatch.asked)
        self.assertNotIn("again_after", answer)
        rows = self.rows(answer)
        # Drawn as Melody draws an album: its title over its artist, its cover.
        self.assertEqual([(r["track"], r["artist"]) for r in rows],
                         [("Neverland II", "Ulver"), ("Collapsing Empires", "DEAFCULT"),
                          ("Rheia", "Oathbreaker")])
        self.assertTrue(all(r["cover"].endswith(".jpg") for r in rows))
        # The year said only when it is not this one.
        day = "27 Nov" + ("" if datetime.date.today().year == 2026 else " 2026")
        self.assertEqual(rows[1]["detail"], "Album · " + day)
        self.assertEqual(rows[0]["detail"], "Album · out " + day)
        self.assertEqual(rows[1]["url"], "https://musicbrainz.org/release-group/" + GROUP)
        self.assertEqual(answer["parts"][0],
                         {"status": "2 unread", "detail": "2 albums", "live": True,
                          "buttons": [{"text": "Mark all read", "action": "read-all",
                                       "role": "quiet"}]})
        self.assertIn({"heading": "Earlier"}, answer["parts"])
        # Not out yet: nothing to find.
        self.assertEqual([b["text"] for b in rows[0]["buttons"]], ["Read"])
        find, read = rows[1]["buttons"]
        link = urllib.parse.urlparse(find["url"])
        self.assertEqual((link.scheme, link.netloc, link.path), ("melody", "panel",
                                                                 "/karma/search"))
        self.assertEqual(urllib.parse.parse_qs(link.query),
                         {"action": ["search"], "value": ["DEAFCULT Collapsing Empires"]})
        # Both under the pointer only, as Melody's own rows' buttons.
        self.assertEqual(find["role"], "quiet")
        self.assertEqual((read["action"], read["value"], read["role"]), ("read", "2", "quiet"))
        # Read, it can still be found; there is no reading it again.
        self.assertEqual([b["text"] for b in rows[2]["buttons"]], ["Find"])

        # Singles chosen: shown, and counted in the status bar.
        answer = self.run_plugin("releases", {"id": "type", "value": "Single"})
        self.assertIn("Europa", [r["track"] for r in self.rows(answer)])
        self.assertTrue(answer["parts"][1]["filters"][2]["on"])
        self.assertEqual(self.run_plugin("status")["count"], 3)

    def test_read_one_then_all_and_the_status_goes(self):
        status = self.run_plugin("status")
        self.assertEqual(status["text"], "New releases")
        self.assertEqual(status["count"], 2)
        self.assertEqual(status["detail"], "2 unread from dropwatch: 2 albums")
        self.run_plugin("releases", {"id": "read", "value": "2"})
        self.assertIn(("POST", "/api/notifications/2/read"), FakeDropwatch.asked)
        self.assertEqual(self.run_plugin("status")["count"], 1)
        answer = self.run_plugin("releases", {"id": "read-all", "value": ""})
        self.assertIn(("POST", "/api/notifications/read?types=Album%2CEP"), FakeDropwatch.asked)
        self.assertEqual(answer["parts"][0], {"status": "Nothing new"})
        self.assertEqual(self.run_plugin("status"), {})

    def test_without_karma_no_find_and_unreachable_said(self):
        rows = self.rows(self.run_plugin("releases", karma=False))
        self.assertEqual([b["text"] for b in rows[1]["buttons"]], ["Read"])
        self.assertIn("dropwatch at", self.run_plugin(
            "releases", url="http://127.0.0.1:9")["parts"][0]["status"])
        self.assertEqual(self.run_plugin("status", url="http://127.0.0.1:9"), {})

    def test_the_playing_artists_missing_albums(self):
        playing = {"artist": "Testament", "album_artist": "Testament", "album": "The Legacy",
                   "tags": {"musicbrainzalbumartistid": [ARTIST]}}
        # The library has one by its release group, one by its title.
        library = [{"album": "The Legacy", "tags": {"musicbrainzreleasegroupid": [OWNED]}},
                   {"album": "Souls Of  Black", "tags": {}}]
        answer = self.run_plugin("panel", playing=playing, artist_albums=library)
        self.assertEqual(answer["title"], "Testament: 3 missing")
        self.assertEqual(answer["parts"][0]["filters"],
                         [{"text": "Albums 2", "action": "type", "value": "Album", "on": True},
                          {"text": "EPs 1", "action": "type", "value": "EP", "on": True}])
        rows = self.rows(answer)
        # The oldest first; none ignored, no single.
        self.assertEqual([(r["track"], r["detail"]) for r in rows],
                         [("Trial by Fire", "1988 · EP"),
                          ("Practice What You Preach", "1989 · Album"),
                          ("Para Bellum", "2099 · Album · upcoming")])
        self.assertEqual(rows[0]["url"], "https://www.discogs.com/master/42")
        self.assertNotIn("cover", rows[0])
        find = urllib.parse.urlparse(rows[1]["buttons"][0]["url"])
        self.assertEqual(urllib.parse.parse_qs(find.query)["value"],
                         ["Testament Practice What You Preach"])
        # Not out yet: nothing to find.
        self.assertNotIn("buttons", rows[2])

        # EPs hidden: kept so, and the count the same.
        answer = self.run_plugin("panel", {"id": "type", "value": "EP"}, playing=playing,
                                 artist_albums=library)
        self.assertEqual([r["track"] for r in self.rows(answer)],
                         ["Practice What You Preach", "Para Bellum"])
        self.assertFalse(answer["parts"][0]["filters"][1]["on"])
        self.assertEqual(answer["title"], "Testament: 3 missing")

        # An artist dropwatch does not watch, and nothing playing by anyone.
        answer = self.run_plugin("panel", playing={"artist": "Nobody"}, artist_albums=[])
        self.assertEqual(answer["parts"], [{"paragraph": "dropwatch does not watch Nobody."}])
        answer = self.run_plugin("panel", playing={"artist": ""}, artist_albums=[])
        self.assertEqual(answer["parts"], [{"paragraph": "The track names no artist."}])


if __name__ == "__main__":
    unittest.main()
