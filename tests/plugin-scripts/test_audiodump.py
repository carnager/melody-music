# SPDX-License-Identifier: GPL-3.0-only
"""The official audiodump plugin against a fake audiodump: a disc and its
releases, one given by its link, a rip track by track, and the rip handed
to a list.

    python3 -m unittest discover -s tests/plugin-scripts
"""
import http.server
import json
import os
import subprocess
import tempfile
import threading
import unittest
import urllib.parse

PLUGIN = os.path.join(os.path.dirname(__file__), "..", "..", "plugins", "audiodump",
                      "audiodump-plugin")
TOKEN = "secret"
CD = "11111111-1111-4111-8111-111111111111"
DIGITAL = "22222222-2222-4222-8222-222222222222"


def disc(discid, tracks):
    return {"discid": discid, "leadout_lsn": 75 * 60 * 10, "cdtext": None,
            # 200 seconds each, as audiodump says where a track is.
            "tracks": [{"number": n, "type": "audio", "start_lsn": (n - 1) * 15000,
                        "end_lsn": n * 15000 - 1, "frames": 15000}
                       for n in range(1, tracks + 1)]}


def release(mbid, title, media):
    return {"id": mbid, "title": title, "artist": "Band", "date": "2008", "country": "XW",
            "label": "Label", "catalog_number": None, "disambiguation": None,
            "media": [{"position": i + 1, "format": fmt, "title": None,
                       "tracks": [{"position": n + 1, "title": "Song %d.%d" % (i + 1, n + 1)}
                                  for n in range(count)]}
                      for i, (fmt, count) in enumerate(media)]}


DIGITAL_RELEASE = release(DIGITAL, "Record", [("Digital Media", 3), ("Digital Media", 2)])


class FakeAudiodump(http.server.BaseHTTPRequestHandler):
    drive = {}
    rips = []
    asked = []

    def log_message(self, *args):
        pass

    def answer(self, code, body=None):
        payload = b"" if body is None else json.dumps(body).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

    def handle_any(self, method):
        if self.headers.get("Authorization") != "Bearer " + TOKEN:
            return self.answer(401, {"error": "unauthorized"})
        url = urllib.parse.urlparse(self.path)
        path = url.path.removeprefix("/api/v1")
        length = int(self.headers.get("Content-Length") or 0)
        body = json.loads(self.rfile.read(length)) if length else None
        FakeAudiodump.asked.append((method, path, body))
        drive = FakeAudiodump.drive
        if path == "/drives":
            return self.answer(200, {"drives": [drive]})
        if path == "/drives/sr0/releases" and drive["disc"]["discid"] == "disc-unknown":
            return self.answer(200, {"discid": "disc-unknown", "found_by": "lengths", "releases": [
                {"release": DIGITAL_RELEASE,
                 "medium": {"medium": 1, "fits": True, "discid_match": False,
                            "note": "fits: every track within 0.4 s"}}]})
        if path == "/drives/sr0/releases":
            return self.answer(200, {"discid": drive["disc"]["discid"], "releases": [
                {"release": release(CD, "Record", [("CD", 3), ("CD", 2)]),
                 "medium": {"medium": 1, "fits": True, "note": "holds the disc's disc ID"}}]})
        if path == "/drives/sr0/fit":
            assert urllib.parse.parse_qs(url.query)["release"] == [DIGITAL]
            count = len(drive["disc"]["tracks"])
            media = [{"medium": m["position"], "fits": len(m["tracks"]) == count,
                      "track_count_matches": len(m["tracks"]) == count,
                      "note": "fits: every track within a second" if len(m["tracks"]) == count
                      else "does not fit"} for m in DIGITAL_RELEASE["media"]]
            media.sort(key=lambda m: not m["fits"])
            return self.answer(200, {"release": DIGITAL_RELEASE, "media": media})
        if path == "/drives/sr0/eject" and method == "POST":
            drive["disc"] = None
            return self.answer(200, {"drive": "sr0", "ejected": True})
        if path == "/drives/sr0/offset" and method == "POST":
            return self.answer(202, {"id": 9, "kind": "offset", "state": "queued"})
        if path == "/rips" and method == "POST":
            if drive["offset"] is None:
                return self.answer(409, {"error": "the read offset of drive sr0 is not known"})
            rip = {"id": len(FakeAudiodump.rips) + 1, "kind": "rip", "drive": "sr0",
                   "state": "queued", "created": "2026-12-08T10:00:00Z",
                   "release": body.get("release"), "medium": body.get("medium"),
                   "album": "Record" if body.get("release") else None,
                   "album_artist": "Band" if body.get("release") else None,
                   "track": None, "tracks_done": 0, "tracks_total": 3, "errors": 0, "skips": 0,
                   "folder": "/rips", "tracks": [
                       {"number": n, "data": False, "state": "pending", "pass": 0,
                        "progress": {"done": 0, "total": 100}, "errors": 0, "skips": 0,
                        "accurip": None} for n in (1, 2, 3)]}
            FakeAudiodump.rips.append(rip)
            return self.answer(201, rip)
        if path == "/rips":
            return self.answer(200, {"rips": [{k: v for k, v in r.items() if k != "tracks"}
                                              for r in FakeAudiodump.rips]})
        if path.startswith("/rips/"):
            rip = FakeAudiodump.rips[int(path.rsplit("/", 1)[1]) - 1]
            if method == "DELETE":
                rip["stopping"] = True
                return self.answer(202, rip)
            return self.answer(200, rip)
        return self.answer(404, {"error": "unknown " + path})

    def do_GET(self):
        self.handle_any("GET")

    def do_POST(self):
        self.handle_any("POST")

    def do_DELETE(self):
        self.handle_any("DELETE")


class AudiodumpPluginTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), FakeAudiodump)
        threading.Thread(target=cls.server.serve_forever, daemon=True).start()
        cls.base = "http://127.0.0.1:%d" % cls.server.server_address[1]

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()

    def setUp(self):
        self.cache = tempfile.TemporaryDirectory()
        FakeAudiodump.drive = {"id": "sr0", "model": "DRIVE X", "image": False, "offset": 6,
                               "busy": False, "disc": disc("disc-one", 3)}
        FakeAudiodump.rips = []
        FakeAudiodump.asked.clear()

    def tearDown(self):
        self.cache.cleanup()

    def run_plugin(self, what, action=None, inputs=None, token=TOKEN):
        given = {"schema": 1, "panel": "rip", "playing": None,
                 "settings": {"url": self.base, "token": token, "list": "From CDs"}}
        if action:
            given["action"] = action
            given["inputs"] = inputs or {}
        done = subprocess.run([PLUGIN, what], input=json.dumps(given), capture_output=True,
                              text=True, timeout=30,
                              env=dict(os.environ, HOME=self.cache.name,
                                       XDG_STATE_HOME=self.cache.name), check=True)
        return json.loads(done.stdout)

    def rows(self, answer):
        return [p for p in answer["parts"] if "track" in p]

    def button(self, answer, text):
        return next(b for p in answer["parts"] for b in p.get("buttons") or []
                    if b["text"] == text)

    def test_a_disc_musicbrainz_does_not_know_shows_releases_as_long(self):
        FakeAudiodump.drive["disc"] = disc("disc-unknown", 3)
        answer = self.run_plugin("panel")
        headings = [p["heading"] for p in answer["parts"] if "heading" in p]
        self.assertIn("Releases with tracks as long", headings)
        self.assertNotIn("Releases with this disc", headings)
        row = self.rows(answer)[1]
        self.assertEqual(row["track"], "Record")
        self.assertTrue(row["detail"].endswith("disc 1 · fits: every track within 0.4 s"), row)
        # A guess is not the button to press.
        self.assertEqual((row["buttons"][0]["text"], row["buttons"][0]["role"]), ("Rip", "normal"))
        # Kept with the lookup: said the same the next time.
        self.assertEqual(self.run_plugin("panel")["parts"], answer["parts"])

    def test_a_disc_is_ripped_with_a_release_of_its_disc_id(self):
        answer = self.run_plugin("panel")
        # Asked again while the window is open: a disc put in shows.
        self.assertEqual(answer["again_after"], 5)
        rows = self.rows(answer)
        self.assertEqual((rows[0]["track"], rows[0]["detail"]),
                         ("Audio CD", "3 tracks · 10:00 · disc-one"))
        self.assertEqual((rows[1]["track"], rows[1]["artist"]), ("Record", "Band"))
        self.assertEqual(rows[1]["detail"], "2008 · XW · 2×CD · Label · disc 1")
        # MusicBrainz is asked once per disc, not each time the window is.
        self.run_plugin("panel")
        self.assertEqual(sum(1 for a in FakeAudiodump.asked if a[1] == "/drives/sr0/releases"), 1)

        rip = rows[1]["buttons"][0]
        self.assertEqual((rip["text"], rip["role"]), ("Rip", "primary"))
        answer = self.run_plugin("panel", {"id": "rip", "value": rip["value"]})
        posted = [a for a in FakeAudiodump.asked if a[:2] == ("POST", "/rips")]
        self.assertEqual(posted[0][2], {"drive": "sr0", "release": CD, "medium": 1})
        self.assertEqual(self.rows(answer)[-1]["detail"], "Waiting for the drive")

        # Reading track 2, half way: the rip's bar, and each track with its title.
        ripping = FakeAudiodump.rips[0]
        ripping.update({"state": "reading", "track": 2, "tracks_done": 1})
        ripping["tracks"][0].update({"state": "done", "accurip": {"status": "match",
                                                                  "confidence": 12}})
        ripping["tracks"][1].update({"state": "reading", "progress": {"done": 50,
                                                                      "total": 100}})
        answer = self.run_plugin("panel")
        self.assertEqual(answer["again_after"], 2)
        rows = self.rows(answer)[-4:]
        self.assertEqual((rows[0]["track"], rows[0]["detail"], rows[0]["progress"]),
                         ("Record", "Track 2 of 3", 50))
        self.assertEqual([r["track"] for r in rows[1:]],
                         ["1  Song 1.1", "2  Song 1.2", "3  Song 1.3"])
        self.assertEqual(rows[1]["detail"], "Accurate, confidence 12")
        self.assertEqual((rows[2]["detail"], rows[2]["progress"], rows[2]["playing"]),
                         ("Reading", 50, True))
        self.assertEqual(self.run_plugin("status"), {"text": "Ripping 2/3", "detail": "Record"})

        # Done: what AccurateRip says, and the folder handed to the list set.
        ripping.update({"state": "done", "track": None, "tracks_done": 3,
                        "folder": "/rips/Band/Record (1)"})
        for track in ripping["tracks"]:
            track.update({"state": "done", "accurip": {"status": "match", "confidence": 12}})
        answer = self.run_plugin("panel")
        done = self.rows(answer)[-1]
        self.assertEqual(done["detail"], "3 tracks · All accurate")
        link = urllib.parse.urlparse(done["buttons"][0]["url"])
        self.assertEqual((link.scheme, link.netloc, link.path), ("melody", "list", "/add"))
        self.assertEqual(urllib.parse.parse_qs(link.query),
                         {"name": ["From CDs"], "path": ["/rips/Band/Record (1)"]})
        self.assertEqual(self.run_plugin("status"), {})

        # Finished rip details are cached in state and not re-fetched on subsequent polls.
        asked_before = sum(1 for a in FakeAudiodump.asked if a[1] == "/rips/1")
        self.run_plugin("panel")
        asked_after = sum(1 for a in FakeAudiodump.asked if a[1] == "/rips/1")
        self.assertEqual(asked_after, asked_before)

        # Offset jobs appear in the status bar while calibrating.
        FakeAudiodump.rips.append({"id": 2, "kind": "offset", "drive": "sr0", "state": "reading",
                                   "created": "2026-12-08T10:05:00Z"})
        self.assertEqual(self.run_plugin("status")["text"], "Finding offset")
        FakeAudiodump.rips.pop()

        # Cleared: gone from the window, though audiodump still has it.
        answer = self.run_plugin("panel", {"id": "clear"})
        self.assertNotIn("Rips", [p.get("heading") for p in answer["parts"]])

    def test_any_release_is_chosen_in_identify_and_kept_for_the_next_disc(self):
        FakeAudiodump.drive["disc"]["cdtext"] = {"title": "Record", "performer": "Band"}
        FakeAudiodump.drive["disc"]["tracks"][0]["cdtext"] = {"title": "One"}
        answer = self.run_plugin("panel")
        # Melody's Identify, with the disc's tracks, started on its own release.
        link = urllib.parse.urlparse(self.button(answer, "Choose release…")["url"])
        self.assertEqual((link.scheme, link.netloc, link.path), ("melody", "choose", "/release"))
        self.assertEqual(urllib.parse.parse_qs(link.query, keep_blank_values=True), {
            "panel": ["audiodump/rip"], "action": ["release:sr0"], "artist": ["Band"],
            "album": ["Record"], "release": [CD], "length": ["200000", "200000", "200000"],
            "title": ["One", "", ""]})

        # Chosen there: a digital release, its first disc.
        answer = self.run_plugin("panel", {"id": "release:sr0", "value": DIGITAL, "medium": 1})
        rows = self.rows(answer)
        self.assertEqual(rows[1]["detail"], "2008 · XW · 2×Digital Media · Label")
        self.assertEqual([r["track"] for r in rows[2:]], ["Disc 1 of 2 · Digital Media"])
        value = json.loads(rows[2]["buttons"][0]["value"])
        self.assertEqual(value, {"drive": "sr0", "release": DIGITAL, "medium": 1})

        # The next disc of the album: the release stays, its other medium fits.
        FakeAudiodump.drive["disc"] = disc("disc-two", 2)
        rows = self.rows(self.run_plugin("panel"))
        self.assertEqual([r["track"] for r in rows[2:]], ["Disc 2 of 2 · Digital Media"])
        # A disc none of its media has: let go of.
        FakeAudiodump.drive["disc"] = disc("disc-three", 7)
        answer = self.run_plugin("panel")
        self.assertIn({"heading": "Releases with this disc"}, answer["parts"])

    def ejects(self):
        return [a for a in FakeAudiodump.asked if a[1] == "/drives/sr0/eject"]

    def test_a_disc_ripped_is_ejected_once_its_rip_is_done(self):
        found = self.run_plugin("panel")
        self.run_plugin("panel", {"id": "rip", "value": self.button(found, "Rip")["value"]})
        FakeAudiodump.rips[0]["state"] = "reading"
        self.run_plugin("status")
        self.assertEqual(self.ejects(), [])
        # Done: the status bar's run, the first to see it, ejects it; once.
        FakeAudiodump.rips[0]["state"] = "done"
        self.run_plugin("status")
        self.assertEqual(len(self.ejects()), 1)
        self.assertIsNone(FakeAudiodump.drive["disc"])
        self.run_plugin("panel")
        self.assertEqual(len(self.ejects()), 1)

    def test_another_disc_put_in_meanwhile_stays(self):
        found = self.run_plugin("panel")
        self.run_plugin("panel", {"id": "rip", "value": self.button(found, "Rip")["value"]})
        FakeAudiodump.rips[0]["state"] = "done"
        FakeAudiodump.drive["disc"] = disc("disc-two", 2)
        self.run_plugin("panel")
        self.assertEqual(self.ejects(), [])
        self.assertEqual(FakeAudiodump.drive["disc"]["discid"], "disc-two")

    def test_what_audiodump_refuses_is_said(self):
        answer = self.run_plugin("panel", {"id": "release:sr0", "value": "not a release"})
        self.assertIn("no MusicBrainz release", answer["parts"][0]["paragraph"])

        FakeAudiodump.drive["offset"] = None
        answer = self.run_plugin("panel")
        find = self.button(answer, "Find offset")
        self.run_plugin("panel", {"id": find["action"], "value": find["value"]})
        self.assertIn(("POST", "/drives/sr0/offset", None), FakeAudiodump.asked)
        answer = self.run_plugin("panel", {"id": "rip", "value": json.dumps({"drive": "sr0"})})
        self.assertIn("offset of drive sr0 is not known", answer["parts"][0]["paragraph"])

        FakeAudiodump.drive["disc"] = None
        self.assertEqual(self.run_plugin("panel")["parts"][0]["status"], "No disc in the drive")

    def test_a_wrong_token_is_said(self):
        answer = self.run_plugin("panel", token="wrong")
        self.assertIn("audiodump/token", answer["parts"][-1]["status"])
        self.assertEqual(self.run_plugin("status", token="wrong"), {})


if __name__ == "__main__":
    unittest.main()
