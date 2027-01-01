/*
 * SPDX-FileCopyrightText: © 2027 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* Unit test for the optional post-fit refinement (src/refine.c, issue #354).
   Built only when the library has cairo, so when it runs, refinement actually
   executes.  It traces a synthetic anti-aliased disk -- a curvy shape the
   refiner has handles to move -- and checks the invariants the feature
   promises, none of which need a loss measurement here:

     - the node count is unchanged (no splits or merges);
     - every spline's degree is unchanged;
     - no control point moves farther than the trust region allows;
     - iterations == 0 is an exact no-op.

   That the refinement actually *improves* traces is shown separately on the
   #341 corpus (see issue #354); this guards the algorithm's contract. */

#include "autotrace.h"
#include "input.h"
#include "refine.h"
/* A white-box test of the internal refinement engine: it walks the spline
   result by member (sp->data[i]...) and uses the AT_BITMAP_PIXEL macro, so it
   needs the layout from the private header (the public structs are opaque,
   issue #574). */
#include "autotrace-private.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* A W x H RGB bitmap of a black disk on white.  With HARD, the edge is a
   crisp boundary that autotrace fits with a few cubic arcs (a clean circle
   outline the refiner has handles to move); without it, the edge is
   anti-aliased by pixel coverage, which is the softer "truth" image the
   refinement moves those handles toward.  A 2-colour trace of an AA disk
   instead dithers into a speck field of line segments with no curves, so the
   trace must come from the hard disk for the refiner to have anything to do. */
static at_bitmap *make_disk(int w, int h, double cx, double cy, double rad, gboolean hard)
{
  at_bitmap *bm = at_bitmap_new(w, h, 3);
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++) {
      double d = hypot(x + 0.5 - cx, y + 0.5 - cy);
      double cover = hard ? (d < rad ? 1.0 : 0.0) : rad + 0.5 - d;
      if (cover < 0)
        cover = 0;
      if (cover > 1)
        cover = 1;
      unsigned char g = (unsigned char)lround(255.0 * (1.0 - cover));
      unsigned char *p = AT_BITMAP_PIXEL(bm, y, x);
      p[0] = p[1] = p[2] = g;
    }
  return bm;
}

/* A W x H image split by a sine boundary into two traced colour regions
   (black over grey), so their shared border is a run of cubics that
   fitted_splines() fits once and reuses reversed in the other outline (#338).
   SHIFT moves and deepens the boundary, to make a differing "truth" image the
   refiner would pull the border toward. */
static at_bitmap *make_two_regions(int w, int h, gboolean shift)
{
  at_bitmap *bm = at_bitmap_new(w, h, 3);
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++) {
      double b = shift ? h / 2.0 + 20.0 * sin(2 * G_PI * x / w + 0.6)
                       : h / 2.0 + 12.0 * sin(2 * G_PI * x / w);
      unsigned char g = y < b ? 0 : 180;
      unsigned char *p = AT_BITMAP_PIXEL(bm, y, x);
      p[0] = p[1] = p[2] = g;
    }
  return bm;
}

/* How many of SP's outlines have a control point at exactly (X,Y). */
static int outlines_at(const at_splines_type *sp, float x, float y)
{
  int count = 0;
  for (unsigned i = 0; i < sp->length; i++) {
    int hit = 0;
    for (unsigned j = 0; j < sp->data[i].length && !hit; j++)
      for (int k = 0; k < 4; k++) {
        at_real_coord v = sp->data[i].data[j].v[k];
        if (v.x == x && v.y == y) {
          hit = 1;
          break;
        }
      }
    count += hit;
  }
  return count;
}

/* Refinement must not split a border shared by two regions: the two outlines
   hold reversed copies of the same curve, and moving one copy and not the
   other would open a gap (#338).  Trace a two-region image, note the control
   points that sit in two outlines at once (the shared border), refine toward a
   different boundary so the refiner is pushed to move them, and check every
   such point is still shared afterwards (i.e. frozen, so the copies stay
   together).  Returns 0 on success. */
static int check_shared_border(void)
{
  const int W = 120, H = 80;
  at_bitmap *trace_bm = make_two_regions(W, H, FALSE);
  at_bitmap *ref_bm = make_two_regions(W, H, TRUE);
  at_fitting_opts_type *opts = at_fitting_opts_new();
  at_fitting_opts_set_color_count(opts, 2);
  at_splines_type *sp = at_splines_new(trace_bm, opts, NULL, NULL);

  float sx[256], sy[256];
  int nshared = 0;
  for (unsigned i = 0; i < sp->length && nshared < 256; i++)
    for (unsigned j = 0; j < sp->data[i].length && nshared < 256; j++)
      if (sp->data[i].data[j].degree == AT_CUBICTYPE)
        for (int k = 0; k < 4; k++) {
          at_real_coord v = sp->data[i].data[j].v[k];
          if (outlines_at(sp, v.x, v.y) < 2)
            continue;
          int dup = 0;
          for (int s = 0; s < nshared; s++)
            if (sx[s] == v.x && sy[s] == v.y)
              dup = 1;
          if (!dup) {
            sx[nshared] = v.x;
            sy[nshared] = v.y;
            nshared++;
          }
        }

  int status = 0;
  if (nshared == 0) {
    fprintf(stderr, "two-region trace produced no shared border to test\n");
    status = 1;
  } else {
    refine_opts ro;
    refine_opts_default(&ro);
    refine_splines(sp, ref_bm, &ro, NULL, NULL, NULL, NULL);
    int split = 0;
    for (int s = 0; s < nshared; s++)
      if (outlines_at(sp, sx[s], sy[s]) < 2)
        split++;
    if (split) {
      fprintf(stderr, "refinement split the shared border: %d of %d points\n", split, nshared);
      status = 1;
    }
  }

  at_fitting_opts_free(opts);
  at_splines_free(sp);
  at_bitmap_free(trace_bm);
  at_bitmap_free(ref_bm);
  return status;
}

