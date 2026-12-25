/*
 * SPDX-FileCopyrightText: © 2026 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* watershed.h: hierarchical-watershed colour-region segmentation, an
   edge-aware alternative to median-cut colour quantisation (src/median.c).

   It forms regions by a minimum-spanning-forest watershed on the 4-connected
   pixel graph and cuts the merge hierarchy at a single "detail" level, after

     L. Najman, J. Cousty, B. Perret, "Playing with Kruskal: Algorithms for
     Minimum Spanning Forests" (hierarchical watershed), ISMM 2013;
     J. Cousty, G. Bertrand, L. Najman, M. Couprie, "Watershed Cuts:
     Minimum Spanning Forests and the Drop of Water Principle",
     IEEE TPAMI 31(8), 2009.

   The design follows vtracer's frontend/watershed.rs
   (visioncortex/vtracer, MIT-OR-Apache-2.0), reusing its edge weight,
   volume-extinction persistence and detail-to-region-count mapping.

   Like quantize() this rewrites BITMAP in place, painting every pixel its
   region's mean colour, so the rest of the pipeline (find_outline_pixels(),
   fitting) is unchanged.  Issue #582. */

#ifndef WATERSHED_H
#define WATERSHED_H

#include "autotrace.h"
#include "exception.h"
#include "progress.h"
#include <glib.h>

/* Segment BITMAP into edge-aware colour regions and paint each pixel its
   region's mean colour, in place.

   DETAIL selects where to cut the merge hierarchy: the target region count is
   round(2^(DETAIL/25.5)), so every +25.5 roughly doubles it and 0 collapses
   the image to a single region.  MIN_AREA absorbs any region smaller than that
   many pixels into its most colour-similar neighbour (0 or 1 keeps them all).

   BG_COLOR, when not NULL, is treated as an extra target colour exactly as in
   quantize(): a pixel is painted the background colour when its original
   colour is at least as close to it as to its region's mean, so a background
   region is left for find_outline_pixels() to drop.

   CANCEL may be NULL; when it isn't, the pass polls it and returns early with
   BITMAP left unchanged, exactly as the caller expects from quantize().  Only
   1- and 3-plane bitmaps are handled; anything else raises a fatal exception
   in EXP, as quantize() does.  */
extern void watershed_segment(at_bitmap *bitmap, unsigned detail, unsigned min_area,
                              const at_color *bg_color, cancel_hook *cancel,
                              at_exception_type *exp);

#endif /* not WATERSHED_H */
