# Themes

A theme sets the colours of Melody's desktop window (`melody` and
`melody-pick`): the Qt palette, semantic status and rating colours, and
optional overrides for chrome surfaces. Melody ships two themes
([`themes/dark.json`](../themes/dark.json) and
[`themes/light.json`](../themes/light.json)); any `.json` file you put in your
themes folder appears beside them under **Settings → General → Appearance →
Colours**.

Choosing **As the system** follows the desktop's own palette (falling back to
`dark` when a desktop reports dark mode without supplying Qt a dark palette).

Right below **Colours**, **Accent** lets you override the active theme's accent
colour with a preset swatch or a custom colour without writing a JSON file (or
reset to **Theme default**).

## Live reload

While a user theme file from disk is active, Melody watches that file (and any
local base theme it `extends`) and reloads the window automatically whenever
you save changes. If the file has a syntax error mid-edit, Melody keeps the
current colours until the next valid save.

## Where

One JSON file per theme; its filename without `.json` is its id:

```
~/.local/share/melody/themes/
    dark-amber.json
    nord.json
```

On macOS your folder is `~/Library/Application Support/melody/themes/`.
Themes under `$XDG_DATA_DIRS/melody/themes` and `share/melody/themes` beside
the `melody` binary are found too; a file of the same id in your own folder
wins (including overriding `dark.json` or `light.json`).

`MELODY_THEME_PATH`, a list of folders separated like `PATH`, replaces all of
these -- useful when authoring a theme elsewhere. The id `system` is reserved.

For testing or screenshots, launch with `--theme <id>` (in addition to
`--dark` and `--light`).

## Theme file format

A minimal theme needs only four colours; every other role is derived from them:

```json
{
  "schema": 1,
  "name": "Nord",
  "appearance": "dark",
  "colors": {
    "window": "#2e3440",
    "base": "#272c36",
    "text": "#eceff4",
    "accent": "#88c0d0"
  }
}
```

Or extend an existing theme to tweak only what you want:

```json
{
  "schema": 1,
  "name": "Dark Amber",
  "extends": "dark",
  "colors": {
    "accent": "#e68a3a",
    "link": "#f0a65a"
  }
}
```

### Top-level keys

| Key | Required | Meaning |
| --- | --- | --- |
| `schema` | yes | `1`. |
| `name` | yes | Display name shown in Settings. |
| `appearance` | no | `"dark"` or `"light"`. Picks the matching icon-theme variant (e.g. `Papirus-Dark` vs `Papirus-Light`, `breeze-dark` vs `breeze`) and semantic defaults. Inferred from `window` luminance if omitted. |
| `extends` | no | Another theme's id (e.g. `"dark"` or `"light"`). Inherited colours and `appearance` are merged before this theme's own values. Chains may be up to 8 levels deep; cycles and missing bases are rejected. |
| `colors` | yes | Object mapping colour token names to hex strings (`#rrggbb` or `#aarrggbb`). |

An unknown key, invalid hex string, or missing required colour causes the file
to be skipped, and Settings explains why under **Appearance**.

### Colour tokens

#### Core (required unless inherited via `extends`)

| Token | Meaning |
| --- | --- |
| `window` | Window chrome, toolbars, docks, dialogs (`QPalette::Window`). |
| `base` | Content grounds: track lists, library tree, text inputs, menus (`QPalette::Base`). |
| `text` | Primary text (`QPalette::Text`, default for `window_text` and `button_text`). |
| `accent` | Primary accent: active buttons, focus rings, sliders, current track tint (`QPalette::Highlight` / `QPalette::Accent`). |

#### Optional palette overrides

Omitted tokens are derived automatically from the four core colours:

| Token | Qt role / meaning |
| --- | --- |
| `window_text` | `QPalette::WindowText` (defaults to `text`). |
| `alternate_base` | `QPalette::AlternateBase` (subtle row stripe). |
| `button` | `QPalette::Button`. |
| `button_text` | `QPalette::ButtonText` (defaults to `text`). |
| `bright_text` | `QPalette::BrightText` (defaults to `#ffffff`). |
| `highlighted_text` | Text on top of `accent` (`QPalette::HighlightedText`; auto white/black for contrast). |
| `link` | Hyperlinks, and Opus in the Codecs layout (`QPalette::Link`). |
| `link_visited` | Visited links, and Vorbis in the Codecs layout (`QPalette::LinkVisited`). |
| `muted` | Secondary / placeholder text (`QPalette::PlaceholderText`). |
| `tooltip_base` | Tooltip background (`QPalette::ToolTipBase`). |
| `tooltip_text` | Tooltip text (`QPalette::ToolTipText`). |
| `light`, `midlight`, `mid`, `dark`, `shadow` | Bevel and divider tones (`QPalette::Light` .. `QPalette::Shadow`). |
| `disabled_text` | Disabled text for window, input and button labels. |
| `disabled_accent` | Disabled `QPalette::Highlight`. |
| `disabled_highlighted_text` | Disabled `QPalette::HighlightedText`. |

#### Optional semantic tokens

| Token | Meaning |
| --- | --- |
| `star` | Rating stars (default `#f5c518`). |
| `success` | Positive status: added tags, good MusicBrainz track matches; lossless codecs in the Codecs layout. |
| `warning` | Caution status: modified tags, doubtful matches, expression warnings; AAC in the Codecs layout. |
| `error` | Error status: removed tags, poor matches, broken plugin cards; MP3 in the Codecs layout. |
| `playing` | Currently playing track row, playing tab dot, and playing rows in plugin panels (defaults to `accent`). |

#### Colours in lists

The **Style** of a [list layout](ui-workspace.md#how-a-list-is-drawn) colours
rows and cells by `accent`, `link`, `link_visited`, `success`, `warning`,
`error`, and `muted` under the name `quiet`. The Codecs layout and the Convert
window tell codecs apart by five of them, so keep `success`, `error`,
`warning`, `link` and `link_visited` distinct from each other and readable on
`base`.

#### Optional chrome surface overrides

By default, Melody's widget style mixes these dynamically from `window`,
`base`, `text` and `accent`. Set any of them to pin an exact colour:

| Token | Meaning |
| --- | --- |
| `header` | Transport header bar and bottom status bar ground (defaults to `window`). |
| `sidebar` | Left Library / Playlists sidebar and right side panels ground (defaults to `window` / `base`). |
| `hairline` | 1 px dividers, frame borders, header and tab-bar rules. |
| `border` | Input and checkbox borders. |
| `raised` | Unpressed button fill. |
| `hovered` | Hovered button / tab fill. |
| `pressed` | Pressed button fill. |
| `sunken` | Read-only inputs and shaded header/footer bands. |
| `row_hover` | Hovered list / table row fill. |
| `selection` | Selected list / table / menu item fill. |
| `dim` | Inactive tab labels. |
