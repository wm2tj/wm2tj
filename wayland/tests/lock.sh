#!/bin/bash
# 画面ロックの試験 (画面なし、swaylock が要る): 掛かる・漏れない・ロッカーが死んでも開かない・解ける。
#   tests/lock.sh [OUTDIR]
here=$(cd "$(dirname "$0")" && pwd)

if [ -z "${WM2TJ_PID:-}" ]; then
    out=${1:-$(mktemp -d)}
    mkdir -p "$out"
    printf "lock_command exec swaylock -c 003300\ndesktops 2\n" >"$out/wm2rc"
    WM2TJ_RC=$out/wm2rc exec "$here/run-headless.sh" "$out" "$0 inner" 2>"$out/session.log"
fi
exec 2>>"$OUT/test-stderr.log"
. "$here/lib.sh"
s() { line session "$1"; }
# この試験の wm2tj-wl の下の swaylock だけ (本番の画面のものには触れない)
locker() { pgrep -P "$WM2TJ_PID" -x swaylock || for p in $(pgrep -x swaylock); do
    grep -zq "^WAYLAND_DISPLAY=$WAYLAND_DISPLAY\$" /proc/$p/environ && echo $p; done; }

vptr move 640 400
foot -T under sh -c "cat >'$OUT/typed'" &
until_is 5 1 field under active
vkey type before key Return
sleep 0.2
check "ロック前の字は届く" "$(cat "$OUT/typed")" before

vkey down Super_L key l up Super_L
until_is 5 1 s keys_on_lock
check "Super+L で掛かる" "$(s locked) $(s locker) $(s surfaces)" "1 1 1"
check "キーはロック画面へ" "$(s keys_on_lock)" 1
shot locked
c=$(convert "$OUT/locked.png" -format '%[pixel:p{20,20}]' info: 2>/dev/null || python3 -c "
import cairo; s=cairo.ImageSurface.create_from_png('$OUT/locked.png'); d=s.get_data(); o=20*s.get_stride()+80; print(d[o+2],d[o+1],d[o])")
check "ロック画面だけが写る" "$(echo "$c" | tr -dc '0-9 ,' | tr ',' ' ' | awk '{print $1+0, $2+0, $3+0}')" "0 51 0"

vkey type secret
vkey down Control_L down Alt_L key Right up Alt_L up Control_L
vkey down Alt_L key Tab up Alt_L
vptr move 640 400 click click right
sleep 0.2
check "字は下の窓に漏れない" "$(cat "$OUT/typed")" before
check "デスクトップは動かない" "$(line desktops current)" 0
check "メニューは開かない" "$(state | grep -c '^menu ')" 0
check "まだ掛かっている" "$(s locked) $(s keys_on_lock)" "1 1"
vkey key Escape

# ロッカーが落ちる
p=$(locker | head -1)
kill -9 "$p"
until_is 2 0 s locker
check "ロッカーが死んでも開かない" "$(s locked) $(s locker)" "1 0"
vkey type leak key Return
sleep 0.1
check "その間の字も漏れない" "$(cat "$OUT/typed")" before
shot died
until_is 6 1 s keys_on_lock
check "ロック画面が立ち直る" "$(s locked) $(s locker) $(s keys_on_lock)" "1 1 1"

# 解く (swaylock は SIGUSR1 で解錠する)
kill -USR1 "$(locker | head -1)"
until_is 3 0 s locked
check "解ける" "$(s locked)" 0
check "窓にフォーカスが戻る" "$(field under active)" 1
vkey type after key Return
sleep 0.2
check "字がまた届く" "$(cat "$OUT/typed" | tr '\n' ' ')" "before after "
finish
