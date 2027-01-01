/*
 * SPDX-FileCopyrightText: © 2026 AutoTrace contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* arc.c: recognise circles and ellipses in a fitted outline (issue #349).

   After the fitter has produced its splines, a closed outline that is
   really a circle or an ellipse comes out as a ring of cubic Beziers.
   recognize_arcs() fits a circle, then an ellipse, to points sampled
   along the ring; if one lies within a conservative tolerance of every
   sample, the whole ring is replaced by a single arc spline.

   An arc spline does not hold Bezier control points.  Its point array is
   packed instead:

     AT_CIRCLETYPE:  v[0]   = centre (x, y)
                     v[1].x = radius
     AT_ELLIPSETYPE: v[0]   = centre (x, y)
                     v[1]   = (semi-axis rx, semi-axis ry)
                     v[2].x = rotation of the rx axis from +x, in radians,
                              counter-clockwise in model (y-up) coordinates

   The degree values are the long-standing placeholders in the public enum
   (autotrace.h).  A writer that cannot express an arc never sees one: the
   library flattens every arc spline back to four cubic Beziers for it (see
   flatten_arc()), so only an arc-aware writer such as SVG need read the
   packing.

   The circle fit is Kasa's algebraic least squares; the ellipse fit is the
   numerically stable direct method of Halir and Flusser, "Numerically
   Stable Direct Least Squares Fitting of Ellipses" (1998).  Both are
   textbook methods, implemented here from their description. */

#include "arc.h"
#include "spline.h"
#include "autotrace-private.h"
#include <glib.h>
#include <math.h>

/* An arc must be at least this many pixels across (semi-minor axis, or
   radius), so that specks and tiny features are left as traced. */
#define ARC_MIN_RADIUS 3.0
/* Reject an ellipse whose axes differ by more than this ratio: it is
   effectively a line, where the fit is ill-conditioned. */
#define ARC_MAX_AXIS_RATIO 8.0
/* Samples taken along each spline of the ring. */
#define ARC_SAMPLES_PER_SPLINE 4

/* The largest residual, in pixels, that a sampled point may sit from the
   fitted arc.  Scaled gently with the arc's size, because a bigger arc
   quantised onto the pixel grid wanders a little further, but kept tight
   at both ends to avoid snapping a shape that only looks round. */
static double arc_tolerance(double radius)
{
  double tol = 0.02 * radius;
  if (tol < 1.0)
    tol = 1.0;
  if (tol > 2.5)
    tol = 2.5;
  return tol;
}

gboolean spline_is_arc(spline_type s)
{
  return SPLINE_DEGREE(s) == CIRCLETYPE || SPLINE_DEGREE(s) == ELLIPSETYPE;
}

/* A point on the cubic Bezier through V[0..3] at parameter T.  Every
   fitted spline, line or cubic, stores its endpoints in v[0] and v[3];
   a line has v[1]==v[0] and v[2]==v[3] (fit_with_line()), so treating it
   as a cubic samples the straight segment exactly. */
static void bezier_point(spline_type s, double t, double *x, double *y)
{
  double mt = 1.0 - t;
  double a = mt * mt * mt;
  double b = 3.0 * mt * mt * t;
  double c = 3.0 * mt * t * t;
  double d = t * t * t;
  *x = a * s.v[0].x + b * s.v[1].x + c * s.v[2].x + d * s.v[3].x;
  *y = a * s.v[0].y + b * s.v[1].y + c * s.v[2].y + d * s.v[3].y;
}

/* Solve the 3x3 system A x = rhs by Gaussian elimination with partial
   pivoting.  A and rhs are overwritten.  Returns FALSE if singular. */
