#!/bin/bash
# wm2tj-wl の見た目 (色) の試験 (画面なし)。foot・grim・python3 が要る。
#   tests/look.sh [OUTDIR]     失敗の数を終了コードで返す
# 設定ごとに起動し直して画面を撮り、決まった場所の色を見る。
# 既定の設定 (タブ 32・枠 7) で最初の窓のクライアント領域は (64, 32)、
# 枠の左上は (24, 24)。タブはそこから右へ 34、下へ 300。
#   (25, 174) タブの左端 (光沢の濃い側)    (27, 314) タブの下の端
#   (61, 200) クライアント領域の左の枠 (frame_background)
here=$(cd "$(dirname "$0")" && pwd)

if [ -n "${WM2TJ_PID:-}" ]; then
    foot -T A -e sh -c 'sleep 30' 2>/dev/null &
    sleep 1.5
    grim -t ppm "$OUT/shot.ppm"
    kill %1 2>/dev/null
    exit 0
fi

out=${1:-$(mktemp -d)}
fails=0

# shoot NAME 設定の行...: その設定で起動して $out/NAME/shot.ppm を撮る
shoot() {
    local name=$1; shift
    mkdir -p "$out/$name"
    printf '%s\n' "$@" >"$out/$name/wm2rc"
    WM2TJ_RC=$out/$name/wm2rc "$here/run-headless.sh" "$out/$name" "$0"
}
# px NAME X Y: その場所の色 "R G B"
px() {
    python3 - "$out/$1/shot.ppm" "$2" "$3" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
x, y = int(sys.argv[2]), int(sys.argv[3])
# P6 <幅> <高さ> <最大値> のあとに空白 1 つ、続けて RGB
head = data.split(None, 4)
w = int(head[1])
body = data[len(data) - w * int(head[2]) * 3:]
print(*body[(y * w + x) * 3:(y * w + x) * 3 + 3])
PY
}
check() {  # 説明 実際 期待
    if [ "$2" = "$3" ]; then echo "ok   $1"
    else echo "NG   $1: $2 (期待 $3)"; fails=$((fails + 1)); fi
}
# chan NAME X Y N: 色の N 番目 (1 = 赤, 2 = 緑, 3 = 青)
chan() { px "$1" "$2" "$3" | cut -d' ' -f"$4"; }
below() {  # 説明 実際 上限
    if [ "$2" -lt "$3" ]; then echo "ok   $1"
    else echo "NG   $1: $2 (期待 < $3)"; fails=$((fails + 1)); fi
}

YELLOW='tab_gloss "#ffcb00"'

# 枠: 既定は黒 (X11 版の beta19 から)、書けばその色
shoot default
check "既定の枠は黒" "$(px default 61 200)" "0 0 0"
shoot frame 'frame_background "#f2f2f2"'
check "frame_background を書けばその色" "$(px frame 61 200)" "242 242 242"

# tab_gloss_shade: 光沢の濃い側 (左・下) の寄せ先
shoot auto "$YELLOW"
below "auto: 左端は紺に寄って暗い (赤)" "$(chan auto 25 174 1)" 160
below "auto: 左端は紺に寄って暗い (緑)" "$(chan auto 25 174 2)" 130
shoot none "$YELLOW" 'tab_gloss_shade none'
check "none: 左端はタブの色のまま" "$(px none 25 174)" "255 203 0"
check "none: 下の端も暗くならない (赤)" "$(chan none 27 314 1)" 255
shoot colour "$YELLOW" 'tab_gloss_shade "#ff0000"'
check "色: 左端はその色に寄る (赤)" "$(chan colour 25 174 1)" 255
below "色: 左端はその色に寄る (緑)" "$(chan colour 25 174 2)" 120
shoot bad "$YELLOW" 'tab_gloss_shade nosuchcolour'
check "読めない色名は auto と同じ" "$(px bad 25 174)" "$(px auto 25 174)"

# 光沢なしのタブには関係しない
shoot flat 'tab_gloss none' 'tab_background "#ffcb00"' 'tab_gloss_shade "#ff0000"'
check "tab_gloss none では効かない" "$(px flat 25 174)" "255 203 0"

echo "失敗 $fails"
exit $fails
