# ADR-0363: Plugins in the status bar, and links that hand work on

## Status

Accepted, 2026-11-29. Extends the plugins of ADR-0288, the panels of
ADR-0291 and ADR-0303, and the melody:// links of ADR-0302.

## Context

- **A plugin had no way to say that something waits.** dropwatch knows
  when the artists it watches release something; a download is coming in.
  A panel says so only while it is open, and a trigger's notification is
  gone once read. What is new should be seen at a glance and be one press
  from the panel that deals with it.
- **Panels could not hand work to each other.** The releases dropwatch
  lists and the Karma plugin that fetches them from Soulseek are two
  plugins, written apart; one pressing "Find" has to reach the other's
  panel with what to look for.
- **A plugin cannot put files in a list.** An album downloaded is to be
  tagged and moved like any other, and that starts with it in a list --
  which only Melody makes, asking the engine the files belong to (ADR-0356).

## Decision

1. **`"status"` in `plugin.json`**: a list of `{"id", "run", "every",
   "panel", "timeout"}`. It is asked when the plugins are made (Melody
   starting, Settings saved), every `every` minutes -- 1 to 10080, or the
   key of a setting holding them; absent, not on a clock -- and after its
   plugin's panel answered a press. `panel` names one of the plugin's own
   panels: pressing the status shows it, raised, and asks it; without one,
   pressing asks the status again. `timeout` is 1 to 120 seconds, 30 by
   default. A plugin may have status entries and nothing else.
2. **What it is told**: `{"schema": 1, "status": ID, "engine": {…},
   "settings": {…}}`. **What it answers**: `{"text", "count", "detail"}` --
   a few words, 40 characters at most; a whole number drawn after them in
   the accent; and what it is about, said under the pointer. Neither words
   nor a count above 0, or `{}`, and it is not shown. Unknown keys, or a
   value out of place, are an answer that cannot be shown: what it showed
   stays, its tip saying why it is not current.
3. **Drawn as Melody's own**: in the status bar, before the playback
   modes, in the order the plugins are found; the words as quiet as the
   labels around them, the count in the accent -- no badge, no icon, no
   colour of the plugin's. One run of each at a time; asked meanwhile, it
   runs once more after.
4. **`melody://panel/<plugin>/<panel>?action=…&value=…`** -- a link or
   button a panel shows -- shows that plugin's panel, raised, and asks it,
   told `"action": {"id", "value"}` as if one of its own buttons had been
   pressed. Without `action`, it is only shown and asked. A plugin not
   enabled is said so in the status bar.
5. **`melody://list/add?name=…&path=…`**, `path` given once for each file
   or folder: the files and folders, on this computer and named whole, go
   into this computer's list of that name -- made when there is none --
   which is shown. The engine reads them, as Open folder has it do.
6. **Both only from within Melody.** A melody:// link opened in a browser
   may still invite (ADR-0302); one that would have a plugin download
   something or a list filled is refused and said so. Melody's own handler
   of melody:// -- what a panel's link and button open -- is within.

## Consequences

- The dropwatch plugin (melody-plugins; official since ADR-0364) shows new releases in the status
  bar and lists them in a New releases panel; its Find hands each to the
  Karma plugin's Soulseek panel, whose downloaded folders are put into a
  list with one press -- and the tagger and Move take them from there.
- Karma's download folder has to be on this computer, or mounted at the
  same path, for `list/add` to find the files; a plugin on another
  machine's daemon is told nothing about where Melody is.
- The status bar holds as many entries as enabled plugins have: each is
  shown only while it has something to say.

## Verification

- `plugins`: status entries read, every key checked, their interval from a
  setting; their answers read or refused; what a run is told.
- `window-plugins`: a status shown with its count, pressed showing its
  panel, asked again after a press there and gone when it has nothing to
  say, gone when its plugin is turned off; a panel's link asking another
  panel told the action, a folder put into a new list of the name given,
  and neither from outside Melody.
