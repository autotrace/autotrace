/*
 * SPDX-FileCopyrightText: © 2026 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* cdt.c: constrained Delaunay triangulation on integer (pixel) coordinates.
   See cdt.h.  Incremental Bowyer-Watson for the Delaunay step, segment
   insertion with pseudo-polygon re-triangulation for the constraints, and an
   even-odd flood for the in-/out-of-domain flag. */

#include "cdt.h"
#include <glib.h>

/* The orientation and in-circle predicates need a signed 128-bit integer to
   stay exact: with coordinates bounded by a pixel image (well under 2^20) the
   determinants reach ~2^70.  Use the compiler's __int128 where it exists
   (every 64-bit gcc/clang target); fall back to a small two-limb integer for
   targets without it, notably the 32-bit MinGW arm that builds the Win32
   installer (issue #350, PR #543 review).  Define CDT_FORCE_PORTABLE128 to
   exercise the fallback on a 64-bit host. */
#if defined(__SIZEOF_INT128__) && !defined(CDT_FORCE_PORTABLE128)

typedef __int128 cdt_i128;
static inline cdt_i128 i128_mul(gint64 a, gint64 b)
{
  return (cdt_i128)a * (cdt_i128)b;
}
static inline cdt_i128 i128_add(cdt_i128 a, cdt_i128 b)
{
  return a + b;
}
static inline cdt_i128 i128_sub(cdt_i128 a, cdt_i128 b)
{
  return a - b;
}
static inline int i128_sign(cdt_i128 a)
{
  return a > 0 ? 1 : (a < 0 ? -1 : 0);
}

#else

typedef struct {
  guint64 lo;
  gint64 hi;
} cdt_i128; /* two's-complement 128-bit */

static inline cdt_i128 i128_add(cdt_i128 a, cdt_i128 b)
{
  cdt_i128 r;
  r.lo = a.lo + b.lo;
  r.hi = a.hi + b.hi + (r.lo < a.lo);
  return r;
}
static inline cdt_i128 i128_neg(cdt_i128 a)
{
  cdt_i128 r;
  r.lo = ~a.lo + 1u;
  r.hi = ~a.hi + (r.lo == 0);
  return r;
}
static inline cdt_i128 i128_sub(cdt_i128 a, cdt_i128 b)
{
  return i128_add(a, i128_neg(b));
}
static cdt_i128 i128_mul(gint64 a, gint64 b)
{
  int neg = 0;
  guint64 ua = (a < 0) ? (neg ^= 1, -(guint64)a) : (guint64)a;
  guint64 ub = (b < 0) ? (neg ^= 1, -(guint64)b) : (guint64)b;
  guint64 al = ua & 0xffffffffu, ah = ua >> 32, bl = ub & 0xffffffffu, bh = ub >> 32;
  guint64 ll = al * bl, lh = al * bh, hl = ah * bl, hh = ah * bh;
  guint64 mid = (ll >> 32) + (lh & 0xffffffffu) + (hl & 0xffffffffu);
  cdt_i128 r;
  r.lo = (ll & 0xffffffffu) | (mid << 32);
  r.hi = (gint64)(hh + (lh >> 32) + (hl >> 32) + (mid >> 32));
  if (neg)
    r = i128_neg(r);
  return r;
}
static inline int i128_sign(cdt_i128 a)
{
  if (a.hi < 0)
    return -1;
  if (a.hi == 0 && a.lo == 0)
    return 0;
  return 1;
}

#endif

typedef struct {
  int v[3];      /* vertices, CCW */
  int n[3];      /* neighbor across edge opposite v[i], or -1 */
  guint8 cons;   /* bit i set: edge i (opposite v[i]) is a constraint */
  guint8 dead;   /* slot reused/removed */
  guint8 inside; /* inside the domain */
  int mark;      /* scratch epoch for cavity/flood walks */
} tri;

struct _cdt_mesh {
  cdt_pt *pt; /* points: nreal inputs, then 3 super-triangle corners */
  int npt;
  int nreal;
  GArray *tris; /* of tri */
  int epoch;
};

