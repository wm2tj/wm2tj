#!/bin/bash
# 仮想デスクトップの試験 (画面なし): キー・ドラッグで端へ・ext-workspace・動的デスクトップ・X11 の側。
#   tests/desktops.sh [OUTDIR]
here=$(cd "$(dirname "$0")" && pwd)

if [ -z "${WM2TJ_PID:-}" ]; then
    out=${1:-$(mktemp -d)}
    mkdir -p "$out"
    printf "desktops 3\nedge_flip_delay 300\nedge_flip_slide 100\n" >"$out/wm2rc"
    WM2TJ_RC=$out/wm2rc exec "$here/run-headless.sh" "$out" "$0 inner" 2>"$out/session.log"
fi
exec 2>>"$OUT/test-stderr.log"
. "$here/lib.sh"
cur() { line desktops current; }
ws() { "$here/vctl" workspaces | sed 's/ outputs.*//'; }
open() { foot -T "$1" sh -c 'sleep 90' & until_is 5 1 field "$1" active; }

vptr move 900 650
check "はじめは 1 番目、全部で 3 つ" "$(cur) $(line desktops count)" "0 3"
check "バーから見た一覧" "$(ws)" "1* 2 3"
open A
open B
check "窓が 2 つ" "$(count)" 2

vkey down Control_L down Alt_L key Right up Alt_L up Control_L
check "Ctrl+Alt+→ で隣へ" "$(cur)" 1
check "隣は空" "$(count)" 0
check "前の窓は「よそ」にある" "$(state | grep -c '^away desktop=0 ')" 2
check "バーから見た一覧が動く" "$(ws)" "1 2* 3"
check "よその窓はどの画面にも載らない" "$("$here/vctl" windows | grep -c ' off$')" 2
open C
check "新しい窓は今のデスクトップに" "$(count) $(field C desktop)" "1 1"
vkey down Control_L down Alt_L key Left up Alt_L up Control_L
check "Ctrl+Alt+← で戻る" "$(cur) $(count)" "0 2"
check "戻ると窓が活きる" "$(state | grep -c '^view .* active=1')" 1
vkey down Control_L down Alt_L key Left up Alt_L up Control_L
check "端より先へは行かない" "$(cur)" 0

"$here/vctl" activate 3
check "バーから 3 番目へ" "$(cur)" 2
"$here/vctl" activate 1
check "バーから 1 番目へ" "$(cur)" 0

# 窓ごと移る
vptr move 900 650
t=$(state | grep '^view .* active=1' | sed 's/.* title=//')
vkey down Control_L down Alt_L down Shift_L key Right up Shift_L up Alt_L up Control_L
check "Shift 付きは窓ごと" "$(cur) $(field "$t" desktop)" "1 1"
check "窓は活きたまま" "$(field "$t" active)" 1
vkey down Control_L down Alt_L down Shift_L key Left up Shift_L up Alt_L up Control_L
check "窓ごと戻る" "$(cur) $(count)" "0 2"
vkey down Super_L key 2 up Super_L
check "Super+2" "$(cur)" 1
vkey down Super_L key 1 up Super_L
check "Super+1" "$(cur)" 0

# タブをつかんで右端に押し付ける
vkey down Super_L key 1 up Super_L
x=$(field A x) y=$(field A y) w=$(field A w)
tabx=$((x - 10)) taby=$((y + 60))
# vptr が終わるとポインタごと消えるので、押したまま待つのも 1 回の呼び出しで
vptr move $tabx $taby down drag 1279 $taby sleep 700 up
check "端に押し付けると隣へ" "$(cur)" 1
check "窓がついて来る" "$(field A desktop)" 1
check "動きが終わっている" "$(line desktops sliding)" 0
check "窓は画面の中" "$([ "$(field A x)" -lt 1280 ] && echo in)" in
# すぐ離せば移らない
x=$(field A x) y=$(field A y)
vptr move $((x - 10)) $((y + 60)) down drag 1279 $((y + 60)) up
sleep 0.5
check "すぐ離せば移らない" "$(cur)" 1

# X11 の側
if [ -n "${DISPLAY:-}" ]; then
    xterm +sb -T xt -e sleep 60 &
    until_is 8 1 field xt active
    check "_NET_NUMBER_OF_DESKTOPS" "$(xprop -root _NET_NUMBER_OF_DESKTOPS | awk '{print $NF}')" 3
    check "_NET_CURRENT_DESKTOP" "$(xprop -root _NET_CURRENT_DESKTOP | awk '{print $NF}')" 1
    check "_NET_WM_DESKTOP" "$(xprop -name xt _NET_WM_DESKTOP | awk '{print $NF}')" 1
    xdotool set_desktop 0
    until_is 3 0 cur
    check "xdotool でデスクトップを移る" "$(cur)" 0
    xdotool set_desktop_for_window "$(xwininfo -name xt | awk '/Window id:/{print $4}')" 2
    sleep 0.2
    check "xdotool で窓を送る" "$(state | grep -c '^away desktop=2 .*title=xt$')" 1
fi

# 動的デスクトップ: 使っている分 + 空き 1
printf 'dynamic_desktops on\n' >"$OUT/wm2rc"
kill -HUP "$WM2TJ_PID"; sleep 0.3
n=$(state | grep -E '^(view|away) ' | sed 's/.*desktop=\([0-9]*\).*/\1/' | sort -u | wc -l)
check "動的: 窓のある数 + 1" "$(line desktops count)" $((n + 1))
finish
