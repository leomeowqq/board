/* arrows.h - where an arrow runs between two shapes. C99 and libm only.
 *
 *     Route r;
 *     route(&a, &b, kind, bend, off, shapes, nshapes, &r);
 *
 * A pure function: no state, no malloc. The same board always looks the
 * same. y grows downwards. Straight and elbow: r.p[] are corners. Curved:
 * r.p[] is one cubic (4 points). r.f[] is the same path as short lines, for
 * hit tests, the label, the box and the head.
 */
#ifndef ARROWS_H
#define ARROWS_H
#include <math.h>
#include <stdbool.h>
#include <stddef.h>

#ifndef BOARD_PT /* board.c has these already */
typedef struct { double x, y; } Pt;
static inline Pt P(double x, double y) { return (Pt){ x, y }; }
static inline double dist(Pt a, Pt b) { return hypot(a.x - b.x, a.y - b.y); }
#endif

#define A_GAP    6.0   /* from the tip to the outline */
#define A_PAD    24.0  /* elbow: how far from a shape a line goes around it */
#define A_MIN    14.0  /* no arrow is shorter */
#define A_CORNER 60.0  /* elbow: a corner costs as much as this many px */
#define A_NEAR   6.0   /* elbow: nearer to another shape is a hit */
#define A_OBS    24    /* elbow: other shapes looked at */

enum { SH_RECT, SH_ELLIPSE, SH_DIAMOND };
enum { UP, RIGHT, DOWN, LEFT, AUTO, POINT };  /* where an end holds on */
enum { STRAIGHT, CURVED, ELBOW };
typedef struct { int shape; double x, y, w, h; } Box;
typedef struct {
	const Box *box;   /* NULL: a free end at p */
	int at;           /* UP..LEFT: middle of that side, AUTO, or POINT */
	double u, v;      /* POINT: 0..1 across the box */
	Pt p;
} End;
typedef struct {
	Pt p[8], f[40], handle;  /* handle: the middle one, that bends it */
	int n, nf, kind;
	double len, radius;      /* radius: of the corners, for drawing */
	bool canbend;
} Route;

static inline Pt along(Pt p, Pt d, double k) { return P(p.x + d.x * k, p.y + d.y * k); }
static inline Pt lerp(Pt a, Pt b, double t) { return P(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t); }
static inline Pt mid(const Box *b) { return P(b->x + b->w / 2, b->y + b->h / 2); }
static inline double ax(Pt p, int vert) { return vert ? p.y : p.x; }
static inline Pt dir(int s) { static const Pt d[4] = { {0,-1}, {1,0}, {0,1}, {-1,0} }; return d[s & 3]; }
static inline bool inbox(const Box *b, Pt p, double m) { return p.x > b->x - m && p.x < b->x + b->w + m && p.y > b->y - m && p.y < b->y + b->h + m; }

/* from o inside the shape along the unit vector d: how far to the outline
 * grown by gap */
static inline double
rayto(const Box *b, Pt o, Pt d, double gap)
{
	Pt c = mid(b), q = P(o.x - c.x, o.y - c.y);
	double w = fmax(b->w / 2, .01), h = fmax(b->h / 2, .01), t = 1e9;
	if (b->shape == SH_DIAMOND) {
		double k = 1 + gap * hypot(w, h) / (w * h);
		w *= k, h *= k;
		for (int i = 0; i < 4; i++) {
			double sx = (i & 1 ? 1 : -1) / w, sy = (i & 2 ? 1 : -1) / h, s = sx * d.x + sy * d.y;
			if (s > 1e-12)
				t = fmin(t, (1 - sx * q.x - sy * q.y) / s);
		}
		return fmax(t, 0);
	}
	w += gap, h += gap;
	if (b->shape == SH_ELLIPSE) {
		double ex = d.x / w, ey = d.y / h, qx = q.x / w, qy = q.y / h;
		double A = ex * ex + ey * ey, B = ex * qx + ey * qy, C = qx * qx + qy * qy - 1;
		return fmax((-B + sqrt(fmax(B * B - A * C, 0))) / A, 0);
	}
	if (fabs(d.x) > 1e-12) t = fmin(t, (copysign(w, d.x) - q.x) / d.x);
	if (fabs(d.y) > 1e-12) t = fmin(t, (copysign(h, d.y) - q.y) / d.y);
	return fmax(t, 0);
}