#define TRI(m, t) (&g_array_index((m)->tris, tri, (t)))

/* ---- exact predicates ---- */

int cdt_orient2d(cdt_pt a, cdt_pt b, cdt_pt c)
{
  return i128_sign(i128_sub(i128_mul(b.x - a.x, c.y - a.y), i128_mul(b.y - a.y, c.x - a.x)));
}

int cdt_incircle(cdt_pt a, cdt_pt b, cdt_pt c, cdt_pt d)
{
  /* Intermediates fit in gint64 for pixel-bounded coordinates (|coord| well
     under 2^20): the differences are < 2^21, their squares and cross terms
     < 2^42, so ad..cd and bc/ac/ab below do not overflow.  Only the final
     products reach ~2^70 and need the 128-bit accumulator. */
  gint64 adx = a.x - d.x, ady = a.y - d.y;
  gint64 bdx = b.x - d.x, bdy = b.y - d.y;
  gint64 cdx = c.x - d.x, cdy = c.y - d.y;
  gint64 ad = adx * adx + ady * ady;
  gint64 bd = bdx * bdx + bdy * bdy;
  gint64 cd = cdx * cdx + cdy * cdy;
  gint64 bc = bdx * cdy - cdx * bdy;
  gint64 ac = adx * cdy - cdx * ady;
  gint64 ab = adx * bdy - bdx * ady;
  cdt_i128 det = i128_sub(i128_add(i128_mul(ad, bc), i128_mul(cd, ab)), i128_mul(bd, ac));
  return i128_sign(det);
}

static cdt_pt P(const cdt_mesh *m, int i)
{
  return m->pt[i];
}

/* ---- mesh helpers ---- */

static int add_tri(cdt_mesh *m, int a, int b, int c)
{
  tri t;
  t.v[0] = a;
  t.v[1] = b;
  t.v[2] = c;
  t.n[0] = t.n[1] = t.n[2] = -1;
  t.cons = 0;
  t.dead = 0;
  t.inside = 0;
  t.mark = 0;
  g_array_append_val(m->tris, t);
  return (int)m->tris->len - 1;
}

/* index of vertex V within triangle T, or -1 */
static int tri_vidx(const cdt_mesh *m, int t, int v)
{
  const tri *T = TRI(m, t);
  for (int i = 0; i < 3; i++)
    if (T->v[i] == v)
      return i;
  return -1;
}

/* edge index within T whose two endpoints are A and B (opposite the third
   vertex), or -1.  Edge i is opposite v[i], joining v[(i+1)%3] and v[(i+2)%3]. */
static int tri_eidx(const cdt_mesh *m, int t, int a, int b)
{
  const tri *T = TRI(m, t);
  for (int i = 0; i < 3; i++) {
    int x = T->v[(i + 1) % 3], y = T->v[(i + 2) % 3];
    if ((x == a && y == b) || (x == b && y == a))
      return i;
  }
  return -1;
}

/* make TO's neighbor that currently points at FROM point at NEWT instead */
static void relink(cdt_mesh *m, int to, int from, int newt)
{
  if (to < 0)
    return;
  tri *T = TRI(m, to);
  for (int i = 0; i < 3; i++)
    if (T->n[i] == from) {
      T->n[i] = newt;
      return;
    }
}

/* ---- point location (walk) ---- */

static int locate(cdt_mesh *m, int p)
{
  int cur = -1;
  for (guint i = m->tris->len; i-- > 0;)
    if (!TRI(m, (int)i)->dead) {
      cur = (int)i;
      break;
    }
  cdt_pt pp = P(m, p);
  int guard = 0, maxg = (int)m->tris->len * 3 + 100;
  while (cur >= 0 && guard++ < maxg) {
    tri *T = TRI(m, cur);
    int moved = 0;
    for (int i = 0; i < 3; i++) {
      cdt_pt a = P(m, T->v[(i + 1) % 3]), b = P(m, T->v[(i + 2) % 3]);
      if (cdt_orient2d(a, b, pp) < 0) { /* p is outside across edge i */
        cur = T->n[i];
        moved = 1;
        break;
      }
    }
    if (!moved)
      return cur; /* p is inside (or on an edge of) cur */
  }
  return cur;
}

