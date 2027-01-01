/*
 * SPDX-FileCopyrightText: © 2026 AutoTrace contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* binarize.c: Bradley–Roth adaptive thresholding (issue #579).  See
   binarize.h for the interface and the reference. */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "binarize.h"
#include "input.h" /* AT_BITMAP_* accessors */
#include "autotrace-private.h"

#include <glib.h>

/* The grey intensity (0..255) of the pixel at (ROW, COL).  For a 3-plane
   image this is the same luminance weighting as at_color_luminance(), so
   "dark" means the same thing everywhere. */
static unsigned char pixel_grey(const at_bitmap *bitmap, unsigned row, unsigned col)
{
  const unsigned char *p = AT_BITMAP_PIXEL(bitmap, row, col);

  if (AT_BITMAP_PLANES(bitmap) == 1)
    return p[0];
  return (unsigned char)(p[0] * 0.30 + p[1] * 0.59 + p[2] * 0.11 + 0.5);
}

/* Whether the pixel at P (with PLANES planes) is exactly the colour BG.  A
   one-plane pixel is grey, so it can only match a grey background. */
static gboolean pixel_is_colour(const unsigned char *p, unsigned planes, const at_color *bg)
{
  if (planes == 1)
    return bg->r == bg->g && bg->g == bg->b && p[0] == bg->r;
  return p[0] == bg->r && p[1] == bg->g && p[2] == bg->b;
}

void binarize_adaptive(at_bitmap *bitmap, unsigned window, gfloat sensitivity,
                       const at_color *background, cancel_hook *cancel)
{
  unsigned width = AT_BITMAP_WIDTH(bitmap);
  unsigned height = AT_BITMAP_HEIGHT(bitmap);
  unsigned planes = AT_BITMAP_PLANES(bitmap);
  unsigned maxdim = (width > height ? width : height);
  unsigned radius;
  guint64 *sat; /* (height+1) x (width+1) integral image */
  unsigned row, col;
  int half;
  double factor;

  /* Only the grey and RGB layouts the tracer handles; nothing else should
     reach here, but leave an unexpected layout untouched rather than read
     it wrongly. */
  if ((planes != 1 && planes != 3) || width == 0 || height == 0)
    return;

  if (window == 0) /* auto: about 1/8 of the shorter dimension */
    window = (width < height ? width : height) / 8;
  radius = window / 2;
  /* Cap the radius, not the window, at the image size.  A radius of maxdim
     already reaches from any pixel to every other after the bounds clamp
     below, so a window that spans the whole image keeps doing so (a plain
     global mean); capping the window instead would halve such a radius and
     shrink the neighbourhood.  The cap also keeps (int)(col +/- half) from
     overflowing for a huge caller-supplied window, since half <= maxdim and
     the image dimensions fit well inside int. */
  if (radius > maxdim)
    radius = maxdim;
  half = (int)radius;
  /* Half must span at least the neighbours: with half == 0 every "local mean"
     is the pixel itself, so nothing is ever below it and the whole image turns
     white.  A 3x3 minimum keeps a real neighbourhood on tiny images. */
  if (half < 1)
    half = 1;

  /* A pixel is foreground (dark) when grey < mean * (1 - sensitivity/100).
     Clamp the percentage to a sane range so a stray value can't invert the
     test. */
  if (sensitivity < 0.0f)
    sensitivity = 0.0f;
  else if (sensitivity > 100.0f)
    sensitivity = 100.0f;
  factor = (100.0 - sensitivity) / 100.0;

  /* Poll for cancellation before the (potentially large) allocation, so an
     already-cancelled request does no work here. */
  if (cancel_requested(cancel))
    return;

  /* 64-bit sums: a full-size image is up to 16777216*16777216*255 ~= 7.2e16
     (issue #558 lifted the dimension cap to 2^24), well past 32 bits and still
     far inside guint64. */
  sat = g_new0(guint64, (gsize)(width + 1) * (height + 1));

#define SAT(r, c) sat[(gsize)(r) * (width + 1) + (c)]

  for (row = 0; row < height; row++) {
    guint64 rowsum = 0;

    for (col = 0; col < width; col++) {
      rowsum += pixel_grey(bitmap, row, col);
      SAT(row + 1, col + 1) = SAT(row, col + 1) + rowsum;
    }
    if (cancel_after_steps(cancel, width)) {
      g_free(sat);
      return;
    }
  }

  for (row = 0; row < height; row++) {
    for (col = 0; col < width; col++) {
      int x0 = (int)col - half, x1 = (int)col + half;
      int y0 = (int)row - half, y1 = (int)row + half;
      guint64 sum, area;
      unsigned char *p;
      unsigned char v;

      if (x0 < 0)
        x0 = 0;
      if (y0 < 0)
        y0 = 0;
      if (x1 >= (int)width)
        x1 = (int)width - 1;
      if (y1 >= (int)height)
        y1 = (int)height - 1;

      area = (guint64)(x1 - x0 + 1) * (guint64)(y1 - y0 + 1);
      sum = SAT(y1 + 1, x1 + 1) - SAT(y0, x1 + 1) - SAT(y1 + 1, x0) + SAT(y0, x0);

      /* Foreground when grey < mean*factor, cross-multiplied to avoid a
         division.  A zero local sum means the pixel and its whole
         neighbourhood are black (a solid stroke wider than the window): it is
         foreground, which the strict comparison alone would miss (0 < 0 is
         false), hollowing out thick strokes. */
      v = (sum == 0 || (double)pixel_grey(bitmap, row, col) * (double)area < (double)sum * factor)
              ? 0
              : 255;

      p = AT_BITMAP_PIXEL(bitmap, row, col);
      /* Leave an exact background-colour match as it is, so the colour-exact
         exclusion downstream still drops it instead of tracing the whitened
         pixel as a shape. */
      if (background && pixel_is_colour(p, planes, background))
        continue;
      p[0] = v;
      if (planes == 3) {
        p[1] = v;
        p[2] = v;
      }
    }
    if (cancel_after_steps(cancel, width)) {
      g_free(sat);
      return;
    }
  }

#undef SAT

  g_free(sat);
}
