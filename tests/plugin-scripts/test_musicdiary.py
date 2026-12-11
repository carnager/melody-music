# SPDX-License-Identifier: GPL-3.0-only
"""The official musicdiary plugin against a fake musicdiary server: overview
with playing-artist stats, top artists/albums/tracks with proportional bars and
rank changes, discoveries & comebacks, recent listens, period/tab persistence,
status bar count, and Open in musicdiary.

    python3 -m unittest discover -s tests/plugin-scripts
"""
import http.server
import json
import os
import subprocess
import tempfile
import threading
import time
import unittest
import urllib.parse

PLUGIN = os.path.join(os.path.dirname(__file__), "..", "..", "plugins", "musicdiary",
                      "musicdiary-plugin")
MANIFEST = os.path.join(os.path.dirname(__file__), "..", "..", "plugins", "musicdiary",
                        "plugin.json")
TOKEN = "md-secret"
FAKE_JPEG = b"\xff\xd8\xff\xe0JFIF\xff\xd9"


class FakeMusicDiary(http.server.BaseHTTPRequestHandler):
    require_auth = True
    asked = []
    today_listens = 14
    support_explore = True

    def log_message(self, *args):
        pass

    def answer_json(self, code, body):
        payload = json.dumps(body).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

    def do_GET(self):
        if FakeMusicDiary.require_auth and self.headers.get("Authorization") != "Token " + TOKEN:
            return self.answer_json(401, {"error": "unauthorized"})
        url = urllib.parse.urlparse(self.path)
        qs = urllib.parse.parse_qs(url.query)
        FakeMusicDiary.asked.append(self.path)

        if url.path == "/api/stats/overview":
            period = qs.get("period", ["7d"])[0]
            if period == "day":
                return self.answer_json(200, {
                    "range": {"period": "day", "label": "Today"},
                    "current": {"listens": FakeMusicDiary.today_listens, "seconds": 3120},
                })
            return self.answer_json(200, {
                "range": {"period": period, "label": "Last 7 days" if period == "7d" else "Last 30 days"},
                "current": {
                    "listens": 120, "artists": 24, "albums": 32, "tracks": 95,
                    "seconds": 25200, "new_artists": 5, "new_albums": 7, "loved": 3, "active_days": 6,
                },
                "previous": {"listens": 100},
                "per_day": 17.1,
                "longest_streak": 6,
                "top_weekday": "Friday",
                "top_hour": 21,
                "busiest_day": {"date": "2026-12-08", "listens": 34},
            })

        if url.path == "/api/stats/top/artists":
            period = qs.get("period", ["7d"])[0]
            return self.answer_json(200, {
                "range": {"period": period, "label": "Last 7 days"},
                "kind": "artists",
                "total": 24,
                "items": [
                    {"rank": 1, "prev_rank": 3, "id": 10, "name": "Testament",
                     "plays": 40, "seconds": 9000, "has_image": True,
                     "mbid": "05106775-5d45-4131-aecc-1177f813ba11"},
                    {"rank": 2, "prev_rank": None, "id": 11, "name": "Alcest",
                     "plays": 20, "seconds": 4800, "has_image": False},
                ],
            })

        if url.path == "/api/stats/top/albums":
            return self.answer_json(200, {
                "range": {"period": "7d", "label": "Last 7 days"},
                "kind": "albums",
                "total": 32,
                "items": [
                    {"rank": 1, "prev_rank": 1, "id": 50, "name": "Low", "artist_id": 10,
                     "artist": "Testament", "plays": 22, "seconds": 5200, "has_image": True},
                    {"rank": 2, "prev_rank": 4, "id": 51, "name": "Kodama", "artist_id": 11,
                     "artist": "Alcest", "plays": 11, "seconds": 2600, "has_image": True},
                ],
            })

        if url.path == "/api/stats/top/tracks":
            return self.answer_json(200, {
                "range": {"period": "7d", "label": "Last 7 days"},
                "kind": "tracks",
                "total": 95,
                "items": [
                    {"rank": 1, "prev_rank": 2, "id": 90, "name": "Hail Mary", "artist_id": 10,
                     "artist": "Testament", "album_id": 50, "plays": 8, "seconds": 1800,
                     "loved": True},
                ],
            })

        if url.path == "/api/stats/discoveries":
            return self.answer_json(200, {
                "range": {"period": "7d", "label": "Last 7 days"},
                "count_artists": 1, "count_albums": 7, "count_tracks": 22,
                "discovery_rate": 0.25, "stickiness": 0.4,
                "new_artists": [
                    {"id": 12, "name": "Daily Thompson", "plays": 9,
                     "first_track": "Heart of Bones", "has_image": True},
                ],
                "new_albums": [
                    {"id": 51, "name": "Kodama", "artist_id": 11, "artist": "Alcest",
                     "plays": 11, "has_image": True},
                ],
                "new_tracks": [],
                "comebacks": [
                    {"id": 10, "name": "Testament", "plays": 18, "gap_days": 420, "has_image": True},
                ],
            })

        if url.path == "/api/listens":
            now = int(time.time())
            if qs.get("before"):
                return self.answer_json(200, {
                    "listens": [
                        {"id": 2, "listened_at": now - 7200, "track_id": 91,
                         "track": "Dog Faced Gods", "artist_id": 10, "artist": "Testament",
                         "album_id": 50, "album": "Low", "loved": False},
                    ],
                    "total": 2,
                    "has_more": False,
                })
            return self.answer_json(200, {
                "listens": [
                    {"id": 1, "listened_at": now - 180, "track_id": 90, "track": "Hail Mary",
                     "artist_id": 10, "artist": "Testament", "album_id": 50, "album": "Low",
                     "loved": True},
                ],
                "total": 2,
                "has_more": True,
            })

        if url.path == "/api/stats/insights":
            if not FakeMusicDiary.support_explore:
                return self.answer_json(404, {"error": "not found"})
            period = qs.get("period", ["all"])[0]
            return self.answer_json(200, {
                "range": {"period": period, "label": "Last 7 days" if period == "7d" else "All time"},
                "total_listens": 120,
                "tagged_artists": 18,
                "dated_albums": 24,
                "average_year": 1998,
                "oldest_album": {"id": 50, "title": "Low", "artist_id": 10, "artist": "Testament",
                                 "year": 1994, "plays": 22},
                "newest_album": {"id": 51, "title": "Kodama", "artist_id": 11, "artist": "Alcest",
                                 "year": 2016, "plays": 11},
                "genres": [
                    {"name": "thrash metal", "plays": 60, "artists": 5, "share": 0.5},
                    {"name": "post-rock", "plays": 30, "artists": 4, "share": 0.25},
                ],
                "decades": [
                    {"decade": 1990, "label": "1990s", "plays": 70, "albums": 10},
                    {"decade": 2010, "label": "2010s", "plays": 50, "albums": 8},
                ],
                "countries": [
                    {"name": "United States", "code": "US", "plays": 80, "artists": 9},
                    {"name": "France", "code": "FR", "plays": 40, "artists": 3},
                ],
            })

        if url.path == "/api/stats/milestones":
            if not FakeMusicDiary.support_explore:
                return self.answer_json(404, {"error": "not found"})
            return self.answer_json(200, {
                "total": 1420,
                "next": 2500,
                "items": [
                    {"number": 1000, "listen": {
                        "id": 99, "listened_at": 1733800000, "track_id": 90,
                        "track": "Hail Mary", "artist_id": 10, "artist": "Testament",
                        "album_id": 50, "album": "Low",
                    }},
                ],
            })

        if url.path == "/api/tags/thrash%20metal":
            if not FakeMusicDiary.support_explore:
                return self.answer_json(404, {"error": "not found"})
            period = qs.get("period", ["all"])[0]
            return self.answer_json(200, {
                "tag": "thrash metal",
                "range": {"period": period, "label": "Last 7 days"},
                "plays": 60,
                "share": 0.5,
                "artists_total": 5,
                "albums_total": 9,
                "artists": [
                    {"rank": 1, "id": 10, "name": "Testament", "plays": 40, "has_image": True},
                ],
                "albums": [
                    {"rank": 1, "id": 50, "name": "Low", "artist_id": 10,
                     "artist": "Testament", "plays": 22, "has_image": True},
                ],
            })

        if url.path == "/api/search":
            q = qs.get("q", [""])[0].lower()
            artists = []
            if "testament" in q:
                artists.append({"id": 10, "name": "Testament", "plays": 142,
                                "mbid": "05106775-5d45-4131-aecc-1177f813ba11",
                                "last_listen": int(time.time()) - 3600})
            return self.answer_json(200, {"artists": artists, "albums": [], "tracks": []})

        if url.path == "/api/artists/10":
            period = qs.get("period", ["all"])[0]
            if period != "all":
                return self.answer_json(200, {
                    "range": {"period": period, "label": "Last 7 days"},
                    "artist": {"id": 10, "name": "Testament", "plays": 142,
                               "last_listen": int(time.time()) - 3600},
                    "stats": {"plays": 40, "rank": 1, "share": 0.33},
                })
            return self.answer_json(200, {
                "range": {"period": "all", "label": "All time"},
                "artist": {"id": 10, "name": "Testament", "plays": 142,
                           "last_listen": int(time.time()) - 3600},
                "stats": {"rank": 4, "this_month": 18, "this_year": 60},
            })

        if url.path in ("/img/album/50", "/img/artist/12"):
            self.send_response(200)
            self.send_header("Content-Type", "image/jpeg")
            self.send_header("Content-Length", str(len(FAKE_JPEG)))
            self.end_headers()
            self.wfile.write(FAKE_JPEG)
            return

        if url.path in ("/img/album/51", "/img/artist/10", "/img/artist/11"):
            svg = b"<svg/>"
            self.send_response(200)
            self.send_header("Content-Type", "image/svg+xml")
            self.send_header("X-Placeholder", "1")
            self.send_header("Content-Length", str(len(svg)))
            self.end_headers()
            self.wfile.write(svg)
            return

        self.answer_json(404, {"error": "not found"})


class MusicDiaryPluginTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), FakeMusicDiary)
        cls.base = "http://127.0.0.1:%d" % cls.server.server_port
        cls.thread = threading.Thread(target=cls.server.serve_forever, daemon=True)
        cls.thread.start()

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        cls.server.server_close()

    def setUp(self):
        FakeMusicDiary.require_auth = True
        FakeMusicDiary.asked = []
        FakeMusicDiary.today_listens = 14
        FakeMusicDiary.support_explore = True
        self.tmp = tempfile.TemporaryDirectory()
        self.env = os.environ.copy()
        self.env["MELODY_PLUGIN_DATA_DIR"] = os.path.join(self.tmp.name, "data")
        self.env["MELODY_PLUGIN_CACHE_DIR"] = os.path.join(self.tmp.name, "cache")

    def tearDown(self):
        self.tmp.cleanup()

    def run_plugin(self, mode, payload, expect_ok=True):
        proc = subprocess.run(
            [PLUGIN, mode], input=json.dumps(payload), text=True,
            capture_output=True, env=self.env, timeout=15,
        )
        if expect_ok:
            self.assertEqual(proc.returncode, 0, proc.stderr)
        return proc

    def settings(self, token=TOKEN, status_bar=True):
        return {"url": self.base, "token": token, "status_bar": status_bar}

    def test_manifest_is_valid_json(self):
        with open(MANIFEST, encoding="utf-8") as handle:
            data = json.load(handle)
        self.assertEqual(data["name"], "musicdiary")
        self.assertEqual(data["panels"][0]["id"], "stats")

    def test_overview_with_playing_artist_and_cached_covers(self):
        out = json.loads(self.run_plugin("panel", {
            "settings": self.settings(),
            "playing": {
                "path": "/music/Testament/Low/01.flac",
                "artist": "Testament",
                "album_artist": "Testament",
                "tags": {"musicbrainzalbumartistid": ["05106775-5d45-4131-aecc-1177f813ba11"]},
            },
        }).stdout)
        parts = out["parts"]
        # Playing artist strip uses melody://artist-image and shows period-scoped + all-time stats.
        playing_rows = [p for p in parts if p.get("playing")]
        self.assertEqual(len(playing_rows), 1)
        self.assertIn("40 plays in Last 7 days (#1)", playing_rows[0]["detail"])
        self.assertIn("142 all time", playing_rows[0]["detail"])
        self.assertTrue(playing_rows[0]["cover"].startswith("melody://artist-image?"))
        self.assertEqual(playing_rows[0]["url"], self.base + "/artist/10?period=7d")

        # Switching to All shows overall rank and all-time link.
        all_out = json.loads(self.run_plugin("panel", {
            "settings": self.settings(),
            "action": {"id": "period", "value": "all"},
            "playing": {
                "path": "/music/Testament/Low/01.flac",
                "artist": "Testament",
                "album_artist": "Testament",
                "tags": {"musicbrainzalbumartistid": ["05106775-5d45-4131-aecc-1177f813ba11"]},
            },
        }).stdout)
        all_playing = [p for p in all_out["parts"] if p.get("playing")][0]
        self.assertIn("142 plays", all_playing["detail"])
        self.assertIn("#4 overall", all_playing["detail"])
        self.assertEqual(all_playing["url"], self.base + "/artist/10")

        # Overview totals & delta.
        statuses = [p for p in parts if "status" in p]
        self.assertIn("120 listens", statuses[0]["status"])
        self.assertIn("+20% vs previous", statuses[0]["detail"])

        # Album 50 pairs melody://album-cover with the cached JPEG; album 51
        # skips the SVG placeholder and keeps melody://album-cover alone.
        album_rows = [p for p in parts
                      if p.get("url", "").startswith("melody://library/show?")
                      and "album=" in p.get("url", "")]
        self.assertEqual(len(album_rows), 2)
        self.assertIsInstance(album_rows[0]["cover"], list)
        self.assertEqual(album_rows[0]["cover"][0],
                         "melody://album-cover?artist=Testament&album=Low")
        self.assertTrue(os.path.isfile(album_rows[0]["cover"][1]))
        self.assertEqual(album_rows[1]["cover"],
                         "melody://album-cover?artist=Alcest&album=Kodama")
        self.assertIn("fallback=" + urllib.parse.quote(self.base + "/album/50", safe=""),
                      album_rows[0]["url"])
        btn_texts = [b["text"] for b in album_rows[0]["buttons"]]
        self.assertEqual(btn_texts, ["Play", "Queue"])
        self.assertTrue(album_rows[0]["buttons"][0]["url"].startswith("melody://library/play?"))
        self.assertTrue(album_rows[0]["buttons"][1]["url"].startswith("melody://library/queue?"))

    def test_switching_period_and_tabs_persists_state(self):
        # Switch to 30d and Artists tab.
        self.run_plugin("panel", {
            "settings": self.settings(),
            "action": {"id": "period", "value": "30d"},
        })
        artists_out = json.loads(self.run_plugin("panel", {
            "settings": self.settings(),
            "action": {"id": "tab", "value": "artists"},
        }).stdout)
        tracks = [p for p in artists_out["parts"] if "track" in p]
        self.assertEqual(len(tracks), 2)
        self.assertEqual(tracks[0]["progress"], 100)
        self.assertIn("▲2", tracks[0]["detail"])
        self.assertEqual(tracks[1]["progress"], 50)
        self.assertIn("NEW", tracks[1]["detail"])
        self.assertTrue(any("period=30d" in path for path in FakeMusicDiary.asked))

        # Discoveries tab shows new artists (percent-encoded %20, musicdiary
        # artist-image fallback, proper singular wording) & comebacks.
        disc_out = json.loads(self.run_plugin("panel", {
            "settings": self.settings(),
            "action": {"id": "tab", "value": "discoveries"},
        }).stdout)
        statuses = [p for p in disc_out["parts"] if "status" in p]
        self.assertIn("1 new artist ·", statuses[0]["status"])
        disc_tracks = [p for p in disc_out["parts"] if "track" in p]
        daily = next(p for p in disc_tracks if p["track"] == "Daily Thompson")
        self.assertIsInstance(daily["cover"], list)
        self.assertEqual(daily["cover"][0], "melody://artist-image?artist=Daily%20Thompson")
        self.assertTrue(os.path.isfile(daily["cover"][1]))
        self.assertTrue(any("after 1.2 years" in p.get("detail", "") for p in disc_tracks))

        # Tracks tab shows loved heart.
        tracks_out = json.loads(self.run_plugin("panel", {
            "settings": self.settings(),
            "action": {"id": "tab", "value": "tracks"},
        }).stdout)
        self.assertTrue(any("♥" in p.get("detail", "") for p in tracks_out["parts"]))

        # Recent listens tab with artist filter and cursor pagination.
        playing = {"artist": "Testament", "album_artist": "Testament", "tags": {}}
        recent_out = json.loads(self.run_plugin("panel", {
            "settings": self.settings(),
            "action": {"id": "tab", "value": "recent"},
            "playing": playing,
        }).stdout)
        self.assertTrue(any(p.get("track") == "Hail Mary" for p in recent_out["parts"]))
        older_btn = next(
            b for p in recent_out["parts"] if "status" in p
            for b in p.get("buttons", []) if b.get("action") == "recent_page"
        )
        paged_out = json.loads(self.run_plugin("panel", {
            "settings": self.settings(),
            "action": {"id": "recent_page", "value": older_btn["value"]},
            "playing": playing,
        }).stdout)
        self.assertTrue(any(p.get("track") == "Dog Faced Gods" for p in paged_out["parts"]))
        self.assertTrue(any("before=" in path and "before_id=1" in path
                            for path in FakeMusicDiary.asked))

        # Filtering Recent by the playing artist passes artist_id=10.
        filtered_out = json.loads(self.run_plugin("panel", {
            "settings": self.settings(),
            "action": {"id": "recent_scope", "value": "artist"},
            "playing": playing,
        }).stdout)
        self.assertTrue(any("artist_id=10" in path for path in FakeMusicDiary.asked))
        self.assertTrue(any(p.get("heading") == "Recent · Testament"
                            for p in filtered_out["parts"]))

    def test_explore_tab_tag_drilldown_and_legacy_fallback(self):
        explore_out = json.loads(self.run_plugin("panel", {
            "settings": self.settings(),
            "action": {"id": "tab", "value": "explore"},
        }).stdout)
        parts = explore_out["parts"]
        headings = [p["heading"] for p in parts if "heading" in p]
        self.assertIn("Top genres", headings)
        self.assertIn("Release eras", headings)
        self.assertIn("Artist origins", headings)
        self.assertIn("Milestones", headings)
        self.assertTrue(any(p.get("track") == "thrash metal" and p.get("progress") == 100
                            for p in parts))
        self.assertTrue(any("Average release year 1998" in p.get("text", "") for p in parts))
        self.assertTrue(any("Next milestone: #2,500" in p.get("text", "") for p in parts))
        self.assertTrue(any(p.get("track") == "#1,000 · Hail Mary" for p in parts))

        # Drill into a genre via action="tag".
        tag_out = json.loads(self.run_plugin("panel", {
            "settings": self.settings(),
            "action": {"id": "tag", "value": "thrash metal"},
        }).stdout)
        tag_parts = tag_out["parts"]
        self.assertTrue(any("60 plays · 50% of listens" in p.get("status", "") for p in tag_parts))
        self.assertTrue(any("1. Testament" in p.get("track", "") for p in tag_parts))
        self.assertTrue(any("1. Low" in p.get("track", "") for p in tag_parts))

        # Return to Explore overview via empty tag.
        back_out = json.loads(self.run_plugin("panel", {
            "settings": self.settings(),
            "action": {"id": "tag", "value": ""},
        }).stdout)
        self.assertTrue(any(p.get("heading") == "Top genres" for p in back_out["parts"]))

        # Older musicdiary server without Explore endpoints degrades cleanly.
        FakeMusicDiary.support_explore = False
        legacy_out = json.loads(self.run_plugin("panel", {
            "settings": self.settings(),
        }).stdout)
        self.assertTrue(any("newer musicdiary server" in p.get("status", "")
                            for p in legacy_out["parts"]))

    def test_status_and_toggle(self):
        st = json.loads(self.run_plugin("status", {"settings": self.settings()}).stdout)
        self.assertEqual(st["text"], "Today")
        self.assertEqual(st["count"], 14)

        off = json.loads(self.run_plugin(
            "status", {"settings": self.settings(status_bar=False)}).stdout)
        self.assertEqual(off, {})

        FakeMusicDiary.today_listens = 0
        empty = json.loads(self.run_plugin("status", {"settings": self.settings()}).stdout)
        self.assertEqual(empty, {})

    def test_open_context_action_and_auth_error(self):
        proc = self.run_plugin("open", {
            "settings": self.settings(),
            "albums": [{"artist": "Testament", "tracks": []}],
        })
        self.assertEqual(proc.stdout.strip(), self.base + "/artist/10")

        bad = json.loads(self.run_plugin("panel", {"settings": self.settings(token="wrong")}).stdout)
        self.assertTrue(any("refused the API token" in p.get("status", "") for p in bad["parts"]))


if __name__ == "__main__":
    unittest.main()
