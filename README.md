# wm2tj

A minimal X11 window manager based on [wm2](https://github.com/cannam/wm2) by Chris Cannam.
A Wayland version, **wm2tj-wl**, is in [`wayland/`](wayland/README.md) (prototype, source only).

**Status: beta (0.1.0).** Used daily on a few Xubuntu and Ubuntu laptops. It
builds warning-free on Debian, Ubuntu, Fedora, Arch and Alpine, but has only
been run on Xubuntu and Ubuntu so far (see "Known limitations").

Website (English / Japanese): <https://wm2tj.kaie-net.com/>

**Download:** `.deb` packages for Debian / Ubuntu (amd64) are on the
[latest release](https://github.com/wm2tj/wm2tj/releases/latest) (see
"Debian / Ubuntu packages" below). Other distributions build from source.

![wm2tj desktop: the settings window, a file manager and a terminal, each with a gold titanium vertical tab on its left, under the wm2tj-bar top bar](screenshots/wm2tj.webp)

wm2 (1997) gives every window a vertical tab on its left side and does almost
nothing else. I have used it for years whenever I put Linux on an underpowered
machine, and I still think it is one of the coolest-looking window managers
around. wm2tj keeps that look and that restraint, and adds what you need to
use it every day on a modern laptop:

- Window titles rendered with Xft and UTF-8 (Japanese and other non-Latin titles work)
- Maximise / restore (double-click the tab) and minimise (middle-click the tab)
- EWMH support: panels, taskbars, pagers, virtual desktops, struts, fullscreen
- Configurable look in `~/.wm2rc`: tab width and length, gloss colour, borders, fonts.
  The settings window has colour themes for the tabs, frames, menus and the bar together:
  glossy (Blue, Silver, Graphite, Purple, Yellow), solid (Classic, the grey of the original wm2;
  Ink, Navy, White, Yellow) and patterned (Marble,
  Titanium, Gold titanium, Glitter: drawn by wm2tj itself with `tab_texture`, no image files)
- A root menu with cascading folders and a search box (finds apps and open windows; works with an input method)
- Reload the configuration in place with `pkill -HUP -x wm2tj`, keeping the current desktop; a changed menu (apps installed, favourites edited) is picked up when the menu next opens, without a restart
- No polling while moving windows
- Three-finger touchpad swipe between desktops (`wm2-swipe`, XInput 2.4; no root or `input` group needed)
- Two-finger pinch zooms Chrome, which ignores touchpad pinches on X11 (`wm2-pinch` sends Ctrl+wheel; other applications with `pinch_apps` in `~/.wm2rc`)
- A three-finger tap (the touchpad's middle click) pastes what Ctrl+C copied, not the selected text (`wm2-tappaste`; a mouse's middle button still pastes the selection; `tap_paste primary` in `~/.wm2rc` for the X11 way)
- Drag a window against the outer left or right edge to take it to the next desktop, sliding over (the edge between two monitors is left alone)
- Several monitors (XRandR): a window maximises or goes fullscreen on its own monitor, new windows open on the monitor the pointer is on, and the menu stays on one monitor. Monitors added or removed while running are followed

Everything is done with the mouse, as in wm2 (there are no key bindings; the
same list is in `man wm2tj`):

| Action | Result |
|---|---|
| Left-drag the tab | Move the window (a click raises and focuses it) |
| Double-click the tab | Maximise / restore |
| Middle-click the tab (three-finger tap on a touchpad) | Minimise; bring it back from the bar's task list or the root menu |
| The square at the end of the tab | Close |
| Left-drag the bottom-right corner of the frame | Resize |
| Left-click the desktop | Cycle through the windows |
| Right-click the desktop | Root menu: favourites, application folders, open windows, session commands; type to search |

It comes with **wm2tj-bar**, a top bar drawn as a wm2tj tab laid on its side:
app menu, task list, virtual desktops, system tray, CPU / memory / Wi-Fi /
Bluetooth / volume / battery with their own menus, brightness and volume keys,
and a clock. With several monitors it can show on each of them (`monitors all`).
Plain C and Xlib; English UI with a Japanese translation.

The two are separate programs and you can use either without the other: the
window manager alone (the session then starts `xfce4-panel` if it is
installed, or runs with no bar), or the bar alone under another EWMH window
manager.

![wm2tj-bar](bar/screenshot.png)

## Layout

| Directory | Contents |
|---|---|
| `wm/` | wm2tj, the window manager (C++). `wm/README` is the original wm2 README; `wm/README-ja.txt` describes the changes (Japanese) |
| `wm/extras/` | menu generator, settings GUIs, `session-logout`, `power-dialog`, wallpaper, `wm2-swipe`, `wm2-pinch`, `wm2-tappaste`, systemd units. See `wm/extras/README-ja.txt` |
| `bar/` | wm2tj-bar, the top bar (C). `bar/README.md` (English) / `bar/README.ja.md` (Japanese) |
| `wayland/` | wm2tj-wl, the Wayland version: a compositor on wlroots 0.19 (C) and its bar. Prototype, built separately; see [`wayland/README.md`](wayland/README.md) |

## Building

Debian / Ubuntu:

```
sudo apt install g++ gcc make pkg-config libx11-dev libxext-dev libxft-dev libxi-dev libxrandr-dev libxtst-dev picom
make -C wm && sudo make -C wm install
make -C bar && sudo make -C bar install
make -C wm/extras install PREFIX=$HOME/.local   # optional extras
```

Package names for Fedora, Arch and Alpine are listed in `wm/README-ja.txt`
and `bar/README.md` (Alpine also needs `gettext-dev` for the bar). `make -C wm install-session` adds a "wm2tj" entry to the
display manager's session list. The top-level `make` / `sudo make install`
does all of the above (including the man pages) in one go.

### Debian / Ubuntu packages

Prebuilt `.deb` files are attached to the
[latest release](https://github.com/wm2tj/wm2tj/releases/latest) (older ones on
the [Releases](https://github.com/wm2tj/wm2tj/releases) page): `wm2tj` (window
manager, session, helpers) and `wm2tj-bar` (the bar, which also works with
other EWMH window managers). Install both, or just the one you want
(`wm2tj` only recommends the bar, it does not depend on it):

```
sudo apt install ./wm2tj_*.deb ./wm2tj-bar_*.deb
```

Install from a terminal as above. Double-clicking the `.deb` opens GDebi on
Xubuntu and other Ubuntu flavours, and its install step silently does
nothing after the password prompt (a GDebi/pkexec problem, not specific to
these packages). Upgrading works the same way: download the new `.deb` files
and run the same command.

If you built and installed from source before, that copy is in
`/usr/local/bin`, which comes first in `PATH`, so it keeps running after the
package is installed. **About wm2tj…** in the root menu warns about this.
Check with `which -a wm2tj wm2tj-bar` and remove the
`/usr/local` copies (`wm2tj`, `wm2tj-bar`, `wm2tj-bar-settings` and the
other files `make install` put there) before or after installing the
package.

To build them yourself:

```
sudo apt install build-essential debhelper pkgconf libx11-dev libxext-dev libxft-dev libxi-dev libxrandr-dev libxtst-dev gettext
dpkg-buildpackage -us -uc -b
sudo apt install ../wm2tj_*.deb ../wm2tj-bar_*.deb
```

## First login

Pick **wm2tj** in the session menu of the display manager (GDM, LightDM,
SDDM). The session starts the compositor, the bar, the input method and the
other helpers that are installed, and creates `~/.wm2rc` on the first login
from `/usr/share/wm2tj/wm2rc.sample` (the settings) plus a root menu
generated from the installed applications. Right-click the desktop: the
**wm2tj** folder of the menu has the settings window, the favourites editor,
the wallpaper chooser and **About wm2tj…** (the versions running and
installed, and from where); everything else is in `~/.wm2rc` (see `man wm2tj`)
and `~/.config/wm2tj-bar/config` (see `bar/README.md`). The menu is kept up
to date as applications are installed and removed.

## Known limitations (beta)

- Builds warning-free (`-Wall -Wextra`) on Debian stable, Ubuntu 24.04,
  Fedora, Arch and Alpine (musl, gcc and clang), but has only been *run* on
  Xubuntu and Ubuntu (GDM and LightDM). NixOS, Void and Gentoo are untested
- Packages exist for Debian / Ubuntu only; Arch, Fedora and Alpine build from
  source with `make` (native packages are planned for the next beta)
- `wm/` and `bar/`, and the packages, are for X11 (Xorg) only. The Wayland version
  in `wayland/` is a prototype, is not in the packages and is not built by the
  top-level `make`
- Volume control needs `wpctl` or `pactl` (plain ALSA is not supported)
- No WPA-Enterprise in the Wi-Fi menu, no StatusNotifierItem tray, a single
  X screen only (several monitors on it are fine), and no Latin-1 `WM_NAME` from very old applications
- Monitors driven by a second GPU may stay dark. This is common on laptops
  with an NVIDIA GPU, whose HDMI port is often wired to it, and on desktops
  that use both the integrated and a discrete GPU. It is X11 setup rather
  than wm2tj: connect the second GPU's outputs with
  `xrandr --setprovideroutputsource` (or the driver's PRIME settings), for
  example in `~/.xprofile`. The same goes for the monitor layout: the one a Wayland
  desktop saved is not used in an X11 session, so set it with `xrandr`.
  wm2tj and the bar follow whatever layout XRandR reports
- Touchpad swipes and pinches need Xorg 21 or later (XInput 2.4 gestures)

## Resource use

Measured with beta 8 on Ubuntu 26.04 (x86_64, Intel Core i5 laptop, one
monitor), with the desktop idle:

| | Memory of its own (private) | RSS, shared libraries included | CPU while idle |
|---|---|---|---|
| wm2tj | 5.3 MB | 17 MB | none measurable |
| wm2tj-bar | 5.0 MB | 15 MB | about 1–2 ms a second |

Multi-monitor support (beta 8) costs nothing measurable on a single monitor:
wm2tj stays at zero CPU and grows by about 0.2 MB, and the monitor layout is
read again only when XRandR reports a change.

## Licence

wm2tj is an independent fork. It is not affiliated with or endorsed by the
original author. Licensed under the MIT (X11) licence, as wm2 is; see
`LICENSE`, `COPYING`, `wm/COPYING` and `bar/COPYING`. The wm2 notice in
`wm/COPYING` adds that the names of the authors shall not be used in
advertising without permission; that applies to `wm/`.
