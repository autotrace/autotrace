/*
 * SPDX-FileCopyrightText: © 2026 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* Unit test for the constrained Delaunay triangulation (src/cdt.c), run by
   "make check" through tests/other-cdt/run.  Checks, on inputs anyone can
   regenerate: the exact predicates; the empty-circumcircle property on random
   points; that every constraint edge of a polygon is present and flagged; that
   the inside-domain area equals the polygon area (outline minus holes); a fuzz
   over random non-convex star polygons; and that a branching shape yields the
   junction triangles the chordal axis needs (#350).  Exits non-zero on any
   failure. */

#include "cdt.h"
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

static int fails = 0;
#define CHECK(c, ...)                                                                              \
  do {                                                                                             \
    if (!(c)) {                                                                                    \
      printf("FAIL: ");                                                                            \
      printf(__VA_ARGS__);                                                                         \
      printf("\n");                                                                                \
      fails++;                                                                                     \
    }                                                                                              \
  } while (0)

static long long tri_area2(cdt_pt a, cdt_pt b, cdt_pt c)
{
  long long s = (long long)(b.x - a.x) * (c.y - a.y) - (long long)(b.y - a.y) * (c.x - a.x);
  return s < 0 ? -s : s;
}

static long long loop_area2(const cdt_pt *p, const int *idx, int n)
{
  long long s = 0;
  for (int i = 0; i < n; i++)
    s += p[idx[i]].x * p[idx[(i + 1) % n]].y - p[idx[(i + 1) % n]].x * p[idx[i]].y;
  return s < 0 ? -s : s;
}

/* mesh integrity: no live triangle references a dead neighbor, links symmetric */
static void check_integrity(cdt_mesh *m, const char *name)
{
  int nt = cdt_ntris(m);
  for (int t = 0; t < nt; t++) {
    if (!cdt_tri_live(m, t))
      continue;
    for (int i = 0; i < 3; i++) {
      int nb = cdt_tri_neighbor(m, t, i);
      if (nb < 0)
        continue;
      CHECK(cdt_tri_live(m, nb), "%s: live t%d -> dead t%d", name, t, nb);
      int back = 0;
      for (int j = 0; j < 3; j++)
        if (cdt_tri_neighbor(m, nb, j) == t)
          back = 1;
      CHECK(back, "%s: asymmetric neighbor t%d<->t%d", name, t, nb);
    }
  }
}

static gboolean edge_present_constrained(cdt_mesh *m, int a, int b)
{
  int nt = cdt_ntris(m);
  for (int t = 0; t < nt; t++) {
    if (!cdt_tri_live(m, t))
      continue;
    int v[3];
    cdt_tri_verts(m, t, v);
    for (int i = 0; i < 3; i++) {
      int x = v[(i + 1) % 3], y = v[(i + 2) % 3];
      if (((x == a && y == b) || (x == b && y == a)) && cdt_edge_constrained(m, t, i))
        return TRUE;
    }
  }
  return FALSE;
}

static void test_predicates(void)
{
  CHECK(cdt_orient2d((cdt_pt){0, 0}, (cdt_pt){1, 0}, (cdt_pt){0, 1}) > 0, "orient CCW");
  CHECK(cdt_orient2d((cdt_pt){0, 0}, (cdt_pt){0, 1}, (cdt_pt){1, 0}) < 0, "orient CW");
  CHECK(cdt_orient2d((cdt_pt){0, 0}, (cdt_pt){1, 1}, (cdt_pt){2, 2}) == 0, "orient collinear");
  CHECK(cdt_incircle((cdt_pt){0, 0}, (cdt_pt){4, 0}, (cdt_pt){4, 4}, (cdt_pt){1, 1}) > 0,
        "incircle inside");
  CHECK(cdt_incircle((cdt_pt){0, 0}, (cdt_pt){4, 0}, (cdt_pt){4, 4}, (cdt_pt){99, 99}) < 0,
        "incircle outside");
}

