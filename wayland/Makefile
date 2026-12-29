# wm2tj-wl — wm2tj for Wayland (prototype). Needs wlroots 0.19.
PKG_CONFIG ?= pkg-config
WLROOTS    ?= wlroots-0.19
PKGS        = $(WLROOTS) wayland-server xkbcommon libinput pangocairo pangoft2 fontconfig xcb

WAYLAND_PROTOCOLS := $(shell $(PKG_CONFIG) --variable=pkgdatadir wayland-protocols)
WAYLAND_SCANNER   := $(shell $(PKG_CONFIG) --variable=wayland_scanner wayland-scanner)

CFLAGS  ?= -g -O2
CFLAGS  += -std=c17 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE
CFLAGS  += -Wall -Wextra -Wno-unused-parameter -DWLR_USE_UNSTABLE -I.
CFLAGS  += $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS  += $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm

SRCS = wm2tj-wl.c xdg.c xwayland.c deco.c config.c layer.c menu.c ime.c taskbar.c \
	output.c desktop.c workspace.c session.c input.c ext-workspace-v1-protocol.c
OBJS = $(SRCS:.c=.o)

# headers generated from the protocols; wlroots' own headers include them
PROTO_HEADERS = xdg-shell-protocol.h cursor-shape-v1-protocol.h \
	wlr-layer-shell-unstable-v1-protocol.h \
	wlr-foreign-toplevel-management-unstable-v1-protocol.h \
	wlr-output-power-management-unstable-v1-protocol.h \
	tablet-v2-protocol.h ext-workspace-v1-protocol.h

all: wm2tj-wl

xdg-shell-protocol.h:
	$(WAYLAND_SCANNER) server-header \
		$(WAYLAND_PROTOCOLS)/stable/xdg-shell/xdg-shell.xml $@

cursor-shape-v1-protocol.h:
	$(WAYLAND_SCANNER) server-header \
		$(WAYLAND_PROTOCOLS)/staging/cursor-shape/cursor-shape-v1.xml $@

wlr-layer-shell-unstable-v1-protocol.h: protocol/wlr-layer-shell-unstable-v1.xml
	$(WAYLAND_SCANNER) server-header $< $@

wlr-foreign-toplevel-management-unstable-v1-protocol.h: protocol/wlr-foreign-toplevel-management-unstable-v1.xml
	$(WAYLAND_SCANNER) server-header $< $@

wlr-output-power-management-unstable-v1-protocol.h: protocol/wlr-output-power-management-unstable-v1.xml
	$(WAYLAND_SCANNER) server-header $< $@

tablet-v2-protocol.h:
	$(WAYLAND_SCANNER) server-header \
		$(WAYLAND_PROTOCOLS)/stable/tablet/tablet-v2.xml $@

# wlroots 0.19 does not implement this one, so workspace.c does
ext-workspace-v1-protocol.h: protocol/ext-workspace-v1.xml
	$(WAYLAND_SCANNER) server-header $< $@

ext-workspace-v1-protocol.c: protocol/ext-workspace-v1.xml
	$(WAYLAND_SCANNER) private-code $< $@

$(OBJS): wm2tj-wl.h draw.h $(PROTO_HEADERS)

wm2tj-wl: $(OBJS)
	$(CC) $(LDFLAGS) $(OBJS) $(LDLIBS) -o $@

# for the tests: moves a virtual pointer inside wm2tj-wl
VPTR_PROTO = tests/wlr-virtual-pointer-unstable-v1

$(VPTR_PROTO)-client-protocol.h: protocol/wlr-virtual-pointer-unstable-v1.xml
	$(WAYLAND_SCANNER) client-header $< $@

$(VPTR_PROTO)-protocol.c: protocol/wlr-virtual-pointer-unstable-v1.xml
	$(WAYLAND_SCANNER) private-code $< $@

tests/vptr: tests/vptr.c $(VPTR_PROTO)-protocol.c $(VPTR_PROTO)-client-protocol.h
	$(CC) -g -O2 -Wall -Wextra -Wno-unused-parameter -Itests \
		tests/vptr.c $(VPTR_PROTO)-protocol.c \
		$(shell $(PKG_CONFIG) --cflags --libs wayland-client) -o $@

