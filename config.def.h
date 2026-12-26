/* board config - copy to config.h and recompile */

/*
 * Colours. ~/.config/board/colors (written by home-manager) overrides
 * them by name at start and on SIGUSR1, one per line:
 *     background = #1f1f1f
 * ink0..ink7 are the colours you draw with. A drawing keeps the ink
 * number, not the colour, so it follows the theme.
 */
static const char *colors[NCOLORS] = {
	[C_BG]     = "#1f1f1f", /* canvas, toolbar */
	[C_PANEL]  = "#2a2a2a", /* selected tool, opaque fill */
	[C_BORDER] = "#3a3a3a", /* toolbar border, grid */
	[C_DIM]    = "#5a5a5a", /* status line */
	[C_TEXT]   = "#8a8a8a", /* toolbar words */
	[C_BRIGHT] = "#c8c8c8", /* chosen tool, caret */
	[C_ACCENT] = "#9a9a9a", /* selection */
	[C_INK0+0] = "#c8c8c8",
	[C_INK0+1] = "#d08a8a",
	[C_INK0+2] = "#d0a77f",
	[C_INK0+3] = "#cfc48a",
	[C_INK0+4] = "#97bd8f",
	[C_INK0+5] = "#88bcc2",
	[C_INK0+6] = "#8fa8d0",
	[C_INK0+7] = "#b39bd0",
};

/* fonts, also "font = ..." and "uifont = ..." in the colors file */
static const char *font_draw = "Geist";          /* text on the board (size is per element) */
static const char *font_ui   = "Fira Code 13px"; /* toolbar, status, help */

/* file opened without an argument, under $XDG_DATA_HOME */
static const char *default_file = "board/board.board";

static const char *toolnames[NTOOLS] = {
	"select", "rect", "ellipse", "diamond", "arrow", "line", "pen", "text", "erase",
};

static const int    widths[]      = { 1, 2, 4, 6 };            /* [ ] */
static const double fsizes[]      = { 14, 18, 24, 32, 48, 64 }; /* < > */
static const int    def_width     = 1;    /* index into widths */
static const int    def_fsize     = 1;    /* index into fsizes */
static const int    def_route     = R_STRAIGHT; /* new arrows: R_STRAIGHT, R_CURVE or R_ELBOW (right angles) */
static const double corner_radius = 0;    /* rectangles */
static const double fill_alpha    = 0.18; /* tinted fill */
static const double grid_size     = 20;
static const int    grid_default  = 1;    /* dots and snapping at start */
static const double shape_w       = 160;  /* a click with a shape tool */
static const double shape_h       = 80;
static const double flow_gap      = 80;   /* Ctrl+arrow: space between boxes */
static const double arrow_gap     = 6;    /* arrow end to the shape it points at */
static const double elbow_out     = 24;   /* right-angle arrows go this far straight out of a shape */
static const double dot_px        = 10;   /* how near a dot the pointer must be for an arrow to take it */
static const double arrow_head    = 12;
static const double label_pad     = 10;
static const double hit_px        = 6;    /* how near the pointer must be */
static const double handle_px     = 8;
static const int    keep_tool     = 1;    /* 1: a tool stays until Esc or v (several boxes in a row) */
static const int    undo_max      = 300;

/* mods: CTRL, SHIFT, ALT. Shift that makes the key (? < > Z) is not a mod:
 * Ctrl+Shift+z is { CTRL, XKB_KEY_Z }. A non-Latin layout falls back to
 * the first layout, so the letters work in any. */
