# ADR-0365: A provider of the artist's albums, and dropwatch as one

## Status

Accepted, 2026-11-29. Adds a kind of provider to ADR-0293 and what a panel
is told (ADR-0301). Supersedes ADR-0364's decision 2 in part: the dropwatch
plugin has no Missing albums panel of its own; About lists the missing
albums, from dropwatch's list where it is enabled.

## Context

- **Missing albums were in two panels.** About lists the playing artist's
  albums missing from the library; ADR-0364 gave the dropwatch plugin a
  Missing albums panel of its own, from dropwatch's list, and About took
  MusicBrainz's -- asked a page a second, slow for an artist seen the first
  time. The same thing twice, the faster one in the wrong place.
- **What dropwatch knows is data, not a view.** About draws the missing
  albums -- their covers, the badges, Find with Karma; dropwatch only has
  the artist's albums at hand. A plugin cannot hand another data; Melody
  can, as it hands panels the library (ADR-0301) and asks providers for
  lyrics (ADR-0293).

## Decision

1. **A provider may provide `discography`**: the playing artist's albums. It
   is told what plays, with the tags the library has of it -- the artist's
   MusicBrainz id among them -- the engine and its settings, as a lyrics
   provider is (which is now told the tags too). It answers `{"source",
   "albums": [{"title", "id", "date", "kind", "url", "master"}]}`, each
   album a title and text, a `url` http or https -- or `{}` for an artist it
   does not know. Anything else is an answer that cannot be read: said in
   the log, and the next provider asked.
2. **A panel says `"provided": ["discography"]`** to be told it, as
   `"discography"` in its input. Before such a panel is asked about what
   plays, Melody asks the enabled discography providers in turn until one
   knows the artist; none, the panel is asked without. The answer is kept
   for the entry it was asked about: asked again -- a press, covers coming
   (ADR-0312) -- the panel is told it again, the provider not asked.
3. **About asks for it**: told a list, it works out the missing albums from
   that list against the library, as from MusicBrainz's, and says whose
   list it was; told none, it asks MusicBrainz, or Discogs.
4. **The dropwatch plugin provides it**, its list of the artist -- found by
   MusicBrainz id, which dropwatch's are, else by name -- without those it
   is told to ignore, albums and EPs. Its Missing albums panel and its
   Missing albums list in the context menu go; New releases, its status in
   the status bar and Open in dropwatch stay. Find with Karma on the missing
   albums is About's.

## Consequences

- dropwatch's address and token are set once, in its plugin, and About's
  missing albums come at once for an artist dropwatch watches.
- A panel asking for a discography waits for the providers first: dropwatch
  answers from its own database, in a tenth of a second; a provider that
  cannot be reached costs its time limit once per track.
- What About shows as missing is what dropwatch lists -- its own choice of
  release kinds and those ignored there -- for an artist it watches, and
  MusicBrainz's for the others.

## Verification

- `plugins`: a discography provider and a panel asking for it read, and
  refused otherwise; its answer read, `{}` as an artist unknown, and refused
  with an unknown key, a value not text, a link not to the web; a provider
  told the tags; a panel told the answer only when it asked; About taking
  the list it is told over MusicBrainz's.
- `window-plugins`: a panel told the albums another plugin's provider
  lists, the provider asked once for the track, not again when the panel
  is.
- `plugin-scripts`: dropwatch's albums and EPs for the artist, by id or by
  name, none ignored and no single; `{}` for one it does not watch; a
  dropwatch not reached said, and failed.