# for the tests: a bar that is only a layer-shell strip
tests/wlr-layer-shell-unstable-v1-client-protocol.h: protocol/wlr-layer-shell-unstable-v1.xml
	$(WAYLAND_SCANNER) client-header $< $@

tests/wlr-layer-shell-unstable-v1-protocol.c: protocol/wlr-layer-shell-unstable-v1.xml
	$(WAYLAND_SCANNER) private-code $< $@

tests/xdg-shell-protocol.c:
	$(WAYLAND_SCANNER) private-code \
		$(WAYLAND_PROTOCOLS)/stable/xdg-shell/xdg-shell.xml $@

tests/vbar: tests/vbar.c tests/wlr-layer-shell-unstable-v1-protocol.c \
		tests/wlr-layer-shell-unstable-v1-client-protocol.h tests/xdg-shell-protocol.c
	$(CC) -g -O2 -Wall -Wextra -Wno-unused-parameter -Itests \
		tests/vbar.c tests/wlr-layer-shell-unstable-v1-protocol.c \
		tests/xdg-shell-protocol.c \
		$(shell $(PKG_CONFIG) --cflags --libs wayland-client) -o $@

# for the tests: a virtual keyboard that keeps the keymap (wtype replaces it, which upsets Xwayland)
tests/virtual-keyboard-unstable-v1-client-protocol.h: protocol/virtual-keyboard-unstable-v1.xml
	$(WAYLAND_SCANNER) client-header $< $@

tests/virtual-keyboard-unstable-v1-protocol.c: protocol/virtual-keyboard-unstable-v1.xml
	$(WAYLAND_SCANNER) private-code $< $@

tests/vkey: tests/vkey.c tests/virtual-keyboard-unstable-v1-protocol.c \
		tests/virtual-keyboard-unstable-v1-client-protocol.h
	$(CC) -g -O2 -Wall -Wextra -Wno-unused-parameter -Itests \
		tests/vkey.c tests/virtual-keyboard-unstable-v1-protocol.c \
		$(shell $(PKG_CONFIG) --cflags --libs wayland-client xkbcommon) -o $@

# for the tests: plays the bar and the idle daemon (desktops, output power, idle, touch)
VCTL_XML = $(WAYLAND_PROTOCOLS)/staging/ext-idle-notify/ext-idle-notify-v1.xml \
	protocol/ext-workspace-v1.xml $(WAYLAND_PROTOCOLS)/stable/tablet/tablet-v2.xml \
	protocol/wlr-foreign-toplevel-management-unstable-v1.xml \
	protocol/wlr-output-power-management-unstable-v1.xml \
	$(WAYLAND_PROTOCOLS)/stable/xdg-shell/xdg-shell.xml

tests/vctl: tests/vctl.c $(VCTL_XML)
	mkdir -p tests/gen
	for x in $(VCTL_XML); do b=$$(basename $$x .xml); \
		$(WAYLAND_SCANNER) client-header $$x tests/gen/$$b-client-protocol.h && \
		$(WAYLAND_SCANNER) private-code $$x tests/gen/$$b-protocol.c || exit 1; done
	$(CC) -g -O2 -Wall -Wno-unused-parameter -std=gnu17 -Itests/gen tests/vctl.c \
		$(foreach x,$(VCTL_XML),tests/gen/$(basename $(notdir $(x)))-protocol.c) \
		$(shell $(PKG_CONFIG) --cflags --libs wayland-client) -o $@

# for the tests: a wm2tj-wl that takes touch, pen and swipes from a FIFO
tests/wm2tj-wl-test: $(OBJS) tests/fake-input.c
	$(CC) $(CFLAGS) $(LDFLAGS) tests/fake-input.c $(OBJS) $(LDLIBS) -o $@

TEST_TOOLS = tests/vptr tests/vbar tests/vkey tests/vctl tests/wm2tj-wl-test

check: wm2tj-wl $(TEST_TOOLS)
	tests/basic.sh

# the look: colours of the frame and the glossy tab under various settings (needs python3)
check-look: wm2tj-wl
	tests/look.sh

# X11 programs (needs xwayland, xterm, x11-utils, python3-gi)
check-x11: wm2tj-wl $(TEST_TOOLS)
	tests/all.sh x11 x11-gtk dock