/* ---- Bowyer-Watson point insertion ---- */

static gboolean insert_point(cdt_mesh *m, int p)
{
  int start = locate(m, p);
  if (start < 0)
    return FALSE;
  cdt_pt pp = P(m, p);

  /* gather the cavity: triangles whose circumcircle contains p */
  m->epoch++;
  GArray *cav = g_array_new(FALSE, FALSE, sizeof(int));
  GQueue q = G_QUEUE_INIT;
  TRI(m, start)->mark = m->epoch;
  g_array_append_val(cav, start);
  g_queue_push_tail(&q, GINT_TO_POINTER(start));
  while (!g_queue_is_empty(&q)) {
    int t = GPOINTER_TO_INT(g_queue_pop_head(&q));
    tri *T = TRI(m, t);
    for (int i = 0; i < 3; i++) {
      int nb = T->n[i];
      if (nb < 0)
        continue;
      tri *N = TRI(m, nb);
      if (N->mark == m->epoch || N->dead)
        continue;
      if (cdt_incircle(P(m, N->v[0]), P(m, N->v[1]), P(m, N->v[2]), pp) > 0) {
        N->mark = m->epoch;
        g_array_append_val(cav, nb);
        g_queue_push_tail(&q, GINT_TO_POINTER(nb));
      }
    }
  }

  /* boundary edges of the cavity -> new triangles (u, w, p).  Read every
     field of t into locals before add_tri(), which may realloc m->tris and
     invalidate any held tri pointer. */
  GArray *newt = g_array_new(FALSE, FALSE, sizeof(int));
  for (guint ci = 0; ci < cav->len; ci++) {
    int t = g_array_index(cav, int, ci);
    for (int i = 0; i < 3; i++) {
      int nb, u, w;
      gboolean consbit, nb_in_cav;
      {
        tri *T = TRI(m, t);
        nb = T->n[i];
        u = T->v[(i + 1) % 3];
        w = T->v[(i + 2) % 3];
        consbit = (T->cons >> i) & 1;
      }
      nb_in_cav = (nb >= 0 && TRI(m, nb)->mark == m->epoch);
      if (nb_in_cav)
        continue;
      int nt = add_tri(m, u, w, p); /* [u, w, p] CCW; may realloc */
      TRI(m, nt)->n[2] = nb;        /* edge opposite p = (u,w) */
      if (consbit)
        TRI(m, nt)->cons |= (1 << 2);
      relink(m, nb, t, nt);
      g_array_append_val(newt, nt);
    }
  }

  /* link spokes: each non-p vertex x is shared by two new triangles */
  GHashTable *spoke = g_hash_table_new(g_direct_hash, g_direct_equal);
  for (guint k = 0; k < newt->len; k++) {
    int nt = g_array_index(newt, int, k);
    /* vertex u at edge 1 (edge p-u, opposite w); vertex w at edge 0 (w-p) */
    int uverts[2] = {TRI(m, nt)->v[0], TRI(m, nt)->v[1]};
    int uedges[2] = {1, 0};
    for (int s = 0; s < 2; s++) {
      gpointer key = GINT_TO_POINTER(uverts[s]);
      gpointer prev = g_hash_table_lookup(spoke, key);
      if (prev) {
        int pt_ = GPOINTER_TO_INT(prev);
        int pedge = pt_ & 3, ptri = pt_ >> 2;
        TRI(m, nt)->n[uedges[s]] = ptri;
        TRI(m, ptri)->n[pedge] = nt;
        g_hash_table_remove(spoke, key);
      } else {
        g_hash_table_insert(spoke, key, GINT_TO_POINTER((nt << 2) | uedges[s]));
      }
    }
  }
  g_hash_table_destroy(spoke);

  for (guint ci = 0; ci < cav->len; ci++)
    TRI(m, g_array_index(cav, int, ci))->dead = 1;

  g_array_free(cav, TRUE);
  g_array_free(newt, TRUE);
  g_queue_clear(&q);
  return TRUE;
}

