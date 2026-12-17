/*
 * SPDX-FileCopyrightText: © 2026 AutoTrace contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* arc.h: recognise circles and ellipses in a fitted outline (issue #349),
   and flatten an arc-typed spline back to cubic Beziers for writers that
   cannot express an arc.  See arc.c for the packing of an arc spline's
   point array and for the algorithm. */

#ifndef ARC_H
#define ARC_H

#include "spline.h"

/* TRUE if S is a circle or ellipse spline (degree AT_CIRCLETYPE or
   AT_ELLIPSETYPE), whose point array is packed as arc.c describes rather
   than holding Bezier control points. */
extern gboolean spline_is_arc(spline_type s);

/* If LIST is a single closed outline that a circle or an ellipse fits
   within a conservative tolerance, replace it with one arc spline.  Left
   unchanged otherwise.  Mirrors snap_lines() in taking one assembled
   outline. */
extern void recognize_arcs(spline_list_type *list);

/* Return a new spline list of four cubic Beziers that approximate the arc
   spline S (which spline_is_arc() must accept).  The cubics run clockwise in
   model (y-up) space when CLOCKWISE is TRUE, matching the winding the
   original ring carried, so a nonzero-rule writer still sees the hole.  The
   caller owns the result and frees it with free_spline_list(). */
extern spline_list_type flatten_arc(spline_type s, gboolean clockwise);

/* TRUE if any outline in SHAPE is a single arc spline. */
extern gboolean spline_list_array_has_arcs(spline_list_array_type shape);

/* Return a copy of SHAPE in which every arc spline is replaced by the
   cubics of flatten_arc(), for a writer that cannot emit arcs.  Every
   outline in the copy owns a freshly allocated point array; gradient
   pointers are shared with SHAPE, so free the copy with
   free_flattened_arcs(), not free_spline_list_array(). */
extern spline_list_array_type flatten_arcs(spline_list_array_type shape);

/* Free a copy returned by flatten_arcs(): frees each outline's point array
   and the outline array, but not the shared gradients or background. */
extern void free_flattened_arcs(spline_list_array_type *shape);

#endif /* not ARC_H */
