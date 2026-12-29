#!/bin/bash
# 試験を並行で走らせる: tests/all.sh basic x11 ...  (それぞれ tests/<名前>.sh)
# 出力は ${OUTDIR:-一時ディレクトリ}/<名前>/ と <名前>.txt。失敗が 1 つでもあれば 1 で終わる。
here=$(cd "$(dirname "$0")" && pwd)
dir=${OUTDIR:-$(mktemp -d)}
bad=0
for t in "$@"; do
    { rm -rf "${dir:?}/$t"; mkdir -p "$dir/$t"
      timeout 170 "$here/$t.sh" "$dir/$t" >"$dir/$t.txt" 2>&1; echo "終了 $?" >>"$dir/$t.txt"; } &
done
wait
for t in "$@"; do
    printf '%-10s ok %3d  ' "$t" "$(grep -c '^ok' "$dir/$t.txt")"
    if tail -1 "$dir/$t.txt" | grep -qx '終了 0'; then echo
    else bad=1; echo "失敗あり ($dir/$t)"; grep -v '^ok' "$dir/$t.txt" | sed 's/^/    /' | head -40; fi
done
exit $bad
