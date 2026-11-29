# ADR-0364: dropwatch and Karma as official plugins, and panels with icons

## Status

Accepted, 2026-11-29. Makes the dropwatch and Karma plugins of ADR-0363
official; supersedes ADR-0309 -- About takes the artist's albums from
MusicBrainz again. Extends `plugin.json` (ADR-0288, ADR-0291) with icons,
and the track row of ADR-0304 with progress. Decision 2 superseded in part
by ADR-0365: dropwatch provides the artist's albums to About, and has no
Missing albums panel of its own. Decision 3 superseded by ADR-0367: no
toggles; Find shows while the Karma plugin is enabled.

## Context

- **dropwatch was set up twice.** About asked a dropwatch for the artist's
  albums (ADR-0309) with an address and token of its own; the dropwatch
  plugin, for New releases and its status, with another. The same token
  was entered in two places, and one could be right while the other was
  not.
- **The dropwatch and Karma plugins were in melody-plugins**, installed by
  hand, while About -- which links to the Karma plugin's panel -- comes with
  Melody. What works together should come together.
- **Missing albums could be looked at, not fetched.** New releases had a
  Find button handing a release to Karma's Soulseek panel; the missing
  albums About and the dropwatch plugin list had none.
- **Side panel tabs are labels**, cut short once there are more than three
  or four: "Ly…", "Missing alb…", "New rele…", "Souls…".
- **The plugins' panels were lists of links and pills**: "Artist — Title"
  underlined and wrapped over three lines, a Find pill beside each; a
  download's progress was a percentage in its detail.

## Decision

1. **dropwatch and Karma are official plugins**, in `plugins/` and
   installed with Melody, off until enabled as every official one. An
   official plugin may talk to a service you run yourself; it still needs
   no account with anyone else.
2. **dropwatch is set up once, in its own plugin.** About loses its
   dropwatch settings: its missing albums are MusicBrainz's, or Discogs's,
   as without them. The dropwatch plugin's Missing albums panel follows the
   playing artist -- found by MusicBrainz id, which dropwatch's are, else by
   name -- and is told the library (`"library": ["artist-albums"]`,
   ADR-0301): what is missing is dropwatch's list less what the library has,
   by release group, else by title, never behind as dropwatch's last look at
   the library may be. Albums and EPs, each a badge to hide them with.
3. **Find with Karma on missing albums too**: a toggle in About and in
   dropwatch, off by default. Ticked, each missing album out already has a
   Find button -- `melody://panel/karma/search?action=search&value=…`.
4. **The panels are drawn as Melody draws albums**: a release, a missing
   album, a Soulseek folder and a download are track rows (ADR-0304) -- the
   title over the artist, or who shares the folder, and the kind and date;
   New releases' and Missing albums' with covers from the Cover Art
   Archive, fetched by a process of the plugin's own and kept a week, the
   panel asked again while they come (ADR-0312). Find and Read are quiet:
   under the pointer only. New releases opens with a status line -- how many
   unread, of which kinds -- holding Mark all read.
5. **A track row may say how far it has come**: `"progress"`, a whole
   number from 0 to 100, drawn as a thin bar in the accent along its foot,
   under its words. Karma's downloads use it.
6. **`"icon"` in `plugin.json`**, for the plugin and for any panel: an SVG
   file named relative to the plugin's folder and within it -- anything else
   makes the plugin unusable, as any key out of place does. A panel naming
   none has its plugin's. The icon is drawn in the palette's text colour,
   its `currentColor` -- as Lucide's icons are -- and again when the
   palette changes.
7. **A side panel's tab with an icon shows the icon alone**, dimmed until
   chosen as a label is, its name in the tip; the Lyrics panel has one too.
   A panel without an icon keeps its label. The plugin's icon stands beside
   its name in Settings › Plugins.
8. **Every official plugin ships an icon**, from Lucide (ISC), as the output
   icons of ADR-0361: About an info sign, Listen together people, lyrics a
   scroll, web search a globe, scripts a terminal, dropwatch a disc -- New
   releases a bell -- and Karma a download arrow.

9. **No button out of reach in a narrow panel** (amended the same day): a
   row's, an item's or a status's buttons move beneath its words, at their
   start, once the line is too narrow for both -- the quiet ones then shown,
   as there is no room to keep for them; the status's words and detail wrap
   as one text, and so does what the panel was asked about. A part that
   still cannot shrink is scrolled to sideways, never cut off.

## Consequences

- The dropwatch and Karma folders in melody-plugins go; one of the same
  name in `~/.local/share/melody/plugins` would still be used instead.
  Their settings and tokens are kept, being by the plugin's name.
- About's missing albums for an artist seen the first time are as slow as
  MusicBrainz asked a page a second; the dropwatch plugin's panel has them
  at once.
- What the plugins keep between runs moves under
  `$XDG_STATE_HOME/melody/plugins/<name>/`, as About's: the kinds New
  releases shows are chosen again, the search Karma showed is gone.
- Their tests are Python, against fakes of dropwatch and karmad, run by
  ctest where Python is (`plugin-scripts`).

## Verification

- `plugins`: icons read for a plugin and a panel, a panel taking its
  plugin's, and refused outside the folder or not an SVG; a track's
  progress read, and refused out of 0 to 100 or not whole; every official
  plugin reads and its icons are there; About's missing album has a Find
  button handing it to Karma.
- `window-plugins`: a panel's tab shows its icon alone, narrow, its name in
  the tip; Lyrics' has one; one without keeps its label. A panel 220 pixels
  wide is no wider than it shows, every button within it, quiet ones
  beneath the words and shown; wide, beside them and under the pointer.
- `plugin-scripts`: New releases as album rows with covers, the year said
  only when not this one, Find and Read quiet, the status line and Mark all
  read; the missing albums worked out against the library told, filtered,
  none ignored, none not yet out to find; Karma's folders and downloads as
  rows, a download's progress, a finished folder said Downloaded, a failed
  one offering Retry.
