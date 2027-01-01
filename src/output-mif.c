/*
 * Copyright (C) 2001 Per Grahn
 * SPDX-FileCopyrightText: © 2001 Martin Weber
 * SPDX-FileCopyrightText: © 2001 Per Grahn
 * SPDX-FileCopyrightText: © 2002-2003 Masatake YAMATO
 * SPDX-FileCopyrightText: © 2003 Mario Kleiner
 * SPDX-FileCopyrightText: © 2017-2025 Peter Lemenkov
 * SPDX-FileCopyrightText: © 2020 Han Mertens
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "spline.h"
#include "color.h"
#include "output-mif.h"
#include "logreport.h"
#include "exception.h"
#include "autotrace.h"
#include "autotrace-private.h"
#include <math.h>
#include <glib.h>

typedef struct {
  gchar tag[16]; /* a name from named_colors, or R255G255B255 */
  at_color c;
} ColorT;

typedef struct {
  int llx;
  int lly;
  int urx;
  int ury;
  gfloat dpi;
} BboxT;

/*===========================================================================
  Return a color name based on RGB value
===========================================================================*/
static const struct {
  at_color c;
  const gchar *name;
} named_colors[] = {
    {{0, 0, 0}, "Black"},    {{255, 0, 0}, "Red"},       {{0, 255, 0}, "Green"},
    {{0, 0, 255}, "Blue"},   {{255, 255, 0}, "Yellow"},  {{255, 0, 255}, "Magenta"},
    {{0, 255, 255}, "Cyan"}, {{255, 255, 255}, "White"},
};

static void colorstring(gchar *tag, gsize size, const at_color *c)
{
  for (gsize i = 0; i < G_N_ELEMENTS(named_colors); i++) {
    if (at_color_equal(c, &named_colors[i].c)) {
      g_snprintf(tag, size, "%s", named_colors[i].name);
      return;
    }
  }
  g_snprintf(tag, size, "R%.3dG%.3dB%.3d", c->r, c->g, c->b);
}

/* The colour an object is drawn with: clockwise lists are holes showing the
   background, if there is one.  */
static at_color list_color(const at_splines_type *shape, const spline_list_type *list)
{
  if (list->clockwise && shape->background_color != NULL)
    return *shape->background_color;
  return list->color;
}

/*===========================================================================
 Convert Bezier Spline
===========================================================================*/
static gfloat bezpnt(gfloat t, gfloat z1, gfloat z2, gfloat z3, gfloat z4)
{
  gfloat temp, t1;
  /* Determine ordinate on Bezier curve at length "t" on curve */
  if (t < (gfloat)0.0) {
    t = (gfloat)0.0;
  }
  if (t > (gfloat)1.0) {
    t = (gfloat)1.0;
  }
  t1 = ((gfloat)1.0 - t);
  temp = t1 * t1 * t1 * z1 + (gfloat)3.0 * t * t1 * t1 * z2 + (gfloat)3.0 * t * t * t1 * z3 +
         t * t * t * z4;
  return (temp);
}

/*===========================================================================
  Print a point
===========================================================================*/
static void print_coord(FILE *f, const BboxT *cbox, gfloat x, gfloat y)
{
  fprintf(f, "  <Point %.2f %.2f>\n", x * 72.0 / cbox->dpi, (cbox->ury - y + 1) * 72.0 / cbox->dpi);
}

