#!/bin/bash
# X11 のドック・クリップボード・フレームの寸法の試験 (画面なし)。xclip は無ければ飛ばす。
#   tests/dock.sh [OUTDIR]
here=$(cd "$(dirname "$0")" && pwd)

if [ -z "${WM2TJ_PID:-}" ]; then
    out=${1:-$(mktemp -d)}
    mkdir -p "$out"
    WM2TJ_RC=/dev/null exec "$here/run-headless.sh" "$out" "$0 inner" 2>"$out/session.log"
fi
exec 2>>"$OUT/test-stderr.log"
[ -n "${DISPLAY:-}" ] || { echo "NG   Xwayland の DISPLAY が無い"; exit 1; }
. "$here/lib.sh"

vptr move 640 400
xterm +sb -T xt -e sleep 60 &
until_is 10 1 field xt active
prop() { xprop -name "$1" "$2" | sed 's/.*= //'; }
e=$(prop xt _NET_FRAME_EXTENTS)
check "_NET_FRAME_EXTENTS (左が太い)" "$(echo "$e" | awk -F', ' '{print ($1 > 10), ($2 <= 1), ($4 <= 1)}')" "1 1 1"

GDK_BACKEND=x11 python3 - <<'PY' &
import gi, subprocess
gi.require_version("Gtk", "3.0"); gi.require_version("GdkX11", "3.0")
from gi.repository import Gtk, Gdk, GdkX11, GLib
w = Gtk.Window(title="dock"); w.set_type_hint(Gdk.WindowTypeHint.DOCK)
w.set_default_size(1280, 40); w.move(0, 680); w.realize()
xid = w.get_window().get_xid()
subprocess.run(["xprop", "-id", str(xid), "-f", "_NET_WM_STRUT_PARTIAL", "32c", "-set",
    "_NET_WM_STRUT_PARTIAL", "0,0,0,40,0,0,0,0,0,0,0,1279"])
w.show(); GLib.timeout_add_seconds(6, Gtk.main_quit); Gtk.main()
PY
dock=$!
until_is 6 0,0,1280,680 line output usable
check "ドックの分を空ける" "$(line output usable)" "0,0,1280,680"
check "_NET_WORKAREA" "$(xprop -root _NET_WORKAREA | sed 's/.*= //')" "0, 0, 1280, 680"
wait $dock
until_is 3 0,0,1280,720 line output usable
check "ドックが消えれば戻る" "$(line output usable)" "0,0,1280,720"

if command -v xclip >/dev/null; then
    printf 'から Wayland' | wl-copy; sleep 0.3
    check "クリップボード Wayland → X11" "$(timeout 3 xclip -o -selection clipboard)" "から Wayland"
    printf 'から X11' | xclip -i -selection clipboard; sleep 0.3
    check "クリップボード X11 → Wayland" "$(timeout 3 wl-paste -n)" "から X11"
    printf '選択 W' | wl-copy --primary; sleep 0.3
    check "中ボタンの選択 Wayland → X11" "$(timeout 3 xclip -o -selection primary)" "選択 W"
fi

# 隠すと X11 のアプリにも「アイコン化」と伝わる
y=$(field xt y); x=$(field xt x)
vptr move $((x - 10)) $((y + 60)) click middle; sleep 0.3
check "隠れる" "$(count)" 0
check "_NET_WM_STATE_HIDDEN" "$(xprop -name xt _NET_WM_STATE | grep -c HIDDEN)" 1
finish
