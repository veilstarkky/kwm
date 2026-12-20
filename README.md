# kwm

A **minimal dynamic window manager** inspired by [dwm](https://dwm.suckless.org)
(suckless). Same tiling philosophy — master/stack, tags, monocle — but rebuilt
around three ideas:

1. **Super minimal.** One ~70 KB binary, libX11 as its only hard dependency,
   no heap allocation after startup, hand-written x86_64 assembly on the
   hottest code path. Typical RSS: **~1.8 MB** (measured; most of that is
   Xlib's own connection buffers).
2. **Configuration without recompiling.** Your config is a plain text file that is
   **re-read live the moment you save it** (inotify). No recompiling, no
   restarting, no commands to run. `SIGHUP` and a `reload_config` keybind work
   too.
3. **Focus follows the crosshair.** Point at a window and it gets focused
   automatically (configurable, with throttle).

> Lineage: kwm is an original clean-room implementation. Its tiling model,
> size-hint handling and EWMH behaviour follow dwm's design (MIT/X); the code
> here is new, written for runtime configuration instead of dwm's
> compile-time `config.h`. See `LICENSE`.

---

## Quick start

```sh
make                      # build (auto-detects XRandR + x86_64 asm)
sudo make install         # -> /usr/local/bin/kwm
mkdir -p ~/.config/kwm
cp config ~/.config/kwm/config   # or write your own
```

Start it from your `.xinitrc`:

```sh
exec kwm
```

Verify a config before trusting it:

```sh
kwm --check-config            # parses ~/.config/kwm/config, exit 0 = ok
kwm --dump-config             # prints exactly what kwm understood
```

## The config file

Location (first match wins): `-c FILE` argument, `$KWM_CONFIG`,
`$XDG_CONFIG_HOME/kwm/config`, `~/.config/kwm/config`.

Format — `key : value`, `#` comments, whitespace tolerant. **Every key is
optional**; missing keys fall back to built-in defaults, and a bad line is
skipped with a message instead of breaking your session.

```ini
# Colour Themes:
focused_border_colour    : #000000
unfocused_border_colour  : #444444
pinned_border_colour     : #ffb000

# General Options:
gaps                     : 5
border_width             : 3
master_width             : 60 # Percentage of screen width
master_count             : 1
resize_master_amount     : 1
move_window_amount       : 50
resize_window_amount     : 50
snap_distance            : 5
motion_throttle          : 60 # min ms between focus-follows-mouse refocuses
should_float             : "pcmanfm", "obs"
new_win_focus            : true
warp_cursor              : true
floating_on_top          : true
new_win_master           : false
start_fullscreen         : "mpv", "vlc"

# kwm extras:
shell                    : /bin/sh
focus_follows_mouse      : true
statusbar                : true
statusbar_height         : 18
statusbar_top            : true
statusbar_font           : "-*-fixed-medium-r-normal--*-*-*-*-*-iso8859-1"
clock_format             : "%H:%M"
tag_names                : "1", "2", "3", "4", "5", "6", "7", "8", "9"
respect_size_hints       : true

# Keybinds:
mod_key : super

bind : mod + Return : "st"                    # spawn (runs via $shell -c)
call : mod + shift + q : close_window         # built-in function
call : mod + r : reload_config                # (usually not needed!)

workspace : mod + 1         : move 1          # view workspace 1
workspace : mod + shift + 1 : swap 1          # send window to workspace 1, follow it
```

Both `colour` and `color` spellings are accepted. Colours are `#rrggbb`
(or `#rgb`). Booleans accept `true/false/yes/no/on/off/1/0`.

### Hot reload — the whole point

Save the file and kwm notices within ~150 ms (inotify watches both the file
and its directory, so editors that save via rename also work). Keybinds are
re-grabbed, colours re-applied, geometry re-arranged — windows are untouched.
If the new config has errors, **the old config stays active** and the errors
are printed to your session log.

Manual alternatives: `kill -HUP $(pidof kwm)`, or the `reload_config` call.

### Key combo syntax

`mod + shift + q` — `mod` is whatever `mod_key` says (`super`/`mod4`/`win`,
`alt`/`mod1`, `ctrl`, ...). Key names: letters, digits, `Return`, `space`,
`Tab`, `Up`/`Down`/`Left`/`Right`, `comma`, `period`, `equal`, `minus`,
`F1`–`F12`, `Page_Up`, ... (see `keysymtab` in `src/config.c`; single
characters always work). Bindings survive Caps/Num lock.

### Built-in functions (`call :`)

| function | what it does |
|---|---|
| `close_window` | WM_DELETE_WINDOW, fallback XKillClient |
| `quit` | clean exit |
| `focus_next` / `focus_prev` | cycle focus (visible windows, wraps) |
| `focus_next_mon` / `focus_prev_mon` | move focus between monitors |
| `move_next_mon` / `move_prev_mon` | send window to next/previous monitor |
| `master_next` / `master_prev` | swap focused window with its neighbour in tiling order (master <-> stack) |
| `master_increase` / `master_decrease` | master area width ± `resize_master_amount` % |
| `move_win_up/down/left/right` | move focused window (floats it first if tiled), snapping at edges |
| `resize_win_up/down/left/right` | resize focused window by `resize_window_amount` |
| `increase_gaps` / `decrease_gaps` | ±2 px gaps, live |
| `toggle_floating` | float/unfloat focused window |
| `global_floating` | toggle floating for *everything* |
| `fullscreen` | toggle fullscreen |
| `toggle_monocle` | master <-> monocle layout |
| `next_layout` / `prev_layout` | cycle all layouts |
| `toggle_pin` | pin: keeps window on top, pinned border colour |
| `centre_window` | centre floating window on its monitor |
| `toggle_bar` | show/hide the status bar |
| `reload_config` | re-read the config file |

## Features

**Tiling** — master/stack (dwm-style) with configurable master width/count,
gaps, monocle layout, real X borders with per-state colours
(focused/unfocused/pinned), floating windows (per-window, by WM_CLASS rule,
or global), fullscreen, pinned-on-top windows, edge snapping, window
centering, keyboard move/resize.

**Focus** — focus-follows-mouse with throttle (`motion_throttle`), optional
pointer warp to the focused window, click-to-focus, per-tag focus memory
implicit in the window list order.

**Workspaces** — 9 tags, `move`/`swap`/`view` per tag, EWMH
`_NET_CURRENT_DESKTOP`/`_NET_NUMBER_OF_DESKTOPS`/`_NET_DESKTOP_NAMES`.

**Status bar** — built in, X core fonts only (no Xft/fontconfig/freetype):
tags (accent = current), layout symbol, centred window title, clock.
Click a tag to switch to it. Toggle with `toggle_bar`.

**Monitors** — XRandR when available (auto-detected at build time; also
handles hot-plug via `RRScreenChangeNotify`), otherwise a single monitor.
All monitor commands work; they no-op on a single-monitor setup.

**ICCCM/EWMH done right** — size hints (min/max/base/increments/aspect),
transient-for dialogs float over their parent, WM_DELETE_WINDOW,
_NET_WM_STATE_FULLSCREEN requests, _NET_ACTIVE_WINDOW, _NET_CLIENT_LIST,
_NET_CLOSE_WINDOW, _NET_SUPPORTING_WM_CHECK. Terminals and dialogs behave.

**Memory discipline** — all state in static arrays (`Client clients[256]`,
4 monitors, 9 tags, 64 binds), zero `malloc` after startup, `-Os` +
`--gc-sections`, no threads, one process. Measured RSS ~1.8 MB under Xvfb;
on a real X server expect ~2–3 MB (Xlib dominates).

## Assembly

`src/x86_64.S` implements the two functions that run on *every* X event and
every rule match, in hand-written SysV-ABI asm (leaf functions, no frame):

- `kwm_win_find` — window-id lookup for event dispatch
- `kwm_streq` — WM_CLASS rule matching

Portable C fallbacks kick in automatically on other platforms or with
`make KWM_NO_ASM=1`. `test/test-asm.c` fuzz-compares asm vs C (300k cases)
as part of the test suite.

## Build

```sh
make                    # normal build
make KWM_NO_ASM=1       # no assembly (any platform)
make HAS_XRANDR=no      # single-monitor only (still works without libXrandr)
make clean install uninstall
make test               # full test suite (needs Xvfb; xdotool optional)
```

Dependencies: **libX11** (required), **libXrandr** (optional, auto-detected),
X core fonts (optional — the bar degrades to plain background rectangles if
no font loads). Nothing else. No threads, no daemons.

## Test suite

`make test` (or `bash test/run-tests.sh`) runs everything headlessly under
Xvfb — 30 checks:

- clean build, version/help flags
- config parser: sample config, **your reference config format**, dumps,
  rejection of bad numbers/functions, comments + colours
- asm vs C fuzz (300k cases)
- live integration: tiling geometry (disjoint, on-screen, master wider than
  stack), `should_float` rules, **focus follows mouse** (pointer warp →
  `_NET_ACTIVE_WINDOW`), **inotify hot-reload** (edit config → geometry
  changes), SIGHUP, real keybinds via xdotool/XTEST (workspace view,
  monocle, close_window), single-instance enforcement, **RSS budget**,
  clean shutdown

## Usage notes

- `bind` commands run through `$shell -c "..."`, so quotes/pipes/`&&` work.
  On a minimal system set `shell : /bin/ash` (or wherever your shell lives).
- New windows are appended to the stack (`new_win_master : false`, dwm
  default is the opposite — the reference config's semantics are honoured).
- `move_win_*` / `resize_win_*` float a tiled window first, then act on it.
- kwm refuses to start if another WM holds the root window (standard).

## Credits

- [dwm](https://dwm.suckless.org) by Michael Forster & the suckless community
  — the tiling ideas, size-hint wisdom and EWMH patterns this project stands
  on. (MIT/X-style licence; see LICENSE.)
- Config format compatible with the reference config used during development.