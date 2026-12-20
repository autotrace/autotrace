/*
 * SPDX-FileCopyrightText: © 2026 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* Unit test for the chordal axis (src/chordal-axis.c), run by "make check" via
   tests/other-chordal-axis/run.  Builds a few shapes, triangulates them and
   checks the axis: that every axis point stays inside the shape, and that the
   branch/loop topology is what the shape calls for.  Exits non-zero on
   failure.  Every input is generated here. */

#include <glib.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "cdt.h"
#include "chordal-axis.h"

static int fails = 0;
#define CHECK(cond, ...)                                                                           \
  do {                                                                                             \
    if (!(cond)) {                                                                                 \
      fails++;                                                                                     \
      printf("FAIL: ");                                                                            \
      printf(__VA_ARGS__);                                                                         \
      printf("  (%s:%d)\n", __FILE__, __LINE__);                                                   \
    }                                                                                              \
  } while (0)

/* ---- a tiny polygon builder: points plus closed loops of segments ---- */

typedef struct {
  GArray *pts; /* cdt_pt */
  GArray *sa;  /* int */
  GArray *sb;  /* int */
  int prev, first;
} poly;

static poly *poly_new(void)
{
  poly *p = g_new0(poly, 1);
  p->pts = g_array_new(FALSE, FALSE, sizeof(cdt_pt));
  p->sa = g_array_new(FALSE, FALSE, sizeof(int));
  p->sb = g_array_new(FALSE, FALSE, sizeof(int));
  p->prev = p->first = -1;
  return p;
}
static void poly_free(poly *p)
{
  g_array_free(p->pts, TRUE);
  g_array_free(p->sa, TRUE);
  g_array_free(p->sb, TRUE);
  g_free(p);
}
static void loop_begin(poly *p)
{
  p->prev = p->first = -1;
}
static void loop_pt(poly *p, gint64 x, gint64 y)
{
  cdt_pt pt = {x, y};
  int id = (int)p->pts->len;
  g_array_append_val(p->pts, pt);
  if (p->first < 0)
    p->first = id;
  else {
    g_array_append_val(p->sa, p->prev);
    g_array_append_val(p->sb, id);
  }
  p->prev = id;
}
static void loop_end(poly *p)
{
  g_array_append_val(p->sa, p->prev);
  g_array_append_val(p->sb, p->first);
}
static void loop_edge(poly *p, double x0, double y0, double x1, double y1, int n)
{
  for (int i = 0; i < n; i++) {
    double t = (double)i / n;
    loop_pt(p, (gint64)llround(x0 + (x1 - x0) * t), (gint64)llround(y0 + (y1 - y0) * t));
  }
}
static cdt_mesh *poly_cdt(poly *p)
{
  return cdt_build((cdt_pt *)p->pts->data, (int)p->pts->len, (int *)p->sa->data, (int *)p->sb->data,
                   (int)p->sa->len);
}

/* ---- checks over an axis ---- */

/* every axis point must lie within the closure of some inside triangle */
static void check_inside(const cdt_mesh *m, const ca_axis *a, const char *name)
{
  int bad = 0, nt = cdt_ntris(m);
  for (int i = 0; i < ca_npaths(a); i++)
    for (int j = 0; j < ca_path_len(a, i); j++) {
      ca_pt q = ca_path_point(a, i, j);
      gboolean in = FALSE;
      for (int t = 0; t < nt && !in; t++) {
        if (!cdt_tri_live(m, t) || !cdt_inside(m, t))
          continue;
        int v[3];
        cdt_tri_verts(m, t, v);
        cdt_pt A = cdt_point(m, v[0]), B = cdt_point(m, v[1]), C = cdt_point(m, v[2]);
        /* CCW triangle: inside-or-on when all three edge cross products >= 0 */
        double e0 = (double)(B.x - A.x) * (q.y - A.y) - (double)(B.y - A.y) * (q.x - A.x);
        double e1 = (double)(C.x - B.x) * (q.y - B.y) - (double)(C.y - B.y) * (q.x - B.x);
        double e2 = (double)(A.x - C.x) * (q.y - C.y) - (double)(A.y - C.y) * (q.x - C.x);
        if (e0 >= -1.0 && e1 >= -1.0 && e2 >= -1.0)
          in = TRUE;
      }
      if (!in)
        bad++;
    }
  CHECK(bad == 0, "%s: %d axis point(s) outside the domain", name, bad);
}

