/*
 * SPDX-FileCopyrightText: © 2026 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* centerline-cat.h: centerline pixels via the Chordal Axis Transform
   (issue #350), the alternative to pixel thinning selected by
   at_fitting_opts_type.centerline_method == AT_CENTERLINE_CAT. */

#ifndef CENTERLINE_CAT_H
#define CENTERLINE_CAT_H

#include "autotrace.h"
#include "color.h"
#include "exception.h"
#include "pxl-outline.h"

/* Trace the outline of each colour region (with its holes), triangulate it
   and reduce it to its chordal axis.  Returns open pixel outlines, one per
   axis branch (closed ones for a ring-shaped region), coloured like the
   region and ready for the fitter -- the CAT alternative to thinning followed
   by find_centerline_pixels().  BG_COLOR should be non-NULL so the outline
   tracer cuts holes (as find_outline_pixels needs); without it a region's
   holes are not subtracted.  A region whose outline cannot be triangulated
   (degenerate, e.g. one pixel wide) contributes no branch rather than
   failing the whole trace. */
pixel_outline_list_type
find_centerline_pixels_cat(at_bitmap *bitmap, at_color *bg_color, at_progress_func notify_progress,
                           gpointer progress_data, at_testcancel_func test_cancel,
                           gpointer testcancel_data, at_exception_type *exp);

#endif /* not CENTERLINE_CAT_H */