/* the same, but at a sharp corner the gap does not grow without end */
static inline double
ray(const Box *b, Pt o, Pt d, double gap)
{
	double t = rayto(b, o, d, gap);
	return b->shape == SH_RECT ? t : fmin(t, rayto(b, o, d, 0) + 2 * gap);
}

/* an end made ready: a free point is a box of size 0 */
typedef struct { Box b; int at; double gap; Pt aim; bool free; } Ready;

static inline Ready
ready(const End *e)
{
	Ready r = { .at = e->at };
	if (!e->box) {
		r.b = (Box){ SH_RECT, e->p.x, e->p.y, 0, 0 };
		r.aim = e->p, r.at = AUTO, r.free = true;
		return r;
	}
	r.b = *e->box;
	r.gap = A_GAP;
	r.aim = e->at == POINT ? P(r.b.x + e->u * r.b.w, r.b.y + e->v * r.b.h) : mid(&r.b);
	return r;
}

/* the middle part of a side where a level arrow may land: not at the corner
 * of a box, not on the flank of a diamond */
static inline double
core(const Ready *e, int vert)
{
	static const double part[] = { 0.65, 0.5, 0.25 };
	return e->at == AUTO ? (vert ? e->b.h : e->b.w) / 2 * part[e->b.shape] : 0;
}

/* the largest box inside the shape: what a line must not run through */
static inline Box
inner(const Ready *e)
{
	static const double part[] = { 1, 0.707, 0.5 };
	double k = part[e->b.shape];
	Pt c = mid(&e->b);
	return (Box){ SH_RECT, c.x - e->b.w * k / 2, c.y - e->b.h * k / 2, e->b.w * k, e->b.h * k };
}

/* the side a POINT belongs to */
static inline int
sideof(const Ready *e)
{
	Pt c = mid(&e->b);
	double u = (e->aim.x - c.x) / fmax(e->b.w, .01), v = (e->aim.y - c.y) / fmax(e->b.h, .01);
	return fabs(u) >= fabs(v) ? (u >= 0 ? RIGHT : LEFT) : (v >= 0 ? DOWN : UP);
}

/* The rule that makes arrows level. Along one axis every end has a range it
 * may land in: AUTO the middle part of the side, the others one point. If
 * the ranges share something, both ends take one place in it, nearer to the
 * centre of the smaller shape. If not, the centres; for a straight arrow with a slide in between, so that it does
 * not jump while a shape is dragged. */
static inline bool
level(const Ready *a, const Ready *b, int vert, bool slide, double *pa, double *pb)
{
	double ha = core(a, vert), hb = core(b, vert);
	double ca = ax(a->aim, vert), cb = ax(b->aim, vert);
	double lo = fmax(ca - ha, cb - hb), hi = fmin(ca + ha, cb + hb), s;
	*pa = ca, *pb = cb;
	if (lo <= hi) {
		s = ha + hb > 0 ? (ca * hb + cb * ha) / (ha + hb) : ca;
		*pa = *pb = fmax(lo, fmin(hi, s));
		return true;
	}
	if (slide && ha + hb > 0) {
		s = fmax(0, 1 - (lo - hi) / fmax(ha, hb));
		*pa += (ca < cb ? ha : -ha) * s;
		*pb += (ca < cb ? -hb : hb) * s;
	}
	return false;
}

/* the sides that face each other: along the axis with the wider gap
 * BETWEEN the boxes (not between the centres!) */
static inline int
facing(const Box *a, const Box *b)
{
	double gx = fmax(b->x - a->x - a->w, a->x - b->x - b->w);
	double gy = fmax(b->y - a->y - a->h, a->y - b->y - b->h);
	Pt ca = mid(a), cb = mid(b);
	return gx + 1 >= gy ? (cb.x >= ca.x ? RIGHT : LEFT) : (cb.y >= ca.y ? DOWN : UP);
}

/* the tip on side s at coordinate c, at the gap from the outline */
static inline Pt
port(const Ready *e, int s, double c)
{
	Pt o = mid(&e->b);
	if (e->free)
		return e->aim;
	if (s & 1)
		o.y = fmax(e->b.y + 1, fmin(e->b.y + e->b.h - 1, c));
	else
		o.x = fmax(e->b.x + 1, fmin(e->b.x + e->b.w - 1, c));
	return along(o, dir(s), ray(&e->b, o, dir(s), e->gap));
}

