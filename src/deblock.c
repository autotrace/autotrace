/*
 * SPDX-FileCopyrightText: © 2026 AutoTrace contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* deblock.c: smooth away the 8x8 block-edge artefacts of a block-coded image
   (issue #437).  See deblock.h for the interface.  Ported from VectorCraft's
   crates/trace/src/deblock.rs (MIT OR Apache-2.0), storytold/vectorcraft at
   commit 0aea8fe. */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "deblock.h"
#include "input.h" /* AT_BITMAP_* accessors */
#include "autotrace-private.h"

#include <glib.h>
#include <math.h>

/* The block size of a JPEG. */
#define BLOCK 8
/* Steps between neighbouring pixels of this many levels or more are edges:
   left out when the grid is measured, and never smoothed. */
#define EDGE 16.0
/* The mean step at the block edges must be this many times the mean step at
   the other positions for the image to count as block-coded. */
#define PEAK 1.5
/* The smallest limit on the block-edge steps that are smoothed (levels). */
#define LEAST 2.5
/* Fixed-point scale of the working copy: sixteenths of a level. */
#define SCALE 16
/* Positions counted when the grid is measured: two blocks, so a 16 px
   pattern (whose edges fall on every other block edge only) is not taken for
   blocks. */
#define SPAN (2 * BLOCK)

/* How the block edges are smoothed. */
typedef struct {
  /* The largest block-edge step that is smoothed, as a multiple of the extra
     step the block edges show on average (clamped to [LEAST, EDGE]). */
  double reach;
  /* A block edge with a step of this many levels or more between neighbours
     in the pixels around it is left alone. */
  double guard;
  /* How far one line's step may differ from its stretch's mean and still be
     smoothed, as a share of the limit; the rest of its own step is kept. */
  double row_share;
} strength;

static strength strength_for(deblock_mode mode)
{
  switch (mode) {
  case DEBLOCK_BLACK_AND_WHITE: {
    strength s = {2.0, 8.0, 0.5};
    return s;
  }
  case DEBLOCK_FEW_COLORS: {
    strength s = {8.0, 13.0, 0.5};
    return s;
  }
  default: {
    strength s = {4.0, EDGE, 0.0};
    return s;
  }
  }
}

/* Where the block edges are and how large their steps are. */
typedef struct {
  unsigned across; /* an edge lies between columns x-1 and x when x % 8 == across */
  unsigned down;   /* an edge lies between rows y-1 and y when y % 8 == down */
  double
      extra; /* the extra step the block edges show on average, the smaller of the two directions */
} grid_type;

/* The grey intensity (0..255) of the pixel at (ROW, COL), the same luminance
   weighting as binarize.c and at_color_luminance(). */
static double pixel_grey(const at_bitmap *bitmap, unsigned row, unsigned col)
{
  const unsigned char *p = AT_BITMAP_PIXEL(bitmap, row, col);

  if (AT_BITMAP_PLANES(bitmap) == 1)
    return p[0];
  return p[0] * 0.30 + p[1] * 0.59 + p[2] * 0.11;
}

/* For one direction, from the mean step at each of SPAN positions: the
   position (of BLOCK) where it peaks at both block edges of the span, the
   extra step those show over the others, and whether the others show no step
   at all.  Returns FALSE when no position stands out. */
static gboolean peak(const double sum[SPAN], const guint64 count[SPAN], unsigned *at_out,
                     double *extra_out, gboolean *flat_out)
{
  double mean[SPAN];
  unsigned i, at = 0;
  double best = -1.0, first, second, rest = 0.0;
  gboolean flat = TRUE;

  for (i = 0; i < SPAN; i++) {
    if (count[i] == 0)
      return FALSE;
    mean[i] = sum[i] / (double)count[i];
  }

  /* The position (of BLOCK) whose two block edges, at `a` and `a + BLOCK`,
     have the larger smaller step.  On a tie the later position wins, as
     VectorCraft's max_by does. */
  for (i = 0; i < BLOCK; i++) {
    double m = MIN(mean[i], mean[i + BLOCK]);
    if (m >= best) {
      best = m;
      at = i;
    }
  }

  first = mean[at];
  second = mean[at + BLOCK];
  for (i = 0; i < SPAN; i++)
    if (i != at && i != at + BLOCK) {
      rest += mean[i];
      if (mean[i] != 0.0)
        flat = FALSE;
    }
  rest /= (double)(SPAN - 2);

  if (MIN(first, second) > PEAK * rest) {
    *at_out = at;
    *extra_out = (first + second) / 2.0 - rest;
    *flat_out = flat;
    return TRUE;
  }
  return FALSE;
}

/* The block grid of BITMAP, if it has one.  Returns FALSE both when there is
   no grid and when CANCEL is requested during the scan; either way the caller
   leaves the bitmap untouched. */
