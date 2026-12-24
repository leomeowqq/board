# board

A whiteboard for drawing and explaining things on Wayland: rectangles,
ellipses, diamonds, arrows that stick to shapes (flowcharts), lines, a pen
and text on an endless canvas. Pure C: wayland-client, cairo, pango,
xkbcommon.

How to use it: right below. Why it exists, how it is built and what comes
next: [About the project](#about-the-project). [Українською](README.uk.md)

```sh
board              # $XDG_DATA_HOME/board/board.board
board plan.board   # another file
```

Every change goes into the file at once. The file is plain text, one
element per line. `?` in the window shows all keys. In niri: `Mod+B`.

A file is open in one window only: starting board on it again shows the
window that is already open. A file that is not a board (or has lines board
doesn't understand, a git conflict for example) is not opened and stays as
it was.

The clipboard is the system one: text from other programs is pasted as text
on the board, or into the label you are editing; copied shapes paste into
another board window, and other programs get their labels. `Ctrl+c` while
editing copies the whole label.

## A flowchart in a minute

1. `r`, click: a box. `Enter`, the label, `Esc`.
2. `Ctrl+→` (`↓ ← ↑`): a new box of the same kind next to it, already with
   an arrow from the previous one; type its label right away.
3. `a` and drag from one shape to another: the arrow sticks to both and
   follows them. Double click on an arrow: a label on it ("yes", "no").
4. `b` on selected arrows: right angles. `d`: a diamond for conditions.
5. `Ctrl+e`: PNG next to the file, `Ctrl+Shift+e`: SVG, `Ctrl+p`: PDF. If
   something is selected, only that is exported.

## The file

```
board 2
rect api "API gateway" at 100,160 size 160x80
diamond auth "token ok?" at 360,140 size 180x120 ink 3 fill 3
arrow api -> auth "request"
text title "Request" at 100,60 font 32
```

Arrows refer to names, so a moved box changes one line. A box gets its
name from its first label: letters, digits, `_`, `-`, starting with a
letter or `_`, up to 64 bytes; the words `at size ink fill width font
dashed dotted elbow path panel` can't be names. Numbers are decimal only
(`0x10` is an error), `ink`, `fill`, `width` are whole numbers. Example:
`example.board`, a map of my NixOS config.

The format in short:

- shapes `rect`, `ellipse`, `diamond`: `NAME "label" at X,Y size WxH`
  (`at` is required, the default size is 160x80); `text NAME "words" at
  X,Y`; `arrow END -> END "label"`, `line END -> END`, where an end is the
  name of a shape or text, or `X,Y`; `pen path X,Y X,Y ...`;
- then in any order: `ink 0..7` (all), `fill 0..7` or `fill panel` (shapes
  only), `width 1..64` (shapes, arrows, lines, pen), `font N` 4..1000,
  `dashed`, `dotted`, `elbow` (arrows and lines only);
- in labels `\n`, `\t`, `\"`, `\\`; coordinates up to ±10000000.

A file is read whole or not at all: if it has an error, board prints the
line number and doesn't open it. The format has no comments. Old `board 1`
files open and are saved as `board 2`.

```sh
board export plan.board plan.png   # or .svg, .pdf; no window
board check plan.board             # errors, overlaps, labels too big
```

## Settings

Keys, fonts, sizes, default colours: `config.def.h` (copied to `config.h`
on build). Rebuild after changes.

Colours without a rebuild: `~/.config/board/colors`. In my config
home-manager writes it (`home/desktop-ui.nix`, the Board block):

- `palette = "bar"`: the greys of waybar, walker and niri;
- `palette = "stylix"`: the Stylix theme; when the theme changes through the
  menu, `theme.sh` sends an open board `SIGUSR1` and it reads the colours
  again.

`ink0`..`ink7` are the colours you draw with. A board file stores the
number of a colour, not the colour itself, so a drawing follows the theme.

## Building without Nix

```sh
make && sudo make install
```

Needs pkg-config, wayland-scanner, wayland, wayland-protocols, cairo,
pango, libxkbcommon.

# About the project

## Why

I wanted something like Freeform or Excalidraw: to draw something, explain
it, put a flowchart together. The conditions: a compiled language (it
became pure C) and colours that fit the rest of the system: either greys,
like waybar, walker and niri, or the Stylix theme.

It is a tool for myself: small, good-looking and comfortable to draw with.
Publishing it on GitHub is fine, but decisions aren't made for that.

## What was done

24 December 2026, except the last row:

| when | what |
|---|---|
| 15:25 | the idea |
| 16:00 | first version: shapes, arrows, pen, text, undo, zoom, PNG and SVG, `Mod+B`, colours |
| 17:41 | protection against data loss, one window per file, system clipboard |
| 17:52 | the `board 2` format, live re-reading of the file, `export` and `check`, PDF, a skill for agents |
| 18:11 | `example.board` |
| 22:22 | first commit |
| 23:00 | code review and 8 fixes: flat shapes, long names, `SIGUSR1` during `check`/`export`, safe saving (`fsync`, file mode, someone else's write) |
| 25.12 | the agent skill and live re-reading removed: board stays a tool for myself |

Tested in a Linux container under sway (mouse, keyboard, screenshots,
valgrind); the package builds with nix. Not confirmed yet:

- running on a real NixOS under niri, including moving the focus to a
  window that is already open;
- the `notify-send` notification when a file could not be opened.

## Architecture

```
 mouse, keyboard           .board file at start
        |                          |
        v                          v
  handle_key, motion         readfile -> loadstring
        |                          |
        v                          v
        +------> els[] <-----------+      the document in memory
                 |   |
        commit   |   |   render, exportto
                 v   v
     serialize: text    cairo + pango: window, PNG, SVG, PDF
        |        |
        v        v
      hist[]   .board file
      (undo)   (.tmp, then rename)
```

One process, one thread, one `poll` loop in `main`. It waits for Wayland,
signals (`SIGUSR1`: colours), the "file already open" socket and clipboard
pastes.

| file | what is in it |
|---|---|
| `board.c` | the whole program |
| `config.def.h` | keys, sizes, default colours, the `?` help text |
| `example.board` | an example: a map of my NixOS config |
| `Makefile`, `board.desktop` | build and menu entry |

`board.c` is split into sections with heading comments, in this order:
util, colours, geometry, elements, text, file and history, text editing,
drawing, export, actions, input, clipboard, wayland, main.

Outside this folder, in my NixOS config:

- `system/packages.nix`: the package;
- `home/desktop-ui.nix`: the colours file;
- `dotfiles/leo/niri/config.kdl`: `Mod+B`;
- `dotfiles/leo/elephant/scripts/theme.sh`: `SIGUSR1` after a theme change.

## Why this way

- **No GTK, no SDL.** The window needs a canvas, a panel and text; cairo,
  pango and Wayland itself are enough for that. Built the same way as
  [notibar](https://github.com/leomeowqq/notibar): one C file,
  `config.def.h`, a simple Makefile.
- **Its own format, not `.excalidraw`.** At first the reason was
  simplicity: JSON needs a parser. `board 1` was lines of numbers and had
  almost nothing for a human. `board 2` does: it is easy to read and to
  write by hand, and in `git diff` one element is one line. The price:
  other programs don't open it, hence the export.
- **Names instead of numbers.** The arrow `api -> auth` is clear without
  searching, and two git branches can't give different boxes the same
  number. Equal names are possible, but board tells you about them instead
  of sticking an arrow to the wrong one.
- **A file is read whole or not at all.** A line skipped while reading
  would be gone at the first save. So an error means a refusal with the
  line number.
- **One text for everything.** `serialize` writes the file, the undo steps
  and the copied shapes. Undo keeps snapshots of the whole board (up to
  300): simple, and enough for diagrams of this size.
- **The file is read only at start.** While the board is open, the file is
  its own: a change by another program is overwritten by the next action
  in the window. Simpler, and there is no need to edit an open board from
  the side.
- **One window per file.** The first instance holds an abstract socket
  named after the file's path. The kernel removes it together with the
  process, so there are no stale lock files.

## What is missing

- pictures on the board, including pasting them from the clipboard;
- selecting part of the text in a label;
- zooming with touchpad gestures;
- in pasted text everything after 64 KB is cut off (with a warning).

## What next

First, a rebuild and ordinary work in niri, to close what is not confirmed
above.

The rest are ideas, not promises. None is started:

- **import and export of `.excalidraw`**, to share diagrams with others;
- **`board diff`**: two versions of a diagram in one picture, added in
  green, removed in red, changed in yellow. Useful if diagrams really live
  in git next to code;
- **pictures** on the board.
