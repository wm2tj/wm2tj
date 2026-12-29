#!/bin/bash
# 実機に近い起動の試験: VM (QEMU/KVM) の中で wm2tj-wl を DRM + libinput で動かし、
# 外から QMP で画面を撮り、ポインタとキーを送る。実機の画面・入力には触れない。
#   tests/vm.sh [OUTDIR]
# 要るもの (Fedora の 7.x カーネルなど /boot が読めるなら VM_KERNEL=/boot/vmlinuz-$(uname -r)): virtme-ng (vng)・seatd (seatd-launch)・foot・xterm・xwayland、読めるカーネル。
#   /boot/vmlinuz-* は root しか読めないので、写しを VM_KERNEL に置く:
#   sudo install -m 644 /boot/vmlinuz-$(uname -r) /var/tmp/vmlinuz-wm2tj-test
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$(mktemp -d)}
kernel=${VM_KERNEL:-/var/tmp/vmlinuz-wm2tj-test}
W=1280 H=800           # virtio-gpu の既定のモード
mkdir -p "$out"
rm -f "$out"/ready "$out"/done "$out"/state "$out"/dump-request "$out"/x-typed.txt
[ -r "$kernel" ] || { echo "カーネルが読めない: $kernel" >&2; exit 2; }
# UNIX ソケットのパスは 107 バイトまで。出力先が深いと超えるので短い所に置く
sock=${XDG_RUNTIME_DIR:-/tmp}/wm2tj-qmp-$$.sock

vng --run "$kernel" --disable-microvm --user root --rwdir="$out" -m 2G --cpus 4 \
    --exec "$here/vm-guest.sh $out" \
    --qemu-opts="-device virtio-gpu-pci -device virtio-keyboard-pci -device virtio-tablet-pci -qmp unix:$sock,server,nowait" \
    >"$out/vng.log" 2>&1 &
vng_pid=$!
trap 'touch "$out/done"; wait $vng_pid 2>/dev/null; rm -f "$sock"' EXIT

fails=0
q() { "$here/qmp.py" "$sock" "$@"; }
move() { q move "$1" "$2" $W $H; }
state() {
    touch "$out/dump-request"
    for _ in $(seq 50); do [ -e "$out/dump-request" ] || break; sleep 0.1; done
    sleep 0.3
    cat "$out/state"
}
field() { state | grep " title=$1\$" | head -1 | tr ' ' '\n' | sed -n "s/^$2=//p"; }
check() {
    if [ "$2" = "$3" ]; then echo "ok   $1"
    else echo "NG   $1: $2 (期待 $3)"; fails=$((fails + 1)); fi
}

for _ in $(seq 120); do [ -e "$out/ready" ] && break; sleep 0.5; done
check "VM の中で起動する" "$([ -e "$out/ready" ] && echo yes)" yes
grep -q 'Running wm2tj-wl' "$out/vm.log" || { echo "NG   VM の中で wm2tj-wl が起動しない:"; grep ERROR "$out/vm.log" | head -5; exit 1; }
check "DRM で画面を出す" "$(grep -c "Initializing DRM backend" "$out/vm.log")" 1
check "端末が開く" "$(field vm-terminal x)" 64

# libinput 経由のポインタ: タブをつかんで動かす
move 40 150; sleep 0.3
q down; move 140 200; sleep 0.1; move 240 250; q up; sleep 0.3
check "タブのドラッグ x" "$(field vm-terminal x)" 264
check "タブのドラッグ y" "$(field vm-terminal y)" 132

# libinput 経由のキー: 端末に打ち込んで題名を変えさせる
move 500 400; sleep 0.2
q key p r i n t f spc apostrophe backslash e bracket_right 0 semicolon t y p e d backslash a apostrophe ret
sleep 0.6
check "キーが端末に届く" "$(field typed w | grep -c .)" 1

# 背景の右クリックでメニュー
move 1100 700; q click right; sleep 0.4
check "メニューが開く" "$(state | grep -c '^menu level=0')" 1
q shot "$out/vm-menu.png"
q key esc; sleep 0.3
check "Esc で閉じる" "$(state | grep -c '^menu')" 0

# X11 の窓 (Xwayland) にも、実物のキーボードと同じ経路でキーが届く
check "X11 の端末が開く" "$(field vm-xterm kind)" x11
check "-geometry の位置" "$(field vm-xterm x),$(field vm-xterm y)" "740,458"
# (Wayland の端末は 264..964 x 132..632 に居るので、その右へ)
move 1050 550; sleep 0.3
check "X11 の端末がアクティブ" "$(field vm-xterm active)" 1
q key h i ret
sleep 0.6
check "キーが X11 の端末に届く" "$(cut -c1-2 "$out/x-typed.txt" 2>/dev/null)" hi
q shot "$out/vm-x11.png"

echo "失敗 $fails"
exit $fails