static gboolean find_grid(const at_bitmap *bitmap, grid_type *g, cancel_hook *cancel)
{
  unsigned w = AT_BITMAP_WIDTH(bitmap), h = AT_BITMAP_HEIGHT(bitmap);
  double as_sum[SPAN] = {0}, dn_sum[SPAN] = {0};
  guint64 as_cnt[SPAN] = {0}, dn_cnt[SPAN] = {0};
  unsigned x, y, across, down;
  double extra_across, extra_down;
  gboolean flat_across, flat_down;

  if (w < 2 * SPAN || h < 2 * SPAN)
    return FALSE;

  for (y = 0; y < h; y++) {
    for (x = 0; x < w; x++) {
      double here = pixel_grey(bitmap, y, x);
      if (x > 0) {
        double step = fabs(here - pixel_grey(bitmap, y, x - 1));
        if (step < EDGE) {
          as_sum[x % SPAN] += step;
          as_cnt[x % SPAN]++;
        }
      }
      if (y > 0) {
        double step = fabs(here - pixel_grey(bitmap, y - 1, x));
        if (step < EDGE) {
          dn_sum[y % SPAN] += step;
          dn_cnt[y % SPAN]++;
        }
      }
    }
    /* A full-image scan: let a client cancel it part way through. */
    if (cancel_after_steps(cancel, w))
      return FALSE;
  }

  if (!peak(as_sum, as_cnt, &across, &extra_across, &flat_across))
    return FALSE;
  if (!peak(dn_sum, dn_cnt, &down, &extra_down, &flat_down))
    return FALSE;
  /* Blocks each one flat colour, with no step inside them, are cells of a
     picture enlarged eight times, which stay as they are. */
  if (flat_across && flat_down)
    return FALSE;

  g->across = across;
  g->down = down;
  g->extra = MIN(extra_across, extra_down);
  return TRUE;
}

/* The first block edge (of positions `at`, `at + BLOCK`, ...) with BLOCK/2
   pixels before it. */
static unsigned first_edge(unsigned at)
{
  return at >= BLOCK / 2 ? at : at + BLOCK;
}

/* Read v[idx] in levels, or 0 when idx is out of range (as the Rust port's
   checked access does). */
static double at_v(const gint16 *v, gsize n, gsize idx)
{
  return idx < n ? (double)v[idx] / SCALE : 0.0;
}

/* Add SHIFT (in SCALE units) to v[idx] with saturation, when idx is valid. */
static void sat_add(gint16 *v, gsize n, gsize idx, int shift)
{
  int val;
  if (idx >= n)
    return;
  val = (int)v[idx] + shift;
  if (val > G_MAXINT16)
    val = G_MAXINT16;
  else if (val < G_MININT16)
    val = G_MININT16;
  v[idx] = (gint16)val;
}

/* Smooth one stretch of a block edge in V (values in SCALE-ths of a level,
   NCH channels per pixel): LINES lines (1..BLOCK) that cross the edge, the
   pixel at position i (0..BLOCK-1; the edge lies between BLOCK/2-1 and
   BLOCK/2) of line l at v[START + l*LINE_STRIDE + i*PIXEL_STRIDE + k] on
   channel k.  The stretch's step on each channel is the mean over its lines
   of the jump across the edge less the slope on either side.  When that is
   under LIMIT on every channel, with no step of STRENGTH.guard or more
   between neighbours in the window, the step is spread over the eight pixels
   of each line so the middle of a block hardly moves. */
static void smooth_edge(gint16 *v, gsize n, unsigned nch, unsigned lines, gsize start,
                        gssize line_stride, gssize pixel_stride, double limit, strength s)
{
  double steps[BLOCK][3] = {{0}};
  double mean[3] = {0};
  double inner = 0.0, own;
  unsigned l, i, k;

  if (lines == 0 || lines > BLOCK)
    return;

  for (l = 0; l < lines; l++) {
    for (k = 0; k < nch; k++) {
      double p[BLOCK];
      gsize base = start + (gsize)((gssize)l * line_stride) + k;
      for (i = 0; i < BLOCK; i++)
        p[i] = at_v(v, n, base + (gsize)((gssize)i * pixel_stride));
      steps[l][k] = (p[4] - p[3]) - ((p[3] - p[2]) + (p[5] - p[4])) / 2.0;
      for (i = 0; i < BLOCK - 1; i++)
        if (i != 3) {
          double d = fabs(p[i + 1] - p[i]);
          if (d > inner)
            inner = d;
        }
      /* From this line to the next: a line along the edge is an edge too. */
      if (l + 1 < lines) {
        gsize nextbase = start + (gsize)((gssize)(l + 1) * line_stride) + k;
        for (i = 0; i < BLOCK; i++) {
          double d = fabs(at_v(v, n, nextbase + (gsize)((gssize)i * pixel_stride)) - p[i]);
          if (d > inner)
            inner = d;
        }
      }
    }
  }

  for (k = 0; k < nch; k++) {
    double sum = 0.0;
    for (l = 0; l < lines; l++)
      sum += steps[l][k];
    mean[k] = sum / (double)lines;
    if (fabs(mean[k]) >= limit)
      return;
  }
  if (inner >= s.guard)
    return;

  own = limit * s.row_share;
  for (l = 0; l < lines; l++) {
    for (k = 0; k < nch; k++) {
      double d = steps[l][k] - mean[k];
      double step;
      gsize base;
      if (d < -own)
        d = -own;
      else if (d > own)
        d = own;
      step = mean[k] + d;
      base = start + (gsize)((gssize)l * line_stride) + k;
      for (i = 0; i < BLOCK / 2; i++) {
        int shift = (int)lround(step * (3.5 - (double)i) / (double)BLOCK * SCALE);
        sat_add(v, n, base + (gsize)((gssize)(3 - (int)i) * pixel_stride), shift);
        sat_add(v, n, base + (gsize)((gssize)(4 + (int)i) * pixel_stride), -shift);
      }
    }
  }
}

