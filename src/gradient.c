/* gradient.c: detect a linear colour gradient and trace it as one shape.

   A plain `autotrace -color-count N' turns a gradient into a stack of N flat
   bands, and without colour reduction into thousands of one-pixel paths.
   When the whole image is one linear gradient, we would rather write it as a
   single shape with a gradient fill (issue #440).

   detect_image_gradient() fits a plane (value = A*x + B*y + C) to each colour
   channel over the image.  A linear gradient fits such a plane closely; a
   photograph or a drawing does not.  When the fit is good and the colour
   actually varies, we return one rectangle covering the image, carrying a
   two-stop linear gradient along the direction the colour changes.  The idea
   of fitting a colour plane per channel is from VectorCraft's gradient
   detector (storytold/vectorcraft, MIT OR Apache-2.0), reimplemented here.

   This first cut handles a gradient that fills the whole image.  A gradient
   confined to part of the image (a button, a shaded logo on a background) is
   left to normal tracing until region-level detection is added.

   SPDX-FileCopyrightText: © 2026 Peter Lemenkov

   SPDX-License-Identifier: LGPL-2.1-or-later */

#include "gradient.h"
#include "spline.h"
#include "autotrace-private.h"
#include "output.h"
#include "color.h"
#include <glib.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* A good linear gradient fits a plane to within this RMS error per channel
   (0..255).  Anything noisier is treated as not a gradient.  */
#define GRADIENT_MAX_RMS 6.0

/* The colour must change by at least this much (0..255) across the image in
   at least one channel, or there is no gradient worth writing.  */
#define GRADIENT_MIN_RANGE 24.0

/* Cap the number of sampled pixels so a huge image stays cheap to test.  */
#define GRADIENT_MAX_SAMPLES 60000u

/* Region detection (detect_foreground_gradient): a pixel counts as background
   when it is within this many levels (0..255, max over channels) of the
   image's dominant border colour; anything further is foreground.  */
#define GRADIENT_BG_TOL 16

/* The foreground must be at least this fraction of the image, and the
   background at least this fraction, or there is no gradient-on-a-canvas worth
   separating (a near-empty foreground is noise; a near-absent background is
   the whole-image case, already tried).  */
#define GRADIENT_MIN_FG_FRACTION 0.01
#define GRADIENT_MIN_BG_FRACTION 0.05

/* ...and at least this many foreground pixels in absolute terms, so a tiny
   image cannot qualify on a handful of stray pixels.  */
#define GRADIENT_MIN_FG_PIXELS 64u

/* A foreground boundary pixel should be a blend of the gradient and the
   background (an antialiased edge); it may stray this far (0..255, max over
   channels) from that blend line before it counts as foreign content -- a
   contrasting frame or outline that flattening would erase.  */
#define GRADIENT_BLEND_TOL 24.0

/* Reject the region if more than this fraction of its boundary pixels are such
   foreign content rather than antialiasing blends.  */
#define GRADIENT_MAX_BOUNDARY_FOREIGN 0.10

/* An interior pixel is foreign content -- something other than the gradient,
   such as a divider or text drawn over it -- when it lies this far (0..255, max
   over channels) from the plane's prediction there.  The fit holds the
   residual under GRADIENT_MAX_RMS, so a true gradient pixel stays far inside
   this, while a divider (tens to hundreds off) is well outside.  */
#define GRADIENT_FOREIGN_TOL 48.0

/* Reject once this many interior pixels are foreign.  A clean gradient has
   essentially none; a structured feature (a one-pixel divider spans a whole
   dimension of the region) has far more, at any image size, so an absolute
   count catches a thin feature that a fraction would dilute away.  */
#define GRADIENT_MAX_INTERIOR_FOREIGN 16u

/* A foreground pixel belongs to the shape's hard-segmented mask when its
   estimated coverage (see coverage()) reaches this.  0.5 puts the mask edge at
   the antialiased edge's geometric 50% line, rather than at the looser
   GRADIENT_BG_TOL distance, which would include barely-covered edge pixels and
   grow the shape outward by about a pixel.  */
#define GRADIENT_COVERAGE 0.5

/* Solve the 3x3 system M*out = b, where M is symmetric and given by its
   upper triangle.  Returns FALSE if M is (near) singular.  */
static gboolean solve3(double m00, double m01, double m02, double m11, double m12, double m22,
                       const double b[3], double out[3])
{
  /* Cofactors of the symmetric matrix
     [ m00 m01 m02 ]
     [ m01 m11 m12 ]
     [ m02 m12 m22 ].  */
  double c00 = m11 * m22 - m12 * m12;
  double c01 = m12 * m02 - m01 * m22;
  double c02 = m01 * m12 - m11 * m02;
  double det = m00 * c00 + m01 * c01 + m02 * c02;
  double c11, c12, c22, inv;

  if (fabs(det) < 1e-6)
    return FALSE;

  c11 = m00 * m22 - m02 * m02;
  c12 = m02 * m01 - m00 * m12;
  c22 = m00 * m11 - m01 * m01;
  inv = 1.0 / det;

  out[0] = (c00 * b[0] + c01 * b[1] + c02 * b[2]) * inv;
  out[1] = (c01 * b[0] + c11 * b[1] + c12 * b[2]) * inv;
  out[2] = (c02 * b[0] + c12 * b[1] + c22 * b[2]) * inv;
  return TRUE;
}

/* Round away the floating-point dust (e.g. -1.4e-14) that endpoint arithmetic
   leaves, so a coordinate that is really zero prints as 0.  */
static gfloat snap(double v)
{
  return (gfloat)((fabs(v) < 1e-3) ? 0.0 : v);
}

static guint8 clamp_u8(double v)
{
  if (v <= 0.0)
    return 0;
  if (v >= 255.0)
    return 255;
  return (guint8)(v + 0.5);
}

/* A LINEARTYPE spline from A to B, in autotrace's line convention
   (both control points coincide with the endpoints).  */
static spline_type line_spline(double ax, double ay, double bx, double by)
{
  spline_type s;
  at_real_coord a = {(gfloat)ax, (gfloat)ay, 0.0f};
  at_real_coord b = {(gfloat)bx, (gfloat)by, 0.0f};

  s.v[0] = a;
  s.v[1] = a;
  s.v[2] = b;
  s.v[3] = b;
  s.degree = LINEARTYPE;
  s.linearity = 0.0f;
  return s;
}

/* Solve the 2x2 system [a b; b d] * out = [e; f].  Returns FALSE if singular
   relative to its scale, i.e. the rows are (near) parallel.  */
static gboolean solve2(double a, double b, double d, double e, double f, double out[2])
{
  double det = a * d - b * b;
  double scale = fabs(a) + fabs(d) + fabs(b);
  if (scale < 1e-9 || fabs(det) < 1e-6 * scale * scale)
    return FALSE;
  out[0] = (d * e - b * f) / det;
  out[1] = (a * f - b * e) / det;
  return TRUE;
}

/* Try to fit the whole image as a RADIAL gradient (#440): concentric circles
   of colour about a centre.  A radial gradient's colour is constant on circles,
   so its spatial colour gradient points along the radius everywhere; the centre
   is where those radial lines meet.  Estimate it as the least-squares
   intersection of each sampled pixel's colour-gradient line (closed form), then
   model the colour as a clamped linear ramp from the centre colour out to a
   radius RO where it reaches the rim colour, holding the rim colour beyond.

   On success fills the centre (CXO, CYO), the ramp radius RO, the centre colour
   C1O and rim colour C2O, and the fit's worst-channel RMS in *RMSO, all in
   pixel-index coordinates; returns FALSE (fitting nothing) when the image is
   not radial -- including a linear gradient, whose colour-gradient lines are
   parallel and never meet, so the 2x2 intersection is singular.  */