/* ---- constraint insertion ---- */

/* True if D is strictly inside the circumcircle of triangle A,B,C, whatever
   the orientation of A,B,C. */
static gboolean in_circum(cdt_pt a, cdt_pt b, cdt_pt c, cdt_pt d)
{
  int o = cdt_orient2d(a, b, c);
  if (o == 0)
    return FALSE;
  int ic = (o > 0) ? cdt_incircle(a, b, c, d) : cdt_incircle(a, c, b, d);
  return ic > 0;
}

static void relink_by_edge(cdt_mesh *m, int to, int x, int y, int newt)
{
  if (to < 0)
    return;
  int e = tri_eidx(m, to, x, y);
  if (e >= 0)
    TRI(m, to)->n[e] = newt;
}

/* Collect the live triangles incident to vertex A by rotating around it.
   With the super-triangle present every real vertex is fully surrounded. */
static void incident_tris(cdt_mesh *m, int a, GArray *out)
{
  int t0 = -1;
  for (guint i = 0; i < m->tris->len; i++)
    if (!TRI(m, (int)i)->dead && tri_vidx(m, (int)i, a) >= 0) {
      t0 = (int)i;
      break;
    }
  if (t0 < 0)
    return;
  int t = t0, guard = 0;
  do {
    g_array_append_val(out, t);
    int la = tri_vidx(m, t, a);
    t = TRI(m, t)->n[(la + 2) % 3]; /* rotate across edge (a, v[(la+1)%3]) */
  } while (t != t0 && t >= 0 && guard++ < (int)m->tris->len + 4);
}

/* Mark the edge joining A and B as a constraint on both incident triangles.
   Returns FALSE if no such edge exists. */
static gboolean mark_edge_constrained(cdt_mesh *m, int a, int b)
{
  for (guint i = 0; i < m->tris->len; i++) {
    if (TRI(m, (int)i)->dead)
      continue;
    int e = tri_eidx(m, (int)i, a, b);
    if (e >= 0) {
      TRI(m, (int)i)->cons |= (1 << e);
      int nb = TRI(m, (int)i)->n[e];
      if (nb >= 0) {
        int e2 = tri_eidx(m, nb, a, b);
        if (e2 >= 0)
          TRI(m, nb)->cons |= (1 << e2);
      }
      return TRUE;
    }
  }
  return FALSE;
}

/* Triangulate the pseudo-polygon V[lo..hi] with base edge V[lo]-V[hi],
   Delaunay, appending (i,j,k) vertex triples to OUT. */
static void tri_polygon(const cdt_mesh *m, const int *V, int lo, int hi, GArray *out)
{
  if (hi - lo < 2)
    return;
  int c = lo + 1;
  for (int i = lo + 2; i < hi; i++)
    if (in_circum(P(m, V[lo]), P(m, V[hi]), P(m, V[c]), P(m, V[i])))
      c = i;
  int tri3[3] = {V[lo], V[c], V[hi]};
  g_array_append_val(out, tri3[0]);
  g_array_append_val(out, tri3[1]);
  g_array_append_val(out, tri3[2]);
  tri_polygon(m, V, lo, c, out);
  tri_polygon(m, V, c, hi, out);
}

/* Insert the constraint edge A--B.  Returns FALSE on a degenerate input
   (a vertex lying on the segment, or a walk that fails to reach B). */
/* P lies on the closed segment A-B (assumes P collinear with A,B). */
static gboolean on_segment(cdt_pt a, cdt_pt b, cdt_pt p)
{
  return p.x >= MIN(a.x, b.x) && p.x <= MAX(a.x, b.x) && p.y >= MIN(a.y, b.y) &&
         p.y <= MAX(a.y, b.y);
}

