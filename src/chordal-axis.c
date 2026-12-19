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

static gint64 chord_key(int va, int vb)
{
  int a = MIN(va, vb), b = MAX(va, vb);
  return CA_TAG_CHORD | ((gint64)a << 31) | (gint64)b;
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
  for (int t = 0; t < nt; t++) {
    if (!cdt_tri_live(m, t) || !cdt_inside(m, t))
      continue;
    n_inside++;

    int v[3];
    cdt_tri_verts(m, t, v);
    cdt_pt p[3] = {cdt_point(m, v[0]), cdt_point(m, v[1]), cdt_point(m, v[2])};

    /* edge i (opposite v[i]) joins v[(i+1)%3] and v[(i+2)%3]; it is a chord
       when it is not a constraint (an inside triangle's non-constraint edge
       always borders another inside triangle) */
    int chord[3], nch = 0;
    for (int i = 0; i < 3; i++)
      if (!cdt_edge_constrained(m, t, i)) {
        int nb = cdt_tri_neighbor(m, t, i);
        if (nb >= 0 && cdt_tri_live(m, nb) && cdt_inside(m, nb))
          chord[nch++] = i;
      }

    if (nch == 2) { /* sleeve: join the two chord midpoints */
      int i = chord[0], j = chord[1];
      int a = node_intern(map, pts, chord_key(v[(i + 1) % 3], v[(i + 2) % 3]),
                          midpoint(p[(i + 1) % 3], p[(i + 2) % 3]));
      int b = node_intern(map, pts, chord_key(v[(j + 1) % 3], v[(j + 2) % 3]),
                          midpoint(p[(j + 1) % 3], p[(j + 2) % 3]));
      ca_seg s = {a, b};
      g_array_append_val(segs, s);
    } else if (nch == 3) { /* junction: centroid to each chord midpoint */
      ca_pt c = {(p[0].x + p[1].x + p[2].x) / 3.0, (p[0].y + p[1].y + p[2].y) / 3.0};
      int jn = node_intern(map, pts, CA_TAG_JUNCTION | (gint64)t, c);
      for (int k = 0; k < 3; k++) {
        int i = chord[k];
        int cm = node_intern(map, pts, chord_key(v[(i + 1) % 3], v[(i + 2) % 3]),
                             midpoint(p[(i + 1) % 3], p[(i + 2) % 3]));
        ca_seg s = {jn, cm};
        g_array_append_val(segs, s);
      }
    } else if (nch == 1) { /* terminal: chord midpoint to the apex vertex */
      int i = chord[0];
      int cm = node_intern(map, pts, chord_key(v[(i + 1) % 3], v[(i + 2) % 3]),
                           midpoint(p[(i + 1) % 3], p[(i + 2) % 3]));
      ca_pt apex = {(double)p[i].x, (double)p[i].y};
      int ap = node_intern(map, pts, CA_TAG_APEX | (gint64)t, apex);
      ca_seg s = {cm, ap};
      g_array_append_val(segs, s);
    }
    /* nch == 0: a lone triangle has no chord and no meaningful centerline */
  }

  if (n_inside == 0) {
    g_hash_table_destroy(map);
    g_array_free(pts, TRUE);
    g_array_free(segs, TRUE);
    return NULL;
  }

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