static gboolean solve3(double A[3][3], double rhs[3], double x[3])
{
  int i, j, k;
  for (i = 0; i < 3; i++) {
    int piv = i;
    for (j = i + 1; j < 3; j++)
      if (fabs(A[j][i]) > fabs(A[piv][i]))
        piv = j;
    if (fabs(A[piv][i]) < 1e-12)
      return FALSE;
    if (piv != i) {
      for (k = 0; k < 3; k++) {
        double t = A[i][k];
        A[i][k] = A[piv][k];
        A[piv][k] = t;
      }
      double t = rhs[i];
      rhs[i] = rhs[piv];
      rhs[piv] = t;
    }
    for (j = i + 1; j < 3; j++) {
      double f = A[j][i] / A[i][i];
      for (k = i; k < 3; k++)
        A[j][k] -= f * A[i][k];
      rhs[j] -= f * rhs[i];
    }
  }
  for (i = 2; i >= 0; i--) {
    double s = rhs[i];
    for (j = i + 1; j < 3; j++)
      s -= A[i][j] * x[j];
    x[i] = s / A[i][i];
  }
  return TRUE;
}

/* The real roots of the cubic lambda^3 + c2 lambda^2 + c1 lambda + c0 = 0.
   Returns how many (1 or 3) and writes them to ROOT. */
static int cubic_real_roots(double c2, double c1, double c0, double root[3])
{
  /* Depress to t^3 + p t + q = 0 with lambda = t - c2/3. */
  double shift = c2 / 3.0;
  double p = c1 - c2 * c2 / 3.0;
  double q = 2.0 * c2 * c2 * c2 / 27.0 - c2 * c1 / 3.0 + c0;
  double disc = q * q / 4.0 + p * p * p / 27.0;

  if (disc > 1e-18) {
    double sq = sqrt(disc);
    double u = cbrt(-q / 2.0 + sq);
    double v = cbrt(-q / 2.0 - sq);
    root[0] = u + v - shift;
    return 1;
  } else {
    /* Three real roots (disc <= 0): trigonometric form. */
    double m = 2.0 * sqrt(-p / 3.0);
    double arg = 3.0 * q / (p * m);
    if (arg < -1.0)
      arg = -1.0;
    if (arg > 1.0)
      arg = 1.0;
    double theta = acos(arg) / 3.0;
    root[0] = m * cos(theta) - shift;
    root[1] = m * cos(theta - 2.0 * G_PI / 3.0) - shift;
    root[2] = m * cos(theta - 4.0 * G_PI / 3.0) - shift;
    return 3;
  }
}

/* A null-space vector of (M - lambda I), i.e. an eigenvector of M for
   LAMBDA, by crossing two rows of (M - lambda I).  Returns FALSE if the
   matrix is too close to full rank to pick one. */
static gboolean eigenvector3(double M[3][3], double lambda, double v[3])
{
  double B[3][3];
  int i, j;
  for (i = 0; i < 3; i++)
    for (j = 0; j < 3; j++)
      B[i][j] = M[i][j] - (i == j ? lambda : 0.0);

  double best = 0.0;
  int pa[3] = {0, 0, 1}, pb[3] = {1, 2, 2};
  for (i = 0; i < 3; i++) {
    double *r1 = B[pa[i]], *r2 = B[pb[i]];
    double cx = r1[1] * r2[2] - r1[2] * r2[1];
    double cy = r1[2] * r2[0] - r1[0] * r2[2];
    double cz = r1[0] * r2[1] - r1[1] * r2[0];
    double n = cx * cx + cy * cy + cz * cz;
    if (n > best) {
      best = n;
      v[0] = cx;
      v[1] = cy;
      v[2] = cz;
    }
  }
  return best > 1e-18;
}

/* Fit a circle to N points by Kasa's method.  On success writes centre and
   radius and the largest radial residual, and returns TRUE. */
