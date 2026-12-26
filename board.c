/*
 * board - a whiteboard for Wayland: boxes, ellipses, diamonds, arrows
 * that stick to them (flowcharts), lines, pen and text, on an endless
 * canvas. Plain C on wayland-client, cairo, pango and xkbcommon.
 *
 * board [file]                      without a file: $XDG_DATA_HOME/board/board.board
 * board export file out.png|svg|pdf  draw it without a window
 * board check file                   say what is wrong with it
 *
 * A file is open in one window only: starting board on it again brings
 * that window up. Files that are not boards are refused, never replaced.
 *
 * Every change is written to the file at once. The file is plain text,
 * one element per line (see README). Colours come from
 * ~/.config/board/colors and are read again on SIGUSR1. Keys and
 * everything else: config.h.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <cairo.h>
#include <cairo-pdf.h>
#include <cairo-svg.h>
#include <pango/pangocairo.h>
#include <wayland-client.h>
#include <wayland-cursor.h>
#include <xkbcommon/xkbcommon.h>

#include "xdg-activation-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#define LEN(a)    (sizeof(a) / sizeof((a)[0]))
#undef MAX
#undef MIN
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define MIN(a, b) ((a) < (b) ? (a) : (b))

#define BTN_LEFT   0x110
#define BTN_RIGHT  0x111
#define BTN_MIDDLE 0x112

enum { CTRL = 1, SHIFT = 2, ALT = 4 };
enum { T_SELECT, T_RECT, T_ELLIPSE, T_DIAMOND, T_ARROW, T_LINE, T_PEN, T_TEXT, T_ERASE, NTOOLS };
enum { K_RECT, K_ELLIPSE, K_DIAMOND, K_ARROW, K_LINE, K_PEN, K_TEXT, NKINDS };
#define NINKS 8
#define FILL_PANEL NINKS /* fill: -1 none, 0..7 tinted ink, 8 opaque panel */
#define NAME_MAX_LEN 64 /* bytes in a name */
#define NDOTS 16        /* the most points an arrow can stick to on one shape (see dots) */
#define LINEPTS 33      /* the most points of an arrow's path: a curve is drawn through 33 */
enum { R_STRAIGHT, R_ELBOW, R_CURVE }; /* how an arrow runs: straight, right angles, curved */
enum { C_BG, C_PANEL, C_BORDER, C_DIM, C_TEXT, C_BRIGHT, C_ACCENT, C_INK0, NCOLORS = C_INK0 + NINKS };

typedef union { int i; double f; } Arg;
typedef struct {
	unsigned mods;
	xkb_keysym_t sym;
	void (*fn)(const Arg *);
	Arg arg;
} Key;

static void settool(const Arg *);
static void setink(const Arg *);
static void cyclefill(const Arg *);
static void cycledash(const Arg *);
static void cycleroute(const Arg *);
static void strokewidth(const Arg *);
static void fontsize(const Arg *);
static void togglegrid(const Arg *);
static void editsel(const Arg *);
static void delsel(const Arg *);
static void escape(const Arg *);
static void togglehelp(const Arg *);
static void nudge(const Arg *);
static void flow(const Arg *);
static void undo(const Arg *);
static void redo(const Arg *);
static void copy(const Arg *);
static void cut(const Arg *);
static void paste(const Arg *);
static void duplicate(const Arg *);
static void selectall(const Arg *);
static void raisesel(const Arg *);
static void lowersel(const Arg *);
static void zoomkey(const Arg *);
static void fitview(const Arg *);
static void exportimg(const Arg *);
static void save(const Arg *);
static void quit(const Arg *);

#include "config.h"

static const char *kindname[NKINDS] = { "rect", "ellipse", "diamond", "arrow", "line", "pen", "text" };
static const char *colorname[NCOLORS] = {
	"background", "panel", "border", "dim", "text", "bright", "accent",
	"ink0", "ink1", "ink2", "ink3", "ink4", "ink5", "ink6", "ink7",
};

typedef struct { double x, y; } Pt;

typedef struct {
	int id, kind;
	int stroke, fill, width, dash, route; /* route: R_STRAIGHT, R_ELBOW, R_CURVE */
	double fsize;
	int a, b;           /* line/arrow ends stuck to these elements, 0 = free */
	int pa, pb;         /* which dot of a and b (1.., see dots), 0 = towards the centre */
	bool bent;          /* a curved arrow bent by hand: it goes through bendpt() */
	double bt, bs;      /* that point, along and across the line between the ends, in its lengths */
	double x, y, w, h;  /* shapes and text (text: measured) */
	Pt *pt;             /* lines, arrows: 2 points; pen: many */
	int npt, cap;
	char *text;         /* text, or the label of a shape or arrow */
	bool sel;
	char *name;         /* shapes and text: what arrows call them in the file */
	bool autoname;      /* made up, until the element gets a label */
	char *na, *nb;      /* while reading a file: names of the ends */
	int line;           /* while reading a file */
} Elem;

/* the document */
static Elem *els;
static int nels, capels, nextid = 1;
static char docpath[PATH_MAX + 16], colorspath[PATH_MAX];

/* history: snapshots of the whole document */
static char **hist;
static int nhist, hcur = -1;

/* look */
static double rgb[NCOLORS][3];
static char drawfont[128], uifont[128];
static cairo_font_options_t *canvas_fo;
static cairo_t *mcr; /* for measuring text */

/* view and state */
static double ox, oy, zoom = 1;
static int win_w = 1200, win_h = 800, scale = 1;
static int tool = T_SELECT;
static int cur_ink, cur_fill = -1, cur_wi, cur_dash, cur_route, cur_fi;
static bool grid_on, help_on, exporting, fitted;
static int edit_id;
static size_t caret;
static char *edit_before;
static int hover_bind;   /* the shape an arrow would stick to, lit up */
static int hover_dot = -1; /* its dot the arrow would take, 0: the centre, -1: none */
static char toast[256];
static long long toast_until;
static double mx, my;
static bool pointer_in, space_held;
static unsigned mods_now;

static struct {
	enum { D_NONE, D_PAN, D_CREATE, D_PEN, D_MOVE, D_RESIZE, D_ENDPOINT, D_BEND, D_BAND, D_ERASE } mode;
	Pt start, anchor, applied;
	double sx, sy;
	int id, handle;
	bool changed;
	uint32_t button;
} drag;
static uint32_t last_click_time;
static bool last_click_valid;
static double last_click_x, last_click_y;

/* toolbar hit boxes, filled when it is drawn */
static struct { double x, y, w, h; } tbtool[NTOOLS], tbink[NINKS], tbpanel;

/* wayland */
static struct wl_display *dpy;
static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct wl_seat *seat;
static struct xdg_wm_base *wm;
static struct xdg_activation_v1 *activation;
static struct wl_surface *surf;
static struct xdg_surface *xsurf;
static struct xdg_toplevel *top;
static struct wl_pointer *ptr;
static struct wl_keyboard *kbd;
static struct wl_cursor_theme *ctheme;
static struct wl_surface *csurf;
static int ctheme_scale;
static const char *cur_cursor;
static uint32_t ptr_serial;
static int comp_ver;
static bool configured, frame_pending, need_redraw, running = true;

static struct xkb_context *xctx;
static struct xkb_keymap *xkm;
static struct xkb_state *xst;
static int rep_rate = 25, rep_delay = 600;
static uint32_t rep_key;
static long long rep_next;

typedef struct {
	struct wl_buffer *wb;
	void *data;
	size_t size;
	int w, h;
	bool busy;
	cairo_surface_t *cs;
} Buf;
static Buf bufs[2];

/* ---------------------------------------------------------------- util */

static void
die(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fputs("board: ", stderr);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	exit(1);
}

static void *
xrealloc(void *p, size_t n)
{
	if (!(p = realloc(p, n)))
		die("out of memory");
	return p;
}

static char *
xstrdup(const char *s)
{
	char *d = strdup(s ? s : "");
	if (!d)
		die("out of memory");
	return d;
}

static long long
now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

static void
redraw(void)
{
	need_redraw = true;
}

static void
notify(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(toast, sizeof toast, fmt, ap);
	va_end(ap);
	toast_until = now_ms() + 2500;
	redraw();
}

static void
mkdirs(const char *path)
{
	char buf[sizeof docpath];
	snprintf(buf, sizeof buf, "%s", path);
	for (char *p = buf + 1; *p; p++) {
		if (*p != '/')
			continue;
		*p = 0;
		mkdir(buf, 0755);
		*p = '/';
	}
}

static char *
readfile(const char *path)
{
	FILE *f = fopen(path, "r");
	char *s = NULL;
	size_t len = 0, cap = 0, n;
	if (!f)
		return NULL;
	do {
		errno = 0;
		if (cap - len < 4096)
			s = xrealloc(s, cap = cap ? cap * 2 : 8192);
		n = fread(s + len, 1, cap - len - 1, f);
		len += n;
	} while (n > 0);
	if (ferror(f)) { /* a directory, a disk error */
		int err = errno;
		free(s);
		fclose(f);
		errno = err ? err : EIO;
		return NULL;
	}
	s[len] = 0;
	fclose(f);
	if (strlen(s) != len) { /* binary: we would see only a part of it */
		free(s);
		errno = EILSEQ;
		return NULL;
	}
	return s;
}

/* -------------------------------------------------------------- colours */

static int
parsehex(const char *s, double c[3])
{
	unsigned v;
	char hex[7];
	if (*s == '#')
		s++;
	if (strlen(s) < 6)
		return -1;
	memcpy(hex, s, 6);
	hex[6] = 0;
	if (strspn(hex, "0123456789abcdefABCDEF") != 6 || sscanf(hex, "%x", &v) != 1)
		return -1;
	c[0] = ((v >> 16) & 0xff) / 255.0;
	c[1] = ((v >> 8) & 0xff) / 255.0;
	c[2] = (v & 0xff) / 255.0;
	return 0;
}

static void
loadcolors(void)
{
	char line[512];
	FILE *f;

	for (int i = 0; i < NCOLORS; i++)
		parsehex(colors[i], rgb[i]);
	snprintf(drawfont, sizeof drawfont, "%s", font_draw);
	snprintf(uifont, sizeof uifont, "%s", font_ui);
	if (!(f = fopen(colorspath, "r")))
		return;
	while (fgets(line, sizeof line, f)) {
		char *p = line, *name, *val, *e;
		while (*p == ' ' || *p == '\t')
			p++;
		if (*p == '#' || *p == '\n' || !*p)
			continue;
		name = p;
		while (*p && *p != ' ' && *p != '\t' && *p != '=')
			p++;
		if (!*p)
			continue;
		*p++ = 0;
		while (*p == ' ' || *p == '\t' || *p == '=')
			p++;
		val = p;
		e = val + strlen(val);
		while (e > val && (e[-1] == '\n' || e[-1] == ' ' || e[-1] == '\t' || e[-1] == '"'))
			*--e = 0;
		if (*val == '"')
			val++;
		if (!strcmp(name, "font"))
			snprintf(drawfont, sizeof drawfont, "%s", val);
		else if (!strcmp(name, "uifont"))
			snprintf(uifont, sizeof uifont, "%s", val);
		else
			for (int i = 0; i < NCOLORS; i++)
				if (!strcmp(name, colorname[i]))
					parsehex(val, rgb[i]);
	}
	fclose(f);
}

static void
ink(cairo_t *cr, int c, double a)
{
	cairo_set_source_rgba(cr, rgb[c][0], rgb[c][1], rgb[c][2], a);
}

/* ------------------------------------------------------------ geometry */

static Pt
P(double x, double y)
{
	return (Pt){ x, y };
}

static double
dist(Pt a, Pt b)
{
	return hypot(a.x - b.x, a.y - b.y);
}

static double
segdist(Pt p, Pt a, Pt b)
{
	double dx = b.x - a.x, dy = b.y - a.y, l2 = dx * dx + dy * dy, t;
	if (l2 < 1e-9)
		return dist(p, a);
	t = ((p.x - a.x) * dx + (p.y - a.y) * dy) / l2;
	t = t < 0 ? 0 : t > 1 ? 1 : t;
	return dist(p, P(a.x + t * dx, a.y + t * dy));
}

static Pt
s2w(double sx, double sy)
{
	return P(sx / zoom + ox, sy / zoom + oy);
}

static Pt
w2s(Pt p)
{
	return P((p.x - ox) * zoom, (p.y - oy) * zoom);
}

static double
snapv(double v)
{
	if (!grid_on || (mods_now & ALT))
		return v;
	return round(v / grid_size) * grid_size;
}

static Pt
snap(Pt p)
{
	return P(snapv(p.x), snapv(p.y));
}

static bool isshape(int k) { return k == K_RECT || k == K_ELLIPSE || k == K_DIAMOND; }
static bool isline(int k) { return k == K_ARROW || k == K_LINE; }
static bool bindable(const Elem *e) { return isshape(e->kind) || e->kind == K_TEXT; }

/* ------------------------------------------------------------ elements */

static Elem *
byid(int id)
{
	for (int i = 0; id && i < nels; i++)
		if (els[i].id == id)
			return &els[i];
	return NULL;
}

static bool
nametaken(const char *n, const Elem *except)
{
	for (int i = 0; i < nels; i++)
		if (&els[i] != except && els[i].name && !strcmp(els[i].name, n))
			return true;
	return false;
}

/* base, or base-2, base-3...: shortened at a whole letter so that the
 * name stays within NAME_MAX_LEN */
static void
setname(Elem *e, const char *base)
{
	char buf[NAME_MAX_LEN + 1], suf[16] = "";
	for (int i = 1; i == 1 || nametaken(buf, e); i++) {
		size_t n = strlen(base), k = i > 1 ? (size_t)snprintf(suf, sizeof suf, "-%d", i) : 0;
		if (n > NAME_MAX_LEN - k)
			for (n = NAME_MAX_LEN - k; n > 0 && ((unsigned char)base[n] & 0xc0) == 0x80; n--)
				;
		snprintf(buf, sizeof buf, "%.*s%s", (int)n, base, suf);
	}
	free(e->name);
	e->name = xstrdup(buf);
}

static Elem *
newelem(int kind)
{
	Elem *e;
	if (nels == capels)
		els = xrealloc(els, (capels = capels ? capels * 2 : 64) * sizeof *els);
	e = &els[nels++];
	memset(e, 0, sizeof *e);
	e->id = nextid++;
	e->kind = kind;
	e->stroke = cur_ink;
	e->fill = isshape(kind) ? cur_fill : -1;
	e->width = widths[cur_wi];
	e->dash = kind == K_PEN || kind == K_TEXT ? 0 : cur_dash;
	e->route = cur_route;
	e->fsize = fsizes[cur_fi];
	e->text = xstrdup("");
	if (isshape(kind) || kind == K_TEXT) {
		/* random, so that two git branches do not make the same name */
		char buf[32];
		guint32 r = g_random_int_range(0, 36 * 36 * 36 * 36);
		int n = snprintf(buf, sizeof buf, "%s-", kindname[kind]);
		for (int i = 0; i < 4; i++, r /= 36)
			buf[n++] = "0123456789abcdefghijklmnopqrstuvwxyz"[r % 36];
		buf[n] = 0;
		setname(e, buf);
		e->autoname = true;
	}
	return e;
}

static void
addpt(Elem *e, Pt p)
{
	if (e->npt == e->cap)
		e->pt = xrealloc(e->pt, (e->cap = e->cap ? e->cap * 2 : 8) * sizeof *e->pt);
	e->pt[e->npt++] = p;
}

static void
freeelem(Elem *e)
{
	free(e->pt);
	free(e->text);
	free(e->name);
	free(e->na);
	free(e->nb);
}

static void
delete_at(int i)
{
	int id = els[i].id;
	freeelem(&els[i]);
	memmove(&els[i], &els[i + 1], (nels - i - 1) * sizeof *els);
	nels--;
	for (int j = 0; j < nels; j++) {
		if (els[j].a == id)
			els[j].a = 0;
		if (els[j].b == id)
			els[j].b = 0;
	}
	if (edit_id == id)
		edit_id = 0;
}

static int
nsel(void)
{
	int n = 0;
	for (int i = 0; i < nels; i++)
		n += els[i].sel;
	return n;
}

static Elem *
firstsel(void)
{
	for (int i = 0; i < nels; i++)
		if (els[i].sel)
			return &els[i];
	return NULL;
}

static void
selnone(void)
{
	for (int i = 0; i < nels; i++)
		els[i].sel = false;
}

static Elem *byid(int id);
static Pt center(const Elem *e);
#define BOARD_PT
#include "arrows.h"
static bool newroute(const Elem *e, Route *r);
static bool labelbox(const Elem *e, double *x, double *y, double *w, double *h);

static Pt
unit(Pt v)
{
	double l = hypot(v.x, v.y);
	return l < 1e-9 ? P(0, 0) : P(v.x / l, v.y / l);
}

/*
 * The dots an arrow can stick to, numbered from 1 in the file, and the way
 * each faces (out of the shape, an arrow leaves along it). Rectangles:
 * the corners and three on each side, so that several arrows can come in
 * and go out of one side side by side; clockwise from the top left.
 * Diamonds: the corners and the middle of each side; ellipses: every
 * eighth of the way round; both clockwise from the top. Text: the middle
 * of each side.
 */
static int
dots(const Elem *s, Pt *p, Pt *n)
{
	double x = s->x, y = s->y, w = s->w, h = s->h, cx = x + w / 2, cy = y + h / 2;
	int k = 0;

	if (s->kind == K_RECT) {
		Pt c[4] = { P(x, y), P(x + w, y), P(x + w, y + h), P(x, y + h) };
		Pt out[4] = { P(0, -1), P(1, 0), P(0, 1), P(-1, 0) };
		for (int i = 0; i < 4; i++) {
			Pt a = c[i], b = c[(i + 1) % 4], before = out[(i + 3) % 4];
			/* the corner, then a quarter, a half, three quarters along */
			for (int j = 0; j < 4; j++) {
				p[k] = P(a.x + (b.x - a.x) * j / 4, a.y + (b.y - a.y) * j / 4);
				n[k] = j ? out[i] : unit(P(out[i].x + before.x, out[i].y + before.y));
				k++;
			}
		}
	} else if (s->kind == K_DIAMOND) {
		Pt c[4] = { P(cx, y), P(x + w, cy), P(cx, y + h), P(x, cy) };
		Pt out[4] = { P(0, -1), P(1, 0), P(0, 1), P(-1, 0) };
		for (int i = 0; i < 4; i++) {
			Pt a = c[i], b = c[(i + 1) % 4];
			p[k] = a;
			n[k++] = out[i];
			p[k] = P((a.x + b.x) / 2, (a.y + b.y) / 2);
			n[k++] = unit(P(b.y - a.y, a.x - b.x)); /* across the side, outwards */
		}
	} else if (s->kind == K_ELLIPSE) {
		for (int i = 0; i < 8; i++) {
			double t = -M_PI / 2 + i * M_PI / 4;
			p[k] = P(cx + w / 2 * cos(t), cy + h / 2 * sin(t));
			n[k++] = unit(P(cos(t) / MAX(w, 1), sin(t) / MAX(h, 1)));
		}
	} else if (s->kind == K_TEXT) {
		Pt m[4] = { P(cx, y), P(x + w, cy), P(cx, y + h), P(x, cy) };
		Pt out[4] = { P(0, -1), P(1, 0), P(0, 1), P(-1, 0) };
		for (int i = 0; i < 4; i++) {
			p[k] = m[i];
			n[k++] = out[i];
		}
	}
	return k;
}