static const Key keys[] = {
	/* mods        key                   function      argument */
	{ 0,           XKB_KEY_v,            settool,      { .i = T_SELECT } },
	{ 0,           XKB_KEY_r,            settool,      { .i = T_RECT } },
	{ 0,           XKB_KEY_o,            settool,      { .i = T_ELLIPSE } },
	{ 0,           XKB_KEY_d,            settool,      { .i = T_DIAMOND } },
	{ 0,           XKB_KEY_a,            settool,      { .i = T_ARROW } },
	{ 0,           XKB_KEY_l,            settool,      { .i = T_LINE } },
	{ 0,           XKB_KEY_p,            settool,      { .i = T_PEN } },
	{ 0,           XKB_KEY_t,            settool,      { .i = T_TEXT } },
	{ 0,           XKB_KEY_e,            settool,      { .i = T_ERASE } },
	{ 0,           XKB_KEY_1,            settool,      { .i = T_SELECT } },
	{ 0,           XKB_KEY_2,            settool,      { .i = T_RECT } },
	{ 0,           XKB_KEY_3,            settool,      { .i = T_ELLIPSE } },
	{ 0,           XKB_KEY_4,            settool,      { .i = T_DIAMOND } },
	{ 0,           XKB_KEY_5,            settool,      { .i = T_ARROW } },
	{ 0,           XKB_KEY_6,            settool,      { .i = T_LINE } },
	{ 0,           XKB_KEY_7,            settool,      { .i = T_PEN } },
	{ 0,           XKB_KEY_8,            settool,      { .i = T_TEXT } },
	{ 0,           XKB_KEY_9,            settool,      { .i = T_ERASE } },
	{ ALT,         XKB_KEY_1,            setink,       { .i = 0 } },
	{ ALT,         XKB_KEY_2,            setink,       { .i = 1 } },
	{ ALT,         XKB_KEY_3,            setink,       { .i = 2 } },
	{ ALT,         XKB_KEY_4,            setink,       { .i = 3 } },
	{ ALT,         XKB_KEY_5,            setink,       { .i = 4 } },
	{ ALT,         XKB_KEY_6,            setink,       { .i = 5 } },
	{ ALT,         XKB_KEY_7,            setink,       { .i = 6 } },
	{ ALT,         XKB_KEY_8,            setink,       { .i = 7 } },
	{ 0,           XKB_KEY_f,            cyclefill,    { 0 } },
	{ 0,           XKB_KEY_s,            cycledash,    { 0 } },
	{ 0,           XKB_KEY_b,            cycleroute,   { 0 } },
	{ 0,           XKB_KEY_bracketleft,  strokewidth,  { .i = -1 } },
	{ 0,           XKB_KEY_bracketright, strokewidth,  { .i = +1 } },
	{ 0,           XKB_KEY_less,         fontsize,     { .i = -1 } },
	{ 0,           XKB_KEY_greater,      fontsize,     { .i = +1 } },
	{ 0,           XKB_KEY_g,            togglegrid,   { 0 } },
	{ 0,           XKB_KEY_Return,       editsel,      { 0 } },
	{ 0,           XKB_KEY_F2,           editsel,      { 0 } },
	{ 0,           XKB_KEY_Delete,       delsel,       { 0 } },
	{ 0,           XKB_KEY_BackSpace,    delsel,       { 0 } },
	{ 0,           XKB_KEY_Escape,       escape,       { 0 } },
	{ 0,           XKB_KEY_question,     togglehelp,   { 0 } },
	{ 0,           XKB_KEY_F1,           togglehelp,   { 0 } },
	{ 0,           XKB_KEY_Right,        nudge,        { .i = 0 } },
	{ 0,           XKB_KEY_Down,         nudge,        { .i = 1 } },
	{ 0,           XKB_KEY_Left,         nudge,        { .i = 2 } },
	{ 0,           XKB_KEY_Up,           nudge,        { .i = 3 } },
	{ SHIFT,       XKB_KEY_Right,        nudge,        { .i = 4 } },
	{ SHIFT,       XKB_KEY_Down,         nudge,        { .i = 5 } },
	{ SHIFT,       XKB_KEY_Left,         nudge,        { .i = 6 } },
	{ SHIFT,       XKB_KEY_Up,           nudge,        { .i = 7 } },
	{ CTRL,        XKB_KEY_Right,        flow,         { .i = 0 } },
	{ CTRL,        XKB_KEY_Down,         flow,         { .i = 1 } },
	{ CTRL,        XKB_KEY_Left,         flow,         { .i = 2 } },
	{ CTRL,        XKB_KEY_Up,           flow,         { .i = 3 } },
	{ CTRL,        XKB_KEY_z,            undo,         { 0 } },
	{ CTRL,        XKB_KEY_Z,            redo,         { 0 } },
	{ CTRL,        XKB_KEY_y,            redo,         { 0 } },
	{ CTRL,        XKB_KEY_c,            copy,         { 0 } },
	{ CTRL,        XKB_KEY_x,            cut,          { 0 } },
	{ CTRL,        XKB_KEY_v,            paste,        { 0 } },
	{ CTRL,        XKB_KEY_d,            duplicate,    { 0 } },
	{ CTRL,        XKB_KEY_a,            selectall,    { 0 } },
	{ CTRL,        XKB_KEY_bracketright, raisesel,     { 0 } },
	{ CTRL,        XKB_KEY_bracketleft,  lowersel,     { 0 } },
	{ CTRL,        XKB_KEY_equal,        zoomkey,      { .f = 1.25 } },
	{ CTRL,        XKB_KEY_plus,         zoomkey,      { .f = 1.25 } },
	{ CTRL,        XKB_KEY_minus,        zoomkey,      { .f = 0.8 } },
	{ CTRL,        XKB_KEY_0,            zoomkey,      { .f = 0 } },   /* 100% */
	{ 0,           XKB_KEY_exclam,       fitview,      { 0 } },        /* Shift+1 */
	{ CTRL,        XKB_KEY_e,            exportimg,    { .i = 0 } },   /* PNG */
	{ CTRL,        XKB_KEY_E,            exportimg,    { .i = 1 } },   /* SVG */
	{ CTRL,        XKB_KEY_p,            exportimg,    { .i = 2 } },   /* PDF */
	{ CTRL,        XKB_KEY_s,            save,         { 0 } },
	{ CTRL,        XKB_KEY_q,            quit,         { 0 } },
};

