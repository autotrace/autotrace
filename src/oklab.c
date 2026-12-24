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

/* One linear-light channel (0..1) back to an 8-bit sRGB sample (0..255),
   clamped and rounded. */
static guint8 linear_to_srgb(double x)
{
  double s;

  if (x <= 0.0)
    return 0;
  if (x >= 1.0)
    return 255;
  s = x <= 0.0031308 ? 12.92 * x : 1.055 * pow(x, 1.0 / 2.4) - 0.055;
  if (s <= 0.0)
    return 0;
  if (s >= 1.0)
    return 255;
  return (guint8)(s * 255.0 + 0.5);
}

at_color at_oklab_to_srgb(const at_oklab *o)
{
  double l_ = o->l + 0.3963377774 * o->a + 0.2158037573 * o->b;
  double m_ = o->l - 0.1055613458 * o->a - 0.0638541728 * o->b;
  double s_ = o->l - 0.0894841775 * o->a - 1.2914855480 * o->b;
  double l = l_ * l_ * l_;
  double m = m_ * m_ * m_;
  double s = s_ * s_ * s_;
  double lr = 4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s;
  double lg = -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s;
  double lb = -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s;
  at_color c;

  c.r = linear_to_srgb(lr);
  c.g = linear_to_srgb(lg);
  c.b = linear_to_srgb(lb);
  return c;
}
