#!/bin/bash
# X11 のプログラム (Xwayland) の試験 (画面なし)。
#   tests/x11.sh [OUTDIR]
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

# +sb: 配布版によってはスクロールバーが既定で付き、升目の計算がずれる
vptr move 900 650
xterm +sb -T xt-A -e sh -c "read l; echo \"\$l\" > '$OUT/x-typed.txt'; sleep 90" &
sleep 3

check "X11 の窓が開く" "$(field xt-A kind)" x11
check "枠付きで置かれる x" "$(field xt-A x)" 64
check "枠付きで置かれる y" "$(field xt-A y)" 32
check "アクティブ" "$(field xt-A active)" 1
check "X サーバも位置を知っている" "$(xpos xt-A)" "64 32"
check "X の上でもアクティブ" "$(xactive)" "$(xid xt-A)"
shot x11-01-xterm

# Wayland の窓と混ぜる
foot -T B -e sleep 90 &
sleep 1.2
check "あとから開いた Wayland の窓が上" "$(top)" B
check "X の窓はアクティブでなくなる" "$(xactive)" 0x0

# フォーカスはポインタについて行く。キーが X の窓に届く
vptr move 40 174
sleep 0.3
check "タブに乗ると X の窓がアクティブ" "$(field xt-A active)" 1
check "X の上でも" "$(xactive)" "$(xid xt-A)"
vkey type 'Hello, X11!' key Return
sleep 0.5
check "キーが X の窓に届く (シフトも)" "$(cat "$OUT/x-typed.txt" 2>/dev/null)" 'Hello, X11!'

# タブのクリックで前へ、ドラッグで移動。X サーバにも伝わる
vptr click
sleep 0.2
check "タブのクリックで上へ" "$(top)" xt-A
vptr down drag 140 224 up
sleep 0.3
check "ドラッグで移動" "$(field xt-A x),$(field xt-A y)" "164,82"
check "X サーバにも移動が伝わる" "$(xpos xt-A)" "164 82"

# 右下の角でリサイズ: xterm は文字の升目 (6x13) 単位
aw=$(field xt-A w) ah=$(field xt-A h)
vptr move $((164 + aw - 3)) $((82 + ah - 3)) down drag $((164 + aw + 61)) $((82 + ah + 41)) up
sleep 0.5
nw=$(field xt-A w) nh=$(field xt-A h)
near "リサイズ 幅" "$nw" $((aw + 64)) 6
near "リサイズ 高さ" "$nh" $((ah + 44)) 13
check "幅は升目の倍数" $(( (nw - 4) % 6 )) 0
check "高さは升目の倍数" $(( (nh - 4) % 13 )) 0
check "X サーバの大きさと合う" "$(xsize xt-A)" "$nw $nh"
shot x11-02-resized

# タブのダブルクリック: 最大化 (升目に丸める) / 元に戻す
vptr move 140 224 click sleep 150 click
sleep 0.6
check "最大化" "$(field xt-A maximized)" 1
check "最大化の位置" "$(field xt-A x),$(field xt-A y)" "40,8"
check "最大化の幅 (升目に丸める)" "$(field xt-A w)" $(( 4 + (W - 41 - 4) / 6 * 6 ))
check "最大化の高さ" "$(field xt-A h)" $(( 4 + (H - 9 - 4) / 13 * 13 ))
check "X の上でも最大化" "$(xprop -name xt-A _NET_WM_STATE | grep -c MAXIMIZED_VERT)" 1
vptr move 16 150 click sleep 150 click
sleep 0.6
check "元に戻る" "$(field xt-A maximized),$(field xt-A x),$(field xt-A y),$(field xt-A w),$(field xt-A h)" "0,164,82,$nw,$nh"
check "X サーバも元の位置" "$(xpos xt-A)" "164 82"

# クライアント領域のクリックで前へ (Wayland ⇔ X11)
bx=$(field B x) by=$(field B y) bw=$(field B w) bh=$(field B h)
vptr move $((bx + bw - 30)) $((by + bh - 20)) click
sleep 0.3
check "Wayland の窓をクリックで上へ" "$(top)" B
# B を右下へどけて、下になった X11 の窓の中をクリック
vptr move $((bx - 24)) $((by + 100)) down drag $((bx - 24 + 520)) $((by + 100 + 300)) up
sleep 0.3
vptr move 300 150 click
sleep 0.3
check "X11 の窓をクリックで上へ" "$(top)" xt-A

