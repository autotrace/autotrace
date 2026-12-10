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
#include "color.h"
#include <glib.h>
#include <math.h>

/* A good linear gradient fits a plane to within this RMS error per channel
   (0..255).  Anything noisier is treated as not a gradient.  */
#define GRADIENT_MAX_RMS 6.0

/* The colour must change by at least this much (0..255) across the image in
   at least one channel, or there is no gradient worth writing.  */
#define GRADIENT_MIN_RANGE 24.0

/* Cap the number of sampled pixels so a huge image stays cheap to test.  */
#define GRADIENT_MAX_SAMPLES 60000u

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

at_splines_type *detect_image_gradient(at_bitmap *bitmap, fitting_opts_type *fitting_opts)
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

  for (unsigned y = 0; y < height; y += stride) {
    for (unsigned x = 0; x < width; x += stride) {
      const unsigned char *p = bits + ((gsize)y * width + x) * planes;
      for (ch = 0; ch < nch; ch++) {
        double pred = coef[ch][0] * x + coef[ch][1] * y + coef[ch][2];
        double e = pred - p[planes == 1 ? 0 : ch];
        sse[ch] += e * e;
      }
    }
  }
  for (ch = 0; ch < nch; ch++) {
    double rms = sqrt(sse[ch] / nsamp);
    if (rms > GRADIENT_MAX_RMS)
      return NULL;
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
  splines->width = (unsigned short)width;
  splines->height = (unsigned short)height;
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