static gboolean detect_radial_whole_image(const unsigned char *bits, unsigned width,
                                          unsigned height, unsigned planes, unsigned nch,
                                          unsigned stride, cancel_hook *cancel, double *cxo,
                                          double *cyo, double *ro, at_color *c1o, at_color *c2o,
                                          double *rmso)
{
  /* Normal-equation accumulators for the centre: M = sum w (I - u u^T),
     rhs = sum w (I - u u^T) P, with u the unit colour-gradient direction and
     w its magnitude.  */
  double m00 = 0, m01 = 0, m11 = 0, r0 = 0, r1 = 0;
  double cx, cy;
  double S1 = 0, sse[3] = {0, 0, 0};
  double cen[2];
  unsigned ch, nsamp = 0;
  gboolean enough_range = FALSE;

  /* Pass 1: accumulate the centre's least-squares intersection from each
     interior sample's dominant-channel colour gradient (central differences).  */
  for (unsigned y = stride; y + stride < height; y += stride) {
    for (unsigned x = stride; x + stride < width; x += stride) {
      double gx = 0, gy = 0, gmag = 0, inv, ux, uy, w, k, px = x, py = y;
      for (ch = 0; ch < nch; ch++) {
        unsigned c = planes == 1 ? 0 : ch;
        const unsigned char *rp = bits + ((gsize)y * width + x) * planes;
        double ex = (double)rp[c + planes] - rp[c - (ptrdiff_t)planes];
        double ey = (double)rp[c + (gsize)planes * width] - rp[c - (ptrdiff_t)planes * width];
        double mag = ex * ex + ey * ey;
        if (mag > gmag) {
          gmag = mag;
          gx = ex;
          gy = ey;
        }
      }
      if (gmag < 1e-9)
        continue;
      inv = 1.0 / sqrt(gmag);
      ux = gx * inv;
      uy = gy * inv;
      w = sqrt(gmag); /* weight stronger, more reliable gradients more */
      /* (I - u u^T) rows, times w.  */
      m00 += w * (1 - ux * ux);
      m01 += w * (-ux * uy);
      m11 += w * (1 - uy * uy);
      k = w * ((1 - ux * ux) * px + (-ux * uy) * py);
      r0 += k;
      r1 += w * ((-ux * uy) * px + (1 - uy * uy) * py);
      nsamp++;
    }
    if (cancel_after_steps(cancel, width))
      return FALSE;
  }
  if (nsamp < 16)
    return FALSE;
  if (!solve2(m00, m01, m11, r0, r1, cen))
    return FALSE; /* parallel gradients: linear, not radial */
  cx = cen[0];
  cy = cen[1];
  if (cx < 0 || cy < 0 || cx > width || cy > height)
    return FALSE; /* centre outside the image: not a radial fill of it */

  /* The colour at the centre and at the rim.  A radial gradient often ramps to
     a radius short of the corner and holds the rim colour beyond it (a disc of
     colour on a surround of the end colour, as ImageMagick's radial-gradient:
     does), so model the ramp as CLAMPED linear: colour(r) = cc + min(r/R, 1)
     (co - cc), with R the radius at which the ramp reaches the rim colour CO.
     The writers pad/extend the rim colour beyond R, reproducing the clamp.
     Average the innermost and outermost rings for CC and CO.  */
  {
    double rcorner = 0, cc[3] = {0, 0, 0}, co[3] = {0, 0, 0}, dir[3] = {0, 0, 0}, dd = 0;
    double ncc = 0, nco = 0, R;
    double corners[4][2] = {{0, 0}, {width, 0}, {width, height}, {0, height}};
    for (unsigned i = 0; i < 4; i++) {
      double d = sqrt((corners[i][0] - cx) * (corners[i][0] - cx) +
                      (corners[i][1] - cy) * (corners[i][1] - cy));
      if (d > rcorner)
        rcorner = d;
    }
    if (rcorner < 2)
      return FALSE;
    for (unsigned y = 0; y < height; y += stride) {
      for (unsigned x = 0; x < width; x += stride) {
        const unsigned char *p = bits + ((gsize)y * width + x) * planes;
        double r = sqrt((x - cx) * (x - cx) + (y - cy) * (y - cy)) / rcorner;
        double *acc = (r <= 0.12) ? cc : (r >= 0.88) ? co : NULL;
        if (!acc)
          continue;
        for (ch = 0; ch < nch; ch++)
          acc[ch] += p[planes == 1 ? 0 : ch];
        if (acc == cc)
          ncc += 1.0;
        else
          nco += 1.0;
      }
      if (cancel_after_steps(cancel, width))
        return FALSE;
    }
    if (ncc < 1 || nco < 1)
      return FALSE;
    for (ch = 0; ch < nch; ch++) {
      cc[ch] /= ncc;
      co[ch] /= nco;
      dir[ch] = co[ch] - cc[ch];
      dd += dir[ch] * dir[ch];
      if (fabs(dir[ch]) >= GRADIENT_MIN_RANGE)
        enough_range = TRUE;
    }
    if (!enough_range || dd < 1e-9)
      return FALSE;

    /* Fit each channel's colour as a + b*rn over the pixels still interpolating,
       with rn = r / rcorner the radius normalised to [0, 1] (raw-pixel radii
       make the regression's columns differ in scale by the image size, so a
       large image's normal equations go singular and a valid gradient is
       wrongly rejected).  The disc-averaged CC is biased outward -- a disc's
       mean radius is 2/3 of its edge -- so take the true centre colour from the
       line's intercept at r = 0, not CC.  A pixel is on the ramp when its
       colour projected onto the centre->rim direction lies strictly inside
       (0, 1); the ring colours CC and CO give that projection.  */
    {
      double Srr = 0, Sr = 0, Sn = 0, Sv[3] = {0, 0, 0}, Svr[3] = {0, 0, 0};
      double a[3] = {0, 0, 0}, b[3] = {0, 0, 0};
      double bestb = 0;
      unsigned dom = 0;
      guint8 c1[3], c2[3];
      for (unsigned y = 0; y < height; y += stride) {
        for (unsigned x = 0; x < width; x += stride) {
          const unsigned char *p = bits + ((gsize)y * width + x) * planes;
          double rn = sqrt((x - cx) * (x - cx) + (y - cy) * (y - cy)) / rcorner, t = 0;
          for (ch = 0; ch < nch; ch++)
            t += (p[planes == 1 ? 0 : ch] - cc[ch]) * dir[ch];
          t /= dd;
          if (t <= 0.05 || t >= 0.95)
            continue;
          Srr += rn * rn;
          Sr += rn;
          Sn += 1.0;
          for (ch = 0; ch < nch; ch++) {
            double v = p[planes == 1 ? 0 : ch];
            Sv[ch] += v;
            Svr[ch] += v * rn;
          }
        }
        if (cancel_after_steps(cancel, width))
          return FALSE;
      }
      if (Sn < 6)
        return FALSE;
      for (ch = 0; ch < nch; ch++) {
        double sol[2];
        if (!solve2(Srr, Sr, Sn, Svr[ch], Sv[ch], sol))
          return FALSE;
        b[ch] = sol[0] / rcorner; /* back to colour per pixel of radius */
        a[ch] = sol[1];
        if (fabs(b[ch]) > fabs(bestb)) {
          bestb = b[ch];
          dom = ch; /* steepest channel; track the index, no float == test */
        }
      }
      if (fabs(bestb) < 1e-9)
        return FALSE;

      /* The ramp radius R is where the steepest channel's line reaches the rim
         colour (the clamped outer ring CO).  */
      R = (co[dom] - a[dom]) / b[dom];
      if (R < 1 || R > 1.5 * rcorner)
        return FALSE;

      /* The emitted stops are the centre and rim colours clamped to 0..255 (the
         intercept of a clipped-core ramp can fall outside the range).  Validate
         the residual against those EMITTED stops -- colour(r) = c1 + min(r/R, 1)
         (c2 - c1) -- not the raw coefficients, so an apparently good fit cannot
         clamp to a visibly different gradient.  */
      for (ch = 0; ch < nch; ch++) {
        c1[ch] = clamp_u8(a[ch]);
        c2[ch] = clamp_u8(a[ch] + b[ch] * R);
      }
      /* Validate at FULL pixel density, not on the subsampling grid the fit
         used: a thin non-gradient feature (a one-pixel divider) can fall
         between grid lines and contribute no error, pass the gate, and be
         erased by the single rectangle.  Scan every pixel so its error counts
         (as detect_foreground_gradient does).  */
      for (unsigned y = 0; y < height; y++) {
        for (unsigned x = 0; x < width; x++) {
          const unsigned char *p = bits + ((gsize)y * width + x) * planes;
          double r = sqrt((x - cx) * (x - cx) + (y - cy) * (y - cy));
          double f = r / R;
          if (f > 1)
            f = 1;
          S1 += 1.0;
          for (ch = 0; ch < nch; ch++) {
            double e = c1[ch] + f * ((double)c2[ch] - c1[ch]) - p[planes == 1 ? 0 : ch];
            sse[ch] += e * e;
          }
        }
        if (cancel_after_steps(cancel, width))
          return FALSE;
      }
      for (ch = 0; ch < nch; ch++) {
        double rms = sqrt(sse[ch] / S1);
        if (rms > *rmso)
          *rmso = rms;
      }

      c1o->r = c1[0];
      c1o->g = c1[nch == 1 ? 0 : 1];
      c1o->b = c1[nch == 1 ? 0 : 2];
      c2o->r = c2[0];
      c2o->g = c2[nch == 1 ? 0 : 1];
      c2o->b = c2[nch == 1 ? 0 : 2];
    }
    *cxo = cx;
    *cyo = cy;
    *ro = R;
  }
  return TRUE;
}