static gboolean fit_circle(const double *px, const double *py, unsigned n, double *cx, double *cy,
                           double *r, double *max_resid)
{
  double A[3][3] = {{0}}, rhs[3] = {0}, sol[3];
  unsigned i;

  for (i = 0; i < n; i++) {
    double x = px[i], y = py[i], z = x * x + y * y;
    A[0][0] += x * x;
    A[0][1] += x * y;
    A[0][2] += x;
    A[1][1] += y * y;
    A[1][2] += y;
    rhs[0] += x * z;
    rhs[1] += y * z;
    rhs[2] += z;
  }
  A[1][0] = A[0][1];
  A[2][0] = A[0][2];
  A[2][1] = A[1][2];
  A[2][2] = n;

  if (!solve3(A, rhs, sol))
    return FALSE;

  *cx = sol[0] / 2.0;
  *cy = sol[1] / 2.0;
  double rr = sol[2] + (*cx) * (*cx) + (*cy) * (*cy);
  if (rr <= 0.0)
    return FALSE;
  *r = sqrt(rr);

  *max_resid = 0.0;
  for (i = 0; i < n; i++) {
    double d = hypot(px[i] - *cx, py[i] - *cy) - *r;
    if (fabs(d) > *max_resid)
      *max_resid = fabs(d);
  }
  return TRUE;
}

/* Fit an ellipse to N points by the direct method of Halir and Flusser.
   On success writes centre, semi-axes and rotation (radians), and the
   largest approximate radial residual, and returns TRUE. */
