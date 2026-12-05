# wm2tj helper scripts: the root menu generator, the settings GUIs and the
# touchpad helpers (C, XInput 2): wm2-swipe, wm2-pinch and wm2-tappaste.
#   make install                      -> /usr/local/bin, /usr/local/share/locale
#   make install PREFIX=$HOME/.local  -> for one user (~/.local/bin)
# The optional systemd user units go to $(PREFIX)/share/systemd/user, which
# systemd --user reads for both prefixes (~/.local/share and /usr/local/share).
PREFIX    ?= /usr/local
DATADIR   ?= $(PREFIX)/share
LOCALEDIR ?= $(PREFIX)/share/locale
VERSION   ?= 0.1.0
UNITDIR   ?= $(PREFIX)/share/systemd/user
PKG_CONFIG ?= pkg-config
CFLAGS    ?= -O2 -Wall -Wextra

SCRIPTS    = wm2-menu-gen wm2tj-settings wm2tj-favorites wm2-wallpaper \
	     session-logout power-dialog
UNITS      = wm2-menu-sync.path wm2-menu-sync.service
LANGS      = ja
MOS        = $(LANGS:%=po/%.mo)
# msgfmt (gettext tools) is optional: without it the committed .mo files are
# used as they are, and without any .mo the programs are simply in English.
MSGFMT    := $(shell command -v msgfmt 2>/dev/null)
# wm2-swipe and wm2-tappaste need the XInput 2 library and wm2-pinch XTest
# as well; each is left out when the headers it needs are missing.
HAVE_XI   := $(shell $(PKG_CONFIG) --exists xi x11 2>/dev/null && echo yes)
HAVE_XTST := $(shell $(PKG_CONFIG) --exists xi x11 xtst 2>/dev/null && echo yes)
PROGRAMS   = $(if $(HAVE_XI),wm2-swipe wm2-tappaste) $(if $(HAVE_XTST),wm2-pinch)

all: $(MOS) $(PROGRAMS)

wm2-swipe: wm2-swipe.c
	$(CC) $(CFLAGS) $(CPPFLAGS) $(shell $(PKG_CONFIG) --cflags xi x11) -o $@ $< \
	    $(LDFLAGS) $(shell $(PKG_CONFIG) --libs xi x11) -lm

wm2-tappaste: wm2-tappaste.c
	$(CC) $(CFLAGS) $(CPPFLAGS) $(shell $(PKG_CONFIG) --cflags xi x11) -o $@ $< \
	    $(LDFLAGS) $(shell $(PKG_CONFIG) --libs xi x11)

wm2-pinch: wm2-pinch.c
	$(CC) $(CFLAGS) $(CPPFLAGS) $(shell $(PKG_CONFIG) --cflags xi x11 xtst) -o $@ $< \
	    $(LDFLAGS) $(shell $(PKG_CONFIG) --libs xi x11 xtst) -lm

po/%.mo: po/%.po
	$(if $(MSGFMT),$(MSGFMT) -c -o $@ $<,@echo "msgfmt not found; keeping $@ as it is")

# after changing the strings: make pot, then msgmerge -U po/ja.po po/wm2tj.pot
XGETTEXT   = xgettext --keyword=_ --keyword=N_ --from-code=UTF-8 \
	    --add-comments=TRANSLATORS --package-name=wm2tj \
	    --msgid-bugs-address= -o po/wm2tj.pot
pot:
	$(XGETTEXT) -L Python wm2-menu-gen wm2tj-settings wm2tj-favorites power-dialog
	$(XGETTEXT) -j -L Shell wm2-wallpaper session-logout

install: all
	set -e; for s in $(SCRIPTS); do \
	    sed 's|@LOCALEDIR@|$(LOCALEDIR)|; s|@DATADIR@|$(DATADIR)|; s|@VERSION@|$(VERSION)|' $$s > $$s.tmp && \
	    install -D -m755 $$s.tmp $(DESTDIR)$(PREFIX)/bin/$$s && rm -f $$s.tmp; \
	done
	set -e; for p in $(PROGRAMS); do \
	    install -D -m755 $$p $(DESTDIR)$(PREFIX)/bin/$$p; \
	done
	install -D -m644 wm2rc.sample $(DESTDIR)$(DATADIR)/wm2tj/wm2rc.sample
	set -e; for l in $(LANGS); do \
	    [ -f po/$$l.mo ] && install -D -m644 po/$$l.mo \
		$(DESTDIR)$(LOCALEDIR)/$$l/LC_MESSAGES/wm2tj.mo || true; \
	done
	set -e; for u in $(UNITS); do \
	    sed 's|@BINDIR@|$(PREFIX)/bin|' $$u > $$u.tmp && \
	    install -D -m644 $$u.tmp $(DESTDIR)$(UNITDIR)/$$u && rm -f $$u.tmp; \
	done

# the .mo files are committed (see above), so "clean" leaves them alone
clean:
	rm -f wm2-swipe wm2-pinch wm2-tappaste

.PHONY: all pot install clean