static gboolean insert_constraint(cdt_mesh *m, int a, int b)
{
  if (a == b)
    return TRUE;
  if (mark_edge_constrained(m, a, b))
    return TRUE;

  cdt_pt pa = P(m, a), pb = P(m, b);

  /* If any vertex lies exactly on the open segment a-b, the constraint passes
     through it; split there and recurse (keeps the walk degeneracy-free).
     Pick the one nearest a so recursion terminates.  */
  {
    int best = -1;
    gint64 bestd = 0;
    for (int v = 0; v < m->nreal; v++) {
      if (v == a || v == b)
        continue;
      cdt_pt pv = P(m, v);
      if (cdt_orient2d(pa, pb, pv) != 0 || !on_segment(pa, pb, pv))
        continue;
      gint64 dx = pv.x - pa.x, dy = pv.y - pa.y, d = dx * dx + dy * dy;
      if (best < 0 || d < bestd) {
        best = v;
        bestd = d;
      }
    }
    if (best >= 0)
      return insert_constraint(m, a, best) && insert_constraint(m, best, b);
  }

  /* find the triangle at A through whose opposite edge the segment leaves */
  GArray *inc = g_array_new(FALSE, FALSE, sizeof(int));
  incident_tris(m, a, inc);
  int start = -1, el = -1, er = -1; /* entry edge endpoints: left/right of a->b */
  for (guint i = 0; i < inc->len; i++) {
    int t = g_array_index(inc, int, i);
    int la = tri_vidx(m, t, a);
    int p1 = TRI(m, t)->v[(la + 1) % 3], p2 = TRI(m, t)->v[(la + 2) % 3];
    int o1 = cdt_orient2d(pa, pb, P(m, p1)), o2 = cdt_orient2d(pa, pb, P(m, p2));
    if (o1 == 0 || o2 == 0)
      continue; /* a vertex on the segment was split out above */
    /* Forward entry wedge: b is inside the triangle's wedge at a, i.e.
       orient2d(a,p1,b)>0 && orient2d(a,p2,b)<0, which is o1<0 && o2>0.
       (o1>0 && o2<0 is the backward wedge, which also straddles the line.)
       el is the left-of-a->b endpoint (orient2d(a,b,.)>0), er the right. */
    if (o1 < 0 && o2 > 0) {
      start = t;
      el = p2;
      er = p1; /* p2 left (o2>0), p1 right (o1<0) */
      break;
    }
  }
  g_array_free(inc, TRUE);
  if (start < 0)
    return FALSE;

  /* walk across the segment, collecting crossed triangles and the two chains */
  GArray *crossed = g_array_new(FALSE, FALSE, sizeof(int));
  GArray *left = g_array_new(FALSE, FALSE, sizeof(int));
  GArray *right = g_array_new(FALSE, FALSE, sizeof(int));
  g_array_append_val(crossed, start);
  g_array_append_val(left, el);
  g_array_append_val(right, er);

  int cur = start, pl = el, pr = er, guard = 0;
  gboolean ok = FALSE;
  while (guard++ < (int)m->tris->len + 4) {
    int e = tri_eidx(m, cur, pl, pr); /* current crossed edge */
    if ((TRI(m, cur)->cons >> e) & 1) {
      /* a-b crosses an existing constraint: the input is self-crossing (e.g. a
         bow-tie) or its loops overlap.  Reject it (cdt.h promises NULL) rather
         than silently drop the constraint we would cut through.  */
      ok = FALSE;
      break;
    }
    int nb = TRI(m, cur)->n[e];
    if (nb < 0) {
      ok = FALSE;
      break;
    }
    g_array_append_val(crossed, nb);
    /* apex of nb opposite the shared edge */
    int ea = tri_eidx(m, nb, pl, pr);
    int apex = TRI(m, nb)->v[ea];
    if (apex == b) {
      ok = TRUE;
      break;
    }
    int s = cdt_orient2d(pa, pb, P(m, apex));
    if (s == 0) {
      ok = FALSE;
      break;
    } /* vertex on segment */
    cur = nb;
    if (s > 0) {
      g_array_append_val(left, apex);
      pl = apex;
    } else {
      g_array_append_val(right, apex);
      pr = apex;
    }
  }
  if (!ok) {
    g_array_free(crossed, TRUE);
    g_array_free(left, TRUE);
    g_array_free(right, TRUE);
    return FALSE;
  }

  /* boundary edges of the crossed region (edges to non-crossed triangles) */
  m->epoch++;
  for (guint i = 0; i < crossed->len; i++)
    TRI(m, g_array_index(crossed, int, i))->mark = m->epoch;
  GHashTable *bmap = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, g_free);
  for (guint i = 0; i < crossed->len; i++) {
    int t = g_array_index(crossed, int, i);
    for (int ei = 0; ei < 3; ei++) {
      int nb = TRI(m, t)->n[ei];
      if (nb >= 0 && TRI(m, nb)->mark == m->epoch)
        continue; /* internal to crossed region */
      int x = TRI(m, t)->v[(ei + 1) % 3], y = TRI(m, t)->v[(ei + 2) % 3];
      gint64 *key = g_new(gint64, 1);
      *key = ((gint64)MIN(x, y) << 32) | (guint32)MAX(x, y);
      int *val = g_new(int, 2);
      val[0] = nb;
      val[1] = (TRI(m, t)->cons >> ei) & 1;
      g_hash_table_insert(bmap, key, val);
    }
  }

  /* build the two chain polygons: a, <chain>, b */
  GArray *VL = g_array_new(FALSE, FALSE, sizeof(int));
  GArray *VR = g_array_new(FALSE, FALSE, sizeof(int));
  g_array_append_val(VL, a);
  for (guint i = 0; i < left->len; i++)
    g_array_append_val(VL, g_array_index(left, int, i));
  g_array_append_val(VL, b);
  g_array_append_val(VR, a);
  for (guint i = 0; i < right->len; i++)
    g_array_append_val(VR, g_array_index(right, int, i));
  g_array_append_val(VR, b);

  GArray *tverts = g_array_new(FALSE, FALSE, sizeof(int)); /* flat i,j,k */
  tri_polygon(m, (int *)VL->data, 0, (int)VL->len - 1, tverts);
  tri_polygon(m, (int *)VR->data, 0, (int)VR->len - 1, tverts);

  /* kill crossed triangles */
  for (guint i = 0; i < crossed->len; i++)
    TRI(m, g_array_index(crossed, int, i))->dead = 1;

  /* create new triangles (orientation-fixed CCW) */
  GArray *newt = g_array_new(FALSE, FALSE, sizeof(int));
  for (guint i = 0; i + 2 < tverts->len; i += 3) {
    int x = g_array_index(tverts, int, i), y = g_array_index(tverts, int, i + 1),
        z = g_array_index(tverts, int, i + 2);
    if (cdt_orient2d(P(m, x), P(m, y), P(m, z)) < 0) {
      int tmp = y;
      y = z;
      z = tmp;
    }
    int nt = add_tri(m, x, y, z);
    g_array_append_val(newt, nt);
  }

  /* relink: boundary edges to outside, internal edges among new triangles */
  GHashTable *emap = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, g_free);
  for (guint i = 0; i < newt->len; i++) {
    int nt = g_array_index(newt, int, i);
    for (int ei = 0; ei < 3; ei++) {
      int x = TRI(m, nt)->v[(ei + 1) % 3], y = TRI(m, nt)->v[(ei + 2) % 3];
      gint64 bkey = ((gint64)MIN(x, y) << 32) | (guint32)MAX(x, y);
      int *bv = g_hash_table_lookup(bmap, &bkey);
      if (bv) {
        TRI(m, nt)->n[ei] = bv[0];
        if (bv[1])
          TRI(m, nt)->cons |= (1 << ei);
        relink_by_edge(m, bv[0], x, y, nt);
        continue;
      }
      gint64 *key = g_new(gint64, 1);
      *key = bkey;
      int *prev = g_hash_table_lookup(emap, key);
      if (prev) {
        int ptri = prev[0], pedge = prev[1];
        TRI(m, nt)->n[ei] = ptri;
        TRI(m, ptri)->n[pedge] = nt;
        g_hash_table_remove(emap, key);
        g_free(key);
      } else {
        int *val = g_new(int, 2);
        val[0] = nt;
        val[1] = ei;
        g_hash_table_insert(emap, key, val);
      }
    }
  }
  g_hash_table_destroy(emap);
  g_hash_table_destroy(bmap);

  mark_edge_constrained(m, a, b);

  g_array_free(crossed, TRUE);
  g_array_free(left, TRUE);
  g_array_free(right, TRUE);
  g_array_free(VL, TRUE);
  g_array_free(VR, TRUE);
  g_array_free(tverts, TRUE);
  g_array_free(newt, TRUE);
  return TRUE;
}

