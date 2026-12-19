/*
 * SPDX-FileCopyrightText: © 2026 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* centerline-cat.c: centerline pixels via the Chordal Axis Transform.  See
   centerline-cat.h.

   find_outline_pixels() already orders each outside outline (counter-
   clockwise) ahead of its holes (clockwise, issue #379), so a new group
   starts at every counter-clockwise outline.  Each group's outline and holes
   become the constrained edges of one triangulation (src/cdt.c); its chordal
   axis (src/chordal-axis.c) is emitted as open pixel outlines for the fitter. */

#include "centerline-cat.h"

#include <glib.h>
#include <math.h>

#include "cdt.h"
#include "chordal-axis.h"

/* The outline is simplified to within this many pixels before triangulating.
   A pixel staircase deviates about a pixel from the true edge, so this folds
   each staircase into one straight run -- without it the chordal axis of a
   diagonal stroke ladders into a double line -- while real corners, which
   deviate much more, are kept and the fitter smooths the rest. */
#define CAT_SIMPLIFY_EPSILON 1.5

/* Perpendicular distance from PTS[idx[k]] to the line through its arc ends. */
static double perp_dist(const cdt_pt *pts, const int *idx, int lo, int hi, int k)
{
  cdt_pt a = pts[idx[lo]], b = pts[idx[hi]], p = pts[idx[k]];
  double dx = (double)(b.x - a.x), dy = (double)(b.y - a.y);
  double len = hypot(dx, dy);
  if (len == 0.0)
    return hypot((double)(p.x - a.x), (double)(p.y - a.y));
  return fabs(dx * (double)(p.y - a.y) - dy * (double)(p.x - a.x)) / len;
}

/* One arc range idx[lo..hi] still to subdivide. */
typedef struct {
  int lo, hi;
} dp_range;

/* Ramer-Douglas-Peucker over the arc idx[0..n-1]; marks the vertices to keep
   (the caller keeps the two endpoints).  Iterative with an explicit stack and a
   work budget (total perpendicular-distance evaluations across *budget), so a
   pathological outline -- for example tens of thousands of two-pixel teeth,
   which drive the classic recursion both quadratic and arbitrarily deep -- can
   neither hang the pass nor overflow the call stack.  A normal outline finishes
   far under the budget and is unaffected; a degenerate one is simply left less
   simplified once the budget runs out. */
static void dp_simplify(const cdt_pt *pts, const int *idx, int n, double eps, gboolean *keep,
                        long *budget)
{
  if (n < 2)
    return;
  GArray *stack = g_array_new(FALSE, FALSE, sizeof(dp_range));
  dp_range whole = {0, n - 1};
  g_array_append_val(stack, whole);
  while (stack->len > 0 && *budget > 0) {
    dp_range r = g_array_index(stack, dp_range, stack->len - 1);
    g_array_set_size(stack, stack->len - 1);
    if (r.hi <= r.lo + 1)
      continue;
    int worst = -1;
    double wd = eps;
    for (int k = r.lo + 1; k < r.hi; k++) {
      if (--(*budget) <= 0)
        break; /* out of budget: stop refining (handled below) */
      double d = perp_dist(pts, idx, r.lo, r.hi, k);
      if (d > wd) {
        wd = d;
        worst = k;
      }
    }
    if (worst < 0)
      continue; /* every inner vertex within eps of the chord: drop them all */
    keep[idx[worst]] = TRUE;
    dp_range left = {r.lo, worst}, right = {worst, r.hi};
    g_array_append_val(stack, left);
    g_array_append_val(stack, right);
  }
  /* If the budget ran out, keep every vertex of this arc rather than collapsing
     the unscanned spans to chords: a dropped span would become a long straight
     edge that can cut across the stroke or leave cdt_build() a non-simple
     outline.  The pathological contour is then used essentially unsimplified --
     slower but correct -- while a normal one never reaches here. */
  if (*budget <= 0)
    for (int k = 0; k < n; k++)
      keep[idx[k]] = TRUE;
  g_array_free(stack, TRUE);
}

/* Simplify one pixel outline into OUT (a GArray of cdt_pt): drop consecutive
   duplicates, then Douglas-Peucker to CAT_SIMPLIFY_EPSILON so pixel staircases
   become straight runs.  Returns FALSE if fewer than three vertices remain (a
   degenerate, zero-area loop). */
