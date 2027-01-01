/*
 * SPDX-FileCopyrightText: © 2026 AutoTrace contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* simplify.c: the -simplify curve-simplification pass (issue #581).  See
   simplify.h for the interface and the credits.

   The fitter cuts an outline at every splice and fits each short slice on its
   own, so a lazily curving edge carries one anchor per slice.  This pass walks
   each assembled path, groups its cubic Beziers into corner-to-corner smooth
   runs, samples each run back to points (~1 px apart) and re-fits the whole run
   with Schneider's least-squares method (Graphics Gems I), merging the slices
   down to the fewest cubics the tolerance genuinely needs.  A run is kept
   verbatim unless the re-fit is strictly smaller, so the pass never increases
   the curve count and never strays further than the tolerance at the samples.

   Only cubic Beziers are re-fitted: lines and recognised arcs (CIRCLE/ELLIPSE
   splines) break a run and pass through untouched. */

#ifdef HAVE_CONFIG_H
#include "config.h"
#include "autotrace-private.h"
#endif

#include <glib.h>
#include <math.h>
#include <string.h>

#include "simplify.h"

/* Points nearer than this (in pixels) count as coincident, so a zero-length
   tangent falls back to the next control point. */
#define COINCIDENT 1e-6

/* How hard to chase a good parameterisation before giving up and splitting. */
#define MAX_REPARAM_ITERATIONS 4

typedef struct {
  double x, y;
} pt;

static pt coord_pt(at_real_coord c)
{
  pt p = {c.x, c.y};
  return p;
}

static pt pt_sub(pt a, pt b)
{
  pt r = {a.x - b.x, a.y - b.y};
  return r;
}

static pt pt_add(pt a, pt b)
{
  pt r = {a.x + b.x, a.y + b.y};
  return r;
}

static pt pt_scale(pt a, double s)
{
  pt r = {a.x * s, a.y * s};
  return r;
}

static double pt_dot(pt a, pt b)
{
  return a.x * b.x + a.y * b.y;
}

static double pt_len(pt a)
{
  return hypot(a.x, a.y);
}

static double pt_dist(pt a, pt b)
{
  return pt_len(pt_sub(a, b));
}

/* The unit vector a->b, or {0,0} when the two points (nearly) coincide. */
static pt unit_dir(pt a, pt b)
{
  pt d = pt_sub(b, a);
  double len = pt_len(d);
  pt zero = {0.0, 0.0};

  return len < COINCIDENT ? zero : pt_scale(d, 1.0 / len);
}

static gboolean is_zero(pt a)
{
  return a.x == 0.0 && a.y == 0.0;
}

/* Tangent leaving a cubic's start point, toward the curve interior: the first
   control point distinct from v[0] wins. */
static pt tangent_out(const spline_type *s)
{
  pt p0 = coord_pt(START_POINT(*s));
  pt d = unit_dir(p0, coord_pt(CONTROL1(*s)));

  if (is_zero(d))
    d = unit_dir(p0, coord_pt(CONTROL2(*s)));
  if (is_zero(d))
    d = unit_dir(p0, coord_pt(END_POINT(*s)));
  return d;
}

/* Tangent arriving at a cubic's end point (pointing the way the curve travels):
   the last control point distinct from v[3] wins. */
static pt tangent_in(const spline_type *s)
{
  pt p3 = coord_pt(END_POINT(*s));
  pt d = unit_dir(coord_pt(CONTROL2(*s)), p3);

  if (is_zero(d))
    d = unit_dir(coord_pt(CONTROL1(*s)), p3);
  if (is_zero(d))
    d = unit_dir(coord_pt(START_POINT(*s)), p3);
  return d;
}

/* The turn angle (radians, 0..pi) at the join from PREV's end to NEXT's start.
   A degenerate (point-like) neighbour, or a non-cubic one, counts as a hard
   corner so a run never smooths across it. */
static double join_turn(const spline_type *prev, const spline_type *next)
{
  pt a, b;
  double c;

  if (prev->degree != CUBICTYPE || next->degree != CUBICTYPE)
    return G_PI;
  a = tangent_in(prev);
  b = tangent_out(next);
  if (is_zero(a) || is_zero(b))
    return G_PI;
  c = pt_dot(a, b);
  if (c > 1.0)
    c = 1.0;
  else if (c < -1.0)
    c = -1.0;
  return acos(c);
}