static gboolean fit_ellipse(const double *px, const double *py, unsigned n, double *cx, double *cy,
                            double *rx, double *ry, double *theta, double *max_resid)
{
  /* Work in coordinates centred on the centroid and scaled to about
     [-1, 1], for conditioning. */
  double mx = 0, my = 0, scale = 0;
  unsigned i;
  for (i = 0; i < n; i++) {
    mx += px[i];
    my += py[i];
  }
  mx /= n;
  my /= n;
  for (i = 0; i < n; i++) {
    double ax = fabs(px[i] - mx), ay = fabs(py[i] - my);
    if (ax > scale)
      scale = ax;
    if (ay > scale)
      scale = ay;
  }
  if (scale < 1e-9)
    return FALSE;

  /* Scatter blocks S1 = D1^T D1, S2 = D1^T D2, S3 = D2^T D2, where a row
     of D1 is (u^2, uv, v^2) and of D2 is (u, v, 1). */
  double S1[3][3] = {{0}}, S2[3][3] = {{0}}, S3[3][3] = {{0}};
  for (i = 0; i < n; i++) {
    double u = (px[i] - mx) / scale, v = (py[i] - my) / scale;
    double d1[3] = {u * u, u * v, v * v};
    double d2[3] = {u, v, 1.0};
    int a, b;
    for (a = 0; a < 3; a++) {
      for (b = 0; b < 3; b++) {
        S1[a][b] += d1[a] * d1[b];
        S2[a][b] += d1[a] * d2[b];
        S3[a][b] += d2[a] * d2[b];
      }
    }
  }

  /* T = -S3^{-1} S2^T.  Solve S3 * (-T column) = S2^T column thrice. */
  double T[3][3];
  for (i = 0; i < 3; i++) {
    double A[3][3], rhs[3], sol[3];
    int a, b;
    for (a = 0; a < 3; a++) {
      for (b = 0; b < 3; b++)
        A[a][b] = S3[a][b];
      rhs[a] = S2[i][a]; /* (S2^T)[a][i] = S2[i][a] */
    }
    if (!solve3(A, rhs, sol))
      return FALSE;
    for (a = 0; a < 3; a++)
      T[a][i] = -sol[a];
  }

  /* M = S1 + S2 T, then premultiply by inv(C1),
     C1 = [[0 0 2],[0 -1 0],[2 0 0]], inv(C1) = [[0 0 .5],[0 -1 0],[.5 0 0]]:
     row0 <- 0.5*row2(M), row1 <- -row1(M), row2 <- 0.5*row0(M). */
  double M[3][3], Mp[3][3];
  int a, b;
  for (a = 0; a < 3; a++)
    for (b = 0; b < 3; b++) {
      double s = S1[a][b];
      int k;
      for (k = 0; k < 3; k++)
        s += S2[a][k] * T[k][b];
      M[a][b] = s;
    }
  for (b = 0; b < 3; b++) {
    Mp[0][b] = 0.5 * M[2][b];
    Mp[1][b] = -M[1][b];
    Mp[2][b] = 0.5 * M[0][b];
  }

  /* Eigenvector of Mp whose conic satisfies 4ac - b^2 > 0 is the ellipse. */
  double c2 = -(Mp[0][0] + Mp[1][1] + Mp[2][2]);
  double c1 = Mp[0][0] * Mp[1][1] - Mp[0][1] * Mp[1][0] + Mp[0][0] * Mp[2][2] -
              Mp[0][2] * Mp[2][0] + Mp[1][1] * Mp[2][2] - Mp[1][2] * Mp[2][1];
  double c0 = -(Mp[0][0] * (Mp[1][1] * Mp[2][2] - Mp[1][2] * Mp[2][1]) -
                Mp[0][1] * (Mp[1][0] * Mp[2][2] - Mp[1][2] * Mp[2][0]) +
                Mp[0][2] * (Mp[1][0] * Mp[2][1] - Mp[1][1] * Mp[2][0]));
  double lambda[3];
  int nroots = cubic_real_roots(c2, c1, c0, lambda);

  double a1[3];
  gboolean found = FALSE;
  for (i = 0; i < (unsigned)nroots; i++) {
    double v[3];
    if (!eigenvector3(Mp, lambda[i], v))
      continue;
    if (4.0 * v[0] * v[2] - v[1] * v[1] > 0.0) {
      a1[0] = v[0];
      a1[1] = v[1];
      a1[2] = v[2];
      found = TRUE;
      break;
    }
  }
  if (!found)
    return FALSE;

  /* Full conic (in u,v): (A,B,C) = a1, (D,E,F) = T a1. */
  double CA = a1[0], CB = a1[1], CC = a1[2];
  double CD = T[0][0] * a1[0] + T[0][1] * a1[1] + T[0][2] * a1[2];
  double CE = T[1][0] * a1[0] + T[1][1] * a1[1] + T[1][2] * a1[2];
  double CF = T[2][0] * a1[0] + T[2][1] * a1[1] + T[2][2] * a1[2];

  /* Geometry of the conic (A,B,C,D,E,F) = (CA,CB,CC,CD,CE,CF), in
     normalised coordinates.  Centre from the quadratic part, then the axis
     lengths and directions from the eigen-decomposition of that part -- so
     each axis gets its own length and direction with no major/minor
     ambiguity.  rx is the axis along THETA, ry the one perpendicular. */
  double det = 4.0 * CA * CC - CB * CB;
  if (fabs(det) < 1e-15)
    return FALSE;
  double u0 = (-2.0 * CC * CD + CB * CE) / det;
  double v0 = (-2.0 * CA * CE + CB * CD) / det;
  double F0 = CA * u0 * u0 + CB * u0 * v0 + CC * v0 * v0 + CD * u0 + CE * v0 + CF;

  double tr = CA + CC, det2 = CA * CC - CB * CB / 4.0;
  double disc = tr * tr / 4.0 - det2;
  if (disc < 0.0)
    disc = 0.0;
  double sq = sqrt(disc);
  double l1 = tr / 2.0 + sq, l2 = tr / 2.0 - sq;
  if (fabs(l1) < 1e-15 || fabs(l2) < 1e-15)
    return FALSE;
  double s1 = -F0 / l1, s2 = -F0 / l2;
  if (s1 <= 0.0 || s2 <= 0.0)
    return FALSE;
  double len1 = sqrt(s1), len2 = sqrt(s2);

  /* Eigenvector for l1, picking whichever of the two row forms is better
     conditioned (the other is near zero when the ellipse is axis-aligned). */
  double va_x = CB / 2.0, va_y = l1 - CA, vb_x = l1 - CC, vb_y = CB / 2.0;
  double vx, vy;
  if (va_x * va_x + va_y * va_y >= vb_x * vb_x + vb_y * vb_y) {
    vx = va_x;
    vy = va_y;
  } else {
    vx = vb_x;
    vy = vb_y;
  }
  double th = atan2(vy, vx);

  *cx = mx + scale * u0;
  *cy = my + scale * v0;
  *rx = scale * len1;
  *ry = scale * len2;
  *theta = th;

  if (*rx <= 0.0 || *ry <= 0.0)
    return FALSE;

  /* Residual against the geometric ellipse we will store: fractional radial
     error times the point's distance from the centre. */
  double ct = cos(th), st = sin(th);
  *max_resid = 0.0;
  for (i = 0; i < n; i++) {
    double dx = px[i] - *cx, dy = py[i] - *cy;
    double uu = (dx * ct + dy * st) / *rx;
    double vv = (-dx * st + dy * ct) / *ry;
    double rho = sqrt(uu * uu + vv * vv);
    if (rho < 1e-9)
      continue;
    double resid = fabs(rho - 1.0) * hypot(dx, dy) / rho;
    if (resid > *max_resid)
      *max_resid = resid;
  }
  return TRUE;
}