/* bounding box of all axis points */
static void axis_bbox(const ca_axis *a, double *minx, double *miny, double *maxx, double *maxy)
{
  *minx = *miny = 1e18;
  *maxx = *maxy = -1e18;
  for (int i = 0; i < ca_npaths(a); i++)
    for (int j = 0; j < ca_path_len(a, i); j++) {
      ca_pt q = ca_path_point(a, i, j);
      *minx = MIN(*minx, q.x);
      *miny = MIN(*miny, q.y);
      *maxx = MAX(*maxx, q.x);
      *maxy = MAX(*maxy, q.y);
    }
}

/* highest number of open-path endpoints that coincide (a junction has >= 3) */
static int max_endpoint_degree(const ca_axis *a)
{
  GHashTable *h = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  int best = 0;
  for (int i = 0; i < ca_npaths(a); i++) {
    if (ca_path_closed(a, i))
      continue;
    int L = ca_path_len(a, i);
    int ends[2] = {0, L - 1};
    for (int k = 0; k < 2; k++) {
      ca_pt q = ca_path_point(a, i, ends[k]);
      char *key = g_strdup_printf("%.0f,%.0f", q.x, q.y);
      int c = GPOINTER_TO_INT(g_hash_table_lookup(h, key)) + 1;
      g_hash_table_replace(h, key, GINT_TO_POINTER(c));
      if (c > best)
        best = c;
    }
  }
  g_hash_table_destroy(h);
  return best;
}

/* number of distinct junction nodes (an open-path endpoint shared by >= 3
   branches) within radius R of (CX, CY) */
static int count_junctions_near(const ca_axis *a, double cx, double cy, double R)
{
  GHashTable *deg = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  for (int i = 0; i < ca_npaths(a); i++) {
    if (ca_path_closed(a, i))
      continue;
    int L = ca_path_len(a, i), ends[2] = {0, L - 1};
    for (int k = 0; k < 2; k++) {
      ca_pt q = ca_path_point(a, i, ends[k]);
      char *key = g_strdup_printf("%.0f,%.0f", q.x, q.y);
      int c = GPOINTER_TO_INT(g_hash_table_lookup(deg, key)) + 1;
      g_hash_table_replace(deg, key, GINT_TO_POINTER(c));
    }
  }
  GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  for (int i = 0; i < ca_npaths(a); i++) {
    if (ca_path_closed(a, i))
      continue;
    int L = ca_path_len(a, i), ends[2] = {0, L - 1};
    for (int k = 0; k < 2; k++) {
      ca_pt q = ca_path_point(a, i, ends[k]);
      char *key = g_strdup_printf("%.0f,%.0f", q.x, q.y);
      if (GPOINTER_TO_INT(g_hash_table_lookup(deg, key)) >= 3 && hypot(q.x - cx, q.y - cy) <= R)
        g_hash_table_add(seen, key); /* takes ownership of key */
      else
        g_free(key);
    }
  }
  int n = (int)g_hash_table_size(seen);
  g_hash_table_destroy(seen);
  g_hash_table_destroy(deg);
  return n;
}

/* ---- the shapes ---- */