/* A cubic Bezier evaluated at parameter T in [0, 1]. */
static pt cubic_at(const spline_type *s, double t)
{
  double u = 1.0 - t;
  double b0 = u * u * u, b1 = 3.0 * u * u * t, b2 = 3.0 * u * t * t, b3 = t * t * t;
  pt p0 = coord_pt(START_POINT(*s)), p1 = coord_pt(CONTROL1(*s));
  pt p2 = coord_pt(CONTROL2(*s)), p3 = coord_pt(END_POINT(*s));
  pt r = {b0 * p0.x + b1 * p1.x + b2 * p2.x + b3 * p3.x,
          b0 * p0.y + b1 * p1.y + b2 * p2.y + b3 * p3.y};

  return r;
}

/* A general Bezier (degree <= 3) evaluated at T, used for the fitted cubic and
   its first two derivatives during Newton reparameterisation. */
static pt bezier_at(const pt *v, int degree, double t)
{
  pt tmp[4];
  int i, k;

  for (i = 0; i <= degree; i++)
    tmp[i] = v[i];
  for (k = 1; k <= degree; k++)
    for (i = 0; i <= degree - k; i++) {
      tmp[i].x = (1.0 - t) * tmp[i].x + t * tmp[i + 1].x;
      tmp[i].y = (1.0 - t) * tmp[i].y + t * tmp[i + 1].y;
    }
  return tmp[0];
}

/* Sample points along a run of cubics SPLINES[a..b] (inclusive), about one per
   SPACING of control-polygon length, plus both exact endpoints.  Returns a
   g_new'd array and writes its length to *N_OUT.  The fit measures its error at
   these samples, so their spacing is the fidelity guard. */
static pt *sample_run(const spline_type *splines, unsigned a, unsigned b, double spacing,
                      unsigned *n_out)
{
  unsigned cap = 16, n = 0, i;
  pt *s = g_new(pt, cap);

  s[n++] = coord_pt(START_POINT(splines[a]));
  for (i = a; i <= b; i++) {
    const spline_type *c = &splines[i];
    double len = pt_dist(coord_pt(START_POINT(*c)), coord_pt(CONTROL1(*c))) +
                 pt_dist(coord_pt(CONTROL1(*c)), coord_pt(CONTROL2(*c))) +
                 pt_dist(coord_pt(CONTROL2(*c)), coord_pt(END_POINT(*c)));
    double steps = ceil(len / spacing);
    unsigned k, m;

    if (!(steps >= 1.0))
      steps = 1.0;
    if (steps > 512.0)
      steps = 512.0;
    m = (unsigned)steps;
    for (k = 1; k <= m; k++) {
      if (n == cap) {
        cap *= 2;
        s = g_renew(pt, s, cap);
      }
      s[n++] = cubic_at(c, (double)k / (double)m);
    }
  }
  *n_out = n;
  return s;
}

/* Chord-length parameterisation of P[0..m-1], normalised to [0, 1]. */
static void chord_params(const pt *p, unsigned m, double *u)
{
  unsigned i;

  u[0] = 0.0;
  for (i = 1; i < m; i++)
    u[i] = u[i - 1] + pt_dist(p[i], p[i - 1]);
  if (u[m - 1] == 0.0)
    u[m - 1] = 1.0;
  for (i = 1; i < m; i++)
    u[i] /= u[m - 1];
}

/* Schneider's GenerateBezier: least-squares cubic through P[0..m-1] at the
   given parameters, with unit end tangents t1 (leaving P[0]) and t2 (arriving,
   pointing back into the curve from P[m-1]).  Mirrors fit_one_spline(). */
