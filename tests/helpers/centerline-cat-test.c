/*
 * SPDX-FileCopyrightText: © 2026 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* Unit test for the CAT centerline pipeline (src/centerline-cat.c), run by
   "make check" via tests/other-centerline-cat/run.  It drives the real
   find_centerline_pixels_cat() on a rendered bitmap -- the only faithful way to
   reach the triangulation that the junction-fan merge acts on, since that fan
   depends on the pixel outline find_outline_pixels() produces, not on a
   hand-built polygon.

   The shape is a thick star ring: a 16-point star with a smaller 16-point star
   punched out as a hole.  The hub of each star lobe triangulates into a fan of
   three-chord junction triangles, and around the hole those fans form a cycle.
   Collapsing such a cyclic fan to one node would place that node near the hole
   centre and run its spokes out into the hole -- centerlines through the
   background, outside the shape.  The merge must therefore leave a cyclic fan
   uncollapsed, keeping the axis in the ring material.  This checks that no axis
   point falls inside the hole.  Exits non-zero on failure.  Everything is
   generated here.

   After the pixel-level cases it runs the whole at_splines_new() trace on a
   horizontal bar (issue #614), reading the result through the public
   at_splines_* accessors, to guard two end-to-end behaviours: the axis runs
   along the bar's long side rather than its diagonal (the #546 midline fix),
   and with preserve_width the control points carry a non-zero, roughly uniform
   stroke width (CAT + -preserve-width, #612). */

#include <glib.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "autotrace.h"
#include "centerline-cat.h"
#include "exception.h"
#include "pxl-outline.h"
/* A white-box test of the internal CAT centerline code: it fills input bitmaps
   by member (bitmap->bitmap), so it needs the layout from the private header
   (the public structs are opaque, issue #574). */
#include "autotrace-private.h"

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

/* centre and the two stars' radii */
#define CX 1000.0
#define CY 1000.0
#define DIM 2048

/* is (px, py) inside the closed polygon VS[0..n-1]? (even-odd ray cast) */
static gboolean in_poly(double px, double py, const double vs[][2], int n)
{
  gboolean in = FALSE;
  for (int i = 0, j = n - 1; i < n; j = i++) {
    double xi = vs[i][0], yi = vs[i][1], xj = vs[j][0], yj = vs[j][1];
    if (((yi > py) != (yj > py)) && (px < (xj - xi) * (py - yi) / (yj - yi) + xi))
      in = !in;
  }
  return in;
}

