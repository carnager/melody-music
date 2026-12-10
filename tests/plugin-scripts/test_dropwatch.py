# SPDX-License-Identifier: GPL-3.0-only
"""The official dropwatch plugin against a fake dropwatch: New
releases, the unread first, the kinds chosen, one read and all; the status;
the playing artist's albums, provided for About to tell what is missing;
and Find handed on to the Karma plugin.

    python3 -m unittest discover -s tests/plugin-scripts
"""
import datetime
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

    def tearDown(self):
        self.home.cleanup()

    def run_plugin(self, what, action=None, url=None, **more):
        given = {"schema": 1, "panel": "releases", "status": "new", "playing": None,
                 "settings": {"url": url or self.base, "token": TOKEN}}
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
        # Drawn as Melody draws an album: out-now first, then Upcoming, then Earlier.
        self.assertEqual([(r["track"], r["artist"]) for r in rows],
                         [("Collapsing Empires", "DEAFCULT"), ("Neverland II", "Ulver"),
                          ("Rheia", "Oathbreaker")])
        expected_cover = "https://coverartarchive.org/release-group/%s/front-250" % GROUP
        self.assertTrue(all(r["cover"] == expected_cover for r in rows))
        # The year said only when it is not this one.
        day = "27 Nov" + ("" if datetime.date.today().year == 2026 else " 2026")
        self.assertEqual(rows[0]["detail"], "Album · " + day)
        self.assertEqual(rows[1]["detail"], "Album · out " + day)
        self.assertEqual(rows[0]["url"], "https://musicbrainz.org/release-group/" + GROUP)
        self.assertEqual(answer["parts"][0],
                         {"status": "2 unread", "detail": "2 albums", "live": True,
                          "buttons": [{"text": "Mark all read", "action": "read-all",
                                       "role": "quiet"}]})
        self.assertIn({"heading": "Upcoming"}, answer["parts"])
        self.assertIn({"heading": "Earlier"}, answer["parts"])
        # Out now: Find + Read. Not out yet: Read only.
        find, read = rows[0]["buttons"]
        self.assertEqual([b["text"] for b in rows[1]["buttons"]], ["Read"])
        link = urllib.parse.urlparse(find["url"])
        self.assertEqual((link.scheme, link.netloc, link.path), ("melody", "panel",
                                                                 "/karma/search"))
        self.assertEqual(urllib.parse.parse_qs(link.query),
                         {"action": ["search"], "value": ["DEAFCULT Collapsing Empires"]})
        # Find always there -- Melody leaves it out while Karma is not
        # enabled -- Read under the pointer only.
        self.assertNotIn("role", find)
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

    def test_unreachable_said(self):
        self.assertIn("dropwatch at", self.run_plugin(
            "releases", url="http://127.0.0.1:9")["parts"][0]["status"])
        self.assertEqual(self.run_plugin("status", url="http://127.0.0.1:9"), {})

    def test_the_playing_artists_albums_for_about(self):
        playing = {"artist": "Testament", "album_artist": "Testament", "album": "The Legacy",
                   "tags": {"musicbrainzalbumartistid": [ARTIST]}}
        answer = self.run_plugin("discography", playing=playing)
        self.assertEqual(answer["source"], "dropwatch")
        # Its albums and EPs, none ignored, no single -- what About tells
        # missing from, against the library.
        self.assertEqual([(a["title"], a["kind"]) for a in answer["albums"]],
                         [("The Legacy", "Album"), ("Souls of Black", "Album"),
                          ("Practice What You Preach", "Album"), ("Trial by Fire", "EP"),
                          ("Para Bellum", "Album")])
        legacy = answer["albums"][0]
        self.assertEqual(legacy, {"title": "The Legacy", "date": "1987-04-21", "kind": "Album",
                                  "id": OWNED,
                                  "url": "https://musicbrainz.org/release-group/" + OWNED})
        self.assertEqual(answer["albums"][3]["url"], "https://www.discogs.com/master/42")
        self.assertEqual(answer["albums"][3]["master"], "42")
        self.assertNotIn("id", answer["albums"][3])
        # By name, where the tags name no id -- /api/artists is served from cache.
        artist_calls = sum(1 for a in FakeDropwatch.asked if a == ("GET", "/api/artists"))
        by_name = self.run_plugin("discography", playing={"artist": "testament"})
        self.assertEqual(len(by_name["albums"]), 5)
        self.assertEqual(sum(1 for a in FakeDropwatch.asked if a == ("GET", "/api/artists")),
                         artist_calls)
        # Open action prints the dropwatch artist URL for Melody to open.
        open_done = subprocess.run(
            [PLUGIN, "open"], capture_output=True, text=True, timeout=30, check=True,
            input=json.dumps({"schema": 1, "albums": [{"artist": "Testament"}],
                              "settings": {"url": self.base, "token": TOKEN}}),
            env=dict(os.environ, HOME=self.home.name))
        self.assertEqual(open_done.stdout.strip(), "%s/#artist/%s" % (self.base, ARTIST))
        # An artist it does not watch: nothing, and About asks MusicBrainz.
        self.assertEqual(self.run_plugin("discography", playing={"artist": "Nobody"}), {})
        # Not reached: said, and Melody asks no further.
        done = subprocess.run([PLUGIN, "discography"], capture_output=True, text=True, timeout=30,
                              input=json.dumps({"schema": 1, "playing": playing,
                                                "settings": {"url": "http://127.0.0.1:9",
                                                             "token": TOKEN}}),
                              env=dict(os.environ, HOME=self.home.name))
        self.assertNotEqual(done.returncode, 0)
        self.assertIn("dropwatch at", done.stderr)


if __name__ == "__main__":
    unittest.main()