at_splines_type *detect_image_gradient(at_bitmap *bitmap, fitting_opts_type *fitting_opts,
                                       cancel_hook *cancel)
{
  unsigned width = AT_BITMAP_WIDTH(bitmap), height = AT_BITMAP_HEIGHT(bitmap);
  unsigned planes = AT_BITMAP_PLANES(bitmap);
  const unsigned char *bits = AT_BITMAP_BITS(bitmap);
  gsize npix = (gsize)width * height;
  unsigned stride, nch = (planes == 1) ? 1 : 3, ch, i;

  /* Plane-fit accumulators: the normal-equation matrix (same for every
     channel) and the right-hand side per channel.  */
  double Sxx = 0, Sxy = 0, Syy = 0, Sx = 0, Sy = 0;
  double S1 = 0;
  double Svx[3] = {0, 0, 0}, Svy[3] = {0, 0, 0}, Sv[3] = {0, 0, 0};
  double coef[3][3]; /* [channel][A,B,C] */
  double sse[3] = {0, 0, 0};
  double corner_t[4], tmin, tmax;
  double dx = 0, dy = 0, dlen, best = -1.0;
  double p1x = 0, p1y = 0, p2x = 0, p2y = 0;
  unsigned nsamp = 0;
  gboolean enough_range = FALSE;

  at_splines_type *splines;
  spline_list_type list;
  at_gradient *grad;
  at_color c1, c2, mid;
  unsigned corners[4][2];

  if (planes != 1 && planes != 3)
    return NULL;
  if (width < 2 || height < 2 || bits == NULL)
    return NULL;

  /* Sample on a grid dense enough to bound the work but see the whole image. */
  stride = 1;
  while (npix / ((gsize)stride * stride) > GRADIENT_MAX_SAMPLES)
    stride++;

  /* A radial gradient's best-fit colour plane is flat (its linear trend
     cancels by symmetry), so the linear fit below would reject it as "no
     gradient".  Try a radial fit first; it fits nothing but a true radial
     gradient (a linear one has parallel colour-gradient lines that never meet),
     so a non-radial image falls straight through to the linear fit (#440).  */
  {
    double rcx = 0, rcy = 0, rrad = 0, rrms = 0;
    at_color rc1 = {0, 0, 0}, rc2 = {0, 0, 0}, rmid;

    if (detect_radial_whole_image(bits, width, height, planes, nch, stride, cancel, &rcx, &rcy,
                                  &rrad, &rc1, &rc2, &rrms) &&
        rrms <= GRADIENT_MAX_RMS) {
      rmid.r = (guint8)(((unsigned)rc1.r + rc2.r) / 2);
      rmid.g = (guint8)(((unsigned)rc1.g + rc2.g) / 2);
      rmid.b = (guint8)(((unsigned)rc1.b + rc2.b) / 2);

      list = empty_spline_list();
      append_spline(&list, line_spline(0, 0, width, 0));
      append_spline(&list, line_spline(width, 0, width, height));
      append_spline(&list, line_spline(width, height, 0, height));
      append_spline(&list, line_spline(0, height, 0, 0));
      list.clockwise = TRUE;
      list.open = FALSE;
      list.color = rmid;

      /* The fit samples pixel (x, y) at (x, y), but the traced outline is in
         pixel-edge coordinates where that pixel's centre is (x + 0.5, y + 0.5)
         (see pxl-outline.c and detect_foreground_gradient()).  Shift the centre
         half a pixel into the outline's frame before the y flip, or a small
         radial gradient renders offset by half a pixel; the radius is a length
         and does not move.  */
      grad = g_new(at_gradient, 1);
      grad->type = AT_GRADIENT_RADIAL;
      grad->p1.x = snap(rcx + 0.5);
      grad->p1.y = snap(height - (rcy + 0.5));
      grad->p1.z = 0.0f;
      grad->p2 = grad->p1; /* focal point at the centre */
      grad->radius = (gfloat)rrad;
      grad->n_stops = 2;
      grad->stops = g_new(at_gradient_stop, 2);
      grad->stops[0].offset = 0.0f;
      grad->stops[0].color = rc1;
      grad->stops[1].offset = 1.0f;
      grad->stops[1].color = rc2;
      list.gradient = grad;

      splines = g_new(at_splines_type, 1);
      *splines = new_spline_list_array();
      splines->width = (unsigned int)width;
      splines->height = (unsigned int)height;
      splines->centerline = FALSE;
      splines->preserve_width = FALSE;
      splines->width_weight_factor = fitting_opts->width_weight_factor;
      if (fitting_opts->background_color)
        splines->background_color = at_color_copy(fitting_opts->background_color);
      else
        splines->background_color = NULL;
      append_spline_list(splines, list);
      return splines;
    }
  }

  for (unsigned y = 0; y < height; y += stride) {
    for (unsigned x = 0; x < width; x += stride) {
      const unsigned char *p = bits + ((gsize)y * width + x) * planes;
      double fx = x, fy = y;

      Sxx += fx * fx;
      Sxy += fx * fy;
      Syy += fy * fy;
      Sx += fx;
      Sy += fy;
      S1 += 1.0;
      for (ch = 0; ch < nch; ch++) {
        double v = p[planes == 1 ? 0 : ch];
        Svx[ch] += v * fx;
        Svy[ch] += v * fy;
        Sv[ch] += v;
      }
      nsamp++;
    }
    if (cancel_after_steps(cancel, width))
      return NULL;
  }
  if (nsamp < 6)
    return NULL;

  /* Fit each channel's plane.  */
  for (ch = 0; ch < nch; ch++) {
    double b[3] = {Svx[ch], Svy[ch], Sv[ch]};
    if (!solve3(Sxx, Sxy, Sx, Syy, Sy, S1, b, coef[ch]))
      return NULL;
  }

  /* Residuals and the steepest-change direction (the channel whose plane
     tilts the most sets the gradient line's direction).  */
  for (ch = 0; ch < nch; ch++) {
    double mag = coef[ch][0] * coef[ch][0] + coef[ch][1] * coef[ch][1];
    if (mag > best) {
      best = mag;
      dx = coef[ch][0];
      dy = coef[ch][1];
    }
  }
  dlen = sqrt(dx * dx + dy * dy);
  if (dlen < 1e-9)
    return NULL; /* flat: no gradient */
  dx /= dlen;
  dy /= dlen;

  /* Validate at FULL pixel density, not on the subsampling grid the fit used,
     so a thin non-gradient feature between grid lines cannot escape the error
     check and be erased by the single rectangle.  */
  {
    gsize nval = 0;
    for (unsigned y = 0; y < height; y++) {
      for (unsigned x = 0; x < width; x++) {
        const unsigned char *p = bits + ((gsize)y * width + x) * planes;
        for (ch = 0; ch < nch; ch++) {
          double pred = coef[ch][0] * x + coef[ch][1] * y + coef[ch][2];
          double e = pred - p[planes == 1 ? 0 : ch];
          sse[ch] += e * e;
        }
        nval++;
      }
      if (cancel_after_steps(cancel, width))
        return NULL;
    }
    for (ch = 0; ch < nch; ch++) {
      double rms = sqrt(sse[ch] / nval);
      if (rms > GRADIENT_MAX_RMS)
        return NULL;
    }
  }

  /* Project the image's four corners onto the gradient direction to find how
     far the colour runs, then place the line's endpoints on the line through
     the image centre along that direction.  Taking the endpoints from the
     centre line (rather than from whichever corner is extremal) keeps an
     axis-aligned gradient's line axis-aligned, instead of tilting it when
     corners tie on the projection.  Pixel coordinates (x right, y down).  */
  {
    double cx = width / 2.0, cy = height / 2.0;
    double tc = cx * dx + cy * dy;
    corners[0][0] = 0;
    corners[0][1] = 0;
    corners[1][0] = width;
    corners[1][1] = 0;
    corners[2][0] = width;
    corners[2][1] = height;
    corners[3][0] = 0;
    corners[3][1] = height;
    tmin = tmax = 0;
    for (i = 0; i < 4; i++) {
      corner_t[i] = corners[i][0] * dx + corners[i][1] * dy;
      if (i == 0 || corner_t[i] < tmin)
        tmin = corner_t[i];
      if (i == 0 || corner_t[i] > tmax)
        tmax = corner_t[i];
    }
    p1x = cx + dx * (tmin - tc);
    p1y = cy + dy * (tmin - tc);
    p2x = cx + dx * (tmax - tc);
    p2y = cy + dy * (tmax - tc);
  }

  /* The stop colours are the fitted colours at the two endpoints; the colour
     range across them decides whether the gradient is worth writing.  */
  {
    guint8 rgb1[3], rgb2[3];
    for (ch = 0; ch < 3; ch++) {
      unsigned sc = (nch == 1) ? 0 : ch;
      double v1 = coef[sc][0] * p1x + coef[sc][1] * p1y + coef[sc][2];
      double v2 = coef[sc][0] * p2x + coef[sc][1] * p2y + coef[sc][2];
      rgb1[ch] = clamp_u8(v1);
      rgb2[ch] = clamp_u8(v2);
      if (fabs(v1 - v2) >= GRADIENT_MIN_RANGE)
        enough_range = TRUE;
    }
    if (!enough_range)
      return NULL;
    c1.r = rgb1[0];
    c1.g = rgb1[1];
    c1.b = rgb1[2];
    c2.r = rgb2[0];
    c2.g = rgb2[1];
    c2.b = rgb2[2];
  }
  mid.r = (guint8)(((unsigned)c1.r + c2.r) / 2);
  mid.g = (guint8)(((unsigned)c1.g + c2.g) / 2);
  mid.b = (guint8)(((unsigned)c1.b + c2.b) / 2);

  /* Build the single rectangle covering the image.  autotrace's internal y
     runs bottom-up (the writers emit height - y), so flip y here.  */
  list = empty_spline_list();
  append_spline(&list, line_spline(0, 0, width, 0));
  append_spline(&list, line_spline(width, 0, width, height));
  append_spline(&list, line_spline(width, height, 0, height));
  append_spline(&list, line_spline(0, height, 0, 0));
  list.clockwise = TRUE;
  list.open = FALSE;
  list.color = mid;

  grad = g_new(at_gradient, 1);
  grad->type = AT_GRADIENT_LINEAR;
  grad->radius = 0.0f;
  grad->p1.x = snap(p1x);
  grad->p1.y = snap(height - p1y);
  grad->p1.z = 0.0f;
  grad->p2.x = snap(p2x);
  grad->p2.y = snap(height - p2y);
  grad->p2.z = 0.0f;
  grad->n_stops = 2;
  grad->stops = g_new(at_gradient_stop, 2);
  grad->stops[0].offset = 0.0f;
  grad->stops[0].color = c1;
  grad->stops[1].offset = 1.0f;
  grad->stops[1].color = c2;
  list.gradient = grad;

  splines = g_new(at_splines_type, 1);
  *splines = new_spline_list_array();
  splines->width = (unsigned int)width;
  splines->height = (unsigned int)height;
  splines->centerline = FALSE;
  splines->preserve_width = FALSE;
  splines->width_weight_factor = fitting_opts->width_weight_factor;
  if (fitting_opts->background_color)
    splines->background_color = at_color_copy(fitting_opts->background_color);
  else
    splines->background_color = NULL;
  append_spline_list(splines, list);

  return splines;
}

