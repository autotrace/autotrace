/*
 * SPDX-FileCopyrightText: © 2026 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* Unit test for the layout-independent C accessors (issue #566), run by
   "make check" via tests/other-accessors/run.  It builds a bitmap with
   at_bitmap_new_from_data(), traces it, and walks the result with the
   at_splines_* accessor functions, checking each value against the AT_SPLINE_*
   macros that read the struct members directly -- so the accessors are proven
   to return exactly what a layout-dependent client would read.  It also checks
   that at_bitmap_new_from_data() copies its input (the source buffer is freed
   before tracing) and that out-of-range indices return zeroed values rather
   than crashing.  It needs no input files. */

#include "autotrace.h"
#include "output.h"

#include <glib.h>
#include <string.h>

int main(void)
{
  int rc = 0;

  autotrace_init();

  /* A black square on a white ground: a handful of outlines and splines. */
  unsigned int W = 60, H = 60;
  unsigned char *px = g_malloc((gsize)W * H * 3);
  memset(px, 0xff, (gsize)W * H * 3);
  for (int y = 10; y < 50; y++)
    for (int x = 10; x < 50; x++) {
      unsigned char *p = px + (((gsize)y * W) + x) * 3;
      p[0] = p[1] = p[2] = 0;
    }

  at_bitmap *bm = at_bitmap_new_from_data(W, H, 3, px);
  memset(px, 0x7f, (gsize)W * H * 3); /* scribble on the source: must be copied */
  g_free(px);
  if (bm == NULL) {
    g_printerr("at_bitmap_new_from_data returned NULL\n");
    return 1;
  }
  if (at_bitmap_get_width(bm) != W || at_bitmap_get_height(bm) != H ||
      at_bitmap_get_planes(bm) != 3) {
    g_printerr("bitmap dimensions wrong after new_from_data\n");
    return 1;
  }

  /* Degenerate or unsupported inputs must be rejected, not crash.  (A small
     stack buffer, since px has been freed above.) */
  unsigned char probe[3] = {0, 0, 0};
  if (at_bitmap_new_from_data(1, 1, 3, NULL) != NULL ||
      at_bitmap_new_from_data(0, 0, 3, probe) != NULL ||
      at_bitmap_new_from_data(1, 1, 2, probe) != NULL ||
      at_bitmap_new_from_data(1, 1, 4, probe) != NULL ||
      /* Over the 2^24 (16777216) dimension cap: rejected before the size is
         computed, so the tiny probe buffer is never read (issue #558). */
      at_bitmap_new_from_data(16777217, 1, 3, probe) != NULL ||
      at_bitmap_new_from_data(1, 16777217, 3, probe) != NULL) {
    g_printerr("at_bitmap_new_from_data accepted a bad request\n");
    return 1;
  }

  /* at_bitmap_new() must return NULL (not an empty, non-NULL bitmap) for
     oversized dimensions, per its documented contract (issue #558). */
  if (at_bitmap_new(16777217, 1, 1) != NULL || at_bitmap_new(1, 16777217, 1) != NULL) {
    g_printerr("at_bitmap_new accepted an oversized request\n");
    return 1;
  }

  at_fitting_opts_type *opts = at_fitting_opts_new();
  at_splines_type *sp = at_splines_new(bm, opts, NULL, NULL);
  if (sp == NULL) {
    g_printerr("at_splines_new returned NULL\n");
    return 1;
  }

  /* Result-level accessors versus the struct. */
  if (at_splines_output_count(sp) != AT_SPLINE_LIST_ARRAY_LENGTH(sp)) {
    g_printerr("output_count disagrees with the macro\n");
    rc = 1;
  }
  unsigned int gw = 0, gh = 0;
  at_splines_get_size(sp, &gw, &gh);
  if (gw != sp->width || gh != sp->height) {
    g_printerr("get_size disagrees with the struct\n");
    rc = 1;
  }
  if (at_splines_is_centerline(sp) != sp->centerline) {
    g_printerr("is_centerline disagrees with the struct\n");
    rc = 1;
  }
  /* A NULL width/height out-parameter must be tolerated. */
  at_splines_get_size(sp, NULL, NULL);

  if (at_splines_output_count(sp) == 0) {
    g_printerr("the trace produced no outlines\n");
    rc = 1;
  }

  for (unsigned i = 0; i < at_splines_output_count(sp); i++) {
    at_spline_list_type *lst = AT_SPLINE_LIST_ARRAY_ELT(sp, i);
    at_color ac = at_splines_output_color(sp, i), *mc = AT_SPLINE_LIST_COLOR(lst);

    if (at_splines_spline_count(sp, i) != AT_SPLINE_LIST_LENGTH(lst)) {
      g_printerr("spline_count disagrees at outline %u\n", i);
      rc = 1;
    }
    if (ac.r != mc->r || ac.g != mc->g || ac.b != mc->b) {
      g_printerr("output_color disagrees at outline %u\n", i);
      rc = 1;
    }
    if (at_splines_output_is_open(sp, i) != (gboolean)AT_SPLINE_LIST_IS_OPENED(lst)) {
      g_printerr("output_is_open disagrees at outline %u\n", i);
      rc = 1;
    }
    if (at_splines_output_is_clockwise(sp, i) != lst->clockwise) {
      g_printerr("output_is_clockwise disagrees at outline %u\n", i);
      rc = 1;
    }

    for (unsigned j = 0; j < at_splines_spline_count(sp, i); j++) {
      at_spline_type *s = AT_SPLINE_LIST_ELT(lst, j);

      if (at_splines_spline_degree(sp, i, j) != AT_SPLINE_DEGREE(s)) {
        g_printerr("spline_degree disagrees at %u/%u\n", i, j);
        rc = 1;
      }
      for (unsigned k = 0; k < 4; k++) {
        at_real_coord a = at_splines_spline_point(sp, i, j, k);
        if (a.x != s->v[k].x || a.y != s->v[k].y || a.z != s->v[k].z) {
          g_printerr("spline_point disagrees at %u/%u/%u\n", i, j, k);
          rc = 1;
        }
      }
    }
  }

  /* Out-of-range indices return zeroed values, not a crash. */
  at_real_coord oob = at_splines_spline_point(sp, 9999, 9999, 9);
  if (oob.x != 0.0f || oob.y != 0.0f || oob.z != 0.0f || at_splines_spline_count(sp, 9999) != 0 ||
      at_splines_spline_degree(sp, 9999, 0) != 0 || at_splines_output_is_open(sp, 9999) != FALSE) {
    g_printerr("out-of-range access did not return a zeroed value\n");
    rc = 1;
  }

  at_splines_free(sp);
  at_fitting_opts_free(opts);
  at_bitmap_free(bm);
  return rc;
}
