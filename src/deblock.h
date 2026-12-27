/*
 * SPDX-FileCopyrightText: © 2026 AutoTrace contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#ifndef DEBLOCK_H
#define DEBLOCK_H

#include "autotrace.h"
#include "progress.h"

/* deblock.c: remove the 8x8 block-edge artefacts of a block-coded image (a
   JPEG, or a copy of one saved in another format) before it is traced
   (issue #437).

   A JPEG codes each 8x8 block on its own and rounds each block's brightness
   in coarse steps, leaving a small step at every block edge.  Where a tone
   changes slowly those steps decide which flat colour a whole block gets, and
   the trace follows the block grid as a staircase.

   The block grid is found from the image itself: the mean step between
   neighbouring pixels peaks at one position in every eight, across and down,
   at every block edge (not only every other one, which a 16 px pattern would
   show).  Where it does, each small step at a block edge is spread evenly over
   the eight pixels around it, so the pixels in the middle of a block hardly
   move; larger steps, which are real edges, are left alone.  This is the same
   treatment as the deblocking filters of ITU-T H.263 Annex J and MPEG-4
   Part 2 Annex F.3.1.  Ported from VectorCraft's deblock.rs (MIT OR
   Apache-2.0), storytold/vectorcraft at 0aea8fe.

   MODE chooses how aggressively steps are smoothed, after the number of
   colours the trace will keep: DEBLOCK_BLACK_AND_WHITE for a two-colour
   trace, DEBLOCK_FEW_COLORS for up to 16 colours, DEBLOCK_MANY_COLORS for
   more (or full colour).

   BITMAP is modified in place when a block grid is found; an image with no
   block grid (line art, an 8x-enlarged picture, a 16 px pattern, or one too
   small to measure) is left untouched.  Only the grey (1 plane) and RGB
   (3 plane) layouts the tracer handles are processed; any other is left as
   is.  CANCEL may be NULL; when the client cancels mid-pass the bitmap is
   left unchanged. */

typedef enum { DEBLOCK_BLACK_AND_WHITE, DEBLOCK_FEW_COLORS, DEBLOCK_MANY_COLORS } deblock_mode;

void deblock_bitmap(at_bitmap *bitmap, deblock_mode mode, cancel_hook *cancel);

#endif /* DEBLOCK_H */