static gboolean simplify_loop(const pixel_outline_type *o, GArray *out)
{
  g_array_set_size(out, 0);
  unsigned n = O_LENGTH(*o);
  if (n < 3)
    return FALSE;

  /* raw vertices, dropping consecutive duplicates and a repeated first==last */
  GArray *raw = g_array_new(FALSE, FALSE, sizeof(cdt_pt));
  for (unsigned i = 0; i < n; i++) {
    at_coord v = O_COORDINATE(*o, i);
    cdt_pt p = {v.x, v.y};
    if (raw->len > 0) {
      cdt_pt q = g_array_index(raw, cdt_pt, raw->len - 1);
      if (q.x == p.x && q.y == p.y)
        continue;
    }
    g_array_append_val(raw, p);
  }
  if (raw->len >= 2) {
    cdt_pt f = g_array_index(raw, cdt_pt, 0), l = g_array_index(raw, cdt_pt, raw->len - 1);
    if (f.x == l.x && f.y == l.y)
      g_array_set_size(raw, raw->len - 1);
  }
  int m = (int)raw->len;
  if (m < 3) {
    g_array_free(raw, TRUE);
    return FALSE;
  }

  /* Douglas-Peucker on the closed loop: anchor at vertex 0 and the vertex
     farthest from it, then simplify the two arcs between them. */
  const cdt_pt *P = (const cdt_pt *)raw->data;
  int far = 0;
  double best = -1;
  for (int i = 1; i < m; i++) {
    double d = hypot((double)(P[i].x - P[0].x), (double)(P[i].y - P[0].y));
    if (d > best) {
      best = d;
      far = i;
    }
  }
  gboolean *keep = g_new0(gboolean, m);
  keep[0] = keep[far] = TRUE;
  /* Shared work budget for both arcs, scaled with the outline: a normal outline
     needs O(m log m) distance evaluations and never reaches it, but it caps the
     near-quadratic cost of a pathological one (see dp_simplify). */
  long budget = 256L * m + 4096;
  int *arc = g_new(int, m + 1);
  for (int i = 0; i <= far; i++) /* arc 0..far */
    arc[i] = i;
  dp_simplify(P, arc, far + 1, CAT_SIMPLIFY_EPSILON, keep, &budget);
  int t = 0;
  for (int i = far; i < m; i++) /* arc far..(m-1)..0 */
    arc[t++] = i;
  arc[t++] = 0;
  dp_simplify(P, arc, t, CAT_SIMPLIFY_EPSILON, keep, &budget);

  for (int i = 0; i < m; i++)
    if (keep[i])
      g_array_append_val(out, P[i]);

  g_free(keep);
  g_free(arc);
  g_array_free(raw, TRUE);
  return out->len >= 3;
}

/* Append axis polyline I of A to RESULT as a pixel outline of COLOR. */
static void emit_path(const ca_axis *a, int i, at_color color, pixel_outline_list_type *result)
{
  gboolean closed = ca_path_closed(a, i);
  int len = ca_path_len(a, i);
  int upto = closed ? len - 1 : len; /* a closed path repeats its first point */
  if (upto < 2)
    return;

  pixel_outline_type o;
  o.data = g_array_new(FALSE, FALSE, sizeof(at_coord));
  o.clockwise = FALSE;
  o.color = color;
  o.open = !closed;

  for (int j = 0; j < upto; j++) {
    ca_pt p = ca_path_point(a, i, j);
    at_coord c;
    c.x = (gushort)CLAMP((long)llround(p.x), 0L, 65535L);
    c.y = (gushort)CLAMP((long)llround(p.y), 0L, 65535L);
    if (o.data->len > 0) { /* rounding can collapse adjacent points */
      at_coord last = g_array_index(o.data, at_coord, o.data->len - 1);
      if (last.x == c.x && last.y == c.y)
        continue;
    }
    g_array_append_val(o.data, c);
  }

  if (O_LENGTH(o) >= 2)
    g_array_append_val(result->data, o);
  else
    g_array_free(o.data, TRUE);
}

/* Triangulate one group -- OUTLINES[start] is the outside outline, the next
   COUNT-1 are its holes -- and append its chordal axis to RESULT. */
