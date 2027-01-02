/*
 * Copyright (C) 2000, 2001 Martin Weber
 * SPDX-FileCopyrightText: © 2000 Bernhard Herzog
 * SPDX-FileCopyrightText: © 2000-2002 Martin Weber
 * SPDX-FileCopyrightText: © 2000-2003 Masatake YAMATO
 * SPDX-FileCopyrightText: © 2001 Per Grahn
 * SPDX-FileCopyrightText: © 2017-2025 Peter Lemenkov
 * SPDX-FileCopyrightText: © 2020 Han Mertens
 * SPDX-FileCopyrightText: © 2020 uglygus
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "spline.h"
#include "color.h"
#include "output-eps.h"
#include "gradient.h"
#include "autotrace.h"
#include "autotrace-private.h"
#include <math.h>
#include <glib.h>

/* Output macros.  */

/* This should be used for outputting a string S on a line by itself.  */
#define OUT_LINE(s) fprintf(ps_file, "%s\n", s)

/* These output their arguments, preceded by the indentation.  */
#define OUT(...) fprintf(ps_file, __VA_ARGS__)

/* These macros just output their arguments.  */
#define OUT_REAL(r)                                                                                \
  do {                                                                                             \
    double _r = (r);                                                                               \
    double _rr = round(_r);                                                                        \
    double _frac = fabs(_r - _rr);                                                                 \
    /* Print an in-range, non-zero integer-valued coordinate as a plain integer,                   \
       skipping glibc's costly float formatter (printf_fp) that dominates a dense                  \
       trace (#620).  nearbyint() rounds per the current FP rounding mode just as                  \
       "%.0f" does, but never raises FE_INEXACT; |_r| < 2^53 keeps the value an                    \
       exact integer inside gint64's range on every platform.  So the fast path                    \
       emits byte-for-byte what "%.0f" would; zero (a tiny negative still prints                   \
       "-0"), out-of-range and fractional values fall through to the original. */                  \
    gint64 _v = (_frac < 0.0001 && fabs(_r) < 0x1p53) ? (gint64)nearbyint(_r) : 0;                 \
    if (_v != 0)                                                                                   \
      fprintf(ps_file, "%" G_GINT64_FORMAT " ", _v);                                               \
    else                                                                                           \
      fprintf(ps_file, _frac < 0.0001 ? "%.0f " : "%.3f ", _r);                                    \
  } while (0)

/* For a PostScript command with two real arguments, e.g., lineto.  OP
   should be a constant string.  */
#define OUT_COMMAND2(first, second, op)                                                            \
  do {                                                                                             \
    OUT_REAL(first);                                                                               \
    OUT_REAL(second);                                                                              \
    OUT(op "\n");                                                                                  \
  } while (0)

/* For a PostScript command with six real arguments, e.g., curveto.
   Again, OP should be a constant string.  */
#define OUT_COMMAND6(first, second, third, fourth, fifth, sixth, op)                               \
  do {                                                                                             \
    OUT_REAL(first);                                                                               \
    OUT_REAL(second);                                                                              \
    OUT(" ");                                                                                      \
    OUT_REAL(third);                                                                               \
    OUT_REAL(fourth);                                                                              \
    OUT(" ");                                                                                      \
    OUT_REAL(fifth);                                                                               \
    OUT_REAL(sixth);                                                                               \
    OUT(" " op " \n");                                                                             \
  } while (0)

/* This should be called before the others in this file.  It opens the
   output file `OUTPUT_NAME.ps', and writes some preliminary boilerplate. */

/* TRUE if any outline in SHAPE carries a gradient fill (#440).  */
static gboolean shape_has_gradient(spline_list_array_type shape)
{
  unsigned i;

  for (i = 0; i < SPLINE_LIST_ARRAY_LENGTH(shape); i++)
    if (SPLINE_LIST_ARRAY_ELT(shape, i).gradient != NULL)
      return TRUE;
  return FALSE;
}