/* dot k (from 1) of s and the way it faces; 0 or one s has not: the centre */
static Pt
dot(const Elem *s, int k, Pt *n)
{
	Pt p[NDOTS], nn[NDOTS];
	int cnt = dots(s, p, nn);
	if (k < 1 || k > cnt) {
		if (n)
			*n = P(0, 0);
		return center(s);
	}
	if (n)
		*n = nn[k - 1];
	return p[k - 1];
}

/* where the path leaves end k (0: a, 1: b) of e and which way: out of the
 * shape it sticks to; a free end has no way, (0,0) */
static Pt
endway(const Elem *e, int k, Pt *at)
{
	const Elem *s = byid(k ? e->b : e->a);
	int d = k ? e->pb : e->pa;
	Pt n, c;
	*at = e->pt[k];
	if (!s)
		return P(0, 0);
	if (d) {
		dot(s, d, &n);
		return n;
	}
	c = center(s);
	return unit(P(e->pt[k].x - c.x, e->pt[k].y - c.y));
}

/* a right-angle path runs along x or y: the axis of the way n, or for a
 * slanting one (a corner) the axis that goes more towards the other end;
 * a free end goes towards the other end */
static Pt
axisway(Pt n, Pt from, Pt to)
{
	Pt d = P(to.x - from.x, to.y - from.y);
	double sx = n.x > 0 ? 1 : -1, sy = n.y > 0 ? 1 : -1;
	if (n.x == 0 && n.y == 0)
		return fabs(d.x) >= fabs(d.y) ? P(d.x >= 0 ? 1 : -1, 0) : P(0, d.y >= 0 ? 1 : -1);
	if (fabs(n.x) > 0.92)
		return P(sx, 0);
	if (fabs(n.y) > 0.92)
		return P(0, sy);
	return d.x * sx >= d.y * sy ? P(sx, 0) : P(0, sy);
}

/*
 * A right-angle path from a, leaving along u, to b, which it reaches
 * coming along -v (u and v point out of the shapes, along x or y). ma and
 * mb: how far it first goes straight out of each shape.
 */
static int
elbowroute(Pt a, Pt u, double ma, Pt b, Pt v, double mb, Pt *q)
{
	Pt sa = P(a.x + u.x * ma, a.y + u.y * ma), sb = P(b.x + v.x * mb, b.y + v.y * mb);
	int n = 0;

	q[n++] = a;
	if (u.x != 0 && v.x != 0) {
		if ((b.x - a.x) * u.x > 0 && (a.x - b.x) * v.x > 0) {
			/* facing each other: turn half way */
			double m = (a.x + b.x) / 2;
			q[n++] = P(m, a.y);
			q[n++] = P(m, b.y);
		} else if (u.x == v.x) {
			/* both out the same side: round the outer one */
			double x = u.x > 0 ? MAX(sa.x, sb.x) : MIN(sa.x, sb.x);
			q[n++] = P(x, a.y);
			q[n++] = P(x, b.y);
		} else {
			/* back to back: out of each, across half way between */
			double m = (a.y + b.y) / 2;
			q[n++] = sa;
			q[n++] = P(sa.x, m);
			q[n++] = P(sb.x, m);
			q[n++] = sb;
		}
	} else if (u.y != 0 && v.y != 0) {
		if ((b.y - a.y) * u.y > 0 && (a.y - b.y) * v.y > 0) {
			double m = (a.y + b.y) / 2;
			q[n++] = P(a.x, m);
			q[n++] = P(b.x, m);
		} else if (u.y == v.y) {
			double y = u.y > 0 ? MAX(sa.y, sb.y) : MIN(sa.y, sb.y);
			q[n++] = P(a.x, y);
			q[n++] = P(b.x, y);
		} else {
			double m = (a.x + b.x) / 2;
			q[n++] = sa;
			q[n++] = P(m, sa.y);
			q[n++] = P(m, sb.y);
			q[n++] = sb;
		}
	} else if (u.x != 0) {
		/* out sideways, in from above or below: one corner if it lies
		 * ahead of both ends, else out of each and across */
		Pt c = P(b.x, a.y);
		if ((c.x - a.x) * u.x > 0 && (c.y - b.y) * v.y > 0) {
			q[n++] = c;
		} else {
			q[n++] = sa;
			q[n++] = P(sa.x, sb.y);
			q[n++] = sb;
		}
	} else {
		Pt c = P(a.x, b.y);
		if ((c.y - a.y) * u.y > 0 && (c.x - b.x) * v.x > 0) {
			q[n++] = c;
		} else {
			q[n++] = sa;
			q[n++] = P(sb.x, sa.y);
			q[n++] = sb;
		}
	}
	q[n++] = b;

	/* drop points that repeat or lie in the middle of a straight run */
	{
		int m = 0;
		for (int i = 0; i < n; i++) {
			if (m && dist(q[m - 1], q[i]) < 1e-6)
				continue;
			if (m >= 2 && ((fabs(q[m - 2].x - q[m - 1].x) < 1e-6 && fabs(q[m - 1].x - q[i].x) < 1e-6) ||
			               (fabs(q[m - 2].y - q[m - 1].y) < 1e-6 && fabs(q[m - 1].y - q[i].y) < 1e-6)))
				m--;
			q[m++] = q[i];
		}
		if (m < 2)
			q[m++] = q[0];
		n = m;
	}
	return n;
}

/* the line a bend is measured from: between the dots the ends stick to
 * (the centres, if they aim there) or the free ends */
static void
chord(const Elem *e, Pt *a, Pt *b)
{
	const Elem *A = byid(e->a), *B = byid(e->b);
	*a = A ? dot(A, e->pa, NULL) : e->pt[0];
	*b = B ? dot(B, e->pb, NULL) : e->pt[1];
}

/* the point a hand-bent arrow goes through; it moves and turns with the
 * shapes, so the bend keeps its look */
static Pt
bendpt(const Elem *e)
{
	Pt a, b;
	double dx, dy;
	chord(e, &a, &b);
	dx = b.x - a.x;
	dy = b.y - a.y;
	return P(a.x + dx * e->bt - dy * e->bs, a.y + dy * e->bt + dx * e->bs);
}

/* a curved arrow: a Bezier that leaves each shape straight out of it and
 * bends more the longer it is; bent by hand, the curve through bendpt()
 * (as in Freeform). c[0] and c[3] are the ends */
static void
curve(const Elem *e, Pt c[4])
{
	Pt u = endway(e, 0, &c[0]), v = endway(e, 1, &c[3]);
	double k = MIN(dist(c[0], c[3]) * 0.45, 240);
	Route r;
	if (!e->bent && newroute(e, &r) && r.kind != ELBOW) {
		for (int i = 0; i < 4; i++)
			c[i] = r.kind == CURVED ? r.p[i] : lerp(r.p[0], r.p[1], i / 3.0);
		return;
	}
	if (e->bent) {
		/* one control point m, so that the middle of the curve is at bendpt */
		Pt t = bendpt(e), m = P(2 * t.x - (c[0].x + c[3].x) / 2, 2 * t.y - (c[0].y + c[3].y) / 2);
		c[1] = P(c[0].x + (m.x - c[0].x) * 2 / 3, c[0].y + (m.y - c[0].y) * 2 / 3);
		c[2] = P(c[3].x + (m.x - c[3].x) * 2 / 3, c[3].y + (m.y - c[3].y) * 2 / 3);
		return;
	}
	c[1] = P(c[0].x + u.x * k, c[0].y + u.y * k);
	c[2] = P(c[3].x + v.x * k, c[3].y + v.y * k);
}

/* the points an arrow or line is drawn through (at most LINEPTS) */
static int
linepath(const Elem *e, Pt *q)
{
	Pt a, b, u, v, c[4];
	const Elem *A = byid(e->a), *B = byid(e->b);
	Route r;

	if (newroute(e, &r)) {
		memcpy(q, r.f, r.nf * sizeof *q);
		return r.nf;
	}
	if (e->route == R_CURVE) {
		curve(e, c);
		for (int i = 0; i < LINEPTS; i++) {
			double t = (double)i / (LINEPTS - 1), s = 1 - t;
			q[i] = P(s * s * s * c[0].x + 3 * s * s * t * c[1].x + 3 * s * t * t * c[2].x + t * t * t * c[3].x,
			         s * s * s * c[0].y + 3 * s * s * t * c[1].y + 3 * s * t * t * c[2].y + t * t * t * c[3].y);
		}
		return LINEPTS;
	}
	u = endway(e, 0, &a);
	v = endway(e, 1, &b);
	if (e->route != R_ELBOW) {
		q[0] = a;
		q[1] = b;
		return 2;
	}
	u = axisway(u, a, b);
	v = axisway(v, b, a);
	/* from a corner dot the path leaves along one axis, the gap too */
	if (A && e->pa) {
		Pt d = dot(A, e->pa, NULL);
		a = P(d.x + u.x * arrow_gap, d.y + u.y * arrow_gap);
	}
	if (B && e->pb) {
		Pt d = dot(B, e->pb, NULL);
		b = P(d.x + v.x * arrow_gap, d.y + v.y * arrow_gap);
	}
	return elbowroute(a, u, A ? elbow_out : 0, b, v, B ? elbow_out : 0, q);
}

static int
ndots(const Elem *s)
{
	Pt p[NDOTS], n[NDOTS];
	return dots(s, p, n);
}

static void
bbox(const Elem *e, double *x0, double *y0, double *x1, double *y1)
{
	if (isline(e->kind)) {
		/* the path, with the bends of curved and right-angle arrows */
		Pt q[LINEPTS];
		int n = linepath(e, q);
		*x0 = *y0 = INFINITY;
		*x1 = *y1 = -INFINITY;
		for (int i = 0; i < n; i++) {
			*x0 = MIN(*x0, q[i].x);
			*y0 = MIN(*y0, q[i].y);
			*x1 = MAX(*x1, q[i].x);
			*y1 = MAX(*y1, q[i].y);
		}
		return;
	}
	if (e->kind == K_PEN) {
		*x0 = *y0 = INFINITY;
		*x1 = *y1 = -INFINITY;
		for (int i = 0; i < e->npt; i++) {
			*x0 = MIN(*x0, e->pt[i].x);
			*y0 = MIN(*y0, e->pt[i].y);
			*x1 = MAX(*x1, e->pt[i].x);
			*y1 = MAX(*y1, e->pt[i].y);
		}
		if (e->npt == 0)
			*x0 = *y0 = *x1 = *y1 = 0;
		return;
	}
	*x0 = e->x;
	*y0 = e->y;
	*x1 = e->x + e->w;
	*y1 = e->y + e->h;
}

static Pt
center(const Elem *e)
{
	return P(e->x + e->w / 2, e->y + e->h / 2);
}

/* where the line from the centre of s towards t leaves s, plus gap */
static Pt
edgept(const Elem *s, Pt t, double gap)
{
	Pt c = center(s);
	double dx = t.x - c.x, dy = t.y - c.y, len = hypot(dx, dy);
	double hw = MAX(s->w / 2, 1), hh = MAX(s->h / 2, 1), k;
	if (len < 1e-6)
		return c;
	switch (s->kind) {
	case K_ELLIPSE:
		k = 1 / sqrt((dx / hw) * (dx / hw) + (dy / hh) * (dy / hh));
		break;
	case K_DIAMOND:
		k = 1 / (fabs(dx) / hw + fabs(dy) / hh);
		break;
	default:
		k = MIN(dx != 0 ? hw / fabs(dx) : 1e9, dy != 0 ? hh / fabs(dy) : 1e9);
	}
	k += gap / len;
	return P(c.x + dx * k, c.y + dy * k);
}

/* right-angle arrows leave from the middle of a side */
static Pt
sidept(const Elem *s, Pt t, double gap)
{
	Pt c = center(s);
	double dx = t.x - c.x, dy = t.y - c.y;
	if (fabs(dx) >= fabs(dy))
		return P(dx >= 0 ? s->x + s->w + gap : s->x - gap, c.y);
	return P(c.x, dy >= 0 ? s->y + s->h + gap : s->y - gap);
}

static void
relayout_one(Elem *e)
{
	Elem *A, *B;
	Pt ta, tb, n;
	if (!isline(e->kind) || e->npt < 2)
		return;
	if (e->a == e->b)
		e->b = 0;
	A = byid(e->a);
	B = byid(e->b);
	if (A && !bindable(A))
		A = NULL, e->a = 0;
	if (B && !bindable(B))
		B = NULL, e->b = 0;
	if (!A)
		e->pa = 0; /* a dot of nothing */
	if (!B)
		e->pb = 0;
	{
		Route r;
		if (newroute(e, &r)) {
			e->pt[0] = r.f[0];
			e->pt[1] = r.f[r.nf - 1];
			return;
		}
	}
	/* an end towards the centre aims at the other end's dot, or centre */
	ta = B ? dot(B, e->pb, NULL) : e->pt[1];
	tb = A ? dot(A, e->pa, NULL) : e->pt[0];
	if (e->bent && e->route == R_CURVE)
		ta = tb = bendpt(e); /* a bent arrow leaves towards its bend */
	if (A && e->pa) {
		Pt d = dot(A, e->pa, &n);
		e->pt[0] = P(d.x + n.x * arrow_gap, d.y + n.y * arrow_gap);
	} else if (A) {
		e->pt[0] = e->route == R_ELBOW ? sidept(A, ta, arrow_gap) : edgept(A, ta, arrow_gap);
	}
	if (B && e->pb) {
		Pt d = dot(B, e->pb, &n);
		e->pt[1] = P(d.x + n.x * arrow_gap, d.y + n.y * arrow_gap);
	} else if (B) {
		e->pt[1] = e->route == R_ELBOW ? sidept(B, tb, arrow_gap) : edgept(B, tb, arrow_gap);
	}
}

/* two arrows between the same shapes, both towards the centres: they run
 * side by side. One bent by hand is out of the way: it does not count */
static bool
twin(const Elem *e, const Elem *s)
{
	return isline(s->kind) && !(s->bent && s->route == R_CURVE) && e->a && e->b && !e->pa && !e->pb && !s->pa && !s->pb &&
	       ((s->a == e->a && s->b == e->b) || (s->a == e->b && s->b == e->a));
}

/* The path from arrows.h. false: free lines and arrows bent by hand, which
 * keep the code they have. */
static bool
newroute(const Elem *e, Route *r)
{
	static const int kinds[] = { [R_STRAIGHT] = STRAIGHT, [R_ELBOW] = ELBOW, [R_CURVE] = CURVED };
	static Box *bx;
	static int cap;
	int n = 0, k = 0, twins = 0;
	End end[2] = { { .at = AUTO, .p = e->pt[0] }, { .at = AUTO, .p = e->pt[1] } };

	if ((!e->a && !e->b) || (e->bent && e->route == R_CURVE))
		return false;
	if (cap < nels)
		bx = xrealloc(bx, (cap = nels + 64) * sizeof *bx);
	for (int i = 0; i < nels; i++) {
		const Elem *s = &els[i];
		if (twin(e, s)) {
			if (s == e)
				k = twins;
			twins++;
		}
		if (!bindable(s))
			continue;
		bx[n] = (Box){ s->kind == K_ELLIPSE ? SH_ELLIPSE : s->kind == K_DIAMOND ? SH_DIAMOND : SH_RECT, s->x, s->y, s->w, s->h };
		for (int j = 0; j < 2; j++)
			if (s->id == (j ? e->b : e->a)) {
				int d = j ? e->pb : e->pa;
				end[j].box = &bx[n];
				if (d) { /* a dot is a POINT */
					Pt p = dot(s, d, NULL);
					end[j].at = POINT;
					end[j].u = (p.x - s->x) / MAX(s->w, 1);
					end[j].v = (p.y - s->y) / MAX(s->h, 1);
				}
			}
		n++;
	}
	route(&end[0], &end[1], kinds[e->route], 0, twins > 1 ? (k - (twins - 1) / 2.0) * 28 : 0, bx, n, r);
	return true;
}

static void
relayout(void)
{
	for (int i = 0; i < nels; i++)
		relayout_one(&els[i]);
}

static bool
hit(const Elem *e, Pt p, double tol)
{
	Pt c = center(e), q[LINEPTS];
	double u, v;
	int n;

	switch (e->kind) {
	case K_RECT:
	case K_TEXT:
		return p.x >= e->x - tol && p.x <= e->x + e->w + tol &&
		       p.y >= e->y - tol && p.y <= e->y + e->h + tol;
	case K_ELLIPSE:
		u = (p.x - c.x) / (e->w / 2 + tol);
		v = (p.y - c.y) / (e->h / 2 + tol);
		return u * u + v * v <= 1;
	case K_DIAMOND:
		u = (p.x - c.x) / (e->w / 2 + tol);
		v = (p.y - c.y) / (e->h / 2 + tol);
		return fabs(u) + fabs(v) <= 1;
	case K_ARROW:
	case K_LINE:
		n = linepath(e, q);
		for (int i = 0; i + 1 < n; i++)
			if (segdist(p, q[i], q[i + 1]) <= tol + e->width / 2.0)
				return true;
		if (*e->text) {
			double x, y, w, h;
			labelbox(e, &x, &y, &w, &h);
			return p.x > x - 4 && p.x < x + w + 4 && p.y > y && p.y < y + h;
		}
		return false;
	case K_PEN:
		if (e->npt == 1)
			return dist(p, e->pt[0]) <= tol + e->width;
		for (int i = 0; i + 1 < e->npt; i++)
			if (segdist(p, e->pt[i], e->pt[i + 1]) <= tol + e->width / 2.0)
				return true;
		return false;
	}
	return false;
}

static int
topmost(Pt p, bool onlybindable, int exclude)
{
	double tol = hit_px / zoom;
	for (int i = nels - 1; i >= 0; i--) {
		if (els[i].id == exclude || (onlybindable && !bindable(&els[i])))
			continue;
		if (hit(&els[i], p, tol))
			return els[i].id;
	}
	return 0;
}

/* the dot of s within dot_px of p (from 1), or 0 */
static int
near_dot(const Elem *s, Pt p)
{
	Pt d[NDOTS], n[NDOTS];
	int cnt = dots(s, d, n), best = 0;
	double bd = dot_px / zoom;
	for (int i = 0; i < cnt; i++)
		if (dist(p, d[i]) <= bd) {
			bd = dist(p, d[i]);
			best = i + 1;
		}
	return best;
}

/*
 * Where an arrow end at p sticks to s: a dot near the pointer; inside,
 * the middle of the shape means towards its centre (0), elsewhere the
 * nearest dot. -1: p is not on s.
 */
static int
stick(const Elem *s, Pt p)
{
	Pt d[NDOTS], n[NDOTS], c = center(s);
	int cnt = dots(s, d, n), best = 0;
	double bd = INFINITY, u, v;
	bool middle;
	if ((best = near_dot(s, p)))
		return best;
	if (!hit(s, p, hit_px / zoom))
		return -1;
	u = (p.x - c.x) / MAX(s->w / 2, 1);
	v = (p.y - c.y) / MAX(s->h / 2, 1);
	if (s->kind == K_ELLIPSE)
		middle = u * u + v * v < 0.25;
	else if (s->kind == K_DIAMOND)
		middle = fabs(u) + fabs(v) < 0.5;
	else
		middle = fabs(u) < 0.5 && fabs(v) < 0.5;
	if (middle)
		return 0;
	for (int i = 0; i < cnt; i++)
		if (dist(p, d[i]) < bd) {
			bd = dist(p, d[i]);
			best = i + 1;
		}
	return best;
}

