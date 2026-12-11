# SPDX-License-Identifier: GPL-3.0-only
"""Tests for the official lrclib, scripts, web-search, and together plugins.

    python3 -m unittest discover -s tests/plugin-scripts
"""
import importlib.machinery
import importlib.util
import json
import os
import subprocess
import tempfile
import unittest
import urllib.parse

ROOT = os.path.join(os.path.dirname(__file__), "..", "..", "plugins")


def load_script(name, relpath):
    path = os.path.join(ROOT, relpath)
    loader = importlib.machinery.SourceFileLoader(name, path)
    spec = importlib.util.spec_from_loader(name, loader)
    module = importlib.util.module_from_spec(spec)
    loader.exec_module(module)
    return module


class OtherPluginsTest(unittest.TestCase):
    def test_lrclib_instrumental_short_circuits_and_cleaned_title_retries(self):
        lrclib = load_script("lrclib_plugin", "lrclib/lrclib")
        asked = []

        def fake_ask(path, query):
            asked.append((path, query))
            if path == "get" and query["track_name"] == "Orion":
                return {"instrumental": True}
            if path == "search" and query["track_name"] == "One":
                return [{"duration": 448, "syncedLyrics": "[00:01.00] Darkness"}]
            return [] if path == "search" else None

        lrclib.ask = fake_ask
        lyrics, instrumental = lrclib.find("Metallica", "Orion", "Master", 507)
        self.assertIsNone(lyrics)
        self.assertTrue(instrumental)
        # Never fell through to /api/search for a confirmed instrumental.
        self.assertEqual([p for p, _ in asked], ["get"])

        asked.clear()
        lyrics, instrumental = lrclib.find("Metallica", "One (2018 Remastered)", "", 444)
        self.assertEqual(lyrics, "[00:01.00] Darkness")
        self.assertFalse(instrumental)
        self.assertEqual(asked[-1], ("search", {"artist_name": "Metallica", "track_name": "One"}))

    def test_scripts_quote_safe_placeholder_and_context_in_errors(self):
        script = os.path.join(ROOT, "scripts", "scripts")
        given = {
            "schema": 1, "trigger": "albums", "on": "albums-added",
            "settings": {"albums": 'printf "%s\\n" "{}"'},
            "albums": [{"folder": "/music/Band's Best/Album 1", "artist": "Band", "album": "One"}],
        }
        done = subprocess.run([script], input=json.dumps(given), capture_output=True, text=True,
                              timeout=15, check=True)
        self.assertEqual(done.stdout.strip(), "/music/Band's Best/Album 1")

        failing = dict(given, settings={"albums": "echo line1 >&2; echo line2 >&2; exit 3"})
        err_done = subprocess.run([script], input=json.dumps(failing), capture_output=True,
                                  text=True, timeout=15)
        self.assertEqual(err_done.returncode, 1)
        self.assertIn("Band — One:", err_done.stderr)
        self.assertIn("line1 | line2", err_done.stderr)

    def test_web_search_escapes_lucene_and_prints_urls(self):
        script = os.path.join(ROOT, "web-search", "search")
        given = {"schema": 1, "albums": [{"artist": 'A "Quoted" Band', "album": '12" Mixes'}]}
        done = subprocess.run([script, "musicbrainz"], input=json.dumps(given),
                              capture_output=True, text=True, timeout=15, check=True)
        url = done.stdout.strip()
        self.assertTrue(url.startswith("https://musicbrainz.org/search?"))
        query = urllib.parse.parse_qs(urllib.parse.urlparse(url).query)["query"][0]
        self.assertEqual(query, 'releasegroup:"12\\" Mixes" AND artist:"A \\"Quoted\\" Band"')

    def test_together_start_join_invite_and_bare_server(self):
        together = load_script("together_plugin", "together/together")
        calls = []
        with tempfile.TemporaryDirectory() as tmp:
            together.STATE = os.path.join(tmp, "state.json")

            def fake_cli(given, *words, password=None):
                calls.append(words)
                return {}

            together.cli = fake_cli
            # Bare hostname defaults to https:// when starting a room.
            given = {
                "settings": {"server": "together.example.org", "name": "Rasi"},
                "inputs": {"room": "friday-doom", "password": ""},
            }
            state = {}
            msg = together.act(given, {"id": "start", "value": ""}, state)
            self.assertEqual(msg, "")
            self.assertEqual(calls[-1], ("together", "host", "https://together.example.org",
                                         "friday-doom", "-", "Rasi"))
            self.assertEqual(together.load_state().get("room"), "friday-doom")

            # Joining by pasted invite link works even without a configured server.
            join_by_link = {
                "settings": {"server": "", "name": "Rasi"},
                "inputs": {"invite": "  together.example.org/rooms/melody#abc123  "},
            }
            msg = together.act(join_by_link, {"id": "join", "value": ""}, state)
            self.assertEqual(msg, "")
            self.assertEqual(calls[-1], ("together", "join",
                                         "https://together.example.org/rooms/melody#abc123",
                                         "Rasi"))

            # Joining by room name + password uses the normalized server setting.
            join_by_name = {
                "settings": {"server": "together.example.org", "name": "Rasi"},
                "inputs": {"invite": "friday-doom", "join_password": "secret"},
            }
            msg = together.act(join_by_name, {"id": "join", "value": ""}, state)
            self.assertEqual(msg, "")
            self.assertEqual(calls[-1], ("together", "join", "https://together.example.org",
                                         "friday-doom", "secret", "Rasi"))


if __name__ == "__main__":
    unittest.main()
