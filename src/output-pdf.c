/*
 * Copyright (C) 1999, 2000, 2001 Martin Weber
 * SPDX-FileCopyrightText: © 2001 Per Grahn
 * SPDX-FileCopyrightText: © 2001-2002 Martin Weber
 * SPDX-FileCopyrightText: © 2001-2003 Masatake YAMATO
 * SPDX-FileCopyrightText: © 2011 Edgar Antonio Palma de la Cruz
 * SPDX-FileCopyrightText: © 2017-2025 Peter Lemenkov
 * SPDX-FileCopyrightText: © 2020 Han Mertens
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "spline.h"
#include "color.h"
#include "output-pdf.h"
#include "gradient.h"
#include "autotrace.h"
#include "autotrace-private.h"
#include <math.h>
#include <stdarg.h>
#include <string.h>
#include <zlib.h>

/* Everything is written through pdf_out() so that the number of bytes
   written so far is known: the cross-reference table at the end of the
   file lists the byte offset of every object.  */
typedef struct {
  FILE *file;
  size_t pos;
  size_t offset[7]; /* byte offset of "N 0 obj" for N = 1..6 */
} pdf_writer;

static void pdf_out(pdf_writer *pdf, const char *format, ...) G_GNUC_PRINTF(2, 3);

static void pdf_out(pdf_writer *pdf, const char *format, ...)
{
  va_list args;
  int n;

  va_start(args, format);
  n = vfprintf(pdf->file, format, args);
  va_end(args);
  if (n > 0)
    pdf->pos += n;
}

static void pdf_begin_object(pdf_writer *pdf, int number)
{
  pdf->offset[number] = pdf->pos;
  pdf_out(pdf, "%d 0 obj\n", number);
}

/* Output macros.  */

/* This should be used for outputting a string S on a line by itself.  */
#define OUT_LINE(s) pdf_out(pdf, "%s\n", s)

/* These output their arguments, preceded by the indentation.  */
#define OUT(...) pdf_out(pdf, __VA_ARGS__)

/* The content stream is built in memory first, because its length has to
   be written before it.  */
#define SOUT_LINE(s) g_string_append_printf(stream, "%s\n", s)
#define SOUT(...) g_string_append_printf(stream, __VA_ARGS__)
#define SOUT_REAL(r)                                                                               \
  do {                                                                                             \
    double _r = (r);                                                                               \
    double _frac = fabs(_r - round(_r));                                                           \
    g_string_append_printf(stream, _frac < 0.0001 ? "%.0f " : "%.3f ", _r);                        \
  } while (0)

/* For a PostScript command with two real arguments, e.g., lineto.  OP
   should be a constant string.  */
#define SOUT_COMMAND2(first, second, op)                                                           \
  do {                                                                                             \
    SOUT_REAL(first);                                                                              \
    SOUT_REAL(second);                                                                             \
    SOUT(op "\n");                                                                                 \
  } while (0)

/* For a PostScript command with six real arguments, e.g., curveto.
   Again, OP should be a constant string.  */
#define SOUT_COMMAND6(first, second, third, fourth, fifth, sixth, op)                              \
  do {                                                                                             \
    SOUT_REAL(first);                                                                              \
    SOUT_REAL(second);                                                                             \
    SOUT(" ");                                                                                     \
    SOUT_REAL(third);                                                                              \
    SOUT_REAL(fourth);                                                                             \
    SOUT(" ");                                                                                     \
    SOUT_REAL(fifth);                                                                              \
    SOUT_REAL(sixth);                                                                              \
    SOUT(" " op " \n");                                                                            \
  } while (0)

/* This should be called before the others in this file.  It writes some
   preliminary boilerplate: the catalog, outlines, pages and page objects. */

/* TRUE if any outline in SHAPE carries a gradient fill (#440).  */
static gboolean shape_has_gradient(spline_list_array_type shape)
{
  unsigned i;

  for (i = 0; i < SPLINE_LIST_ARRAY_LENGTH(shape); i++)
    if (SPLINE_LIST_ARRAY_ELT(shape, i).gradient != NULL)
      return TRUE;
  return FALSE;
}