static void generate_bezier(const pt *p, const double *u, unsigned m, pt t1, pt t2, pt bez[4])
{
  double c00 = 0.0, c01 = 0.0, c11 = 0.0, x0 = 0.0, x1 = 0.0;
  double det, alpha1, alpha2, seg;
  unsigned i;

  for (i = 0; i < m; i++) {
    double t = u[i], om = 1.0 - t;
    double b0 = om * om * om, b1 = 3.0 * om * om * t, b2 = 3.0 * om * t * t, b3 = t * t * t;
    pt a0 = pt_scale(t1, b1); /* A[i][0] */
    pt a1 = pt_scale(t2, b2); /* A[i][1] */
    /* tmp = P[i] - (P0*(b0+b1) + Pm*(b2+b3)) */
    pt base = pt_add(pt_scale(p[0], b0 + b1), pt_scale(p[m - 1], b2 + b3));
    pt d = pt_sub(p[i], base);

    c00 += pt_dot(a0, a0);
    c01 += pt_dot(a0, a1);
    c11 += pt_dot(a1, a1);
    x0 += pt_dot(d, a0);
    x1 += pt_dot(d, a1);
  }

  det = c00 * c11 - c01 * c01;
  if (det == 0.0) {
    alpha1 = alpha2 = 0.0;
  } else {
    alpha1 = (x0 * c11 - x1 * c01) / det;
    alpha2 = (c00 * x1 - c01 * x0) / det;
  }

  /* Negative or near-zero handles fold the curve back on itself; fall back to
     the Wu/Barsky heuristic of a third of the chord, as Schneider does. */
  seg = pt_dist(p[0], p[m - 1]);
  if (alpha1 < 1e-6 * seg || alpha2 < 1e-6 * seg)
    alpha1 = alpha2 = seg / 3.0;

  bez[0] = p[0];
  bez[3] = p[m - 1];
  bez[1] = pt_add(p[0], pt_scale(t1, alpha1));
  bez[2] = pt_add(p[m - 1], pt_scale(t2, alpha2));
}

/* Newton-Raphson: nudge T so the fitted BEZ is nearest P (one step). */
static double newton_step(const pt bez[4], pt p, double t)
{
  pt q1[3], q2[2];
  pt qt, q1t, q2t, diff;
  double num, den;
  int i;

  for (i = 0; i < 3; i++)
    q1[i] = pt_scale(pt_sub(bez[i + 1], bez[i]), 3.0);
  for (i = 0; i < 2; i++)
    q2[i] = pt_scale(pt_sub(q1[i + 1], q1[i]), 2.0);

  qt = bezier_at(bez, 3, t);
  q1t = bezier_at(q1, 2, t);
  q2t = bezier_at(q2, 1, t);
  diff = pt_sub(qt, p);

  num = pt_dot(diff, q1t);
  den = pt_dot(q1t, q1t) + pt_dot(diff, q2t);
  if (den == 0.0)
    return t;
  return t - num / den;
}

/* One Newton pass over the interior parameters, endpoints pinned to 0 and 1.
   Returns FALSE when the result leaves [0, 1] or stops strictly increasing: a
   Newton step can diverge where a run doubles back near an end, and an error
   measured against such out-of-range parameters is taken against an
   extrapolation of the curve, not the segment actually emitted, so the caller
   must discard it and subdivide instead. */
static gboolean reparameterize(const pt *p, const double *u, unsigned m, const pt bez[4],
                               double *u_out)
{
  unsigned i;

  u_out[0] = 0.0;
  u_out[m - 1] = 1.0;
  for (i = 1; i < m - 1; i++)
    u_out[i] = newton_step(bez, p[i], u[i]);

  /* Strictly increasing from 0 to 1 implies every interior value is in (0, 1),
     so this one check rejects both out-of-range and non-monotone results. */
  for (i = 1; i < m; i++)
    if (!(u_out[i] > u_out[i - 1]))
      return FALSE;
  return TRUE;
}

/* Largest distance from a sample to the fitted cubic, and the sample it occurs
   at (an interior one, so a split always makes progress). */
static double max_error(const pt *p, const double *u, unsigned m, const pt bez[4],
                        unsigned *split_out)
{
  double max = 0.0;
  unsigned i, split = m / 2;

  for (i = 1; i < m - 1; i++) {
    double d = pt_dist(bezier_at(bez, 3, u[i]), p[i]);

    if (d > max) {
      max = d;
      split = i;
    }
  }
  *split_out = split;
  return max;
}

/* The unit tangent into the left sub-run ending at the split sample (it points
   back toward the interior of the left run). */
static pt center_tangent(const pt *p, unsigned split)
{
  pt d = unit_dir(p[split + 1], p[split - 1]);

  if (is_zero(d)) {
    /* Both neighbours coincide with the split: fall back to either side. */
    d = unit_dir(p[split + 1], p[split]);
    if (is_zero(d))
      d = unit_dir(p[split], p[split - 1]);
  }
  return d;
}

/* Append a cubic to the output buffer, growing within BUDGET.  Returns FALSE
   (and emits nothing) once the budget is exhausted, which makes the whole run
   bail out and stay verbatim. */
