/*
 * SPDX-FileCopyrightText: © 2026 AutoTrace contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* shapes.h: recognise simple geometric primitives in a fitted outline
   (issue #349).  The first step straightens near-straight edges and squares
   up the ones that are almost horizontal or vertical, so that technical
   drawings, logos and CNC/laser art trace as exact lines rather than as
   slightly wavy or slightly skewed curves.  */

#ifndef SHAPES_H
#define SHAPES_H

#include "spline.h"

/* Snap the splines of one assembled outline in place: turn a spline that is
   straight to within a fraction of a pixel into an exact line, and move a
   line that runs within 2.5 degrees of horizontal or vertical onto that
   axis, keeping the shared endpoints joined.  Operates on LIST alone; the
   caller skips outlines that share a colour border, where moving an endpoint
   would open a gap against the neighbouring region.  */
extern void snap_lines(spline_list_type *list);

#endif /* not SHAPES_H */