/* Replace LIST's contents with a single arc spline S. */
static void set_arc(spline_list_type *list, spline_type s)
{
  if (list->data != NULL)
    g_free(list->data);
  list->data = g_new(at_spline_type, 1);
  list->data[0] = s;
  list->length = 1;
}

void recognize_arcs(spline_list_type *list)
{
  unsigned n_splines = SPLINE_LIST_LENGTH(*list);
  unsigned n, i, k;
  double *px, *py;

  /* Only a closed ring can be a circle or an ellipse, and it needs enough
     splines to be more than a corner or two.  Never re-process an arc. */
  if (list->open || n_splines < 2)
    return;
  for (i = 0; i < n_splines; i++)
    if (spline_is_arc(SPLINE_LIST_ELT(*list, i)))
      return;

  n = n_splines * ARC_SAMPLES_PER_SPLINE;
  if (n < 8)
    return;
  px = g_new(double, n);
  py = g_new(double, n);
  k = 0;
  for (i = 0; i < n_splines; i++) {
    spline_type s = SPLINE_LIST_ELT(*list, i);
    unsigned j;
    for (j = 0; j < ARC_SAMPLES_PER_SPLINE; j++) {
      double t = (double)j / ARC_SAMPLES_PER_SPLINE;
      bezier_point(s, t, &px[k], &py[k]);
      k++;
    }
  }

  double cx, cy, r, resid;
  gboolean done = FALSE;

  if (fit_circle(px, py, n, &cx, &cy, &r, &resid) && r >= ARC_MIN_RADIUS &&
      resid <= arc_tolerance(r)) {
    spline_type s;
    memset(&s, 0, sizeof(s));
    SPLINE_DEGREE(s) = CIRCLETYPE;
    s.v[0].x = (gfloat)cx;
    s.v[0].y = (gfloat)cy;
    s.v[1].x = (gfloat)r;
    set_arc(list, s);
    done = TRUE;
  }

  if (!done) {
    double rx, ry, th;
    if (fit_ellipse(px, py, n, &cx, &cy, &rx, &ry, &th, &resid)) {
      double major = rx > ry ? rx : ry, minor = rx > ry ? ry : rx;
      if (minor >= ARC_MIN_RADIUS && major <= ARC_MAX_AXIS_RATIO * minor &&
          resid <= arc_tolerance(major)) {
        spline_type s;
        memset(&s, 0, sizeof(s));
        SPLINE_DEGREE(s) = ELLIPSETYPE;
        s.v[0].x = (gfloat)cx;
        s.v[0].y = (gfloat)cy;
        s.v[1].x = (gfloat)rx;
        s.v[1].y = (gfloat)ry;
        s.v[2].x = (gfloat)th;
        set_arc(list, s);
      }
    }
  }

  g_free(px);
  g_free(py);
}

/* The parametric ellipse point and tangent at angle PHI (radians). */
static void arc_eval(double cx, double cy, double rx, double ry, double ct, double st, double phi,
                     double *x, double *y, double *tx, double *ty)
{
  double cp = cos(phi), sp = sin(phi);
  double ex = rx * cp, ey = ry * sp;  /* in the ellipse's own frame */
  double dx = -rx * sp, dy = ry * cp; /* derivative in that frame */
  *x = cx + ex * ct - ey * st;
  *y = cy + ex * st + ey * ct;
  *tx = dx * ct - dy * st;
  *ty = dx * st + dy * ct;
}