/* the shape an arrow end at p sticks to, the top one first, and its dot
 * in *k (see stick); 0: none. Alt: an end that sticks to nothing */
static int
bind_at(Pt p, int exclude, int *k)
{
	*k = 0;
	if (mods_now & ALT)
		return 0;
	for (int i = nels - 1; i >= 0; i--) {
		if (els[i].id == exclude || !bindable(&els[i]))
			continue;
		if ((*k = stick(&els[i], p)) >= 0)
			return els[i].id;
	}
	*k = 0;
	return 0;
}

/* ---------------------------------------------------------------- text */

static PangoLayout *
elayout(cairo_t *cr, const Elem *e)
{
	PangoContext *ctx = pango_cairo_create_context(cr);
	PangoLayout *l;
	PangoFontDescription *fd = pango_font_description_from_string(drawfont);

	pango_cairo_context_set_font_options(ctx, canvas_fo);
	pango_context_set_round_glyph_positions(ctx, FALSE);
	l = pango_layout_new(ctx);
	g_object_unref(ctx);
	pango_font_description_set_absolute_size(fd, e->fsize * PANGO_SCALE);
	pango_layout_set_font_description(l, fd);
	pango_font_description_free(fd);
	pango_layout_set_text(l, e->text, -1);
	if (isshape(e->kind)) {
		pango_layout_set_width(l, (int)(MAX(e->w - 2 * label_pad, 10) * PANGO_SCALE));
		pango_layout_set_wrap(l, PANGO_WRAP_WORD_CHAR);
		pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
	} else if (isline(e->kind)) {
		pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
	}
	return l;
}

static void
lsize(PangoLayout *l, double *w, double *h)
{
	int iw, ih;
	pango_layout_get_size(l, &iw, &ih);
	*w = (double)iw / PANGO_SCALE;
	*h = (double)ih / PANGO_SCALE;
}

/* any arrow or line as a Route, for its label */
static void
pathof(const Elem *e, Route *r)
{
	if (newroute(e, r))
		return;
	r->nf = linepath(e, r->f);
	r->kind = e->route == R_ELBOW ? ELBOW : CURVED;
	r->len = 0;
	for (int i = 0; i + 1 < r->nf; i++)
		r->len += dist(r->f[i], r->f[i + 1]);
}

/* The label of an arrow or line. true: it is on the line, which is cut
 * under it; false: beside it. Of arrows side by side the outer ones have
 * theirs on the outside if there is no room between the lines, and the ones
 * in the middle have theirs one after another. */
static bool
labelbox(const Elem *e, double *x, double *y, double *w, double *h)
{
	PangoLayout *l = elayout(mcr, e);
	const Elem *prev = NULL, *next = NULL, *o;
	int k = -1, n = 0;
	bool on, bent = e->bent && e->route == R_CURVE;
	double room, need, ow, oh, s;
	Route r;
	Pt c, d, oc, od;

	lsize(l, w, h);
	g_object_unref(l);
	pathof(e, &r);
	for (int i = 0; i < nels && !bent; i++) {
		if (!twin(e, &els[i]))
			continue;
		if (&els[i] == e)
			k = n;
		else if (k < 0)
			prev = &els[i];
		else if (!next)
			next = &els[i];
		n++;
	}
	if (n < 2) {
		on = labelpos(&r, *w, *h, &c);
	} else if (prev && next) {
		s = (double)k / (n - 1);
		labelspot(&r, e->a < e->b ? s : 1 - s, &c, &d);
		on = true;
	} else {
		o = prev ? prev : next;
		room = labelspot(&r, 0.5, &c, &d);
		pathof(o, &r);
		labelspot(&r, 0.5, &oc, &od);
		s = (c.y - oc.y) * d.x - (c.x - oc.x) * d.y; /* across the line, from the twin */
		need = fabs(d.y) * *w / 2 + fabs(d.x) * *h / 2;
		on = room >= fabs(d.x) * *w + fabs(d.y) * *h + 50;
		if (*o->text) {
			l = elayout(mcr, o);
			lsize(l, &ow, &oh);
			g_object_unref(l);
			on = on && fabs(s) >= need + fabs(d.y) * ow / 2 + fabs(d.x) * oh / 2 + 2;
		} else {
			on = on && fabs(s) >= need + 4;
		}
		if (!on)
			c = along(c, P(-d.y, d.x), (s < 0 ? -1 : 1) * (need + 6));
	}
	*x = c.x - *w / 2;
	*y = c.y - *h / 2;
	return on;
}

static void
lorigin(PangoLayout *l, const Elem *e, double *x, double *y)
{
	double lw, lh;
	lsize(l, &lw, &lh);
	if (isshape(e->kind)) {
		*x = e->x + label_pad;
		*y = e->y + (e->h - lh) / 2;
	} else if (isline(e->kind)) {
		labelbox(e, x, y, &lw, &lh);
	} else {
		*x = e->x;
		*y = e->y;
	}
}

static void
measure(Elem *e)
{
	PangoLayout *l;
	if (e->kind != K_TEXT)
		return;
	l = elayout(mcr, e);
	lsize(l, &e->w, &e->h);
	e->w = MAX(e->w, e->fsize / 2);
	g_object_unref(l);
}

/* ------------------------------------------------------- file, history */

static void
puttext(FILE *f, const char *s)
{
	fputc('"', f);
	for (; *s; s++) {
		if (*s == '"' || *s == '\\')
			fputc('\\', f), fputc(*s, f);
		else if (*s == '\n')
			fputs("\\n", f);
		else if (*s == '\t')
			fputs("\\t", f);
		else
			fputc(*s, f);
	}
	fputc('"', f);
}

/* 100, 12.5, -3.25: as short as it goes, two digits at most */
static void
putnum(FILE *f, double v)
{
	char b[64], *p;
	snprintf(b, sizeof b, "%.2f", v);
	p = b + strlen(b) - 1;
	while (*p == '0')
		*p-- = 0;
	if (*p == '.')
		*p = 0;
	fputs(strcmp(b, "-0") ? b : "0", f);
}

static void
putpair(FILE *f, double a, char sep, double b)
{
	putnum(f, a);
	fputc(sep, f);
	putnum(f, b);
}

/* what a line of the file means when it does not say; part of the format */
enum { FMT_WIDTH = 2, FMT_FONT = 18, FMT_W = 160, FMT_H = 80 };

static char *
serialize(bool onlysel)
{
	char *buf = NULL;
	size_t len = 0;
	FILE *f = open_memstream(&buf, &len);
	if (!f)
		die("open_memstream: %s", strerror(errno));
	fputs("board 2\n", f);
	for (int i = 0; i < nels; i++) {
		const Elem *e = &els[i];
		if (onlysel && !e->sel)
			continue;
		fputs(kindname[e->kind], f);
		if (e->name)
			fprintf(f, " %s", e->name);
		if (isline(e->kind))
			for (int k = 0; k < 2; k++) {
				const Elem *t = byid(k ? e->b : e->a);
				fputs(k ? " -> " : " ", f);
				if (t && t->name && (!onlysel || t->sel)) {
					fputs(t->name, f);
					if (k ? e->pb : e->pa)
						fprintf(f, ":%d", k ? e->pb : e->pa); /* the dot */
				} else
					putpair(f, e->pt[k].x, ',', e->pt[k].y);
			}
		if (*e->text || e->kind == K_TEXT) {
			fputc(' ', f);
			puttext(f, e->text);
		}
		if (bindable(e)) {
			fputs(" at ", f);
			putpair(f, e->x, ',', e->y);
		}
		if (isshape(e->kind)) {
			fputs(" size ", f);
			putpair(f, e->w, 'x', e->h);
		}
		if (e->stroke)
			fprintf(f, " ink %d", e->stroke);
		if (e->fill == FILL_PANEL)
			fputs(" fill panel", f);
		else if (e->fill >= 0)
			fprintf(f, " fill %d", e->fill);
		if (e->width != FMT_WIDTH && e->kind != K_TEXT)
			fprintf(f, " width %d", e->width);
		if (e->fsize != FMT_FONT && e->kind != K_PEN) {
			fputs(" font ", f);
			putnum(f, e->fsize);
		}
		if (e->dash)
			fputs(e->dash == 1 ? " dashed" : " dotted", f);
		if (e->route == R_ELBOW && isline(e->kind))
			fputs(" elbow", f);
		if (e->route == R_CURVE && isline(e->kind))
			fputs(" curved", f);
		if (e->route == R_CURVE && e->bent && isline(e->kind))
			fprintf(f, " bend %.3f,%.3f", e->bt, e->bs);
		if (e->kind == K_PEN) {
			fputs(" path", f);
			for (int j = 0; j < e->npt; j++) {
				fputc(' ', f);
				putpair(f, e->pt[j].x, ',', e->pt[j].y);
			}
		}
		fputc('\n', f);
	}
	fclose(f);
	return buf;
}

static int
clampi(double v, int lo, int hi)
{
	return v < lo ? lo : v > hi ? hi : (int)v;
}

static bool
isname(const char *s)
{
	static const char *words[] = {
		"at", "size", "ink", "fill", "width", "font", "dashed", "dotted", "elbow", "curved", "bend", "path", "panel",
	};
	if ((!g_unichar_isalpha(g_utf8_get_char(s)) && *s != '_') || strlen(s) > NAME_MAX_LEN)
		return false;
	for (size_t i = 0; i < LEN(words); i++)
		if (!strcmp(s, words[i]))
			return false;
	for (; *s; s = g_utf8_next_char(s))
		if (!g_unichar_isalnum(g_utf8_get_char(s)) && *s != '_' && *s != '-')
			return false;
	return true;
}

/* the next word of the line, or a "text" (str is set); NULL at the end */
static char *
word(char **p, bool *str)
{
	char *s = *p, *d;
	while (*s == ' ' || *s == '\t' || *s == '\r')
		s++;
	*str = *s == '"';
	if (!*s)
		return *p = s, NULL;
	d = *p = s;
	if (!*str) {
		while (*s && *s != ' ' && *s != '\t' && *s != '\r')
			s++;
		if (*s)
			*s++ = 0;
		*p = s;
		return d;
	}
	*p = d = s;
	for (s++; *s && *s != '"'; s++) {
		if (*s == '\\' && s[1]) {
			s++;
			*d++ = *s == 'n' ? '\n' : *s == 't' ? '\t' : *s;
		} else {
			*d++ = *s;
		}
	}
	if (!*s)
		return *str = false, (char *)"\""; /* no closing quote */
	s++;
	*d = 0;
	d = *p;
	*p = s;
	return d;
}

/* strtod also takes 0x10, inf and nan: the file has only 12, -3.5, 1e3 */
static bool
decimal(const char *s, const char *end)
{
	return end > s && strspn(s, "0123456789.+-eE") >= (size_t)(end - s);
}

static bool
number(const char *s, double lo, double hi, double *v)
{
	char *q;
	if (!s || !*s)
		return false;
	*v = strtod(s, &q);
	return !*q && decimal(s, q) && *v >= lo && *v <= hi;
}

/* ink, fill, width: no fractions */
static bool
whole(const char *s, double lo, double hi, double *v)
{
	return number(s, lo, hi, v) && *v == floor(*v);
}

static bool
pair(const char *s, char sep, double lo, double *a, double *b)
{
	char *q;
	if (!s)
		return false;
	*a = strtod(s, &q);
	return decimal(s, q) && *q == sep && *a >= lo && *a <= 1e7 && number(q + 1, lo, 1e7, b);
}

static bool
endpoint(Elem *e, char *w, char **name, int *dot)
{
	Pt p = { 0, 0 };
	char *colon;
	double v;
	if (!w)
		return false;
	/* name:N, the N-th dot of that shape */
	if ((colon = strrchr(w, ':'))) {
		*colon = 0;
		if (!isname(w) || !whole(colon + 1, 1, NDOTS, &v))
			return false;
		*dot = (int)v;
	}
	if (isname(w))
		*name = xstrdup(w);
	else if (colon || !pair(w, ',', -1e7, &p.x, &p.y))
		return false;
	addpt(e, p);
	return true;
}

/* one line of a board 2 file; what is wrong with it, or NULL */
static const char *
readline2(char *p, int line)
{
	static char msg[256];
	bool str, at = false, first = true;
	char *w = word(&p, &str);
	int kind = -1;
	double v;
	Elem *e;

	if (!w)
		return NULL;
	for (int k = 0; k < NKINDS && !str; k++)
		if (!strcmp(w, kindname[k]))
			kind = k;
	if (kind < 0) {
		snprintf(msg, sizeof msg, *w == '#' ? "comments are not supported"
		         : "\"%.40s\" is not rect, ellipse, diamond, arrow, line, pen or text", w);
		return msg;
	}
	e = newelem(kind);
	e->line = line;
	e->autoname = false;
	e->stroke = e->dash = e->route = 0;
	e->fill = -1;
	e->width = FMT_WIDTH;
	e->fsize = FMT_FONT;
	e->w = FMT_W;
	e->h = FMT_H;
	if (isline(kind)) {
		if (!endpoint(e, word(&p, &str), &e->na, &e->pa) || !(w = word(&p, &str)) || strcmp(w, "->") ||
		    !endpoint(e, word(&p, &str), &e->nb, &e->pb))
			return "expected: END -> END, where END is a name, name:DOT or x,y";
		if (e->na && e->nb && !strcmp(e->na, e->nb))
			return "both ends are at the same element";
	}
	for (; (w = word(&p, &str)); first = false) {
		if (str) {
			free(e->text);
			e->text = xstrdup(w);
		} else if (first && bindable(e) && isname(w)) {
			free(e->name);
			e->name = xstrdup(w);
		} else if (!strcmp(w, "at") && bindable(e)) {
			if (!pair(word(&p, &str), ',', -1e7, &e->x, &e->y))
				return "expected: at x,y";
			at = true;
		} else if (!strcmp(w, "size") && isshape(kind)) {
			if (!pair(word(&p, &str), 'x', 0, &e->w, &e->h))
				return "expected: size WIDTHxHEIGHT";
			e->w = MAX(e->w, 1); /* older boards could save size 0 */
			e->h = MAX(e->h, 1);
		} else if (!strcmp(w, "ink")) {
			if (!whole(word(&p, &str), 0, NINKS - 1, &v))
				return "expected: ink 0..7";
			e->stroke = (int)v;
		} else if (!strcmp(w, "fill") && isshape(kind)) {
			w = word(&p, &str);
			if (w && !strcmp(w, "panel"))
				v = FILL_PANEL;
			else if (!whole(w, 0, NINKS - 1, &v))
				return "expected: fill 0..7 or fill panel";
			e->fill = (int)v;
		} else if (!strcmp(w, "width")) {
			if (!whole(word(&p, &str), 1, 64, &v))
				return "expected: width 1..64, a whole number";
			e->width = (int)v;
		} else if (!strcmp(w, "font")) {
			if (!number(word(&p, &str), 4, 1000, &e->fsize))
				return "expected: font 4..1000";
		} else if (!strcmp(w, "dashed")) {
			e->dash = 1;
		} else if (!strcmp(w, "dotted")) {
			e->dash = 2;
		} else if (!strcmp(w, "elbow") && isline(kind)) {
			e->route = R_ELBOW;
		} else if (!strcmp(w, "curved") && isline(kind)) {
			e->route = R_CURVE;
		} else if (!strcmp(w, "bend") && isline(kind)) {
			if (!pair(word(&p, &str), ',', -1e7, &e->bt, &e->bs))
				return "expected: bend ALONG,ACROSS";
			e->bent = true;
		} else if (!strcmp(w, "path") && kind == K_PEN) {
			Pt q;
			while ((w = word(&p, &str))) {
				if (!pair(w, ',', -1e7, &q.x, &q.y))
					return "expected: path x,y x,y ... at the end of the line";
				addpt(e, q);
			}
		} else if (first && bindable(e) && strlen(w) > NAME_MAX_LEN) {
			snprintf(msg, sizeof msg, "a name is at most %d bytes", NAME_MAX_LEN);
			return msg;
		} else {
			snprintf(msg, sizeof msg, *w == '"' ? "a text has no closing quote"
			         : "\"%.40s\" does not belong here", w);
			return msg;
		}
	}
	if (bindable(e) && !at)
		return "no position: at x,y";
	if (kind == K_PEN && !e->npt)
		return "no path x,y x,y ...";
	measure(e);
	return NULL;
}

static double
num(const char **p)
{
	char *q;
	double v = strtod(*p, &q);
	*p = q;
	return isfinite(v) ? v : 0;
}

/* what board 2 can write back: the same bounds as pair() */
static double
coord(const char **p)
{
	return fmin(fmax(num(p), -1e7), 1e7);
}

/* the first format: every field by position, elements by number */
static const char *
readline1(char *line)
{
	const char *p = line;
	bool str;
	int kind = -1, np;
	Elem *e;
	char *t;

	for (int k = 0; k < NKINDS; k++) {
		size_t l = strlen(kindname[k]);
		if (!strncmp(p, kindname[k], l) && p[l] == ' ') {
			kind = k;
			p += l;
			break;
		}
	}
	if (kind < 0)
		return *p && *p != '\r' ? "not a board element" : NULL;
	e = newelem(kind);
	e->autoname = false;
	e->line = clampi(num(&p), 0, INT_MAX);
	e->stroke = clampi(num(&p), 0, NINKS - 1);
	e->fill = clampi(num(&p), -1, FILL_PANEL);
	e->width = clampi(num(&p), 1, 64);
	e->dash = clampi(num(&p), 0, 2);
	e->route = clampi(num(&p), 0, 1);
	e->fsize = clampi(num(&p), 4, 1000);
	e->a = clampi(num(&p), 0, INT_MAX);
	e->b = clampi(num(&p), 0, INT_MAX);
	e->x = coord(&p);
	e->y = coord(&p);
	e->w = fmax(coord(&p), 1);
	e->h = fmax(coord(&p), 1);
	np = clampi(num(&p), 0, 1000000);
	for (int i = 0; i < np && *p && *p != '"'; i++) {
		double x = coord(&p), y = coord(&p);
		addpt(e, P(x, y));
	}
	line += p - line;
	if (!(t = word(&line, &str)) || !str)
		return "damaged line";
	free(e->text);
	e->text = xstrdup(t);
	while (e->npt < (isline(kind) ? 2 : kind == K_PEN))
		addpt(e, P(e->x, e->y));
	measure(e);
	return NULL;
}

static Elem *
target(int first, const Elem *e, const char *name, int old)
{
	for (int i = first; i < nels; i++)
		if (&els[i] != e && bindable(&els[i]) &&
		    (name ? !strcmp(els[i].name, name) : old && els[i].line == old))
			return &els[i];
	return NULL;
}

/*
 * Adds the elements of a board to the document. Returns the index of the
 * first, or -1 with err set and the document as it was: a file is taken
 * whole or not at all, since what is skipped on load is lost on save.
 */
