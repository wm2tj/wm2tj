#!/bin/bash
# wm2tj-wl の基本操作の試験 (画面なし)。foot・grim と make の TEST_TOOLS が要る。
#   tests/basic.sh [OUTDIR]     失敗の数を終了コードで返す
# 既定の設定 (タブ 32・枠 7) で動かすので、クライアント領域は枠の左上から
# (40, 8) の位置になる。
here=$(cd "$(dirname "$0")" && pwd)

if [ -z "${WM2TJ_PID:-}" ]; then
    out=${1:-$(mktemp -d)}
    rc=$out/wm2rc
    mkdir -p "$out"
    cat >"$rc" <<'RC'
new_window foot -T spawned
menu "Editor テキスト" foot -T fromleaf
submenu "Tools" {
    menu "Inner" foot -T inner
    submenu "Deep" {
        menu "Deepest" foot -T deepest
    }
}
RC
    WM2TJ_RC=$rc exec "$here/run-headless.sh" "$out" "$0 inner"
fi

W=1280 H=720
fails=0
vptr() { "$here/vptr" $W $H "$@"; }

state() {
    rm -f "$WM2TJ_DUMP"
    kill -USR1 "$WM2TJ_PID"
    for _ in $(seq 50); do [ -f "$WM2TJ_DUMP" ] && break; sleep 0.02; done
    cat "$WM2TJ_DUMP"
}
# field TITLE KEY: その題名の窓の値
field() { state | grep " title=$1\$" | head -1 | tr ' ' '\n' | sed -n "s/^$2=//p"; }
top() { state | sed -n 's/^view .* title=//p' | head -1; }
count() { state | grep -c '^view '; }

check() {  # 説明 実際 期待
    if [ "$2" = "$3" ]; then echo "ok   $1"
    else echo "NG   $1: $2 (期待 $3)"; fails=$((fails + 1)); fi
}
near() {   # 説明 実際 期待 許す差
    local d=$(( $2 - $3 )); [ $d -lt 0 ] && d=$(( -d ))
    if [ $d -le "$4" ]; then echo "ok   $1"
    else echo "NG   $1: $2 (期待 $3±$4)"; fails=$((fails + 1)); fi
}
shot() { grim "$OUT/$1.png"; }
# rowpos LEVEL LABEL: メニューのその行の中心 "X Y"
rowpos() {
    state | grep "^row level=$1 .* label=$2\$" | head -1 |
        sed -n 's/^row level=[0-9]* n=[0-9]* cx=\([0-9-]*\) cy=\([0-9-]*\) .*/\1 \2/p'
}
menus() { state | grep -c '^menu level='; }

vptr move 900 600
foot -T A -e sh -c 'sleep 60' 2>/dev/null &
sleep 1
foot -T B -e sh -c 'sleep 4; printf "\033]0;B2\007"; sleep 60' 2>/dev/null &
sleep 1.5

check "窓が 2 つ" "$(count)" 2
check "A の位置 x" "$(field A x)" 64
check "A の位置 y" "$(field A y)" 32
check "B の位置 x" "$(field B x)" 96
check "後から開いた B が上" "$(top)" B
check "B がアクティブ" "$(field B active)" 1
shot 01-two-windows

# フォーカスはポインタについて行く (上げはしない)
vptr move 40 174
sleep 0.2
check "A のタブに乗ると A がアクティブ" "$(field A active)" 1
check "乗っただけでは上がらない" "$(top)" B

# タブをクリック: 上げる
vptr click
sleep 0.2
check "タブのクリックで A が上" "$(top)" A

# タブをドラッグ: 移動
vptr down drag 140 224 up
sleep 0.2
check "ドラッグで移動 x" "$(field A x)" 164
check "ドラッグで移動 y" "$(field A y)" 82
shot 02-moved

# 題名が変わるとタブも変わる
sleep 2.5
check "題名の変更" "$(field B2 x)" 96

# タブのダブルクリック: 最大化 / 元に戻す
aw=$(field A w) ah=$(field A h)
vptr move 140 224 click sleep 150 click
sleep 0.4
check "ダブルクリックで最大化" "$(field A maximized)" 1
check "最大化 x" "$(field A x)" 40
check "最大化 y" "$(field A y)" 8
check "最大化 w" "$(field A w)" $((W - 40 - 1))
check "最大化 h" "$(field A h)" $((H - 8 - 1))
shot 03-maximized
vptr move 16 150 click sleep 150 click
sleep 0.4
check "もう一度で元に戻る" "$(field A maximized)" 0
check "戻った x" "$(field A x)" 164
check "戻った y" "$(field A y)" 82
check "戻った w" "$(field A w)" "$aw"
check "戻った h" "$(field A h)" "$ah"

# 右下の角: リサイズ
ax=$(field A x) ay=$(field A y)
vptr move $((ax + aw - 3)) $((ay + ah - 3)) down drag $((ax + aw + 77)) $((ay + ah + 57)) up
sleep 0.4
near "角のドラッグで幅" "$(field A w)" $((aw + 80)) 12
near "角のドラッグで高さ" "$(field A h)" $((ah + 60)) 24
check "リサイズで左上は動かない" "$(field A x),$(field A y)" "$ax,$ay"
shot 04-resized

