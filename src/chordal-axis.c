/*
 * SPDX-FileCopyrightText: © 2026 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* chordal-axis.c: build the chordal axis of a CDT domain.  See chordal-axis.h.

   Each inside triangle contributes a few short segments between graph nodes:
   a sleeve joins its two chord midpoints, a junction joins its centroid to
   its three chord midpoints, and a terminal joins its one chord midpoint to
   its apex vertex.  A chord midpoint is shared by the two triangles across
   that chord, so it always has graph degree two; apexes have degree one and
   junction nodes degree three.  Walking from every degree != 2 node along the
   degree-2 chains yields the open branches, and any segments left over form
   closed loops (a ring-shaped domain). */

#include "chordal-axis.h"

#include <glib.h>
#include <math.h>

#include "cdt.h"

/* node key tags, in the top two bits so the three kinds never collide (shift
   unsigned: tag 2 would set the sign bit, which is undefined for a signed
   shift) */
#define CA_TAG_CHORD ((gint64)0)
#define CA_TAG_JUNCTION ((gint64)((guint64)1 << 62))
#define CA_TAG_APEX ((gint64)((guint64)2 << 62))

typedef struct {
  int a, b; /* node ids */
} ca_seg;

struct _ca_axis {
  GPtrArray *paths; /* each element a GArray of ca_pt */
  GArray *closed;   /* gboolean per path */
};

static ca_pt midpoint(cdt_pt p, cdt_pt q)
{
  ca_pt r;
  r.x = (p.x + q.x) / 2.0;
  r.y = (p.y + q.y) / 2.0;
  return r;
}

/* intern a node by key, returning its id; append its point on first sight */
static int node_intern(GHashTable *map, GArray *pts, gint64 key, ca_pt p)
{
  gpointer hit = g_hash_table_lookup(map, &key);
  if (hit != NULL)
    return GPOINTER_TO_INT(hit) - 1;
  int id = (int)pts->len;
  g_array_append_val(pts, p);
  gint64 *k = g_new(gint64, 1);
  *k = key;
  g_hash_table_insert(map, k, GINT_TO_POINTER(id + 1));
  return id;
}

/* id of an already-interned node by key, or -1 if it was never emitted */
static int node_lookup(GHashTable *map, gint64 key)
{
  gpointer hit = g_hash_table_lookup(map, &key);
  return hit != NULL ? GPOINTER_TO_INT(hit) - 1 : -1;
}

static gint64 chord_key(int va, int vb)
{
  int a = MIN(va, vb), b = MAX(va, vb);
  return CA_TAG_CHORD | ((gint64)a << 31) | (gint64)b;
}

/* union-find root of X in PARENT, with path halving */
static int uf_find(int *parent, int x)
{
  while (parent[x] != x) {
    parent[x] = parent[parent[x]];
    x = parent[x];
  }
  return x;
}

/* sign of the cross product (b-a) x (c-a), zero within a tiny tolerance */
static int orient_sign(ca_pt a, ca_pt b, ca_pt c)
{
  double d = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
  if (d > 1e-9)
    return 1;
  if (d < -1e-9)
    return -1;
  return 0;
}

/* do the open segments p1p2 and p3p4 properly cross?  A merely shared or
   touched endpoint (a zero orientation) does not count. */
static gboolean seg_cross(ca_pt p1, ca_pt p2, ca_pt p3, ca_pt p4)
{
  int d1 = orient_sign(p3, p4, p1), d2 = orient_sign(p3, p4, p2);
  int d3 = orient_sign(p1, p2, p3), d4 = orient_sign(p1, p2, p4);
  return d1 && d2 && d3 && d4 && d1 != d2 && d3 != d4;
}

