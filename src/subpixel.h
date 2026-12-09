/*
 * SPDX-FileCopyrightText: © 2026 AutoTrace contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* subpixel.h: place outline edges at sub-pixel positions, read from the
   anti-aliased pixels across them (issues #348, #435), and put back sharp
   corners that anti-aliasing has rounded (issue #438).  */

#ifndef SUBPIXEL_H
#define SUBPIXEL_H

#include "autotrace.h"
#include "input.h"

/* The coverage field for sub-pixel edge placement: the luminance of every
   pixel of BITMAP, scaled to 0.0 (black) .. 1.0 (white), stored row-major
   (index row * width + col).  Compute it before the bitmap is modified,
   since snap-antialiasing, despeckling and colour reduction each erase the
   blend band the placement reads.  Returns a g_new array of width * height
   gfloats, or NULL for an empty bitmap; free it with g_free.  */
extern gfloat *subpixel_coverage(const at_bitmap *bitmap);

/* Displace the integer outline VERTEX onto the sub-pixel 0.5 iso-contour of
   the coverage field COV (WIDTH by HEIGHT).  The search runs along the
   coverage gradient -- which points straight across the anti-aliased band,
   perpendicular to the edge (radial on a circle) and smooth from vertex to
   vertex, so it does not depend on the single-pixel zig-zag of the pixel
   staircase.  The vertex moves to the nearest 0.5 crossing along it.  VERTEX
   and the result are in outline coordinates (x = column, y measured up from
   the bottom), as pxl-outline produces.  Where the gradient is too weak or no
   crossing is near, the vertex is returned unchanged.  */
extern at_real_coord subpixel_displace(const gfloat *cov, unsigned width, unsigned height,
                                       at_coord vertex);

/* Corner restoration (#438).  PTS[0..N) is a closed polyline of outline
   points (the sub-pixel-displaced edge, when subpixel-edges is on).  At the
   bend PTS[I], fit a straight line to the edge a short way out on either side,
   skipping the rounded tip itself.  If both sides are straight and meet at a
   sharp angle, and their intersection lies within a pixel or so of PTS[I],
   that intersection is the corner the rounding took off: it is written to
   *TIP, *SKIP is set to how many points on each side of I the rounded tip
   spans (to be dropped), and TRUE is returned.  A smooth curve such as a
   circle fits no such intersection, so FALSE is returned and it is left
   alone.  LEFT_ROOM and RIGHT_ROOM are how many points lie between I and the
   neighbouring corner on each side, so the line fit does not reach past them
   into the next edge.  */
extern gboolean subpixel_restore_corner(const at_real_coord *pts, unsigned n, unsigned i,
                                        unsigned left_room, unsigned right_room, at_real_coord *tip,
                                        unsigned *skip);

#endif /* not SUBPIXEL_H */