/* Pack a pixel as 0xRRGGBB (a one-plane grey value stays in the low byte).  */
static guint32 pack_pixel(const unsigned char *p, unsigned planes)
{
  if (planes == 1)
    return p[0];
  return ((guint32)p[0] << 16) | ((guint32)p[1] << 8) | p[2];
}

/* TRUE if pixel P differs from the background colour BG by more than
   GRADIENT_BG_TOL in some channel (one-plane pixels compare the grey value to
   BG.r).  */
static gboolean is_foreground(const unsigned char *p, unsigned planes, at_color bg)
{
  int d, m;

  if (planes == 1)
    return abs((int)p[0] - (int)bg.r) > GRADIENT_BG_TOL;

  m = abs((int)p[0] - (int)bg.r);
  d = abs((int)p[1] - (int)bg.g);
  if (d > m)
    m = d;
  d = abs((int)p[2] - (int)bg.b);
  if (d > m)
    m = d;
  return m > GRADIENT_BG_TOL;
}

/* TRUE if (X,Y) is foreground and so are its four edge-neighbours, i.e. it is
   strictly inside the foreground rather than on its boundary.  The plane fit
   uses only interior pixels: a region's antialiased edge is a ring of pixels
   blended with the background, which do not follow the gradient and would
   otherwise push the fit error over the threshold.  Image-border pixels count
   as boundary.  */
static gboolean is_interior_fg(const unsigned char *bits, unsigned width, unsigned height,
                               unsigned planes, at_color bg, unsigned x, unsigned y)
{
  const unsigned char *p;

  if (x == 0 || y == 0 || x + 1 >= width || y + 1 >= height)
    return FALSE;
  p = bits + ((gsize)y * width + x) * planes;
  return is_foreground(p, planes, bg) && is_foreground(p - planes, planes, bg) &&
         is_foreground(p + planes, planes, bg) &&
         is_foreground(p - (gsize)width * planes, planes, bg) &&
         is_foreground(p + (gsize)width * planes, planes, bg);
}

/* TRUE if any of (X,Y)'s eight neighbours is interior foreground, i.e. (X,Y)
   touches the solid body of a region.  The radial region detector uses it to
   tell a genuine antialiased edge pixel -- which rings the solid gradient
   region -- from detached foreground that merely happens to sit on the
   prediction-to-background colour segment: an unrelated thin mark, even one
   bridged to the region through a thread of low-coverage pixels, is not
   adjacent to the solid body and so is counted as foreign, not antialiasing. */
static gboolean touches_interior_fg(const unsigned char *bits, unsigned width, unsigned height,
                                    unsigned planes, at_color bg, unsigned x, unsigned y)
{
  int dx, dy;

  for (dy = -1; dy <= 1; dy++) {
    for (dx = -1; dx <= 1; dx++) {
      int nx = (int)x + dx, ny = (int)y + dy;
      if ((dx == 0 && dy == 0) || nx < 0 || ny < 0 || nx >= (int)width || ny >= (int)height)
        continue;
      if (is_interior_fg(bits, width, height, planes, bg, (unsigned)nx, (unsigned)ny))
        return TRUE;
    }
  }
  return FALSE;
}

/* Max-norm distance from colour P to the segment from A to B in colour space,
   all given as per-channel doubles.  Used to test whether a boundary pixel is
   a blend of the gradient prediction (A) and the background (B).  */
static double colour_seg_dist(const double P[3], const double A[3], const double B[3], unsigned nch)
{
  double ab2 = 0, apab = 0, t, d = 0;
  unsigned c;

  for (c = 0; c < nch; c++) {
    double ab = B[c] - A[c];
    ab2 += ab * ab;
    apab += (P[c] - A[c]) * ab;
  }
  t = (ab2 > 1e-9) ? apab / ab2 : 0.0;
  if (t < 0.0)
    t = 0.0;
  if (t > 1.0)
    t = 1.0;
  for (c = 0; c < nch; c++) {
    double e = fabs(P[c] - (A[c] + t * (B[c] - A[c])));
    if (e > d)
      d = e;
  }
  return d;
}

/* Foreground coverage of an antialiased pixel: how far it sits from the
   background B towards the fitted foreground colour F, as a fraction, by
   projecting it onto the segment B->F.  ~1 is solidly the gradient, ~0 is the
   background, and the 0.5 crossing is the geometric edge of the shape.  The
   result is not clamped; the caller compares it to 0.5.  Returns 0 where the
   gradient has no contrast with the background at this point (B == F), which
   cannot be told apart.  */
static double coverage(const double P[3], const double F[3], const double B[3], unsigned nch)
{
  double bf2 = 0, bpbf = 0;
  unsigned c;

  for (c = 0; c < nch; c++) {
    double bf = F[c] - B[c];
    bf2 += bf * bf;
    bpbf += (P[c] - B[c]) * bf;
  }
  return (bf2 > 1e-9) ? bpbf / bf2 : 0.0;
}

/* The dominant exact colour on the one-pixel image border, which the region
   detector takes as the background.  A flat canvas has one colour here; a busy
   border returns whichever is most common, and the plane fit then rejects the
   result unless the foreground it implies really is a gradient.  */
static at_color border_background(const unsigned char *bits, unsigned width, unsigned height,
                                  unsigned planes)
{
  GHashTable *hist = g_hash_table_new(g_direct_hash, g_direct_equal);
  guint32 best = 0;
  gsize best_count = 0;
  at_color bg = {0, 0, 0};
  unsigned x, y;
  GHashTableIter it;
  gpointer k, v;

  /* Visit only the perimeter -- the top and bottom rows and the left and right
     columns -- not the whole image, so this stays O(width + height) and needs
     no cancellation check.  */
  for (x = 0; x < width; x++) {
    unsigned cols[2] = {0, height - 1};
    unsigned i;
    for (i = 0; i < (height > 1 ? 2u : 1u); i++) {
      guint32 key = pack_pixel(bits + ((gsize)cols[i] * width + x) * planes, planes);
      gsize n =
          (gsize)GPOINTER_TO_SIZE(g_hash_table_lookup(hist, GSIZE_TO_POINTER((gsize)key))) + 1;
      g_hash_table_insert(hist, GSIZE_TO_POINTER((gsize)key), GSIZE_TO_POINTER(n));
    }
  }
  for (y = 1; y + 1 < height; y++) {
    unsigned rows[2] = {0, width - 1};
    unsigned i;
    for (i = 0; i < (width > 1 ? 2u : 1u); i++) {
      guint32 key = pack_pixel(bits + ((gsize)y * width + rows[i]) * planes, planes);
      gsize n =
          (gsize)GPOINTER_TO_SIZE(g_hash_table_lookup(hist, GSIZE_TO_POINTER((gsize)key))) + 1;
      g_hash_table_insert(hist, GSIZE_TO_POINTER((gsize)key), GSIZE_TO_POINTER(n));
    }
  }

  g_hash_table_iter_init(&it, hist);
  while (g_hash_table_iter_next(&it, &k, &v)) {
    gsize n = (gsize)GPOINTER_TO_SIZE(v);
    if (n > best_count) {
      best_count = n;
      best = (guint32)GPOINTER_TO_SIZE(k);
    }
  }
  g_hash_table_destroy(hist);

  if (planes == 1) {
    bg.r = bg.g = bg.b = (guint8)(best & 0xff);
  } else {
    bg.r = (guint8)((best >> 16) & 0xff);
    bg.g = (guint8)((best >> 8) & 0xff);
    bg.b = (guint8)(best & 0xff);
  }
  return bg;
}