static inline Pt
cubic(const Pt *q, double t)
{
	double s = 1 - t, a = s * s * s, b = 3 * s * s * t, c = 3 * s * t * t, d = t * t * t;
	return P(a * q[0].x + b * q[1].x + c * q[2].x + d * q[3].x, a * q[0].y + b * q[1].y + c * q[2].y + d * q[3].y);
}

static inline void
flatten(Route *r)
{
	r->nf = 0;
	if (r->kind == CURVED)
		for (int i = 0; i <= 32; i++)
			r->f[r->nf++] = cubic(r->p, i / 32.0);
	else
		for (int i = 0; i < r->n; i++)
			r->f[r->nf++] = r->p[i];
	r->len = 0;
	for (int i = 0; i + 1 < r->nf; i++)
		r->len += dist(r->f[i], r->f[i + 1]);
}

static inline void
twopoints(Route *r, Pt a, Pt b)
{
	r->kind = STRAIGHT, r->n = 2, r->p[0] = a, r->p[1] = b;
	r->handle = lerp(a, b, 0.5), r->canbend = true;
}

/* Pull the middle of a finished straight or curved arrow px to the right of
 * its direction: an arc through that point m, with one cubic. Whatever k is,
 * the cubic passes m at t = 1/2, so the handle stays under the mouse. With
 * k = (1 - s^2) / 3, s = 2 * height / chord, it is a circle (to about 1% up
 * to a half circle). */
static inline void
bendit(const Ready *a, const Ready *b, double px, Route *r)
{
	Pt e = r->f[r->nf - 1], c = P(e.x - r->f[0].x, e.y - r->f[0].y), m, t[2], h;
	double l = fmax(hypot(c.x, c.y), 1e-6), k = 1 / 3.0, s;
	m = P(r->handle.x - c.y / l * px, r->handle.y + c.x / l * px);
	t[0] = a->aim, t[1] = b->aim;
	for (int pass = 0; pass < 2; pass++) {
		h = P(4 / 3.0 * (m.x - (t[0].x + t[1].x) / 2), 4 / 3.0 * (m.y - (t[0].y + t[1].y) / 2));
		s = 1.5 * hypot(h.x, h.y) / fmax(dist(t[0], t[1]), 1e-6);
		k = fmax((1 - s * s) / 3, -0.25);
		r->p[1] = lerp(t[0], t[1], k), r->p[2] = lerp(t[1], t[0], k);
		r->p[1] = P(r->p[1].x + h.x, r->p[1].y + h.y), r->p[2] = P(r->p[2].x + h.x, r->p[2].y + h.y);
		for (int i = 0; i < 2 && !pass; i++) { /* from the centres out to the outlines */
			const Ready *q = i ? b : a;
			l = dist(q->aim, r->p[1 + i]);
			if (q->at < AUTO)
				t[i] = port(q, q->at, ax(q->aim, q->at & 1));
			else if (!q->free && l > 1e-6) {
				Pt d = P((r->p[1 + i].x - q->aim.x) / l, (r->p[1 + i].y - q->aim.y) / l);
				t[i] = along(q->aim, d, ray(&q->b, q->aim, d, q->gap));
			}
		}
	}
	r->kind = CURVED, r->n = 4, r->p[0] = t[0], r->p[3] = t[1];
	r->handle = m;
}

