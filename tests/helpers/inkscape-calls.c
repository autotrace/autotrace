/* SPDX-FileCopyrightText: 2026 AutoTrace contributors
 *
 * SPDX-License-Identifier: CC0-1.0
 */

/* Use libautotrace the way Inkscape's Trace Bitmap dialog does
   (src/trace/autotrace/inkscape-autotrace.cpp in Inkscape), so that a
   change that breaks Inkscape's build or behaviour fails "make check"
   (#342).  It relies on what Inkscape relies on, through the public API that
   survives the #574 opaque-struct flip (the options, bitmap and result
   structs are now opaque, so a client reaches them only through accessors):
   - at_fitting_opts_new() before autotrace_init(), and a white
     background_color set with at_fitting_opts_set_background_color();
   - a bitmap built from the client's own pixels with
     at_bitmap_new_from_data() (the old stack at_bitmap no longer compiles
     against the opaque struct);
   - at_splines_new_full() with progress and cancel callbacks and no
     message callback;
   - walking the result with the at_splines_* read-back accessors
     (output_count, output_color, output_is_open, spline_count,
     spline_degree, spline_point), reading the size with
     at_splines_get_size() and the centerline flag with
     at_splines_is_centerline(), and comparing colours with at_color_equal();
   - the options Inkscape sets, through their setters: color_count,
     centerline, preserve_width, filter_iterations and error_threshold.

   Each case traces a bitmap made in memory and checks the result as
   Inkscape would use it.  Usage: inkscape-calls   Exits 0 if every case
   passes.  */

#include <stdio.h>
#include <string.h>

#include "autotrace.h"

typedef struct {
  gfloat last;
  int backwards;
} progress_state;

static void progress(gfloat frac, gpointer data)
{
  progress_state *state = data;

  if (frac < state->last)
    state->backwards++;
  state->last = frac;
}

static gboolean keep_going(gpointer data)
{
  return FALSE;
}

static gboolean cancel_now(gpointer data)
{
  return TRUE;
}

/* Walk SPLINES as Inkscape turns them into paths: return the number of
   paths, counting a new one whenever the colour changes, or -1 if a
   segment isn't a line or a cubic.  Count the segments in SEGMENTS, and in
   STROKES the outlines Inkscape draws as strokes rather than fills.  */
static int walk(at_splines_type *splines, int *segments, int *strokes)
{
  at_color last_color = {0, 0, 0};
  int paths = 0;
  unsigned int height = 0;
  unsigned outline, outlines;

  *segments = *strokes = 0;
  at_splines_get_size(splines, NULL, &height);
  if (height == 0)
    return -1;
  outlines = at_splines_output_count(splines);
  for (outline = 0; outline < outlines; outline++) {
    at_color color = at_splines_output_color(splines, outline);
    unsigned spline, splines_in_outline;

    if (outline == 0 || !at_color_equal(&color, &last_color))
      paths++;
    /* Inkscape strokes these and fills the others.  */
    if (at_splines_is_centerline(splines) || at_splines_output_is_open(splines, outline))
      (*strokes)++;
    if (at_splines_spline_point(splines, outline, 0, 0).x < 0)
      return -1;
    splines_in_outline = at_splines_spline_count(splines, outline);
    for (spline = 0; spline < splines_in_outline; spline++) {
      at_polynomial_degree degree = at_splines_spline_degree(splines, outline, spline);

      if (degree != AT_LINEARTYPE && degree != AT_CUBICTYPE)
        return -1;
      /* Inkscape reads these for its lineTo() and curveTo().  */
      (void)at_splines_spline_point(splines, outline, spline, 1);
      (void)at_splines_spline_point(splines, outline, spline, 2);
      (void)at_splines_spline_point(splines, outline, spline, 3);
      (*segments)++;
      last_color = color;
    }
  }
  return paths;
}

static int failures;

