/*
 * SPDX-FileCopyrightText: © 2026 AutoTrace contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#ifndef PALETTE_H
#define PALETTE_H

#include "autotrace.h"
#include "progress.h"

/* Snap every pixel to the nearest colour of a fixed palette (issue #580).

   Each pixel is replaced by the PALETTE entry closest to it in OKLab (see
   oklab.h), so colour distance matches how different two colours actually
   look.  Run before tracing, it reduces the image to the palette, and the
   tracer then forms one region per palette colour: a way to map artwork onto
   brand colours or a limited ink/vinyl set.

   PALETTE is N colours (N == 0 or PALETTE == NULL leaves the image
   untouched).  BITMAP is modified in place and keeps its plane count: a
   3-plane pixel takes the entry's RGB, a 1-plane (grey) pixel the entry's
   luminance, since a one-plane buffer cannot hold an arbitrary colour.

   BACKGROUND, when not NULL, is the client's -background-color: a pixel whose
   original colour exactly matches it is left untouched, so the colour-exact
   background exclusion that runs later still recognises it rather than seeing
   a snapped colour (as for binarize_adaptive()).

   CANCEL is the client's remembered cancel hook (it may be NULL): the pass
   polls it before allocating and once per row, and returns early on cancel,
   so a large image can be interrupted here as everywhere else. */
void snap_to_palette(at_bitmap *bitmap, const at_color *palette, unsigned n,
                     const at_color *background, cancel_hook *cancel);

#endif /* not PALETTE_H */
