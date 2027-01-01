/*
 * SPDX-FileCopyrightText: © 2026 AutoTrace contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* subpixel.c: place outline edges at sub-pixel positions (issues #348,
   #435), and put back corners that anti-aliasing has rounded (issue #438).

   Anti-aliased artwork records, in the band of blended pixels along every
   edge, where the edge truly lies between whole pixels.  The pixel outline
   that tracing builds runs along whole-pixel boundaries (the 50 % coverage
   threshold), so a smooth edge becomes a staircase.  subpixel_displace() moves
   each non-corner outline vertex onto the 0.5 iso-contour of the coverage
   field, so the fitted curve follows the artwork instead of the staircase.

   The vertex moves to the nearest 0.5 crossing along the coverage gradient,
   which points straight across the blend band -- perpendicular to the edge,
   radial on a circle -- and varies smoothly from vertex to vertex, so it does
   not depend on which way the pixel staircase happens to step there.
   Searching both ways along it makes the placement independent of which side
   is darker, so it works for light-on-dark as well as dark-on-light.

   subpixel_restore_corner() then rebuilds a sharp corner the blend band
   rounded: it fits a line to the displaced edge on either side of a bend,
   skipping the rounded tip, and takes their intersection as the corner.  The
   caller keeps a corner that is not restored on the pixel grid, so sharp
   features it cannot place exactly still stay roughly in place.  */

#include "subpixel.h"
#include "autotrace-private.h"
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

/* --- Corner restoration (#438) --------------------------------------- */

/* How far a bend's rounded tip reaches on each side, in outline points: the
   points this close to the bend are skipped in the line fit and dropped from
   the output.  (VectorCraft's l1, at a ~1 px outline step.)  */
#define ROUND_SPAN 1
/* How far out the straight edge is sampled for the line fit, in points, and
   the fewest that still make a line.  */
#define FIT_SPAN 4
#define MIN_FIT 2
/* The most any fitted edge sample may sit off its line, in pixels.  */
#define LINE_RESIDUAL 0.15
/* The sharpest and gentlest bends accepted, in degrees between the edges.  */
#define MIN_TURN 30.0
#define MAX_TURN 160.0
/* How far the restored corner may land from the bend, in pixels.  */
#define CORNER_DIST 1.3

/* Total-least-squares fit of a line to the N points PTS: the centroid
   (*CX, *CY), a unit direction (*DX, *DY), and in *RESID the largest
   perpendicular distance of any point from the line.  FALSE if there are too
   few points or they coincide.  */
static gboolean line_fit(const at_real_coord *pts, unsigned n, double *cx, double *cy, double *dx,
                         double *dy, double *resid)
{
  double sx = 0, sy = 0, sxx = 0, syy = 0, sxy = 0, lambda, ex, ey, len, r = 0;
  unsigned k;

  if (n < 2)
    return FALSE;
  for (k = 0; k < n; k++) {
    sx += pts[k].x;
    sy += pts[k].y;
  }
  *cx = sx / n;
  *cy = sy / n;
  for (k = 0; k < n; k++) {
    double px = pts[k].x - *cx, py = pts[k].y - *cy;
    sxx += px * px;
    syy += py * py;
    sxy += px * py;
  }
  /* Direction = eigenvector of the larger eigenvalue of the covariance.  */
  lambda = 0.5 * (sxx + syy) + hypot(0.5 * (sxx - syy), sxy);
  ex = sxy;
  ey = lambda - sxx;
  len = hypot(ex, ey);
  if (len < 1e-9) { /* near-circular scatter: no clear direction */
    ex = sxx >= syy ? 1.0 : 0.0;
    ey = sxx >= syy ? 0.0 : 1.0;
    len = 1.0;
  }
  *dx = ex / len;
  *dy = ey / len;
  for (k = 0; k < n; k++) { /* perpendicular residual */
    double px = pts[k].x - *cx, py = pts[k].y - *cy;
    double perp = fabs(px * (*dy) - py * (*dx));
    if (perp > r)
      r = perp;
  }
  *resid = r;
  return TRUE;
}

/* The points of the straight edge to fit, on one side of the bend at I:
   offsets ROUND_SPAN+1 outwards, SPAN of them, DIR = +1 forwards or -1 back,
   written into BUF.  */
static unsigned edge_samples(const at_real_coord *pts, unsigned n, unsigned i, int dir,
                             unsigned span, at_real_coord *buf)
{
  unsigned k;
  for (k = 0; k < span; k++) {
    unsigned off = ROUND_SPAN + 1 + k;
    buf[k] = pts[(i + (dir > 0 ? off : n - off % n)) % n];
  }
  return span;
}

gboolean subpixel_restore_corner(const at_real_coord *pts, unsigned n, unsigned i,
                                 unsigned left_room, unsigned right_room, at_real_coord *tip,
                                 unsigned *skip)
{
  at_real_coord left[FIT_SPAN], right[FIT_SPAN];
  double lcx, lcy, ldx, ldy, lr, rcx, rcy, rdx, rdy, rr;
  double dot, turn, cross, s, x, y;
  unsigned lspan, rspan;

  /* Fit as far out as FIT_SPAN, but never past the neighbouring corner.  */
  lspan = MIN(FIT_SPAN, left_room > ROUND_SPAN + 1 ? left_room - ROUND_SPAN - 1 : 0);
  rspan = MIN(FIT_SPAN, right_room > ROUND_SPAN + 1 ? right_room - ROUND_SPAN - 1 : 0);
  if (lspan < MIN_FIT || rspan < MIN_FIT)
    return FALSE; /* an edge too short to measure */

  edge_samples(pts, n, i, -1, lspan, left);
  edge_samples(pts, n, i, +1, rspan, right);
  if (!line_fit(left, lspan, &lcx, &lcy, &ldx, &ldy, &lr) ||
      !line_fit(right, rspan, &rcx, &rcy, &rdx, &rdy, &rr))
    return FALSE;
  if (lr > LINE_RESIDUAL || rr > LINE_RESIDUAL)
    return FALSE; /* an edge is not straight -- a genuine curve, left alone */

  dot = CLAMP(ldx * rdx + ldy * rdy, -1.0, 1.0);
  turn = acos(dot) * 180.0 / G_PI;
  if (turn < MIN_TURN || turn > MAX_TURN)
    return FALSE; /* too gentle to be a corner, or nearly straight through */

  /* Intersect the two edge lines: left point + left dir * s.  */
  cross = ldx * rdy - ldy * rdx;
  if (fabs(cross) < 1e-6)
    return FALSE; /* parallel */
  s = ((rcx - lcx) * rdy - (rcy - lcy) * rdx) / cross;
  x = lcx + ldx * s;
  y = lcy + ldy * s;
  if (!isfinite(x) || !isfinite(y))
    return FALSE;
  if (hypot(x - pts[i].x, y - pts[i].y) > CORNER_DIST)
    return FALSE; /* intersection too far from the bend to be its corner */

  tip->x = (gfloat)x;
  tip->y = (gfloat)y;
  tip->z = 0.0;
  *skip = ROUND_SPAN;
  return TRUE;
}
