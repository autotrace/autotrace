/*
 * SPDX-FileCopyrightText: © 2026 AutoTrace contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* oklab.c: sRGB -> OKLab conversion for perceptual colour distance.  See
   oklab.h for the interface and the reference. */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "oklab.h"

#include <math.h>

/* One sRGB channel (0..255) to linear light (0..1). */
static double srgb_to_linear(guint8 c)
{
  double x = c / 255.0;

  return x <= 0.04045 ? x / 12.92 : pow((x + 0.055) / 1.055, 2.4);
}

at_oklab at_srgb_to_oklab(guint8 r, guint8 g, guint8 b)
{
  double lr = srgb_to_linear(r);
  double lg = srgb_to_linear(g);
  double lb = srgb_to_linear(b);
  double l = 0.4122214708 * lr + 0.5363325363 * lg + 0.0514459929 * lb;
  double m = 0.2119034982 * lr + 0.6806995451 * lg + 0.1073969566 * lb;
  double s = 0.0883024619 * lr + 0.2817188376 * lg + 0.6299787005 * lb;
  double l_ = cbrt(l);
  double m_ = cbrt(m);
  double s_ = cbrt(s);
  at_oklab o;

  o.l = 0.2104542553 * l_ + 0.7936177850 * m_ - 0.0040720468 * s_;
  o.a = 1.9779984951 * l_ - 2.4285922050 * m_ + 0.4505937099 * s_;
  o.b = 0.0259040371 * l_ + 0.7827717662 * m_ - 0.8086757660 * s_;
  return o;
}

double at_oklab_distance2(const at_oklab *x, const at_oklab *y)
{
  double dl = x->l - y->l;
  double da = x->a - y->a;
  double db = x->b - y->b;

  return dl * dl + da * da + db * db;
}
