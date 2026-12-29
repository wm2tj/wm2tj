#!/bin/bash
# タッチ・ペン・3 本指スワイプの試験 (画面なし)。偽の装置を持つ tests/wm2tj-wl-test を使う。
#   tests/touch.sh [OUTDIR]
here=$(cd "$(dirname "$0")" && pwd)

if [ -z "${WM2TJ_PID:-}" ]; then
    out=${1:-$(mktemp -d)}
    mkdir -p "$out"
    printf "desktops 3\nnew_window foot -T spawned\n" >"$out/wm2rc"
    rm -f "$out/fake"; mkfifo "$out/fake"
    export WM2TJ_FAKE_INPUT=$out/fake
    WM2TJ_BIN=${WM2TJ_TEST_BIN:-$here/wm2tj-wl-test} WM2TJ_RC=$out/wm2rc \
        exec "$here/run-headless.sh" "$out" "$0 inner" 2>"$out/session.log"
fi
exec 2>>"$OUT/test-stderr.log"
. "$here/lib.sh"
fake() { for l in "$@"; do echo "$l" >"$WM2TJ_FAKE_INPUT"; done; sleep 0.15; }
cur() { line desktops current; }
got() { grep -c "$1" "$OUT/touchy"; }

fake "swipe 3 120 10"; check "3 本指で右へ" "$(cur)" 1
fake "swipe 3 -120 10"; check "3 本指で左へ" "$(cur)" 0
fake "swipe 3 20 0"; check "短いのは無視" "$(cur)" 0
fake "swipe 3 60 100"; check "縦は無視" "$(cur)" 0
fake "swipe 4 120 0"; check "4 本指はアプリへ" "$(cur)" 0
fake "swipe 3 120 0 cancel"; check "取り消しは無視" "$(cur)" 0

# 背景の長押し = 右クリック
fake "touch-down 1 1000 500"
until_is 2 1 eval "state | grep -c '^menu '"
check "背景の長押しでメニュー" "$(state | grep -c '^menu ')" 1
fake "touch-up 1"
check "離しても閉じない" "$(state | grep -c '^menu ')" 1
read -r mx my <<<"$(rowpos Terminal)"
fake "touch-down 1 ${mx:-0} ${my:-0}" "touch-up 1"
until_is 5 1 count
check "行に触れると選ばれる" "$(count)" 1
fake "touch-down 1 1000 600" "touch-move 1 1100 600"; sleep 0.6
check "なぞったときはメニューを出さない" "$(state | grep -c '^menu ')" 0
fake "touch-up 1"

# 枠をつかんで動かす
"$here/vctl" touch 25000 >"$OUT/touchy" &
until_is 5 1 field touchy mapped 2>/dev/null; sleep 0.3
x=$(field touchy x) y=$(field touchy y)
fake "touch-down 1 $((x - 10)) $((y + 60))" "touch-move 1 $((x + 30)) $((y + 90))" \
    "touch-move 1 $((x + 90)) $((y + 100))" "touch-up 1"
near "タブを指で動かす x" "$(field touchy x)" $((x + 100)) 2
near "タブを指で動かす y" "$(field touchy y)" $((y + 40)) 2
x=$(field touchy x) y=$(field touchy y)

# タッチの分かるアプリには本物のタッチ
fake "touch-down 1 $((x + 50)) $((y + 60))" "touch-down 2 $((x + 150)) $((y + 60))" \
    "touch-move 2 $((x + 160)) $((y + 70))" "touch-up 1" "touch-up 2"
check "1 本目" "$(got '^touch down 1 50 60$')" 1
check "2 本目" "$(got '^touch down 2 150 60$')" 1
check "2 本目の動き" "$(got '^touch move 2 160 70$')" 1
check "両方離れる" "$(got '^touch up')" 2

# ペン
fake "pen-in $((x + 20)) $((y + 30))" "pen-down" "pen-move $((x + 40)) $((y + 50)) 0.5" "pen-up"
check "ペンが窓に入る" "$(got '^pen in$')" 1
check "ペン先" "$(got '^pen down$') $(got '^pen up$')" "1 1"
check "ペンの位置" "$(got '^pen move 40 50$')" 1
check "筆圧" "$(got '^pen pressure 32767$')" 1
fake "pen-move $((x - 10)) $((y + 60))"
check "枠の上では離れる" "$(got '^pen out$')" 1
fake "pen-down" "pen-move $((x - 50)) $((y + 80))" "pen-move $((x - 60)) $((y + 80))" "pen-up"
near "ペンでタブを動かす" "$(field touchy x)" $((x - 50)) 2
fake "pen-out"
check "ボタンは残らない" "$(buttons)" 0
finish