/*===========================================================================
  Main conversion routine
===========================================================================*/
int output_mif_writer(FILE *ps_file, gchar *name, int llx, int lly, int urx, int ury,
                      at_output_opts_type *opts, spline_list_array_type shape, at_msg_func msg_func,
                      gpointer msg_data, gpointer user_data)
{
  unsigned this_list;
  int i;
  ColorT col_tbl[256];
  int n_ctbl = 0;
  at_color curr_color = {0, 0, 0};
  BboxT cbox = {llx, lly, urx, ury, (gfloat)opts->dpi};

  /* Collect the colours in use into a table; MIF wants them declared up
     front as a colour catalog and referenced by tag from the objects.  */
  for (this_list = 0; this_list < SPLINE_LIST_ARRAY_LENGTH(shape); this_list++) {
    spline_list_type list = SPLINE_LIST_ARRAY_ELT(shape, this_list);
    curr_color = list_color(&shape, &list);

    for (i = 0; i < n_ctbl; i++)
      if (at_color_equal(&curr_color, &col_tbl[i].c))
        break;

    if (i >= n_ctbl) {
      colorstring(col_tbl[n_ctbl].tag, sizeof(col_tbl[n_ctbl].tag), &curr_color);
      col_tbl[n_ctbl].c = curr_color;
      n_ctbl++;
      if (n_ctbl > 255) {
        at_exception_type exp = at_exception_new(msg_func, msg_data);

        at_exception_fatal(&exp, "MIF: too many colors");
        return -1;
      }
    }
  }

  /* File header and the catalog, one CMYK entry per colour.  */
  fprintf(ps_file, "<MIFFile 4.00> #%s\n<Units Upt>\n<ColorCatalog\n", at_version(TRUE));

  for (i = 0; i < n_ctbl; i++) {
    int c, m, y, k;
    c = k = 255 - col_tbl[i].c.r;
    m = 255 - col_tbl[i].c.g;
    if (m < k)
      k = m;
    y = 255 - col_tbl[i].c.b;
    if (y < k)
      k = y;
    c -= k;
    m -= k;
    y -= k;
    fprintf(ps_file,
            " <Color <ColorTag %s><ColorCyan %d><ColorMagenta %d>"
            "<ColorYellow %d><ColorBlack %d>>\n",
            col_tbl[i].tag, c * 100 / 255, m * 100 / 255, y * 100 / 255, k * 100 / 255);
  }
  fprintf(ps_file, ">\n");

  fprintf(ps_file,
          "<Frame\n"
          " <Pen 15>\n"
          " <Fill 15>\n"
          " <PenWidth  0.2 pt>\n"
          " <Separation 0>\n"
          " <BRect  0.0 pt 0.0 pt %.1f pt %.1f pt>\n",
          (urx - llx) * 72.0 / cbox.dpi, (ury - lly) * 72.0 / cbox.dpi);

  /* One PolyLine per outline, curves flattened into line segments.  */
  for (this_list = 0; this_list < SPLINE_LIST_ARRAY_LENGTH(shape); this_list++) {
    unsigned this_spline;
    gboolean smooth;

    spline_list_type list = SPLINE_LIST_ARRAY_ELT(shape, this_list);
    spline_type first = SPLINE_LIST_ELT(list, 0);

    curr_color = list_color(&shape, &list);
    for (i = 0; i < n_ctbl; i++)
      if (at_color_equal(&curr_color, &col_tbl[i].c))
        break;

    fprintf(ps_file, " %s\n",
            (shape.centerline || list.open) ? "<PolyLine <Fill 15><Pen 0>"
                                            : "<Polygon <Fill 0><Pen 15>");
    fprintf(ps_file, "  <ObColor `%s'>\n", col_tbl[i].tag);

    print_coord(ps_file, &cbox, START_POINT(first).x, START_POINT(first).y);
    smooth = FALSE;
    for (this_spline = 0; this_spline < SPLINE_LIST_LENGTH(list); this_spline++) {
      spline_type s = SPLINE_LIST_ELT(list, this_spline);

      if (SPLINE_DEGREE(s) == LINEARTYPE) {
        print_coord(ps_file, &cbox, END_POINT(s).x, END_POINT(s).y);
      } else {
        gfloat temp;
        gfloat dt = (gfloat)(1.0 / 7.0);
        for (temp = dt; fabs(temp - (gfloat)1.0) > dt; temp += dt) {
          print_coord(ps_file, &cbox,
                      bezpnt(temp, START_POINT(s).x, CONTROL1(s).x, CONTROL2(s).x, END_POINT(s).x),
                      bezpnt(temp, START_POINT(s).y, CONTROL1(s).y, CONTROL2(s).y, END_POINT(s).y));
        }
      }
    }
    fprintf(ps_file, "  <Smoothed %s>\n", smooth ? "Yes" : "No");
    fprintf(ps_file, " >\n");
  }
  fprintf(ps_file, ">\n");
  return 0;
}
