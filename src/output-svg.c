/*
 * Copyright (C) 1999, 2000, 2001 Bernhard Herzog
 * SPDX-FileCopyrightText: © 2000-2001 Martin Weber
 * SPDX-FileCopyrightText: © 2001 Per Grahn
 * SPDX-FileCopyrightText: © 2001-2003 Masatake YAMATO
 * SPDX-FileCopyrightText: © 2017-2025 Peter Lemenkov
 * SPDX-FileCopyrightText: © 2022 EdwardTheLegend
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "spline.h"
#include "autotrace-private.h"
#include "color.h"
#include "output-svg.h"
#include "gradient.h"
#include "arc.h"
#include <math.h>

/* Emit one path-data coordinate.  "%g" spends most of a dense trace inside
   glibc's float formatter (printf_fp), yet almost every fill/outline
   coordinate is an exact pixel boundary -- an integer -- which "%g" prints as
   plain digits with no point or exponent when |v| < 1e6 (#620).  Print those
   directly and skip the formatter.  Everything else falls through to "%g"
   unchanged: a zero (possibly signed, which "%g" shows as "-0"), a value at or
   above 1e6 (where "%g" uses exponent form), and any fractional value.

   nearbyint() gives the nearest integer without raising FE_INEXACT, unlike
   floor()/rint(), which raise it for a fractional value (GCC inlines them as
   roundsd without the suppress-precision bit) and would fault a client that
   traps FE_INEXACT.  The "v == nearbyint(v)" test is exact on purpose: a
   tolerance would misprint a near-integer such as 5.00003, which "%g" shows
   with decimals at that magnitude.  v is then integral and in range, so
   (long)v is exact. */
static void svg_coord(FILE *file, double v)
{
  if (v != 0.0 && v == nearbyint(v) && fabs(v) < 1e6)
    fprintf(file, "%ld", (long)v);
  else
    fprintf(file, "%g", v);
}

/* Emit a path-data command: its letter, then its N coordinates separated by
   single spaces, exactly as "%c%g %g..." did, with each coordinate routed
   through svg_coord().  */
static void svg_path_cmd(FILE *file, char cmd, const double *v, unsigned n)
{
  unsigned i;

  fputc(cmd, file);
  for (i = 0; i < n; i++) {
    if (i > 0)
      fputc(' ', file);
    svg_coord(file, v[i]);
  }
}

/* With -preserve-width the centerline fitter stores the distance from each
   point to the edge of the stroke, scaled by the width weight factor, in the
   z coordinate.  Average it over the stroke and double it to get a stroke
   width in pixels.  */
static gfloat stroke_width(spline_list_type list, gfloat width_weight_factor)
{
  gfloat sum = 0;
  unsigned n = 0;

  for (unsigned i = 0; i < SPLINE_LIST_LENGTH(list); i++) {
    spline_type s = SPLINE_LIST_ELT(list, i);

    sum += START_POINT(s).z + END_POINT(s).z;
    n += 2;
  }
  return n ? 2 * sum / n / width_weight_factor : 0;
}

/* Emit a <defs> entry for every outline that leads a gradient-filled path
   (#440), with an id derived from its index, so that out_splines() can fill
   the compound path with url(#gradN).  The gradient line and the overall
   drawing share one coordinate system, flipped in y the same way.  */
static void out_gradient_defs(FILE *file, spline_list_array_type shape, int height)
{
  unsigned this_list;
  gboolean opened = FALSE;

  for (this_list = 0; this_list < SPLINE_LIST_ARRAY_LENGTH(shape); this_list++) {
    spline_list_type list = SPLINE_LIST_ARRAY_ELT(shape, this_list);
    at_gradient *g = list.gradient;
    unsigned s;

    if (!at_gradient_fill_leads(&shape, this_list, shape.centerline))
      continue;
    if (!opened) {
      fputs("<defs>\n", file);
      opened = TRUE;
    }
    if (g->type == AT_GRADIENT_RADIAL)
      /* A radial gradient: the circle centred on P1 with radius RADIUS, its
         colour running out from the focal point P2 (#440).  */
      fprintf(file,
              "<radialGradient id=\"grad%u\" gradientUnits=\"userSpaceOnUse\" "
              "cx=\"%g\" cy=\"%g\" r=\"%g\" fx=\"%g\" fy=\"%g\">\n",
              this_list, g->p1.x, height - g->p1.y, g->radius, g->p2.x, height - g->p2.y);
    else
      fprintf(file,
              "<linearGradient id=\"grad%u\" gradientUnits=\"userSpaceOnUse\" "
              "x1=\"%g\" y1=\"%g\" x2=\"%g\" y2=\"%g\">\n",
              this_list, g->p1.x, height - g->p1.y, g->p2.x, height - g->p2.y);
    for (s = 0; s < g->n_stops; s++)
      fprintf(file, "<stop offset=\"%g\" stop-color=\"#%02x%02x%02x\"/>\n", g->stops[s].offset,
              g->stops[s].color.r, g->stops[s].color.g, g->stops[s].color.b);
    fputs(g->type == AT_GRADIENT_RADIAL ? "</radialGradient>\n" : "</linearGradient>\n", file);
  }
  if (opened)
    fputs("</defs>\n", file);
}

