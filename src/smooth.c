/*
 * SPDX-FileCopyrightText: © 2026 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "logreport.h"
#include "autotrace-private.h"
#include "smooth.h"
#include <glib.h>

/* How different two pixels' colours may be, in 0..255 units, before the
 * filter stops mixing them -- the sigma of the colour (range) Gaussian.
 * This is what keeps edges; the spatial sigma is the SMOOTHNESS argument. */
#define SMOOTH_RANGE_SIGMA 25.0

/* A cap on the radius, so that a large SMOOTHNESS can't make the window
 * cover the whole image and the pass crawl. */
#define SMOOTH_RADIUS_MAX 16

void smooth_bitmap(at_bitmap *bitmap, gfloat smoothness, cancel_hook *cancel,
                   at_exception_type *excep)
{
  int planes = AT_BITMAP_PLANES(bitmap);
  int width = AT_BITMAP_WIDTH(bitmap);
  int height = AT_BITMAP_HEIGHT(bitmap);
  unsigned char *bits = AT_BITMAP_BITS(bitmap);
  double sigma_s = smoothness;
  int radius, side, x, y, dx, dy, p, i;
  gsize npixels;
  unsigned char *out;
  double *spatial;     /* (2*radius+1)^2 distance weights */
  double channel[256]; /* colour-difference weight, per channel and value */

  if (smoothness <= 0.0f || width <= 0 || height <= 0)
    return;

  if (planes != 3 && planes != 1) {
    LOG("smooth: %d-plane images are not supported", planes);
    at_exception_fatal(excep, "smooth: wrong plane images are passed");
    return;
  }

  radius = (int)ceil(2.0 * sigma_s);
  if (radius < 1)
    radius = 1;
  if (radius > SMOOTH_RADIUS_MAX)
    radius = SMOOTH_RADIUS_MAX;
  side = 2 * radius + 1;

  /* exp(-(d*d)/(2*sigma*sigma)) for each channel difference d.  The colour
   * weight is the product of these over the planes, which is exactly
   * exp(-(sum of the squared differences)/(2*sigma*sigma)). */
  for (i = 0; i < 256; i++)
    channel[i] = exp(-(double)i * i / (2.0 * SMOOTH_RANGE_SIGMA * SMOOTH_RANGE_SIGMA));

  spatial = g_new(double, (gsize)(side * side));
  for (dy = -radius; dy <= radius; dy++)
    for (dx = -radius; dx <= radius; dx++)
      spatial[(dy + radius) * side + (dx + radius)] =
          exp(-(double)(dx * dx + dy * dy) / (2.0 * sigma_s * sigma_s));

  npixels = (gsize)width * height;
  out = g_try_malloc_n(npixels, planes);
  if (out == NULL) {
    LOG("smooth: not enough memory to smooth a %dx%d image", width, height);
    at_exception_fatal(excep, "smooth: not enough memory to smooth the image");
    g_free(spatial);
    return;
  }

  for (y = 0; y < height; y++) {
    if (cancel_requested(cancel)) {
      /* Leave the bitmap unchanged: nothing has been copied back yet. */
      g_free(out);
      g_free(spatial);
      return;
    }
    for (x = 0; x < width; x++) {
      const unsigned char *center = AT_BITMAP_PIXEL(bitmap, y, x);
      double acc[3] = {0.0, 0.0, 0.0};
      double wsum = 0.0;
      unsigned char *o;
      /* Clamp the window to the image rather than mirror or wrap at the
       * edges; a missing neighbour just does not contribute. */
      int ylo = y - radius < 0 ? -y : -radius;
      int yhi = y + radius >= height ? height - 1 - y : radius;
      int xlo = x - radius < 0 ? -x : -radius;
      int xhi = x + radius >= width ? width - 1 - x : radius;

      for (dy = ylo; dy <= yhi; dy++) {
        for (dx = xlo; dx <= xhi; dx++) {
          const unsigned char *n = AT_BITMAP_PIXEL(bitmap, y + dy, x + dx);
          double w = spatial[(dy + radius) * side + (dx + radius)];
          for (p = 0; p < planes; p++)
            w *= channel[abs((int)n[p] - (int)center[p])];
          for (p = 0; p < planes; p++)
            acc[p] += w * n[p];
          wsum += w;
        }
      }

      /* wsum is at least the centre pixel's weight, which is positive. */
      o = out + ((gsize)y * width + x) * planes;
      for (p = 0; p < planes; p++) {
        int v = (int)(acc[p] / wsum + 0.5);
        o[p] = (unsigned char)(v < 0 ? 0 : v > 255 ? 255 : v);
      }
    }
  }

  memcpy(bits, out, npixels * planes);
  g_free(out);
  g_free(spatial);
}