void deblock_bitmap(at_bitmap *bitmap, deblock_mode mode, cancel_hook *cancel)
{
  unsigned w = AT_BITMAP_WIDTH(bitmap), h = AT_BITMAP_HEIGHT(bitmap);
  unsigned nch = AT_BITMAP_PLANES(bitmap);
  grid_type g;
  strength s;
  double limit;
  gsize nvals, idx;
  gint16 *v;
  unsigned e, start_line;
  gssize row = (gssize)w * nch; /* index step between consecutive rows */
  const unsigned char *bits;
  unsigned char *obits;
  gboolean cancelled = FALSE;

  /* Only the grey and RGB layouts the tracer handles. */
  if ((nch != 1 && nch != 3) || w == 0 || h == 0)
    return;
  if (cancel_requested(cancel))
    return;
  if (!find_grid(bitmap, &g, cancel))
    return; /* no block grid, or cancelled: leave the image untouched */

  s = strength_for(mode);
  limit = s.reach * g.extra;
  if (limit < LEAST)
    limit = LEAST;
  else if (limit > EDGE)
    limit = EDGE;

  nvals = (gsize)w * h * nch;
  v = g_try_malloc_n(nvals, sizeof(gint16));
  if (v == NULL)
    return; /* too large to deblock here: leave the image untouched */
  bits = AT_BITMAP_BITS(bitmap);
  for (idx = 0; idx < nvals; idx++)
    v[idx] = (gint16)((int)bits[idx] * SCALE);

  /* Edges between columns (x % BLOCK == across), in stretches of BLOCK rows
     that start where y % BLOCK == down. */
  for (start_line = 0; start_line < h && !cancelled;) {
    unsigned rows =
        (start_line == 0 && g.down > 0) ? MIN(g.down, h) : MIN((unsigned)BLOCK, h - start_line);
    for (e = first_edge(g.across); e + BLOCK / 2 <= w; e += BLOCK) {
      gsize start = ((gsize)start_line * w + (e - BLOCK / 2)) * nch;
      smooth_edge(v, nvals, nch, rows, start, row, (gssize)nch, limit, s);
    }
    start_line += rows;
    /* Count the pixels of this stretch, not one per row, so cancellation is
       observed on a wide image too. */
    if (cancel_after_steps(cancel, rows * w))
      cancelled = TRUE;
  }

  /* Edges between rows (y % BLOCK == down), in stretches of BLOCK columns
     that start where x % BLOCK == across. */
  for (e = first_edge(g.down); e + BLOCK / 2 <= h && !cancelled; e += BLOCK) {
    unsigned start_col;
    for (start_col = 0; start_col < w;) {
      unsigned cols =
          (start_col == 0 && g.across > 0) ? MIN(g.across, w) : MIN((unsigned)BLOCK, w - start_col);
      gsize start = ((gsize)(e - BLOCK / 2) * w + start_col) * nch;
      smooth_edge(v, nvals, nch, cols, start, (gssize)nch, row, limit, s);
      start_col += cols;
    }
    /* One edge row spans every column with a BLOCK-tall window: count that
       work, not one step per edge row. */
    if (cancel_after_steps(cancel, w * BLOCK))
      cancelled = TRUE;
  }

  if (!cancelled) {
    obits = AT_BITMAP_BITS(bitmap);
    for (idx = 0; idx < nvals; idx++) {
      int c = ((int)v[idx] + SCALE / 2) / SCALE;
      obits[idx] = (unsigned char)(c < 0 ? 0 : c > 255 ? 255 : c);
    }
  }
  g_free(v);
}