gboolean detect_foreground_gradient(at_bitmap *bitmap, const at_color *avoid_bg,
                                    at_color *marker_out, at_gradient **grad_out,
                                    cancel_hook *cancel)
{
  unsigned width = AT_BITMAP_WIDTH(bitmap), height = AT_BITMAP_HEIGHT(bitmap);
  unsigned planes = AT_BITMAP_PLANES(bitmap);
  unsigned char *bits = AT_BITMAP_BITS(bitmap);
  gsize npix = (gsize)width * height;
  unsigned stride, nch = (planes == 1) ? 1 : 3, ch;
  at_color bg;
  gsize nfg = 0, nbg = 0;

  double Sxx = 0, Sxy = 0, Syy = 0, Sx = 0, Sy = 0, S1 = 0;
  double Svx[3] = {0, 0, 0}, Svy[3] = {0, 0, 0}, Sv[3] = {0, 0, 0};
  double coef[3][3];
  double sse[3] = {0, 0, 0};
  double dx = 0, dy = 0, dlen, best = -1.0;
  double cx, cy, tc, tmin = 0, tmax = 0;
  double p1x, p1y, p2x, p2y;
  unsigned nsamp = 0;
  gboolean enough_range = FALSE, have_t = FALSE;
  at_color c1, c2, marker;
  at_gradient *grad;

  *grad_out = NULL;
  if (planes != 1 && planes != 3)
    return FALSE;
  if (width < 2 || height < 2 || bits == NULL)
    return FALSE;

  bg = border_background(bits, width, height, planes);

  /* Count foreground and background pixels.  */
  for (unsigned y = 0; y < height; y++) {
    const unsigned char *row = bits + (gsize)y * width * planes;
    for (unsigned x = 0; x < width; x++) {
      if (is_foreground(row + (gsize)x * planes, planes, bg))
        nfg++;
      else
        nbg++;
    }
    if (cancel_after_steps(cancel, width))
      return FALSE;
  }
  if (nfg < GRADIENT_MIN_FG_PIXELS || (double)nfg < GRADIENT_MIN_FG_FRACTION * npix ||
      (double)nbg < GRADIENT_MIN_BG_FRACTION * npix)
    return FALSE;

  /* Sample the foreground on a grid dense enough to bound the work.  */
  stride = 1;
  while (npix / ((gsize)stride * stride) > GRADIENT_MAX_SAMPLES)
    stride++;

  for (unsigned y = 0; y < height; y += stride) {
    const unsigned char *row = bits + (gsize)y * width * planes;
    for (unsigned x = 0; x < width; x += stride) {
      const unsigned char *p = row + (gsize)x * planes;
      double fx = x, fy = y;
      if (!is_interior_fg(bits, width, height, planes, bg, x, y))
        continue;
      Sxx += fx * fx;
      Sxy += fx * fy;
      Syy += fy * fy;
      Sx += fx;
      Sy += fy;
      S1 += 1.0;
      for (ch = 0; ch < nch; ch++) {
        double val = p[planes == 1 ? 0 : ch];
        Svx[ch] += val * fx;
        Svy[ch] += val * fy;
        Sv[ch] += val;
      }
      nsamp++;
    }
  }
  if (nsamp < 6)
    return FALSE;

  for (ch = 0; ch < nch; ch++) {
    double b[3] = {Svx[ch], Svy[ch], Sv[ch]};
    if (!solve3(Sxx, Sxy, Sx, Syy, Sy, S1, b, coef[ch]))
      return FALSE;
  }

  for (ch = 0; ch < nch; ch++) {
    double mag = coef[ch][0] * coef[ch][0] + coef[ch][1] * coef[ch][1];
    if (mag > best) {
      best = mag;
      dx = coef[ch][0];
      dy = coef[ch][1];
    }
  }
  dlen = sqrt(dx * dx + dy * dy);
  if (dlen < 1e-9)
    return FALSE;
  dx /= dlen;
  dy /= dlen;

  /* A single linear gradient varies along one direction, so every channel's
     colour plane must tilt the same way.  If a channel's slope has a large
     component perpendicular to the chosen direction, the colour runs in two
     directions at once (say red across and blue down) and no one linear
     gradient represents it: the stops, read along a single line, would drop
     the other direction's ramp.  Leave that to normal tracing.  */
  {
    double dmag = sqrt(best); /* the dominant channel's slope magnitude */
    for (ch = 0; ch < nch; ch++) {
      double perp = fabs(-dy * coef[ch][0] + dx * coef[ch][1]);
      if (perp > 0.25 * dmag)
        return FALSE;
    }
  }

  /* Validate the whole foreground at full density (not the sampling grid,
     which can step over a thin feature), and find the gradient's span.  Every
     foreground pixel must match the gradient: an interior pixel must lie near
     the plane's prediction there, and a boundary pixel -- part of the
     antialiased edge ring, excluded from the fit -- near the segment from that
     prediction to the background.  Interior pixels that stray are foreign
     content the hard segmentation would erase (a divider or text over the
     gradient); a boundary that is mostly not blends is a contrasting frame.
     Reject either.  The span is taken over the whole foreground so the emitted
     gradient reaches the region edges even when the interior is a row or two. */
  cx = Sx / S1;
  cy = Sy / S1;
  tc = cx * dx + cy * dy;
  {
    double bgc[3] = {bg.r, bg.g, bg.b};
    gsize ninterior = 0, nboundary = 0, interior_foreign = 0, boundary_foreign = 0;
    gsize detached_foreign = 0;

    for (unsigned y = 0; y < height; y++) {
      const unsigned char *row = bits + (gsize)y * width * planes;
      for (unsigned x = 0; x < width; x++) {
        const unsigned char *p = row + (gsize)x * planes;
        double pred[3], px[3], t;
        gboolean interior, kept;
        if (!is_foreground(p, planes, bg))
          continue;
        for (ch = 0; ch < nch; ch++) {
          pred[ch] = coef[ch][0] * x + coef[ch][1] * y + coef[ch][2];
          px[ch] = p[planes == 1 ? 0 : ch];
        }
        interior = is_interior_fg(bits, width, height, planes, bg, x, y);
        kept = coverage(px, pred, bgc, nch) >= GRADIENT_COVERAGE;
        /* A foreground pixel the hard segmentation would ERASE (kept is false)
           that is neither the solid region nor part of its antialiased edge is
           a detached mark elsewhere on the canvas: it would simply vanish.  A
           thin one is too little area to trip the fractional boundary test and
           its colour may sit on the prediction-to-background segment, so count
           it against the absolute foreign budget and drop it (#604).  A pixel
           the segmentation RETAINS (kept) is not lost even if it does not touch
           the solid region -- a thin gradient feature of the shape's own colour,
           say -- so it stays in the span and is classified below; excluding it
           would clamp the gradient short of it and recolour it (#605 review). */
        if (!kept && !interior && !touches_interior_fg(bits, width, height, planes, bg, x, y)) {
          detached_foreign++;
          continue;
        }
        /* Span only the pixels that the mask will keep (>= half coverage), so
           the stops sit at the shape's real extent rather than at a stray
           barely-covered edge pixel.  */
        if (kept) {
          t = x * dx + y * dy;
          if (!have_t || t < tmin)
            tmin = t;
          if (!have_t || t > tmax)
            tmax = t;
          have_t = TRUE;
        }
        if (interior) {
          double dmax = 0;
          ninterior++;
          for (ch = 0; ch < nch; ch++) {
            double e = pred[ch] - px[ch];
            sse[ch] += e * e;
            if (fabs(e) > dmax)
              dmax = fabs(e);
          }
          if (dmax > GRADIENT_FOREIGN_TOL)
            interior_foreign++;
        } else {
          nboundary++;
          if (colour_seg_dist(px, pred, bgc, nch) > GRADIENT_BLEND_TOL)
            boundary_foreign++;
        }
      }
      if (cancel_after_steps(cancel, width))
        return FALSE;
    }
    if (ninterior < 6 || !have_t)
      return FALSE;
    for (ch = 0; ch < nch; ch++)
      if (sqrt(sse[ch] / ninterior) > GRADIENT_MAX_RMS)
        return FALSE;
    if (interior_foreign + detached_foreign > GRADIENT_MAX_INTERIOR_FOREIGN)
      return FALSE;
    if (nboundary > 0 && (double)boundary_foreign > GRADIENT_MAX_BOUNDARY_FOREIGN * nboundary)
      return FALSE;
  }

  /* Endpoints on the line through the foreground centroid, so an axis-aligned
     gradient keeps an axis-aligned line (as in the whole-image detector).  */
  p1x = cx + dx * (tmin - tc);
  p1y = cy + dy * (tmin - tc);
  p2x = cx + dx * (tmax - tc);
  p2y = cy + dy * (tmax - tc);

  {
    guint8 rgb1[3], rgb2[3];
    for (ch = 0; ch < 3; ch++) {
      unsigned sc = (nch == 1) ? 0 : ch;
      double v1 = coef[sc][0] * p1x + coef[sc][1] * p1y + coef[sc][2];
      double v2 = coef[sc][0] * p2x + coef[sc][1] * p2y + coef[sc][2];
      rgb1[ch] = clamp_u8(v1);
      rgb2[ch] = clamp_u8(v2);
      if (fabs(v1 - v2) >= GRADIENT_MIN_RANGE)
        enough_range = TRUE;
    }
    if (!enough_range)
      return FALSE;
    c1.r = rgb1[0];
    c1.g = rgb1[1];
    c1.b = rgb1[2];
    c2.r = rgb2[0];
    c2.g = rgb2[1];
    c2.b = rgb2[2];
  }

  /* If the gradient line passes within GRADIENT_BG_TOL of the background
     colour somewhere along its run, the colour-distance classification above
     flags that middle band as background and splits the region in two, leaving
     a flat background-coloured seam across the gradient.  Leave such a gradient
     to normal tracing; separating it cleanly needs the connected-region
     growing still open on issue #440, not a background-distance threshold.
     It straddles the background when some t in [0,1] puts the stop colour
     colour(t) = c1 + t(c2 - c1) within the tolerance of the background in
     every channel.  */
  {
    guint8 a[3] = {c1.r, c1.g, c1.b}, bb[3] = {c2.r, c2.g, c2.b};
    guint8 bgc[3] = {bg.r, bg.g, bg.b};
    double lo = 0.0, hi = 1.0;
    gboolean straddles = TRUE;

    for (ch = 0; ch < nch; ch++) {
      double d = (double)bb[ch] - a[ch];
      if (fabs(d) < 1e-9) {
        /* This channel is constant; it is near the background everywhere or
           nowhere.  */
        if (abs((int)a[ch] - (int)bgc[ch]) > GRADIENT_BG_TOL) {
          straddles = FALSE;
          break;
        }
      } else {
        double t0 = (bgc[ch] - GRADIENT_BG_TOL - a[ch]) / d;
        double t1 = (bgc[ch] + GRADIENT_BG_TOL - a[ch]) / d;
        if (t0 > t1) {
          double tmp = t0;
          t0 = t1;
          t1 = tmp;
        }
        if (t0 > lo)
          lo = t0;
        if (t1 < hi)
          hi = t1;
        if (lo > hi) {
          straddles = FALSE;
          break;
        }
      }
    }
    if (straddles)
      return FALSE;
  }

  /* The region's flat placeholder colour, the mid of the two stops.  The
     gradient fill overrides it on output, so it only has to be distinct both
     from the detected background and from any background colour the caller
     excluded with -background-color (AVOID_BG): the tracer must keep the
     region as its own outline, and find_outline_pixels() drops every pixel of
     the caller's background colour, so a marker equal to it would make the
     whole region vanish.  Nudge until it differs from both.  */
  marker.r = (guint8)(((unsigned)c1.r + c2.r) / 2);
  marker.g = (guint8)(((unsigned)c1.g + c2.g) / 2);
  marker.b = (guint8)(((unsigned)c1.b + c2.b) / 2);
  {
    unsigned tries = 0;
    while (tries++ < 256 && ((marker.r == bg.r && marker.g == bg.g && marker.b == bg.b) ||
                             (avoid_bg != NULL && marker.r == avoid_bg->r &&
                              marker.g == avoid_bg->g && marker.b == avoid_bg->b))) {
      marker.r = (guint8)((marker.r + 17u) & 0xffu);
      if (planes == 1)
        marker.g = marker.b = marker.r;
    }
  }

  /* Hard-segment the image: a pixel at least half covered by the gradient
     becomes the marker, everything else the exact background colour.  Coverage
     places the edge at the antialiased boundary's 50% line; classifying by the
     looser is_foreground() distance would pull barely-covered edge pixels in
     and grow the shape outward by about a pixel.  */
  {
    double bgc[3] = {bg.r, bg.g, bg.b};
    for (unsigned y = 0; y < height; y++) {
      unsigned char *row = bits + (gsize)y * width * planes;
      for (unsigned x = 0; x < width; x++) {
        unsigned char *p = row + (gsize)x * planes;
        at_color c = bg;
        if (is_foreground(p, planes, bg)) {
          double pred[3], px[3];
          for (ch = 0; ch < nch; ch++) {
            pred[ch] = coef[ch][0] * x + coef[ch][1] * y + coef[ch][2];
            px[ch] = p[planes == 1 ? 0 : ch];
          }
          if (coverage(px, pred, bgc, nch) >= GRADIENT_COVERAGE)
            c = marker;
        }
        if (planes == 1) {
          p[0] = c.r;
        } else {
          p[0] = c.r;
          p[1] = c.g;
          p[2] = c.b;
        }
      }
      if (cancel_after_steps(cancel, width))
        return FALSE;
    }
  }

  /* The fit works in pixel-index coordinates -- pixel (x, y) sampled at the
     point (x, y) -- but the traced outline is in pixel-edge coordinates, where
     that pixel's centre is (x + 0.5, y + 0.5) (see pxl-outline.c).  Shift both
     endpoints half a pixel into the outline's frame before the y flip, so the
     stops sit on the pixel centres they were read from.  Without it a short
     region (a few pixels across) saturates half a stop early.  The stop colours
     were taken from the unshifted endpoints above, so only the positions move. */
  grad = g_new(at_gradient, 1);
  grad->type = AT_GRADIENT_LINEAR;
  grad->radius = 0.0f;
  grad->p1.x = snap(p1x + 0.5);
  grad->p1.y = snap(height - (p1y + 0.5));
  grad->p1.z = 0.0f;
  grad->p2.x = snap(p2x + 0.5);
  grad->p2.y = snap(height - (p2y + 0.5));
  grad->p2.z = 0.0f;
  grad->n_stops = 2;
  grad->stops = g_new(at_gradient_stop, 2);
  grad->stops[0].offset = 0.0f;
  grad->stops[0].color = c1;
  grad->stops[1].offset = 1.0f;
  grad->stops[1].color = c2;

  *marker_out = marker;
  *grad_out = grad;
  return TRUE;
}

