/*
 * Copyright (C) 1999, 2000, 2001 Martin Weber
 * SPDX-FileCopyrightText: © 2001-2002 Martin Weber
 * SPDX-FileCopyrightText: © 2001-2003 Masatake YAMATO
 * SPDX-FileCopyrightText: © 2014 Khaled Hosny
 * SPDX-FileCopyrightText: © 2017-2025 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "byteorder.h"
#include "spline.h"
#include "color.h"
#include "output-cgm.h"
#include "autotrace.h"
#include "autotrace-private.h"
#include <string.h>
#include <glib.h>

#define CGM_BEGINMETAFILE 0x0020
#define CGM_BEGINPICTURE 0x0060
#define CGM_METAFILEVERSION 0x1022
#define CGM_METAFILEDESCRIPTION 0x1040

/* endianess independent IO functions */

static gboolean write16(FILE *fdes, uint16_t data)
{
  guchar buf[2];

  at_put_u16be(buf, data);
  return fwrite(buf, 1, sizeof buf, fdes) == sizeof buf;
}

static gboolean write8(FILE *fdes, uint8_t data)
{
  size_t count = 0;

  count = fwrite(&data, 1, 1, fdes);

  return count == sizeof(uint8_t);
}

static gboolean output_beginmetafilename(FILE *fdes, const char *string)
{
  size_t len = strlen(string);

  if (len + 1 < 0x001F)
    write16(fdes, (uint16_t)(CGM_BEGINMETAFILE + len + 1));
  else {
    write16(fdes, CGM_BEGINMETAFILE + 0x001F);
    write16(fdes, (uint16_t)(len + 1));
  }

  write8(fdes, (uint8_t)len);

  while (*string != '\0') {
    write8(fdes, *string);
    string++;
  }

  if (len % 2 == 0)
    write8(fdes, 0);

  return TRUE;
}

static gboolean output_beginpicture(FILE *fdes, const char *string)
{
  int len = strlen(string);

  if (len + 1 < 0x001F)
    write16(fdes, (uint16_t)(CGM_BEGINPICTURE + len + 1));
  else {
    write16(fdes, CGM_BEGINPICTURE + 0x001F);
    write16(fdes, (uint16_t)(len + 1));
  }

  write8(fdes, (uint8_t)len);

  while (*string != '\0') {
    write8(fdes, *string);
    string++;
  }

  if (len % 2 == 0)
    write8(fdes, 0);

  return TRUE;
}

static gboolean output_metafiledescription(FILE *fdes, const char *string)
{
  int len = strlen(string);

  if (len + 1 < 0x001F)
    write16(fdes, (uint16_t)(CGM_METAFILEDESCRIPTION + len + 1));
  else {
    write16(fdes, CGM_METAFILEDESCRIPTION + 0x001F);
    write16(fdes, (uint16_t)(len + 1));
  }

  write8(fdes, (uint8_t)len);

  while (*string != '\0') {
    write8(fdes, *string);
    string++;
  }

  if (len % 2 == 0)
    write8(fdes, 0);

  return TRUE;
}

/* CGM VDC integers are 16-bit here, so a coordinate must fit the signed 16-bit
   range (0x7FFF = 32767).  SCALE is 1.0 for a picture that already fits, which
   keeps the output byte-identical; for a larger one (issue #558 lifted the image
   dimension limit, so a coordinate can now exceed 65535 and used to wrap here,
   issue #590) it shrinks the whole picture uniformly into the range.

   vdc() converts a coordinate.  The VDC integers are signed, and a spline's
   control point can legitimately fall just outside the image (tangent-derived),
   so a scaled coordinate is clamped to the signed range, not to zero, and
   returned as its two's-complement encoding. */
