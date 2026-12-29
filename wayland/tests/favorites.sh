#!/bin/bash
# メニューの編集の試験 (画面なし): wm2-menu-gen が作るメニュー、wm2tj-favorites での編集、
# 開いたときの読み直し、submenu_style replace。python3-gi (GTK 3) が要る。
#   tests/favorites.sh [OUTDIR]
# ホームは仮のもの。systemctl は偽物 (本物だと、いまのセッションの wm2-menu-sync.path に任せてしまう)。
here=$(cd "$(dirname "$0")" && pwd)

if [ -z "${WM2TJ_PID:-}" ]; then
    out=${1:-$(mktemp -d)}
    mkdir -p "$out"; out=$(cd "$out" && pwd)
    rm -rf "$out/home" "$out/pfx" "$out/data"
    mkdir -p "$out/home" "$out/data/applications"
    cp -r "$here/../../wm/extras" "$out/extras"     # make が元のフォルダに書かないように
    make -C "$out/extras" install PROGRAMS= PREFIX="$out/pfx" >"$out/install.log" 2>&1 || cat "$out/install.log"
    for c in systemctl pkill; do printf '#!/bin/sh\nexit 1\n' >"$out/pfx/bin/$c"; chmod +x "$out/pfx/bin/$c"; done
    for i in One Two Three; do
        printf '[Desktop Entry]\nType=Application\nName=Test %s\nExec=foot -T run%s %%U\nCategories=Utility;\n' \
            $i $i >"$out/data/applications/test-$i.desktop"
    done
    unset WM2TJ_RC XDG_CONFIG_HOME XDG_DATA_HOME LANGUAGE TERMINAL
    export HOME=$out/home LC_ALL=C.UTF-8 XDG_DATA_DIRS=$out/data:/usr/share PATH=$out/pfx/bin:$PATH
    export NO_AT_BRIDGE=1 GDK_BACKEND=wayland
    exec "$here/run-headless.sh" "$out" "$0 inner" 2>"$out/session.log"
fi
exec 2>>"$OUT/test-stderr.log"
. "$here/lib.sh"
rc=$HOME/.wm2rc fav=$HOME/.config/wm2tj/favorites
drive() { timeout 30 python3 "$here/favorites-drive.py" "$OUT/pfx/bin/wm2tj-favorites" "$@"; }
open_menu() { vptr move 1150 60 click right; }   # 開いた窓 (左上から並ぶ) の外
close_menu() { vkey key Escape; }
# rows LEVEL: その階層の行を "種類:名前" で並べる
rows() { state | sed -n "s/^row level=$1 .* kind=\([a-z]*\) label=\(.*\)\$/\1:\2/p" | paste -sd,; }
# 先頭から分類のフォルダの前まで = 端末とお気に入り
favs() { open_menu; rows 0 | sed 's/^search:,//; s/,submenu:▶ Accessories.*//'; close_menu; }

# 起動したときには ~/.wm2rc が無い。後から作っても、次に開いたメニューに出る
open_menu; check "はじめは端末だけ" "$(rows 0)" "search:,new:Terminal"; close_menu
wm2-menu-gen >/dev/null
check "作ったメニューを次に開いたときに読む" "$(favs)" "new:Terminal"
open_menu
r=$(rows 0)
check "末尾に再読込・ログアウト・電源" "$(echo "$r" | grep -c 'leaf:Reload wm2tj settings,.*leaf:Log Out,leaf:Suspend,leaf:Restart,leaf:Shut Down$')" 1
check "分類のフォルダ" "$(echo "$r" | grep -c 'submenu:▶ Accessories')" 1
check "wm2tj は分類の下" "$(echo "$r" | grep -c 'submenu:▶ [^,]*,submenu:▶ wm2tj,leaf:Reload')" 1
close_menu
check "ログアウトは確認してから" "$(grep -c '^menu "Log Out" .*session-logout --ask --logout$' "$rc")" 1

