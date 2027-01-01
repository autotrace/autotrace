/*
 * SPDX-FileCopyrightText: © 2027 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#ifndef REFINE_H
#define REFINE_H

/* refine.h: optional post-fit refinement of the fitted Bezier control points
   against the input image (autotrace issue #354).

   After the usual fit, the control points of the cubic splines are nudged by
   gradient descent so the *rendered* fill matches the input pixels more
   closely, at a FIXED node count -- no splits, no merges.  The render uses
   cairo (the same rasteriser librsvg draws SVG with), so "looks closer" is
   measured the way a viewer sees the output, in OKLab perceptual colour.

   This is an optional feature: it is a no-op unless the library was built with
   cairo (HAVE_CAIRO).  It is internal -- not part of the installed API -- and
   is driven from at_splines_new() when the caller asks for it.

   The refinement is conservative by construction:
     - corners and the anchors of line art stay put (only the control handles
       of curves, and the anchors of smooth curve-curve joins, move);
     - each point's total displacement is bounded (a trust region);
     - and a whole-image no-regression gate reverts everything if the
       perceptual loss did not actually drop, so a trace is never made worse. */

#include "autotrace.h"

/* Knobs for the gradient descent.  refine_opts_default() fills in the values
   validated on the #341 trace-quality corpus; a caller normally only varies
   the iteration count (0 disables the pass entirely). */
typedef struct {
  int iterations;        /* gradient-descent steps; 0 disables refinement */
  gdouble learning_rate; /* Adam step scale */
  gdouble regularizer;   /* weight of the displacement penalty */
  gdouble epsilon;       /* finite-difference probe, device pixels */
  gdouble max_step;      /* per-coordinate per-iteration clamp, pixels */
  gdouble trust;         /* max total displacement of a point, pixels */
} refine_opts;

/* Fill RO with the validated defaults (25 iterations). */
void refine_opts_default(refine_opts *ro);

/* TRUE when the library was built with cairo, so refine_splines() can do real
   work; FALSE when it is the no-op stub.  A caller can skip preparing the
   original bitmap (an expensive copy) when refinement cannot run. */
gboolean refine_available(void);

/* Refine the cubic control points of SPLINES so the rendered fill matches
   ORIGINAL (the input bitmap, 1-plane grey or 3-plane RGB) more closely.
   SPLINES is modified in place; its node count is unchanged.  A no-op when
   built without cairo, when RO->iterations is 0, for centerline/stroked output,
   or when there is nothing movable.  Never worsens the trace (see the
   no-regression gate in refine.h's header comment).

   TEST_CANCEL (with TESTCANCEL_DATA), if non-NULL, is polled during the pass;
   refinement is a potentially long operation that runs after the fit, so a
   client's cancel must still take effect.  Returns TRUE if it stopped early
   because cancellation was requested -- the caller must then discard SPLINES
   and report cancellation (return NULL) as at_splines_new_full() does -- and
   FALSE otherwise (completed, or nothing to do).

   NOTIFY_PROGRESS (with PROGRESS_DATA), if non-NULL, is called once per
   iteration with a fraction in (0,1]; the caller scales it into the slice of
   the overall progress range it reserved for refinement. */
gboolean refine_splines(at_spline_list_array_type *splines, const at_bitmap *original,
                        const refine_opts *ro, at_testcancel_func test_cancel,
                        gpointer testcancel_data, at_progress_func notify_progress,
                        gpointer progress_data);

#endif /* not REFINE_H */