static int output_eps_header(FILE *ps_file, gchar *name, int llx, int lly, int urx, int ury,
                             gboolean has_gradient)
{
  g_autoptr(GDateTime) date = g_date_time_new_now_local();
  g_autofree gchar *time = g_date_time_format(date, "%a %b %e %H:%M:%S %Y");

  OUT_LINE("%!PS-Adobe-3.0 EPSF-3.0");
  OUT("%%%%Creator: Adobe Illustrator by %s\n", at_version(TRUE));
  OUT("%%%%Title: %s\n", name);
  OUT("%%%%CreationDate: %s\n", time);
  OUT("%%%%BoundingBox: %d %d %d %d\n", llx, lly, urx, ury);
  OUT_LINE("%%DocumentData: Clean7Bit");
  /* A gradient fill uses `shfill', a LanguageLevel 3 operator (#440).  */
  if (has_gradient)
    OUT_LINE("%%LanguageLevel: 3");
  OUT_LINE("%%EndComments");

  /* Prolog to define Illustrator commands.
   *
   * The s and S commands are not used at the moment and could be
   * removed or commented out.
   *
   * Calling f in *U is not really the right thing to do, but since all
   * paths are simply filled currently, this is the easiest solution.
   */

  OUT_LINE("%%BeginProlog");
  OUT_LINE("/bd { bind def } bind def");
  OUT_LINE("/incompound false def");
  OUT_LINE("/m { moveto } bd");
  OUT_LINE("/l { lineto } bd");
  OUT_LINE("/c { curveto } bd");
  OUT_LINE("/F { incompound not {fill} if } bd");
  OUT_LINE("/f { closepath F } bd");
  OUT_LINE("/S { stroke } bd");
  OUT_LINE("/*u { /incompound true def } bd");
  OUT_LINE("/*U { /incompound false def f} bd");
  OUT_LINE("/k { setcmykcolor } bd"); /* must symbol k for CorelDraw 3/4 */
  OUT_LINE("/K { k } bd");
  OUT_LINE("%%EndProlog");
  OUT_LINE("%%BeginSetup"); /* needed for CorelDraw 3/4 */
  OUT_LINE("%%EndSetup");   /* needed for CorelDraw 3/4 */

  return 0;
}

/* Paint a gradient-filled region that starts at outline START: build one path
   from its outer contour and every hole that follows (the consecutive outlines
   sharing its colour and gradient), clip to the lot so the holes subtract (the
   nonzero winding `clip' excludes an oppositely wound hole), then paint the
   axial shading inside it with the LanguageLevel 3 `shfill' operator (#440).  */
static void out_eps_gradient(FILE *ps_file, spline_list_array_type shape, unsigned start)
{
  spline_list_type lead = SPLINE_LIST_ARRAY_ELT(shape, start);
  GString *dict = at_gradient_shading_dict(lead.gradient);
  unsigned i;

  OUT_LINE("gsave");
  for (i = start; i < SPLINE_LIST_ARRAY_LENGTH(shape); i++) {
    spline_list_type list = SPLINE_LIST_ARRAY_ELT(shape, i);
    spline_type first;
    unsigned this_spline;

    if (i > start &&
        (list.gradient == NULL || list.open || !at_color_equal(&list.color, &lead.color) ||
         !at_gradient_equal(list.gradient, lead.gradient)))
      break;
    first = SPLINE_LIST_ELT(list, 0);
    OUT_COMMAND2(START_POINT(first).x, START_POINT(first).y, "m");
    for (this_spline = 0; this_spline < SPLINE_LIST_LENGTH(list); this_spline++) {
      spline_type s = SPLINE_LIST_ELT(list, this_spline);

      if (SPLINE_DEGREE(s) == LINEARTYPE)
        OUT_COMMAND2(END_POINT(s).x, END_POINT(s).y, "l");
      else
        OUT_COMMAND6(CONTROL1(s).x, CONTROL1(s).y, CONTROL2(s).x, CONTROL2(s).y, END_POINT(s).x,
                     END_POINT(s).y, "c");
    }
    OUT_LINE("closepath");
  }
  OUT_LINE("clip");
  OUT("%s shfill\n", dict->str);
  OUT_LINE("grestore");
  g_string_free(dict, TRUE);
}

/* This outputs the PostScript code which produces the shape in
   SHAPE.  */