gboolean detect_foreground_radial_gradient(at_bitmap *bitmap, const at_color *avoid_bg,
                                           at_color *marker_out, at_gradient **grad_out,
                                           cancel_hook *cancel)
{
  unsigned width = AT_BITMAP_WIDTH(bitmap), height = AT_BITMAP_HEIGHT(bitmap);
  unsigned planes = AT_BITMAP_PLANES(bitmap);
  unsigned char *bits = AT_BITMAP_BITS(bitmap);
  gsize npix = (gsize)width * height;
  unsigned stride, nch = (planes == 1) ? 1 : 3, ch;
  gsize nfg = 0, nbg = 0;
  int bbminx = 0, bbminy = 0, bbmaxx = 0, bbmaxy = 0;
  gboolean have_bb = FALSE;

  /* Centre = least-squares intersection of the colour-gradient lines.  */
  double m00 = 0, m01 = 0, m11 = 0, r0 = 0, r1 = 0, cen[2], cx, cy;
  unsigned ncentre = 0;

  /* Ring colours and the clamped ramp fit.  */
  double rspan = 0, cc[3] = {0, 0, 0}, co[3] = {0, 0, 0}, dir[3] = {0, 0, 0}, dd = 0;
  double ncc = 0, nco = 0, a[3] = {0, 0, 0}, b[3] = {0, 0, 0}, bestb = 0, R = 0;
  guint8 cc1[3], cc2[3];
  gboolean enough_range = FALSE;
  at_color bg, c1, c2, marker;
  at_gradient *grad;

  *grad_out = NULL;
  if (planes != 1 && planes != 3)
    return FALSE;
  if (width < 3 || height < 3 || bits == NULL)
    return FALSE;

  bg = border_background(bits, width, height, planes);

  /* Count foreground and background and the foreground bounding box.  */
  for (unsigned y = 0; y < height; y++) {
    const unsigned char *row = bits + (gsize)y * width * planes;
    for (unsigned x = 0; x < width; x++) {
      if (is_foreground(row + (gsize)x * planes, planes, bg)) {
        nfg++;
        if (!have_bb) {
          bbminx = bbmaxx = (int)x;
          bbminy = bbmaxy = (int)y;
          have_bb = TRUE;
        } else {
          if ((int)x < bbminx)
            bbminx = (int)x;
          if ((int)x > bbmaxx)
            bbmaxx = (int)x;
          if ((int)y < bbminy)
            bbminy = (int)y;
          if ((int)y > bbmaxy)
            bbmaxy = (int)y;
        }
      } else {
        nbg++;
      }
    }
    if (cancel_after_steps(cancel, width))
      return FALSE;
  }
  if (nfg < GRADIENT_MIN_FG_PIXELS || (double)nfg < GRADIENT_MIN_FG_FRACTION * npix ||
      (double)nbg < GRADIENT_MIN_BG_FRACTION * npix)
    return FALSE;

  stride = 1;
  while (npix / ((gsize)stride * stride) > GRADIENT_MAX_SAMPLES)
    stride++;

  /* The centre, as the whole-image radial detector finds it, but restricted to
     interior foreground pixels so the central differences never straddle the
     region's edge into the background (that step is not part of the gradient
     and would drag the estimate toward the rim).  */
  for (unsigned y = stride; y + stride < height; y += stride) {
    for (unsigned x = stride; x + stride < width; x += stride) {
      double gx = 0, gy = 0, gmag = 0, inv, ux, uy, w, px = x, py = y;
      if (!is_interior_fg(bits, width, height, planes, bg, x, y))
        continue;
      for (ch = 0; ch < nch; ch++) {
        unsigned c = planes == 1 ? 0 : ch;
        const unsigned char *rp = bits + ((gsize)y * width + x) * planes;
        double ex = (double)rp[c + planes] - rp[c - (ptrdiff_t)planes];
        double ey = (double)rp[c + (gsize)planes * width] - rp[c - (ptrdiff_t)planes * width];
        double mag = ex * ex + ey * ey;
        if (mag > gmag) {
          gmag = mag;
          gx = ex;
          gy = ey;
        }
      }
      if (gmag < 1e-9)
        continue;
      inv = 1.0 / sqrt(gmag);
      ux = gx * inv;
      uy = gy * inv;
      w = sqrt(gmag);
      m00 += w * (1 - ux * ux);
      m01 += w * (-ux * uy);
      m11 += w * (1 - uy * uy);
      r0 += w * ((1 - ux * ux) * px + (-ux * uy) * py);
      r1 += w * ((-ux * uy) * px + (1 - uy * uy) * py);
      ncentre++;
    }
    if (cancel_after_steps(cancel, width))
      return FALSE;
  }
  if (ncentre < 16)
    return FALSE;
  if (!solve2(m00, m01, m11, r0, r1, cen))
    return FALSE; /* parallel gradients: a linear region, not radial */
  cx = cen[0];
  cy = cen[1];
  /* A radial fill's centre lies inside its region.  */
  if (cx < bbminx || cx > bbmaxx || cy < bbminy || cy > bbmaxy)
    return FALSE;

  /* The region's radius, used to normalise radii and as the ramp's outer end:
     the farthest foreground pixel from the centre.  Detached foreground
     elsewhere would stretch this out, but the validation below rejects a fit
     with such content (it is not adjacent to the solid region), and the error
     gate rejects one whose radius the stray content inflated, so in an accepted
     fit this is the region's own radius.  */
  for (unsigned y = 0; y < height; y++) {
    const unsigned char *row = bits + (gsize)y * width * planes;
    for (unsigned x = 0; x < width; x++) {
      if (is_foreground(row + (gsize)x * planes, planes, bg)) {
        double r = sqrt((x - cx) * (x - cx) + (y - cy) * (y - cy));
        if (r > rspan)
          rspan = r;
      }
    }
    if (cancel_after_steps(cancel, width))
      return FALSE;
  }
  if (rspan < 2)
    return FALSE;

  /* Inner- and outer-ring mean colours over interior foreground (the
     background is excluded, unlike the whole-image detector's full-frame
     rings).  */
  for (unsigned y = 0; y < height; y += stride) {
    for (unsigned x = 0; x < width; x += stride) {
      double r, *acc;
      const unsigned char *p;
      if (!is_interior_fg(bits, width, height, planes, bg, x, y))
        continue;
      r = sqrt((x - cx) * (x - cx) + (y - cy) * (y - cy)) / rspan;
      acc = (r <= 0.12) ? cc : (r >= 0.88) ? co : NULL;
      if (!acc)
        continue;
      p = bits + ((gsize)y * width + x) * planes;
      for (ch = 0; ch < nch; ch++)
        acc[ch] += p[planes == 1 ? 0 : ch];
      if (acc == cc)
        ncc += 1.0;
      else
        nco += 1.0;
    }
    if (cancel_after_steps(cancel, width))
      return FALSE;
  }
  if (ncc < 1 || nco < 1)
    return FALSE;
  for (ch = 0; ch < nch; ch++) {
    cc[ch] /= ncc;
    co[ch] /= nco;
    dir[ch] = co[ch] - cc[ch];
    dd += dir[ch] * dir[ch];
    if (fabs(dir[ch]) >= GRADIENT_MIN_RANGE)
      enough_range = TRUE;
  }
  if (!enough_range || dd < 1e-9)
    return FALSE;

  /* Fit each channel's colour as a + b*rn (rn = r/rspan) over the interior
     foreground pixels still interpolating.  The ring colours CC and CO give the
     centre->rim direction that picks those pixels; CO is NOT used as the rim
     colour, because a disc whose ramp runs to its boundary has no flat rim and
     CO would then be a mid-ramp colour, cutting the gradient short of the edge.
     Instead the ramp is run out to the region's radius R = rspan and the rim
     stop is read off the fitted line there.  A disc with a genuine flat rim
     plateau is fit less well by this single ramp and, if its error exceeds the
     threshold below, falls back to normal tracing rather than being drawn with
     an overshot rim.  */
  {
    double Srr = 0, Sr = 0, Sn = 0, Sv[3] = {0, 0, 0}, Svr[3] = {0, 0, 0};
    for (unsigned y = 0; y < height; y += stride) {
      for (unsigned x = 0; x < width; x += stride) {
        double rn, t = 0;
        const unsigned char *p;
        if (!is_interior_fg(bits, width, height, planes, bg, x, y))
          continue;
        p = bits + ((gsize)y * width + x) * planes;
        rn = sqrt((x - cx) * (x - cx) + (y - cy) * (y - cy)) / rspan;
        for (ch = 0; ch < nch; ch++)
          t += (p[planes == 1 ? 0 : ch] - cc[ch]) * dir[ch];
        t /= dd;
        if (t <= 0.05 || t >= 0.95)
          continue;
        Srr += rn * rn;
        Sr += rn;
        Sn += 1.0;
        for (ch = 0; ch < nch; ch++) {
          double v = p[planes == 1 ? 0 : ch];
          Sv[ch] += v;
          Svr[ch] += v * rn;
        }
      }
      if (cancel_after_steps(cancel, width))
        return FALSE;
    }
    if (Sn < 6)
      return FALSE;
    for (ch = 0; ch < nch; ch++) {
      double sol[2];
      if (!solve2(Srr, Sr, Sn, Svr[ch], Sv[ch], sol))
        return FALSE;
      b[ch] = sol[0] / rspan;
      a[ch] = sol[1];
      if (fabs(b[ch]) > fabs(bestb))
        bestb = b[ch];
    }
    if (fabs(bestb) < 1e-9)
      return FALSE; /* no real ramp */
  }
  R = rspan; /* the region's radius: the ramp runs from the centre to the edge */

  for (ch = 0; ch < nch; ch++) {
    cc1[ch] = clamp_u8(a[ch]);
    cc2[ch] = clamp_u8(a[ch] + b[ch] * R);
  }
  c1.r = cc1[0];
  c1.g = cc1[nch == 1 ? 0 : 1];
  c1.b = cc1[nch == 1 ? 0 : 2];
  c2.r = cc2[0];
  c2.g = cc2[nch == 1 ? 0 : 1];
  c2.b = cc2[nch == 1 ? 0 : 2];

  /* Validate the whole foreground at full density against the EMITTED clamped
     radial model colour(r) = c1 + min(r/R, 1) (c2 - c1): an interior pixel must
     lie near its prediction, a boundary pixel near the segment from that
     prediction to the background.  Interior pixels that stray are foreign
     content (a face drawn over the sphere); a boundary mostly not blends is a
     contrasting frame.  Reject either, with the same gates as the linear region
     detector.  */
  {
    double bgc[3] = {bg.r, bg.g, bg.b};
    double sse[3] = {0, 0, 0};
    gsize ninterior = 0, nboundary = 0, interior_foreign = 0, boundary_foreign = 0;
    gsize detached_foreign = 0;

    for (unsigned y = 0; y < height; y++) {
      const unsigned char *row = bits + (gsize)y * width * planes;
      for (unsigned x = 0; x < width; x++) {
        const unsigned char *p = row + (gsize)x * planes;
        double pred[3], px[3], r, f;
        if (!is_foreground(p, planes, bg))
          continue;
        r = sqrt((x - cx) * (x - cx) + (y - cy) * (y - cy));
        f = r / R;
        if (f > 1)
          f = 1;
        for (ch = 0; ch < nch; ch++) {
          pred[ch] = (double)cc1[ch] + f * ((double)cc2[ch] - cc1[ch]);
          px[ch] = p[planes == 1 ? 0 : ch];
        }
        if (is_interior_fg(bits, width, height, planes, bg, x, y)) {
          double dmax = 0;
          ninterior++;
          for (ch = 0; ch < nch; ch++) {
            double e = pred[ch] - px[ch];
            sse[ch] += e * e;
            if (fabs(e) > dmax)
              dmax = fabs(e);
          }
          if (dmax > GRADIENT_FOREIGN_TOL)
            interior_foreign++;
        } else if (!touches_interior_fg(bits, width, height, planes, bg, x, y)) {
          /* Foreground not touching the solid region: a detached mark, which
             the hard segmentation would erase.  A thin one is too little area
             for the fractional boundary test, so count it against the absolute
             foreign budget, as the interior does.  */
          detached_foreign++;
        } else {
          nboundary++;
          if (colour_seg_dist(px, pred, bgc, nch) > GRADIENT_BLEND_TOL)
            boundary_foreign++;
        }
      }
      if (cancel_after_steps(cancel, width))
        return FALSE;
    }
    if (ninterior < 6)
      return FALSE;
    for (ch = 0; ch < nch; ch++)
      if (sqrt(sse[ch] / ninterior) > GRADIENT_MAX_RMS)
        return FALSE;
    if (interior_foreign + detached_foreign > GRADIENT_MAX_INTERIOR_FOREIGN)
      return FALSE;
    if (nboundary > 0 && (double)boundary_foreign > GRADIENT_MAX_BOUNDARY_FOREIGN * nboundary)
      return FALSE;
  }

  /* If the ramp passes within tolerance of the background colour somewhere in
     [0, 1], the colour-distance classification flags that ring as background
     and splits the region; leave it to normal tracing (as the linear detector
     does).  */
  {
    guint8 av[3] = {c1.r, c1.g, c1.b}, bv[3] = {c2.r, c2.g, c2.b};
    guint8 bgc[3] = {bg.r, bg.g, bg.b};
    double lo = 0.0, hi = 1.0;
    gboolean straddles = TRUE;

    for (ch = 0; ch < nch; ch++) {
      double d = (double)bv[ch] - av[ch];
      if (fabs(d) < 1e-9) {
        if (abs((int)av[ch] - (int)bgc[ch]) > GRADIENT_BG_TOL) {
          straddles = FALSE;
          break;
        }
      } else {
        double t0 = (bgc[ch] - GRADIENT_BG_TOL - av[ch]) / d;
        double t1 = (bgc[ch] + GRADIENT_BG_TOL - av[ch]) / d;
        if (t0 > t1) {
          double tmp = t0;
          t0 = t1;
          t1 = tmp;
        }
        if (t0 > lo)
          lo = t0;
        if (t1 < hi)
          hi = t1;
        if (lo > hi) {
          straddles = FALSE;
          break;
        }
      }
    }
    if (straddles)
      return FALSE;
  }

  /* The region's flat placeholder colour, distinct from both backgrounds (see
     detect_foreground_gradient()).  */
  marker.r = (guint8)(((unsigned)c1.r + c2.r) / 2);
  marker.g = (guint8)(((unsigned)c1.g + c2.g) / 2);
  marker.b = (guint8)(((unsigned)c1.b + c2.b) / 2);
  {
    unsigned tries = 0;
    while (tries++ < 256 && ((marker.r == bg.r && marker.g == bg.g && marker.b == bg.b) ||
                             (avoid_bg != NULL && marker.r == avoid_bg->r &&
                              marker.g == avoid_bg->g && marker.b == avoid_bg->b))) {
      marker.r = (guint8)((marker.r + 17u) & 0xffu);
      if (planes == 1)
        marker.g = marker.b = marker.r;
    }
  }

  /* Hard-segment: a foreground pixel at least half covered by the gradient (by
     its distance from the background toward the radial prediction there) becomes
     the marker, the rest the exact background.  */
  {
    double bgc[3] = {bg.r, bg.g, bg.b};
    for (unsigned y = 0; y < height; y++) {
      unsigned char *row = bits + (gsize)y * width * planes;
      for (unsigned x = 0; x < width; x++) {
        unsigned char *p = row + (gsize)x * planes;
        at_color c = bg;
        if (is_foreground(p, planes, bg)) {
          double pred[3], px[3], r = sqrt((x - cx) * (x - cx) + (y - cy) * (y - cy));
          double f = r / R;
          if (f > 1)
            f = 1;
          for (ch = 0; ch < nch; ch++) {
            pred[ch] = (double)cc1[ch] + f * ((double)cc2[ch] - cc1[ch]);
            px[ch] = p[planes == 1 ? 0 : ch];
          }
          if (coverage(px, pred, bgc, nch) >= GRADIENT_COVERAGE)
            c = marker;
        }
        if (planes == 1) {
          p[0] = c.r;
        } else {
          p[0] = c.r;
          p[1] = c.g;
          p[2] = c.b;
        }
      }
      if (cancel_after_steps(cancel, width))
        return FALSE;
    }
  }

  /* Centre into the outline's pixel-edge frame (+0.5, y flipped), as the linear
     region detector shifts its endpoints; the radius is a length and does not
     move.  */
  grad = g_new(at_gradient, 1);
  grad->type = AT_GRADIENT_RADIAL;
  grad->radius = (gfloat)R;
  grad->p1.x = snap(cx + 0.5);
  grad->p1.y = snap(height - (cy + 0.5));
  grad->p1.z = 0.0f;
  grad->p2 = grad->p1; /* focal point at the centre */
  grad->n_stops = 2;
  grad->stops = g_new(at_gradient_stop, 2);
  grad->stops[0].offset = 0.0f;
  grad->stops[0].color = c1;
  grad->stops[1].offset = 1.0f;
  grad->stops[1].color = c2;

  *marker_out = marker;
  *grad_out = grad;
  return TRUE;
}

