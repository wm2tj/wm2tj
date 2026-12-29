#!/bin/bash
# バー (wm2tj-bar-wl) の試験 (画面なし): 仮想デスクトップ・窓の一覧・トレイ・消灯・複数モニタ。
#   tests/bar.sh [OUTDIR]          bar/ で make してから。python3-gi・grim・wlr-randr が要る。
here=$(cd "$(dirname "$0")" && pwd)

if [ -z "${WM2TJ_PID:-}" ]; then
    out=${1:-$(mktemp -d)}
    mkdir -p "$out/xdg/wm2tj-bar"
    printf 'desktops 3\noutput HEADLESS-1 pos 0,0\noutput HEADLESS-2 pos 1280,0\n' >"$out/wm2rc"
    printf 'input_method none\ntray_hide hidden-one\nmonitors HEADLESS-1\ntab_label tj\n' >"$out/xdg/wm2tj-bar/config"
    XDG_CONFIG_HOME=$out/xdg WM2TJ_RC=$out/wm2rc WLR_HEADLESS_OUTPUTS=2 \
        exec "$here/run-headless.sh" "$out" "dbus-run-session -- $0 inner" 2>"$out/session.log"
fi
exec 2>>"$OUT/test-stderr.log"
W=2560
. "$here/lib.sh"
export WM2TJ_BAR_DUMP=$OUT/bar
bstate() {
    kill -0 $bar 2>/dev/null || { echo "NG   バーが落ちた" >&2; echo end; return 1; }
    rm -f "$WM2TJ_BAR_DUMP"; kill -USR1 $bar
    for _ in $(seq 50); do grep -q '^end' "$WM2TJ_BAR_DUMP" 2>/dev/null && break; sleep 0.02; done
    cat "$WM2TJ_BAR_DUMP"
}
hit() { bstate | sed -n "s/^hit kind=$1 arg=[0-9-]* x=\([0-9]*\) .*name=$2\$/\1/p" | head -1; }
hits() { bstate | grep -c "^hit kind=$1 "; }
row() { bstate | sed -n "s/^row .* x=\([0-9]*\) y=\([0-9]*\) label=[✓　 ]*$1\$/\1 \2/p" | head -1; }
# 上に場所を取られている画面の数 = バーの数
bars() { state | awk '/^output .* in_layout=1/ { for (i = 1; i <= NF; i++) { if ($i ~ /^y=/) y = substr($i, 3);
    if ($i ~ /^usable=/) split(substr($i, 8), u, ","); } n += u[2] != y } END { print n + 0 }'; }

vptr move 700 500
"${WM2TJ_BAR:-$here/../bar/wm2tj-bar-wl}" 2>"$OUT/bar.log" & bar=$!
sleep 0.5
until_is 5 3 hits desktop || { echo 'NG   バーが出ない'; tail -3 "$OUT/bar.log"; exit 1; }
check "デスクトップの枠が 3 つ" "$(hits desktop)" 3
foot -T first sh -c 'sleep 90' & until_is 5 1 hits task
check "窓が一覧に出る" "$(hits task)" 1
x=$(bstate | sed -n 's/^hit kind=desktop arg=1 x=\([0-9]*\) .*/\1/p')
vptr move $x 12 click; sleep 0.3
check "枠を押すとそのデスクトップへ" "$(line desktops current)" 1
check "今の枠が光る" "$(bstate | grep -c 'kind=desktop arg=1 .*current=1')" 1
check "よその窓は一覧から消える" "$(hits task)" 0
vptr move 700 500
foot -T second sh -c 'sleep 90' & until_is 5 1 hits task
check "ここの窓だけ出る" "$(hit task second | grep -c .)" 1
"$here/vctl" activate 1; sleep 0.3
check "戻ると一覧も戻る" "$(hit task first | grep -c .)" 1

# トレイ
python3 "$here/sni.py" red >"$OUT/red" & red=$!
python3 "$here/sni.py" named folder >"$OUT/named" & named=$!
python3 "$here/sni.py" hidden-one >"$OUT/hidden" &
until_is 8 2 hits tray
check "トレイのアイコン (隠す指定は出ない)" "$(hits tray)" 2
x=$(hit tray red)
shot bar
check "送られた絵が出る" "$(python3 -c "
import cairo; s=cairo.ImageSurface.create_from_png('$OUT/bar.png'); d=s.get_data(); o=14*s.get_stride()+$x*4
print(int(d[o+2] > 200 and d[o+1] < 60))")" 1
vptr move $x 12 click; sleep 0.4
check "左クリック" "$(grep -c '^Activate' "$OUT/red")" 1
check "前に出すための印も渡る" "$(grep -c '^ProvideXdgActivationToken True' "$OUT/red")" 1
vptr click middle; sleep 0.2
check "中クリック" "$(grep -c '^SecondaryActivate' "$OUT/red")" 1
vptr move $x 12 click right
until_is 3 6 eval "bstate | grep -c '^row menu=0 '" ; sleep 0.2
check "右クリックでメニュー (見えない行は出ない)" "$(bstate | grep -c '^row menu=0 ')" 6
shot tray-menu
check "印の付いた行" "$(bstate | grep -c 'label=✓ Checked$')" 1
vptr move $(row More) click; sleep 0.5
check "開くときに作られる子メニュー" "$(bstate | grep -c '^row menu=1 .*Lazy one$')" 1
vptr move $(row 'Lazy one') click; sleep 0.3
check "子メニューの行を選ぶ" "$(grep -c '^Event 31 clicked' "$OUT/red")" 1
check "メニューが閉じる" "$(bstate | grep -c '^row ')" 0
vptr move $x 12 click right
until_is 3 6 eval "bstate | grep -c '^row menu=0 '"
vptr move $(row 'Leave tray') click
until_is 3 1 hits tray
check "引っ込んだアイコンは消える" "$(hits tray)" 1
kill $named; until_is 3 0 hits tray
check "終わったアプリのアイコンは消える" "$(hits tray)" 0

# 複数モニタ
check "バーは 1 つ" "$(bars)" 1
sed -i 's/^monitors.*/monitors all/' "$OUT/xdg/wm2tj-bar/config"
kill -HUP $bar; until_is 5 2 bars
check "monitors all で全部のモニタに" "$(bars)" 2
wlr-randr --output HEADLESS-1 --off; sleep 0.8
check "切ったモニタの分は消える" "$(bars)" 1
check "本体のバーは生きている" "$(kill -0 $bar && echo alive)" alive
wlr-randr --output HEADLESS-1 --on --pos 0,0; until_is 4 2 bars
check "戻すとまた出る" "$(bars)" 2
kill $bar; sleep 0.6
check "本体が終われば写しも終わる" "$(bars)" 0
finish
