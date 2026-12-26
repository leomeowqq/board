# board - a whiteboard for Wayland
PREFIX ?= /usr/local
CC     ?= cc
PKG_CONFIG ?= pkg-config
WAYLAND_SCANNER ?= wayland-scanner
PKGS    = wayland-client wayland-cursor cairo pangocairo xkbcommon
PROTO   = $(shell $(PKG_CONFIG) --variable=pkgdatadir wayland-protocols)
XSHELL  = $(PROTO)/stable/xdg-shell/xdg-shell.xml
XACT    = $(PROTO)/staging/xdg-activation/xdg-activation-v1.xml
GEN     = xdg-shell-client-protocol.h xdg-shell-protocol.c \
          xdg-activation-client-protocol.h xdg-activation-protocol.c
CFLAGS ?= -O2
CFLAGS += -std=c99 -Wall -Wextra $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm

all: board

config.h:
	cp config.def.h $@

xdg-shell-client-protocol.h:
	$(WAYLAND_SCANNER) client-header $(XSHELL) $@

xdg-shell-protocol.c:
	$(WAYLAND_SCANNER) private-code $(XSHELL) $@

xdg-activation-client-protocol.h:
	$(WAYLAND_SCANNER) client-header $(XACT) $@

xdg-activation-protocol.c:
	$(WAYLAND_SCANNER) private-code $(XACT) $@

board: board.c arrows.h config.h $(GEN)
	$(CC) $(CFLAGS) -o $@ board.c $(filter %.c,$(GEN)) $(LDFLAGS) $(LDLIBS)

install: board
	install -Dm755 board $(DESTDIR)$(PREFIX)/bin/board
	install -Dm644 board.desktop $(DESTDIR)$(PREFIX)/share/applications/board.desktop

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/board $(DESTDIR)$(PREFIX)/share/applications/board.desktop

clean:
	rm -f board $(GEN)

.PHONY: all install uninstall clean