static void out_splines(FILE *file, spline_list_array_type shape, int height, gboolean separate)
{
  unsigned this_list;
  spline_list_type list;
  at_color last_color = {0, 0, 0};
  gboolean last_had_gradient = FALSE;
  gboolean last_stroke = FALSE;
  /* Every stroke gets its own width, and so its own path element.  */
  gboolean widths = shape.centerline && shape.preserve_width;

  for (this_list = 0; this_list < SPLINE_LIST_ARRAY_LENGTH(shape); this_list++) {
    unsigned this_spline;
    spline_type first;
    gboolean has_gradient;
    /* An open or centerline outline is stroked; a closed one is filled.  A
       path paints one way, so a change of paint mode starts a new one.  */
    gboolean stroke;

    list = SPLINE_LIST_ARRAY_ELT(shape, this_list);
    first = SPLINE_LIST_ELT(list, 0);
    stroke = shape.centerline || list.open;
    has_gradient = list.gradient != NULL && !stroke;

    /* With -svg-separate-paths, each stroke too, so that it can be
       selected on its own (#112).  A filled outline stays in the path of
       its colour, where its holes are; a gradient region's outer contour and
       holes likewise share one compound path (same colour and gradient, both
       filled), so the holes subtract instead of painting as shapes (#440).  A
       flat path also breaks when the paint mode (fill vs stroke) changes or the
       previous outline was a gradient fill, so the kinds never mix. */
    if (has_gradient ? at_gradient_fill_leads(&shape, this_list, shape.centerline)
                     : (this_list == 0 || widths || (separate && stroke) ||
                        !at_color_equal(&list.color, &last_color) || last_had_gradient ||
                        stroke != last_stroke)) {
      if (this_list > 0) {
        /* Close the path we are ending by its own paint mode (last_stroke),
           not the incoming outline's: a fill is closed with z, a stroke is
           not, so an outgoing stroke never gets a spurious closing segment. */
        if (!last_stroke)
          fputs("z", file);
        fputs("\"/>\n", file);
      }
      if (has_gradient)
        /* A gradient fill names the <defs> entry this compound path leads
           (#440); its holes continue the path below.  */
        fprintf(file, "<path style=\"fill:url(#grad%u); stroke:none;", this_list);
      else
        fprintf(file, "<path style=\"%s:#%02x%02x%02x; %s:none;",
                (shape.centerline || list.open) ? "stroke" : "fill", list.color.r, list.color.g,
                list.color.b, (shape.centerline || list.open) ? "fill" : "stroke");
      if (widths)
        /* Round caps make a dot, whose centerline has no length, visible.  */
        fprintf(file, " stroke-width:%.2f; stroke-linecap:round; stroke-linejoin:round;",
                stroke_width(list, shape.width_weight_factor));
      fputs("\" d=\"", file);
    }
    if (SPLINE_LIST_LENGTH(list) == 1 && spline_is_arc(first)) {
      /* A circle or ellipse (issue #349): two 180-degree elliptical arcs.
         rx lies along THETA (radians, counter-clockwise in model space), so
         under the y-flip the SVG x-axis-rotation is -THETA.  The sweep flag
         carries the outline's winding, so a ring keeps its hole. */
      double cx = first.v[0].x, cy = first.v[0].y, rx, ry, th;
      if (SPLINE_DEGREE(first) == CIRCLETYPE) {
        rx = ry = first.v[1].x;
        th = 0.0;
      } else {
        rx = first.v[1].x;
        ry = first.v[1].y;
        th = first.v[2].x;
      }
      double ct = cos(th), st = sin(th);
      double sx = cx + rx * ct, sy = cy + rx * st; /* phi = 0  */
      double ax = cx - rx * ct, ay = cy - rx * st; /* phi = pi */
      double rot = fabs(th) < 1e-9 ? 0.0 : -th * 180.0 / G_PI;
      int sweep = list.clockwise ? 0 : 1;
      svg_path_cmd(file, 'M', (double[]){sx, height - sy}, 2);
      /* An arc command interleaves the flags with the coordinates, so emit
         its "rx ry rot", then the fixed large-arc/sweep flags, then the two
         endpoint coordinates. */
      svg_path_cmd(file, 'A', (double[]){rx, ry, rot}, 3);
      fprintf(file, " 0 %d ", sweep);
      svg_coord(file, ax);
      fputc(' ', file);
      svg_coord(file, height - ay);
      svg_path_cmd(file, 'A', (double[]){rx, ry, rot}, 3);
      fprintf(file, " 0 %d ", sweep);
      svg_coord(file, sx);
      fputc(' ', file);
      svg_coord(file, height - sy);
      last_color = list.color;
    } else {
      svg_path_cmd(file, 'M', (double[]){START_POINT(first).x, height - START_POINT(first).y}, 2);
      for (this_spline = 0; this_spline < SPLINE_LIST_LENGTH(list); this_spline++) {
        spline_type s = SPLINE_LIST_ELT(list, this_spline);

        if (SPLINE_DEGREE(s) == LINEARTYPE) {
          svg_path_cmd(file, 'L', (double[]){END_POINT(s).x, height - END_POINT(s).y}, 2);
        } else {
          svg_path_cmd(file, 'C',
                       (double[]){CONTROL1(s).x, height - CONTROL1(s).y, CONTROL2(s).x,
                                  height - CONTROL2(s).y, END_POINT(s).x, height - END_POINT(s).y},
                       6);
        }
        last_color = list.color;
      }
    }
    /* A closed centerline, such as a ring, ends where it starts.  Close
       it, so that the stroke joins there rather than ending in two caps
       (#480).  It may share its path with other strokes, so close it
       here, not where the path ends.  */
    if (shape.centerline && !list.open)
      fputs("z", file);
    last_had_gradient = has_gradient;
    last_stroke = stroke;
  }
  /* With no spline lists the loop never ran and `list` is unset, so guard
     this read the way the other writers do (output-pdf.c, output-eps.c). */
  if (SPLINE_LIST_ARRAY_LENGTH(shape) > 0 && !(shape.centerline || list.open))
    fputs("z", file);
  if (SPLINE_LIST_ARRAY_LENGTH(shape) > 0)
    fputs("\"/>\n", file);
}

