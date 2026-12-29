#!/bin/bash
# GTK の窓とダイアログを X11 と Wayland の両方で見る試験 (画面なし)。x11.sh の続き。
#   tests/x11-gtk.sh [OUTDIR]
# 要るもの: xwayland・xterm・xwininfo・xprop (x11-utils)・xdotool・foot・python3-gi (GTK4)、make の TEST_TOOLS。
# X11 のプログラムは wm2tj-wl が起こした Xwayland にだけつなぐ (DISPLAY は run-headless.sh が渡す)。
here=$(cd "$(dirname "$0")" && pwd)

if [ -z "${WM2TJ_PID:-}" ]; then
    out=${1:-$(mktemp -d)}
    mkdir -p "$out"
    printf 'new_window foot -T spawned\n' >"$out/wm2rc"
    WM2TJ_RC=$out/wm2rc exec "$here/run-headless.sh" "$out" "dbus-run-session -- $0 inner" 2>"$out/session.log"
fi
exec 2>>"$OUT/test-stderr.log"
[ -n "${DISPLAY:-}" ] || { echo "NG   Xwayland の DISPLAY が無い"; exit 1; }

. "$here/lib.sh"
# X サーバから見た窓: xpos NAME → "X Y"、xsize NAME → "W H"
xpos() { xwininfo -name "$1" | awk '/Absolute upper-left X/{x=$NF} /Absolute upper-left Y/{y=$NF} END{print x, y}'; }
xsize() { xwininfo -name "$1" | awk '/Width:/{w=$NF} /Height:/{h=$NF} END{print w, h}'; }
xid() { xwininfo -name "$1" | awk '/Window id:/{print $4}'; }
xactive() { xprop -root _NET_ACTIVE_WINDOW | awk '{print $NF}'; }

vptr move 900 650
xterm +sb -T xt-A -e sleep 90 &
until_is 10 1 field xt-A active

# ダイアログ (WM_TRANSIENT_FOR) と、アプリ自前のタイトルバーからの移動
GDK_BACKEND=x11 python3 "$here/gtk-windows.py" >"$OUT/gtk-x11.log" 2>&1 &
gtk1=$!
sleep 4
check "X11 の GTK の窓" "$(field Parent kind)" x11
check "X11 のダイアログは細い枠" "$(field Dialog transient),$(field Dialog kind)" "1,x11"
px=$(field Parent x) py=$(field Parent y) pw=$(field Parent w) ph=$(field Parent h)
dw=$(field Dialog w) dh=$(field Dialog h)
check "ダイアログは親の中央" "$(field Dialog x),$(field Dialog y)" "$((px + (pw - dw) / 2)),$((py + (ph - dh) / 2))"
vptr move $((px - 24)) $((py + 100)) click
sleep 0.3
check "親を上げてもダイアログが上" "$(top)" Dialog
shot x11-04-dialog
kill $gtk1
sleep 0.8

for backend in x11 wayland; do
    GDK_BACKEND=$backend python3 "$here/gtk-windows.py" --headerbar >"$OUT/gtk-hb-$backend.log" 2>&1 &
    gtk=$!
    sleep 4
    px=$(field Parent x) py=$(field Parent y) pw=$(field Parent w)
    # ヘッダーバーの空いた所をつかんで動かす
    vptr move $((px + pw / 2)) $((py + 20)) sleep 100 down drag $((px + pw / 2 + 120)) $((py + 20 + 80)) up
    sleep 0.4
    # アプリは少し動いてから「動かして」と頼むので、その分だけ短い
    near "[$backend] 自前のタイトルバーで移動 x" "$(field Parent x)" $((px + 120)) 16
    near "[$backend] 自前のタイトルバーで移動 y" "$(field Parent y)" $((py + 80)) 16
    check "[$backend] 離したあと押下数が残らない" "$(buttons)" 0
    # そのあともフォーカスがポインタについて行く
    vptr move 300 150
    sleep 0.3
    check "[$backend] そのあともフォーカスが追従" "$(field xt-A active)" 1
    kill $gtk
    sleep 0.8
done

finish
