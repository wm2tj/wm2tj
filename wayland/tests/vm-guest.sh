#!/bin/sh
# VM の中で走る側 (tests/vm.sh が virtme-ng 経由で root として呼ぶ)。
# wm2tj-wl を DRM + libinput で起動し、ホストからの合図をファイルで受ける:
#   $OUT/dump-request  → 窓の一覧を $OUT/state に書かせる
#   $OUT/done          → 終了
OUT=$1
here=$(cd "$(dirname "$0")/.." && pwd)
exec >"$OUT/guest.log" 2>&1
set -x

modprobe virtio-gpu
modprobe virtio_input
modprobe evdev
# libinput はデバイスを udev から知る
if ! pgrep -x systemd-udevd >/dev/null; then
    /usr/lib/systemd/systemd-udevd --daemon
fi
udevadm trigger --action=add
udevadm settle --timeout=10
ls -l /dev/dri /dev/input

export XDG_RUNTIME_DIR=/tmp/xdg-wm2tj
mkdir -p "$XDG_RUNTIME_DIR" && chmod 700 "$XDG_RUNTIME_DIR"
export HOME=/tmp/home-wm2tj
mkdir -p "$HOME"
export WLR_RENDERER=pixman
export WM2TJ_RC=$here/docs/demo.wm2rc
export WM2TJ_DUMP=$OUT/state
unset DISPLAY WAYLAND_DISPLAY

# Wayland の端末と X11 の端末を 1 つずつ。xterm は打った 1 行をファイルに残す
cat >"$OUT/startup.sh" <<EOS
foot -T vm-terminal &
xterm +sb -T vm-xterm -geometry 60x12+700+450 -e sh -c 'read l; echo "\$l" > "$OUT/x-typed.txt"; sleep 600' &
EOS

cd "$here"
# seatd を入れていない PC では、展開した seatd を $OUT/bin に置けばそれを使う
if [ -x "$OUT/bin/seatd" ]; then
    "$OUT/bin/seatd" & sleep 0.3
    export LIBSEAT_BACKEND=seatd
    launch=
else
    launch='seatd-launch --'
fi
$launch ./wm2tj-wl -s "sh $OUT/startup.sh" >"$OUT/vm.log" 2>&1 &

for _ in $(seq 100); do
    grep -q 'Running wm2tj-wl' "$OUT/vm.log" && break
    sleep 0.1
done
sleep 3
touch "$OUT/ready"

n=0
while [ ! -e "$OUT/done" ] && [ $n -lt 600 ]; do
    if [ -e "$OUT/dump-request" ]; then
        rm -f "$OUT/dump-request"
        pkill -USR1 -x wm2tj-wl
    fi
    sleep 0.1
    n=$((n + 1))
done
pkill -x wm2tj-wl
sleep 0.5