static void test_delaunay_random(int npts, unsigned seed)
{
  srand(seed);
  cdt_pt *p = g_new(cdt_pt, npts);
  for (int i = 0; i < npts; i++)
    p[i] = (cdt_pt){rand() % 2000, rand() % 2000};
  for (int i = 0; i < npts; i++)
    for (int j = i + 1; j < npts; j++)
      while (p[j].x == p[i].x && p[j].y == p[i].y)
        p[j] = (cdt_pt){rand() % 2000, rand() % 2000};

  cdt_mesh *m = cdt_build(p, npts, NULL, NULL, 0);
  CHECK(m != NULL, "delaunay build NULL (n=%d seed=%u)", npts, seed);
  if (m) {
    check_integrity(m, "delaunay");
    int nt = cdt_ntris(m), viol = 0;
    for (int t = 0; t < nt; t++) {
      if (!cdt_tri_live(m, t))
        continue;
      int v[3];
      cdt_tri_verts(m, t, v);
      if (v[0] >= npts || v[1] >= npts || v[2] >= npts)
        continue; /* touches super-triangle */
      cdt_pt a = cdt_point(m, v[0]), b = cdt_point(m, v[1]), c = cdt_point(m, v[2]);
      for (int q = 0; q < npts; q++)
        if (q != v[0] && q != v[1] && q != v[2] && cdt_incircle(a, b, c, cdt_point(m, q)) > 0)
          viol++;
    }
    CHECK(viol == 0, "delaunay: %d empty-circle violations (n=%d seed=%u)", viol, npts, seed);
    cdt_free(m);
  }
  g_free(p);
}

static void test_polygon(const char *name, const cdt_pt *pts, int npts, int (*loops)[2], int nloops,
                         long long expect_area2)
{
  int nseg = 0;
  for (int l = 0; l < nloops; l++)
    nseg += loops[l][1];
  int *sa = g_new(int, nseg), *sb = g_new(int, nseg), k = 0;
  for (int l = 0; l < nloops; l++)
    for (int i = 0; i < loops[l][1]; i++) {
      sa[k] = loops[l][0] + i;
      sb[k] = loops[l][0] + (i + 1) % loops[l][1];
      k++;
    }
  cdt_mesh *m = cdt_build(pts, npts, sa, sb, nseg);
  CHECK(m != NULL, "%s: build NULL", name);
  if (m) {
    check_integrity(m, name);
    for (int e = 0; e < nseg; e++)
      CHECK(edge_present_constrained(m, sa[e], sb[e]), "%s: constraint %d-%d missing", name, sa[e],
            sb[e]);
    long long in2 = 0;
    int nt = cdt_ntris(m);
    for (int t = 0; t < nt; t++)
      if (cdt_inside(m, t)) {
        int v[3];
        cdt_tri_verts(m, t, v);
        in2 += tri_area2(cdt_point(m, v[0]), cdt_point(m, v[1]), cdt_point(m, v[2]));
      }
    CHECK(in2 == expect_area2, "%s: inside area2 %lld != %lld", name, in2, expect_area2);
    cdt_free(m);
  }
  g_free(sa);
  g_free(sb);
}

static void test_fuzz(int N, unsigned seed)
{
  srand(seed);
  cdt_pt *p = g_new(cdt_pt, N);
  for (int i = 0; i < N; i++) {
    double ang = 2.0 * G_PI * i / N, r = 200 + rand() % 800;
    p[i] = (cdt_pt){(gint64)(1000 + r * cos(ang)), (gint64)(1000 + r * sin(ang))};
  }
  for (int i = 0; i < N; i++)
    for (int j = i + 1; j < N; j++)
      if (p[i].x == p[j].x && p[i].y == p[j].y)
        p[j].x += 1 + (j & 3);
  int *sa = g_new(int, N), *sb = g_new(int, N);
  for (int i = 0; i < N; i++) {
    sa[i] = i;
    sb[i] = (i + 1) % N;
  }
  long long exp2 = loop_area2(p, sa, N); /* sa happens to be 0..N-1 */

  cdt_mesh *m = cdt_build(p, N, sa, sb, N);
  CHECK(m != NULL, "fuzz N=%d seed=%u build NULL", N, seed);
  if (m) {
    check_integrity(m, "fuzz");
    for (int e = 0; e < N; e++)
      CHECK(edge_present_constrained(m, sa[e], sb[e]), "fuzz N=%d seed=%u: edge %d missing", N,
            seed, e);
    long long in2 = 0;
    int nt = cdt_ntris(m);
    for (int t = 0; t < nt; t++)
      if (cdt_inside(m, t)) {
        int v[3];
        cdt_tri_verts(m, t, v);
        in2 += tri_area2(cdt_point(m, v[0]), cdt_point(m, v[1]), cdt_point(m, v[2]));
      }
    CHECK(in2 == exp2, "fuzz N=%d seed=%u: area2 %lld != %lld", N, seed, in2, exp2);
    cdt_free(m);
  }
  g_free(p);
  g_free(sa);
  g_free(sb);
}