/* ---- domain marking: even-odd flood from the super-triangle ---- */

static void mark_domain(cdt_mesh *m)
{
  /* BFS from any triangle incident to a super vertex (outside = depth 0);
     crossing a constraint edge flips inside/outside. */
  int nreal = m->nreal;
  m->epoch++;
  GQueue q = G_QUEUE_INIT;
  int seed = -1;
  for (guint i = 0; i < m->tris->len; i++) {
    tri *T = TRI(m, (int)i);
    if (T->dead)
      continue;
    if (T->v[0] >= nreal || T->v[1] >= nreal || T->v[2] >= nreal) {
      seed = (int)i;
      break;
    }
  }
  if (seed < 0)
    return;
  TRI(m, seed)->mark = m->epoch;
  TRI(m, seed)->inside = 0;
  g_queue_push_tail(&q, GINT_TO_POINTER(seed));
  while (!g_queue_is_empty(&q)) {
    int t = GPOINTER_TO_INT(g_queue_pop_head(&q));
    int ins = TRI(m, t)->inside;
    for (int i = 0; i < 3; i++) {
      int nb = TRI(m, t)->n[i];
      if (nb < 0 || TRI(m, nb)->dead || TRI(m, nb)->mark == m->epoch)
        continue;
      int flip = (TRI(m, t)->cons >> i) & 1;
      TRI(m, nb)->mark = m->epoch;
      TRI(m, nb)->inside = flip ? !ins : ins;
      g_queue_push_tail(&q, GINT_TO_POINTER(nb));
    }
  }
  g_queue_clear(&q);
  /* any triangle touching a super vertex is outside regardless */
  for (guint i = 0; i < m->tris->len; i++) {
    tri *T = TRI(m, (int)i);
    if (T->dead)
      continue;
    if (T->v[0] >= nreal || T->v[1] >= nreal || T->v[2] >= nreal)
      T->inside = 0;
  }
}