static int
parsedoc(const char *s, char *err, size_t errlen)
{
	int first = nels, n = 1, ver;
	const char *bad = NULL;
	char *copy = xstrdup(s), *p, *eol;

	p = copy;
	if ((eol = strchr(p, '\n')))
		*eol = 0;
	g_strchomp(p);
	ver = !strcmp(p, "board 1") ? 1 : !strcmp(p, "board 2") ? 2 : 0;
	if (!ver)
		bad = !strncmp(p, "board ", 6) ? "made by another version of board"
		                               : "not a board: the first line must be \"board 2\"";
	else if (!g_utf8_validate(s, -1, NULL))
		bad = "not UTF-8 text";
	while (!bad && eol) {
		p = eol + 1;
		if ((eol = strchr(p, '\n')))
			*eol = 0;
		n++;
		bad = ver == 1 ? readline1(p) : readline2(p, n);
	}
	free(copy);
	/* arrows may come before what they point at */
	for (int i = first; i < nels && !bad; i++) {
		Elem *e = &els[i], *t;
		if (ver == 2)
			n = e->line;
		if (ver == 2 && e->name && (t = target(first, e, e->name, 0))) {
			n = MAX(e->line, t->line);
			bad = "this name is already used";
		}
		if (!isline(e->kind))
			continue;
		t = target(first, e, e->na, e->a);
		if (e->na && !t)
			bad = "no element with the name the arrow starts at";
		else if (t && e->pa > ndots(t))
			bad = "the element the arrow starts at has fewer dots";
		e->a = t ? t->id : 0;
		t = target(first, e, e->nb, e->b);
		if (e->nb && !t)
			bad = "no element with the name the arrow points at";
		else if (t && e->pb > ndots(t))
			bad = "the element the arrow points at has fewer dots";
		e->b = t ? t->id : 0;
	}
	if (bad) {
		snprintf(err, errlen, "line %d: %s", n, bad);
		while (nels > first)
			freeelem(&els[--nels]);
		return -1;
	}
	return first;
}

static bool
loadstring(const char *s, char *err, size_t errlen)
{
	int first = parsedoc(s, err, errlen);
	if (first < 0)
		return false;
	for (int i = 0; i < first; i++)
		freeelem(&els[i]);
	nels -= first;
	if (nels)
		memmove(els, els + first, nels * sizeof *els);
	edit_id = 0;
	relayout();
	return true;
}

/* into a temporary file, then over the old one: never half a board */
static bool
writefile(const char *data)
{
	char tmp[sizeof docpath + 8], dir[sizeof docpath], *slash;
	struct stat old;
	bool had, ok;
	int fd;

	snprintf(tmp, sizeof tmp, "%s.tmp", docpath);
	mkdirs(docpath);
	had = stat(docpath, &old) == 0;
	if ((fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666)) < 0) {
		notify("could not save %s: %s", docpath, strerror(errno));
		return false;
	}
	ok = write(fd, data, strlen(data)) == (ssize_t)strlen(data);
	if (ok && had)
		ok = fchmod(fd, old.st_mode & 07777) == 0;
	ok = ok && fsync(fd) == 0;
	ok = close(fd) == 0 && ok;
	if (!ok || rename(tmp, docpath) < 0) {
		notify("could not save %s: %s", docpath, strerror(errno));
		unlink(tmp);
		return false;
	}
	snprintf(dir, sizeof dir, "%s", docpath);
	if ((slash = strrchr(dir, '/')))
		*(slash + (slash == dir)) = 0;
	if ((fd = open(slash ? dir : ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC)) >= 0) {
		fsync(fd); /* the rename itself */
		close(fd);
	}
	return true;
}

static void
pushhist(char *s)
{
	if (hcur >= 0 && !strcmp(s, hist[hcur])) {
		free(s);
		return;
	}
	for (int i = hcur + 1; i < nhist; i++)
		free(hist[i]);
	nhist = hcur + 1;
	if (nhist >= undo_max) {
		free(hist[0]);
		memmove(hist, hist + 1, (nhist - 1) * sizeof *hist);
		nhist--;
	}
	hist = xrealloc(hist, (nhist + 1) * sizeof *hist);
	hist[nhist++] = s;
	hcur = nhist - 1;
}

/* the state at hcur into the file */
static void
store(void)
{
	writefile(hist[hcur]);
}

/* a finished change: into the history and the file */
static void
commit(void)
{
	char *s = serialize(false);
	if (hcur >= 0 && !strcmp(s, hist[hcur])) {
		free(s);
		return;
	}
	pushhist(s);
	store();
}

/* -------------------------------------------------------- text editing */

static void setclip(char *board, char *text);
static void askpaste(void);

static void
start_edit(int id)
{
	Elem *e = byid(id);
	if (!e || e->kind == K_PEN)
		return;
	edit_id = id;
	caret = strlen(e->text);
	free(edit_before);
	edit_before = xstrdup(e->text);
	selnone();
	e->sel = true;
	redraw();
}

/* "Token ok?" -> token-ok, so that the file can be read */
static void
namefromtext(Elem *e)
{
	char buf[128];
	size_t n = 0;
	int chars = 0;
	bool dash = false;

	if (!e->autoname || !*e->text)
		return;
	/* a letter is up to 4 bytes, a dash 1: stop while the name still fits */
	for (const char *p = e->text; *p && chars < 24 && n + 5 <= NAME_MAX_LEN; p = g_utf8_next_char(p)) {
		gunichar c = g_utf8_get_char(p);
		if (!(n ? g_unichar_isalnum(c) : g_unichar_isalpha(c))) {
			dash = n > 0;
			continue;
		}
		if (dash)
			buf[n++] = '-';
		dash = false;
		n += g_unichar_to_utf8(g_unichar_tolower(c), buf + n);
		chars++;
	}
	buf[n] = 0;
	if (n && isname(buf)) {
		setname(e, buf);
		e->autoname = false;
	}
}

static void
end_edit(void)
{
	Elem *e = byid(edit_id);
	edit_id = 0;
	if (!e)
		return;
	if (e->kind == K_TEXT && !*e->text) {
		delete_at((int)(e - els));
	} else {
		namefromtext(e);
		measure(e);
		relayout();
	}
	commit();
	redraw();
}

static void
edit_insert(Elem *e, const char *s)
{
	size_t len = strlen(e->text), n = strlen(s);
	e->text = xrealloc(e->text, len + n + 1);
	memmove(e->text + caret + n, e->text + caret, len - caret + 1);
	memcpy(e->text + caret, s, n);
	caret += n;
}

static size_t
prevchar(const char *s, size_t i)
{
	if (i == 0)
		return 0;
	do
		i--;
	while (i > 0 && ((unsigned char)s[i] & 0xc0) == 0x80);
	return i;
}

static size_t
nextchar(const char *s, size_t i)
{
	if (!s[i])
		return i;
	do
		i++;
	while (s[i] && ((unsigned char)s[i] & 0xc0) == 0x80);
	return i;
}

static bool
edit_key(xkb_keysym_t sym, xkb_keysym_t latin, unsigned m, uint32_t key)
{
	Elem *e = byid(edit_id);
	char buf[64];
	size_t len, j;

	if (!e) {
		edit_id = 0;
		return false;
	}
	/* Ctrl+arrow in a box: the label is done, the next box comes at once */
	if ((m & CTRL) && isshape(e->kind) &&
	    (sym == XKB_KEY_Left || sym == XKB_KEY_Right || sym == XKB_KEY_Up || sym == XKB_KEY_Down)) {
		end_edit();
		return false;
	}
	len = strlen(e->text);
	if (caret > len)
		caret = len;
	switch (sym) {
	case XKB_KEY_Escape:
		end_edit();
		return true;
	case XKB_KEY_Return:
	case XKB_KEY_KP_Enter:
		if (m & CTRL)
			end_edit();
		else
			edit_insert(e, "\n");
		break;
	case XKB_KEY_BackSpace:
		j = prevchar(e->text, caret);
		memmove(e->text + j, e->text + caret, len - caret + 1);
		caret = j;
		break;
	case XKB_KEY_Delete:
		j = nextchar(e->text, caret);
		memmove(e->text + caret, e->text + j, len - j + 1);
		break;
	case XKB_KEY_Left:
		caret = prevchar(e->text, caret);
		break;
	case XKB_KEY_Right:
		caret = nextchar(e->text, caret);
		break;
	case XKB_KEY_Home:
		while (caret > 0 && e->text[caret - 1] != '\n')
			caret--;
		break;
	case XKB_KEY_End:
		while (e->text[caret] && e->text[caret] != '\n')
			caret++;
		break;
	default:
		if ((m & CTRL) && (latin == XKB_KEY_v || latin == XKB_KEY_V))
			askpaste();
		else if ((m & CTRL) && (latin == XKB_KEY_c || latin == XKB_KEY_C) && len)
			setclip(NULL, xstrdup(e->text));
		if (m & (CTRL | ALT))
			return true;
		if (xkb_state_key_get_utf8(xst, key, buf, sizeof buf) > 0 &&
		    (unsigned char)buf[0] >= 0x20 && buf[0] != 0x7f)
			edit_insert(e, buf);
		else
			return true;
	}
	if (edit_id) {
		measure(e);
		relayout();
	}
	redraw();
	return true;
}

/* -------------------------------------------------------------- drawing */

static void
setdash(cairo_t *cr, const Elem *e)
{
	double w = e->width;
	if (e->dash == 1) {
		double d[] = { w * 4 + 4, w * 2 + 5 };
		cairo_set_dash(cr, d, 2, 0);
		cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
	} else if (e->dash == 2) {
		double d[] = { 0, w * 2 + 4 };
		cairo_set_dash(cr, d, 2, 0);
		cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	} else {
		cairo_set_dash(cr, NULL, 0, 0);
		cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	}
}

static void
shapepath(cairo_t *cr, const Elem *e)
{
	double x = e->x, y = e->y, w = e->w, h = e->h, r;
	switch (e->kind) {
	case K_ELLIPSE:
		cairo_save(cr);
		cairo_translate(cr, x + w / 2, y + h / 2);
		cairo_scale(cr, MAX(w / 2, 0.5), MAX(h / 2, 0.5));
		cairo_new_path(cr);
		cairo_arc(cr, 0, 0, 1, 0, 2 * M_PI);
		cairo_restore(cr);
		break;
	case K_DIAMOND:
		cairo_new_path(cr);
		cairo_move_to(cr, x + w / 2, y);
		cairo_line_to(cr, x + w, y + h / 2);
		cairo_line_to(cr, x + w / 2, y + h);
		cairo_line_to(cr, x, y + h / 2);
		cairo_close_path(cr);
		break;
	default:
		r = MIN(corner_radius, MIN(w, h) / 2);
		cairo_new_path(cr);
		if (r <= 0) {
			cairo_rectangle(cr, x, y, w, h);
		} else {
			cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
			cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
			cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
			cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
			cairo_close_path(cr);
		}
	}
}

static void
drawtext(cairo_t *cr, const Elem *e)
{
	bool editing = !exporting && e->id == edit_id;
	PangoLayout *l;
	double x, y;

	if (!*e->text && !editing)
		return;
	l = elayout(cr, e);
	lorigin(l, e, &x, &y);
	ink(cr, C_INK0 + e->stroke, 1);
	cairo_move_to(cr, x, y);
	pango_cairo_show_layout(cr, l);
	if (editing) {
		PangoRectangle r;
		pango_layout_get_cursor_pos(l, (int)caret, &r, NULL);
		ink(cr, C_BRIGHT, 1);
		cairo_set_dash(cr, NULL, 0, 0);
		cairo_set_line_width(cr, 1.5 / zoom);
		cairo_move_to(cr, x + (double)r.x / PANGO_SCALE, y + (double)r.y / PANGO_SCALE);
		cairo_rel_line_to(cr, 0, (double)r.height / PANGO_SCALE);
		cairo_stroke(cr);
	}
	g_object_unref(l);
}

static void
arrowhead(cairo_t *cr, const Elem *e, Pt from, Pt tip)
{
	double ang = atan2(tip.y - from.y, tip.x - from.x), hs = arrow_head + e->width * 1.5;
	if (dist(from, tip) < 1e-6)
		return;
	cairo_set_dash(cr, NULL, 0, 0);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_move_to(cr, tip.x + hs * cos(ang + M_PI - 0.45), tip.y + hs * sin(ang + M_PI - 0.45));
	cairo_line_to(cr, tip.x, tip.y);
	cairo_line_to(cr, tip.x + hs * cos(ang + M_PI + 0.45), tip.y + hs * sin(ang + M_PI + 0.45));
	cairo_stroke(cr);
}

static void
penpath(cairo_t *cr, const Elem *e)
{
	const Pt *p = e->pt;
	Pt cur = p[0];
	cairo_new_path(cr);
	cairo_move_to(cr, p[0].x, p[0].y);
	for (int i = 1; i + 1 < e->npt; i++) {
		Pt c = p[i], m = P((p[i].x + p[i + 1].x) / 2, (p[i].y + p[i + 1].y) / 2);
		cairo_curve_to(cr, cur.x + 2.0 / 3 * (c.x - cur.x), cur.y + 2.0 / 3 * (c.y - cur.y),
		               m.x + 2.0 / 3 * (c.x - m.x), m.y + 2.0 / 3 * (c.y - m.y), m.x, m.y);
		cur = m;
	}
	cairo_line_to(cr, p[e->npt - 1].x, p[e->npt - 1].y);
}

/* a hole in the line for the label, not a patch of background colour: what
 * is behind it stays. The label of a twin may be over this line too */
static void
cutlabels(cairo_t *cr, const Elem *e)
{
	for (int i = 0; i < nels; i++) {
		const Elem *s = &els[i];
		double x, y, w, h, x0, y0, x1, y1;
		if (s != e && (!twin(e, s) || (e->bent && e->route == R_CURVE)))
			continue;
		if (!*s->text && (exporting || s->id != edit_id))
			continue;
		if (!labelbox(s, &x, &y, &w, &h) && s == e)
			continue; /* beside its line */
		cairo_clip_extents(cr, &x0, &y0, &x1, &y1);
		cairo_new_path(cr);
		cairo_rectangle(cr, x0, y0, x1 - x0, y1 - y0);
		cairo_rectangle(cr, x - 4, y, w + 8, h);
		cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
		cairo_clip(cr);
	}
}

static void
drawelem(cairo_t *cr, const Elem *e)
{
	int c = C_INK0 + e->stroke, n;
	Pt q[LINEPTS];
	Route rt;

	cairo_save(cr);
	cairo_set_line_width(cr, e->width);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	setdash(cr, e);
	switch (e->kind) {
	case K_RECT:
	case K_ELLIPSE:
	case K_DIAMOND:
		shapepath(cr, e);
		if (e->fill == FILL_PANEL) {
			ink(cr, C_PANEL, 1);
			cairo_fill_preserve(cr);
		} else if (e->fill >= 0) {
			ink(cr, C_INK0 + e->fill, fill_alpha);
			cairo_fill_preserve(cr);
		}
		ink(cr, c, 1);
		cairo_stroke(cr);
		drawtext(cr, e);
		break;
	case K_ARROW:
	case K_LINE:
		n = linepath(e, q);
		cairo_save(cr);
		cutlabels(cr, e);
		ink(cr, c, 1);
		cairo_new_path(cr);
		if (e->route == R_CURVE && !(newroute(e, &rt) && rt.kind == ELBOW)) {
			/* the real curve; q, its points, give the head its way */
			Pt k[4];
			curve(e, k);
			cairo_move_to(cr, k[0].x, k[0].y);
			cairo_curve_to(cr, k[1].x, k[1].y, k[2].x, k[2].y, k[3].x, k[3].y);
		} else {
			cairo_move_to(cr, q[0].x, q[0].y);
			for (int i = 1; i < n; i++)
				cairo_line_to(cr, q[i].x, q[i].y);
		}
		cairo_stroke(cr);
		if (e->kind == K_ARROW)
			arrowhead(cr, e, q[n - 2], q[n - 1]);
		cairo_restore(cr);
		drawtext(cr, e);
		break;
	case K_PEN:
		ink(cr, c, 1);
		if (e->npt == 1) {
			cairo_arc(cr, e->pt[0].x, e->pt[0].y, e->width / 2.0 + 0.5, 0, 2 * M_PI);
			cairo_fill(cr);
		} else if (e->npt > 1) {
			penpath(cr, e);
			cairo_stroke(cr);
		}
		break;
	case K_TEXT:
		drawtext(cr, e);
		break;
	}
	cairo_restore(cr);
}

static PangoLayout *
uilayout(cairo_t *cr, const char *s, double *w, double *h)
{
	PangoLayout *l = pango_cairo_create_layout(cr);
	PangoFontDescription *fd = pango_font_description_from_string(uifont);
	pango_layout_set_font_description(l, fd);
	pango_font_description_free(fd);
	pango_layout_set_text(l, s, -1);
	if (w)
		lsize(l, w, h);
	return l;
}

static void
uitext(cairo_t *cr, const char *s, double x, double y, int color)
{
	PangoLayout *l = uilayout(cr, s, NULL, NULL);
	ink(cr, color, 1);
	cairo_move_to(cr, x, y);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);
}

static void
drawgrid(cairo_t *cr)
{
	double step = grid_size, s, x0, y0, d;
	while (step * zoom < 14)
		step *= 2;
	s = step * zoom;
	x0 = (floor(ox / step) * step - ox) * zoom;
	y0 = (floor(oy / step) * step - oy) * zoom;
	d = MIN(1.5, 0.5 + zoom);
	ink(cr, C_BORDER, 1);
	for (double y = y0; y < win_h + s; y += s)
		for (double x = x0; x < win_w + s; x += s)
			cairo_rectangle(cr, round(x) - d / 2, round(y) - d / 2, d, d);
	cairo_fill(cr);
}

static void
handle_pos(const Elem *e, int h, double *x, double *y)
{
	Pt p;
	if (h == 12) {
		/* the middle of the arrow: pull it to bend */
		Pt q[LINEPTS];
		int n = linepath(e, q);
		p = n == 2 ? P((q[0].x + q[1].x) / 2, (q[0].y + q[1].y) / 2) : q[n / 2];
	} else if (h >= 10)
		p = e->pt[h - 10];
	else
		p = P(h == 1 || h == 2 ? e->x + e->w : e->x, h >= 2 ? e->y + e->h : e->y);
	p = w2s(p);
	*x = p.x;
	*y = p.y;
}

static int
nhandles(const Elem *e, int list[4])
{
	if (isshape(e->kind)) {
		for (int i = 0; i < 4; i++)
			list[i] = i;
		return 4;
	}
	if (isline(e->kind)) {
		list[0] = 10;
		list[1] = 11;
		list[2] = 12; /* the bend, not on right-angle arrows */
		return e->route == R_ELBOW ? 2 : 3;
	}
	return 0;
}