/* is Q inside or on triangle ABC, either winding? */
static gboolean pt_in_tri(ca_pt q, ca_pt a, ca_pt b, ca_pt c)
{
  int s1 = orient_sign(a, b, q), s2 = orient_sign(b, c, q), s3 = orient_sign(c, a, q);
  gboolean neg = s1 < 0 || s2 < 0 || s3 < 0;
  gboolean pos = s1 > 0 || s2 > 0 || s3 > 0;
  return !(neg && pos);
}

static ca_pt cdt_to_ca(cdt_pt p)
{
  ca_pt r = {(double)p.x, (double)p.y};
  return r;
}

ca_axis *ca_build(const cdt_mesh *m, double prune_len)
{
  if (m == NULL)
    return NULL;

  GHashTable *map = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, NULL);
  GArray *pts = g_array_new(FALSE, FALSE, sizeof(ca_pt));
  GArray *segs = g_array_new(FALSE, FALSE, sizeof(ca_seg));
  int n_inside = 0;

  int nt = cdt_ntris(m);

  /* Per-triangle chord data, computed once.  chord[t][0..nch[t]-1] are the edge
     indices (0..2) of t's chords: edge i (opposite v[i]) joins v[(i+1)%3] and
     v[(i+2)%3], and is a chord when it is not a constraint (an inside triangle's
     non-constraint edge always borders another inside triangle).  A triangle
     with three chords is a junction. */
  int (*chord)[3] = g_malloc_n(nt > 0 ? nt : 1, sizeof *chord);
  int *nch = g_new0(int, nt > 0 ? nt : 1);
  gboolean *inside = g_new0(gboolean, nt > 0 ? nt : 1);
  for (int t = 0; t < nt; t++) {
    if (!cdt_tri_live(m, t) || !cdt_inside(m, t))
      continue;
    inside[t] = TRUE;
    n_inside++;
    for (int i = 0; i < 3; i++)
      if (!cdt_edge_constrained(m, t, i)) {
        int nb = cdt_tri_neighbor(m, t, i);
        if (nb >= 0 && cdt_tri_live(m, nb) && cdt_inside(m, nb))
          chord[t][nch[t]++] = i;
      }
  }

  if (n_inside == 0) {
    g_free(chord);
    g_free(nch);
    g_free(inside);
    g_hash_table_destroy(map);
    g_array_free(pts, TRUE);
    g_array_free(segs, TRUE);
    return NULL;
  }

  /* Merge adjacent junction triangles into one joint.  A thick crossing -- a
     '+' centre, an asterisk hub -- is triangulated into several three-chord
     junction triangles that share chords with one another; taken separately
     each contributes its own centroid node, leaving a little tangle of short
     segments between the true crossing and the arms instead of one clean
     meeting point.  Union the junction triangles that share a chord into fans.
     The collapse itself happens only after spur pruning (see below), on the
     fans this pass marks geometrically safe, so that it can never drop a branch
     that pruning would have kept. */
  int *parent = g_new(int, nt > 0 ? nt : 1);
  for (int t = 0; t < nt; t++)
    parent[t] = t;
  for (int t = 0; t < nt; t++) {
    if (!inside[t] || nch[t] != 3)
      continue;
    for (int k = 0; k < 3; k++) {
      int nb = cdt_tri_neighbor(m, t, chord[t][k]);
      if (nb >= 0 && inside[nb] && nch[nb] == 3) {
        int ra = uf_find(parent, t), rb = uf_find(parent, nb);
        if (ra != rb)
          parent[ra] = rb;
      }
    }
  }

  /* For each fan (union-find root) gather its triangles and triangle count, the
     chord incidences internal to the fan (each internal chord counted once per
     side, so a tree dual has 2*(tris-1) of them), and its area-weighted
     centroid (jsum = sum of centroid*area, jarea = total area). */
  GArray **comp = g_new0(GArray *, nt > 0 ? nt : 1);
  int *ntris_c = g_new0(int, nt > 0 ? nt : 1);
  int *internal_inc = g_new0(int, nt > 0 ? nt : 1);
  ca_pt *jsum = g_new0(ca_pt, nt > 0 ? nt : 1);
  double *jarea = g_new0(double, nt > 0 ? nt : 1);
  for (int t = 0; t < nt; t++) {
    if (!inside[t] || nch[t] != 3)
      continue;
    int v[3];
    cdt_tri_verts(m, t, v);
    cdt_pt p0 = cdt_point(m, v[0]), p1 = cdt_point(m, v[1]), p2 = cdt_point(m, v[2]);
    double area =
        fabs((double)(p1.x - p0.x) * (p2.y - p0.y) - (double)(p2.x - p0.x) * (p1.y - p0.y)) * 0.5;
    int r = uf_find(parent, t);
    jsum[r].x += (p0.x + p1.x + p2.x) / 3.0 * area;
    jsum[r].y += (p0.y + p1.y + p2.y) / 3.0 * area;
    jarea[r] += area;
    ntris_c[r]++;
    if (comp[r] == NULL)
      comp[r] = g_array_new(FALSE, FALSE, sizeof(int));
    g_array_append_val(comp[r], t);
    for (int k = 0; k < 3; k++) {
      int nb = cdt_tri_neighbor(m, t, chord[t][k]);
      if (nb >= 0 && inside[nb] && nch[nb] == 3 && uf_find(parent, nb) == r)
        internal_inc[r]++;
    }
  }

  /* Decide which fans are geometrically safe to collapse to one node, deciding
     once per fan at its root triangle.  Allow it only when (a) the fan is simply
     connected -- its triangle dual is a tree, 2*(tris-1) internal incidences, so
     it does not ring a hole whose closed axis loop a collapse would destroy; (b)
     it is small enough that the star-shape test below stays cheap (a genuine
     crossing hub is a handful of triangles; a huge "fan" is a finely toothed
     outline, not one joint); (c) the area-weighted centroid lies inside the
     domain; and (d) the fan is star-shaped from it, i.e. every spoke to an
     outward chord midpoint crosses no fan boundary edge, so no spoke cuts across
     background.  A fan that fails any test keeps the per-triangle routing (one
     node per triangle, joined through the shared chord midpoints), which always
     stays inside the domain.  Passing here only permits a collapse; whether it
     happens is settled after pruning, once the surviving arm count is known. */
  const int ca_merge_cap = 64;
  gboolean *mergeable = g_new0(gboolean, nt > 0 ? nt : 1);
  for (int t = 0; t < nt; t++) {
    if (!inside[t] || nch[t] != 3)
      continue;
    int r = uf_find(parent, t);
    if (t != r)
      continue;
    GArray *tris = comp[r];
    gboolean ok =
        jarea[r] > 0.0 && ntris_c[r] <= ca_merge_cap && internal_inc[r] <= 2 * (ntris_c[r] - 1);
    ca_pt c = {0, 0};
    if (ok) {
      c.x = jsum[r].x / jarea[r];
      c.y = jsum[r].y / jarea[r];
      gboolean in = FALSE; /* (b) representative inside a fan triangle */
      for (guint a = 0; a < tris->len && !in; a++) {
        int tt = g_array_index(tris, int, a), vv[3];
        cdt_tri_verts(m, tt, vv);
        in = pt_in_tri(c, cdt_to_ca(cdt_point(m, vv[0])), cdt_to_ca(cdt_point(m, vv[1])),
                       cdt_to_ca(cdt_point(m, vv[2])));
      }
      ok = in;
    }
    for (guint a = 0; ok && a < tris->len; a++) { /* (c) every spoke stays in the fan */
      int tt = g_array_index(tris, int, a), vv[3];
      cdt_tri_verts(m, tt, vv);
      for (int k = 0; ok && k < 3; k++) {
        int i = chord[tt][k], nb = cdt_tri_neighbor(m, tt, i);
        if (nb >= 0 && inside[nb] && nch[nb] == 3 && uf_find(parent, nb) == r)
          continue; /* internal chord, not a spoke */
        ca_pt mid = midpoint(cdt_point(m, vv[(i + 1) % 3]), cdt_point(m, vv[(i + 2) % 3]));
        for (guint b = 0; ok && b < tris->len; b++) {
          int ub = g_array_index(tris, int, b), wb[3];
          cdt_tri_verts(m, ub, wb);
          for (int e = 0; e < 3; e++) {
            int nbe = cdt_tri_neighbor(m, ub, e);
            if (!cdt_edge_constrained(m, ub, e) && nbe >= 0 && inside[nbe] && nch[nbe] == 3 &&
                uf_find(parent, nbe) == r)
              continue; /* a fan-internal edge lies inside the fan */
            ca_pt ea = cdt_to_ca(cdt_point(m, wb[(e + 1) % 3]));
            ca_pt eb = cdt_to_ca(cdt_point(m, wb[(e + 2) % 3]));
            if (seg_cross(c, mid, ea, eb)) {
              ok = FALSE;
              break;
            }
          }
        }
      }
    }
    mergeable[r] = ok;
  }

  for (int t = 0; t < nt; t++) {
    if (!inside[t])
      continue;
    int v[3];
    cdt_tri_verts(m, t, v);
    cdt_pt p[3] = {cdt_point(m, v[0]), cdt_point(m, v[1]), cdt_point(m, v[2])};

    if (nch[t] == 2) { /* sleeve: join the two chord midpoints */
      int i = chord[t][0], j = chord[t][1];
      int a = node_intern(map, pts, chord_key(v[(i + 1) % 3], v[(i + 2) % 3]),
                          midpoint(p[(i + 1) % 3], p[(i + 2) % 3]));
      int b = node_intern(map, pts, chord_key(v[(j + 1) % 3], v[(j + 2) % 3]),
                          midpoint(p[(j + 1) % 3], p[(j + 2) % 3]));
      ca_seg s = {a, b};
      g_array_append_val(segs, s);
    } else if (nch[t] == 3) {
      /* junction: this triangle's own centroid to each of its three chord
         midpoints.  A fan is always emitted per-triangle here; a safe one is
         contracted to a single node only after pruning. */
      ca_pt c = {(p[0].x + p[1].x + p[2].x) / 3.0, (p[0].y + p[1].y + p[2].y) / 3.0};
      int jn = node_intern(map, pts, CA_TAG_JUNCTION | (gint64)t, c);
      for (int k = 0; k < 3; k++) {
        int i = chord[t][k];
        int cm = node_intern(map, pts, chord_key(v[(i + 1) % 3], v[(i + 2) % 3]),
                             midpoint(p[(i + 1) % 3], p[(i + 2) % 3]));
        ca_seg s = {jn, cm};
        g_array_append_val(segs, s);
      }
    } else if (nch[t] == 1) { /* terminal: chord midpoint to the apex vertex */
      int i = chord[t][0];
      int cm = node_intern(map, pts, chord_key(v[(i + 1) % 3], v[(i + 2) % 3]),
                           midpoint(p[(i + 1) % 3], p[(i + 2) % 3]));
      ca_pt apex = {(double)p[i].x, (double)p[i].y};
      int ap = node_intern(map, pts, CA_TAG_APEX | (gint64)t, apex);
      ca_seg s = {cm, ap};
      g_array_append_val(segs, s);
    }
    /* nch == 0: a lone triangle has no chord and no meaningful centerline */
  }

  for (int t = 0; t < nt; t++)
    if (comp[t])
      g_array_free(comp[t], TRUE);
  g_free(comp);
  g_free(ntris_c);
  g_free(internal_inc);
  /* chord, nch, inside, parent, mergeable, jsum, jarea live until after the
     post-pruning contraction below, which needs them to find each fan's nodes
     and centroid. */

  int nn = (int)pts->len, ns = (int)segs->len;
  ca_seg *S = (ca_seg *)segs->data;

  /* adjacency: for each node, the indices of its incident segments */
  GArray **adj = g_new0(GArray *, nn);
  for (int i = 0; i < nn; i++)
    adj[i] = g_array_new(FALSE, FALSE, sizeof(int));
  for (int e = 0; e < ns; e++) {
    g_array_append_val(adj[S[e].a], e);
    g_array_append_val(adj[S[e].b], e);
  }

  /* Prune short blunt-end spur branches.  Repeatedly: from each tip (a node of
     degree one over the still-live segments) walk the degree-2 chain to the
     first node that isn't degree-2; if that far node is a junction (degree >= 3)
     and the chain is shorter than PRUNE_LEN, drop it.  Removing a junction's two
     short corner spurs drops it to degree one, so the main axis then runs to the
     end.  A long branch stays; so does an isolated branch between two tips (its
     far node is a tip, not a junction).  deg[] holds the final live degree. */
  gboolean *alive = g_new(gboolean, ns > 0 ? ns : 1);
  for (int e = 0; e < ns; e++)
    alive[e] = TRUE;
  int *deg = g_new(int, nn > 0 ? nn : 1);
  for (;;) {
    for (int i = 0; i < nn; i++)
      deg[i] = 0;
    for (int e = 0; e < ns; e++)
      if (alive[e]) {
        deg[S[e].a]++;
        deg[S[e].b]++;
      }
    if (prune_len <= 0.0)
      break;
    GArray *remove = g_array_new(FALSE, FALSE, sizeof(int));
    GArray *chain = g_array_new(FALSE, FALSE, sizeof(int));
    for (int n = 0; n < nn; n++) {
      if (deg[n] != 1)
        continue;
      g_array_set_size(chain, 0);
      int cur = n, e = -1;
      for (guint q = 0; q < adj[cur]->len; q++) {
        int s = g_array_index(adj[cur], int, q);
        if (alive[s]) {
          e = s;
          break;
        }
      }
      double len = 0.0;
      while (e >= 0) {
        g_array_append_val(chain, e);
        int other = (S[e].a == cur) ? S[e].b : S[e].a;
        ca_pt pc = g_array_index(pts, ca_pt, cur), po = g_array_index(pts, ca_pt, other);
        len += hypot(po.x - pc.x, po.y - pc.y);
        if (deg[other] != 2) { /* far end of the chain */
          if (len < prune_len && deg[other] >= 3)
            for (guint c = 0; c < chain->len; c++) {
              int cs = g_array_index(chain, int, c);
              g_array_append_val(remove, cs);
            }
          break;
        }
        int nxt = -1;
        for (guint r = 0; r < adj[other]->len; r++) {
          int s = g_array_index(adj[other], int, r);
          if (alive[s] && s != e) {
            nxt = s;
            break;
          }
        }
        cur = other;
        e = nxt;
      }
    }
    g_array_free(chain, TRUE);
    gboolean changed = remove->len > 0;
    for (guint c = 0; c < remove->len; c++)
      alive[g_array_index(remove, int, c)] = FALSE;
    g_array_free(remove, TRUE);
    if (!changed)
      break;
  }

  /* Contract genuine surviving crossings.  Pruning has just run on the full
     per-triangle graph -- exactly the graph built with no merge at all -- so
     every branch it keeps is still here.  Now collapse each geometrically safe
     fan to a single node at its centroid, but only where at least three arms
     survived the pruning: that marks a real crossing.  A fan with fewer live
     arms is a trunk passing through a once-dense region, and collapsing it would
     shrink that trunk to a point, dropping the branch pruning had kept. */
  int *node_fan = g_new(int, nn > 0 ? nn : 1);
  for (int i = 0; i < nn; i++)
    node_fan[i] = -1;
  int *rep = g_new(int, nt > 0 ? nt : 1); /* fan root -> representative node */
  for (int t = 0; t < nt; t++) {
    if (!inside[t] || nch[t] != 3)
      continue;
    int r = uf_find(parent, t);
    if (!mergeable[r])
      continue;
    int v[3];
    cdt_tri_verts(m, t, v);
    int jn = node_lookup(map, CA_TAG_JUNCTION | (gint64)t);
    if (jn >= 0)
      node_fan[jn] = r; /* a junction node belongs to its fan */
    for (int k = 0; k < 3; k++) {
      int i = chord[t][k], nb = cdt_tri_neighbor(m, t, i);
      if (nb >= 0 && inside[nb] && nch[nb] == 3 && uf_find(parent, nb) == r) {
        int cm = node_lookup(map, chord_key(v[(i + 1) % 3], v[(i + 2) % 3]));
        if (cm >= 0)
          node_fan[cm] = r; /* and so does a chord midpoint internal to it */
      }
    }
    if (t == r)
      rep[r] = jn; /* the root triangle's junction node stands for the fan */
  }

  /* an arm is a live segment with exactly one end inside the fan */
  int *live_arms = g_new0(int, nt > 0 ? nt : 1);
  for (int e = 0; e < ns; e++) {
    if (!alive[e])
      continue;
    int fa = node_fan[S[e].a], fb = node_fan[S[e].b];
    if (fa == fb)
      continue;
    if (fa >= 0)
      live_arms[fa]++;
    if (fb >= 0)
      live_arms[fb]++;
  }
  /* A fan node left at degree one is the blunt end of a branch that pruning kept
     but that terminates inside the fan (its long trunk ran out here rather than
     crossing the boundary, so live_arms did not count it).  Collapsing the fan
     would reroute that branch into self-loops and delete it, so a fan with such a
     surviving tip is not contracted. */
  gboolean *fan_tip = g_new0(gboolean, nt > 0 ? nt : 1);
  for (int i = 0; i < nn; i++)
    if (node_fan[i] >= 0 && deg[i] == 1)
      fan_tip[node_fan[i]] = TRUE;
  gboolean *contract = g_new0(gboolean, nt > 0 ? nt : 1);
  for (int t = 0; t < nt; t++)
    if (inside[t] && nch[t] == 3) {
      int r = uf_find(parent, t);
      if (mergeable[r] && t == r) {
        contract[r] = live_arms[r] >= 3 && !fan_tip[r];
        if (contract[r]) {
          ca_pt c = {jsum[r].x / jarea[r], jsum[r].y / jarea[r]};
          g_array_index(pts, ca_pt, rep[r]) = c; /* move the joint to the centroid */
        }
      }
    }

  /* reroute every live segment through the representative, dropping the ones
     that fall entirely inside a contracted fan */
  for (int e = 0; e < ns; e++) {
    if (!alive[e])
      continue;
    int fa = node_fan[S[e].a], fb = node_fan[S[e].b];
    if (fa >= 0 && contract[fa])
      S[e].a = rep[fa];
    if (fb >= 0 && contract[fb])
      S[e].b = rep[fb];
    if (S[e].a == S[e].b)
      alive[e] = FALSE;
  }

  /* rebuild adjacency and degrees on the contracted graph for the path walk */
  for (int i = 0; i < nn; i++)
    g_array_set_size(adj[i], 0);
  for (int e = 0; e < ns; e++)
    if (alive[e]) {
      g_array_append_val(adj[S[e].a], e);
      g_array_append_val(adj[S[e].b], e);
    }
  for (int i = 0; i < nn; i++)
    deg[i] = 0;
  for (int e = 0; e < ns; e++)
    if (alive[e]) {
      deg[S[e].a]++;
      deg[S[e].b]++;
    }

  g_free(node_fan);
  g_free(rep);
  g_free(live_arms);
  g_free(fan_tip);
  g_free(contract);
  g_free(chord);
  g_free(nch);
  g_free(inside);
  g_free(parent);
  g_free(mergeable);
  g_free(jsum);
  g_free(jarea);

  ca_axis *ax = g_new0(ca_axis, 1);
  ax->paths = g_ptr_array_new();
  ax->closed = g_array_new(FALSE, FALSE, sizeof(gboolean));
  gboolean *used = g_new0(gboolean, ns > 0 ? ns : 1);
  for (int e = 0; e < ns; e++)
    if (!alive[e])
      used[e] = TRUE; /* a pruned segment is treated as already consumed */

