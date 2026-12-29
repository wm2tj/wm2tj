#!/bin/bash
# 日本語入力の続き (画面なし): メニューの検索・GTK3・GTK4・Qt6・X11 (XIM)。
#   tests/ime-apps.sh [OUTDIR]
# fcitx5 + mozc・wtype・python3-gi・python3-pyqt6 (無ければ Qt は飛ばす)・xterm が要る。
# いま使っている fcitx5 に触れない工夫は ime.sh と同じ。
here=$(cd "$(dirname "$0")" && pwd)

if [ -z "${WM2TJ_PID:-}" ]; then
    out=${1:-$(mktemp -d)}
    mkdir -p "$out/xdg"
    cp -r ~/.config/fcitx5 "$out/xdg/" 2>/dev/null
    pgrep -x mozc_server | sort >"$out/mozc-before"
    printf 'menu "日本語の項目" touch %s/picked\nmenu "other" true\n' "$out" >"$out/wm2rc"
    XDG_CONFIG_HOME=$out/xdg WM2TJ_RC=$out/wm2rc \
        "$here/run-headless.sh" "$out" "dbus-run-session -- $0 inner" 2>"$out/session.log"
    rc=$?
    pgrep -x mozc_server | sort | comm -13 "$out/mozc-before" - | xargs -r kill
    exit $rc
fi
exec 2>>"$OUT/test-stderr.log"
. "$here/lib.sh"
ime() { line ime "$1"; }

vptr move 900 650
fcitx5 -D >"$OUT/fcitx5.log" 2>&1 &
fcitx=$!
until_is 20 1 ime input_method
check "fcitx5 がつながる" "$(ime input_method)" 1

# メニューの検索
vptr move 200 100 click right
until_is 3 1 ime active
check "メニューの検索が文字入力を求める" "$(ime active)" 1
fcitx5-remote -o; sleep 0.6
vkey type nihongo; sleep 1.2
shot menu-preedit
check "候補窓が出る" "$(ime popups)" 1
vkey key space; sleep 0.8; vkey key Return; sleep 0.6
check "変換した字で絞り込む" "$(state | grep -c '^row .*日本語の項目')$(state | grep -c '^row .*label=other')" 10
check "メニューは開いたまま" "$(state | grep -c '^menu ')" 1
vkey key Return; sleep 0.4
check "選ばれる" "$([ -e "$OUT/picked" ] && echo yes)" yes
check "閉じると入力の求めも終わる" "$(ime active)" 0
fcitx5-remote -c

try() {  # 名前 環境 キット
    rm -f "$OUT/typed-$1"
    env $2 python3 "$here/ime-entry.py" "$3" "$OUT/typed-$1" "win-$1" 2>>"$OUT/entry-$1.log" &
    local p=$!
    until_is 10 1 field "win-$1" active
    sleep 0.6
    fcitx5-remote -o; sleep 0.5
    vkey type nihongo; sleep 1; shot "entry-$1"
    vkey key space; sleep 0.6; vkey key Return; sleep 0.4; vkey key Return; sleep 0.4
    check "$1 で日本語" "$(cat "$OUT/typed-$1" 2>/dev/null)" 日本語
    fcitx5-remote -c
    kill $p 2>/dev/null; wait $p 2>/dev/null
}
try gtk4-wayland "GTK_IM_MODULE=wayland GDK_BACKEND=wayland" gtk4
try gtk3-wayland "GTK_IM_MODULE=wayland GDK_BACKEND=wayland" gtk3
try gtk3-fcitx "GTK_IM_MODULE=fcitx GDK_BACKEND=wayland" gtk3
if python3 -c 'import PyQt6.QtWidgets' 2>/dev/null; then
    try qt6-wayland "QT_IM_MODULES=wayland QT_IM_MODULE= QT_QPA_PLATFORM=wayland" qt6
    try qt6-fcitx "QT_IM_MODULE=fcitx QT_IM_MODULES=fcitx QT_QPA_PLATFORM=wayland" qt6
fi
if [ -n "${DISPLAY:-}" ]; then
    try gtk3-x11-xim "GTK_IM_MODULE=xim XMODIFIERS=@im=fcitx GDK_BACKEND=x11" gtk3
    LC_ALL=${LC_ALL:-ja_JP.UTF-8} XMODIFIERS=@im=fcitx xterm +sb -u8 -T xim -e sh -c "cat >'$OUT/typed-xterm'" &
    p=$!
    until_is 8 1 field xim active; sleep 0.6
    fcitx5-remote -o; sleep 0.5
    vkey type nihongo; sleep 1; vkey key space; sleep 0.6; vkey key Return; sleep 0.4
    fcitx5-remote -c; vkey key Return; sleep 0.4
    check "xterm (XIM) で日本語" "$(cat "$OUT/typed-xterm")" 日本語
    kill $p
fi
kill $fcitx
finish
