---
name: board
description: Draw or change a diagram, flowchart or architecture sketch as a .board file, the plain-text format of the user's whiteboard app "board". Use when the user asks for a diagram, a scheme, a flowchart or a board, or when a project has .board files that should follow a change.
---

# board

A `.board` file is a whiteboard in plain text, one element per line. The user
may have it open: the window reloads as soon as the file is written, and the
user moves things by hand in the same file.

## Workflow

1. If the file exists, read it first and edit only the lines you need. Keep the
   names and the positions the user chose.
2. Write the file.
3. `board check file.board` prints errors (exit code 1), overlaps and texts
   that do not fit. Fix them.
4. `board export file.board /tmp/out.png`, then look at the picture. Arrows
   running through boxes are seen only there.

## Format

The first line is always `board 2`. Then:

```
board 2
rect api "API gateway" at 100,160 size 160x80
diamond auth "token ok?" at 380,140 size 180x120 ink 3 fill 3
ellipse db "Postgres" at 680,160 size 160x80 ink 6
arrow api -> auth "request"
arrow auth -> db "yes" elbow
arrow auth -> 470,400 dashed
line 100,300 -> 840,300 dotted
text title "How a request goes" at 100,60 font 32
pen ink 2 width 4 path 100,400 120,420 150,410
```

- Shapes: `rect`, `ellipse`, `diamond`: `NAME "label" at X,Y size WxH`.
  X,Y is the top left corner, y grows down. `at` is required, size defaults to
  160x80. Labels wrap inside the shape; `\n` breaks a line, `\t` is a tab,
  `\"` a quote, `\\` a backslash.
- `text NAME "words" at X,Y`: free text, does not wrap, has no `size`.
- `arrow END -> END "label"`, `line END -> END`: an END is the name of a shape
  or text, or `X,Y`; the two ends are not the same element. Named ends stick
  to the element, so give no coordinates for them. `elbow` makes right angles.
- `pen path X,Y X,Y ...`: freehand, `path` comes last.
- Names: only shapes and text have one; it comes right after the kind and may
  be left out (board makes one up). Letters, digits, `_`, `-`, starting with a
  letter or `_`, at most 64 bytes, unique. Not a name: `at size ink fill width
  font dashed dotted elbow path panel`.
- Numbers are plain decimals: `120`, `-3.5`, `1e3`; no hex. Coordinates
  -10000000..10000000, sizes up to 10000000 (below 1 is read as 1).
- After that, in any order:
  - `ink 0..7` (line and text colour): every element.
  - `fill 0..7` (tint) or `fill panel` (opaque): shapes only.
  - `width 1..64`, a whole number (default 2): shapes, arrows, lines, pen.
  - `font N`, 4..1000 (default 18): shapes, text, arrows, lines.
  - `dashed`, `dotted`: shapes, arrows, lines, pen.
  - `elbow`: arrows and lines only.
  - `width` on text, `font` on pen and `dashed`/`dotted` on text are taken
    but do nothing. Anything else in the wrong place is a mistake.
- Inks follow the user's theme: 0 text colour, 1 red, 2 orange, 3 yellow,
  4 green, 5 cyan, 6 blue, 7 purple. There are no hex colours.
- Later lines are drawn on top: put a big frame before what is inside it.
- No comments. A file with any mistake is refused as a whole.

## Layout

- Use multiples of 20, the user's grid.
- Leave 80 or more between shapes, 120 if the arrow has a label.
- Give shapes in one row the same centre y, in one column the same centre x:
  then the arrows are straight. A diamond 120 high at y 140 is level with a
  rect 80 high at y 160.
- An 18 px label fits about 14 characters per line in 160 px. Diamonds hold
  about half of that: make them 180x120 or larger.
- One direction for the main path, left to right or top to bottom. Colour only
  what means something.