#define CA_OTHER(e, cur) (S[e].a == (cur) ? S[e].b : S[e].a)
#define CA_PT(id) (g_array_index(pts, ca_pt, (id)))

  /* open branches: start at every node whose degree is not two */
  for (int n = 0; n < nn; n++) {
    if (deg[n] == 2)
      continue;
    for (guint q = 0; q < adj[n]->len; q++) {
      int s = g_array_index(adj[n], int, q);
      if (used[s])
        continue;
      GArray *path = g_array_new(FALSE, FALSE, sizeof(ca_pt));
      int cur = n, e = s;
      g_array_append_val(path, CA_PT(cur));
      for (;;) {
        used[e] = TRUE;
        int other = CA_OTHER(e, cur);
        g_array_append_val(path, CA_PT(other));
        if (deg[other] != 2)
          break;
        int nxt = -1;
        for (guint r = 0; r < adj[other]->len; r++) {
          int idx = g_array_index(adj[other], int, r);
          if (idx != e && !used[idx]) {
            nxt = idx;
            break;
          }
        }
        if (nxt < 0)
          break;
        cur = other;
        e = nxt;
      }
      g_ptr_array_add(ax->paths, path);
      gboolean cl = FALSE;
      g_array_append_val(ax->closed, cl);
    }
  }

  /* closed loops: any segments the open walks did not consume */
  for (int s = 0; s < ns; s++) {
    if (used[s])
      continue;
    GArray *path = g_array_new(FALSE, FALSE, sizeof(ca_pt));
    int start = S[s].a, cur = start, e = s;
    g_array_append_val(path, CA_PT(start));
    for (;;) {
      used[e] = TRUE;
      int other = CA_OTHER(e, cur);
      g_array_append_val(path, CA_PT(other));
      if (other == start)
        break;
      int nxt = -1;
      for (guint r = 0; r < adj[other]->len; r++) {
        int idx = g_array_index(adj[other], int, r);
        if (idx != e && !used[idx]) {
          nxt = idx;
          break;
        }
      }
      if (nxt < 0)
        break;
      cur = other;
      e = nxt;
    }
    g_ptr_array_add(ax->paths, path);
    gboolean cl = TRUE;
    g_array_append_val(ax->closed, cl);
  }

#undef CA_OTHER
#undef CA_PT

  g_free(used);
  g_free(alive);
  g_free(deg);
  for (int i = 0; i < nn; i++)
    g_array_free(adj[i], TRUE);
  g_free(adj);
  g_hash_table_destroy(map);
  g_array_free(pts, TRUE);
  g_array_free(segs, TRUE);
  return ax;
}

void ca_free(ca_axis *a)
{
  if (a == NULL)
    return;
  for (guint i = 0; i < a->paths->len; i++)
    g_array_free((GArray *)a->paths->pdata[i], TRUE);
  g_ptr_array_free(a->paths, TRUE);
  g_array_free(a->closed, TRUE);
  g_free(a);
}

int ca_npaths(const ca_axis *a)
{
  return a == NULL ? 0 : (int)a->paths->len;
}

int ca_path_len(const ca_axis *a, int i)
{
  return (int)((GArray *)a->paths->pdata[i])->len;
}

ca_pt ca_path_point(const ca_axis *a, int i, int j)
{
  return g_array_index((GArray *)a->paths->pdata[i], ca_pt, j);
}

gboolean ca_path_closed(const ca_axis *a, int i)
{
  return g_array_index(a->closed, gboolean, i);
}
