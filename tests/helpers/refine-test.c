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

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* A W x H RGB bitmap of an anti-aliased black disk on white: each pixel's grey
   level is the coverage of the circle, so the outline is curved with soft
   edges -- exactly what refinement is for. */
static at_bitmap *make_disk(int w, int h, double cx, double cy, double rad)
{
  at_bitmap *bm = at_bitmap_new(w, h, 3);
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++) {
      double d = hypot(x + 0.5 - cx, y + 0.5 - cy);
      double cover = rad + 0.5 - d; /* ~1 inside, ~0 outside, AA on the edge */
      if (cover < 0) cover = 0;
      if (cover > 1) cover = 1;
      unsigned char g = (unsigned char)lround(255.0 * (1.0 - cover));
      unsigned char *p = AT_BITMAP_PIXEL(bm, y, x);
      p[0] = p[1] = p[2] = g;
    }
  return bm;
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
  const int W = 80, H = 80;

  at_bitmap *trace_bm = make_disk(W, H, 40, 40, 28);
  at_bitmap *ref_bm = make_disk(W, H, 40, 40, 28);

  at_fitting_opts_type *opts = at_fitting_opts_new();
  at_fitting_opts_set_color_count(opts, 2);
  at_color white = {0xff, 0xff, 0xff};
  at_fitting_opts_set_background_color(opts, &white);

  at_splines_type *sp = at_splines_new(trace_bm, opts, NULL, NULL);

  int before_n = 0, after_n = 0;
  saved_spline *before = snapshot(sp, &before_n);
  if (before_n == 0) {
    fprintf(stderr, "trace produced no splines\n");
    return 1;
  }

  refine_opts ro;
  refine_opts_default(&ro);

  /* 1. iterations == 0 must be an exact no-op. */
  refine_opts zero = ro;
  zero.iterations = 0;
  refine_splines(sp, ref_bm, &zero);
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
  refine_splines(sp, ref_bm, &ro);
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
        fprintf(stderr, "control point %d.%d moved %.3f px, over trust %.3f\n",
                i, c, mv, ro.trust);
        return 1;
      }
    }
  }

  free(before);
  free(after);
  at_fitting_opts_free(opts);
  at_splines_free(sp);
  at_bitmap_free(ref_bm);
  at_bitmap_free(trace_bm);
  printf("refine-test: %d splines, invariants hold\n", before_n);
  return 0;
}