/* ---- build ---- */

static int pt_cmp(const void *a, const void *b)
{
  const cdt_pt *p = a, *q = b;
  if (p->x != q->x)
    return p->x < q->x ? -1 : 1;
  if (p->y != q->y)
    return p->y < q->y ? -1 : 1;
  return 0;
}

static gboolean has_duplicate_points(const cdt_pt *pts, int npts)
{
  cdt_pt *s = g_new(cdt_pt, npts);
  memcpy(s, pts, (gsize)npts * sizeof(cdt_pt));
  qsort(s, npts, sizeof(cdt_pt), pt_cmp);
  gboolean dup = FALSE;
  for (int i = 1; i < npts; i++)
    if (s[i].x == s[i - 1].x && s[i].y == s[i - 1].y) {
      dup = TRUE;
      break;
    }
  g_free(s);
  return dup;
}

/* Every vertex that is an endpoint of a constraint must carry exactly two
   constraint edges -- true of any union of simple, non-touching loops (a
   polygon outline and its holes).  A self-crossing whose crossing point is an
   input vertex, loops that touch, or a dangling edge leave some vertex with a
   different count; reject such input, as cdt.h promises NULL for it.  Each
   constraint edge is tallied once from each of its two incident triangles, so
   the raw count is twice the degree: a valid vertex has 0 or 4. */