# メニューから編集画面を開く
open_menu
vptr move $(rowpos "▶ wm2tj") click left; sleep 0.3
vptr move $(rowpos "Edit Favourites…") click left
until_is 10 1 count
check "メニューから編集画面が開く" "$(state | grep -c '^view .* title=Edit Favourites')" 1
shot 01-editor
vkey key Escape
until_is 5 0 count
check "Esc で閉じる" "$(count)" 0

# 追加・並べ替え・コマンド・取り消し・削除
check "適用するまでは書かない" "$(drive add=test-One.desktop dirty list)" "dirty True
list Terminal,Test One"
check "ファイルはまだ無い" "$([ -e "$fav" ] && echo ある)" ""
drive add=test-One.desktop add=test-Two.desktop apply >>"$OUT/drive.log"
check "追加がメニューに出る (再起動なし)" "$(favs)" "new:Terminal,leaf:Test One,leaf:Test Two"
drive down=1 apply >>"$OUT/drive.log"
check "並べ替え" "$(favs)" "new:Terminal,leaf:Test Two,leaf:Test One"
drive "command=My notes=foot -T \"my notes\"" apply >>"$OUT/drive.log"
check "コマンドを追加" "$(favs)" "new:Terminal,leaf:Test Two,leaf:Test One,leaf:My notes"
check "元に戻す" "$(drive remove=1 revert dirty)" "dirty False"
drive remove=1 apply >>"$OUT/drive.log"
check "削除" "$(favs)" "new:Terminal,leaf:Test One,leaf:My notes"
drive remove=0 apply >>"$OUT/drive.log"
check "端末の項目を消せる" "$(favs)" "leaf:Test One,leaf:My notes"
drive add=terminal apply >>"$OUT/drive.log"
check "端末の項目を戻せる" "$(favs)" "new:Terminal,leaf:Test One,leaf:My notes"
check "押せないボタンは無かった" "$(cat "$OUT/drive.log")" ""

open_menu; vptr move $(rowpos "My notes") click left
until_is 5 1 field "my notes" active
check "引用符つきのコマンドが動く" "$(field "my notes" active)" 1

# 手書きのフォルダ: 目印の間に書けばお気に入りの下に出て、作り直しても残る
sed -i '/^submenu "Accessories" {/i # --- your own entries, kept by wm2-menu-gen ---\nsubmenu "Mine" {\n    menu "In mine" true\n}\n# --- end of your own entries ---' "$rc"
drive add=test-Two.desktop apply >>"$OUT/drive.log"
check "手書きのフォルダはお気に入りの下に残る" "$(favs)" "new:Terminal,leaf:Test One,leaf:My notes,leaf:Test Two,submenu:▶ Mine"

# new_window のプログラムが無ければほかの端末を探す
sed -i '1i new_window no-such-terminal --x' "$rc"
open_menu; vptr move $(rowpos Terminal) click left
until_is 5 2 count
check "端末が無ければ別の端末" "$(count)" 2

# フォルダを横でなくその場で開く
sed -i '1i submenu_style replace' "$rc"
open_menu
check "replace: 検索欄なし" "$(rows 0 | cut -d, -f1)" "new:Terminal"
vptr move $(rowpos "▶ wm2tj"); sleep 0.4
check "replace: 乗せただけでは開かない" "$(rows 0 | cut -d, -f1)" "new:Terminal"
vptr click left
check "replace: 押すと入れ替わる" "$(rows 0 | cut -d, -f1-2)" "back:<- wm2tj,leaf:Settings…"
check "replace: 横には開かない" "$(rows 1)" ""
shot 02-replace
vptr move $(rowpos "<- wm2tj") click left
check "replace: 戻る" "$(rows 0 | cut -d, -f1)" "new:Terminal"
for _ in 1 2 3 4 5; do vkey key Down; done     # 端末・お気に入り 3・Mine
vkey key Return
check "replace: キーでも入れる" "$(rows 0 | cut -d, -f1)" "back:<- Mine"
vkey key Left
check "replace: ← で戻る" "$(rows 0 | cut -d, -f1)" "new:Terminal"
close_menu
finish