void attach_region_gradient(at_splines_type *splines, const at_color *marker,
                            const at_gradient *grad)
{
  unsigned i;

  for (i = 0; i < SPLINE_LIST_ARRAY_LENGTH(*splines); i++) {
    spline_list_type *list = &SPLINE_LIST_ARRAY_ELT(*splines, i);
    at_gradient *dup;

    if (list->gradient != NULL || !at_color_equal(&list->color, marker))
      continue;
    dup = g_new(at_gradient, 1);
    *dup = *grad;
    dup->stops = g_new(at_gradient_stop, grad->n_stops);
    memcpy(dup->stops, grad->stops, grad->n_stops * sizeof(at_gradient_stop));
    list->gradient = dup;
  }
}

/* Bitwise equality of two coordinates, so gradient grouping does not compare
   floats with ==; a gradient is grouped only with an exact match (a copy, or a
   caller passing the same values), for which bit equality is what we want.  */
static gboolean coord_equal(at_real_coord a, at_real_coord b)
{
  return memcmp(&a, &b, sizeof a) == 0;
}

gboolean at_gradient_equal(const at_gradient *a, const at_gradient *b)
{
  unsigned s;

  if (a == b)
    return TRUE;
  if (a == NULL || b == NULL)
    return FALSE;
  if (a->type != b->type || a->n_stops != b->n_stops || !coord_equal(a->p1, b->p1) ||
      !coord_equal(a->p2, b->p2))
    return FALSE;
  if (a->type == AT_GRADIENT_RADIAL && memcmp(&a->radius, &b->radius, sizeof a->radius) != 0)
    return FALSE;
  for (s = 0; s < a->n_stops; s++) {
    gfloat oa = a->stops[s].offset, ob = b->stops[s].offset;
    if (memcmp(&oa, &ob, sizeof oa) != 0 || !at_color_equal(&a->stops[s].color, &b->stops[s].color))
      return FALSE;
  }
  return TRUE;
}

