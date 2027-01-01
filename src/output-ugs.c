/*
 * Copyright (C) 2003 Serge Vakulenko
 * SPDX-FileCopyrightText: © 2003 Masatake YAMATO
 * SPDX-FileCopyrightText: © 2003 Serge Vakulenko
 * SPDX-FileCopyrightText: © 2017-2025 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "spline.h"
#include "autotrace-private.h"
#include "output-ugs.h"
#include "glyph-metrics.h"

/* The glyph's extent: seeded from the font metrics, then widened to
   cover every point of the outline.  */
typedef struct {
  long lowerx, upperx, lowery, uppery;
} ugs_bounds;
#include <math.h>

static int compute_determinant(double *det, double a, double b, double c, double d)
{
  double lensq;

  *det = a * d - b * c;
  lensq = (a * a + b * b) * (c * c + d * d);
  if (lensq < 1 || *det * *det * 4000000 < lensq)
    return 0;
  return 1;
}

static void cubic_to_quadratic(double ax, double ay, double bx, double by, double cx, double cy,
                               double dx, double dy, double *fx, double *fy, double *ex, double *ey,
                               double *gx, double *gy)
{
  double t, t1, det, tanx, tany, s, tw1, tw2;

  /* Find the twist point. If no, then use 1/2. */
  tw1 = -ax + 2 * bx - cx;
  tw2 = -ax + 3 * bx - 3 * cx + dx;
  if (tw2 < 0) {
    tw1 = -tw1;
    tw2 = -tw2;
  }
  if (tw1 > 0.001 && tw1 < tw2) {
    t = tw1 / tw2;
  } else {
    tw1 = -ay + 2 * by - cy;
    tw2 = -ay + 3 * by - 3 * cy + dy;
    if (tw2 < 0) {
      tw1 = -tw1;
      tw2 = -tw2;
    }
    if (tw1 > 0.001 && tw1 < tw2) {
      t = tw1 / tw2;
    } else
      t = 0.5;
  }
  t1 = 1 - t;

  /* Compute the point E way t from x to y, along the curve. */
  *ex = ax * t1 * t1 * t1 + 3 * bx * t * t1 * t1 + 3 * cx * t * t * t1 + dx * t * t * t;
  *ey = ay * t1 * t1 * t1 + 3 * by * t * t1 * t1 + 3 * cy * t * t * t1 + dy * t * t * t;

  /* Compute the tangent at point E. */
  tanx = 3 * (-ax * t1 * t1 + bx * t1 * (1 - 3 * t) + cx * t * (2 - 3 * t) + dx * t * t);
  tany = 3 * (-ay * t1 * t1 + by * t1 * (1 - 3 * t) + cy * t * (2 - 3 * t) + dy * t * t);

  /* Find point F as an intersection of AB and tangent at E.
   * Solving a system:
   * (B-A) t + (D+C-B-A) * s = (E-A) */
  if (compute_determinant(&det, bx - ax, by - ay, tanx, tany)) {
    compute_determinant(&s, *ex - ax, *ey - ay, tanx, tany);
    s /= det;
    if (s < 0)
      s = 0;

    *fx = bx * s + ax * (1 - s);
    *fy = by * s + ay * (1 - s);
  } else {
    /* Cannot solve, let F be equal E. */
    *fx = *ex;
    *fy = *ey;
  }

  /* Find point G as an intersection of CD and tangent at E.
   * Solving a system:
   * (C-D) t + (A+B-C-D) * s = (E-D) */
  if (compute_determinant(&det, cx - dx, cy - dy, -tanx, -tany)) {
    compute_determinant(&s, *ex - dx, *ey - dy, -tanx, -tany);
    s /= det;
    if (s < 0)
      s = 0;

    *gx = cx * s + dx * (1 - s);
    *gy = cy * s + dy * (1 - s);
  } else {
    /* Cannot solve, let G be equal E. */
    *gx = *ex;
    *gy = *ey;
  }
}

/* Write SHAPE as one UGS "contour": every spline list becomes a "path"
   of "dot-on" points (on the outline) and "dot-off" points (quadratic
   control points).  Cubic splines are split into two quadratics with
   cubic_to_quadratic() first, since UGS has no cubic segments.  The
   coordinates are offset by the glyph's left bearing and descent from
   M, and B is widened to cover every point written.  */