static inline void
straight(const Ready *a, const Ready *b, double off, Route *r)
{
	double x0, y0, x1, y1, l, room, k = 1;
	Pt A, B, d, back;
	level(a, b, 0, true, &x0, &x1);
	level(a, b, 1, true, &y0, &y1);
	A = a->at < AUTO ? port(a, a->at, ax(a->aim, a->at & 1)) : P(x0, y0);
	B = b->at < AUTO ? port(b, b->at, ax(b->aim, b->at & 1)) : P(x1, y1);
	l = dist(A, B);
	d = l > 1e-6 ? P((B.x - A.x) / l, (B.y - A.y) / l) : P(1, 0);
	/* side by side with its twins; "side" must not depend on direction */
	back = d.x > 0 || (d.x == 0 && d.y > 0) ? P(-d.y, d.x) : P(d.y, -d.x);
	if (a->at == AUTO && !a->free) A = along(A, back, off);
	if (b->at == AUTO && !b->free) B = along(B, back, off);
	back = P(-d.x, -d.y);
	if (a->at >= AUTO && !a->free) x0 = ray(&a->b, A, d, 0), y0 = ray(&a->b, A, d, a->gap); else x0 = y0 = 0;
	if (b->at >= AUTO && !b->free) x1 = ray(&b->b, B, back, 0), y1 = ray(&b->b, B, back, b->gap); else x1 = y1 = 0;
	/* the gaps shrink before the arrow does, and it never turns around */
	room = l - x0 - x1;
	if (room - (y0 - x0) - (y1 - x1) < A_MIN)
		k = fmax(0, fmin(1, (room - A_MIN) / fmax(y0 - x0 + y1 - x1, .01)));
	A = along(A, d, x0 + (y0 - x0) * k);
	B = along(B, back, x1 + (y1 - x1) * k);
	if ((B.x - A.x) * d.x + (B.y - A.y) * d.y < A_MIN / 2) {
		Pt m = lerp(A, B, 0.5);
		A = along(m, d, -A_MIN / 2), B = along(m, d, A_MIN / 2);
	}
	twopoints(r, A, B);
}

/* One shape inside the other: from the inner one level to the wall, on the
 * side with the most room. */
static inline bool
nested(const Ready *a, const Ready *b, double off, Route *r)
{
	for (int k = 0; k < 2; k++) {
		const Ready *o = k ? b : a, *i = k ? a : b;
		double room, best = -1;
		int s = 0;
		Pt q, w;
		if (o->free || o->at != AUTO || i->at != AUTO || i->b.x < o->b.x || i->b.y < o->b.y ||
		    i->b.x + i->b.w > o->b.x + o->b.w || i->b.y + i->b.h > o->b.y + o->b.h || i->b.w * i->b.h >= o->b.w * o->b.h)
			continue;
		for (int j = 0; j < 4; j++) {
			room = ray(&o->b, i->aim, dir(j), 0) - ray(&i->b, i->aim, dir(j), 0);
			if (room > best + 1)
				best = room, s = j;
		}
		w = s & 1 ? P(i->aim.x, i->aim.y + off) : P(i->aim.x + off, i->aim.y);
		q = port(i, s, ax(w, s & 1));
		w = along(w, dir(s), fmax(ray(&o->b, w, dir(s), 0) - A_GAP, dist(q, w) + A_MIN));
		twopoints(r, k ? q : w, k ? w : q);
		r->canbend = false;
		return true;
	}
	return false;
}

/* How far a control point stands from its end; v goes to the other end, n
 * points out of this side, m out of the other. Between facing sides not
 * much past the middle, or the curve makes a wave. */
static inline double
reach(Pt v, Pt n, Pt m)
{
	double D = hypot(v.x, v.y), f = v.x * n.x + v.y * n.y;
	if (f <= 0)
		return 0.25 * D + 6.25 * sqrt(-f);
	return fmax(0.5 * f, n.x * m.x + n.y * m.y < -0.5 ? fmin(0.25 * D, f + 24) : 0.4 * D);
}

/* what an axis-parallel segment runs through */
static inline bool
cuts(Pt a, Pt b, const Box *o, double m)
{
	return fmax(a.x, b.x) > o->x - m && fmin(a.x, b.x) < o->x + o->w + m &&
	       fmax(a.y, b.y) > o->y - m && fmin(a.y, b.y) < o->y + o->h + m;
}

/* add a corner; false: the path would turn back on itself */
static inline bool
corner(Pt *q, int *n, Pt p)
{
	if (*n && dist(q[*n - 1], p) < 1e-6)
		return true;
	if (*n > 1) {
		Pt a = q[*n - 2], b = q[*n - 1];
		double dot = (b.x - a.x) * (p.x - b.x) + (b.y - a.y) * (p.y - b.y);
		if (dot < -1e-6)
			return false;
		if (dot > 1e-6)
			(*n)--; /* straight on: b is no corner */
	}
	q[(*n)++] = p;
	return true;
}

/* A path from tip a through a2, over the line "x = c" (via 0) or "y = c"
 * (via 1), or with a single corner (via 2, 3), through b2 to b. */