static void
drawselection(cairo_t *cr)
{
	int ns = nsel(), hl[4], nh;
	double hs = handle_px;

	cairo_save(cr);
	cairo_set_line_width(cr, 1);
	for (int i = 0; i < nels; i++) {
		const Elem *e = &els[i];
		double x0, y0, x1, y1;
		Pt a, b;
		if (!e->sel)
			continue;
		bbox(e, &x0, &y0, &x1, &y1);
		if (isline(e->kind) && e->id == edit_id) {
			/* the box of a level arrow is a line through the text */
			labelbox(e, &x0, &y0, &x1, &y1);
			x1 += x0;
			y1 += y0;
		}
		a = w2s(P(x0, y0));
		b = w2s(P(x1, y1));
		if (!isline(e->kind) || ns > 1 || e->id == edit_id) {
			double d[] = { 4, 3 };
			cairo_set_dash(cr, d, 2, 0);
			ink(cr, C_ACCENT, 1);
			cairo_rectangle(cr, floor(a.x) - 4.5, floor(a.y) - 4.5,
			                ceil(b.x - a.x) + 9, ceil(b.y - a.y) + 9);
			cairo_stroke(cr);
			cairo_set_dash(cr, NULL, 0, 0);
		}
		if (ns != 1 || e->id == edit_id)
			continue;
		nh = nhandles(e, hl);
		for (int k = 0; k < nh; k++) {
			double x, y;
			handle_pos(e, hl[k], &x, &y);
			ink(cr, hl[k] == 12 ? C_ACCENT : C_BG, 1); /* the bend handle is filled */
			if (hl[k] >= 10)
				cairo_arc(cr, x, y, hs / 2, 0, 2 * M_PI);
			else
				cairo_rectangle(cr, round(x) - hs / 2 + 0.5, round(y) - hs / 2 + 0.5, hs - 1, hs - 1);
			cairo_fill_preserve(cr);
			ink(cr, C_ACCENT, 1);
			cairo_stroke(cr);
		}
	}
	if (drag.mode == D_BAND) {
		Pt a = w2s(drag.start);
		double d[] = { 4, 3 };
		cairo_set_dash(cr, d, 2, 0);
		ink(cr, C_ACCENT, 0.08);
		cairo_rectangle(cr, a.x, a.y, mx - a.x, my - a.y);
		cairo_fill_preserve(cr);
		ink(cr, C_ACCENT, 1);
		cairo_stroke(cr);
	}
	cairo_restore(cr);
}

static void
drawtoolbar(cairo_t *cr)
{
	const double pad = 10, ih = 30, sw = 13, gap = 7, top = 10;
	double lw[NTOOLS], lh, total = 0, x;

	for (int i = 0; i < NTOOLS; i++) {
		g_object_unref(uilayout(cr, toolnames[i], &lw[i], &lh));
		total += lw[i] + 2 * pad;
	}
	total += 1 + pad + NINKS * (sw + gap) - gap + pad;
	x = round((win_w - total) / 2);
	tbpanel.x = x;
	tbpanel.y = top;
	tbpanel.w = total;
	tbpanel.h = ih;

	ink(cr, C_BG, 1);
	cairo_rectangle(cr, x, top, total, ih);
	cairo_fill(cr);
	ink(cr, C_BORDER, 1);
	cairo_set_line_width(cr, 1);
	cairo_rectangle(cr, x - 0.5, top - 0.5, total + 1, ih + 1);
	cairo_stroke(cr);

	for (int i = 0; i < NTOOLS; i++) {
		double w = lw[i] + 2 * pad;
		tbtool[i].x = x;
		tbtool[i].y = top;
		tbtool[i].w = w;
		tbtool[i].h = ih;
		if (i == tool) {
			ink(cr, C_PANEL, 1);
			cairo_rectangle(cr, x, top, w, ih);
			cairo_fill(cr);
		}
		uitext(cr, toolnames[i], x + pad, top + round((ih - lh) / 2), i == tool ? C_BRIGHT : C_TEXT);
		x += w;
	}
	ink(cr, C_BORDER, 1);
	cairo_rectangle(cr, x, top + 6, 1, ih - 12);
	cairo_fill(cr);
	x += 1 + pad;
	for (int i = 0; i < NINKS; i++) {
		double y = top + round((ih - sw) / 2);
		tbink[i].x = x - gap / 2;
		tbink[i].y = top;
		tbink[i].w = sw + gap;
		tbink[i].h = ih;
		ink(cr, C_INK0 + i, 1);
		cairo_rectangle(cr, x, y, sw, sw);
		cairo_fill(cr);
		if (i == cur_ink) {
			ink(cr, C_BRIGHT, 1);
			cairo_rectangle(cr, x - 2.5, y - 2.5, sw + 5, sw + 5);
			cairo_stroke(cr);
		}
		x += sw + gap;
	}
}

static void
drawstatus(cairo_t *cr)
{
	char s[PATH_MAX + 64];
	const char *name = strrchr(docpath, '/');
	double w, h;
	PangoLayout *l;

	snprintf(s, sizeof s, "%s   %d%%%s", name ? name + 1 : docpath,
	         (int)round(zoom * 100), grid_on ? "   grid" : "");
	if (edit_id)
		snprintf(s + strlen(s), sizeof s - strlen(s), "   writing: Esc to finish");
	g_object_unref(uilayout(cr, s, &w, &h));
	uitext(cr, s, 12, win_h - h - 10, C_DIM);
	if (toast_until > now_ms())
		uitext(cr, toast, 12 + w + 24, win_h - h - 10, C_TEXT);
	l = uilayout(cr, "? keys", &w, &h);
	g_object_unref(l);
	uitext(cr, "? keys", win_w - w - 12, win_h - h - 10, C_DIM);
}

static void
drawhelp(cairo_t *cr)
{
	double kw = 0, dw = 0, lh = 0, w, h, x, y, pad = 20;
	for (size_t i = 0; i < LEN(help); i++) {
		g_object_unref(uilayout(cr, help[i][0], &w, &h));
		kw = MAX(kw, w);
		lh = MAX(lh, h);
		g_object_unref(uilayout(cr, help[i][1], &w, &h));
		dw = MAX(dw, w);
	}
	w = pad * 2 + kw + 24 + dw;
	h = pad * 2 + LEN(help) * (lh + 4);
	x = round((win_w - w) / 2);
	y = round(MAX((win_h - h) / 2, 50));
	ink(cr, C_BG, 1);
	cairo_rectangle(cr, x, y, w, h);
	cairo_fill(cr);
	ink(cr, C_BORDER, 1);
	cairo_set_line_width(cr, 1);
	cairo_rectangle(cr, x - 0.5, y - 0.5, w + 1, h + 1);
	cairo_stroke(cr);
	for (size_t i = 0; i < LEN(help); i++) {
		double yy = y + pad + i * (lh + 4);
		uitext(cr, help[i][0], x + pad, yy, C_BRIGHT);
		uitext(cr, help[i][1], x + pad + kw + 24, yy, C_TEXT);
	}
}

static void
render(cairo_t *cr)
{
	ink(cr, C_BG, 1);
	cairo_paint(cr);
	if (grid_on)
		drawgrid(cr);

	cairo_save(cr);
	cairo_scale(cr, zoom, zoom);
	cairo_translate(cr, -ox, -oy);
	for (int i = 0; i < nels; i++)
		drawelem(cr, &els[i]);
	if (hover_bind) {
		Elem *h = byid(hover_bind);
		if (h && (tool != T_SELECT || drag.mode != D_NONE)) {
			/* the shape an arrow will stick to (not the selected one
			 * whose dots show under the select tool) */
			cairo_set_line_width(cr, 3 / zoom);
			ink(cr, C_ACCENT, 0.6);
			if (isshape(h->kind))
				shapepath(cr, h);
			else
				cairo_rectangle(cr, h->x - 4, h->y - 4, h->w + 8, h->h + 8);
			cairo_stroke(cr);
		}
		if (h) {
			/* its dots; the one the arrow takes is big and filled, and
			 * the centre when it aims there */
			Pt d[NDOTS], n[NDOTS], c = center(h);
			int cnt = dots(h, d, n);
			double r = 3.5 / zoom;
			cairo_set_dash(cr, NULL, 0, 0);
			cairo_set_line_width(cr, 1.5 / zoom);
			for (int i = 0; i < cnt; i++) {
				bool on = hover_dot == i + 1;
				cairo_new_path(cr);
				cairo_arc(cr, d[i].x, d[i].y, on ? r * 1.6 : r, 0, 2 * M_PI);
				ink(cr, on ? C_ACCENT : C_BG, 1);
				cairo_fill_preserve(cr);
				ink(cr, C_ACCENT, 1);
				cairo_stroke(cr);
			}
			if (hover_dot == 0) {
				cairo_new_path(cr);
				cairo_arc(cr, c.x, c.y, r * 1.6, 0, 2 * M_PI);
				ink(cr, C_ACCENT, 1);
				cairo_fill(cr);
			}
		}
	}
	cairo_restore(cr);

	drawselection(cr);
	drawtoolbar(cr);
	drawstatus(cr);
	if (help_on)
		drawhelp(cr);
}

/* --------------------------------------------------------------- export */

/* draws the board into a .png, .svg or .pdf; what went wrong, or NULL */
static const char *
exportto(const char *path, bool onlysel)
{
	double x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY, pad = 32, w, h;
	const char *ext = strrchr(path, '.');
	cairo_surface_t *cs;
	cairo_status_t st;
	cairo_t *cr;
	bool png = ext && !strcmp(ext, ".png");
	int sc = png ? 2 : 1;

	for (int i = 0; i < nels; i++) {
		double a, b, c, d;
		if (onlysel && !els[i].sel)
			continue;
		bbox(&els[i], &a, &b, &c, &d);
		x0 = MIN(x0, a);
		y0 = MIN(y0, b);
		x1 = MAX(x1, c);
		y1 = MAX(y1, d);
		if (isline(els[i].kind) && *els[i].text) { /* it may stick out */
			labelbox(&els[i], &a, &b, &c, &d);
			x0 = MIN(x0, a);
			y0 = MIN(y0, b);
			x1 = MAX(x1, a + c);
			y1 = MAX(y1, b + d);
		}
	}
	if (x0 > x1)
		return "nothing to export";
	w = ceil(x1 - x0 + 2 * pad);
	h = ceil(y1 - y0 + 2 * pad);
	if (png)
		cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)w * sc, (int)h * sc);
	else if (ext && !strcmp(ext, ".svg"))
		cs = cairo_svg_surface_create(path, w, h);
	else if (ext && !strcmp(ext, ".pdf"))
		cs = cairo_pdf_surface_create(path, w, h);
	else
		return "the name must end in .png, .svg or .pdf";
	cr = cairo_create(cs);
	cairo_scale(cr, sc, sc);
	ink(cr, C_BG, 1);
	cairo_paint(cr);
	cairo_translate(cr, pad - x0, pad - y0);
	exporting = true;
	for (int i = 0; i < nels; i++)
		if (!onlysel || els[i].sel)
			drawelem(cr, &els[i]);
	exporting = false;
	st = cairo_status(cr);
	cairo_destroy(cr);
	if (st == CAIRO_STATUS_SUCCESS && png)
		st = cairo_surface_write_to_png(cs, path);
	cairo_surface_finish(cs);
	if (st == CAIRO_STATUS_SUCCESS)
		st = cairo_surface_status(cs);
	cairo_surface_destroy(cs);
	return st == CAIRO_STATUS_SUCCESS ? NULL : cairo_status_to_string(st);
}

static void
exportimg(const Arg *arg)
{
	static const char *exts[] = { ".png", ".svg", ".pdf" };
	bool onlysel = nsel() > 0;
	char path[sizeof docpath + 8], *dot, *slash;
	const char *bad;

	snprintf(path, sizeof path, "%s", docpath);
	dot = strrchr(path, '.');
	slash = strrchr(path, '/');
	if (dot && (!slash || dot > slash))
		*dot = 0;
	snprintf(path + strlen(path), sizeof path - strlen(path), "%s", exts[arg->i]);
	if ((bad = exportto(path, onlysel)))
		notify("%s: %s", path, bad);
	else
		notify("%s %s", onlysel ? "selection ->" : "->", path);
}

/* -------------------------------------------------------------- actions */

static void
settool(const Arg *arg)
{
	tool = arg->i;
	hover_bind = 0; /* the arrow tool's highlight */
	hover_dot = -1;
	if (tool != T_SELECT)
		selnone();
	redraw();
}

static void
setink(const Arg *arg)
{
	bool any = false;
	cur_ink = arg->i;
	for (int i = 0; i < nels; i++)
		if (els[i].sel)
			els[i].stroke = cur_ink, any = true;
	if (any)
		commit();
	redraw();
}

static void
setfillink(int i)
{
	bool any = false;
	cur_fill = i;
	for (int j = 0; j < nels; j++)
		if (els[j].sel && isshape(els[j].kind))
			els[j].fill = i, any = true;
	if (any)
		commit();
	redraw();
}

static void
cyclefill(const Arg *arg)
{
	Elem *e = NULL;
	int f;
	(void)arg;
	for (int i = 0; i < nels && !e; i++)
		if (els[i].sel && isshape(els[i].kind))
			e = &els[i];
	f = e ? e->fill : cur_fill;
	/* none -> tinted -> opaque -> none */
	f = f < 0 ? (e ? e->stroke : cur_ink) : f < FILL_PANEL ? FILL_PANEL : -1;
	for (int i = 0; i < nels; i++)
		if (els[i].sel && isshape(els[i].kind))
			els[i].fill = f == FILL_PANEL || f < 0 ? f : els[i].stroke;
	cur_fill = f;
	notify("fill: %s", f < 0 ? "none" : f == FILL_PANEL ? "opaque" : "tinted");
	if (e)
		commit();
}

static void
cycledash(const Arg *arg)
{
	static const char *names[] = { "solid", "dashed", "dotted" };
	Elem *e = firstsel();
	(void)arg;
	cur_dash = ((e ? e->dash : cur_dash) + 1) % 3;
	for (int i = 0; i < nels; i++)
		if (els[i].sel && els[i].kind != K_TEXT && els[i].kind != K_PEN)
			els[i].dash = cur_dash;
	notify("%s", names[cur_dash]);
	if (e)
		commit();
}

/* arrows: straight, curved, right angles, straight... */
static void
cycleroute(const Arg *arg)
{
	static const char *names[] = { [R_STRAIGHT] = "straight", [R_ELBOW] = "right angles", [R_CURVE] = "curved" };
	Elem *e = NULL;
	int r;
	(void)arg;
	for (int i = 0; i < nels && !e; i++)
		if (els[i].sel && isline(els[i].kind))
			e = &els[i];
	r = e ? e->route : cur_route;
	cur_route = r == R_STRAIGHT ? R_CURVE : r == R_CURVE ? R_ELBOW : R_STRAIGHT;
	for (int i = 0; i < nels; i++)
		if (els[i].sel && isline(els[i].kind)) {
			els[i].route = cur_route;
			els[i].bent = false; /* b also forgets a bend made by hand */
		}
	relayout();
	notify("arrows: %s", names[cur_route]);
	if (e)
		commit();
}

static void
strokewidth(const Arg *arg)
{
	Elem *e = firstsel();
	int w = e ? e->width : widths[cur_wi], i;
	for (i = 0; i < (int)LEN(widths) - 1 && widths[i] < w; i++)
		;
	if (arg->i > 0 && widths[i] <= w)
		i++;
	else if (arg->i < 0)
		i--;
	cur_wi = clampi(i, 0, LEN(widths) - 1);
	for (int j = 0; j < nels; j++)
		if (els[j].sel && els[j].kind != K_TEXT)
			els[j].width = widths[cur_wi];
	relayout();
	notify("width %d", widths[cur_wi]);
	if (e)
		commit();
}

static void
fontsize(const Arg *arg)
{
	Elem *e = firstsel();
	double s = e ? e->fsize : fsizes[cur_fi];
	int i;
	for (i = 0; i < (int)LEN(fsizes) - 1 && fsizes[i] < s; i++)
		;
	if (arg->i > 0 && fsizes[i] <= s)
		i++;
	else if (arg->i < 0)
		i--;
	cur_fi = clampi(i, 0, LEN(fsizes) - 1);
	for (int j = 0; j < nels; j++)
		if (els[j].sel) {
			els[j].fsize = fsizes[cur_fi];
			measure(&els[j]);
		}
	relayout();
	notify("text %gpx", fsizes[cur_fi]);
	if (e)
		commit();
}

static void
togglegrid(const Arg *arg)
{
	(void)arg;
	grid_on = !grid_on;
	redraw();
}

static void
editsel(const Arg *arg)
{
	Elem *e = firstsel();
	(void)arg;
	if (e && nsel() == 1)
		start_edit(e->id);
}

static void
delsel(const Arg *arg)
{
	bool any = false;
	(void)arg;
	for (int i = nels - 1; i >= 0; i--)
		if (els[i].sel) {
			delete_at(i);
			any = true;
		}
	if (any) {
		relayout();
		commit();
	}
	redraw();
}

static void
escape(const Arg *arg)
{
	(void)arg;
	if (help_on)
		help_on = false;
	else if (nsel())
		selnone();
	else {
		tool = T_SELECT;
		hover_bind = 0; /* the arrow tool's highlight */
		hover_dot = -1;
	}
	redraw();
}

static void
togglehelp(const Arg *arg)
{
	(void)arg;
	help_on = !help_on;
	redraw();
}

static void
moveelem(Elem *e, double dx, double dy)
{
	e->x += dx;
	e->y += dy;
	for (int i = 0; i < e->npt; i++) {
		e->pt[i].x += dx;
		e->pt[i].y += dy;
	}
}

/* arrows moved on their own come loose from what they pointed at */
static void
unbind_moving(void)
{
	for (int i = 0; i < nels; i++) {
		Elem *e = &els[i], *t;
		if (!e->sel || !isline(e->kind))
			continue;
		if (e->a && (!(t = byid(e->a)) || !t->sel))
			e->a = 0;
		if (e->b && (!(t = byid(e->b)) || !t->sel))
			e->b = 0;
	}
}

static void
nudge(const Arg *arg)
{
	double step = arg->i >= 4 ? (grid_on ? grid_size : 10) : 1;
	static const int dx[] = { 1, 0, -1, 0 }, dy[] = { 0, 1, 0, -1 };
	if (!nsel())
		return;
	unbind_moving();
	for (int i = 0; i < nels; i++)
		if (els[i].sel)
			moveelem(&els[i], dx[arg->i % 4] * step, dy[arg->i % 4] * step);
	relayout();
	commit();
	redraw();
}

static bool
overlaps(double x, double y, double w, double h)
{
	for (int i = 0; i < nels; i++) {
		double a, b, c, d;
		if (!bindable(&els[i]))
			continue;
		bbox(&els[i], &a, &b, &c, &d);
		if (x < c + 10 && x + w > a - 10 && y < d + 10 && y + h > b - 10)
			return true;
	}
	return false;
}

