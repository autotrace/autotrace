/*
 * SPDX-FileCopyrightText: © 2026 AutoTrace contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* shapes.c: recognise lines in a fitted outline (issue #349).

   After the fitter has produced its splines, each edge between two corners is
   a straight line or a cubic.  An edge that should be straight can come out as
   a slightly wavy cubic, and one that should be level or upright can come out
   a degree or two off, because the pixel grid only ever samples the edge at
   whole-pixel boundaries.  snap_lines() cleans both up:

     1. a cubic whose control points sit within STRAIGHT_TOL of the straight
        line through its endpoints is turned into that line;

     2. a line within NEARLY_UPRIGHT (the tangent of 2.5 degrees) of horizontal
        or vertical is moved onto that axis.

   An edge is left alone when it is too short to measure, too far from an axis,
   or when squaring it up would move an endpoint more than LEVEL_REACH -- a
   long edge a degree off is more likely a real slope than a mis-drawn level
   one.  Each endpoint is shared with the neighbouring spline, so moving it
   updates both splines (and shifts the neighbour's Bezier handle by the same
   amount, to keep its tangent), which keeps the outline joined.

   The approach follows VectorCraft's snap_upright() (storytold/vectorcraft,
   MIT OR Apache-2.0), reimplemented from a read of its algorithm, not its
   code.  */

#include "shapes.h"
#include "autotrace-private.h"
#include <glib.h>
#include <math.h>

/* The tangent of 2.5 degrees: a line within this slope of an axis is snapped
   onto it.  */
#define NEARLY_UPRIGHT 0.0437
/* The farthest, in pixels, that squaring an edge up may move either of its
   endpoints.  */
#define LEVEL_REACH 1.6
/* The shortest edge, in pixels, worth snapping.  */
#define MIN_EDGE 2.0
/* How far, in pixels, a cubic's control points may sit off the straight line
   through its endpoints and still count as straight.  */
#define STRAIGHT_TOL 0.75
/* When joining two consecutive lines into one: the cosine of the widest turn
   between them (about 8 degrees), and how far, in pixels, the point between
   them may sit off the joined line.  */
#define MERGE_COS 0.990
#define MERGE_TOL 1.0

/* The perpendicular distance from P to the line through A and B.  */
static double point_line_dist(at_real_coord p, at_real_coord a, at_real_coord b)
{
  double dx = b.x - a.x, dy = b.y - a.y;
  double len = hypot(dx, dy);

  if (len < 1e-9)
    return hypot(p.x - a.x, p.y - a.y);
  return fabs((p.x - a.x) * dy - (p.y - a.y) * dx) / len;
}

/* Turn every near-straight cubic in LIST into an exact line.  */
static void straighten(spline_list_type *list)
{
  unsigned i, n = SPLINE_LIST_LENGTH(*list);

  for (i = 0; i < n; i++) {
    spline_type *s = &SPLINE_LIST_ELT(*list, i);

    if (SPLINE_DEGREE(*s) != CUBICTYPE)
      continue;
    if (point_line_dist(CONTROL1(*s), START_POINT(*s), END_POINT(*s)) > STRAIGHT_TOL ||
        point_line_dist(CONTROL2(*s), START_POINT(*s), END_POINT(*s)) > STRAIGHT_TOL)
      continue;
    SPLINE_DEGREE(*s) = LINEARTYPE;
    CONTROL1(*s) = START_POINT(*s);
    CONTROL2(*s) = END_POINT(*s);
  }
}

/* The current position of vertex VI (the shared point that starts spline VI
   and ends the one before it) in a list of N splines.  */
/* Do the two lines A->B and B->C run straight on through B: a gentle enough
   turn, and B close enough to the line from A to C?  */
static gboolean collinear(at_real_coord a, at_real_coord b, at_real_coord c)
{
  double abx = b.x - a.x, aby = b.y - a.y, bcx = c.x - b.x, bcy = c.y - b.y;
  double la = hypot(abx, aby), lb = hypot(bcx, bcy);

  if (la < 1e-9 || lb < 1e-9)
    return TRUE; /* a zero-length piece: fold it away */
  if ((abx * bcx + aby * bcy) / (la * lb) < MERGE_COS)
    return FALSE;
  return point_line_dist(b, a, c) < MERGE_TOL;
}

/* Join each run of consecutive, nearly collinear lines in LIST into a single
   line, in place (the array only ever shrinks).  A closed outline usually
   starts in the middle of an edge, so the last and first lines are the two
   halves of one edge; they are joined too.  */
static void merge_collinear(spline_list_type *list)
{
  unsigned n = SPLINE_LIST_LENGTH(*list), w = 0, r = 0;
  gboolean closed = !list->open;
  spline_type *d = SPLINE_LIST_DATA(*list);

  if (n < 2)
    return;

  while (r < n) {
    spline_type cur = d[r++];
    if (SPLINE_DEGREE(cur) == LINEARTYPE)
      while (r < n && SPLINE_DEGREE(d[r]) == LINEARTYPE &&
             collinear(START_POINT(cur), END_POINT(cur), END_POINT(d[r]))) {
        END_POINT(cur) = CONTROL2(cur) = END_POINT(d[r]);
        r++;
      }
    d[w++] = cur;
  }

  /* Rejoin the edge split across the start of a closed outline.  */
  if (closed && w >= 3 && SPLINE_DEGREE(d[w - 1]) == LINEARTYPE &&
      SPLINE_DEGREE(d[0]) == LINEARTYPE &&
      collinear(START_POINT(d[w - 1]), END_POINT(d[w - 1]), END_POINT(d[0]))) {
    START_POINT(d[0]) = CONTROL1(d[0]) = START_POINT(d[w - 1]);
    w--;
  }

  SPLINE_LIST_LENGTH(*list) = w;
}

