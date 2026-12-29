#!/bin/sh
# wm2tj-wl を画面なし (headless) で起動し、中でコマンドを走らせる試験用の入れ物。
# 実機の画面・入力には触れない。
#
#   tests/run-headless.sh OUTDIR 'コマンド'
#
# コマンドは wm2tj-wl の中の WAYLAND_DISPLAY で動く。終わったら wm2tj-wl も止める。
# ログは OUTDIR/wm2tj-wl.log。コマンドには OUT (OUTDIR)・WM2TJ_PID・WM2TJ_DUMP
# (kill -USR1 $WM2TJ_PID で窓の一覧が書かれるファイル) が渡る。
# WM2TJ_BIN で別のバイナリ (make asan の wm2tj-wl-asan など) を試せる。
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?OUTDIR}
cmd=${2:?command}
mkdir -p "$out"
log=$out/wm2tj-wl.log

export WLR_BACKENDS=headless
export WLR_RENDERER=${WLR_RENDERER:-pixman}
export WLR_LIBINPUT_NO_DEVICES=1
unset DISPLAY

export WM2TJ_DUMP=$out/state
"${WM2TJ_BIN:-$here/wm2tj-wl}" >"$log" 2>&1 &
pid=$!
trap 'kill $pid 2>/dev/null || true' EXIT

sock=
for _ in $(seq 50); do
    sock=$(sed -n 's/.*WAYLAND_DISPLAY=\([^ ]*\).*/\1/p' "$log" | head -1)
    [ -n "$sock" ] && break
    sleep 0.1
done
[ -n "$sock" ] || { echo "wm2tj-wl が起動しない" >&2; cat "$log" >&2; exit 1; }

export WAYLAND_DISPLAY=$sock
# X11 のプログラムは wm2tj-wl の Xwayland へ (無ければ DISPLAY なしのまま: 実機の画面には出さない)
xdisp=$(sed -n 's/.*WAYLAND_DISPLAY=[^ ]* DISPLAY=\([^ ]*\).*/\1/p' "$log" | head -1)
[ -n "$xdisp" ] && export DISPLAY=$xdisp
export OUT=$out
export WM2TJ_PID=$pid
sh -c "$cmd"