static void process_group(const pixel_outline_type *outlines, int start, int count,
                          at_testcancel_func test_cancel, gpointer testcancel_data,
                          pixel_outline_list_type *result)
{
  GArray *pts = g_array_new(FALSE, FALSE, sizeof(cdt_pt));
  GArray *sa = g_array_new(FALSE, FALSE, sizeof(int));
  GArray *sb = g_array_new(FALSE, FALSE, sizeof(int));
  GArray *tmp = g_array_new(FALSE, FALSE, sizeof(cdt_pt));
  gboolean ok = TRUE;

  for (int g = 0; g < count; g++) {
    /* Poll before each contour's simplification (recursive Douglas-Peucker can
       rescan a long outline), so a cancel is noticed without waiting out the
       whole pass.  Bailing leaves the group without an axis; the caller then
       rechecks and reports the cancel. */
    if (test_cancel && test_cancel(testcancel_data)) {
      ok = FALSE;
      break;
    }
    if (!simplify_loop(&outlines[start + g], tmp)) {
      if (g == 0) { /* the outside outline is degenerate: no axis for this group */
        ok = FALSE;
        break;
      }
      continue; /* a degenerate hole: skip it, keep the region */
    }
    int base = (int)pts->len;
    int m = (int)tmp->len;
    for (int i = 0; i < m; i++)
      g_array_append_val(pts, g_array_index(tmp, cdt_pt, i));
    for (int i = 0; i < m; i++) {
      int u = base + i, v = base + (i + 1) % m;
      g_array_append_val(sa, u);
      g_array_append_val(sb, v);
    }
  }

  /* Poll before the expensive triangulation and axis build so a client that
     cancels isn't made to wait through a large group.  A skipped build leaves
     this group without an axis; the caller rechecks and reports the cancel. */
  if (ok && pts->len >= 3 && !(test_cancel && test_cancel(testcancel_data))) {
    cdt_mesh *mesh = cdt_build((cdt_pt *)pts->data, (int)pts->len, (int *)sa->data, (int *)sb->data,
                               (int)sa->len);
    if (mesh) { /* NULL for a self-touching or otherwise non-simple outline */
      ca_axis *axis = ca_build(mesh);
      if (axis) {
        for (int i = 0; i < ca_npaths(axis); i++)
          emit_path(axis, i, outlines[start].color, result);
        ca_free(axis);
      }
      cdt_free(mesh);
    }
  }

  g_array_free(pts, TRUE);
  g_array_free(sa, TRUE);
  g_array_free(sb, TRUE);
  g_array_free(tmp, TRUE);
}

pixel_outline_list_type find_centerline_pixels_cat(at_bitmap *bitmap, at_color *bg_color,
                                                   at_progress_func notify_progress,
                                                   gpointer progress_data,
                                                   at_testcancel_func test_cancel,
                                                   gpointer testcancel_data, at_exception_type *exp)
{
  pixel_outline_list_type outlines = find_outline_pixels(
      bitmap, bg_color, notify_progress, progress_data, test_cancel, testcancel_data, exp);

  /* On cancel or a fatal exception find_outline_pixels frees its list and
     leaves data == NULL.  The caller does not free the pixels it gets back on
     those paths (see get_vectors), so return the same already-freed list --
     freeing it again here would dereference NULL. */
  if (outlines.data == NULL)
    return outlines;

  pixel_outline_list_type result;
  result.data = g_array_new(FALSE, FALSE, sizeof(pixel_outline_type));

  unsigned n = O_LIST_LENGTH(outlines);
  const pixel_outline_type *arr = &O_LIST_OUTLINE(outlines, 0);
  int gstart = -1;
  for (unsigned i = 0; i < n; i++) {
    if (!O_CLOCKWISE(arr[i])) { /* an outside outline begins a group */
      if (gstart >= 0)
        process_group(arr, gstart, (int)i - gstart, test_cancel, testcancel_data, &result);
      gstart = (int)i;
      if (test_cancel && test_cancel(testcancel_data)) {
        free_pixel_outline_list(&outlines);
        free_pixel_outline_list(&result); /* sets result.data = NULL */
        return result;
      }
    }
  }
  if (gstart >= 0)
    process_group(arr, gstart, (int)n - gstart, test_cancel, testcancel_data, &result);

  /* A cancel during the final group's build is only seen here: report it as no
     pixels (data == NULL), so an empty cancelled trace isn't taken for success
     by a caller that skips its own cancel check when nothing was produced. */
  if (test_cancel && test_cancel(testcancel_data)) {
    free_pixel_outline_list(&outlines);
    free_pixel_outline_list(&result); /* sets result.data = NULL */
    return result;
  }

  free_pixel_outline_list(&outlines);
  return result;
}
