/*
 * SPDX-FileCopyrightText: © 2026 AutoTrace contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* subpixel.c: place outline edges at sub-pixel positions (issues #348,
   #435).

   Anti-aliased artwork records, in the band of blended pixels along every
   edge, where the edge truly lies between whole pixels.  The pixel outline
   that tracing builds runs along whole-pixel boundaries (the 50 % coverage
   threshold), so a smooth edge becomes a staircase.  This moves each
   non-corner outline vertex onto the 0.5 iso-contour of the coverage field,
   so the fitted curve follows the artwork instead of the staircase.

   The vertex moves along the outline normal -- perpendicular to the chord
   between its neighbours -- to the nearest point where coverage crosses 0.5.
   The normal is a smooth direction (radial on a circle), so neighbouring
   vertices move consistently.  The coverage gradient is not used as the
   direction: it flips from one step of the staircase to the next and would
   amplify the staircase rather than smooth it.  Searching both ways along the
   normal makes the placement independent of which side is darker, so it works
   for light-on-dark as well as dark-on-light.  Corners are left on the pixel
   grid by the caller, which keeps sharp features sharp.  */

#include "subpixel.h"
#include <glib.h>
#include <math.h>

/* How far along the normal, in pixels, to look for the edge: the true edge
   is within about a pixel of the staircase boundary.  */
#define MAX_DISPLACEMENT 1.5
/* The step between coverage samples along the normal, in pixels.  */
#define SAMPLE_STEP 0.125

/* The iso-level the edge sits on: halfway between a fully covered and a
   fully empty pixel.  */
#define EDGE_LEVEL 0.5

gfloat *subpixel_coverage(const at_bitmap *bitmap)
{
  unsigned width = AT_BITMAP_WIDTH(bitmap), height = AT_BITMAP_HEIGHT(bitmap);
  unsigned np = AT_BITMAP_PLANES(bitmap);
  size_t n = (size_t)width * height, k;
  const unsigned char *bits = AT_BITMAP_BITS(bitmap);
  gfloat *cov;

  if (n == 0)
    return NULL;
  cov = g_new(gfloat, n);
  for (k = 0; k < n; k++) {
    const unsigned char *p = bits + k * np;
    gfloat lum;
    if (np >= 3)
      lum = 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2];
    else
      lum = p[0];
    cov[k] = lum / 255.0f;
  }
  return cov;
}

/* The coverage value at pixel (ROW, COL), with the row and column clamped to
   the image, so sampling near the border repeats the edge pixel.  */
static double at(const gfloat *cov, unsigned width, unsigned height, int col, int row)
{
  col = CLAMP(col, 0, (int)width - 1);
  row = CLAMP(row, 0, (int)height - 1);
  return cov[(size_t)row * width + col];
}

/* Bilinearly interpolated coverage at bitmap-continuous point (BX, BY),
   where the field is defined at pixel centres (col + 0.5, row + 0.5).  */
static double sample(const gfloat *cov, unsigned width, unsigned height, double bx, double by)
{
  double fx = bx - 0.5, fy = by - 0.5;
  int col0 = (int)floor(fx), row0 = (int)floor(fy);
  double tx = fx - col0, ty = fy - row0;
  return (1 - tx) * (1 - ty) * at(cov, width, height, col0, row0) +
         tx * (1 - ty) * at(cov, width, height, col0 + 1, row0) +
         (1 - tx) * ty * at(cov, width, height, col0, row0 + 1) +
         tx * ty * at(cov, width, height, col0 + 1, row0 + 1);
}

/* Is there an anti-aliased pixel -- one of intermediate coverage, neither
   near a flat minimum nor a flat maximum -- among the four around the vertex
   at bitmap-continuous (BX, BY)?  A hard (aliased) edge jumps straight from
   one flat value to the other with no such pixel, and carries no sub-pixel
   information, so the edge is left on the pixel grid there.  */
static gboolean anti_aliased_here(const gfloat *cov, unsigned width, unsigned height, double bx,
                                  double by)
{
  int col0 = (int)floor(bx - 0.5), row0 = (int)floor(by - 0.5), dx, dy;

  for (dy = 0; dy <= 1; dy++)
    for (dx = 0; dx <= 1; dx++) {
      double c = at(cov, width, height, col0 + dx, row0 + dy);
      if (c > 0.15 && c < 0.85)
        return TRUE;
    }
  return FALSE;
}

/* The unit coverage gradient at bitmap-continuous (BX, BY), from the analytic
   derivative of the bilinear field, or FALSE if it is too weak to give a
   direction.  */
static gboolean gradient_dir(const gfloat *cov, unsigned width, unsigned height, double bx,
                             double by, double *nx, double *ny)
{
  double fx = bx - 0.5, fy = by - 0.5;
  int col0 = (int)floor(fx), row0 = (int)floor(fy);
  double tx = fx - col0, ty = fy - row0;
  double f00 = at(cov, width, height, col0, row0), f10 = at(cov, width, height, col0 + 1, row0);
  double f01 = at(cov, width, height, col0, row0 + 1),
         f11 = at(cov, width, height, col0 + 1, row0 + 1);
  double gx = (1 - ty) * (f10 - f00) + ty * (f11 - f01);
  double gy = (1 - tx) * (f01 - f00) + tx * (f11 - f10);
  double len = hypot(gx, gy);

  if (len < 0.05)
    return FALSE; /* too flat to tell where the edge runs */
  *nx = gx / len;
  *ny = gy / len;
  return TRUE;
}

at_real_coord subpixel_displace(const gfloat *cov, unsigned width, unsigned height, at_coord vertex)
{
  at_real_coord result = {(gfloat)vertex.x, (gfloat)vertex.y, 0.0};
  /* The vertex in bitmap-continuous coordinates (y runs down; pixel
     (row, col) spans [col, col+1] x [row, row+1]).  */
  double bx = vertex.x, by = (double)height - vertex.y;
  double nx, ny;
  double best_t = 0.0, u, prev_u, prev_s;
  gboolean found = FALSE;

  if (!anti_aliased_here(cov, width, height, bx, by))
    return result; /* a hard edge carries no sub-pixel information */
  if (!gradient_dir(cov, width, height, bx, by, &nx, &ny))
    return result;

  /* Walk the normal from one side to the other and take the 0.5 crossing
     whose position is nearest the vertex (u = 0).  */
  prev_u = -MAX_DISPLACEMENT;
  prev_s = sample(cov, width, height, bx + prev_u * nx, by + prev_u * ny) - EDGE_LEVEL;
  for (u = -MAX_DISPLACEMENT + SAMPLE_STEP; u <= MAX_DISPLACEMENT + 1e-9; u += SAMPLE_STEP) {
    double s = sample(cov, width, height, bx + u * nx, by + u * ny) - EDGE_LEVEL;
    if ((prev_s < 0 && s >= 0) || (prev_s > 0 && s <= 0)) {
      double denom = prev_s - s;
      double frac = (fabs(denom) < 1e-12) ? 0.0 : prev_s / denom;
      double cross = prev_u + frac * (u - prev_u);
      if (!found || fabs(cross) < fabs(best_t)) {
        best_t = cross;
        found = TRUE;
      }
    }
    prev_u = u;
    prev_s = s;
  }

  if (!found)
    return result;
  result.x = (gfloat)(bx + best_t * nx);
  result.y = (gfloat)((double)height - (by + best_t * ny));
  return result;
}
