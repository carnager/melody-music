# Documentation

## Using Melody

- [Installation](install.md) and [setup](setup.md).
- [Engines, agents and the phone](melody.md): how they connect, a headless
  `melodyd`, and `melody-cli`.
- [Local library](local-library.md#using-the-library): add folders, browse albums,
  search, and save searches.
- [Last.fm accounts and scrobbling](lastfm.md): independent local/server accounts and Love/Unlove.
- [Dynamic playlists](dynamic-playlists.md): rules and Last.fm sources, on either library.
- [Search syntax](query-language.md): field filters such as
  `bitspersample EQUAL 24` and `REPLAYGAIN_ALBUM_GAIN MISSING`.
- [Formatting syntax](formatting.md): fields, functions and examples; the full
  reference is [tkfmt.md](tkfmt.md).
- [Tagging and artwork](metadata-and-files.md#reviewing-fields-and-identifying-untagged-albums):
  review edits, match MusicBrainz tracks, and manage covers.

The more technical documents below describe how the features work and where
their limits are.

## Working on the code

[AGENTS.md](../AGENTS.md) has the rules and how a change is checked,
[architecture.md](architecture.md) how the system is built, and
[decisions.md](decisions.md) the rules the code does not explain by itself.

A development build and its checks:

```sh
cmake --preset dev
cmake --build --preset dev
scripts/check.py
```

Run these from the repository root. Sanitizer and static-analysis presets are
in [CMakePresets.json](../CMakePresets.json).

## Feature references

- [Up Next](up-next.md): temporary requests with automatic return to normal
  playback, held by the engine that plays.
- [Workspace](ui-workspace.md): tabs, views, controls, and performance requirements.
- [Local library](local-library.md): indexing, offline folders, refresh, and searches.
- [Metadata and files](metadata-and-files.md): tag drafts, artwork, rename/move, and recovery.
- [ReplayGain](replaygain.md): measurement, storage, and playback gain.
- [Playback and conversion](playback-library-conversion.md): working lists,
  conversion, and planned collection tools; its playback parts are partly
  historical.
- [Query language](query-language.md): the `tkq-1` grammar and evaluation rules.
- [Title formatting](title-formatting.md): the `tkfmt-1` language specification.
- [Plugins](plugins.md): context-menu actions run by programs of your own.
- [Listening together](together.md): a room friends listen in at once, through melody-together.
- [Tagging scripts](tagging-scripts.md): a tagging script as text, one
  `$`-statement per step.
- [Release checklist](release-checklist.md): packaging, legal, accessibility,
  stress, backup/restore, and end-to-end acceptance gates.
- [Roadmap](roadmap.md): remaining prioritized work and what 1.0 still needs.
- [Sources](sources.md): references used when designing and checking behavior.

[History](history/README.md) keeps retired and dated documents. Some older ones
here still call the application Trackbench or Trackknife, describe an MPD side it
no longer has, and cite decision records (ADR-0123) that are in git.

In specifications, **Melody decision** means behavior chosen for this app,
**Compatibility requirement** means behavior it must match elsewhere,
**Proposal** means a suggested direction, and **Unknown** means it still needs
research or a decision.
