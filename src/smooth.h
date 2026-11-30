/*
 * SPDX-FileCopyrightText: © 2026 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#ifndef SMOOTH_H
#define SMOOTH_H

#include "autotrace.h"
#include "exception.h"
#include "input.h"
#include "progress.h"
#include <glib.h>

/* Edge-preserving (bilateral) smoothing of a 1- or 3-plane bitmap, a
 * pre-pass for photographs (issue #441).  It replaces each pixel with a
 * weighted average of its neighbours, weighting each neighbour by its
 * distance (a Gaussian of SMOOTHNESS pixels) and by how close its colour
 * is (a fixed Gaussian).  Noise inside a region is averaged away, while an
 * edge, where neighbours across it differ a lot in colour, is kept because
 * those neighbours get almost no weight.  This gives the colour reduction
 * that follows fewer, cleaner regions.
 *
 * SMOOTHNESS is the spatial radius in pixels; 0 or less does nothing.
 *
 * CANCEL is asked once a row; on cancel the bitmap is left unchanged.
 */
extern void smooth_bitmap(at_bitmap *bitmap, gfloat smoothness, cancel_hook *cancel,
                          at_exception_type *exp);

#endif /* not SMOOTH_H */