gboolean at_gradient_fill_leads(const at_splines_type *shape, unsigned i, gboolean centerline)
{
  spline_list_type list = SPLINE_LIST_ARRAY_ELT(*shape, i), prev;

  /* Only a closed gradient fill leads such a path; an open or centerline
     outline is stroked, not gradient-filled.  */
  if (list.gradient == NULL || centerline || list.open)
    return FALSE;
  if (i == 0)
    return TRUE;
  prev = SPLINE_LIST_ARRAY_ELT(*shape, i - 1);
  if (prev.gradient == NULL || prev.open)
    return TRUE;
  return !at_color_equal(&prev.color, &list.color) ||
         !at_gradient_equal(prev.gradient, list.gradient);
}

/* Append a /FunctionType 2 exponential (linear, N=1) PDF/PostScript function
   that runs from colour A to colour B over its whole domain.  */
static void append_stop_function(GString *s, at_color a, at_color b)
{
  g_string_append_printf(
      s, "<< /FunctionType 2 /Domain [0 1] /C0 [%g %g %g] /C1 [%g %g %g] /N 1 >>", a.r / 255.0,
      a.g / 255.0, a.b / 255.0, b.r / 255.0, b.g / 255.0, b.b / 255.0);
}

GString *at_gradient_shading_dict(const at_gradient *gradient)
{
  GString *s = g_string_new(NULL);
  unsigned i;

  if (gradient->type == AT_GRADIENT_RADIAL)
    /* ShadingType 3 interpolates between two circles: the focal point P2 with
       radius 0 at offset 0, and the circle centred on P1 with RADIUS at offset
       1.  */
    g_string_append_printf(s,
                           "<< /ShadingType 3 /ColorSpace /DeviceRGB "
                           "/Coords [%g %g 0 %g %g %g] /Function ",
                           gradient->p2.x, gradient->p2.y, gradient->p1.x, gradient->p1.y,
                           gradient->radius);
  else
    g_string_append_printf(
        s, "<< /ShadingType 2 /ColorSpace /DeviceRGB /Coords [%g %g %g %g] /Function ",
        gradient->p1.x, gradient->p1.y, gradient->p2.x, gradient->p2.y);

  if (gradient->n_stops <= 2) {
    /* One exponential function interpolates the two end colours.  */
    at_color a = gradient->stops[0].color;
    at_color b = gradient->stops[gradient->n_stops > 1 ? 1 : 0].color;
    append_stop_function(s, a, b);
  } else {
    /* A stitching function joins one exponential per pair of stops, split at
       the interior stop offsets.  */
    g_string_append(s, "<< /FunctionType 3 /Domain [0 1] /Functions [");
    for (i = 0; i + 1 < gradient->n_stops; i++)
      append_stop_function(s, gradient->stops[i].color, gradient->stops[i + 1].color);
    g_string_append(s, "] /Bounds [");
    for (i = 1; i + 1 < gradient->n_stops; i++)
      g_string_append_printf(s, "%g ", gradient->stops[i].offset);
    g_string_append(s, "] /Encode [");
    for (i = 0; i + 1 < gradient->n_stops; i++)
      g_string_append(s, "0 1 ");
    g_string_append(s, "] >>");
  }

  g_string_append(s, " /Extend [true true] >>");
  return s;
}