/* the ? window; keep it in step with keys[] */
static const char *help[][2] = {
	{ "v r o d a l p t e",       "select rect ellipse diamond arrow line pen text erase" },
	{ "1 ... 9",                 "the same tools" },
	{ "double click",            "write here, or edit the label under the pointer (r o d a l too)" },
	{ "Enter",                   "edit the label of the selection" },
	{ "Esc",                     "finish writing, clear the selection, back to select" },
	{ "Ctrl+arrows",             "flowchart: a connected box next to the selected one" },
	{ "Alt+1 ... 8",             "ink colour (Shift+click a swatch: fill colour)" },
	{ "f  s  b",                 "fill, dashes, arrows: straight, curved, right angles" },
	{ "arrow to a dot",          "it sticks there; to the middle: towards the centre" },
	{ "drag a dot",              "of the selected shape: an arrow from it" },
	{ "drag the middle of an arrow", "bend it; back onto the line: straight; b: forget the bend" },
	{ "Alt while drawing an arrow", "it sticks to nothing" },
	{ "[  ]   <  >",             "stroke width, text size" },
	{ "g",                       "grid and snapping (hold Alt: no snapping)" },
	{ "Shift while drawing",     "square, circle, lines at 15 degrees" },
	{ "arrows, Shift+arrows",    "move the selection" },
	{ "Ctrl+c x v d a",          "copy cut paste duplicate select-all (system clipboard)" },
	{ "Ctrl+z  Ctrl+Shift+z",    "undo, redo" },
	{ "Ctrl+]  Ctrl+[",          "to the front, to the back" },
	{ "Ctrl+e  Ctrl+Shift+e  Ctrl+p", "export PNG, SVG, PDF next to the file" },
	{ "scroll, space/middle drag", "move around" },
	{ "Ctrl+scroll  Ctrl+= - 0", "zoom, 100%" },
	{ "!",                       "fit everything" },
	{ "Ctrl+q",                  "quit (every change is saved at once)" },
};