# close to real hardware: DRM + libinput inside a VM (needs virtme-ng, seatd)
check-vm: wm2tj-wl
	tests/vm.sh

# Japanese input (needs fcitx5 + mozc)
check-ime: wm2tj-wl $(TEST_TOOLS)
	tests/ime.sh

# sanitizer build; use it as WM2TJ_BIN=$$PWD/wm2tj-wl-asan tests/basic.sh
asan: $(PROTO_HEADERS) ext-workspace-v1-protocol.c
	$(CC) $(CFLAGS) -O1 -fno-omit-frame-pointer -fsanitize=address,undefined \
		$(SRCS) $(LDFLAGS) $(LDLIBS) -o wm2tj-wl-asan
	$(CC) $(CFLAGS) -O1 -fno-omit-frame-pointer -fsanitize=address,undefined \
		tests/fake-input.c $(SRCS) $(LDFLAGS) $(LDLIBS) -o tests/wm2tj-wl-test-asan

# the compositor, the bar and the login screen entry. System-wide, so as root:
#   make && make -C bar && pkexec make -C $$PWD install
# A running wm2tj-wl is left alone; the new one is used from the next login
PREFIX     ?= /usr/local
BINDIR     ?= $(PREFIX)/bin
SESSIONDIR ?= /usr/share/wayland-sessions
UNITDIR    ?= $(PREFIX)/lib/systemd/user
PORTALDIR  ?= $(PREFIX)/share/xdg-desktop-portal

install:
	install -d $(DESTDIR)$(BINDIR) $(DESTDIR)$(SESSIONDIR) $(DESTDIR)$(UNITDIR) $(DESTDIR)$(PORTALDIR)
	install -m 755 wm2tj-wl session/wm2tj-wl-session $(DESTDIR)$(BINDIR)/
	[ ! -x bar/wm2tj-bar-wl ] || install -m 755 bar/wm2tj-bar-wl $(DESTDIR)$(BINDIR)/
	sed 's|@BINDIR@|$(BINDIR)|' session/wm2tj-wl.desktop >$(DESTDIR)$(SESSIONDIR)/wm2tj-wl.desktop
	chmod 644 $(DESTDIR)$(SESSIONDIR)/wm2tj-wl.desktop
	install -m 644 session/wm2tj-wl-session.target $(DESTDIR)$(UNITDIR)/
	install -m 644 session/wm2tj-portals.conf $(DESTDIR)$(PORTALDIR)/

# The menu generator and its systemd units, the favourites editor, the settings window, wallpaper, log out.
# Shared with the X11 version (../wm/extras), minus its X11-only C programs. No root needed for one user:
#   make install-tools PREFIX=$$HOME/.local
TOOLS_VERSION := $(shell sed -n '1s/.*(\(.*\)).*/\1/p' ../public/debian/changelog ../debian/changelog 2>/dev/null)
install-tools:
	$(MAKE) -C ../wm/extras install PROGRAMS= PREFIX=$(PREFIX) $(if $(TOOLS_VERSION),VERSION=$(TOOLS_VERSION))

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/wm2tj-wl $(DESTDIR)$(BINDIR)/wm2tj-wl-session $(DESTDIR)$(BINDIR)/wm2tj-bar-wl \
		$(DESTDIR)$(SESSIONDIR)/wm2tj-wl.desktop $(DESTDIR)$(UNITDIR)/wm2tj-wl-session.target \
		$(DESTDIR)$(PORTALDIR)/wm2tj-portals.conf

clean:
	rm -f wm2tj-wl wm2tj-wl-asan tests/wm2tj-wl-test-asan $(OBJS) *-protocol.[ch] $(TEST_TOOLS) tests/*-protocol.[ch]
	rm -rf tests/gen

# every headless test, in parallel (under a minute; prints details only for failures).
# Needs: xwayland xterm xdotool foot grim wtype wlr-randr swaylock fcitx5+mozc python3-gi dbus-run-session
CHECKS = basic look misc favorites desktops outputs lock touch session x11 x11-gtk dock ime ime-apps bar light
check-all: wm2tj-wl $(TEST_TOOLS)
	$(MAKE) -C bar
	tests/all.sh $(CHECKS)

.PHONY: all asan clean install install-tools uninstall check check-all check-look check-x11 check-ime check-vm
