# SPDX-License-Identifier: GPL-3.0-only
"""The official Karma plugin against a fake karmad: a search, its
folders ranked, one downloaded, its progress, and the folder come handed to
a list.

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

PLUGIN = os.path.join(os.path.dirname(__file__), "..", "..", "plugins", "karma", "karma-plugin")
TOKEN = "secret"


class FakeKarma(http.server.BaseHTTPRequestHandler):
    searches = {}
    downloads = []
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

    def body(self):
        length = int(self.headers.get("Content-Length") or 0)
        return json.loads(self.rfile.read(length)) if length else None

    def handle_any(self, method):
        if self.headers.get("Authorization") != "Bearer " + TOKEN:
            return self.answer(401, {"error": "unauthorized"})
        url = urllib.parse.urlparse(self.path)
        path = url.path.removeprefix("/api/v1")
        body = self.body()
        FakeKarma.asked.append((method, path, body))
        if method == "POST" and path == "/searches":
            search_id = len(FakeKarma.searches) + 1
            FakeKarma.searches[search_id] = {
                "search": {"id": search_id, "query": body["query"], "started_at": int(time.time()),
                           "responses": 3, "files": 5},
                "results": RESULTS}
            return self.answer(201, FakeKarma.searches[search_id]["search"])
        if path.startswith("/searches/"):
            search_id = int(path.rsplit("/", 1)[1])
            if search_id not in FakeKarma.searches:
                return self.answer(404, {"error": "no such search"})
            if method == "DELETE":
                del FakeKarma.searches[search_id]
                return self.answer(204)
            return self.answer(200, FakeKarma.searches[search_id])
        if path == "/downloads" and method == "GET":
            return self.answer(200, FakeKarma.downloads)
        if path == "/downloads" and method == "POST":
            added = []
            for remote in body["files"]:
                download = {"id": len(FakeKarma.downloads) + 1, "username": body["username"],
                            "path": remote, "directory": "/dl/Record", "size": 100,
                            "state": {"state": "transferring", "bytes": 50, "size": 100}}
                FakeKarma.downloads.append(download)
                added.append(download)
            return self.answer(201, added)
        if path == "/downloads" and method == "DELETE":
            which = urllib.parse.parse_qs(url.query).get("state", [""])[0]
            FakeKarma.downloads = [d for d in FakeKarma.downloads
                                   if d["state"]["state"] != which.rstrip("ed") + "ed"
                                   and d["state"]["state"] != which]
            return self.answer(204)
        if path.startswith("/downloads/") and method == "DELETE":
            dl_id = int(path.rsplit("/", 1)[1])
            FakeKarma.downloads = [d for d in FakeKarma.downloads if d["id"] != dl_id]
            return self.answer(204)
        return self.answer(404, {"error": "unknown " + path})

    def do_GET(self):
        self.handle_any("GET")

    def do_POST(self):
        self.handle_any("POST")

    def do_DELETE(self):
        self.handle_any("DELETE")


def track(path, ext="flac", **more):
    entry = {"path": path + "." + ext, "size": 30_000_000, "bitrate": None, "duration": 200,
             "vbr": None, "sample_rate": 44100 if ext == "flac" else None,
             "bit_depth": 16 if ext == "flac" else None}
    entry.update(more)
    return entry


RESULTS = [
    # Busy, a long queue: lossless, but last of the lossless.
    {"username": "slow", "slot_free": False, "upload_speed": 10_000, "queue_length": 30,
     "files": [track("Music\\Band\\Record\\01 One"), track("Music\\Band\\Record\\02 Two")]},
    # A free slot: first.
    {"username": "fast", "slot_free": True, "upload_speed": 900_000, "queue_length": 0,
     "files": [track("share\\Band - Record (2026)\\01 One"),
               track("share\\Band - Record (2026)\\02 Two"),
               {"path": "share\\Band - Record (2026)\\cover.jpg", "size": 10, "bitrate": None,
                "duration": None, "vbr": None, "sample_rate": None, "bit_depth": None}]},
    # Lossy: left out while Lossless is chosen.
    {"username": "mp3", "slot_free": True, "upload_speed": 900_000, "queue_length": 0,
     "files": [track("x\\Record\\01", "mp3", bitrate=320)]},
]


class KarmaPluginTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), FakeKarma)
        threading.Thread(target=cls.server.serve_forever, daemon=True).start()
        cls.base = "http://127.0.0.1:%d" % cls.server.server_address[1]

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()

    def setUp(self):
        self.cache = tempfile.TemporaryDirectory()
        FakeKarma.searches.clear()
        FakeKarma.downloads = []
        FakeKarma.asked.clear()

    def tearDown(self):
        self.cache.cleanup()

    def run_plugin(self, what, action=None, inputs=None, token=TOKEN):
        given = {"schema": 1, "panel": "search", "playing": None,
                 "settings": {"url": self.base, "token": token, "list": "From Soulseek",
                              "results": "30"}}
        if action:
            given["action"] = action
            given["inputs"] = inputs or {}
        done = subprocess.run([PLUGIN, what], input=json.dumps(given), capture_output=True,
                              text=True, timeout=30,
                              env=dict(os.environ, HOME=self.cache.name,
                                       XDG_STATE_HOME=self.cache.name), check=True)
        return json.loads(done.stdout)

    def items(self, answer):
        return [p for p in answer["parts"] if "track" in p]

    def test_a_search_lists_folders_the_best_first_and_one_is_downloaded(self):
        # Handed on from another panel, as dropwatch's Find does.
        answer = self.run_plugin("panel", {"id": "search",
                                           "value": "Band: Record (Deluxe) - Remaster"})
        self.assertEqual(FakeKarma.asked[0], ("POST", "/searches",
                                              {"query": "Band Record Deluxe Remaster"}))
        # Still gathering answers: asked again soon.
        self.assertEqual(answer["again_after"], 3)
        self.assertEqual(answer["parts"][0]["value"], "Band Record Deluxe Remaster")
        rows = self.items(answer)
        # Drawn as Melody draws an album: the folder over who shares it.
        self.assertEqual([(r["track"], r["artist"]) for r in rows],
                         [("Band - Record (2026)", "fast"), ("Record", "slow")])
        self.assertIn("2 tracks", rows[0]["detail"])
        self.assertIn("FLAC 16/44.1", rows[0]["detail"])
        self.assertIn("free slot", rows[0]["detail"])
        self.assertIn("queue 30", rows[1]["detail"])

        # Lossless off: the MP3 folder too.
        answer = self.run_plugin("panel", {"id": "filter", "value": "lossless"})
        self.assertIn("Record", [r["track"] for r in self.items(answer)])
        self.assertEqual(len(self.items(answer)), 3)
        self.run_plugin("panel", {"id": "filter", "value": "lossless"})

        # Downloaded: everything of that folder that answered from that user
        # -- the cover too, for the tagger.
        button = rows[0]["buttons"][0]
        self.assertEqual(button["text"], "Download")
        answer = self.run_plugin("panel", {"id": "download", "value": button["value"]})
        posted = [a for a in FakeKarma.asked if a[:2] == ("POST", "/downloads")]
        self.assertEqual(posted[0][2], {"username": "fast",
                                        "files": ["share\\Band - Record (2026)\\01 One.flac",
                                                  "share\\Band - Record (2026)\\02 Two.flac",
                                                  "share\\Band - Record (2026)\\cover.jpg"]})
        rows = self.items(answer)
        self.assertEqual(rows[0]["buttons"][0]["text"], "Coming")
        downloads = rows[-1]
        self.assertEqual((downloads["track"], downloads["artist"]), ("Record", "fast"))
        self.assertEqual(downloads["detail"], "0 of 3 files · 150 B of 300 B")
        said = [p for p in answer["parts"] if "status" in p][-1]
        self.assertEqual((said["status"], said["detail"], said["live"]),
                         ("Downloading", "1 coming", True))
        self.assertNotIn("buttons", said)
        # How far it has come: a bar along its foot.
        self.assertEqual(downloads["progress"], 50)
        # By bytes, a file still queued counted by the size karmad knows of
        # it from the search -- a large one holding the bar back.
        states = [d["state"] for d in FakeKarma.downloads]
        FakeKarma.downloads[0]["state"] = {"state": "completed", "path": "/dl/Record/x.flac",
                                           "size": 100}
        FakeKarma.downloads[2]["state"] = {"state": "queued", "place": 3}
        FakeKarma.downloads[2]["size"] = 400
        partly = self.items(self.run_plugin("panel"))[-1]
        self.assertEqual((partly["detail"], partly["progress"]),
                         ("1 of 3 files · 150 B of 600 B", 25))
        # Its size not known -- an older karmad -- it counts as the others
        # do on average, so the bar does not run back once it starts.
        del FakeKarma.downloads[2]["size"]
        partly = self.items(self.run_plugin("panel"))[-1]
        self.assertEqual((partly["detail"], partly["progress"]), ("1 of 3 files", 50))
        FakeKarma.downloads[2]["size"] = 100
        for download, state in zip(FakeKarma.downloads, states):
            download["state"] = state
        self.assertEqual([b["text"] for b in downloads["buttons"]], ["Cancel"])
        self.assertEqual(downloads["buttons"][0]["action"], "cancel")

        # In the status bar while it comes.
        self.assertEqual(self.run_plugin("status")["count"], 1)

        # Come, the search done gathering: asked again no more, and the
        # folder handed to the list set, on this computer.
        FakeKarma.searches[1]["search"]["started_at"] -= 60
        for download in FakeKarma.downloads:
            download["state"] = {"state": "completed", "path": "/dl/Record/x.flac", "size": 100}
        answer = self.run_plugin("panel")
        self.assertNotIn("again_after", answer)
        # The answer it came from says so, and is not downloaded again.
        self.assertEqual(self.items(answer)[0]["buttons"][0]["text"], "Downloaded")
        come = self.items(answer)[-1]
        self.assertEqual(come["detail"], "3 files")
        said = [p for p in answer["parts"] if "status" in p][-1]
        self.assertEqual((said["status"], said["detail"]), ("Done", "1 finished"))
        self.assertEqual(said["buttons"][0]["action"], "clear-finished")
        self.assertNotIn("progress", come)
        add = come["buttons"][0]
        self.assertEqual(add["text"], "Add to From Soulseek")
        link = urllib.parse.urlparse(add["url"])
        self.assertEqual((link.scheme, link.netloc, link.path), ("melody", "list", "/add"))
        self.assertEqual(urllib.parse.parse_qs(link.query),
                         {"name": ["From Soulseek"], "path": ["/dl/Record"]})
        self.assertEqual(self.run_plugin("status"), {})

        # One failed: the answer offers to try that again.
        FakeKarma.downloads[0]["state"] = {"state": "failed"}
        retry = self.items(self.run_plugin("panel"))[0]["buttons"][0]
        self.assertEqual((retry["text"], retry["action"], retry["value"]),
                         ("Retry", "retry", "/dl/Record"))
        FakeKarma.downloads[0]["state"] = {"state": "completed", "path": "/dl/Record/x.flac",
                                           "size": 100}

        # Cleared, the search goes from karmad too.
        answer = self.run_plugin("panel", {"id": "clear"})
        self.assertIn(("DELETE", "/searches/1", None), FakeKarma.asked)
        self.assertEqual(self.items(answer)[-1]["track"], "Record")

    def test_a_search_karmad_forgot_is_let_go(self):
        self.run_plugin("panel", {"id": "search", "value": "Band"})
        FakeKarma.searches.clear()
        answer = self.run_plugin("panel")
        self.assertIn("paragraph", answer["parts"][2])

    def test_a_wrong_token_is_said(self):
        answer = self.run_plugin("panel", token="wrong")
        self.assertIn("karmad token", answer["parts"][-1]["status"])
        self.assertEqual(self.run_plugin("status", token="wrong"), {})

    def test_cancel_download_stale_search_path_mapping_and_find_action(self):
        # Download from a search karmad forgot says so cleanly instead of crashing.
        answer = self.run_plugin("panel", {"id": "search", "value": "Band Record"})
        dl_btn = self.items(answer)[0]["buttons"][0]
        FakeKarma.searches.clear()
        stale = self.run_plugin("panel", {"id": "download", "value": dl_btn["value"]})
        self.assertTrue(any("no longer in karmad" in p.get("paragraph", "")
                            for p in stale["parts"]))

        # Active downloads can be cancelled folder-wide.
        answer = self.run_plugin("panel", {"id": "search", "value": "Band Record"})
        dl_btn = self.items(answer)[0]["buttons"][0]
        answer = self.run_plugin("panel", {"id": "download", "value": dl_btn["value"]})
        cancel_btn = self.items(answer)[-1]["buttons"][0]
        self.assertEqual(cancel_btn["action"], "cancel")
        after_cancel = self.run_plugin("panel", {"id": "cancel", "value": cancel_btn["value"]})
        self.assertEqual(FakeKarma.downloads, [])
        self.assertNotIn("Downloads", [p.get("heading") for p in after_cancel["parts"]])

        # Remote-to-local download path mapping rewrites melody://list/add paths.
        FakeKarma.downloads.append({
            "id": 99, "username": "fast", "path": "share\\Record\\01.flac",
            "directory": "/srv/slsk/Record", "size": 100,
            "state": {"state": "completed", "path": "/srv/slsk/Record/01.flac", "size": 100},
        })
        given = {"schema": 1, "panel": "search", "playing": None,
                 "settings": {"url": self.base, "token": TOKEN, "list": "Downloads",
                              "remote_folder": "/srv/slsk", "local_folder": "/mnt/slsk"}}
        done = subprocess.run([PLUGIN, "panel"], input=json.dumps(given), capture_output=True,
                              text=True, timeout=30,
                              env=dict(os.environ, HOME=self.cache.name,
                                       XDG_STATE_HOME=self.cache.name), check=True)
        mapped = json.loads(done.stdout)
        add_url = self.items(mapped)[-1]["buttons"][0]["url"]
        self.assertEqual(urllib.parse.parse_qs(urllib.parse.urlparse(add_url).query)["path"],
                         ["/mnt/slsk/Record"])

        # Context-menu find action prints a melody://panel/karma/search link.
        find_done = subprocess.run(
            [PLUGIN, "find"],
            input=json.dumps({"schema": 1, "albums": [{"artist": "Band", "album": "Record (2026)"}]}),
            capture_output=True, text=True, timeout=30, check=True)
        link = urllib.parse.urlparse(find_done.stdout.strip())
        self.assertEqual((link.scheme, link.netloc, link.path), ("melody", "panel", "/karma/search"))
        self.assertEqual(urllib.parse.parse_qs(link.query),
                         {"action": ["search"], "value": ["Band Record 2026"]})


if __name__ == "__main__":
    unittest.main()
