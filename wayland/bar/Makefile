# wm2tj-bar-wl — wm2tj-bar for Wayland (for wm2tj-wl)
#   make            build
#   make install    to $(PREFIX)/bin (default ~/.local). The settings window and the
#                   translations are the X11 bar's (../../bar)
PREFIX     ?= $(HOME)/.local
BINDIR     ?= $(PREFIX)/bin
LOCALEDIR  ?= $(PREFIX)/share/locale
VERSION    ?= $(shell sed -n '1s/.*(\(.*\)).*/\1/p' ../../public/debian/changelog ../../debian/changelog 2>/dev/null)

PKG_CONFIG ?= pkg-config
PKGS        = wayland-client xkbcommon pangocairo pangoft2 fontconfig librsvg-2.0 libsystemd

WAYLAND_PROTOCOLS := $(shell $(PKG_CONFIG) --variable=pkgdatadir wayland-protocols)
WAYLAND_SCANNER   := $(shell $(PKG_CONFIG) --variable=wayland_scanner wayland-scanner)
PROTO_DIR          = ../protocol

CFLAGS  ?= -g -O2
CFLAGS  += -std=c11 -Wall -Wextra -I. -DVERSION='"$(VERSION)"' -DLOCALEDIR='"$(LOCALEDIR)"'
CFLAGS  += $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS  += $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm

PROTOS  = wlr-layer-shell-unstable-v1 wlr-foreign-toplevel-management-unstable-v1 \
	  xdg-shell cursor-shape-v1 tablet-v2 ext-workspace-v1 ext-idle-notify-v1 \
	  wlr-output-power-management-unstable-v1 xdg-activation-v1
HEADERS = $(PROTOS:=-client-protocol.h)
PCODE   = $(PROTOS:=-protocol.c)

all: wm2tj-bar-wl

# which .xml each one is made from
xml_wlr-layer-shell-unstable-v1                 = $(PROTO_DIR)/wlr-layer-shell-unstable-v1.xml
xml_wlr-foreign-toplevel-management-unstable-v1 = $(PROTO_DIR)/wlr-foreign-toplevel-management-unstable-v1.xml
xml_ext-workspace-v1    = $(PROTO_DIR)/ext-workspace-v1.xml
xml_wlr-output-power-management-unstable-v1 = $(PROTO_DIR)/wlr-output-power-management-unstable-v1.xml
xml_ext-idle-notify-v1  = $(WAYLAND_PROTOCOLS)/staging/ext-idle-notify/ext-idle-notify-v1.xml
xml_xdg-activation-v1   = $(WAYLAND_PROTOCOLS)/staging/xdg-activation/xdg-activation-v1.xml
xml_xdg-shell       = $(WAYLAND_PROTOCOLS)/stable/xdg-shell/xdg-shell.xml
xml_cursor-shape-v1 = $(WAYLAND_PROTOCOLS)/staging/cursor-shape/cursor-shape-v1.xml
xml_tablet-v2       = $(firstword $(wildcard $(WAYLAND_PROTOCOLS)/stable/tablet/tablet-v2.xml \
			$(WAYLAND_PROTOCOLS)/unstable/tablet/tablet-unstable-v2.xml))

%-client-protocol.h:
	$(WAYLAND_SCANNER) client-header $(xml_$*) $@

%-protocol.c:
	$(WAYLAND_SCANNER) private-code $(xml_$*) $@

wm2tj-bar-wl: wm2tj-bar-wl.c tray.c tray.h $(HEADERS) $(PCODE)
	$(CC) $(CFLAGS) $(LDFLAGS) wm2tj-bar-wl.c tray.c $(PCODE) $(LDLIBS) -o $@

install: wm2tj-bar-wl
	install -d $(DESTDIR)$(BINDIR)
	install -m 755 wm2tj-bar-wl $(DESTDIR)$(BINDIR)/

clean:
	rm -f wm2tj-bar-wl $(HEADERS) $(PCODE)

.PHONY: all install clean
