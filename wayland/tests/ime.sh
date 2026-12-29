#!/bin/bash
# 日本語入力の試験 (画面なし)。fcitx5 + mozc・foot・wtype が要る。
#   tests/ime.sh [OUTDIR]
# いま使っているセッションの fcitx5 には触れない: 別の D-Bus (dbus-run-session) で
# 起動し、設定は ~/.config/fcitx5 の写しを使う。入力の入 / 切は fcitx5-remote で行う
# (起動直後にどちらになっているかは設定しだいなので、切り替えキーには頼らない)。
here=$(cd "$(dirname "$0")" && pwd)

if [ -z "${WM2TJ_PID:-}" ]; then
    out=${1:-$(mktemp -d)}
    mkdir -p "$out/xdg"
    cp -r ~/.config/fcitx5 "$out/xdg/" 2>/dev/null
    pgrep -x mozc_server | sort >"$out/mozc-before"
    XDG_CONFIG_HOME=$out/xdg WM2TJ_RC=/dev/null \
        "$here/run-headless.sh" "$out" "dbus-run-session -- $0 inner" 2>"$out/session.log"
    rc=$?
    # この試験が起こした mozc_server だけ止める
    pgrep -x mozc_server | sort | comm -13 "$out/mozc-before" - | xargs -r kill
    exit $rc
fi

fails=0
state() {
    rm -f "$WM2TJ_DUMP"
    kill -USR1 "$WM2TJ_PID"
    for _ in $(seq 50); do [ -f "$WM2TJ_DUMP" ] && break; sleep 0.02; done
    cat "$WM2TJ_DUMP"
}
ime() { state | sed -n 's/^ime //p' | tr ' ' '\n' | sed -n "s/^$1=//p"; }
check() {
    if [ "$2" = "$3" ]; then echo "ok   $1"
    else echo "NG   $1: $2 (期待 $3)"; fails=$((fails + 1)); fi
}
wait_for() {  # KEY VALUE 秒
    for _ in $(seq $(( $3 * 5 ))); do [ "$(ime "$1")" = "$2" ] && return 0; sleep 0.2; done
    return 1
}

"$here/vptr" 1280 720 move 900 650
fcitx5 -D >"$OUT/fcitx5.log" 2>&1 &
wait_for input_method 1 20
check "fcitx5 が入力メソッドとしてつながる" "$(ime input_method)" 1

foot -T ime-test -e sh -c "cat > '$OUT/typed.txt'" 2>"$OUT/foot.log" &
sleep 1.5
"$here/vptr" 1280 720 move 300 300
wait_for active 1 5
check "端末が文字入力を求める" "$(ime active)" 1

check "入力中は fcitx5 がキーボードを預かる" "$(ime grab)" 1

# 直接入力: キーは fcitx5 を通って端末に届く
fcitx5-remote -c
sleep 0.4
wtype abc
sleep 0.4
wtype -k Return
sleep 0.3

# 日本語入力: にほんご → 変換 → 確定
fcitx5-remote -o
sleep 0.6
wtype nihongo
sleep 1.5
check "変換中の候補窓が出る" "$(ime popups)" 1
grim "$OUT/ime-preedit.png"
wtype -k space
sleep 1.2
grim "$OUT/ime-convert.png"
wtype -k Return
sleep 0.6
fcitx5-remote -c
sleep 0.4
wtype -k Return
sleep 0.3
wtype -M ctrl d -m ctrl
sleep 0.6

check "直接入力" "$(sed -n 1p "$OUT/typed.txt")" abc
check "かな漢字変換" "$(sed -n 2p "$OUT/typed.txt")" 日本語

pkill -x -n fcitx5
echo "失敗 $fails"
exit $fails