static void out_splines(FILE *ps_file, spline_list_array_type shape)
{
  unsigned this_list;
  spline_list_type list;
  /* Whether a flat-colour compound path has been opened (*u) and still needs
     its closing *U, and whether that group is stroked rather than filled.  */
  gboolean any_flat = FALSE;
  gboolean last_stroke = FALSE;

  at_color last_color = {0, 0, 0};

  for (this_list = 0; this_list < SPLINE_LIST_ARRAY_LENGTH(shape); this_list++) {
    unsigned this_spline;
    int c, m, y, k;
    spline_type first;
    /* An open or centerline outline is stroked; a closed one is filled.  */
    gboolean stroke;

    list = SPLINE_LIST_ARRAY_ELT(shape, this_list);
    first = SPLINE_LIST_ELT(list, 0);
    stroke = shape.centerline || list.open;

    if (list.gradient != NULL && !stroke) {
      /* A gradient fill is self-contained (its own gsave ... grestore); the
         leader of a region paints its whole compound path (outer contour and
         holes), so close any open flat compound path first, then emit on the
         leader only and skip the holes it already drew (#440).  */
      if (at_gradient_fill_leads(&shape, this_list, shape.centerline)) {
        if (any_flat) {
          OUT_LINE("*U");
          any_flat = FALSE;
        }
        out_eps_gradient(ps_file, shape, this_list);
      }
      continue;
    }

    /* Start a new flat group on a change of colour or of paint mode, so a fill
       and a stroke never share one compound path (its deferred fill would be
       stroked).  */
    if (!any_flat || !at_color_equal(&list.color, &last_color) || stroke != last_stroke) {
      if (any_flat)
        OUT_LINE("*U");
      c = k = 255 - list.color.r;
      m = 255 - list.color.g;
      if (m < k)
        k = m;
      y = 255 - list.color.b;
      if (y < k)
        k = y;
      c -= k;
      m -= k;
      y -= k;
      /* symbol k is used for CorelDraw 3/4 compatibility */
      OUT("%.3f %.3f %.3f %.3f %s\n", (double)c / 255.0, (double)m / 255.0, (double)y / 255.0,
          (double)k / 255.0, stroke ? "K" : "k");
      OUT_LINE("*u");
      last_color = list.color;
      last_stroke = stroke;
      any_flat = TRUE;
    }
    OUT_COMMAND2(START_POINT(first).x, START_POINT(first).y, "m");

    for (this_spline = 0; this_spline < SPLINE_LIST_LENGTH(list); this_spline++) {
      spline_type s = SPLINE_LIST_ELT(list, this_spline);

      if (SPLINE_DEGREE(s) == LINEARTYPE)
        OUT_COMMAND2(END_POINT(s).x, END_POINT(s).y, "l");
      else
        OUT_COMMAND6(CONTROL1(s).x, CONTROL1(s).y, CONTROL2(s).x, CONTROL2(s).y, END_POINT(s).x,
                     END_POINT(s).y, "c");
    }
    /* A closed centerline, such as a ring, ends where it starts: close it,
       so that its stroke joins there (#482).  */
    if (shape.centerline && !list.open)
      OUT_LINE("closepath");
    if (SPLINE_LIST_ARRAY_LENGTH(shape) > 0)
      OUT_LINE((shape.centerline || list.open) ? "S" : "f");
  }
  if (any_flat)
    OUT_LINE("*U");
}

int output_eps_writer(FILE *ps_file, gchar *name, int llx, int lly, int urx, int ury,
                      at_output_opts_type *opts, spline_list_array_type shape, at_msg_func msg_func,
                      gpointer msg_data, gpointer user_data)
{
  int result;

  result = output_eps_header(ps_file, name, llx, lly, urx, ury, shape_has_gradient(shape));
  if (result != 0)
    return result;

  OUT_LINE("1 setlinecap");  /* set shape of line ends for stroke (0=butt,1=round, 2=square) */
  OUT_LINE("1 setlinejoin"); /* set shape of corners for stroke (0=miter,1=round, 2=bevel */

  out_splines(ps_file, shape);

  OUT_LINE("%%Trailer");
  OUT_LINE("%%EOF");
  return 0;
}