/* Trace an RGB bitmap of SIZE x SIZE pixels, white with a black square in
   the middle unless BLANK, with OPTS.  EXPECT_PATHS is the least number
   of paths wanted (0: none).  */
static void run(const char *name, at_fitting_opts_type *opts, int size, gboolean blank,
                int expect_paths, gboolean cancel)
{
  unsigned char *pixels = g_malloc((gsize)size * size * 3);
  at_bitmap *bitmap;
  at_splines_type *splines;
  progress_state state = {-1, 0};
  int paths = 0, segments = 0, strokes = 0, y;

  memset(pixels, 255, (gsize)size * size * 3);
  if (!blank)
    for (y = size / 4; y < 3 * size / 4; y++)
      memset(pixels + ((gsize)y * size + size / 4) * 3, 0, (gsize)(size / 2) * 3);

  /* The public way to build a bitmap from a client's own pixels: it copies
     them, so the source buffer can be freed at once (#574).  */
  bitmap = at_bitmap_new_from_data(size, size, 3, pixels);
  g_free(pixels);

  splines = at_splines_new_full(bitmap, opts, NULL, NULL, progress, &state,
                                cancel ? cancel_now : keep_going, NULL);
  if (cancel) {
    if (splines != NULL) {
      printf("%s: splines returned after a cancel  <- wrong\n", name);
      failures++;
      at_splines_free(splines);
    } else
      printf("%s: NULL, as documented\n", name);
    at_bitmap_free(bitmap);
    return;
  }
  if (splines == NULL) {
    printf("%s: NULL  <- wrong\n", name);
    failures++;
    at_bitmap_free(bitmap);
    return;
  }
  paths = walk(splines, &segments, &strokes);
  printf("%s: %d paths, %d segments, %d strokes, progress ended at %.3f, %d steps backwards\n",
         name, paths, segments, strokes, state.last, state.backwards);
  /* A centerline trace is all strokes, an outline trace none.  */
  if ((at_fitting_opts_get_centerline(opts) &&
       strokes != (int)at_splines_output_count(splines)) ||
      (!at_fitting_opts_get_centerline(opts) && strokes != 0)) {
    printf("%s: stroke count wrong\n", name);
    failures++;
  }
  if (paths < 0 || paths < expect_paths || (expect_paths == 0 && segments != 0) ||
      state.backwards != 0 || state.last != 1.0f) {
    printf("%s:  <- wrong\n", name);
    failures++;
  }
  at_splines_free(splines);
  at_bitmap_free(bitmap);
}

int main(void)
{
  at_fitting_opts_type *opts;
  at_color white = {255, 255, 255};

  /* Inkscape's order: the options first, then autotrace_init().  */
  opts = at_fitting_opts_new();
  at_fitting_opts_set_background_color(opts, &white);
  autotrace_init();

  run("outline", opts, 40, FALSE, 1, FALSE);

  at_fitting_opts_set_filter_iterations(opts, 2);
  at_fitting_opts_set_error_threshold(opts, 1.5f);
  run("filter_iterations, error_threshold", opts, 40, FALSE, 1, FALSE);

  at_fitting_opts_set_color_count(opts, 8);
  run("color_count", opts, 40, FALSE, 1, FALSE);
  /* Only the background colour: an empty trace, not a crash (#404).  */
  run("color_count, blank image", opts, 40, TRUE, 0, FALSE);
  at_fitting_opts_set_color_count(opts, 0);

  at_fitting_opts_set_centerline(opts, TRUE);
  run("centerline", opts, 40, FALSE, 1, FALSE);
  at_fitting_opts_set_preserve_width(opts, TRUE);
  run("centerline, preserve_width", opts, 40, FALSE, 1, FALSE);
  at_fitting_opts_set_centerline(opts, FALSE);
  at_fitting_opts_set_preserve_width(opts, FALSE);

  run("cancel", opts, 40, FALSE, 0, TRUE);

  at_fitting_opts_free(opts);
  return failures ? 1 : 0;
}