static gboolean valid_constraint_loops(const cdt_mesh *m)
{
  int *cnt = g_new0(int, m->nreal);
  gboolean ok = TRUE;
  for (guint t = 0; t < m->tris->len; t++) {
    const tri *T = TRI(m, (int)t);
    if (T->dead)
      continue;
    for (int i = 0; i < 3; i++)
      if ((T->cons >> i) & 1) {
        int x = T->v[(i + 1) % 3], y = T->v[(i + 2) % 3];
        if (x < m->nreal)
          cnt[x]++;
        if (y < m->nreal)
          cnt[y]++;
      }
  }
  for (int v = 0; v < m->nreal; v++)
    if (cnt[v] != 0 && cnt[v] != 4) {
      ok = FALSE;
      break;
    }
  g_free(cnt);
  return ok;
}

cdt_mesh *cdt_build(const cdt_pt *pts, int npts, const int *seg_a, const int *seg_b, int nsegs)
{
  if (npts < 3)
    return NULL;
  if (has_duplicate_points(pts, npts))
    return NULL;
  cdt_mesh *m = g_new0(cdt_mesh, 1);
  m->nreal = npts;
  m->npt = npts + 3;
  m->pt = g_new(cdt_pt, m->npt);
  for (int i = 0; i < npts; i++)
    m->pt[i] = pts[i];

  gint64 minx = pts[0].x, maxx = pts[0].x, miny = pts[0].y, maxy = pts[0].y;
  for (int i = 1; i < npts; i++) {
    minx = MIN(minx, pts[i].x);
    maxx = MAX(maxx, pts[i].x);
    miny = MIN(miny, pts[i].y);
    maxy = MAX(maxy, pts[i].y);
  }
  gint64 dx = maxx - minx, dy = maxy - miny, d = MAX(dx, dy);
  if (d < 1)
    d = 1;
  gint64 cx = (minx + maxx) / 2, cy = (miny + maxy) / 2, big = d * 16 + 16;
  m->pt[npts + 0] = (cdt_pt){cx - 3 * big, cy - 2 * big};
  m->pt[npts + 1] = (cdt_pt){cx + 3 * big, cy - 2 * big};
  m->pt[npts + 2] = (cdt_pt){cx, cy + 3 * big};

  m->tris = g_array_new(FALSE, FALSE, sizeof(tri));
  add_tri(m, npts, npts + 1, npts + 2); /* super-triangle, CCW */

  for (int i = 0; i < npts; i++)
    if (!insert_point(m, i)) {
      cdt_free(m);
      return NULL;
    }

  for (int k = 0; k < nsegs; k++)
    if (!insert_constraint(m, seg_a[k], seg_b[k])) {
      cdt_free(m);
      return NULL;
    }

  if (!valid_constraint_loops(m)) {
    cdt_free(m);
    return NULL;
  }

  mark_domain(m);
  return m;
}

void cdt_free(cdt_mesh *m)
{
  if (!m)
    return;
  if (m->tris)
    g_array_free(m->tris, TRUE);
  g_free(m->pt);
  g_free(m);
}

/* ---- accessors ---- */

int cdt_ntris(const cdt_mesh *m)
{
  return (int)m->tris->len;
}

void cdt_tri_verts(const cdt_mesh *m, int t, int v[3])
{
  const tri *T = TRI(m, t);
  v[0] = T->v[0];
  v[1] = T->v[1];
  v[2] = T->v[2];
}

gboolean cdt_inside(const cdt_mesh *m, int t)
{
  return TRI(m, t)->inside && !TRI(m, t)->dead;
}

gboolean cdt_edge_constrained(const cdt_mesh *m, int t, int i)
{
  return (TRI(m, t)->cons >> i) & 1;
}

int cdt_tri_neighbor(const cdt_mesh *m, int t, int i)
{
  return TRI(m, t)->n[i];
}

gboolean cdt_tri_live(const cdt_mesh *m, int t)
{
  return !TRI(m, t)->dead;
}

cdt_pt cdt_point(const cdt_mesh *m, int vidx)
{
  return m->pt[vidx];
}