/* a branching shape must produce at least one junction triangle (3 chords) */
static void test_junction(void)
{
  cdt_pt plus[] = {{40, 0},   {80, 0},   {80, 40}, {120, 40}, {120, 80}, {80, 80},
                   {80, 120}, {40, 120}, {40, 80}, {0, 80},   {0, 40},   {40, 40}};
  int loops[][2] = {{0, 12}};
  int sa[12], sb[12];
  for (int i = 0; i < 12; i++) {
    sa[i] = i;
    sb[i] = (i + 1) % 12;
  }
  (void)loops;
  cdt_mesh *m = cdt_build(plus, 12, sa, sb, 12);
  CHECK(m != NULL, "junction: build NULL");
  if (m) {
    int junc = 0, nt = cdt_ntris(m);
    for (int t = 0; t < nt; t++) {
      if (!cdt_inside(m, t))
        continue;
      int chords = 0;
      for (int i = 0; i < 3; i++) {
        int nb = cdt_tri_neighbor(m, t, i);
        if (nb >= 0 && cdt_inside(m, nb) && !cdt_edge_constrained(m, t, i))
          chords++;
      }
      if (chords == 3)
        junc++;
    }
    CHECK(junc >= 1, "junction: a 4-arm plus produced no junction triangle");
    cdt_free(m);
  }
}

/* degenerate / non-simple input must be rejected (cdt.h: NULL) */
static void test_selfcross(void)
{
  /* bow-tie: edges 0-1 and 2-3 cross in their interiors */
  cdt_pt p[] = {{0, 0}, {100, 100}, {100, 0}, {0, 100}};
  int sa[] = {0, 1, 2, 3}, sb[] = {1, 2, 3, 0};
  cdt_mesh *m = cdt_build(p, 4, sa, sb, 4);
  CHECK(m == NULL, "self-crossing bow-tie was not rejected");
  cdt_free(m);

  /* bow-tie whose crossing point is also an input vertex (4): the split-at-
     vertex recovery must not let it slip through -- vertex 4 ends up with four
     constraint edges, not two */
  cdt_pt pc[] = {{0, 0}, {100, 100}, {100, 0}, {0, 100}, {50, 50}};
  cdt_mesh *mc = cdt_build(pc, 5, sa, sb, 4);
  CHECK(mc == NULL, "bow-tie crossing at a vertex was not rejected");
  cdt_free(mc);

  /* duplicate coordinates are degenerate */
  cdt_pt pd[] = {{0, 0}, {100, 0}, {0, 100}, {0, 0}};
  int da[] = {0, 1, 2}, db[] = {1, 2, 0};
  cdt_mesh *md = cdt_build(pd, 4, da, db, 3);
  CHECK(md == NULL, "duplicate input point was not rejected");
  cdt_free(md);
}

int main(void)
{
  test_predicates();
  for (unsigned s = 1; s <= 20; s++)
    test_delaunay_random(60, s);
  test_delaunay_random(800, 123);

  {
    cdt_pt p[] = {{0, 0}, {100, 0}, {100, 100}, {0, 100}};
    int loops[][2] = {{0, 4}};
    test_polygon("square", p, 4, loops, 1, loop_area2(p, (int[]){0, 1, 2, 3}, 4));
  }
  {
    cdt_pt p[] = {{0, 0}, {100, 0}, {100, 100}, {0, 100}, {20, 20}, {20, 80}, {80, 80}, {80, 20}};
    int loops[][2] = {{0, 4}, {4, 4}};
    long long a = loop_area2(p, (int[]){0, 1, 2, 3}, 4) - loop_area2(p, (int[]){4, 5, 6, 7}, 4);
    test_polygon("square+hole", p, 8, loops, 2, a);
  }
  {
    cdt_pt p[] = {{0, 0}, {120, 0}, {120, 40}, {40, 40}, {40, 120}, {0, 120}};
    int loops[][2] = {{0, 6}};
    test_polygon("L-shape", p, 6, loops, 1, loop_area2(p, (int[]){0, 1, 2, 3, 4, 5}, 6));
  }

  for (unsigned s = 1; s <= 40; s++)
    test_fuzz(12, s);
  for (unsigned s = 1; s <= 40; s++)
    test_fuzz(40, s);
  for (unsigned s = 1; s <= 10; s++)
    test_fuzz(200, s);

  test_junction();
  test_selfcross();

  if (fails) {
    printf("cdt-test: %d FAILED\n", fails);
    return 1;
  }
  printf("cdt-test: all checks passed\n");
  return 0;
}