static uint16_t vdc(double v, double scale)
{
  if (scale < 1.0) {
    double s = v * scale;
    long r = (long)(s < 0 ? s - 0.5 : s + 0.5); /* round to nearest */

    if (r < -32768)
      r = -32768;
    else if (r > 32767)
      r = 32767;
    return (uint16_t)(gint16)r;
  }
  return (uint16_t)v;
}

/* vdc_span() converts one of the VDC-extent bounds.  An extreme aspect ratio
   can round the short axis down to zero, which is a degenerate (zero-area)
   coordinate mapping for a reader, so a scaled extent is kept at least one unit
   the way the WMF writer's scaled_extent() is.  The extent passed in is always
   non-negative (the picture is 0..width by 0..height). */
static uint16_t vdc_span(double v, double scale)
{
  if (scale < 1.0) {
    long r = (long)(v * scale + 0.5); /* round to nearest; v >= 0 */

    if (r < 1)
      r = 1;
    else if (r > 32767)
      r = 32767;
    return (uint16_t)r;
  }
  return (uint16_t)v;
}

static void fold(double v, double *hi, double *lo)
{
  if (v > *hi)
    *hi = v;
  if (v < *lo)
    *lo = v;
}

/* Choose a uniform scale that maps every coordinate actually written into the
   signed 16-bit VDC range, so a large picture shrinks uniformly instead of
   being clipped (#590).  fit_one_spline() builds Bézier control points from
   unconstrained tangents, so a control point can fall outside the 0..width by
   0..height picture; the scale is taken from the real extrema of the written
   values (x and the y-flipped ury - y), not just the picture bounds.  A picture
   that already fits keeps a scale of exactly 1.0, so its output is unchanged. */
static double cgm_scale(spline_list_array_type shape, int llx, int lly, int urx, int ury)
{
  double hi = 0.0, lo = 0.0;
  unsigned i, j;

  fold(urx, &hi, &lo);
  fold(ury, &hi, &lo);
  fold(llx, &hi, &lo);
  fold(lly, &hi, &lo);

  for (i = 0; i < SPLINE_LIST_ARRAY_LENGTH(shape); i++) {
    spline_list_type list = SPLINE_LIST_ARRAY_ELT(shape, i);

    for (j = 0; j < SPLINE_LIST_LENGTH(list); j++) {
      spline_type s = SPLINE_LIST_ELT(list, j);

      fold(START_POINT(s).x, &hi, &lo);
      fold(ury - START_POINT(s).y, &hi, &lo);
      fold(END_POINT(s).x, &hi, &lo);
      fold(ury - END_POINT(s).y, &hi, &lo);
      if (SPLINE_DEGREE(s) != LINEARTYPE) {
        fold(CONTROL1(s).x, &hi, &lo);
        fold(ury - CONTROL1(s).y, &hi, &lo);
        fold(CONTROL2(s).x, &hi, &lo);
        fold(ury - CONTROL2(s).y, &hi, &lo);
      }
    }
  }

  double scale = 1.0;

  if (hi > 32767.0)
    scale = 32767.0 / hi;
  if (lo < -32768.0) {
    double s = -32768.0 / lo;

    if (s < scale)
      scale = s;
  }
  return scale;
}