static void output_pdf_header(pdf_writer *pdf, int llx, int lly, int urx, int ury,
                              spline_list_array_type shape)
{
  OUT_LINE("%PDF-1.2");
  pdf_begin_object(pdf, 1);
  OUT_LINE("   << /Type /Catalog");
  OUT_LINE("      /Outlines 2 0 R");
  OUT_LINE("      /Pages 3 0 R");
  OUT_LINE("   >>");
  OUT_LINE("endobj");
  pdf_begin_object(pdf, 2);
  OUT_LINE("   << /Type /Outlines");
  OUT_LINE("      /Count 0");
  OUT_LINE("   >>");
  OUT_LINE("endobj");
  pdf_begin_object(pdf, 3);
  OUT_LINE("   << /Type /Pages");
  OUT_LINE("      /Kids [4 0 R]");
  OUT_LINE("      /Count 1");
  OUT_LINE("   >>");
  OUT_LINE("endobj");
  pdf_begin_object(pdf, 4);
  OUT_LINE("   << /Type /Page");
  OUT_LINE("      /Parent 3 0 R");
  OUT("      /MediaBox [%d %d %d %d]\n", llx, lly, urx, ury);
  OUT_LINE("      /Contents 5 0 R");
  if (shape_has_gradient(shape)) {
    /* Name a shading for every gradient-filled outline, as a direct
       dictionary in the resources so the fixed object layout is untouched;
       output_pdf_content() paints each with `/ShN sh' (#440).  */
    unsigned i;

    OUT_LINE("      /Resources << /ProcSet 6 0 R");
    OUT_LINE("                    /Shading <<");
    for (i = 0; i < SPLINE_LIST_ARRAY_LENGTH(shape); i++) {
      spline_list_type list = SPLINE_LIST_ARRAY_ELT(shape, i);
      GString *dict;

      if (!at_gradient_fill_leads(&shape, i, shape.centerline))
        continue;
      dict = at_gradient_shading_dict(list.gradient);
      OUT("                       /Sh%u %s\n", i, dict->str);
      g_string_free(dict, TRUE);
    }
    OUT_LINE("                    >>");
    OUT_LINE("      >>");
  } else
    OUT_LINE("      /Resources << /ProcSet 6 0 R >>");
  OUT_LINE("   >>");
  OUT_LINE("endobj");
}

/* Paint a gradient-filled region that starts at outline START (a path leader):
   build one clip path from its outer contour and every hole that follows (the
   consecutive outlines sharing its colour and gradient), clip to the lot by
   nonzero winding so the holes subtract, then paint the axial shading named
   /ShSTART in the page resources (#440).  */
static void out_pdf_gradient(GString *stream, spline_list_array_type shape, unsigned start)
{
  spline_list_type lead = SPLINE_LIST_ARRAY_ELT(shape, start);
  unsigned i;

  SOUT_LINE("q");
  for (i = start; i < SPLINE_LIST_ARRAY_LENGTH(shape); i++) {
    spline_list_type list = SPLINE_LIST_ARRAY_ELT(shape, i);
    spline_type first;
    unsigned this_spline;

    if (i > start &&
        (list.gradient == NULL || list.open || !at_color_equal(&list.color, &lead.color) ||
         !at_gradient_equal(list.gradient, lead.gradient)))
      break;
    first = SPLINE_LIST_ELT(list, 0);
    SOUT_COMMAND2(START_POINT(first).x, START_POINT(first).y, "m");
    for (this_spline = 0; this_spline < SPLINE_LIST_LENGTH(list); this_spline++) {
      spline_type s = SPLINE_LIST_ELT(list, this_spline);

      if (SPLINE_DEGREE(s) == LINEARTYPE)
        SOUT_COMMAND2(END_POINT(s).x, END_POINT(s).y, "l");
      else
        SOUT_COMMAND6(CONTROL1(s).x, CONTROL1(s).y, CONTROL2(s).x, CONTROL2(s).y, END_POINT(s).x,
                      END_POINT(s).y, "c");
    }
    SOUT_LINE("h");
  }
  SOUT_LINE("W n");
  SOUT("/Sh%u sh\n", start);
  SOUT_LINE("Q");
}

/* This outputs the content stream (object 5) which draws the shape in
   SHAPE.  */

/* Write the finished content stream as object 5.  When COMPRESS is set, the
   bytes are deflated and the dictionary gains /Filter /FlateDecode (zlib's
   compress2() produces exactly the zlib stream that filter expects); if the
   compression fails for any reason, the stream is written uncompressed so the
   file is still valid. */
static void output_pdf_stream(pdf_writer *pdf, GString *stream, gboolean compress)
{
  guchar *cbuf = NULL;

  if (compress) {
    uLongf clen = compressBound(stream->len);

    cbuf = g_malloc(clen);
    if (compress2(cbuf, &clen, (const Bytef *)stream->str, stream->len, Z_DEFAULT_COMPRESSION) ==
        Z_OK) {
      pdf_begin_object(pdf, 5);
      OUT("   << /Length %lu /Filter /FlateDecode >>\n", (unsigned long)clen);
      OUT_LINE("stream");
      fwrite(cbuf, 1, clen, pdf->file);
      pdf->pos += clen;
      /* The deflated payload can end in any byte; PDF wants an EOL before
         `endstream', and it is not counted in /Length.  (The uncompressed
         stream below already ends in a newline of its own.)  */
      OUT("\n");
      OUT_LINE("endstream");
      OUT_LINE("endobj");
      g_free(cbuf);
      return;
    }
    g_free(cbuf);
  }

  pdf_begin_object(pdf, 5);
  OUT("   << /Length %zu >>\n", stream->len);
  OUT_LINE("stream");
  fwrite(stream->str, 1, stream->len, pdf->file);
  pdf->pos += stream->len;
  OUT_LINE("endstream");
  OUT_LINE("endobj");
}

