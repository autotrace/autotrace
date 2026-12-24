/*
 * SPDX-FileCopyrightText: © 2026 AutoTrace contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#ifndef BINARIZE_H
#define BINARIZE_H

#include "autotrace.h"
#include "progress.h"

/* Adaptive (local) binarisation for scanned or unevenly-lit artwork
   (issue #579).

   Bradley–Roth adaptive thresholding: each pixel becomes black (foreground)
   when its grey intensity is more than SENSITIVITY percent below the mean of
   the surrounding WINDOW x WINDOW block, and white otherwise.  A local mean
   copes with shadows and uneven lighting that a single global cutoff cannot.

   The block mean is read from a summed-area table (integral image), so the
   whole pass is one sweep, O(pixels), whatever the window size.

   WINDOW is the block side in pixels; 0 auto-derives about 1/8 of the shorter
   image dimension (the value suggested by the paper).  SENSITIVITY is the
   percentage below the local mean, the paper's t (15.0 is a good default).

   BITMAP is modified in place to a black-and-white image with the same plane
   count (1 grey or 3 RGB; any other count is left untouched).  Both outline
   and centerline tracing then run on the clean two-colour result.

   BACKGROUND, when not NULL, is the client's -background-color: a pixel whose
   original colour exactly matches it is left untouched rather than forced to
   black or white, so the colour-exact background exclusion that runs later
   (quantisation, the outline finders) still recognises it.  Without this a
   binarised background pixel would become plain white, no longer match, and be
   traced as a shape.

   CANCEL is the client's remembered cancel hook (it may be NULL): the pass
   polls it before allocating the summed-area table and once per row during
   both sweeps, and returns early if the client has asked to cancel, so a large
   scan can be interrupted here as everywhere else.  The caller checks the hook
   after the call and returns NULL on cancel, so an interrupted pass may leave
   BITMAP half-converted.

   Reference: D. Bradley and G. Roth, "Adaptive Thresholding using the
   Integral Image", Journal of Graphics Tools 12(2), 2007.  Inspired by
   vtracer (visioncortex/vtracer, crates/vtracer/src/frontend/binary.rs). */
void binarize_adaptive(at_bitmap *bitmap, unsigned window, gfloat sensitivity,
                       const at_color *background, cancel_hook *cancel);

#endif /* not BINARIZE_H */