int output_cgm_writer(FILE *cgm_file, gchar *name, int llx, int lly, int urx, int ury,
                      at_output_opts_type *opts, spline_list_array_type shape, at_msg_func msg_func,
                      gpointer msg_data, gpointer user_data)
{
  unsigned this_list;
  const char *version_string = at_version(TRUE);
  double scale = cgm_scale(shape, llx, lly, urx, ury);

  output_beginmetafilename(cgm_file, name);

  write16(cgm_file, CGM_METAFILEVERSION);
  write16(cgm_file, 0x0002);

  g_autofree char *des = g_strconcat("created by ", version_string, NULL);
  output_metafiledescription(cgm_file, des);

  write16(cgm_file, 0x1166); /* metafile element list */
  write16(cgm_file, 0x0001);
  write16(cgm_file, 0xFFFF);
  write16(cgm_file, 0x0001);

  output_beginpicture(cgm_file, "pic1");

  write16(cgm_file, 0x2042); /* color selection modes (1 = direct) */
  write16(cgm_file, 0x0001);

  write16(cgm_file, 0x20C8); /* vdc extend */
  write16(cgm_file, vdc(llx, scale) /*0x0000 */);
  write16(cgm_file, vdc_span(urx, scale) /*0x7FFF */);
  write16(cgm_file, vdc_span(ury, scale) /*0x7FFF */);
  write16(cgm_file, vdc(lly, scale) /*0x0000 */);

  write16(cgm_file, 0x0080); /* begin picture body */

  for (this_list = 0; this_list < SPLINE_LIST_ARRAY_LENGTH(shape); this_list++) {
    unsigned this_spline;

    spline_list_type list = SPLINE_LIST_ARRAY_ELT(shape, this_list);

    if (this_list > 0) {
      if (shape.centerline)
        write16(cgm_file, 0x0200); /* end a compound line */
      else
        write16(cgm_file, 0x0120); /* end a figure */
    }

    if (shape.centerline)
      write16(cgm_file, 0x5083); /* line */
    else
      write16(cgm_file, 0x52E3); /* fill */
    ;

    /* color output */
    if (list.clockwise && shape.background_color != NULL) {
      write8(cgm_file, shape.background_color->r);
      write8(cgm_file, shape.background_color->g);
      write8(cgm_file, shape.background_color->b);
    } else {
      write8(cgm_file, list.color.r);
      write8(cgm_file, list.color.g);
      write8(cgm_file, list.color.b);
    }
    write8(cgm_file, 0);

    if (shape.centerline) {
      write16(cgm_file, 0x53C2); /* edge visibility on */
      write16(cgm_file, 0x0001);
    } else {
      write16(cgm_file, 0x52C2); /* interior style solid */
      write16(cgm_file, 0x0001);
    }

    if (shape.centerline)
      write16(cgm_file, 0x01E0); /* begin a compound line */
    else
      write16(cgm_file, 0x0100); /* begin a figure */

    for (this_spline = 0; this_spline < SPLINE_LIST_LENGTH(list); this_spline++) {
      spline_type s = SPLINE_LIST_ELT(list, this_spline);

      if (SPLINE_DEGREE(s) == LINEARTYPE) {
        write16(cgm_file, 0x4028); /* polyline */
        write16(cgm_file, vdc(START_POINT(s).x, scale));
        write16(cgm_file, vdc(ury - START_POINT(s).y, scale));
        write16(cgm_file, vdc(END_POINT(s).x, scale));
        write16(cgm_file, vdc(ury - END_POINT(s).y, scale));
      } else {
        write16(cgm_file, 0x4352); /* polybezier */
        write16(cgm_file, 0x0002); /* continuous */
        write16(cgm_file, vdc(START_POINT(s).x, scale));
        write16(cgm_file, vdc(ury - START_POINT(s).y, scale));
        write16(cgm_file, vdc(CONTROL1(s).x, scale));
        write16(cgm_file, vdc(ury - CONTROL1(s).y, scale));
        write16(cgm_file, vdc(CONTROL2(s).x, scale));
        write16(cgm_file, vdc(ury - CONTROL2(s).y, scale));
        write16(cgm_file, vdc(END_POINT(s).x, scale));
        write16(cgm_file, vdc(ury - END_POINT(s).y, scale));
      }
    }
  }

  if (SPLINE_LIST_ARRAY_LENGTH(shape) > 0) {
    if (shape.centerline)
      write16(cgm_file, 0x0200); /* end a compound line */
    else
      write16(cgm_file, 0x0120); /* end a figure */
  }

  write16(cgm_file, 0x00A0); /* end picture */

  write16(cgm_file, 0x0040); /* end metafile */

  return (0);
}
