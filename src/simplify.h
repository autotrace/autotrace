/*
 * SPDX-FileCopyrightText: © 2026 AutoTrace contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#ifndef SIMPLIFY_H
#define SIMPLIFY_H

#include "spline.h"

/* Curve-simplification pass (issue #581).  Re-fit each smooth (corner-free)
   run of cubic Beziers in LIST with the fewest cubics that stay within
   TOLERANCE pixels of the fitted curve, after Philip J. Schneider's fit
   (Graphics Gems I, 1990).  A run is replaced only when the re-fit uses
   strictly fewer cubics, so the pass never grows a path and never moves it
   more than TOLERANCE at the samples; corners and non-cubic splines (lines,
   arcs) are kept in place.  CORNER_THRESHOLD is the angle, in degrees, below
   which the join between two cubics counts as a corner (the same convention as
   the fitter's -corner-threshold).  TOLERANCE <= 0 is a no-op.

   Inspired by vtracer's simplify.rs (visioncortex/vtracer, MIT-OR-Apache-2.0)
   and paper.js's simplify; both re-fit smooth runs with Schneider's method.

   TEST_CANCEL, if not NULL, is polled once per smooth run; when it returns TRUE
   the pass stops at once and leaves LIST untouched, so a client that cancels
   mid-trace is not made to wait out the whole pass. */
extern void simplify_spline_list(spline_list_type *list, gfloat tolerance, gfloat corner_threshold,
                                 at_testcancel_func test_cancel, gpointer testcancel_data);

#endif /* not SIMPLIFY_H */
