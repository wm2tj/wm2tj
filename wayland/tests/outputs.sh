#!/bin/bash
# 複数モニタの試験 (画面なし): 並び・抜き差し・倍率・消灯。
#   tests/outputs.sh [OUTDIR]
here=$(cd "$(dirname "$0")" && pwd)

if [ -z "${WM2TJ_PID:-}" ]; then
    out=${1:-$(mktemp -d)}
    mkdir -p "$out"
    printf 'output HEADLESS-1 pos 0,0\noutput HEADLESS-2 pos 1280,0\n' >"$out/wm2rc"
    WM2TJ_RC=$out/wm2rc WLR_HEADLESS_OUTPUTS=2 exec "$here/run-headless.sh" "$out" "$0 inner" 2>"$out/session.log"
fi
exec 2>>"$OUT/test-stderr.log"
W=2560
. "$here/lib.sh"
o() { state | grep "^output name=$1 " | tr ' ' '\n' | sed -n "s/^$2=//p"; }
geo() { echo "$(o $1 x),$(o $1 y) $(o $1 w)x$(o $1 h)"; }

check "2 台が横に並ぶ" "$(geo HEADLESS-1) / $(geo HEADLESS-2)" "0,0 1280x720 / 1280,0 1280x720"
vptr move 1900 600
foot -T R sh -c 'sleep 90' &
until_is 5 1 field R active
check "ポインタのある側に窓が出る" "$([ "$(field R x)" -ge 1280 ] && echo right)" right

wlr-randr --output HEADLESS-2 --pos 0,720
check "縦に並べ替え" "$(geo HEADLESS-2)" "0,720 1280x720"
wlr-randr --output HEADLESS-2 --pos 1280,0
check "横に戻す" "$(geo HEADLESS-2)" "1280,0 1280x720"

wlr-randr --output HEADLESS-2 --off
sleep 0.2
check "切る" "$(o HEADLESS-2 in_layout)" 0
check "窓は残った画面へ来る" "$([ "$(field R x)" -lt 1280 ] && echo here)" here
check "はみ出さずに収まる" "$([ $(($(field R x) + $(field R w))) -le 1280 ] && echo in)" in
wlr-randr --output HEADLESS-1 --off
check "最後の 1 台は切れない" "$(o HEADLESS-1 on)" 1
wlr-randr --output HEADLESS-2 --on
sleep 0.2
check "入れると隣に並ぶ (重ならない)" "$(geo HEADLESS-2)" "1280,0 1280x720"

# 倍率: 論理の大きさが半分、絵は等倍と同じ細かさ
wlr-randr --output HEADLESS-1 --scale 2
sleep 0.4
check "倍率 2 で論理の大きさは半分" "$(o HEADLESS-1 w)x$(o HEADLESS-1 h)" 640x360
wlr-randr --output HEADLESS-1 --scale 1.5
sleep 0.2
check "倍率 1.5" "$(o HEADLESS-1 w)x$(o HEADLESS-1 h)" 853x480
wlr-randr --output HEADLESS-1 --scale 1
wlr-randr --output HEADLESS-1 --custom-mode 1600x900
sleep 0.2
check "解像度を変える" "$(o HEADLESS-1 w)x$(o HEADLESS-1 h)" 1600x900
wlr-randr --output HEADLESS-1 --custom-mode 1280x720

# ~/.wm2rc の output 行と SIGHUP
printf 'output HEADLESS-1 scale 2\n' >"$OUT/wm2rc"
if [ -n "${WM2TJ_RC:-}" ]; then
    kill -HUP "$WM2TJ_PID"; sleep 0.4
    check "設定の output 行" "$(o HEADLESS-1 scale)" 2
    shot scaled
    : >"$OUT/wm2rc"; kill -HUP "$WM2TJ_PID"; sleep 0.3
fi

# 消灯: 並びはそのまま、触ると点く
"$here/vctl" power off; sleep 0.2
check "消灯" "$(o HEADLESS-1 on) $(o HEADLESS-2 on)" "0 0"
check "消しても窓の置き場は残る" "$(o HEADLESS-1 in_layout)" 1
sleep 1; vptr move 300 300; sleep 0.2      # 消した直後の 1 秒は触っても点かない
check "触ると点く" "$(o HEADLESS-1 on) $(o HEADLESS-2 on)" "1 1"

# アイドル
"$here/vctl" idle 300 1.5 >"$OUT/idle.txt" &
p=$!; sleep 0.8; vptr move 320 320; wait $p
check "アイドルの知らせ" "$(head -2 "$OUT/idle.txt" | tr '\n' ' ')" "idled resumed "
finish