/* The SVG/CSS suffix for a resize unit (issue #52).  */
static const char *unit_suffix(at_output_dimension_unit unit)
{
  switch (unit) {
  case AT_UNIT_PT:
    return "pt";
  case AT_UNIT_PC:
    return "pc";
  case AT_UNIT_MM:
    return "mm";
  case AT_UNIT_CM:
    return "cm";
  case AT_UNIT_IN:
    return "in";
  case AT_UNIT_PERCENT:
    return "%";
  case AT_UNIT_PX:
  default:
    return "px";
  }
}

int output_svg_writer(FILE *file, gchar *name, int llx, int lly, int urx, int ury,
                      at_output_opts_type *opts, spline_list_array_type shape, at_msg_func msg_func,
                      gpointer msg_data, gpointer user_data)
{
  int width = urx - llx;
  int height = ury - lly;
  fputs("<?xml version=\"1.0\" standalone=\"yes\"?>\n", file);
  if (opts != NULL && (opts->new_width > 0 || opts->new_height > 0) && width > 0 && height > 0) {
    /* Resize (#52): give the <svg> the requested width and/or height and
       scale the drawing through a viewBox of the traced pixel bounds.  With
       only one of the two, the other keeps the aspect ratio.  */
    double w = opts->new_width;
    double h = opts->new_height;
    const char *u = unit_suffix(opts->unit);
    if (w <= 0)
      w = h * width / height;
    else if (h <= 0)
      h = w * height / width;
    fprintf(file,
            "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"%g%s\" height=\"%g%s\""
            " viewBox=\"0 0 %d %d\">\n",
            w, u, h, u, width, height);
  } else
    fprintf(file, "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"%d\" height=\"%d\">\n", width,
            height);

  out_gradient_defs(file, shape, height);
  out_splines(file, shape, height, opts != NULL && opts->svg_separate_paths);
  fputs("</svg>\n", file);

  return 0;
}