/* A cancel hook that fires at once, to check refinement honours it. */
static gboolean cancel_now(gpointer data)
{
  (void)data;
  return TRUE;
}

/* A flat deep copy of every control point and degree, so movement can be
   measured after refinement. */
typedef struct {
  double x[4], y[4];
  int degree;
} saved_spline;

static saved_spline *snapshot(const at_splines_type *sp, int *count)
{
  int n = 0;
  for (unsigned i = 0; i < sp->length; i++)
    n += sp->data[i].length;
  saved_spline *s = malloc((n ? n : 1) * sizeof *s);
  int k = 0;
  for (unsigned i = 0; i < sp->length; i++)
    for (unsigned j = 0; j < sp->data[i].length; j++) {
      const at_spline_type *t = &sp->data[i].data[j];
      for (int c = 0; c < 4; c++) {
        s[k].x[c] = t->v[c].x;
        s[k].y[c] = t->v[c].y;
      }
      s[k].degree = t->degree;
      k++;
    }
  *count = n;
  return s;
}

int main(void)
{
  autotrace_init();
  const int W = 200, H = 200;

  /* Trace the hard-edged disk (a clean cubic circle), but refine it toward the
     anti-aliased disk, so the refiner has curved outlines and a softer target. */
  at_bitmap *trace_bm = make_disk(W, H, 100, 100, 80, TRUE);
  at_bitmap *ref_bm = make_disk(W, H, 100, 100, 80, FALSE);

  at_fitting_opts_type *opts = at_fitting_opts_new();
  at_fitting_opts_set_color_count(opts, 2);
  at_color white = {0xff, 0xff, 0xff};
  at_fitting_opts_set_background_color(opts, &white);

  at_splines_type *sp = at_splines_new(trace_bm, opts, NULL, NULL);

  int before_n = 0, after_n = 0, cubics = 0;
  saved_spline *before = snapshot(sp, &before_n);
  for (int i = 0; i < before_n; i++)
    if (before[i].degree == AT_CUBICTYPE)
      cubics++;
  if (before_n == 0 || cubics == 0) {
    /* Without cubics the refiner has nothing movable and every check below
       passes vacuously; fail loudly instead so the test keeps its teeth. */
    fprintf(stderr, "trace produced no curves to refine (%d splines, %d cubic)\n", before_n,
            cubics);
    return 1;
  }

  refine_opts ro;
  refine_opts_default(&ro);

  /* 1. iterations == 0 must be an exact no-op. */
  refine_opts zero = ro;
  zero.iterations = 0;
  refine_splines(sp, ref_bm, &zero, NULL, NULL, NULL, NULL);
  int n0 = 0;
  saved_spline *after0 = snapshot(sp, &n0);
  for (int i = 0; i < before_n; i++)
    for (int c = 0; c < 4; c++)
      if (after0[i].x[c] != before[i].x[c] || after0[i].y[c] != before[i].y[c]) {
        fprintf(stderr, "iterations=0 moved a control point\n");
        return 1;
      }
  free(after0);

  /* 2. A real refinement run, then check the invariants. */
  if (refine_splines(sp, ref_bm, &ro, NULL, NULL, NULL, NULL)) {
    fprintf(stderr, "refinement reported cancellation with no cancel hook\n");
    return 1;
  }
  saved_spline *after = snapshot(sp, &after_n);

  if (after_n != before_n) {
    fprintf(stderr, "node count changed: %d -> %d\n", before_n, after_n);
    return 1;
  }

  double tol = ro.trust + 1e-2;
  for (int i = 0; i < before_n; i++) {
    if (after[i].degree != before[i].degree) {
      fprintf(stderr, "spline %d degree changed\n", i);
      return 1;
    }
    for (int c = 0; c < 4; c++) {
      double mv = hypot(after[i].x[c] - before[i].x[c], after[i].y[c] - before[i].y[c]);
      if (mv > tol) {
        fprintf(stderr, "control point %d.%d moved %.3f px, over trust %.3f\n", i, c, mv, ro.trust);
        return 1;
      }
    }
  }

  /* 3. A cancel hook that fires immediately must stop the pass and report it
     (return TRUE), without tripping the node-count or trust invariants. */
  if (!refine_splines(sp, ref_bm, &ro, cancel_now, NULL, NULL, NULL)) {
    fprintf(stderr, "refinement ignored an immediate cancel\n");
    return 1;
  }

  free(before);
  free(after);
  at_fitting_opts_free(opts);
  at_splines_free(sp);
  at_bitmap_free(ref_bm);
  at_bitmap_free(trace_bm);

  /* 4. Refinement must keep a border shared by two regions intact. */
  if (check_shared_border())
    return 1;

  printf("refine-test: %d splines, invariants hold\n", before_n);
  return 0;
}