static void test_bar(void)
{
  poly *p = poly_new();
  loop_begin(p);
  loop_edge(p, 0, 0, 1000, 0, 20);
  loop_edge(p, 1000, 0, 1000, 100, 2);
  loop_edge(p, 1000, 100, 0, 100, 20);
  loop_edge(p, 0, 100, 0, 0, 2);
  loop_end(p);
  cdt_mesh *m = poly_cdt(p);
  CHECK(m != NULL, "bar: cdt_build failed");
  if (m) {
    ca_axis *a = ca_build(m, 0.0);
    CHECK(a && ca_npaths(a) > 0, "bar: no axis");
    if (a) {
      check_inside(m, a, "bar");
      /* the spine is the longest path: it runs nearly the whole length and
         stays on the centre line (the short end spurs reach the corners) */
      int spine = -1, best = 0;
      for (int i = 0; i < ca_npaths(a); i++)
        if (ca_path_len(a, i) > best) {
          best = ca_path_len(a, i);
          spine = i;
        }
      double sminx = 1e18, smaxx = -1e18, sminy = 1e18, smaxy = -1e18;
      for (int j = 0; spine >= 0 && j < ca_path_len(a, spine); j++) {
        ca_pt q = ca_path_point(a, spine, j);
        sminx = MIN(sminx, q.x);
        smaxx = MAX(smaxx, q.x);
        sminy = MIN(sminy, q.y);
        smaxy = MAX(smaxy, q.y);
      }
      CHECK(smaxx - sminx > 800, "bar: spine too short (%.0f)", smaxx - sminx);
      CHECK(sminy > 20 && smaxy < 80, "bar: spine not centered (y %.0f..%.0f)", sminy, smaxy);
    }
    ca_free(a);
    cdt_free(m);
  }
  poly_free(p);
}

/* Pruning drops the short corner spurs a blunt end leaves, so a plain bar
   collapses to its single centred spine. */
static void test_prune(void)
{
  poly *p = poly_new();
  loop_begin(p);
  loop_edge(p, 0, 0, 1000, 0, 20);
  loop_edge(p, 1000, 0, 1000, 100, 2);
  loop_edge(p, 1000, 100, 0, 100, 20);
  loop_edge(p, 0, 100, 0, 0, 2);
  loop_end(p);
  cdt_mesh *m = poly_cdt(p);
  CHECK(m != NULL, "prune: cdt_build failed");
  if (m) {
    ca_axis *a0 = ca_build(m, 0.0); /* unpruned: spine plus corner spurs */
    int n0 = a0 ? ca_npaths(a0) : 0;
    ca_free(a0);
    /* the bar is 100 across, so its corner spurs are well under this */
    ca_axis *a = ca_build(m, 90.0);
    CHECK(a && ca_npaths(a) > 0, "prune: no axis");
    if (a) {
      check_inside(m, a, "prune");
      CHECK(ca_npaths(a) < n0, "prune: no spur removed (%d paths, was %d)", ca_npaths(a), n0);
      double minx = 1e18, maxx = -1e18, miny = 1e18, maxy = -1e18;
      for (int i = 0; i < ca_npaths(a); i++)
        for (int j = 0; j < ca_path_len(a, i); j++) {
          ca_pt q = ca_path_point(a, i, j);
          minx = MIN(minx, q.x);
          maxx = MAX(maxx, q.x);
          miny = MIN(miny, q.y);
          maxy = MAX(maxy, q.y);
        }
      CHECK(maxx - minx > 800, "prune: spine too short (%.0f)", maxx - minx);
      CHECK(miny > 20 && maxy < 80, "prune: axis not centered (y %.0f..%.0f)", miny, maxy);
    }
    ca_free(a);
    cdt_free(m);
  }
  poly_free(p);
}