static gboolean emit(pt bez[4], spline_type *out, unsigned *count, unsigned budget)
{
  spline_type s = {0};

  if (*count >= budget)
    return FALSE;
  START_POINT(s).x = bez[0].x;
  START_POINT(s).y = bez[0].y;
  CONTROL1(s).x = bez[1].x;
  CONTROL1(s).y = bez[1].y;
  CONTROL2(s).x = bez[2].x;
  CONTROL2(s).y = bez[2].y;
  END_POINT(s).x = bez[3].x;
  END_POINT(s).y = bez[3].y;
  SPLINE_DEGREE(s) = CUBICTYPE;
  out[(*count)++] = s;
  return TRUE;
}

/* Schneider's recursive fit of P[0..m-1] with end tangents t1/t2 to within TOL.
   Appends the resulting cubics to OUT; returns FALSE if that would exceed
   BUDGET cubics (so the caller keeps the run verbatim). */
static gboolean fit_cubic(const pt *p, unsigned m, pt t1, pt t2, double tol, spline_type *out,
                          unsigned *count, unsigned budget)
{
  pt bez[4];
  double *u, *u2;
  double err;
  unsigned split, it;
  gboolean ok;

  /* Two points: a single cubic with handles a third of the chord along the
     tangents (the Schneider two-point heuristic). */
  if (m == 2) {
    double seg = pt_dist(p[0], p[1]) / 3.0;
    bez[0] = p[0];
    bez[3] = p[1];
    bez[1] = pt_add(p[0], pt_scale(t1, seg));
    bez[2] = pt_add(p[1], pt_scale(t2, seg));
    return emit(bez, out, count, budget);
  }

  u = g_new(double, m);
  u2 = g_new(double, m);
  chord_params(p, m, u);
  generate_bezier(p, u, m, t1, t2, bez);
  err = max_error(p, u, m, bez, &split);

  /* Close already: reparameterise a few times to try to tighten it under TOL
     before resorting to a split.  A candidate is accepted only when its
     parameters stay valid (see reparameterize), so the error that gates the
     fit is always measured on the emitted segment. */
  if (err < tol * 4.0 && err >= tol) {
    for (it = 0; it < MAX_REPARAM_ITERATIONS && err >= tol; it++) {
      pt cand[4];
      unsigned cand_split;
      double cand_err;

      if (!reparameterize(p, u, m, bez, u2))
        break;
      generate_bezier(p, u2, m, t1, t2, cand);
      cand_err = max_error(p, u2, m, cand, &cand_split);
      memcpy(bez, cand, sizeof(cand));
      memcpy(u, u2, m * sizeof(*u));
      err = cand_err;
      split = cand_split;
    }
  }

  if (err < tol) {
    ok = emit(bez, out, count, budget);
    g_free(u);
    g_free(u2);
    return ok;
  }

  /* Too far off: split at the worst sample and fit each side. */
  g_free(u);
  g_free(u2);
  {
    pt tc = center_tangent(p, split);
    pt tc_rev = pt_scale(tc, -1.0);

    ok = fit_cubic(p, split + 1, t1, tc, tol, out, count, budget);
    if (ok)
      ok = fit_cubic(p + split, m - split, tc_rev, t2, tol, out, count, budget);
    return ok;
  }
}

/* Re-fit the smooth run SPLINES[a..b] into OUT (capacity/acceptance BUDGET).
   Returns the number of cubics written, or 0 to mean "keep the run verbatim". */
static unsigned refit_run(const spline_type *splines, unsigned a, unsigned b, double tol,
                          spline_type *out, unsigned budget)
{
  unsigned n_samples, count = 0;
  pt *samples;
  double spacing = tol;
  pt t1, t2;

  if (spacing < 0.25)
    spacing = 0.25;
  else if (spacing > 1.0)
    spacing = 1.0;

  samples = sample_run(splines, a, b, spacing, &n_samples);
  if (n_samples < 2) {
    g_free(samples);
    return 0;
  }

  t1 = tangent_out(&splines[a]);
  t2 = tangent_in(&splines[b]);
  t2 = pt_scale(t2, -1.0); /* point back into the run from its end */
  if (is_zero(t1))
    t1 = unit_dir(samples[0], samples[1]);
  if (is_zero(t2))
    t2 = unit_dir(samples[n_samples - 1], samples[n_samples - 2]);

  if (!fit_cubic(samples, n_samples, t1, t2, tol, out, &count, budget))
    count = 0; /* overflowed the budget: no improvement */
  g_free(samples);

  /* Pin the run's own endpoints exactly, undoing any sampling drift. */
  if (count > 0) {
    START_POINT(out[0]) = START_POINT(splines[a]);
    END_POINT(out[count - 1]) = END_POINT(splines[b]);
  }
  return count;
}