/* flowchart: a box like the selected one, next to it, with an arrow */
static void
flow(const Arg *arg)
{
	static const int dx[] = { 1, 0, -1, 0 }, dy[] = { 0, 1, 0, -1 };
	Elem *s = firstsel(), *n, *ar;
	int d = arg->i, sid, nid;
	double x, y;
	Elem src;

	if (!s || nsel() != 1 || !isshape(s->kind))
		return;
	src = *s;
	sid = s->id;
	x = src.x + dx[d] * (src.w + flow_gap);
	y = src.y + dy[d] * (src.h + flow_gap);
	for (int t = 0; t < 30 && overlaps(x, y, src.w, src.h); t++) {
		if (dx[d])
			y += src.h + flow_gap / 2;
		else
			x += src.w + flow_gap / 2;
	}
	n = newelem(src.kind);
	n->x = x;
	n->y = y;
	n->w = src.w;
	n->h = src.h;
	n->stroke = src.stroke;
	n->fill = src.fill;
	n->width = src.width;
	n->dash = src.dash;
	n->fsize = src.fsize;
	nid = n->id;
	ar = newelem(K_ARROW);
	ar->stroke = src.stroke;
	ar->width = src.width;
	ar->dash = 0;
	ar->a = sid;
	ar->b = nid;
	addpt(ar, P(src.x, src.y));
	addpt(ar, P(x, y));
	relayout();
	commit();
	start_edit(nid);
	/* keep the new box in view: move just enough */
	{
		Pt a = w2s(P(x, y)), b = w2s(P(x + src.w, y + src.h));
		double m = 40;
		if (b.x > win_w - m)
			ox += (b.x - (win_w - m)) / zoom;
		else if (a.x < m)
			ox -= (m - a.x) / zoom;
		if (b.y > win_h - m - 20)
			oy += (b.y - (win_h - m - 20)) / zoom;
		else if (a.y < m + 40)
			oy -= (m + 40 - a.y) / zoom;
	}
}

static void
undo(const Arg *arg)
{
	char err[300];
	(void)arg;
	if (edit_id)
		end_edit();
	if (hcur <= 0)
		return;
	if (loadstring(hist[hcur - 1], err, sizeof err)) {
		hcur--;
		store();
	}
	redraw();
}

static void
redo(const Arg *arg)
{
	char err[300];
	(void)arg;
	if (hcur + 1 >= nhist)
		return;
	if (loadstring(hist[hcur + 1], err, sizeof err)) {
		hcur++;
		store();
	}
	redraw();
}

/* the words of the selection, for other programs */
static char *
seltext(void)
{
	char *buf = NULL;
	size_t len = 0;
	FILE *f = open_memstream(&buf, &len);
	bool any = false;
	if (!f)
		die("open_memstream: %s", strerror(errno));
	for (int i = 0; i < nels; i++)
		if (els[i].sel && *els[i].text) {
			fprintf(f, "%s%s", any ? "\n" : "", els[i].text);
			any = true;
		}
	fclose(f);
	return buf;
}

static void
copy(const Arg *arg)
{
	(void)arg;
	if (!nsel())
		return;
	notify("copied %d", nsel());
	setclip(serialize(true), seltext());
}

static void
cut(const Arg *arg)
{
	copy(arg);
	delsel(arg);
}

static void
pastehere(const char *clip, bool atpointer)
{
	double x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY, dx, dy;
	char err[300];
	int first = parsedoc(clip, err, sizeof err);
	if (first < 0) {
		notify("cannot paste, %s", err);
		return;
	}
	for (int i = first; i < nels; i++)
		if (els[i].name && nametaken(els[i].name, &els[i])) {
			char *old = els[i].name;
			els[i].name = NULL;
			setname(&els[i], old);
			free(old);
		}
	selnone();
	for (int i = first; i < nels; i++) {
		double a, b, c, d;
		bbox(&els[i], &a, &b, &c, &d);
		x0 = MIN(x0, a);
		y0 = MIN(y0, b);
		x1 = MAX(x1, c);
		y1 = MAX(y1, d);
		els[i].sel = true;
	}
	if (first == nels)
		return;
	if (atpointer) {
		Pt p = pointer_in ? s2w(mx, my) : s2w(win_w / 2.0, win_h / 2.0);
		dx = snapv(p.x - (x0 + x1) / 2);
		dy = snapv(p.y - (y0 + y1) / 2);
	} else {
		dx = dy = grid_on ? grid_size : 20;
	}
	for (int i = first; i < nels; i++)
		moveelem(&els[i], dx, dy);
	relayout();
	commit();
	redraw();
}

static void
paste(const Arg *arg)
{
	(void)arg;
	askpaste();
}

static void
duplicate(const Arg *arg)
{
	char *c;
	(void)arg;
	if (!nsel())
		return;
	c = serialize(true);
	pastehere(c, false);
	free(c);
}

static void
selectall(const Arg *arg)
{
	(void)arg;
	for (int i = 0; i < nels; i++)
		els[i].sel = true;
	tool = T_SELECT;
	redraw();
}

static void
restack(bool front)
{
	Elem *tmp;
	int k = 0;
	if (!nsel())
		return;
	tmp = xrealloc(NULL, nels * sizeof *tmp);
	for (int pass = 0; pass < 2; pass++)
		for (int i = 0; i < nels; i++)
			if (els[i].sel == (front ? pass == 1 : pass == 0))
				tmp[k++] = els[i];
	memcpy(els, tmp, nels * sizeof *els);
	free(tmp);
	commit();
	redraw();
}

static void raisesel(const Arg *arg) { (void)arg; restack(true); }
static void lowersel(const Arg *arg) { (void)arg; restack(false); }

static void
zoomat(double sx, double sy, double f)
{
	Pt w = s2w(sx, sy);
	zoom = zoom * f;
	zoom = zoom < 0.1 ? 0.1 : zoom > 8 ? 8 : zoom;
	ox = w.x - sx / zoom;
	oy = w.y - sy / zoom;
	redraw();
}

static void
zoomkey(const Arg *arg)
{
	if (arg->f == 0)
		zoomat(win_w / 2.0, win_h / 2.0, 1 / zoom);
	else
		zoomat(win_w / 2.0, win_h / 2.0, arg->f);
}

static void
fitview(const Arg *arg)
{
	double x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
	(void)arg;
	for (int i = 0; i < nels; i++) {
		double a, b, c, d;
		bbox(&els[i], &a, &b, &c, &d);
		x0 = MIN(x0, a);
		y0 = MIN(y0, b);
		x1 = MAX(x1, c);
		y1 = MAX(y1, d);
	}
	if (x0 > x1) {
		zoom = 1;
		ox = oy = 0;
	} else {
		double zw = (win_w - 80) / MAX(x1 - x0, 1), zh = (win_h - 140) / MAX(y1 - y0, 1);
		zoom = MIN(MIN(zw, zh), 1.5);
		zoom = MAX(zoom, 0.1);
		ox = (x0 + x1) / 2 - win_w / 2.0 / zoom;
		oy = (y0 + y1) / 2 - win_h / 2.0 / zoom;
	}
	redraw();
}

static void
save(const Arg *arg)
{
	char *s = serialize(false);
	(void)arg;
	if (writefile(s))
		notify("saved %s", docpath);
	free(s);
}

static void
quit(const Arg *arg)
{
	(void)arg;
	running = false;
}

/* --------------------------------------------------------------- input */

static bool
dispatch(xkb_keysym_t sym, unsigned m)
{
	for (size_t i = 0; i < LEN(keys); i++)
		if (keys[i].sym == sym && keys[i].mods == m) {
			keys[i].fn(&keys[i].arg);
			return true;
		}
	return false;
}

static void
handle_key(uint32_t key)
{
	xkb_keysym_t sym = xkb_state_key_get_one_sym(xst, key);
	xkb_keysym_t latin = sym;
	xkb_layout_index_t lay;
	const xkb_keysym_t *syms;
	unsigned m = 0;
	struct { const char *name; unsigned bit; } mm[] = {
		{ XKB_MOD_NAME_CTRL, CTRL }, { XKB_MOD_NAME_SHIFT, SHIFT }, { XKB_MOD_NAME_ALT, ALT },
	};

	for (size_t i = 0; i < LEN(mm); i++) {
		xkb_mod_index_t idx = xkb_keymap_mod_get_index(xkm, mm[i].name);
		if (idx != XKB_MOD_INVALID &&
		    xkb_state_mod_index_is_active(xst, idx, XKB_STATE_MODS_EFFECTIVE) > 0 &&
		    !xkb_state_mod_index_is_consumed(xst, key, idx))
			m |= mm[i].bit;
	}
	/* Ukrainian, Russian...: the same key in the first layout */
	lay = xkb_state_key_get_layout(xst, key);
	if (lay != 0 && lay != XKB_LAYOUT_INVALID) {
		xkb_level_index_t lvl = xkb_state_key_get_level(xst, key, lay);
		if (xkb_keymap_key_get_syms_by_level(xkm, key, 0, lvl, &syms) == 1)
			latin = syms[0];
	}
	if (edit_id && edit_key(sym, latin, m, key))
		return;
	/* Shift+letter is the capital letter, whatever the keymap says */
	if ((m & SHIFT) && xkb_keysym_to_upper(sym) != sym) {
		sym = xkb_keysym_to_upper(sym);
		m &= ~SHIFT;
	}
	if (!dispatch(sym, m) && latin != sym)
		dispatch(latin, m);
}

static void
set_cursor(const char *name)
{
	struct wl_cursor *c;
	struct wl_cursor_image *img;

	if (!ptr || !ptr_serial)
		return;
	if (cur_cursor && !strcmp(cur_cursor, name) && ctheme_scale == scale)
		return;
	if (!ctheme || ctheme_scale != scale) {
		const char *sz = getenv("XCURSOR_SIZE");
		int s = sz ? atoi(sz) : 24;
		if (ctheme)
			wl_cursor_theme_destroy(ctheme);
		ctheme = wl_cursor_theme_load(getenv("XCURSOR_THEME"), (s > 0 ? s : 24) * scale, shm);
		ctheme_scale = scale;
	}
	if (!ctheme)
		return;
	if (!(c = wl_cursor_theme_get_cursor(ctheme, name)) &&
	    !(c = wl_cursor_theme_get_cursor(ctheme, "left_ptr")) &&
	    !(c = wl_cursor_theme_get_cursor(ctheme, "default")))
		return;
	img = c->images[0];
	if (!csurf)
		csurf = wl_compositor_create_surface(comp);
	if (comp_ver >= 3)
		wl_surface_set_buffer_scale(csurf, scale);
	wl_pointer_set_cursor(ptr, ptr_serial, csurf, img->hotspot_x / scale, img->hotspot_y / scale);
	wl_surface_attach(csurf, wl_cursor_image_get_buffer(img), 0, 0);
	wl_surface_damage(csurf, 0, 0, img->width, img->height);
	wl_surface_commit(csurf);
	cur_cursor = name;
}

