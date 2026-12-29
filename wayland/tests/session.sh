#!/bin/bash
# ログイン画面から呼ばれる wm2tj-wl-session の試験 (画面なし)。
#   tests/session.sh [OUTDIR]
# systemctl・dbus-update-activation-environment・fcitx5 などは全部偽物に差し替える
# (本物を呼ぶと、いま使っているセッションの環境変数を書き換えてしまう)。
here=$(cd "$(dirname "$0")" && pwd)
. "$here/lib.sh"
out=${1:-$(mktemp -d)}
rm -rf "$out/bin" "$out/home"; mkdir -p "$out/bin" "$out/home/.config/wm2tj-wl" "$out/run"; chmod 700 "$out/run"
log=$out/calls; : >"$log"
for c in systemctl dbus-update-activation-environment fcitx5 lxpolkit mako swayidle swaylock \
         wm2-wallpaper wm2tj-bar-wl wm2-menu-gen; do
    printf '#!/bin/sh\necho "%s $*" >>"%s"\n' "$c" "$log" >"$out/bin/$c"
done
cp "$here/../session/wm2tj-wl-session" "$out/bin/"
mkdir -p "$out/home/.local/bin"
ln -sf "${WM2TJ_BIN:-$here/../wm2tj-wl}" "$out/bin/wm2tj-wl"
chmod +x "$out"/bin/*
echo 'export WM2TJ_LOCK_AFTER=5 FROM_ENV=yes' >"$out/home/.config/wm2tj-wl/env"
echo "echo \"path \$PATH\" >>'$log'; echo \"session \$FROM_ENV \$XDG_CURRENT_DESKTOP \$WAYLAND_DISPLAY\" >>'$log'; sleep 1; pkill -TERM -P \$PPID nothing; kill \$(cat '$out/pid')" \
    >"$out/home/.config/wm2tj-wl/session"
run() {
    env -u WAYLAND_DISPLAY -u DISPLAY -u XDG_CONFIG_HOME HOME="$out/home" XDG_RUNTIME_DIR="$out/run" \
        PATH="$out/bin:$PATH" WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1 \
        GTK_IM_MODULE=ibus timeout 20 "$out/bin/wm2tj-wl-session" &
    for _ in $(seq 50); do
        p=$(pgrep -f "^wm2tj-wl -s '$out/bin/wm2tj-wl-session'") && break; sleep 0.05
    done
    echo "$p" >"$out/pid"
    wait $!
}
called() { grep -c "^$1" "$log"; }
run; rc=$?
check "終わり方" "$rc" 0
check "初回はメニューを作る" "$(called 'wm2-menu-gen')" 1
check "環境変数を D-Bus と systemd へ" "$(grep '^dbus-update' "$log" | grep -c 'WAYLAND_DISPLAY DISPLAY')" 1
check "graphical-session を立てる" "$(called 'systemctl --user start wm2tj-wl-session.target')" 1
check "終わったら下ろす" "$(called 'systemctl --user stop wm2tj-wl-session.target')" 1
check "日本語入力・壁紙・バー" "$(called fcitx5)$(called wm2-wallpaper)$(called wm2tj-bar-wl)" 111
check "パスワード欄・お知らせ" "$(called lxpolkit)$(called mako)" 11
check "スリープ前と 5 分後にロック" "$(grep '^swayidle' "$log")" \
    "swayidle -w lock swaylock -f before-sleep swaylock -f timeout 300 swaylock -f"
check "env と session が効く" "$(grep '^session' "$log" | cut -d' ' -f1-3)" "session yes wm2tj"
check "~/.local/bin も PATH に" "$(grep '^path' "$log" | grep -c ":$out/home/.local/bin\$")" 1

# autostart があれば、既定の一式の代わりにそれだけ
: >"$log"
printf '#!/bin/sh\necho mine >>"%s"; sleep 0.5; kill $(cat "%s")\n' "$log" "$out/pid" >"$out/home/.config/wm2tj-wl/autostart"
chmod +x "$out/home/.config/wm2tj-wl/autostart"
run
check "autostart があればそれだけ" "$(called mine)$(called fcitx5)$(called wm2tj-bar-wl)" 100
finish
