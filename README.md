# Rune

A small, fast GTK4 text editor: one C file on top of GtkSourceView 5.

## Build and install

```bash
make && make install
```

Installs `~/.local/bin/rune` and `~/.local/share/applications/dev.rune.Editor.desktop`.
Needs `gtk4` and `gtksourceview5`.

`rune file1 file2 …` opens files as tabs. Rune runs as a single instance, so running it
again adds tabs to the open window.

## Features

- Tabs (shown only when more than one file is open), drag to reorder, middle-click to close
- Syntax highlighting picked from the file name, line numbers, current-line highlight,
  bracket matching, auto-indent
- Encoding and line-ending detection on load (shown in the status bar), kept on save
- Find / replace with live highlighting, match counter and a match-case toggle
- Asks before closing a tab or the window with unsaved changes
- Drop files onto the window to open them
- Follows the desktop's dark mode and monospace font

## Shortcuts

| Key | Action |
|---|---|
| Ctrl+N / Ctrl+T | New tab |
| Ctrl+O | Open |
| Ctrl+S / Ctrl+Shift+S | Save / Save as |
| Ctrl+W, middle-click tab | Close tab |
| Ctrl+Tab / Ctrl+Shift+Tab, Ctrl+PgDn / Ctrl+PgUp | Next / previous tab |
| Ctrl+F / Ctrl+H | Find / Replace |
| Enter, F3 / Shift+Enter, Shift+F3 | Next / previous match |
| Esc | Close the find bar |
| Ctrl+Z / Ctrl+Shift+Z | Undo / redo |
| Ctrl+= / Ctrl+- / Ctrl+0, Ctrl+scroll | Zoom |
| Alt+W | Toggle word wrap |
| Alt+Up / Alt+Down | Move line(s) |
| Ctrl+Q | Quit |