static inline int
viapath(Pt a, Pt a2, Pt b2, Pt b, int via, double c, Pt *q)
{
	int n = 0;
	Pt m0 = via == 0 ? P(c, a2.y) : via == 1 ? P(a2.x, c) : via == 2 ? P(b2.x, a2.y) : P(a2.x, b2.y);
	Pt m1 = via == 0 ? P(c, b2.y) : via == 1 ? P(b2.x, c) : m0;
	return corner(q, &n, a) && corner(q, &n, a2) && corner(q, &n, m0) &&
	       corner(q, &n, m1) && corner(q, &n, b2) && corner(q, &n, b) ? n : 0;
}

/* Right angles. Not a maze search: a path is two stubs and ONE line
 * between them, and that line is tried in the few places where it can make
 * sense: in the middle of the gap, and beside every shape around. The
 * cheapest one wins: length + corners + a lot for running through things. */
static inline double
elbow(const Ready *a, const Ready *b, int sa, int sb, Pt A, Pt B, const Box *const *obs, int nobs, double bend, double off, double limit, Route *r)
{
	Pt na = dir(sa), nb = dir(sb), a2, b2, q[8];
	double ahead = (B.x - A.x) * na.x + (B.y - A.y) * na.y, k = A_PAD, best = limit, bc = 0;
	double c[2][3 + 2 * A_OBS];
	int n, nc = 0, bv = -1;
	Box ia = inner(a), ib = inner(b);

	off = (B.x - A.x) * (B.y - A.y) > 0 ? -off : off; /* twins: the outer one stays outside */
	if (((sa + 2) & 3) == sb && ahead > 0)
		k = fmin(k, fmax(ahead / 2 - fabs(off), ahead / 4));
	a2 = along(A, na, k), b2 = along(B, nb, k);
	for (int v = 0; v < 2; v++) {
		double a0 = v ? a->b.y : a->b.x, a1 = a0 + (v ? a->b.h : a->b.w);
		double b0 = v ? b->b.y : b->b.x, b1 = b0 + (v ? b->b.h : b->b.w);
		nc = 0;
		c[v][nc++] = a1 <= b0 ? (a1 + b0) / 2 : b1 <= a0 ? (b1 + a0) / 2 : (ax(a2, v) + ax(b2, v)) / 2;
		c[v][0] += off;
		c[v][nc++] = fmin(a0, b0) - A_PAD;
		c[v][nc++] = fmax(a1, b1) + A_PAD;
		for (int i = 0; i < nobs; i++) {
			c[v][nc++] = (v ? obs[i]->y : obs[i]->x) - A_PAD / 2;
			c[v][nc++] = (v ? obs[i]->y + obs[i]->h : obs[i]->x + obs[i]->w) + A_PAD / 2;
		}
	}
	for (int v = 0; v < 4; v++)
		for (int i = 0; i < (v < 2 ? nc : 1); i++) {
			double cost = 0;
			if (!(n = viapath(A, a2, b2, B, v, v < 2 ? c[v][i] : 0, q)))
				continue;
			for (int j = 0; j + 1 < n; j++)
				cost += dist(q[j], q[j + 1]) + (j ? A_CORNER : 0);
			for (int j = 0; j + 1 < n && cost < best; j++) {
				cost += 2000 * ((!a->free && cuts(q[j], q[j + 1], &ia, 0)) + (!b->free && cuts(q[j], q[j + 1], &ib, 0)));
				for (int o = 0; o < nobs; o++)
					cost += 600 * cuts(q[j], q[j + 1], obs[o], A_NEAR);
			}
			if (cost < best - 0.01)
				best = cost, bv = v, bc = v < 2 ? c[v][i] : 0;
		}
	if (bv < 0)
		return 1e18;
	r->kind = ELBOW, r->radius = 8, r->canbend = false;
	r->n = 0;
	for (int i = 0; i < 8 && !r->n; i++, bend = i < 7 ? bend / 2 : 0) /* as far as it can go */
		r->n = viapath(A, a2, b2, B, bv, bc + bend, r->p);
	r->handle = lerp(A, B, 0.5);
	if (r->n >= 4 && bv < 2) { /* the segment that lies on the line */
		for (int i = 1; i + 2 < r->n; i++)
			if (fabs(ax(r->p[i], bv) - bc - bend * (bend != 0)) < 0.02 && fabs(ax(r->p[i + 1], bv) - ax(r->p[i], bv)) < 0.02)
				r->handle = lerp(r->p[i], r->p[i + 1], 0.5), r->canbend = true;
	}
	return best;
}

