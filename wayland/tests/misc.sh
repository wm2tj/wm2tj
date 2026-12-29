#!/bin/bash
# 細かい機能の試験 (画面なし): 閉じるボタンの長押し・auto_raise・メニューのキーの押しっぱなし。
#   tests/misc.sh [OUTDIR]
here=$(cd "$(dirname "$0")" && pwd)

if [ -z "${WM2TJ_PID:-}" ]; then
    out=${1:-$(mktemp -d)}
    mkdir -p "$out"
    { printf 'destroy_window_delay 500\n'
      for i in $(seq 20); do printf 'menu "item %d" true\n' "$i"; done; } >"$out/wm2rc"
    WM2TJ_RC=$out/wm2rc exec "$here/run-headless.sh" "$out" "$0 inner" 2>"$out/session.log"
fi
exec 2>>"$OUT/test-stderr.log"
. "$here/lib.sh"

vptr move 640 400
STUBBORN=1 "$here/vctl" touch 30000 >"$OUT/stubborn" &
until_is 5 1 field touchy active
x=$(field touchy x) y=$(field touchy y) tab=$(field touchy tab)
# 閉じるボタンはタブの上の四角
bx=$((x - 20)) by=$((y + 6))
vptr move $bx $by down sleep 100 up
sleep 0.2
check "短く押すと「閉じて」と頼む" "$(grep -c 'close asked' "$OUT/stubborn")" 1
check "聞かないアプリは残る" "$(count)" 1
vptr move $bx $by down sleep 800 drag 900 600 up
sleep 0.2
check "長押しでも外で離せば何もしない" "$(count)" 1
vptr move $bx $by down sleep 800 up
until_is 2 0 count
check "長押しして離すと強制終了" "$(count)" 0
if [ -n "${DISPLAY:-}" ]; then
    xterm +sb -T xkill -e sleep 60 & xp=$!
    vptr move 641 401
    until_is 8 1 field xkill active
    vptr move $(($(field xkill x) - 20)) $(($(field xkill y) + 6)) down sleep 800 up
    until_is 3 0 count
    check "X11 の窓も強制終了" "$(count)" 0
fi

# メニューのキーの押しっぱなし
vptr move 100 100 click right
sel() { line menu sel; }
vkey key Down; a=$(sel)
vkey down Down sleep 1000 up Down; b=$(sel)
sleep 0.3; c=$(sel)
check "押しっぱなしで進む" "$([ $((b - a)) -ge 4 ] && echo many)" many
check "離すと止まる" "$c" "$b"
vkey key Escape
check "メニューが閉じる" "$(state | grep -c '^menu ')" 0

# auto_raise: 止まってから前に出る
printf 'auto_raise on\nauto_raise_delay 400\npointer_stopped_delay 80\n' >"$OUT/wm2rc"
kill -HUP "$WM2TJ_PID"; sleep 0.2
vptr move 640 400
foot -T one sh -c 'sleep 60' & until_is 5 1 field one mapped; sleep 0.5
foot -T two sh -c 'sleep 60' & sleep 0.8
vptr move $(($(field one x) - 10)) $(($(field one y) + 40)); sleep 0.1
check "入っただけでは変わらない" "$(top)" two
sleep 0.8
check "止まると前に出てフォーカス" "$(top) $(field one active)" "one 1"
finish
