# wm2tj-wl — wm2tj for Wayland

**Status: prototype.** It is used as an everyday session on one laptop (Apple
M1, Fedora Asahi Remix), but settings and behaviour may still change, and there
are no packages: build it from source. The X11 version in [`../wm`](../wm) and
[`../bar`](../bar) goes on separately and is the one to use if you want
something settled.

![wm2tj-wl: two terminals with blue vertical tabs under the top bar, and the root menu open](screenshot.png)

Wayland has no place for a program that is only a window manager, so this is
not a port of `wm/` but a small compositor written on
[wlroots](https://gitlab.freedesktop.org/wlroots/wlroots) in C, starting from
its example `tinywl`. The look and the mouse rules are those of wm2tj on X11,
and it reads the same `~/.wm2rc` with the same keys, themes included.

## What works

- The wm2tj frame on every window: tab down the left side, close button,
  resize corner, gloss and textures. Applications that draw their own title bar
  (GTK header bars) get the tab as well
- Moving, resizing, maximising, hiding and cycling with the mouse as on X11,
  and the root menu with folders and a search box
- X11 programs through Xwayland, with the same frame
- Virtual desktops: sliding, three-finger swipes, pushing a window against the
  edge of the screen
- Several monitors, scaling (fractional too), rotation, hot-plugging; `wlr-randr`
  and `kanshi` work, or use `output` lines in `~/.wm2rc`
- Input methods (fcitx5: input-method-v2 to text-input-v3, and XIM for X11
  programs), in the menu's search box too
- Panels, wallpapers and launchers (layer-shell), screen lockers
  (ext-session-lock), idle, output power and gamma control, screen capture
- Touch screens and pens
- `wm2tj-bar-wl`, the top bar: wm2tj-bar redrawn for Wayland, with the same
  configuration file and a StatusNotifierItem tray

## Building

It needs **wlroots 0.19** exactly; other versions have a different API. Ubuntu
26.04 and Fedora 45 have it. Run these at the top of the source tree.

Debian / Ubuntu:

```
sudo apt install gcc make pkgconf libwlroots-0.19-dev wayland-protocols libwayland-dev \
    libxkbcommon-dev libinput-dev libxcb1-dev libcairo2-dev libpango1.0-dev \
    libfontconfig-dev librsvg2-dev libsystemd-dev
```

Fedora:

```
sudo dnf install gcc make pkgconf wlroots0.19-devel wayland-protocols-devel wayland-devel \
    libxkbcommon-devel libinput-devel libxcb-devel cairo-devel pango-devel \
    fontconfig-devel librsvg2-devel systemd-devel
```

Then:

```
make -C wayland
make -C wayland/bar PREFIX=/usr/local
sudo make -C wayland install      # the compositor, the bar and the login screen entry
make -C wayland install-tools PREFIX=$HOME/.local   # menu generator, settings, wallpaper, log out
```

`install-tools` installs the helpers of `wm/extras` (Python 3 with GTK 3 for the
windows) without the X11-only ones. The bar's settings window and its Japanese
translation belong to the X11 bar: `make -C bar && sudo make -C bar install`
adds them (that needs the X11 development packages, see `../bar/README.md`).

Useful at run time, each used only if it is installed: `xwayland` (X11
programs), `foot` or another terminal, `swaybg` (wallpaper), `swaylock` and
`swayidle` (locking), `fcitx5`, `mako` (notifications), a polkit agent,
`xdg-desktop-portal-wlr` and `xdg-desktop-portal-gtk`.

## Trying it

Inside the desktop you are using now, as a window:

```
wayland/wm2tj-wl -s foot
```

As a session: choose **wm2tj (Wayland)** on the login screen. Without a
`~/.wm2rc` one is generated on the first login if `wm2-menu-gen` is on the
login session's `PATH`.

| Keys | Action |
|---|---|
| `Super+Enter` | Terminal |
| `Alt+Tab` | Next window |
| `Ctrl+Alt+Left` / `Right` | Desktop on that side (with `Shift`, taking the window along) |
| `Super+1` … `9` | That desktop (with `Shift`, send the window there) |
| `Super+L` | Lock the screen |
| `Ctrl+Alt+BackSpace` | Leave |
| `Ctrl+Alt+F1` … | Switch to another virtual terminal |

The keyboard layout comes from the usual variables (`XKB_DEFAULT_LAYOUT=jp`).
For the session, put them in `~/.config/wm2tj-wl/env`, which
`wm2tj-wl-session` reads first. The commands in `~/.config/wm2tj-wl/session`
are run once it is up.

## Settings only this version has (`~/.wm2rc`)

`pkill -HUP -x wm2tj-wl` reads the file again.

| Key | Default | |
|---|---|---|
| `output "eDP-1" scale 1.25` | | One line per monitor: `scale N`, `mode 1920x1080@60`, `pos X,Y`, `transform 90`, `off`. `wlr-randr` shows the names |
| `tap_to_click`, `natural_scroll` | `yes`, `no` | Touchpad |
| `click_finger` | `no` | Tell buttons apart by the number of fingers pressing |
| `disable_while_typing` | `yes` | Touchpad off while typing |
| `pointer_speed` | `0` | -1 to 1 |
| `swipe_fingers`, `swipe_reverse` | `3`, `no` | Swiping between desktops; 0 turns it off |
| `edge_flip_delay`, `edge_flip_slide` | `500`, `200` | Milliseconds at the edge before the desktop changes, and for the slide |
| `lock_command` | `swaylock -f` | What `Super+L` runs |

For the bar (`~/.config/wm2tj-bar/config`): `auto_brightness yes` follows the
ambient light sensor, `monitors` is `primary`, `all` or the name of an output.

## Known limitations

- Swipes, touch screens, pens and external monitors have been tested with
  simulated devices only, not with real hardware
- wlroots 0.19 only
- The bar does not show the keyboard layout, and only the first monitor's bar
  has the tray
- An X11 program sees only the other X11 programs in the window list, so X11
  panels are of little use; use a layer-shell one

## Tests

`make check` runs the basic tests on a headless backend, without touching your
screen; `make check-all` runs all of them (the programs it needs are listed in
the `Makefile`). Their messages are in Japanese: `ok` is a pass, `NG` a
failure. To run them on a sanitizer build, see `make asan`.

## Licence

MIT (X11), see [`../COPYING`](../COPYING). tinywl is CC0
([`LICENSE.tinywl`](LICENSE.tinywl)); the files in `protocol/` carry their own
notices.
