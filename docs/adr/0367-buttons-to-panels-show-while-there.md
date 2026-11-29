# ADR-0367: A button to another plugin's panel shows while that panel is there

## Status

Accepted, 2026-11-29. Supersedes ADR-0364's decision 3: the Find with Karma
toggles in About and dropwatch go. Extends the links of ADR-0363.

## Context

- **The same switch, twice.** Find with Karma was a toggle in About and in
  dropwatch, each off by default, each to say what Melody already knows:
  whether the Karma plugin is enabled. Ticked in one and not the other,
  Find showed in one panel and not the other -- it looked missing.
- **A plugin is not told which others are enabled**, and should not need to
  be: a link to another plugin's panel only works while that panel is
  there, and Melody is what knows.

## Decision

1. **A button whose link opens another plugin's panel** --
   `melody://panel/<plugin>/<panel>` -- **is left out while that panel is not
   there**: the plugin not enabled, or without that panel. Any other button
   -- an action, a web page, `melody://list/add` -- shows as before.
2. **A plugin offers such a button always**: About and dropwatch give every
   album out already a Find button to Karma's Soulseek window; the Find
   with Karma toggles go.
3. **Find is a button in view**, not under the pointer only: it is what the
   row is for. Read stays quiet.

## Consequences

- Enabling Karma brings Find to New releases and About's missing albums at
  the next answer; turning it off takes it away. Nothing to tick elsewhere.
- Settings saved with the old toggle keep a value nothing reads.

## Verification

- `plugins`: a button to a panel not there left out, to one there kept, and
  every other kind of button kept; About's Find in view.
- `plugin-scripts`: dropwatch's Find on every release out, in view, Read
  quiet.