# X11 のメニュー (override-redirect): xterm の Ctrl+左ボタンを押している間だけ出る。
# 仮想デバイスは消えるときに押したままのボタン・キーを離すので、押し続ける間は
# vptr / vkey を走らせたままにする
vkey down Control_L sleep 2200 up Control_L &
ctrl=$!
sleep 0.4
vptr down sleep 1400 up &
btn=$!
sleep 0.8
check "X11 のメニューが枠なしで出る" "$(state | grep -c '^unmanaged .* override=1')" 1
check "メニューは窓の一覧に入らない" "$(count)" 2
check "メニューは X の窓の中 (ポインタの近く)" "$(state | awk '/^unmanaged /{split($2,a,"=");split($3,b,"="); print (a[2] > 164 && a[2] < 420 && b[2] > 82 && b[2] < 260) ? "yes" : "no:" a[2] "," b[2]}')" yes
shot x11-03-menu
wait $btn $ctrl
sleep 0.4
check "離すとメニューが消える" "$(state | grep -c '^unmanaged ')" 0
check "ボタンの押下数が残らない" "$(buttons)" 0

# アプリが自分で窓を動かす (XMoveWindow): 聞き入れる。枠が画面の外へ出る要求は抑える
xdotool search --name '^xt-A$' windowmove 500 300
sleep 0.4
check "アプリからの移動を聞き入れる" "$(field xt-A x),$(field xt-A y)" "500,300"
check "X サーバから見ても" "$(xpos xt-A)" "500 300"
xdotool search --name '^xt-A$' windowmove 5 -40
sleep 0.4
check "枠が画面の外へ出る移動は抑える" "$(field xt-A x),$(field xt-A y)" "40,8"
check "抑えた結果が X サーバに伝わる" "$(xpos xt-A)" "40 8"
xdotool search --name '^xt-A$' windowmove 164 82
sleep 0.4

# 全画面で開く X11 の窓: 枠なしで画面いっぱい、閉じると元の並びに戻る
xterm +sb -T xt-F -fullscreen -e sleep 90 &
full=$!
sleep 1.5
check "全画面の X11 の窓" "$(field xt-F fullscreen),$(field xt-F x),$(field xt-F y),$(field xt-F w),$(field xt-F h)" "1,0,0,$W,$H"
check "X の上でも全画面" "$(xprop -name xt-F _NET_WM_STATE | grep -c FULLSCREEN)" 1
shot x11-05-fullscreen
kill $full
sleep 0.6
check "全画面の窓を閉じる" "$(state | grep -c ' title=xt-F$')" 0

# 位置を指定して開く: 枠の左上がその位置
xterm +sb -T xt-G -geometry 40x10+300+200 -e sleep 90 &
sleep 1.5
check "-geometry の位置 (枠の角)" "$(field xt-G x),$(field xt-G y)" "340,208"
check "X サーバから見ても" "$(xpos xt-G)" "340 208"

# 中クリックで隠す → メニューから戻す。戻したあともキーが届く
n=$(count)
vptr move $((340 - 24)) $((208 + 60)) click middle
sleep 0.3
check "X11 の窓を隠す" "$(count)" $((n - 1))
vptr move 1200 150 click right
sleep 0.3
vptr move $(state | sed -n 's/^row level=0 n=[0-9]* cx=\([0-9-]*\) cy=\([0-9-]*\) kind=hidden label=xt-G$/\1 \2/p') sleep 100 click
sleep 0.4
check "メニューから戻す" "$(count)" "$n"
check "戻した窓が上" "$(top)" xt-G

# 閉じるボタン (WM_DELETE_WINDOW)
gx=$(field xt-G x) gy=$(field xt-G y)
vptr move $((gx - 24)) $((gy + 60)) sleep 100 move $((gx - 24)) $((gy + 8)) sleep 100 click
sleep 0.8
check "閉じるボタンで X11 の窓が閉じる" "$(state | grep -c ' title=xt-G$')" 0

finish