static void output_splines(FILE *file, spline_list_array_type shape, int height,
                           const at_glyph_metrics *m, ugs_bounds *b)
{
  unsigned l, s;
  spline_list_type list;
  spline_type first, t;
  double x1, y1, x1a, y1a, x2, y2, x3a, y3a, x3, y3;
  int ix1, iy1, ix1a, iy1a, ix2, iy2, ix3a, iy3a, ix3, iy3;

  fprintf(file, "\tcontour\n");
  for (l = 0; l < SPLINE_LIST_ARRAY_LENGTH(shape); l++) {
    list = SPLINE_LIST_ARRAY_ELT(shape, l);
    first = SPLINE_LIST_ELT(list, 0);

    /* Each spline list opens a path at its first point.  */
    x1 = START_POINT(first).x + m->left_bearing;
    y1 = START_POINT(first).y + m->descend;
    ix1 = lround(x1);
    iy1 = lround(y1);

    fprintf(file, "\t\tpath\n");
    fprintf(file, "\t\t\tdot-on %d %d\n", ix1, iy1);

    if (b->lowerx > ix1)
      b->lowerx = ix1;
    if (b->lowery > iy1)
      b->lowery = iy1;
    if (b->upperx < ix1)
      b->upperx = ix1;
    if (b->uppery < iy1)
      b->uppery = iy1;

    for (s = 0; s < SPLINE_LIST_LENGTH(list); s++) {
      t = SPLINE_LIST_ELT(list, s);

      if (SPLINE_DEGREE(t) == LINEARTYPE) {
        /* A line is just its end point, unless it goes nowhere.  */
        x3 = END_POINT(t).x + m->left_bearing;
        y3 = END_POINT(t).y + m->descend;
        ix3 = lround(x3);
        iy3 = lround(y3);

        if (!(ix3 == lround(x1) && iy3 == lround(y1)))
          fprintf(file, "\t\t\tdot-on %d %d\n", ix3, iy3);

        if (b->lowerx > ix3)
          b->lowerx = ix3;
        if (b->lowery > iy3)
          b->lowery = iy3;
        if (b->upperx < ix3)
          b->upperx = ix3;
        if (b->uppery < iy3)
          b->uppery = iy3;
      } else {
        /* Split the cubic into two quadratics: on-curve point x2/y2
           in the middle, off-curve control points x1a/y1a and x3a/y3a.
           Control points that coincide with a neighbour are left out.  */
        x1a = CONTROL1(t).x + m->left_bearing;
        y1a = CONTROL1(t).y + m->descend;
        x3a = CONTROL2(t).x + m->left_bearing;
        y3a = CONTROL2(t).y + m->descend;
        x3 = END_POINT(t).x + m->left_bearing;
        y3 = END_POINT(t).y + m->descend;
        ix3 = lround(x3);
        iy3 = lround(y3);

        cubic_to_quadratic(x1, y1, x1a, y1a, x3a, y3a, x3, y3, &x1a, &y1a, &x2, &y2, &x3a, &y3a);
        ix1a = lround(x1a);
        iy1a = lround(y1a);
        ix2 = lround(x2);
        iy2 = lround(y2);
        ix3a = lround(x3a);
        iy3a = lround(y3a);

        if (!(ix1a == lround(x1) && iy1a == lround(y1)) && !(ix1a == ix2 && iy1a == iy2))
          fprintf(file, "\t\t\tdot-off %d %d\n", ix1a, iy1a);

        fprintf(file, "\t\t\tdot-on %d %d\n", ix2, iy2);

        if (!(ix3a == ix2 && iy3a == iy2) && !(ix3a == ix3 && iy3a == iy3))
          fprintf(file, "\t\t\tdot-off %d %d\n", ix3a, iy3a);

        fprintf(file, "\t\t\tdot-on %d %d\n", ix3, iy3);

        if (b->lowerx > ix1a)
          b->lowerx = ix1a;
        if (b->lowery > iy1a)
          b->lowery = iy1a;
        if (b->upperx < ix1a)
          b->upperx = ix1a;
        if (b->uppery < iy1a)
          b->uppery = iy1a;

        if (b->lowerx > ix2)
          b->lowerx = ix2;
        if (b->lowery > iy2)
          b->lowery = iy2;
        if (b->upperx < ix2)
          b->upperx = ix2;
        if (b->uppery < iy2)
          b->uppery = iy2;

        if (b->lowerx > ix3a)
          b->lowerx = ix3a;
        if (b->lowery > iy3a)
          b->lowery = iy3a;
        if (b->upperx < ix3a)
          b->upperx = ix3a;
        if (b->uppery < iy3a)
          b->uppery = iy3a;

        if (b->lowerx > ix3)
          b->lowerx = ix3;
        if (b->lowery > iy3)
          b->lowery = iy3;
        if (b->upperx < ix3)
          b->upperx = ix3;
        if (b->uppery < iy3)
          b->uppery = iy3;
      }
      /* The end point of this spline starts the next one.  */
      x1 = x3;
      y1 = y3;
    }
    fprintf(file, "\t\tend path\n");
  }
  fprintf(file, "\tend contour\n");
}

int output_ugs_writer(FILE *file, gchar *name, int llx, int lly, int urx, int ury,
                      at_output_opts_type *opts, spline_list_array_type shape, at_msg_func msg_func,
                      gpointer msg_data, gpointer user_data)
{
  /* The metrics come from the GF reader through the shared user data;
     without them (or with any other input format) they are all zero.  */
  static const at_glyph_metrics none = {0};
  const at_glyph_metrics *m = user_data ? user_data : &none;
  ugs_bounds b = {m->left_bearing, m->advance_width - m->max_col - 1, m->descend, m->max_row};

  /* Write the header.  */
  fprintf(file, "symbol %#lx design-size %ld\n", m->charcode, m->design_pixels);
  fprintf(file, "\tadvance-width %ld\n", m->advance_width);

  output_splines(file, shape, ury - lly, m, &b);

  fprintf(file, "\tleft-bearing %ld\n", b.lowerx);
  fprintf(file, "\tright-bearing %ld\n", m->advance_width - b.upperx - 1);
  fprintf(file, "\tascend %ld\n", b.uppery + 1);
  fprintf(file, "\tdescend %ld\n", b.lowery);

  /* Write the trailer.  */
  fputs("end symbol\n\n", file);
  return 0;
}