static bool
in_rect(double x, double y, double rx, double ry, double rw, double rh)
{
	return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

static int
handle_at(double sx, double sy)
{
	Elem *e;
	int hl[4], nh;
	if (nsel() != 1 || !(e = firstsel()) || e->id == edit_id)
		return -1;
	nh = nhandles(e, hl);
	for (int k = 0; k < nh; k++) {
		double x, y;
		handle_pos(e, hl[k], &x, &y);
		if (fabs(sx - x) <= handle_px && fabs(sy - y) <= handle_px)
			return hl[k];
	}
	return -1;
}

static void
update_cursor(void)
{
	const char *c = "left_ptr";
	if (drag.mode == D_PAN)
		c = "grabbing";
	else if (drag.mode == D_MOVE)
		c = "fleur";
	else if (drag.mode != D_NONE)
		c = tool == T_SELECT && drag.mode != D_BAND ? "crosshair" : cur_cursor ? cur_cursor : c;
	else if (space_held)
		c = "grab";
	else if (in_rect(mx, my, tbpanel.x, tbpanel.y, tbpanel.w, tbpanel.h))
		c = "left_ptr";
	else if (tool == T_TEXT)
		c = "xterm";
	else if (tool != T_SELECT)
		c = "crosshair";
	else if (handle_at(mx, my) >= 0 || hover_dot > 0)
		c = "crosshair"; /* a handle, or a dot to pull an arrow from */
	else if (topmost(s2w(mx, my), false, 0))
		c = "fleur";
	set_cursor(c);
}

static Pt
angle_snap(Pt a, Pt p)
{
	double ang = atan2(p.y - a.y, p.x - a.x), len = dist(a, p), st = M_PI / 12;
	ang = round(ang / st) * st;
	return P(a.x + len * cos(ang), a.y + len * sin(ang));
}

static void
new_text_at(Pt p)
{
	Elem *e = newelem(K_TEXT);
	e->x = p.x;
	e->y = p.y - e->fsize * 0.65;
	measure(e);
	start_edit(e->id);
}

static void
press_left(uint32_t time)
{
	Pt p = s2w(mx, my);
	bool dbl = last_click_valid && time - last_click_time < 400 &&
	           fabs(mx - last_click_x) < 5 && fabs(my - last_click_y) < 5;
	int id, h, k;
	Elem *e;
	bool was_editing = edit_id != 0;

	last_click_time = time;
	last_click_valid = !dbl; /* a third click is not a second double click */
	last_click_x = mx;
	last_click_y = my;
	if (help_on) {
		help_on = false;
		redraw();
		return;
	}
	if (in_rect(mx, my, tbpanel.x, tbpanel.y, tbpanel.w, tbpanel.h)) {
		for (int i = 0; i < NTOOLS; i++)
			if (in_rect(mx, my, tbtool[i].x, tbtool[i].y, tbtool[i].w, tbtool[i].h))
				settool(&(Arg){ .i = i });
		for (int i = 0; i < NINKS; i++)
			if (in_rect(mx, my, tbink[i].x, tbink[i].y, tbink[i].w, tbink[i].h)) {
				if (mods_now & SHIFT)
					setfillink(i);
				else
					setink(&(Arg){ .i = i });
			}
		return;
	}
	if (edit_id) {
		Elem *ed = byid(edit_id);
		if (ed && hit(ed, p, hit_px / zoom) && !dbl)
			return;
		end_edit();
	}
	if (space_held) {
		drag.mode = D_PAN;
		return;
	}
	drag.start = p;
	drag.sx = mx;
	drag.sy = my;
	drag.changed = false;
	drag.applied = P(0, 0);

	/* the tool stays (keep_tool), so a double click with r o d a l writes
	 * in what is under the pointer: the box the first click made, an arrow */
	if (dbl && tool != T_SELECT && tool != T_PEN && tool != T_ERASE && tool != T_TEXT &&
	    (id = topmost(p, false, 0)) && byid(id)->kind != K_PEN) {
		start_edit(id);
		return;
	}

	switch (tool) {
	case T_SELECT:
		if (!dbl && (h = handle_at(mx, my)) >= 0) {
			e = firstsel();
			drag.id = e->id;
			drag.handle = h;
			if (h == 12) {
				drag.mode = D_BEND;
			} else if (h >= 10) {
				drag.mode = D_ENDPOINT;
				if (h == 10)
					e->a = e->pa = 0;
				else
					e->b = e->pb = 0;
			} else {
				drag.mode = D_RESIZE;
				drag.anchor = P(h == 1 || h == 2 ? e->x : e->x + e->w, h >= 2 ? e->y : e->y + e->h);
			}
			return;
		}
		id = topmost(p, false, 0);
		if (dbl) {
			if (id && (e = byid(id))->kind != K_PEN)
				start_edit(id);
			else if (!id)
				new_text_at(p);
			return;
		}
		/* a dot of the selected shape: pull an arrow from it, as in Freeform */
		if (nsel() == 1 && (e = firstsel()) && isshape(e->kind) && (k = near_dot(e, p))) {
			int from = e->id;
			selnone();
			e = newelem(K_ARROW); /* may move els: from, not a pointer */
			e->a = from;
			e->pa = k;
			addpt(e, p);
			addpt(e, p);
			relayout_one(e);
			drag.id = e->id;
			drag.mode = D_CREATE;
			break;
		}
		if (id) {
			e = byid(id);
			if (mods_now & SHIFT) {
				e->sel = !e->sel;
			} else if (!e->sel) {
				selnone();
				e->sel = true;
			}
			drag.mode = D_MOVE;
		} else {
			if (!(mods_now & SHIFT))
				selnone();
			drag.mode = D_BAND;
		}
		break;
	case T_RECT:
	case T_ELLIPSE:
	case T_DIAMOND:
		selnone();
		e = newelem(tool == T_RECT ? K_RECT : tool == T_ELLIPSE ? K_ELLIPSE : K_DIAMOND);
		drag.anchor = snap(p);
		e->x = drag.anchor.x;
		e->y = drag.anchor.y;
		drag.id = e->id;
		drag.mode = D_CREATE;
		break;
	case T_ARROW:
	case T_LINE:
		selnone();
		id = bind_at(p, 0, &k);
		e = newelem(tool == T_ARROW ? K_ARROW : K_LINE);
		e->a = id;
		e->pa = k;
		/* no grid for arrow and line ends: 20 px jumps made them feel stuck */
		addpt(e, p);
		addpt(e, p);
		drag.id = e->id;
		drag.mode = D_CREATE;
		break;
	case T_PEN:
		selnone();
		e = newelem(K_PEN);
		e->dash = 0;
		addpt(e, p);
		drag.id = e->id;
		drag.mode = D_PEN;
		break;
	case T_TEXT:
		/* the tool stays: a click away from the text only finishes it */
		if (was_editing)
			break;
		selnone();
		id = topmost(p, false, 0);
		if (id && byid(id)->kind != K_PEN)
			start_edit(id);
		else
			new_text_at(p);
		if (!keep_tool)
			tool = T_SELECT;
		break;
	case T_ERASE:
		drag.mode = D_ERASE;
		if ((id = topmost(p, false, 0))) {
			for (int i = 0; i < nels; i++)
				if (els[i].id == id)
					delete_at(i);
			relayout();
			drag.changed = true;
		}
		break;
	}
	redraw();
}

static void
motion(void)
{
	Pt p = s2w(mx, my), d, q;
	Elem *e = drag.id ? byid(drag.id) : NULL;
	int id, k;

	switch (drag.mode) {
	case D_NONE:
		/* arrow and line tools: light up the shape and the dot the arrow
		 * will start from; select tool: the dots of the selected shape,
		 * to pull an arrow from */
		id = 0;
		k = -1;
		if (!space_held && !in_rect(mx, my, tbpanel.x, tbpanel.y, tbpanel.w, tbpanel.h)) {
			Elem *s = firstsel();
			if (tool == T_ARROW || tool == T_LINE) {
				if (!(id = bind_at(p, 0, &k)))
					k = -1;
			} else if (tool == T_SELECT && nsel() == 1 && isshape(s->kind) &&
			           hit(s, p, 3 * dot_px / zoom)) {
				id = s->id;
				k = handle_at(mx, my) >= 0 ? -1 : near_dot(s, p) ? near_dot(s, p) : -1;
			}
		}
		if (id != hover_bind || k != hover_dot) {
			hover_bind = id;
			hover_dot = k;
			redraw();
		}
		update_cursor();
		return;
	case D_PAN:
		ox -= (mx - drag.sx) / zoom;
		oy -= (my - drag.sy) / zoom;
		drag.sx = mx;
		drag.sy = my;
		break;
	case D_CREATE:
		if (!e)
			break;
		if (isshape(e->kind)) {
			q = snap(p);
			if (mods_now & SHIFT) {
				double s = MAX(fabs(q.x - drag.anchor.x), fabs(q.y - drag.anchor.y));
				q = P(drag.anchor.x + (q.x < drag.anchor.x ? -s : s), drag.anchor.y + (q.y < drag.anchor.y ? -s : s));
			}
			e->x = MIN(q.x, drag.anchor.x);
			e->y = MIN(q.y, drag.anchor.y);
			e->w = MAX(fabs(q.x - drag.anchor.x), 1); /* the file has no size 0 */
			e->h = MAX(fabs(q.y - drag.anchor.y), 1);
			relayout();
		} else {
			id = bind_at(p, e->a, &k);
			e->b = id;
			e->pb = k;
			hover_bind = id;
			hover_dot = id ? k : -1;
			e->pt[1] = (mods_now & SHIFT) ? angle_snap(e->pt[0], p) : p; /* no grid, as at the start */
			relayout_one(e);
		}
		break;
	case D_ENDPOINT:
		if (!e)
			break;
		id = bind_at(p, drag.handle == 10 ? e->b : e->a, &k);
		hover_bind = id;
		hover_dot = id ? k : -1;
		/* no grid, as when drawing */
		if (drag.handle == 10) {
			e->a = id;
			e->pa = k;
			e->pt[0] = p;
		} else {
			e->b = id;
			e->pb = k;
			e->pt[1] = p;
		}
		relayout_one(e);
		drag.changed = true;
		break;
	case D_BEND: {
		/* the curve goes through the pointer; a straight arrow becomes curved */
		Pt a, b;
		double dx, dy, l2;
		if (!e)
			break;
		chord(e, &a, &b);
		dx = b.x - a.x;
		dy = b.y - a.y;
		l2 = dx * dx + dy * dy;
		if (l2 < 1)
			break;
		e->bt = ((p.x - a.x) * dx + (p.y - a.y) * dy) / l2;
		e->bs = ((p.y - a.y) * dx - (p.x - a.x) * dy) / l2;
		e->bent = true;
		e->route = R_CURVE;
		relayout(); /* its twins too: they take the free place */
		drag.changed = true;
		break;
	}
	case D_PEN:
		if (e && dist(p, e->pt[e->npt - 1]) * zoom > 1.5)
			addpt(e, p);
		break;
	case D_MOVE:
		d = P(p.x - drag.start.x, p.y - drag.start.y);
		d = snap(d);
		if (d.x != drag.applied.x || d.y != drag.applied.y) {
			if (!drag.changed)
				unbind_moving();
			for (int i = 0; i < nels; i++)
				if (els[i].sel)
					moveelem(&els[i], d.x - drag.applied.x, d.y - drag.applied.y);
			drag.applied = d;
			drag.changed = true;
			relayout();
		}
		break;
	case D_RESIZE:
		if (!e)
			break;
		q = snap(p);
		if (mods_now & SHIFT) {
			double s = MAX(fabs(q.x - drag.anchor.x), fabs(q.y - drag.anchor.y));
			q = P(drag.anchor.x + (q.x < drag.anchor.x ? -s : s), drag.anchor.y + (q.y < drag.anchor.y ? -s : s));
		}
		e->x = MIN(q.x, drag.anchor.x);
		e->y = MIN(q.y, drag.anchor.y);
		e->w = MAX(fabs(q.x - drag.anchor.x), 1);
		e->h = MAX(fabs(q.y - drag.anchor.y), 1);
		relayout();
		drag.changed = true;
		break;
	case D_BAND: {
		double x0 = MIN(drag.start.x, p.x), x1 = MAX(drag.start.x, p.x);
		double y0 = MIN(drag.start.y, p.y), y1 = MAX(drag.start.y, p.y);
		for (int i = 0; i < nels; i++) {
			double a, b, c, dd;
			bbox(&els[i], &a, &b, &c, &dd);
			if (a >= x0 && c <= x1 && b >= y0 && dd <= y1)
				els[i].sel = true;
			else if (!(mods_now & SHIFT))
				els[i].sel = false;
		}
		break;
	}
	case D_ERASE:
		if ((id = topmost(p, false, 0))) {
			for (int i = 0; i < nels; i++)
				if (els[i].id == id) {
					delete_at(i);
					break;
				}
			relayout();
			drag.changed = true;
		}
		break;
	}
	update_cursor();
	redraw();
}

static void
release_left(void)
{
	Elem *e = drag.id ? byid(drag.id) : NULL;
	int mode = drag.mode;

	drag.mode = D_NONE;
	drag.id = 0;
	hover_bind = 0;
	hover_dot = -1;
	switch (mode) {
	case D_CREATE:
		if (!e)
			break;
		if (isshape(e->kind)) {
			if (e->w * zoom < 6 && e->h * zoom < 6) {
				/* a click: a box of the usual size */
				Pt c = snap(drag.start);
				e->w = shape_w;
				e->h = shape_h;
				e->x = snapv(c.x - shape_w / 2);
				e->y = snapv(c.y - shape_h / 2);
			}
			e->sel = true;
		} else {
			/* a click, not a drag: no arrow. One from a dot of the
			 * selected shape leaves it selected, as the click found it */
			if (!e->b && (hypot(mx - drag.sx, my - drag.sy) < 6 ||
			              (byid(e->a) && hit(byid(e->a), e->pt[1], 0)))) { /* or back inside where it began */
				int from = e->a;
				delete_at((int)(e - els));
				if (tool == T_SELECT && (e = byid(from)))
					e->sel = true;
				break;
			}
			e->sel = true;
		}
		relayout();
		commit();
		if (!keep_tool)
			tool = T_SELECT;
		break;
	case D_PEN:
		commit();
		break;
	case D_BEND:
		if (!drag.changed || !e)
			break;
		{
			/* dropped back on the line: a straight arrow, as in Freeform.
			 * The line is the one between the centres, or where the
			 * straight arrow would run now (level, beside its twin); the
			 * middle of the curve that was not bent yet counts too */
			Pt a, b, t = bendpt(e);
			bool back;
			double x, y;
			chord(e, &a, &b);
			back = fabs(e->bs) * dist(a, b) * zoom < 6;
			e->bent = false;
			relayout();
			handle_pos(e, 12, &x, &y);
			a = s2w(x, y);
			back = back || dist(a, t) * zoom < 6;
			e->route = R_STRAIGHT;
			relayout();
			a = e->pt[0];
			b = e->pt[1];
			if (!back && fabs((t.x - a.x) * (b.y - a.y) - (t.y - a.y) * (b.x - a.x)) * zoom >= 6 * dist(a, b)) {
				e->bent = true;
				e->route = R_CURVE;
			}
		}
		relayout();
		commit();
		break;
	case D_MOVE:
	case D_RESIZE:
	case D_ENDPOINT:
	case D_ERASE:
		if (drag.changed) {
			relayout();
			commit();
		}
		break;
	default:
		break;
	}
	update_cursor();
	redraw();
}

/* ----------------------------------------------------------- clipboard */

#define MIME_BOARD "application/x-board"
#define PASTE_MAX  (16 << 20)
#define TEXT_MAX   (64 << 10)

static const char *textmimes[] = {
	"text/plain;charset=utf-8", "UTF8_STRING", "text/plain", "TEXT", "STRING",
};

/* what another program offers: does it have a board, which text type */
typedef struct {
	struct wl_data_offer *wo;
	bool board;
	int text; /* index into textmimes, LEN = none */
} Offer;

static struct wl_data_device_manager *ddm;
static struct wl_data_device *ddev;
static struct wl_data_source *csrc; /* set while the clipboard is ours */
static char *clipboard_board, *clipboard_text;
static uint32_t input_serial;
static Offer *newoffer, *selection;
static struct {
	int fd, edit;
	bool board;
	char *buf;
	size_t len;
} in = { .fd = -1 };

static void
insert_text(const char *raw, size_t len, int edit)
{
	char *s = g_utf8_make_valid(raw, MIN(len, TEXT_MAX)), *d = s;
	Elem *e;

	for (const char *p = s; *p; p++)
		if ((unsigned char)*p >= 0x20 ? *p != 0x7f : *p == '\n' || *p == '\t')
			*d++ = *p;
	while (d > s && d[-1] == '\n')
		d--;
	*d = 0;
	if (!*s) {
		g_free(s);
		return;
	}
	if (edit) {
		if ((e = byid(edit))) {
			edit_insert(e, s);
			measure(e);
			relayout();
		}
	} else {
		Pt p = pointer_in ? s2w(mx, my) : s2w(win_w / 2.0, win_h / 2.0);
		selnone();
		e = newelem(K_TEXT);
		e->x = p.x;
		e->y = p.y - e->fsize * 0.65;
		free(e->text);
		e->text = xstrdup(s);
		e->sel = true;
		namefromtext(e);
		measure(e);
		commit();
	}
	if (len > TEXT_MAX)
		notify("long text: only the first %d KB pasted", TEXT_MAX >> 10);
	g_free(s);
	redraw();
}

static void
offer_free(Offer *o)
{
	if (!o)
		return;
	wl_data_offer_destroy(o->wo);
	free(o);
}

static void
askpaste(void)
{
	int fd[2];
	const char *mime;

	if (csrc) { /* our own: no need to go through a pipe */
		if (!edit_id && clipboard_board)
			pastehere(clipboard_board, true);
		else if (clipboard_text)
			insert_text(clipboard_text, strlen(clipboard_text), edit_id);
		return;
	}
	if (in.fd >= 0)
		return;
	if (!selection || (selection->text == (int)LEN(textmimes) && (edit_id || !selection->board))) {
		notify("no text to paste");
		return;
	}
	in.board = selection->board && !edit_id;
	mime = in.board ? MIME_BOARD : textmimes[selection->text];
	if (pipe2(fd, O_CLOEXEC) < 0)
		return;
	fcntl(fd[0], F_SETFL, O_NONBLOCK);
	wl_data_offer_receive(selection->wo, mime, fd[1]);
	close(fd[1]);
	in.fd = fd[0];
	in.edit = edit_id;
	in.len = 0;
}

/* a piece of the paste arrived; the whole is used at the end */
static void
readpaste(void)
{
	ssize_t n;
	in.buf = xrealloc(in.buf, in.len + 65536 + 1);
	n = read(in.fd, in.buf + in.len, 65536);
	if (n < 0 && (errno == EAGAIN || errno == EINTR))
		return;
	if (n > 0 && (in.len += n) <= PASTE_MAX)
		return;
	close(in.fd);
	in.fd = -1;
	in.buf[in.len] = 0;
	if (n > 0)
		notify("too much to paste");
	else if (n == 0 && in.edit == edit_id && drag.mode == D_NONE) {
		if (!in.board)
			insert_text(in.buf, in.len, in.edit);
		else
			pastehere(in.buf, true);
	}
	free(in.buf);
	in.buf = NULL;
}

static void
src_send(void *d, struct wl_data_source *s, const char *mime, int32_t fd)
{
	const char *p = !strcmp(mime, MIME_BOARD) ? clipboard_board : clipboard_text;
	(void)d;
	(void)s;
	/* a child writes, so that a slow reader cannot freeze the window */
	if (p && fork() == 0) {
		size_t len = strlen(p);
		ssize_t n;
		while (len > 0 && (n = write(fd, p, len)) > 0) {
			p += n;
			len -= n;
		}
		_exit(0);
	}
	close(fd);
}

static void
src_cancelled(void *d, struct wl_data_source *s)
{
	(void)d;
	wl_data_source_destroy(s);
	if (s == csrc)
		csrc = NULL;
}

static void src_target(void *d, struct wl_data_source *s, const char *m) { (void)d; (void)s; (void)m; }

static const struct wl_data_source_listener src_listener = {
	.target = src_target,
	.send = src_send,
	.cancelled = src_cancelled,
};

/* takes both strings; board may be NULL */
static void
setclip(char *board, char *text)
{
	free(clipboard_board);
	free(clipboard_text);
	clipboard_board = board;
	clipboard_text = text;
	if (!ddev)
		return;
	if (csrc)
		wl_data_source_destroy(csrc);
	csrc = wl_data_device_manager_create_data_source(ddm);
	wl_data_source_add_listener(csrc, &src_listener, NULL);
	if (board)
		wl_data_source_offer(csrc, MIME_BOARD);
	if (*text)
		for (size_t i = 0; i < LEN(textmimes); i++)
			wl_data_source_offer(csrc, textmimes[i]);
	wl_data_device_set_selection(ddev, csrc, input_serial);
}

static void
offer_mime(void *d, struct wl_data_offer *wo, const char *mime)
{
	Offer *o = d;
	(void)wo;
	if (!strcmp(mime, MIME_BOARD))
		o->board = true;
	for (int i = 0; i < o->text; i++)
		if (!strcmp(mime, textmimes[i]))
			o->text = i;
}

static const struct wl_data_offer_listener offer_listener = { .offer = offer_mime };

static void
dev_offer(void *d, struct wl_data_device *dd, struct wl_data_offer *wo)
{
	(void)d;
	(void)dd;
	offer_free(newoffer);
	newoffer = xrealloc(NULL, sizeof *newoffer);
	*newoffer = (Offer){ .wo = wo, .text = LEN(textmimes) };
	wl_data_offer_add_listener(wo, &offer_listener, newoffer);
}

static void
dev_selection(void *d, struct wl_data_device *dd, struct wl_data_offer *wo)
{
	(void)d;
	(void)dd;
	offer_free(selection);
	selection = NULL;
	if (wo && newoffer && newoffer->wo == wo) {
		selection = newoffer;
		newoffer = NULL;
	}
}

/* drag and drop is not taken: the offer stays in newoffer until the next */
static void
dev_enter(void *d, struct wl_data_device *dd, uint32_t serial, struct wl_surface *s,
          wl_fixed_t x, wl_fixed_t y, struct wl_data_offer *wo)
{
	(void)d; (void)dd; (void)s; (void)x; (void)y;
	if (wo)
		wl_data_offer_accept(wo, serial, NULL);
}
static void
dev_leave(void *d, struct wl_data_device *dd)
{
	(void)d;
	(void)dd;
	offer_free(newoffer);
	newoffer = NULL;
}
static void dev_motion(void *d, struct wl_data_device *dd, uint32_t t, wl_fixed_t x, wl_fixed_t y) { (void)d; (void)dd; (void)t; (void)x; (void)y; }
static void dev_drop(void *d, struct wl_data_device *dd) { (void)d; (void)dd; }

static const struct wl_data_device_listener dev_listener = {
	.data_offer = dev_offer,
	.enter = dev_enter,
	.leave = dev_leave,
	.motion = dev_motion,
	.drop = dev_drop,
	.selection = dev_selection,
};

/* ------------------------------------------------------------- wayland */

static void
buf_release(void *data, struct wl_buffer *wb)
{
	(void)wb;
	((Buf *)data)->busy = false;
}

static const struct wl_buffer_listener buf_listener = { .release = buf_release };

static void
buf_destroy(Buf *b)
{
	if (!b->wb)
		return;
	cairo_surface_destroy(b->cs);
	wl_buffer_destroy(b->wb);
	munmap(b->data, b->size);
	memset(b, 0, sizeof *b);
}

static Buf *
get_buf(int w, int h)
{
	for (int i = 0; i < 2; i++) {
		Buf *b = &bufs[i];
		struct wl_shm_pool *pool;
		int fd, stride = w * 4;
		if (b->busy)
			continue;
		if (b->wb && (b->w != w || b->h != h))
			buf_destroy(b);
		if (b->wb)
			return b;
		b->size = (size_t)stride * h;
		if ((fd = memfd_create("board", MFD_CLOEXEC)) < 0 || ftruncate(fd, b->size) < 0)
			die("shm: %s", strerror(errno));
		b->data = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		if (b->data == MAP_FAILED)
			die("mmap: %s", strerror(errno));
		pool = wl_shm_create_pool(shm, fd, b->size);
		b->wb = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
		wl_shm_pool_destroy(pool);
		close(fd);
		b->w = w;
		b->h = h;
		b->cs = cairo_image_surface_create_for_data(b->data, CAIRO_FORMAT_ARGB32, w, h, stride);
		wl_buffer_add_listener(b->wb, &buf_listener, b);
		return b;
	}
	return NULL;
}

static void
frame_done(void *data, struct wl_callback *cb, uint32_t t)
{
	(void)data;
	(void)t;
	wl_callback_destroy(cb);
	frame_pending = false;
}

static const struct wl_callback_listener frame_listener = { .done = frame_done };

static void
draw(void)
{
	int bw = win_w * scale, bh = win_h * scale;
	Buf *b = get_buf(bw, bh);
	cairo_t *cr;
	struct wl_callback *cb;

	if (!b)
		return;
	if (!fitted) {
		fitted = true;
		if (nels)
			fitview(NULL);
	}
	cr = cairo_create(b->cs);
	cairo_scale(cr, scale, scale);
	render(cr);
	cairo_destroy(cr);
	cairo_surface_flush(b->cs);
	if (comp_ver >= 3)
		wl_surface_set_buffer_scale(surf, scale);
	wl_surface_attach(surf, b->wb, 0, 0);
	if (comp_ver >= 4)
		wl_surface_damage_buffer(surf, 0, 0, bw, bh);
	else
		wl_surface_damage(surf, 0, 0, win_w, win_h);
	cb = wl_surface_frame(surf);
	wl_callback_add_listener(cb, &frame_listener, NULL);
	frame_pending = true;
	wl_surface_commit(surf);
	b->busy = true;
	need_redraw = false;
}

static void
xdg_surface_configure(void *data, struct xdg_surface *s, uint32_t serial)
{
	(void)data;
	xdg_surface_ack_configure(s, serial);
	configured = true;
	redraw();
}

static const struct xdg_surface_listener xdg_surface_listener = { .configure = xdg_surface_configure };

static void
top_configure(void *data, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *states)
{
	(void)data;
	(void)t;
	(void)states;
	if (w > 0)
		win_w = w;
	if (h > 0)
		win_h = h;
}

static void
top_close(void *data, struct xdg_toplevel *t)
{
	(void)data;
	(void)t;
	running = false;
}

static const struct xdg_toplevel_listener top_listener = {
	.configure = top_configure,
	.close = top_close,
};

static void
wm_ping(void *data, struct xdg_wm_base *b, uint32_t serial)
{
	(void)data;
	xdg_wm_base_pong(b, serial);
}

static const struct xdg_wm_base_listener wm_listener = { .ping = wm_ping };

static void surf_enter(void *d, struct wl_surface *s, struct wl_output *o) { (void)d; (void)s; (void)o; }
static void surf_leave(void *d, struct wl_surface *s, struct wl_output *o) { (void)d; (void)s; (void)o; }
#ifdef WL_SURFACE_PREFERRED_BUFFER_SCALE_SINCE_VERSION
static void
surf_scale(void *d, struct wl_surface *s, int32_t f)
{
	(void)d;
	(void)s;
	if (f > 0 && f != scale) {
		scale = f;
		redraw();
	}
}
static void surf_transform(void *d, struct wl_surface *s, uint32_t t) { (void)d; (void)s; (void)t; }
#endif

static const struct wl_surface_listener surf_listener = {
	.enter = surf_enter,
	.leave = surf_leave,
#ifdef WL_SURFACE_PREFERRED_BUFFER_SCALE_SINCE_VERSION
	.preferred_buffer_scale = surf_scale,
	.preferred_buffer_transform = surf_transform,
#endif
};

static void
ptr_enter(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s, wl_fixed_t x, wl_fixed_t y)
{
	(void)d;
	(void)p;
	(void)s;
	ptr_serial = serial;
	cur_cursor = NULL;
	pointer_in = true;
	mx = wl_fixed_to_double(x);
	my = wl_fixed_to_double(y);
	update_cursor();
}

static void
ptr_leave(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s)
{
	(void)d;
	(void)p;
	(void)serial;
	(void)s;
	pointer_in = false;
	if (drag.mode == D_NONE) {
		hover_bind = 0; /* the arrow tool's highlight */
		hover_dot = -1;
	}
	redraw();
}

static void
ptr_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y)
{
	(void)d;
	(void)p;
	(void)t;
	mx = wl_fixed_to_double(x);
	my = wl_fixed_to_double(y);
	motion();
}

