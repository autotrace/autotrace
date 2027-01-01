/*
 * SPDX-FileCopyrightText: © 2026 AutoTrace contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* palette.c: snap each pixel to the nearest colour of a fixed palette, in
   OKLab (issue #580).  See palette.h for the interface.  Inspired by vtracer
   (visioncortex/vtracer, crates/vtracer/src/colorfit/palette.rs). */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "palette.h"
#include "oklab.h"
#include "input.h" /* AT_BITMAP_* accessors */
#include "autotrace-private.h"

#include <glib.h>

/* Whether the pixel at P (with PLANES planes) is exactly the colour BG.  A
   one-plane pixel is grey, so it can only match a grey background. */
static gboolean pixel_is_colour(const unsigned char *p, unsigned planes, const at_color *bg)
{
  if (planes == 1)
    return bg->r == bg->g && bg->g == bg->b && p[0] == bg->r;
  return p[0] == bg->r && p[1] == bg->g && p[2] == bg->b;
}

/* The index of the palette entry closest to (R, G, B) in OKLab. */
static unsigned nearest(const at_oklab *lab, unsigned n, guint8 r, guint8 g, guint8 b)
{
  at_oklab px = at_srgb_to_oklab(r, g, b);
  unsigned best = 0, i;
  double best_d = at_oklab_distance2(&px, &lab[0]);

  for (i = 1; i < n; i++) {
    double d = at_oklab_distance2(&px, &lab[i]);

    if (d < best_d) {
      best_d = d;
      best = i;
    }
  }
  return best;
}

void snap_to_palette(at_bitmap *bitmap, const at_color *palette, unsigned n,
                     const at_color *background, cancel_hook *cancel)
{
  unsigned width = AT_BITMAP_WIDTH(bitmap);
  unsigned height = AT_BITMAP_HEIGHT(bitmap);
  unsigned planes = AT_BITMAP_PLANES(bitmap);
  at_oklab *lab;
  unsigned row, col, i, per_row;

  /* Only the grey and RGB layouts the tracer handles, and only with a
     palette to snap to. */
  if ((planes != 1 && planes != 3) || palette == NULL || n == 0 || width == 0 || height == 0)
    return;

  /* Each pixel does N palette comparisons, so count that work towards the next
     cancel check, not just the pixel: a big palette would otherwise run for a
     long time (millions of comparisons) between checks and ignore a cancel.
     Saturate rather than overflow the unsigned step count. */
  per_row = (width > G_MAXUINT / n) ? G_MAXUINT : width * n;

  if (cancel_requested(cancel))
    return;

  /* The palette in OKLab, computed once rather than per pixel. */
  lab = g_new(at_oklab, n);
  for (i = 0; i < n; i++)
    lab[i] = at_srgb_to_oklab(palette[i].r, palette[i].g, palette[i].b);

  for (row = 0; row < height; row++) {
    for (col = 0; col < width; col++) {
      unsigned char *p = AT_BITMAP_PIXEL(bitmap, row, col);
      guint8 r, g, b;
      unsigned best;

      /* Leave an exact background-colour match as it is, so the colour-exact
         exclusion downstream still drops it instead of a snapped colour. */
      if (background && pixel_is_colour(p, planes, background))
        continue;

      if (planes == 1)
        r = g = b = p[0];
      else {
        r = p[0];
        g = p[1];
        b = p[2];
      }
      best = nearest(lab, n, r, g, b);

      if (planes == 1)
        p[0] = at_color_luminance(&palette[best]);
      else {
        p[0] = palette[best].r;
        p[1] = palette[best].g;
        p[2] = palette[best].b;
      }
    }
    if (cancel_after_steps(cancel, per_row)) {
      g_free(lab);
      return;
    }
  }

  g_free(lab);
}