int main(void)
{
  double outer[16][2], inner[16][2];
  for (int i = 0; i < 16; i++) {
    double th = G_PI * i / 8.0, R = (i % 2 == 0) ? 1000.0 : 800.0;
    outer[i][0] = CX + R * cos(th);
    outer[i][1] = CY + R * sin(th);
    double thh = G_PI / 8.0 + G_PI * i / 8.0, r = (i % 2 == 0) ? 450.0 : 300.0;
    inner[i][0] = CX + r * cos(thh);
    inner[i][1] = CY + r * sin(thh);
  }

  /* render: black where inside the outer star but not inside the hole star */
  at_bitmap *bitmap = at_bitmap_new(DIM, DIM, 3);
  memset(bitmap->bitmap, 0xff, (gsize)DIM * DIM * 3); /* white background */
  for (int row = 0; row < DIM; row++)
    for (int col = 0; col < DIM; col++)
      if (in_poly(col, row, outer, 16) && !in_poly(col, row, inner, 16)) {
        unsigned char *p = bitmap->bitmap + ((gsize)row * DIM + col) * 3;
        p[0] = p[1] = p[2] = 0; /* black foreground */
      }

  at_color white = {255, 255, 255};
  at_exception_type exc = at_exception_new(NULL, NULL);
  pixel_outline_list_type axis =
      find_centerline_pixels_cat(bitmap, &white, NULL, NULL, NULL, NULL, &exc);

  CHECK(axis.data != NULL, "star-ring: CAT returned no outline list");
  if (axis.data != NULL) {
    unsigned n = O_LIST_LENGTH(axis);
    CHECK(n > 0, "star-ring: no axis branches");
    int in_hole = 0;
    for (unsigned i = 0; i < n; i++) {
      pixel_outline_type o = O_LIST_OUTLINE(axis, i);
      for (unsigned j = 0; j < O_LENGTH(o); j++) {
        at_coord c = O_COORDINATE(o, j);
        /* the hole is the inner star (max radius 450); a point well within it,
           say inside radius 250 of the centre, is squarely in the hole */
        if (hypot((double)c.x - CX, (double)c.y - CY) < 250.0)
          in_hole++;
      }
    }
    CHECK(in_hole == 0, "star-ring: %d axis point(s) scattered into the hole", in_hole);
    free_pixel_outline_list(&axis);
  }
  at_bitmap_free(bitmap);

  /* A short capsule (a near-disk): black where the distance to a 10-pixel core
     segment is at most 100.  Its medial axis is that short core, a single branch
     whose far ends are blunt tips.  The hub triangulates into a junction fan;
     collapsing it before pruning would turn that surviving trunk into spurs off
     one node that pruning then erases, leaving no centerline at all.  The axis
     must stay non-empty -- the merge must never drop a whole component. */
  at_bitmap *cap = at_bitmap_new(250, 250, 3);
  memset(cap->bitmap, 0xff, (gsize)250 * 250 * 3);
  for (int row = 0; row < 250; row++)
    for (int col = 0; col < 250; col++) {
      double dx = fabs(col - 125.0) - 5.0;
      if (dx < 0.0)
        dx = 0.0;
      if (dx * dx + (row - 125.0) * (row - 125.0) <= 10000.0) {
        unsigned char *p = cap->bitmap + ((gsize)row * 250 + col) * 3;
        p[0] = p[1] = p[2] = 0;
      }
    }
  at_exception_type exc2 = at_exception_new(NULL, NULL);
  pixel_outline_list_type caxis =
      find_centerline_pixels_cat(cap, &white, NULL, NULL, NULL, NULL, &exc2);
  CHECK(caxis.data != NULL, "capsule: CAT returned no outline list");
  if (caxis.data != NULL) {
    unsigned pts = 0;
    for (unsigned i = 0; i < O_LIST_LENGTH(caxis); i++)
      pts += O_LENGTH(O_LIST_OUTLINE(caxis, i));
    CHECK(pts > 0, "capsule: the centerline was erased (no axis points)");
    free_pixel_outline_list(&caxis);
  }
  at_bitmap_free(cap);

  /* A ten-sided star-ish polygon whose hub keeps, after pruning, a long branch
     that ends at a tip deep inside the junction fan (near (53, 92)).  That tip
     is reached through the fan, not across its boundary, so it does not count as
     an arm; contracting the fan would reroute the branch into self-loops and
     delete it.  The merge must leave such a fan alone -- the axis must still
     reach the tip.  Without the fix the nearest axis point is ~29 px away. */
  static const double poly[10][2] = {{100, 180}, {50, 165}, {25, 120}, {45, 80},   {85, 80},
                                     {100, 35},  {115, 75}, {180, 75}, {130, 110}, {145, 170}};
  at_bitmap *pg = at_bitmap_new(200, 200, 3);
  memset(pg->bitmap, 0xff, (gsize)200 * 200 * 3);
  for (int row = 0; row < 200; row++)
    for (int col = 0; col < 200; col++)
      if (in_poly(col, row, poly, 10)) {
        unsigned char *p = pg->bitmap + ((gsize)row * 200 + col) * 3;
        p[0] = p[1] = p[2] = 0;
      }
  at_exception_type exc3 = at_exception_new(NULL, NULL);
  pixel_outline_list_type paxis =
      find_centerline_pixels_cat(pg, &white, NULL, NULL, NULL, NULL, &exc3);
  CHECK(paxis.data != NULL, "polygon: CAT returned no outline list");
  if (paxis.data != NULL) {
    double best = 1e9;
    for (unsigned i = 0; i < O_LIST_LENGTH(paxis); i++) {
      pixel_outline_type o = O_LIST_OUTLINE(paxis, i);
      for (unsigned j = 0; j < O_LENGTH(o); j++) {
        at_coord c = O_COORDINATE(o, j);
        double d = hypot((double)c.x - 53.0, (double)c.y - 92.0);
        if (d < best)
          best = d;
      }
    }
    CHECK(best < 10.0,
          "polygon: branch to the in-fan tip was dropped (nearest axis point %.1f px away)", best);
    free_pixel_outline_list(&paxis);
  }
  at_bitmap_free(pg);

  /* End-to-end trace checks (issue #614): the cases above drive only
     find_centerline_pixels_cat(); these run the whole at_splines_new() trace
     with centerline_method = CAT and read the result through the public
     accessors, to guard two behaviours the pixel-level checks can't see.

     A horizontal bar: content x in [20, 200), y in [22, 38) -- 180 px long,
     16 px tall.  Its CAT centerline must run along the long axis (the #546
     midline fix); a regression to the elongated-rectangle diagonal would make
     the axis span the full 16 px height instead of staying near y = 30. */
#define BAR_W 220
#define BAR_H 60
  autotrace_init();
  at_bitmap *bar = at_bitmap_new(BAR_W, BAR_H, 3);
  memset(bar->bitmap, 0xff, (gsize)BAR_W * BAR_H * 3);
  for (int row = 22; row < 38; row++)
    for (int col = 20; col < 200; col++) {
      unsigned char *p = bar->bitmap + ((gsize)row * BAR_W + col) * 3;
      p[0] = p[1] = p[2] = 0;
    }

  at_fitting_opts_type *fo = at_fitting_opts_new();
  at_fitting_opts_set_background_color(fo, &white);
  at_fitting_opts_set_color_count(fo, 2);
  at_fitting_opts_set_centerline(fo, TRUE);
  at_fitting_opts_set_centerline_method(fo, AT_CENTERLINE_CAT);

  at_bitmap *bar1 = at_bitmap_copy(bar); /* at_splines_new modifies the bitmap */
  at_splines_type *sp = at_splines_new(bar1, fo, NULL, NULL);
  CHECK(sp != NULL, "bar: CAT trace returned NULL");
  if (sp != NULL) {
    unsigned no = at_splines_output_count(sp);
    CHECK(no > 0, "bar: CAT trace produced no outline");
    double xmin = 1e9, xmax = -1e9, ymin = 1e9, ymax = -1e9;
    for (unsigned i = 0; i < no; i++)
      for (unsigned j = 0; j < at_splines_spline_count(sp, i); j++)
        for (unsigned k = 0; k < 4; k++) {
          at_real_coord c = at_splines_spline_point(sp, i, j, k);
          if (c.x < xmin)
            xmin = c.x;
          if (c.x > xmax)
            xmax = c.x;
          if (c.y < ymin)
            ymin = c.y;
          if (c.y > ymax)
            ymax = c.y;
        }
    /* Runs the length of the bar, hugging the midline: wide in x, thin in y.
       The diagonal regression would make the y-extent ~ the 16 px height. */
    CHECK(xmax - xmin > 100.0, "bar: axis too short in x (%.1f), not along the long side",
          xmax - xmin);
    CHECK(ymax - ymin < 8.0, "bar: axis spans %.1f px in y -- diagonal, not the midline (#546)",
          ymax - ymin);
    at_splines_free(sp);
  }
  at_bitmap_free(bar1);

  /* The same bar with preserve_width: the control points must carry a non-zero,
     roughly uniform stroke width (#612 -- CAT reuses the distance-map width the
     fitter samples).  A width of zero would mean none was carried. */
  at_fitting_opts_set_preserve_width(fo, TRUE);
  at_bitmap *bar2 = at_bitmap_copy(bar);
  at_splines_type *spw = at_splines_new(bar2, fo, NULL, NULL);
  CHECK(spw != NULL, "bar+preserve-width: CAT trace returned NULL");
  if (spw != NULL) {
    double wmin = 1e9, wmax = -1e9;
    int wn = 0;
    for (unsigned i = 0; i < at_splines_output_count(spw); i++)
      for (unsigned j = 0; j < at_splines_spline_count(spw, i); j++)
        for (unsigned k = 0; k < 4; k++) {
          float z = at_splines_spline_point(spw, i, j, k).z;
          if (z != 0.0f) {
            if (z < wmin)
              wmin = z;
            if (z > wmax)
              wmax = z;
            wn++;
          }
        }
    CHECK(wn > 0, "bar+preserve-width: no stroke width carried on any control point (#612)");
    /* A uniform 16 px bar: the width must not vary wildly along it. */
    if (wn > 0)
      CHECK(wmax - wmin < 0.25 * wmax,
            "bar+preserve-width: width varies on a uniform bar (min %.1f, max %.1f)", wmin, wmax);
    at_splines_free(spw);
  }
  at_bitmap_free(bar2);
  at_fitting_opts_free(fo);
  at_bitmap_free(bar);
#undef BAR_W
#undef BAR_H

  if (fails) {
    printf("centerline-cat-test: %d FAILED\n", fails);
    return 1;
  }
  printf("centerline-cat-test: all checks passed\n");
  return 0;
}
