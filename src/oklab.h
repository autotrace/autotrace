/*
 * SPDX-FileCopyrightText: © 2026 AutoTrace contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#ifndef OKLAB_H
#define OKLAB_H

#include "color.h"
#include <glib.h>

/* A minimal sRGB -> OKLab conversion for perceptual colour distance.

   OKLab (Björn Ottosson, 2020) is a colour space whose Euclidean distance
   approximates perceived colour difference far better than raw RGB does, so
   "these two colours look alike" becomes a plain distance comparison.  Only
   the forward transform and a squared distance are needed here; both are
   small and exact.

   Reference: Björn Ottosson, "A perceptual color space for image processing"
   (https://bottosson.github.io/posts/oklab/).  The transform matches the one
   in vtracer (visioncortex/vtracer, crates/vtracer/src/colorfit/oklab.rs). */

typedef struct {
  double l;
  double a;
  double b;
} at_oklab;

/* The OKLab coordinates of an 8-bit sRGB colour. */
at_oklab at_srgb_to_oklab(guint8 r, guint8 g, guint8 b);

/* The 8-bit sRGB colour of an OKLab coordinate, the inverse of
   at_srgb_to_oklab().  Values outside the sRGB gamut are clamped to 0..255 per
   channel.  Used to turn a perceptual (OKLab) average back into a colour. */
at_color at_oklab_to_srgb(const at_oklab *o);

/* The squared Euclidean distance between two OKLab colours.  Squared to skip
   the square root: it is monotonic with the distance, which is all the
   nearest-colour search needs. */
double at_oklab_distance2(const at_oklab *x, const at_oklab *y);

#endif /* not OKLAB_H */
