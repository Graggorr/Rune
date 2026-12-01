CFLAGS ?= -O2 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers
PKGS = gtk4 gtksourceview-5
PREFIX ?= $(HOME)/.local

rune: rune.c
	$(CC) $(CFLAGS) -o $@ $< $$(pkg-config --cflags --libs $(PKGS))

install: rune
	install -Dm755 rune $(PREFIX)/bin/rune
	install -Dm644 dev.rune.Editor.desktop $(PREFIX)/share/applications/dev.rune.Editor.desktop

uninstall:
	rm -f $(PREFIX)/bin/rune $(PREFIX)/share/applications/dev.rune.Editor.desktop

clean:
	rm -f rune

.PHONY: install uninstall clean
