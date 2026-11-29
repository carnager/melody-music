# ADR-0366: A panel in a window of its own

## Status

Accepted, 2026-11-29. Extends the plugin panels of ADR-0291 and ADR-0303.

## Context

- **Side panels show together** (ADR-0299): Panels shows or hides them all,
  and each is a tab among them. That suits what follows the music -- About,
  the lyrics, the listening room -- seen at a glance while it plays.
- **Karma's Soulseek panel is a tool, used now and then**: a search, some
  downloads, done. As a side panel it is a tab always there, taking room
  from those that follow the music, and it opens with them whether wanted
  or not.

## Decision

1. **A panel may say `"window": true`**: it is then a window of its own, not
   a side panel -- not among the tabs, not shown by Panels, not opened when
   Melody starts. Anything but true or false there makes the plugin
   unusable.
2. **It opens from Workspace** -- an entry of its label, "Soulseek…", after
   Workspace's own -- **from its status** in the status bar (ADR-0363), and
   **from a link** a panel hands on (`melody://panel/…`, ADR-0363), told
   the action as a side panel is. Opened, it is brought to the front.
3. **It is asked while it is open**, as a side panel while it shows:
   closed, it asks nothing, and opened again it asks anew. Escape closes it,
   as a dialog's does. Its size and place are kept; one open when Settings
   are saved is open after.
4. **Karma's panel is one.**

## Consequences

- A plugin chooses where its panel lives; a user does not, as with every
  side panel's place today.
- The window's title is the panel's label and its icon the panel's
  (ADR-0364).
- Melody stops the panels' runs as it closes, before their windows go: one
  ending in between answered into a window already deleted.

## Verification

- `plugins`: `window` read, and refused when not true or false.
- `window-plugins`: a window panel is no side panel and asks nothing while
  closed; Workspace's entry opens it, asked; another panel's link opens it,
  told the action; its status, pressed, opens it.