static void output_pdf_content(pdf_writer *pdf, spline_list_array_type shape, gboolean compress)
{
  GString *stream = g_string_new(NULL);
  unsigned this_list;
  spline_list_type list;
  /* Whether a flat-colour subpath is still open and needs its f/S emitted, and
     whether that open group is stroked (S) rather than filled (f).  */
  gboolean any_flat = FALSE;
  gboolean last_stroke = FALSE;

  at_color last_color = {0, 0, 0};

  for (this_list = 0; this_list < SPLINE_LIST_ARRAY_LENGTH(shape); this_list++) {
    unsigned this_spline;
    spline_type first;
    /* An open or centerline outline is stroked; a closed one is filled.  */
    gboolean stroke;

    list = SPLINE_LIST_ARRAY_ELT(shape, this_list);
    first = SPLINE_LIST_ELT(list, 0);
    stroke = shape.centerline || list.open;

    if (list.gradient != NULL && !stroke) {
      /* A gradient fill is self-contained (its own q ... Q); the leader of a
         region paints its whole compound path (outer contour and holes), so
         close any open flat group first (with its own paint mode), then emit on
         the leader only and skip the holes it already drew (#440).  */
      if (at_gradient_fill_leads(&shape, this_list, shape.centerline)) {
        if (any_flat) {
          SOUT_LINE(last_stroke ? "S" : "f");
          any_flat = FALSE;
        }
        out_pdf_gradient(stream, shape, this_list);
      }
      continue;
    }

    /* Start a new flat group on a change of colour or of paint mode, so a fill
       and a stroke are never painted by one f/S.  */
    if (!any_flat || !at_color_equal(&list.color, &last_color) || stroke != last_stroke) {
      if (any_flat) {
        SOUT_LINE(last_stroke ? "S" : "f");
        /* A fill (f) closes each subpath; a stroke (S) does not, so a
           closed centerline closes its own below.  */
      }
      SOUT("%.3f %.3f %.3f %s\n", (double)list.color.r / 255.0, (double)list.color.g / 255.0,
           (double)list.color.b / 255.0, stroke ? "RG" : "rg");
      last_color = list.color;
      last_stroke = stroke;
      any_flat = TRUE;
    }
    SOUT_COMMAND2(START_POINT(first).x, START_POINT(first).y, "m");

    for (this_spline = 0; this_spline < SPLINE_LIST_LENGTH(list); this_spline++) {
      spline_type s = SPLINE_LIST_ELT(list, this_spline);

      if (SPLINE_DEGREE(s) == LINEARTYPE)
        SOUT_COMMAND2(END_POINT(s).x, END_POINT(s).y, "l");
      else
        SOUT_COMMAND6(CONTROL1(s).x, CONTROL1(s).y, CONTROL2(s).x, CONTROL2(s).y, END_POINT(s).x,
                      END_POINT(s).y, "c");
    }
    /* A closed centerline, such as a ring, ends where it starts: close its
       subpath, so that its stroke joins there (#482).  */
    if (shape.centerline && !list.open)
      SOUT_LINE("h");
  }
  if (any_flat)
    SOUT_LINE(last_stroke ? "S" : "f");

  output_pdf_stream(pdf, stream, compress);

  g_string_free(stream, TRUE);
}

/* This should be called after the others in this file.  It writes the
   procedure set, the cross-reference table and the trailer.  */

static void output_pdf_tailor(pdf_writer *pdf)
{
  size_t xref;
  int number;

  pdf_begin_object(pdf, 6);
  OUT_LINE("   [/PDF]");
  OUT_LINE("endobj");

  xref = pdf->pos;
  OUT_LINE("xref");
  OUT_LINE("0 7");
  OUT_LINE("0000000000 65535 f ");
  for (number = 1; number <= 6; number++)
    OUT("%010zu 00000 n \n", pdf->offset[number]);
  OUT_LINE("trailer");
  OUT_LINE("   << /Size 7");
  OUT_LINE("      /Root 1 0 R");
  OUT_LINE("   >>");
  OUT_LINE("startxref");
  OUT("%zu\n", xref);
  OUT_LINE("%%EOF");
}

int output_pdf_writer(FILE *pdf_file, gchar *name, int llx, int lly, int urx, int ury,
                      at_output_opts_type *opts, spline_list_array_type shape, at_msg_func msg_func,
                      gpointer msg_data, gpointer user_data)
{
  pdf_writer writer = {pdf_file, 0, {0}};
  pdf_writer *pdf = &writer;

  output_pdf_header(pdf, llx, lly, urx, ury, shape);
  output_pdf_content(pdf, shape, opts && opts->compress);
  output_pdf_tailor(pdf);

  return 0;
}
