#!/bin/bash
# 明るさの自動調整の試験 (画面なし)。本物のセンサーとバックライトには触れない (偽のファイルを使う)。
#   tests/light.sh [OUTDIR]
here=$(cd "$(dirname "$0")" && pwd)
if [ -z "${WM2TJ_PID:-}" ]; then
    out=${1:-$(mktemp -d)}
    mkdir -p "$out/xdg/wm2tj-bar" "$out/bin" "$out/bl/fake" "$out/cache"
    printf 'auto_brightness yes\nlight_sensor %s\ntray no\ninput_method none\n' "$out/lux" >"$out/xdg/wm2tj-bar/config"
    echo raw >"$out/bl/fake/type"; echo 420 >"$out/bl/fake/max_brightness"; echo 400 >"$out/bl/fake/brightness"
    echo 400 >"$out/lux"
    # busctl の代わり: 最後の引数 (明るさ) を偽のバックライトに書く
    printf '#!/bin/sh\nfor v in "$@"; do :; done\necho "$v" >"%s"\n' "$out/bl/fake/brightness" >"$out/bin/busctl"
    chmod +x "$out/bin/busctl"
    PATH=$out/bin:$PATH XDG_CONFIG_HOME=$out/xdg XDG_CACHE_HOME=$out/cache WM2TJ_BACKLIGHTS=$out/bl \
        WM2TJ_RC=/dev/null exec "$here/run-headless.sh" "$out" "$0 inner" 2>"$out/session.log"
fi
exec 2>>"$OUT/test-stderr.log"
. "$here/lib.sh"
pct() { echo $(( $(cat "$OUT/bl/fake/brightness") * 100 / 420 )); }
"${WM2TJ_BAR:-$here/../bar/wm2tj-bar-wl}" 2>"$OUT/bar.log" & bar=$!
sleep 11
near "明るい部屋 (400 lux)" "$(pct)" 68 7
echo 5 >"$OUT/lux"; sleep 19
near "暗くすると下がる (5 lux)" "$(pct)" 25 7
echo 210 >"$OUT/bl/fake/brightness"; sleep 4
check "手で変えたらそのまま" "$(pct)" 50
check "好みを覚える" "$([ "$(cat "$OUT/cache/wm2tj-bar/brightness-taste")" -gt 180 ] && echo yes)" yes
echo 100 >"$OUT/lux"; sleep 14
near "そのあとの調整にも好みが乗る" "$(pct)" 78 8
kill $bar
finish