# クライアント領域のクリック: 上げてアクティブに
vptr move 110 500 click
sleep 0.2
check "B の中のクリックで B が上" "$(top)" B2
check "B がアクティブ" "$(field B2 active)" 1

# 背景の左クリック: 次の窓を前へ
vptr move 1200 700 click
sleep 0.2
check "背景の左クリックで A が上" "$(top)" A

# 背景の右クリック: メニュー。端末の行で端末が開く
vptr click right
sleep 0.3
check "背景の右クリックでメニュー" "$(menus)" 1
shot 05-menu
vptr move $(rowpos 0 Terminal) sleep 100 click
sleep 1.2
check "メニューの端末の行で窓が開く" "$(count)" 3
check "選ぶとメニューは閉じる" "$(menus)" 0

# フォルダ: 乗せると横に開く。その中のフォルダも
vptr move 1000 300 click right
sleep 0.3
vptr move $(rowpos 0 'Tools  >') sleep 400
check "フォルダに乗せると開く" "$(menus)" 2
vptr move $(rowpos 1 'Deep  >') sleep 400
check "フォルダの中のフォルダ" "$(menus)" 3
shot 06-submenu
vptr move $(rowpos 2 Deepest) sleep 100 click
sleep 1.2
check "3 段目の項目を起動" "$(field deepest w | grep -c .)" 1

# メニューの外のクリック・Esc で閉じる
vptr move 1000 300 click right sleep 200 move 300 690 click
sleep 0.2
check "外のクリックで閉じる" "$(menus)" 0
check "閉じるだけで何も起動しない" "$(count)" 4
vptr move 1000 300 click right
sleep 0.2
wtype -k Escape
sleep 0.2
check "Esc で閉じる" "$(menus)" 0

# 検索: かなの項目をローマ字で探して Enter
vptr move 1000 300 click right
sleep 0.2
wtype tekisuto
sleep 0.3
check "検索で絞り込む (検索行 + 1 件)" "$(state | grep -c '^row level=0 ')" 2
shot 07-search
wtype -k Return
sleep 1.2
check "Enter で先頭の候補を起動" "$(field fromleaf w | grep -c .)" 1

# キー: 下で選んで右でフォルダへ、左で戻る
vptr move 1000 300 click right
sleep 0.2
wtype -k Down -k Down -k Down -k Right
sleep 0.2
check "右キーでフォルダを開く" "$(menus)" 2
wtype -k Left
sleep 0.2
check "左キーでフォルダを閉じる" "$(menus)" 1
wtype -k Escape
sleep 0.2

# タブの中クリック: 隠す。メニューから戻す
sx=$(field spawned x) sy=$(field spawned y)
n=$(count)
vptr move $((sx - 24)) $((sy + 120)) click middle
sleep 0.3
check "タブの中クリックで隠れる" "$(count)" $((n - 1))
check "隠した窓の一覧に入る" "$(state | grep -c '^hidden .* title=spawned$')" 1
vptr move 1000 300 click right
sleep 0.3
vptr move $(rowpos 0 spawned) sleep 100 click
sleep 0.4
check "メニューから戻す" "$(count)" "$n"
check "戻した窓が一番上" "$(top)" spawned

# 閉じるボタン
sx=$(field spawned x) sy=$(field spawned y)
n=$(count)
# アクティブでない窓のボタンの位置は穴 (後ろが見える) なので、タブを通って行く
vptr move $((sx - 24)) $((sy + 120)) sleep 100 move $((sx - 40 + 16)) $((sy - 8 + 16))
sleep 0.2
vptr click
sleep 0.6
check "ボタンのクリックで閉じる" "$(count)" $((n - 1))
check "閉じたのはその窓" "$(state | grep -c ' title=spawned$')" 0

# layer-shell: 上に 28px を取るバー。窓はその下に入らず、最大化はバーを避ける
"$here/vbar" top top 28 28 >/dev/null &
bar=$!
sleep 0.5
# 一番上の窓で試す (ほかの窓に隠れていない)
t=$(top)
ax=$(field "$t" x) ay=$(field "$t" y)
vptr move $((ax - 24)) $((ay + 142)) down drag $((ax - 24)) 20 up
sleep 0.2
check "バーの下には入らない" "$(field "$t" y)" $((28 + 8))
check "横には動いていない" "$(field "$t" x)" "$ax"
vptr move $((ax - 24)) 178 click sleep 150 click
sleep 0.4
check "最大化はバーの下から y" "$(field "$t" y)" $((28 + 8))
check "最大化はバーの下から h" "$(field "$t" h)" $((H - 28 - 8 - 1))
shot 08-bar
kill $bar
sleep 0.5
check "バーが消えると最大化が広がる y" "$(field "$t" y)" 8
check "バーが消えると最大化が広がる h" "$(field "$t" h)" $((H - 8 - 1))

echo "失敗 $fails"
exit $fails
