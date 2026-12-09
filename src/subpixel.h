/*
 * SPDX-FileCopyrightText: © 2026 AutoTrace contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* subpixel.h: place outline edges at sub-pixel positions, read from the
   anti-aliased pixels across them (issues #348, #435).  */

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

#endif /* not SUBPIXEL_H */