static void
ptr_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t time, uint32_t button, uint32_t state)
{
	(void)d;
	(void)p;
	(void)serial;
	input_serial = serial;
	if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
		if (drag.mode != D_NONE)
			return;
		drag.button = button;
		if (button == BTN_LEFT) {
			press_left(time);
		} else if (button == BTN_MIDDLE) {
			drag.mode = D_PAN;
			drag.sx = mx;
			drag.sy = my;
		}
		if (drag.mode == D_PAN) {
			drag.sx = mx;
			drag.sy = my;
		}
	} else if (button == drag.button && drag.mode != D_NONE) {
		if (drag.mode == D_PAN)
			drag.mode = D_NONE;
		else
			release_left();
	}
	update_cursor();
}

static void
ptr_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t axis, wl_fixed_t value)
{
	double v = wl_fixed_to_double(value);
	(void)d;
	(void)p;
	(void)t;
	if (mods_now & CTRL) {
		if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
			zoomat(mx, my, exp(-v * 0.01));
		return;
	}
	if (axis == WL_POINTER_AXIS_HORIZONTAL_SCROLL || (mods_now & SHIFT))
		ox += v / zoom;
	else
		oy += v / zoom;
	if (drag.mode == D_MOVE || drag.mode == D_BAND || drag.mode == D_CREATE)
		motion();
	redraw();
}

static void ptr_frame(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void ptr_axis_source(void *d, struct wl_pointer *p, uint32_t s) { (void)d; (void)p; (void)s; }
static void ptr_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d; (void)p; (void)t; (void)a; }
static void ptr_axis_discrete(void *d, struct wl_pointer *p, uint32_t a, int32_t v) { (void)d; (void)p; (void)a; (void)v; }

static const struct wl_pointer_listener ptr_listener = {
	.enter = ptr_enter,
	.leave = ptr_leave,
	.motion = ptr_motion,
	.button = ptr_button,
	.axis = ptr_axis,
	.frame = ptr_frame,
	.axis_source = ptr_axis_source,
	.axis_stop = ptr_axis_stop,
	.axis_discrete = ptr_axis_discrete,
};

static void
kbd_keymap(void *d, struct wl_keyboard *k, uint32_t format, int32_t fd, uint32_t size)
{
	char *map;
	(void)d;
	(void)k;
	if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) {
		close(fd);
		return;
	}
	map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (map == MAP_FAILED)
		return;
	if (xst)
		xkb_state_unref(xst);
	if (xkm)
		xkb_keymap_unref(xkm);
	xkm = xkb_keymap_new_from_string(xctx, map, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
	munmap(map, size);
	xst = xkm ? xkb_state_new(xkm) : NULL;
}

static void
kbd_enter(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s, struct wl_array *keys)
{
	(void)d;
	(void)k;
	(void)serial;
	(void)s;
	(void)keys;
}

static void
kbd_leave(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s)
{
	(void)d;
	(void)k;
	(void)serial;
	(void)s;
	rep_key = 0;
	space_held = false;
	mods_now = 0;
}

static void
kbd_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t time, uint32_t key, uint32_t state)
{
	uint32_t code = key + 8;
	xkb_keysym_t sym;
	(void)d;
	(void)k;
	(void)serial;
	(void)time;
	input_serial = serial;
	if (!xst)
		return;
	sym = xkb_state_key_get_one_sym(xst, code);
	if (state != WL_KEYBOARD_KEY_STATE_PRESSED) {
		if (code == rep_key)
			rep_key = 0;
		if (sym == XKB_KEY_space && space_held) {
			space_held = false;
			update_cursor();
		}
		return;
	}
	if (sym == XKB_KEY_space && !edit_id) {
		space_held = true;
		update_cursor();
		return;
	}
	handle_key(code);
	if (xkb_keymap_key_repeats(xkm, code) && rep_rate > 0) {
		rep_key = code;
		rep_next = now_ms() + rep_delay;
	}
}

static void
kbd_modifiers(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t group)
{
	(void)d;
	(void)k;
	(void)serial;
	if (!xst)
		return;
	xkb_state_update_mask(xst, dep, lat, lock, 0, 0, group);
	mods_now = 0;
	if (xkb_state_mod_name_is_active(xst, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0)
		mods_now |= CTRL;
	if (xkb_state_mod_name_is_active(xst, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0)
		mods_now |= SHIFT;
	if (xkb_state_mod_name_is_active(xst, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0)
		mods_now |= ALT;
}

static void
kbd_repeat(void *d, struct wl_keyboard *k, int32_t rate, int32_t delay)
{
	(void)d;
	(void)k;
	rep_rate = rate;
	rep_delay = delay;
	if (rate <= 0)
		rep_key = 0; /* no repeat; and the loop divides by the rate */
}

static const struct wl_keyboard_listener kbd_listener = {
	.keymap = kbd_keymap,
	.enter = kbd_enter,
	.leave = kbd_leave,
	.key = kbd_key,
	.modifiers = kbd_modifiers,
	.repeat_info = kbd_repeat,
};

static void
seat_caps(void *d, struct wl_seat *s, uint32_t caps)
{
	(void)d;
	if ((caps & WL_SEAT_CAPABILITY_POINTER) && !ptr) {
		ptr = wl_seat_get_pointer(s);
		wl_pointer_add_listener(ptr, &ptr_listener, NULL);
	}
	if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !kbd) {
		kbd = wl_seat_get_keyboard(s);
		wl_keyboard_add_listener(kbd, &kbd_listener, NULL);
	}
	if (!(caps & WL_SEAT_CAPABILITY_POINTER) && ptr) {
		wl_pointer_release(ptr);
		ptr = NULL;
		pointer_in = false;
	}
	if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && kbd) {
		wl_keyboard_release(kbd);
		kbd = NULL;
		rep_key = 0;
	}
}

static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }

static const struct wl_seat_listener seat_listener = { .capabilities = seat_caps, .name = seat_name };

static void
reg_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver)
{
	(void)d;
	if (!strcmp(iface, wl_compositor_interface.name)) {
		comp_ver = MIN((int)ver, 6);
		comp = wl_registry_bind(r, name, &wl_compositor_interface, comp_ver);
	} else if (!strcmp(iface, wl_shm_interface.name)) {
		shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
	} else if (!strcmp(iface, wl_seat_interface.name) && !seat) {
		seat = wl_registry_bind(r, name, &wl_seat_interface, MIN(ver, 5));
		wl_seat_add_listener(seat, &seat_listener, NULL);
	} else if (!strcmp(iface, xdg_wm_base_interface.name)) {
		wm = wl_registry_bind(r, name, &xdg_wm_base_interface, MIN(ver, 2));
		xdg_wm_base_add_listener(wm, &wm_listener, NULL);
	} else if (!strcmp(iface, wl_data_device_manager_interface.name)) {
		ddm = wl_registry_bind(r, name, &wl_data_device_manager_interface, 1);
	} else if (!strcmp(iface, xdg_activation_v1_interface.name)) {
		activation = wl_registry_bind(r, name, &xdg_activation_v1_interface, 1);
	}
}

static void reg_remove(void *d, struct wl_registry *r, uint32_t n) { (void)d; (void)r; (void)n; }

static const struct wl_registry_listener reg_listener = { .global = reg_global, .global_remove = reg_remove };

/* ----------------------------------------------------------------- main */

static void
setpaths(int argc, char **argv)
{
	const char *cfg = getenv("XDG_CONFIG_HOME"), *data = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
	if (!home)
		home = "/tmp";
	if (cfg && *cfg)
		snprintf(colorspath, sizeof colorspath, "%s/board/colors", cfg);
	else
		snprintf(colorspath, sizeof colorspath, "%s/.config/board/colors", home);
	if (argc > 1) {
		if (argv[1][0] == '/')
			snprintf(docpath, sizeof docpath, "%s", argv[1]);
		else if (!getcwd(docpath, sizeof docpath)) /* the directory is gone */
			snprintf(docpath, sizeof docpath, "./%s", argv[1]);
		else
			snprintf(docpath + strlen(docpath), sizeof docpath - strlen(docpath), "/%s", argv[1]);
	} else if (data && *data) {
		snprintf(docpath, sizeof docpath, "%s/%s", data, default_file);
	} else {
		snprintf(docpath, sizeof docpath, "%s/.local/share/%s", home, default_file);
	}
}

/* one spelling per file: the name decides whether it is already open, and
 * saving through a link must not replace the link */
static void
canonpath(void)
{
	char real[PATH_MAX], dir[sizeof docpath], *slash;
	if (realpath(docpath, real)) {
		snprintf(docpath, sizeof docpath, "%s", real);
		return;
	}
	mkdirs(docpath);
	snprintf(dir, sizeof dir, "%s", docpath);
	if (!(slash = strrchr(dir, '/')))
		return;
	*slash = 0;
	if (realpath(*dir ? dir : "/", real) &&
	    strlen(real) + strlen(slash + 1) + 2 <= sizeof docpath) {
		char base[sizeof docpath];
		snprintf(base, sizeof base, "%s", slash + 1);
		strcpy(docpath, strcmp(real, "/") ? real : ""); /* fits: checked above */
		strcat(docpath, "/");
		strcat(docpath, base);
	}
}

/* started from a key or a menu nobody sees stderr */
static void
refuse(const char *fmt, ...)
{
	char msg[PATH_MAX + 256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
	fprintf(stderr, "board: %s\n", msg);
	if (!isatty(STDERR_FILENO))
		execlp("notify-send", "notify-send", "-u", "critical", "Board", msg, (char *)NULL);
	exit(1);
}

/*
 * One window per file. The first board holds an abstract socket named after
 * the file (the kernel drops it when the process dies, so nothing goes
 * stale); a second one hands over its activation token and leaves.
 */
static int
onlyone(void)
{
	struct sockaddr_un sa = { .sun_family = AF_UNIX };
	const char *tok = getenv("XDG_ACTIVATION_TOKEN");
	uint64_t h = 14695981039346656037u;
	socklen_t sl;
	int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);

	if (fd < 0)
		die("socket: %s", strerror(errno));
	for (const char *p = docpath; *p; p++)
		h = (h ^ (unsigned char)*p) * 1099511628211u;
	sl = offsetof(struct sockaddr_un, sun_path) + 1 +
	     snprintf(sa.sun_path + 1, sizeof sa.sun_path - 1, "board-%u-%016llx",
	              (unsigned)getuid(), (unsigned long long)h);
	if (bind(fd, (struct sockaddr *)&sa, sl) == 0)
		return fd;
	if (errno != EADDRINUSE)
		die("socket: %s", strerror(errno));
	if (!tok)
		tok = "";
	sendto(fd, tok, strlen(tok) + 1, MSG_NOSIGNAL, (struct sockaddr *)&sa, sl);
	fprintf(stderr, "board: %s is already open\n", docpath);
	exit(0);
}

static void
overlap(const Elem *a, const Elem *b)
{
	bool ina = b->x >= a->x && b->y >= a->y && b->x + b->w <= a->x + a->w && b->y + b->h <= a->y + a->h;
	bool inb = a->x >= b->x && a->y >= b->y && a->x + a->w <= b->x + b->w && a->y + a->h <= b->y + b->h;
	if (!ina && !inb && a->x < b->x + b->w && b->x < a->x + a->w && a->y < b->y + b->h && b->y < a->y + a->h)
		printf("line %d: %s overlaps %s (line %d)\n", b->line, b->name, a->name, a->line);
}

/* board export FILE OUT, board check FILE: without a window */
static int
headless(const char *file, const char *out)
{
	char err[300], *doc = readfile(file);
	const char *bad;

	if (!doc) {
		fprintf(stderr, "%s: %s\n", file, strerror(errno));
		return 1;
	}
	if (!loadstring(doc, err, sizeof err)) {
		fprintf(stderr, "%s: %s\n", file, err);
		return 1;
	}
	free(doc);
	if (out) {
		if ((bad = exportto(out, false)))
			fprintf(stderr, "%s: %s\n", out, bad);
		return bad != NULL;
	}
	/* mistakes that load fine but look bad */
	for (int i = 0; i < nels; i++) {
		const Elem *e = &els[i];
		if (!bindable(e))
			continue;
		if (isshape(e->kind) && *e->text) {
			PangoLayout *l = elayout(mcr, e);
			double lw, lh;
			lsize(l, &lw, &lh);
			g_object_unref(l);
			if (lh > e->h * (e->kind == K_RECT ? 1 : 0.7))
				printf("line %d: the text of %s does not fit, it is %.0f high\n", e->line, e->name, lh);
		}
		for (int j = 0; j < i; j++)
			if (bindable(&els[j]))
				overlap(&els[j], e);
	}
	return 0;
}

int
main(int argc, char **argv)
{
	struct wl_registry *reg;
	cairo_surface_t *ms;
	sigset_t mask;
	int sfd, only;
	bool cli;
	char *doc, err[300], title[sizeof docpath + 16];
	const char *base;

	/* theme.sh sends SIGUSR1 to every board, also to board check and to
	 * one still starting: by default it would kill them */
	sigemptyset(&mask);
	sigaddset(&mask, SIGUSR1);
	sigprocmask(SIG_BLOCK, &mask, NULL);

	if (argc > 1 && (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help"))) {
		puts("usage: board [file]                       (? inside for keys)\n"
		     "       board export file out.png|svg|pdf  draw it without a window\n"
		     "       board check file                   errors, overlaps, texts that do not fit");
		return 0;
	}
	cli = (argc == 4 && !strcmp(argv[1], "export")) || (argc == 3 && !strcmp(argv[1], "check"));
	if (!cli && argc > 2) {
		fputs("board: one file at a time, see board --help\n", stderr);
		return 1;
	}
	setpaths(cli ? 1 : argc, argv);
	if (!cli) {
		/* room for .tmp and .png at the end */
		if (strlen(docpath) >= PATH_MAX)
			refuse("the path is too long: %.200s...", docpath);
		canonpath();
		only = onlyone();
		unsetenv("XDG_ACTIVATION_TOKEN");
		signal(SIGCHLD, SIG_IGN); /* clipboard writers */
	}
	loadcolors();
	cur_wi = def_width;
	cur_fi = def_fsize;
	cur_route = def_route;
	grid_on = grid_default;

	canvas_fo = cairo_font_options_create();
	cairo_font_options_set_hint_metrics(canvas_fo, CAIRO_HINT_METRICS_OFF);
	cairo_font_options_set_hint_style(canvas_fo, CAIRO_HINT_STYLE_NONE);
	ms = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
	mcr = cairo_create(ms);

	if (cli)
		return headless(argv[2], argc == 4 ? argv[3] : NULL);

	if ((doc = readfile(docpath))) {
		if (*doc && !loadstring(doc, err, sizeof err))
			refuse("%s, %s. Left as it is", docpath, err);
		free(doc);
	} else if (errno != ENOENT) {
		refuse("cannot read %s: %s", docpath, strerror(errno));
	}
	hist = xrealloc(NULL, sizeof *hist);
	hist[0] = serialize(false);
	nhist = 1;
	hcur = 0;

	sigaddset(&mask, SIGINT);
	sigaddset(&mask, SIGTERM);
	sigprocmask(SIG_BLOCK, &mask, NULL);
	sfd = signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);

	if (!(dpy = wl_display_connect(NULL)))
		die("cannot connect to a Wayland compositor");
	xctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	reg = wl_display_get_registry(dpy);
	wl_registry_add_listener(reg, &reg_listener, NULL);
	wl_display_roundtrip(dpy);
	if (!comp || !shm || !wm)
		die("the compositor lacks wl_compositor, wl_shm or xdg_wm_base");

	if (ddm && seat) {
		ddev = wl_data_device_manager_get_data_device(ddm, seat);
		wl_data_device_add_listener(ddev, &dev_listener, NULL);
	}

	surf = wl_compositor_create_surface(comp);
	wl_surface_add_listener(surf, &surf_listener, NULL);
	xsurf = xdg_wm_base_get_xdg_surface(wm, surf);
	xdg_surface_add_listener(xsurf, &xdg_surface_listener, NULL);
	top = xdg_surface_get_toplevel(xsurf);
	xdg_toplevel_add_listener(top, &top_listener, NULL);
	base = strrchr(docpath, '/');
	snprintf(title, sizeof title, "board - %s", base ? base + 1 : docpath);
	xdg_toplevel_set_title(top, title);
	xdg_toplevel_set_app_id(top, "board");
	wl_surface_commit(surf);

	while (running) {
		struct pollfd fds[4] = {
			{ wl_display_get_fd(dpy), POLLIN, 0 }, { sfd, POLLIN, 0 },
			{ only, POLLIN, 0 }, { in.fd, POLLIN, 0 }, /* fd -1 is skipped */
		};
		long long now = now_ms(), wake = -1;
		int timeout;

		if (wl_display_dispatch_pending(dpy) < 0)
			break;
		if (rep_key && now >= rep_next) {
			handle_key(rep_key);
			rep_next = now + 1000 / rep_rate;
		}
		if (toast_until && now >= toast_until) {
			toast_until = 0;
			redraw();
		}
		if (need_redraw && configured && !frame_pending)
			draw();

		if (rep_key)
			wake = rep_next;
		if (toast_until && (wake < 0 || toast_until < wake))
			wake = toast_until;
		timeout = wake < 0 ? -1 : (int)MAX(wake - now_ms(), 0);

		while (wl_display_prepare_read(dpy) != 0)
			wl_display_dispatch_pending(dpy);
		if (wl_display_flush(dpy) < 0 && errno != EAGAIN) {
			wl_display_cancel_read(dpy);
			break;
		}
		fds[3].fd = in.fd; /* a paste may have started above */
		if (poll(fds, 4, timeout) < 0 && errno != EINTR) {
			wl_display_cancel_read(dpy);
			break;
		}
		if (fds[0].revents & POLLIN) {
			if (wl_display_read_events(dpy) < 0)
				break;
		} else {
			wl_display_cancel_read(dpy);
		}
		if (fds[0].revents & (POLLERR | POLLHUP))
			break;
		if (fds[3].revents)
			readpaste();
		if (fds[2].revents & POLLIN) {
			char tok[512];
			ssize_t n = recv(only, tok, sizeof tok - 1, 0);
			if (n >= 0) {
				tok[n] = 0;
				if (activation && *tok)
					xdg_activation_v1_activate(activation, tok, surf);
				notify("already open here");
			}
		}
		if (fds[1].revents & POLLIN) {
			struct signalfd_siginfo si;
			while (read(sfd, &si, sizeof si) == sizeof si) {
				if (si.ssi_signo == SIGUSR1) {
					loadcolors();
					for (int i = 0; i < nels; i++)
						measure(&els[i]);
					relayout();
					redraw();
				} else {
					running = false;
				}
			}
		}
	}
	if (edit_id)
		end_edit();
	return 0;
}