void simplify_spline_list(spline_list_type *list, gfloat tolerance, gfloat corner_threshold,
                          at_testcancel_func test_cancel, gpointer testcancel_data)
{
  unsigned n = SPLINE_LIST_LENGTH(*list);
  double tol = tolerance;
  double turn_thresh;
  gboolean closed;
  unsigned start, step, done;
  spline_type *in, *out;
  unsigned out_n = 0;

  if (tol <= 0.0 || n < 2)
    return;

  /* corner_threshold is the interior angle (degrees) below which a join is a
     corner; convert to the turn-angle threshold this pass compares against. */
  turn_thresh = G_PI - corner_threshold * (G_PI / 180.0);
  if (turn_thresh < 0.0)
    turn_thresh = 0.0;

  closed = !list->open;
  in = SPLINE_LIST_DATA(*list);

  /* Where to begin walking.  An open path begins at spline 0.  A closed ring
     is cyclic, so begin at its sharpest join (corners included): re-fitting
     pins run ends, so this drops the only un-mergeable anchor onto a corner
     the pass would keep anyway, hiding the seam. */
  start = 0;
  if (closed) {
    double worst = -1.0;
    unsigned i;

    for (i = 0; i < n; i++) {
      double t = join_turn(&in[(i + n - 1) % n], &in[i]);

      if (t > worst) {
        worst = t;
        start = i;
      }
    }
  }

  /* Worst case one output cubic per input spline (a run is only ever accepted
     when it shrinks), so the input length is a safe capacity. */
  out = g_new(spline_type, n);

  /* Walk the path once, carving maximal smooth runs of cubics.  For a closed
     ring the walk wraps around from START; for an open path it runs 0..n-1 and
     never crosses the (nonexistent) seam. */
  done = 0;
  step = start;
  while (done < n) {
    unsigned run_start = step;
    unsigned run_len = 1;

    /* Honour a pending cancellation promptly.  Nothing has been written back
       to the list yet (only to OUT), so bailing here leaves it untouched and
       the caller discards the whole trace. */
    if (test_cancel && test_cancel(testcancel_data)) {
      g_free(out);
      return;
    }

    /* A non-cubic spline is a run of its own and passes through verbatim. */
    if (in[step].degree != CUBICTYPE) {
      out[out_n++] = in[step];
      step = (step + 1) % n;
      done++;
      continue;
    }

    /* Extend the run across smooth cubic joins, stopping at a corner, a
       non-cubic spline, or the path's end/seam. */
    while (done + run_len < n) {
      unsigned next = (step + run_len) % n;

      if (in[next].degree != CUBICTYPE)
        break;
      if (join_turn(&in[(next + n - 1) % n], &in[next]) >= turn_thresh)
        break;
      run_len++;
    }

    if (run_len < 2) {
      out[out_n++] = in[run_start];
    } else {
      /* refit_run needs the run's splines contiguous; copy out a wrapped run. */
      spline_type *fit = g_new(spline_type, run_len);
      spline_type *gathered = NULL;
      const spline_type *runp;
      unsigned got, k;

      if (run_start + run_len <= n) {
        runp = in + run_start;
      } else {
        gathered = g_new(spline_type, run_len);
        for (k = 0; k < run_len; k++)
          gathered[k] = in[(run_start + k) % n];
        runp = gathered;
      }
      /* Accept only a strictly smaller re-fit: budget run_len - 1. */
      got = refit_run(runp, 0, run_len - 1, tol, fit, run_len - 1);
      if (got > 0 && got < run_len) {
        for (k = 0; k < got; k++)
          out[out_n++] = fit[k];
      } else {
        for (k = 0; k < run_len; k++)
          out[out_n++] = runp[k];
      }
      g_free(fit);
      g_free(gathered);
    }

    step = (step + run_len) % n;
    done += run_len;
  }

  /* Swap in the simplified path if anything actually shrank. */
  if (out_n < n) {
    memcpy(in, out, out_n * sizeof(spline_type));
    SPLINE_LIST_LENGTH(*list) = out_n;
  }
  g_free(out);
}