static inline double
curved(const Ready *a, const Ready *b, int sa, int sb, Pt A, Pt B, Route *r)
{
	double cost;
	Box ia = inner(a), ib = inner(b);
	r->kind = CURVED, r->n = 4, r->canbend = true;
	r->p[0] = A, r->p[3] = B;
	r->p[1] = along(A, dir(sa), reach(P(B.x - A.x, B.y - A.y), dir(sa), dir(sb)));
	r->p[2] = along(B, dir(sb), reach(P(A.x - B.x, A.y - B.y), dir(sb), dir(sa)));
	r->handle = cubic(r->p, 0.5);
	flatten(r);
	cost = r->len;
	for (int i = 1; i + 1 < r->nf; i++)
		cost += 200 * ((!a->free && inbox(&ia, r->f[i], 0)) + (!b->free && inbox(&ib, r->f[i], 0)));
	return cost;
}

/* off: 0, or for the k-th of n arrows between the same two shapes
 * (k - (n-1)/2.0) * 28, counted the same way for both directions */
static inline void
route(const End *ea, const End *eb, int kind, double bend, double off, const Box *shapes, int nshapes, Route *r)
{
	Ready a = ready(ea), b = ready(eb);
	const Box *obs[A_OBS];
	double x0, y0, x1, y1, best = 1e18, cost;
	int fa = facing(&a.b, &b.b), fb = (fa + 2) & 3, nobs = 0;
	Route t = { 0 };

	twopoints(&t, a.aim, b.aim);
	flatten(&t);
	*r = t, r->n = 0;
	if (nested(&a, &b, off, r)) {
		flatten(r);
		return;
	}
	if (kind == STRAIGHT) {
		straight(&a, &b, off, r);
		goto done;
	}
	if (kind == ELBOW) { /* the shapes around, but not the frames around the ends */
		x0 = fmin(a.b.x, b.b.x) - 60, x1 = fmax(a.b.x + a.b.w, b.b.x + b.b.w) + 60;
		y0 = fmin(a.b.y, b.b.y) - 60, y1 = fmax(a.b.y + a.b.h, b.b.y + b.b.h) + 60;
		for (int i = 0; i < nshapes && nobs < A_OBS; i++) {
			const Box *o = &shapes[i];
			if (o != ea->box && o != eb->box && cuts(P(x0, y0), P(x1, y1), o, 0) &&
			    !inbox(o, a.aim, 0) && !inbox(o, b.aim, 0))
				obs[nobs++] = o;
		}
	}
	for (int i = 0; i < 17; i++) { /* first the facing sides, then all */
		int sa = i ? (i - 1) / 4 : fa, sb = i ? (i - 1) % 4 : fb;
		double ca, cb;
		if ((a.at < AUTO && sa != a.at) || (b.at < AUTO && sb != b.at) ||
		    (a.at == POINT && sa != sideof(&a)) || (b.at == POINT && sb != sideof(&b)))
			continue;
		ca = ax(a.aim, sa & 1), cb = ax(b.aim, sb & 1);
		if (sa == fa && sb == fb)
			level(&a, &b, sa & 1, false, &ca, &cb);
		if (a.at == AUTO) ca += off;
		if (b.at == AUTO) cb += off;
		Pt A = port(&a, sa, ca), B = port(&b, sb, cb);
		cost = kind == ELBOW ? elbow(&a, &b, sa, sb, A, B, obs, nobs, bend, off, best, &t)
		                     : curved(&a, &b, sa, sb, A, B, &t);
		cost += 20 * ((sa != fa) + (sb != fb));
		/* no room between the facing sides: rather around */
		if (sa == fa && sb == fb && (B.x - A.x) * dir(sa).x + (B.y - A.y) * dir(sa).y < A_MIN && !(a.free && b.free))
			cost += 1000;
		if ((!b.free && inbox(&b.b, A, 14)) || (!a.free && inbox(&a.b, B, 14)))
			cost += 1000; /* starts in the other shape or right beside it */
		if (cost < best - 0.01)
			best = cost, *r = t;
		if (!i && cost < 600 && t.n <= 4)
			break; /* a simple shape between the facing sides: good */
	}
	/* a curve told to go back through its own shapes: around, with soft corners */
	if (kind == CURVED && best > r->len + 190 && best < 1e17 && fabs(bend) < 1 && !(ea->at == AUTO && eb->at == AUTO)) {
		route(ea, eb, ELBOW, 0, off, NULL, 0, r);
		r->radius = 40;
	}
	flatten(r);
	if (r->len < A_MIN)
		straight(&a, &b, off, r);
done:
	flatten(r);
	if (kind != ELBOW && r->canbend && fabs(bend) >= 1) {
		bendit(&a, &b, bend, r);
		flatten(r);
	}
}