static at_real_coord vertex_at(spline_list_type *list, unsigned n, gboolean closed, unsigned vi)
{
  if (vi < n)
    return START_POINT(SPLINE_LIST_ELT(*list, vi));
  /* vi == n: the far end of an open list.  */
  (void)closed;
  return END_POINT(SPLINE_LIST_ELT(*list, n - 1));
}

/* Move vertex VI to P, updating both splines that meet there and shifting
   each one's adjacent Bezier handle by the same offset so its tangent is
   kept.  */
static void move_vertex(spline_list_type *list, unsigned n, gboolean closed, unsigned vi,
                        at_real_coord p)
{
  at_real_coord old = vertex_at(list, n, closed, vi);
  double ddx = p.x - old.x, ddy = p.y - old.y;
  int in_spline, out_spline;

  out_spline = (vi < n) ? (int)vi : -1;
  if (closed)
    in_spline = (int)((vi == 0 ? n : vi) - 1);
  else
    in_spline = (vi == 0) ? -1 : (int)(vi - 1);

  if (out_spline >= 0) {
    spline_type *s = &SPLINE_LIST_ELT(*list, out_spline);
    START_POINT(*s) = p;
    CONTROL1(*s).x += ddx;
    CONTROL1(*s).y += ddy;
  }
  if (in_spline >= 0) {
    spline_type *s = &SPLINE_LIST_ELT(*list, in_spline);
    END_POINT(*s) = p;
    CONTROL2(*s).x += ddx;
    CONTROL2(*s).y += ddy;
  }
}

/* Which axis a line runs along, within 2.5 degrees: not a line (NONE), nearly
   horizontal (LEVEL) or nearly vertical (UPRIGHT).  */
enum { AXIS_NONE, AXIS_LEVEL, AXIS_UPRIGHT };

static int edge_axis(spline_type *s)
{
  at_real_coord a, b;
  double dx, dy;

  if (SPLINE_DEGREE(*s) != LINEARTYPE)
    return AXIS_NONE;
  a = START_POINT(*s);
  b = END_POINT(*s);
  dx = b.x - a.x;
  dy = b.y - a.y;
  if (hypot(dx, dy) < MIN_EDGE)
    return AXIS_NONE;
  if (fabs(dy) <= NEARLY_UPRIGHT * fabs(dx))
    return AXIS_LEVEL;
  if (fabs(dx) <= NEARLY_UPRIGHT * fabs(dy))
    return AXIS_UPRIGHT;
  return AXIS_NONE;
}

/* Snap near-axis lines in LIST onto their axis, but only where it keeps the
   corners square: a line is levelled or set upright only when the edges it
   meets run along the other axis (or it is the free end of an open path).
   This squares up a shape whose edges are all near an axis -- a slightly
   rotated rectangle, a logo -- while leaving a genuinely slanted edge, or one
   lone near-axis edge of a star or a diamond, where it is.  */
static void upright(spline_list_type *list)
{
  unsigned i, n = SPLINE_LIST_LENGTH(*list);
  gboolean closed = !list->open;
  int *axis;

  /* A closed outline of a single spline is a loop, not an edge.  */
  if (closed && n < 2)
    return;

  axis = g_new(int, n);
  for (i = 0; i < n; i++)
    axis[i] = edge_axis(&SPLINE_LIST_ELT(*list, i));

  for (i = 0; i < n; i++) {
    spline_type *s = &SPLINE_LIST_ELT(*list, i);
    unsigned vstart = i, vend = (closed ? (i + 1) % n : i + 1);
    int prev = closed ? (int)(i == 0 ? n - 1 : i - 1) : (i == 0 ? -1 : (int)i - 1);
    int next = closed ? (int)((i + 1) % n) : (i + 1 == n ? -1 : (int)i + 1);
    int want = (axis[i] == AXIS_LEVEL) ? AXIS_UPRIGHT : AXIS_LEVEL;
    at_real_coord a, b;

    if (axis[i] == AXIS_NONE)
      continue;
    /* Keep the corners square: snap only when the edges on both sides run
       along the other axis (a missing neighbour, at an open end, is fine).  */
    if (prev >= 0 && axis[prev] != want)
      continue;
    if (next >= 0 && axis[next] != want)
      continue;

    a = START_POINT(*s);
    b = END_POINT(*s);
    if (axis[i] == AXIS_LEVEL) {
      double target = 0.5 * (a.y + b.y);
      if (fabs(target - a.y) > LEVEL_REACH || fabs(target - b.y) > LEVEL_REACH)
        continue;
      move_vertex(list, n, closed, vstart, (at_real_coord){a.x, target, a.z});
      b = END_POINT(*s); /* the far end may have shifted if it is shared */
      move_vertex(list, n, closed, vend, (at_real_coord){b.x, target, b.z});
    } else {
      double target = 0.5 * (a.x + b.x);
      if (fabs(target - a.x) > LEVEL_REACH || fabs(target - b.x) > LEVEL_REACH)
        continue;
      move_vertex(list, n, closed, vstart, (at_real_coord){target, a.y, a.z});
      b = END_POINT(*s);
      move_vertex(list, n, closed, vend, (at_real_coord){target, b.y, b.z});
    }
  }

  g_free(axis);
}

void snap_lines(spline_list_type *list)
{
  if (SPLINE_LIST_LENGTH(*list) == 0)
    return;
  straighten(list);
  merge_collinear(list);
  upright(list);
}