spline_list_type flatten_arc(spline_type s, gboolean clockwise)
{
  spline_list_type out = empty_spline_list();
  double cx = s.v[0].x, cy = s.v[0].y, rx, ry, th;
  int q;

  if (SPLINE_DEGREE(s) == CIRCLETYPE) {
    rx = ry = s.v[1].x;
    th = 0.0;
  } else {
    rx = s.v[1].x;
    ry = s.v[1].y;
    th = s.v[2].x;
  }
  double ct = cos(th), st = sin(th);

  /* Four quarter-arc cubic Beziers.  For a quarter turn the control
     handles are 4/3 * tan(pi/8) of the tangent long.  A clockwise ring runs
     phi the other way (delta < 0), which also flips the handle sign, so the
     flattened cubics keep the original winding. */
  double delta = (clockwise ? -1.0 : 1.0) * G_PI / 2.0;
  double alpha = (4.0 / 3.0) * tan(delta / 4.0);

  for (q = 0; q < 4; q++) {
    double phi0 = q * delta, phi1 = (q + 1) * delta;
    double x0, y0, t0x, t0y, x1, y1, t1x, t1y;
    spline_type c;
    arc_eval(cx, cy, rx, ry, ct, st, phi0, &x0, &y0, &t0x, &t0y);
    arc_eval(cx, cy, rx, ry, ct, st, phi1, &x1, &y1, &t1x, &t1y);
    memset(&c, 0, sizeof(c));
    SPLINE_DEGREE(c) = CUBICTYPE;
    c.v[0].x = (gfloat)x0;
    c.v[0].y = (gfloat)y0;
    c.v[1].x = (gfloat)(x0 + alpha * t0x);
    c.v[1].y = (gfloat)(y0 + alpha * t0y);
    c.v[2].x = (gfloat)(x1 - alpha * t1x);
    c.v[2].y = (gfloat)(y1 - alpha * t1y);
    c.v[3].x = (gfloat)x1;
    c.v[3].y = (gfloat)y1;
    append_spline(&out, c);
  }
  return out;
}

gboolean spline_list_array_has_arcs(spline_list_array_type shape)
{
  unsigned i;
  for (i = 0; i < SPLINE_LIST_ARRAY_LENGTH(shape); i++) {
    spline_list_type list = SPLINE_LIST_ARRAY_ELT(shape, i);
    if (SPLINE_LIST_LENGTH(list) == 1 && spline_is_arc(SPLINE_LIST_ELT(list, 0)))
      return TRUE;
  }
  return FALSE;
}

spline_list_array_type flatten_arcs(spline_list_array_type shape)
{
  spline_list_array_type out = shape; /* copy scalar/shared fields */
  unsigned n = SPLINE_LIST_ARRAY_LENGTH(shape), i;

  out.data = g_new(at_spline_list_type, n);
  out.length = n;
  for (i = 0; i < n; i++) {
    spline_list_type in = SPLINE_LIST_ARRAY_ELT(shape, i);
    spline_list_type copy = in; /* share color/open/clockwise/gradient */

    if (SPLINE_LIST_LENGTH(in) == 1 && spline_is_arc(SPLINE_LIST_ELT(in, 0))) {
      spline_list_type cubics = flatten_arc(SPLINE_LIST_ELT(in, 0), in.clockwise);
      copy.data = cubics.data; /* take ownership of the cubics' array */
      copy.length = cubics.length;
    } else {
      copy.data = g_new(at_spline_type, in.length ? in.length : 1);
      copy.length = in.length;
      if (in.length)
        memcpy(copy.data, in.data, in.length * sizeof(at_spline_type));
    }
    out.data[i] = copy;
  }
  return out;
}

void free_flattened_arcs(spline_list_array_type *shape)
{
  unsigned i;
  for (i = 0; i < SPLINE_LIST_ARRAY_LENGTH(*shape); i++)
    if (shape->data[i].data != NULL)
      g_free(shape->data[i].data);
  if (shape->data != NULL)
    g_free(shape->data);
  shape->data = NULL;
  shape->length = 0;
}