static void test_plus(void)
{
  poly *p = poly_new();
  double a = 100, b = 400;
  double c[][2] = {{a, a},   {b, a},   {b, -a}, {a, -a}, {a, -b}, {-a, -b},
                   {-a, -a}, {-b, -a}, {-b, a}, {-a, a}, {-a, b}, {a, b}};
  loop_begin(p);
  for (int i = 0; i < 12; i++) {
    double *u = c[i], *v = c[(i + 1) % 12];
    int n = (int)(hypot(v[0] - u[0], v[1] - u[1]) / 40);
    loop_edge(p, u[0], u[1], v[0], v[1], n < 1 ? 1 : n);
  }
  loop_end(p);
  cdt_mesh *m = poly_cdt(p);
  CHECK(m != NULL, "plus: cdt_build failed");
  if (m) {
    ca_axis *ax = ca_build(m, 0.0);
    CHECK(ax && ca_npaths(ax) >= 4, "plus: expected >= 4 branches, got %d", ax ? ca_npaths(ax) : 0);
    if (ax) {
      check_inside(m, ax, "plus");
      double minx, miny, maxx, maxy;
      axis_bbox(ax, &minx, &miny, &maxx, &maxy);
      /* the axis reaches into all four arms */
      CHECK(maxx > 380 && minx < -380 && maxy > 380 && miny < -380,
            "plus: arms not reached (x %.0f..%.0f y %.0f..%.0f)", minx, maxx, miny, maxy);
      /* a branch point where >= 3 branches meet */
      CHECK(max_endpoint_degree(ax) >= 3, "plus: no junction node found");
      /* the four arms meet at ONE centre node: adjacent junction triangles are
         merged into a single joint, not a short bridge between two centroids.
         (The blunt arm ends leave their own corner-spur junctions, but those
         sit out at the tips, far from the centre.) */
      CHECK(count_junctions_near(ax, 0, 0, 150) == 1,
            "plus: centre is not a single junction node (%d found)",
            count_junctions_near(ax, 0, 0, 150));
    }
    ca_free(ax);
    cdt_free(m);
  }
  poly_free(p);
}

static void test_ring(void)
{
  poly *p = poly_new();
  int N = 64;
  double cx = 1000, cy = 1000, R = 500, r = 250;
  loop_begin(p);
  for (int i = 0; i < N; i++) {
    double th = 2 * G_PI * i / N;
    loop_pt(p, (gint64)llround(cx + R * cos(th)), (gint64)llround(cy + R * sin(th)));
  }
  loop_end(p);
  loop_begin(p);
  for (int i = 0; i < N; i++) {
    double th = -2 * G_PI * i / N;
    loop_pt(p, (gint64)llround(cx + r * cos(th)), (gint64)llround(cy + r * sin(th)));
  }
  loop_end(p);
  cdt_mesh *m = poly_cdt(p);
  CHECK(m != NULL, "ring: cdt_build failed");
  if (m) {
    ca_axis *a = ca_build(m, 0.0);
    CHECK(a != NULL, "ring: no axis");
    if (a) {
      check_inside(m, a, "ring");
      int closed = 0;
      for (int i = 0; i < ca_npaths(a); i++)
        if (ca_path_closed(a, i))
          closed++;
      CHECK(closed >= 1, "ring: expected a closed loop, got %d (of %d)", closed, ca_npaths(a));
      /* every axis point sits in the ring, between the two radii */
      int off = 0;
      for (int i = 0; i < ca_npaths(a); i++)
        for (int j = 0; j < ca_path_len(a, i); j++) {
          ca_pt q = ca_path_point(a, i, j);
          double d = hypot(q.x - cx, q.y - cy);
          if (d < r - 2 || d > R + 2)
            off++;
        }
      CHECK(off == 0, "ring: %d axis point(s) outside the annulus band", off);
    }
    ca_free(a);
    cdt_free(m);
  }
  poly_free(p);
}

static void test_degenerate(void)
{
  CHECK(ca_build(NULL, 0.0) == NULL, "ca_build(NULL, 0.0) should be NULL");

  /* a lone triangle has no chord, hence no axis branch */
  cdt_pt pts[] = {{0, 0}, {100, 0}, {50, 100}};
  int sa[] = {0, 1, 2}, sb[] = {1, 2, 0};
  cdt_mesh *m = cdt_build(pts, 3, sa, sb, 3);
  CHECK(m != NULL, "triangle: cdt_build failed");
  if (m) {
    ca_axis *a = ca_build(m, 0.0);
    CHECK(a != NULL && ca_npaths(a) == 0, "triangle: expected an empty axis");
    ca_free(a);
    cdt_free(m);
  }
}

int main(void)
{
  test_bar();
  test_prune();
  test_plus();
  test_ring();
  test_degenerate();

  if (fails) {
    printf("chordal-axis-test: %d FAILED\n", fails);
    return 1;
  }
  printf("chordal-axis-test: all checks passed\n");
  return 0;
}
