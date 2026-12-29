# 試験の共通部分。各スクリプトの頭で読む (. "$here/lib.sh")。
# 中 (WM2TJ_PID がある) で使う関数と、終わりの finish。
W=${W:-1280} H=${H:-720}
fails=0
vptr() { "$here/vptr" $W $H "$@"; }
vkey() { "$here/vkey" "$@"; }
state() {
    rm -f "$WM2TJ_DUMP"
    kill -USR1 "$WM2TJ_PID"
    for _ in $(seq 100); do [ -f "$WM2TJ_DUMP" ] && break; sleep 0.02; done
    cat "$WM2TJ_DUMP"
}
# field TITLE KEY: いま見えている窓の値
field() { state | grep "^view .* title=$1\$" | head -1 | tr ' ' '\n' | sed -n "s/^$2=//p"; }
# line WORD KEY: その語で始まる行の値 (desktops current など)
line() { state | grep "^$1 " | head -1 | tr ' ' '\n' | sed -n "s/^$2=//p"; }
top() { state | sed -n 's/^view .* title=//p' | head -1; }
count() { state | grep -c '^view '; }
buttons() { state | sed -n 's/^seat buttons=//p'; }
# rowpos LABEL: メニューのその行の中心 "X Y"
rowpos() { state | sed -n "s/^row level=[0-9]* n=[0-9]* cx=\([0-9-]*\) cy=\([0-9-]*\) kind=[a-z]* label=$1\$/\1 \2/p" | head -1; }
check() {  # 説明 実際 期待
    if [ "$2" = "$3" ]; then echo "ok   $1"
    else echo "NG   $1: $2 (期待 $3)"; fails=$((fails + 1)); fi
}
near() {   # 説明 実際 期待 許す差
    local d=$(( $2 - $3 )); [ $d -lt 0 ] && d=$(( -d ))
    if [ $d -le "$4" ]; then echo "ok   $1"
    else echo "NG   $1: $2 (期待 $3±$4)"; fails=$((fails + 1)); fi
}
# until_is 秒 期待 コマンド...: 出力が期待どおりになるまで待つ (ならなくても先へ進む)
until_is() {
    local n=$(( $1 * 10 )) want=$2; shift 2
    for _ in $(seq $n); do [ "$("$@")" = "$want" ] && return 0; sleep 0.1; done
    return 1
}
shot() { grim "$OUT/$1.png"; }
finish() { echo "失敗 $fails"; exit $fails; }