/* the point at t (0..1) of the length, and the direction there */
static inline Pt
at(const Route *r, double t, Pt *tan)
{
	double want = t * r->len, l;
	for (int i = 0; i + 1 < r->nf; i++) {
		l = dist(r->f[i], r->f[i + 1]);
		if (l > 1e-9 && (want <= l || i + 2 == r->nf)) {
			if (tan)
				*tan = P((r->f[i + 1].x - r->f[i].x) / l, (r->f[i + 1].y - r->f[i].y) / l);
			return lerp(r->f[i], r->f[i + 1], fmin(want / l, 1));
		}
		want -= l;
	}
	if (tan)
		*tan = P(1, 0);
	return r->f[0];
}

/* the place for a label at t (0..1): of the length, on an elbow of the
 * longest segment. d: the direction there. How much line there is for it */
static inline double
labelspot(const Route *r, double t, Pt *c, Pt *d)
{
	double big = 0, l;
	*c = at(r, t, d);
	if (r->kind != ELBOW)
		return r->len;
	for (int i = 0; i + 1 < r->nf; i++)
		if ((l = dist(r->f[i], r->f[i + 1])) > big + 1) {
			big = l;
			*c = lerp(r->f[i], r->f[i + 1], t);
			*d = P((r->f[i + 1].x - r->f[i].x) / l, (r->f[i + 1].y - r->f[i].y) / l);
		}
	return big;
}

/* Where the label w x h goes: the middle. True: on the line, which is cut
 * under it. False: beside it, because the line is too short to spare that
 * much. */
static inline bool
labelpos(const Route *r, double w, double h, Pt *c)
{
	Pt d, n;
	if (labelspot(r, 0.5, c, &d) >= fabs(d.x) * w + fabs(d.y) * h + 50)
		return true;
	n = d.x < 0 || (d.x == 0 && d.y < 0) ? P(-d.y, d.x) : P(d.y, -d.x); /* above, or on the right */
	*c = along(*c, n, fabs(n.x) * w / 2 + fabs(n.y) * h / 2 + 6);
	return false;
}

/* A drag of the handle to q: the new bend. Near the middle it snaps back. */
static inline double
bendfrom(const Route *straightened, const Route *now, Pt q, double snap)
{
	const Route *s = straightened;
	Pt h = s->handle, c = P(s->f[s->nf - 1].x - s->f[0].x, s->f[s->nf - 1].y - s->f[0].y);
	double l = hypot(c.x, c.y), b;
	if (now->kind == ELBOW) {
		bool vert = false; /* does the segment lie, so that it moves up and down */
		for (int i = 0; i + 1 < s->n; i++)
			if (dist(lerp(s->p[i], s->p[i + 1], 0.5), h) < 0.02)
				vert = fabs(s->p[i].x - s->p[i + 1].x) > fabs(s->p[i].y - s->p[i + 1].y);
		b = vert ? q.y - h.y : q.x - h.x;
	} else {
		b = l < 1e-6 ? 0 : ((q.x - h.x) * -c.y + (q.y - h.y) * c.x) / l;
	}
	return fabs(b) < snap ? 0 : b;
}

/* What an end dropped at q holds on to. px = 1/zoom. A dot in the middle of
 * a side: that side. alt: exactly here. Anywhere else on the shape: AUTO. */
static inline End
drop(const Box *b, Pt q, double px, bool alt)
{
	End e = { .box = b, .at = AUTO, .p = q };
	double best = 14 * px;
	if (!b)
		return e;
	if (alt) {
		e.at = POINT;
		e.u = fmax(0, fmin(1, (q.x - b->x) / fmax(b->w, 1)));
		e.v = fmax(0, fmin(1, (q.y - b->y) / fmax(b->h, 1)));
		return e;
	}
	for (int s = 0; s < 4 && fmin(b->w, b->h) > 40 * px; s++) {
		Pt m = along(mid(b), dir(s), s & 1 ? b->w / 2 : b->h / 2);
		if (dist(m, q) < best)
			best = dist(m, q), e.at = s;
	}
	return e;
}
#endif
