#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""What a change is checked with before it is committed:

    scripts/check.py                 build, all tests, format and tidy
    scripts/check.py -R tagger       the same, with only these tests
    scripts/check.py --no-tests      a change no test can see

Formatting and clang-tidy look at the C++ files changed against main (or
--base) and the uncommitted ones. Everything runs at the lowest priority, and
the tests sealed off from the session (tests/sealed-gate.sh). The rest --
clang, macOS, the whole tree under clang-tidy, sanitizers -- is CI's, at night.
"""

import argparse
import concurrent.futures
import json
import os
import pathlib
import shlex
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
BUILD = ROOT / "build" / "dev"
NICE = ["nice", "-n", "19"] + (["ionice", "-c3"] if shutil.which("ionice") else [])


def git(*arguments):
    return subprocess.run(["git", "-C", str(ROOT), *arguments], check=True,
                          capture_output=True, text=True).stdout.split("\n")


def changed(base):
    names = set(git("diff", "--name-only", f"{base}...HEAD"))
    names |= set(git("diff", "--name-only", "HEAD"))
    names |= set(git("ls-files", "--others", "--exclude-standard"))
    return sorted(ROOT / name for name in names
                  if name.endswith((".cpp", ".hpp")) and (ROOT / name).exists())


def run(title, command):
    print(f"-- {title}", flush=True)
    if subprocess.run([*NICE, *command], cwd=ROOT).returncode != 0:
        sys.exit(f"{title} failed")


def tidy(sources):
    """clang-tidy, and clang's own warnings, over the dev build's commands
    less what only GCC takes."""
    wanted = {str(source) for source in sources if source.suffix == ".cpp"}
    entries = []
    for entry in json.loads((BUILD / "compile_commands.json").read_text()):
        if entry["file"] not in wanted:
            continue
        kept, skip = [], False
        for word in shlex.split(entry["command"]):
            if skip:
                skip = False
            elif word == "-include":
                skip = True
            elif word not in ("-Winvalid-pch", "-mno-direct-extern-access", "-Werror") and \
                    not word.endswith(("/sccache", "/ccache")):
                kept.append(word)
        # A file built into more than one target is checked once.
        wanted.discard(entry["file"])
        entries.append({"directory": entry["directory"], "file": entry["file"], "arguments": kept})
    if not entries:
        return
    print(f"-- clang-tidy ({len(entries)} files)", flush=True)
    with tempfile.TemporaryDirectory() as folder:
        pathlib.Path(folder, "compile_commands.json").write_text(json.dumps(entries))

        def check(entry):
            return subprocess.run([*NICE, "clang-tidy", "--quiet", "--checks=clang-diagnostic-*", "-p", folder, entry["file"]],
                                  cwd=ROOT, capture_output=True, text=True)

        with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as pool:
            done = list(pool.map(check, entries))
    failed = [result for result in done if result.returncode != 0]
    for result in failed:
        print(result.stdout)
    if failed:
        sys.exit("clang-tidy failed")


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("-R", metavar="REGEX", help="only the tests ctest matches by this")
    parser.add_argument("--no-tests", action="store_true")
    parser.add_argument("--base", default="main", help="what the change is against")
    options = parser.parse_args()

    if not (BUILD / "build.ninja").exists():
        run("configure", ["cmake", "--preset", "dev"])
    sources = changed(options.base)
    if sources:
        run("format", ["clang-format", "--dry-run", "--Werror", *map(str, sources)])
    run("build", ["cmake", "--build", "--preset", "dev", "--", "--quiet"])
    if not options.no_tests:
        only = ["-R", options.R] if options.R else []
        # 16 at once is stable here and takes half a minute; each waits more
        # than it computes. With TMPDIR set, the engines' socket paths are
        # too long.
        print("-- tests", flush=True)
        tests = subprocess.run([*NICE, "tests/sealed-gate.sh", "build/dev", "-j16", "--timeout",
                                "600", "--output-on-failure", *only],
                               cwd=ROOT, capture_output=True, text=True,
                               env={key: value for key, value in os.environ.items()
                                    if key != "TMPDIR"})
        lines = tests.stdout.split("\n")
        if tests.returncode != 0:
            print("\n".join(line for line in lines
                            if " Passed " not in line and " Start " not in line), tests.stderr)
            sys.exit("tests failed")
        print("\n".join(line for line in lines if "tests passed" in line or "real" in line))
    tidy(sources)
    print("-- all good")


if __name__ == "__main__":
    main()
