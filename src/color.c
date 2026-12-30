/*
 * Copyright (C) 2000, 2001, 2002 Martin Weber
 * SPDX-FileCopyrightText: © 2000-2002 Martin Weber
 * SPDX-FileCopyrightText: © 2002-2003 Masatake YAMATO
 * SPDX-FileCopyrightText: © 2017-2025 Peter Lemenkov
 * SPDX-FileCopyrightText: © 2019 Jürgen Weigert
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "intl.h"
#include "color.h"
#include "exception.h"

#include <string.h>

at_color *at_color_new(unsigned char r, unsigned char g, unsigned char b)
{
  at_color *color;
  color = g_new(at_color, 1);
  color->r = r;
  color->g = g;
  color->b = b;
  return color;
}

at_color *at_color_parse(const gchar *string, GError **err)
{
  GError *local_err = NULL;
  unsigned char c[6];
  int i;

  if (!string)
    return NULL;
  else if (string[0] == '\0')
    return NULL;
  else if (strlen(string) != 6) {
    g_set_error(err, AT_ERROR, AT_ERROR_WRONG_COLOR_STRING, _("color string is too short: %s"),
                string);
    return NULL;
  }

  for (i = 0; i < 6; i++) {
    int digit = g_ascii_xdigit_value(string[i]);

    if (digit < 0) {
      g_set_error(&local_err, AT_ERROR, AT_ERROR_WRONG_COLOR_STRING,
                  _("wrong char in color string: %c"), string[i]);
      g_propagate_error(err, local_err);
      return NULL;
    }
    c[i] = digit;
  }
  return at_color_new((unsigned char)(16 * c[0] + c[1]), (unsigned char)(16 * c[2] + c[3]),
                      (unsigned char)(16 * c[4] + c[5]));
}

at_color *at_color_copy(const at_color *original)
{
  if (original == NULL)
    return NULL;

  return at_color_new(original->r, original->g, original->b);
}

gboolean at_color_equal(const at_color *c1, const at_color *c2)
{
  if (c1 == c2 || ((c1->r == c2->r) && (c1->g == c2->g) && (c1->b == c2->b)))
    return TRUE;

  return FALSE;
}

void at_color_set(at_color *c, unsigned char r, unsigned char g, unsigned char b)
{
  g_return_if_fail(c);
  c->r = r;
  c->g = g;
  c->b = b;
}

/* Per-component getters (#574).  at_color_new, at_color_set and at_color_copy
   already let a client write a colour without touching the members; these
   complete the pair for reading, so a client need not reach into the struct at
   all, which lets its layout change later (#574) without breaking it.  A NULL
   colour warns through g_critical and returns 0.  */

unsigned char at_color_get_r(const at_color *color)
{
  g_return_val_if_fail(color, 0);
  return color->r;
}

unsigned char at_color_get_g(const at_color *color)
{
  g_return_val_if_fail(color, 0);
  return color->g;
}

unsigned char at_color_get_b(const at_color *color)
{
  g_return_val_if_fail(color, 0);
  return color->b;
}

unsigned char at_color_luminance(const at_color *color)
{
  return ((unsigned char)((color->r) * 0.30 + (color->g) * 0.59 + (color->b) * 0.11 + 0.5));
}

void at_color_free(at_color *color)
{
  g_free(color);
}

GType at_color_get_type(void)
{
  static GType our_type = 0;
  if (our_type == 0)
    our_type = g_boxed_type_register_static("AtColor", (GBoxedCopyFunc)at_color_copy,
                                            (GBoxedFreeFunc)at_color_free);
  return our_type;
}
