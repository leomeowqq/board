# board

A minimal whiteboard for Wayland: rectangles, ellipses, diamonds, arrows
that stick to shapes (flowcharts), lines, a pen and text on an endless
canvas. Pure C: wayland-client, cairo, pango, xkbcommon.

Most of this code was written by Claude Opus (Anthropic), not by me.

[Українською](README.uk.md)

```sh
board              # $XDG_DATA_HOME/board/board.board
board plan.board   # another file
```

Every change is saved to the file at once. `?` in the window shows all keys.
A file is open in one window only: starting board on it again shows that
window. A file with lines board doesn't understand is not opened and stays
as it was.

## A flowchart in a minute

1. `r`, click: a box, click again: one more (a tool stays until `Esc`
   or `v`). Double click: a box with its label. `Esc` when done.
2. `Ctrl+→` (`↓ ← ↑`): the next box with an arrow from the previous one.
   Type its label, or keep pressing `Ctrl+arrows` for more boxes.
3. `a` and drag from one shape to another. Near a shape its dots show
   up: the arrow sticks to the dot it is dropped on (a rectangle has 16,
   so several arrows can go in and out of one side). Dropped in the middle
   of a shape, it points at the centre. Or drag a dot of the selected
   shape. `Alt`: an arrow that sticks to nothing.
   Double click on an arrow: a label on it.
4. `b` on selected arrows: straight, curved, right angles. Drag the filled
   dot in the middle of a selected arrow to bend it, as in Freeform; drop
   it back on the line and the arrow is straight again. `d`: a diamond for
   conditions.
5. `Ctrl+e`: PNG next to the file, `Ctrl+Shift+e`: SVG, `Ctrl+p`: PDF.
   If something is selected, only that is exported.

## The file

Plain text, one element per line, arrows refer to names:

```
board 2
rect api "API gateway" at 100,160 size 160x80
diamond auth "token ok?" at 360,140 size 180x120 ink 3 fill 3
arrow api -> auth "request"
text title "Request" at 100,60 font 32
```

- shapes `rect`, `ellipse`, `diamond`: `NAME "label" at X,Y size WxH`;
  `text NAME "words" at X,Y`; `arrow END -> END "label"`,
  `line END -> END`, where an end is a name, `NAME:DOT` or `X,Y`;
  `pen path X,Y X,Y ...`;
- then in any order: `ink 0..7`, `fill 0..7` or `fill panel` (shapes),
  `width 1..64`, `font 4..1000`, `dashed`, `dotted`, `elbow` or `curved`,
  `bend ALONG,ACROSS` (arrows, lines: the point a bent one goes through, in
  lengths of the line between its ends);
- dots: a rectangle has 16, clockwise from the top left corner (corner, a
  quarter, the middle, three quarters of each side); a diamond 8 and an
  ellipse 8, clockwise from the top; text 4, the middles of its sides;
- names: letters, digits, `_`, `-`, up to 64 bytes; labels take `\n`, `\t`,
  `\"`, `\\`.

From the command line, without a window:

```sh
board export plan.board plan.png   # or .svg, .pdf
board check plan.board             # errors, overlaps, labels too big
```

## Settings

Keys, fonts, sizes, default colours: `config.def.h` (copied to `config.h`
on build). Colours without a rebuild: `~/.config/board/colors`, lines like
`background = #1f1f1f`, keys `background panel border dim text bright
accent ink0`..`ink7 font`. `SIGUSR1` makes an open board read it again.

## Build

```sh
make && sudo make install
```

Needs pkg-config, wayland-scanner, wayland, wayland-protocols, cairo,
pango, libxkbcommon.

## About

I wanted something like Freeform or Excalidraw: to draw something, explain
it, put a flowchart together. The conditions: a compiled language (it
became pure C) and nice colours.

It is a tool for myself: small, good-looking and comfortable to draw with.

**Works now:** shapes, arrows stuck to shapes, lines, pen, text, undo,
zoom, grid, copy and paste through the system clipboard, export to PNG, SVG
and PDF, colours from a file.

**Missing:** pictures on the board, selecting part of a label, touchpad
zoom gestures.

**Ideas:** import and export of `.excalidraw`; `board diff`, two versions
of a diagram in one picture.

MIT licence.
