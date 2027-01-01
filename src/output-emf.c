/*
 * Copyright (C) 2000, 2001 Enrico Persiani
 * SPDX-FileCopyrightText: © 2000 Enrico Persiani
 * SPDX-FileCopyrightText: © 2000-2002 Martin Weber
 * SPDX-FileCopyrightText: © 2000-2003 Masatake YAMATO
 * SPDX-FileCopyrightText: © 2001 Per Grahn
 * SPDX-FileCopyrightText: © 2002 Ian MacPhedran
 * SPDX-FileCopyrightText: © 2004 Steven P. Hirshman
 * SPDX-FileCopyrightText: © 2014 Khaled Hosny
 * SPDX-FileCopyrightText: © 2017-2025 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/*
**  Notes:
**
**  Since EMF files are binary files, their persistent
**  format have to deal with endianess problems
*/

#include <stdio.h>
#include <string.h>
#include "byteorder.h"
#include "spline.h"
#include "autotrace-private.h"
#include "output-emf.h"
#include <glib.h>

/* EMF record-number definitions */

#define ENMT_HEADER 1
#define ENMT_EOF 14
#define ENMT_POLYLINETO 6
#define ENMT_MOVETO 27
#define ENMT_POLYBEZIERTO 5
#define ENMT_BEGINPATH 59
#define ENMT_ENDPATH 60
#define ENMT_CLOSEFIGURE 61
#define ENMT_FILLPATH 62
#define ENMT_CREATEPEN 38
#define ENMT_CREATEBRUSHINDIRECT 39
#define ENMT_SELECTOBJECT 37
#define ENMT_SETPOLYFILLMODE 19
#define ENMT_STROKEPATH 64
#define ENMT_LINETO 54
#define ENMT_POLYBEZIERTO16 88
// SPH: ADDED
#define ENMT_DELETEOBJECT 40

#define STOCK_NULL_PEN 0x80000008

#define FM_ALTERNATE 1

#define WDEVPIXEL 1280
#define HDEVPIXEL 1024
#define WDEVMLMTR 320
#define HDEVMLMTR 240

#define SCALE (gfloat)1.0

#define MAKE_COLREF(r, g, b) (((r) & 0x0FF) | (((g) & 0x0FF) << 8) | (((b) & 0x0FF) << 16))
#define MK_PEN(n) ((n) * 2 + 1)
#define MK_BRUSH(n) ((n) * 2 + 2)
#define X_FLOAT_TO_UI32(num) ((uint32_t)((num) * SCALE))
#define X_FLOAT_TO_UI16(num) ((uint16_t)((num) * SCALE))
#define Y_FLOAT_TO_UI32(num) ((uint32_t)(y_offset - (num) * SCALE))
#define Y_FLOAT_TO_UI16(num) ((uint16_t)(y_offset - (num) * SCALE))

/* Emf stats needed for outputting EHNMETAHEADER*/

typedef struct {
  int ncolors;
  int nrecords;
  int filesize;
  uint32_t *color_table; /* built in GetEmfStats(), used and freed in OutputEmf() */
} EMFStats;

/* The colour list is a local of GetEmfStats() and the colour table lives in
   EMFStats, rather than at file scope, so that concurrent EMF writes from a
   library client don't share them and free the same pointer twice. */

/* color list & table functions */

static int SearchColor(GArray *colors, uint32_t colref)
{
  guint i;

  if (colors == NULL)
    return 0;
  for (i = 0; i < colors->len; i++)
    if (g_array_index(colors, uint32_t, i) == colref)
      return 1;
  return 0;
}

static void AddColor(GArray **colors, uint32_t colref)
{
  if (*colors == NULL)
    *colors = g_array_new(FALSE, FALSE, sizeof(uint32_t));
  g_array_append_val(*colors, colref);
}

/* The table is filled from the most recently added colour to the first
   one; that is the order the handle numbers have always been assigned in. */
static void ColorListToColorTable(GArray **colors, uint32_t **table, int len)
{
  int i;

  *table = g_new(uint32_t, len);

  for (i = 0; i < len; i++)
    (*table)[i] = g_array_index(*colors, uint32_t, len - 1 - i);

  /* An empty shape adds no colour, so the list was never made (#485).  */
  if (*colors != NULL)
    g_array_free(*colors, TRUE);
  *colors = NULL;
}

static int ColorLookUp(uint32_t colref, uint32_t *table, int len)
{
  int i;

  for (i = 0; i < len; i++) {
    if (colref == table[i])
      return i;
  }
  return 0;
}

/* endianess independent IO functions */

static gboolean write32(FILE *fdes, uint32_t data)
{
  guchar buf[4];

  at_put_u32le(buf, data);
  return fwrite(buf, 1, sizeof buf, fdes) == sizeof buf;
}

static gboolean write16(FILE *fdes, uint16_t data)
{
  guchar buf[2];

  at_put_u16le(buf, data);
  return fwrite(buf, 1, sizeof buf, fdes) == sizeof buf;
}

/* EMF record-type function definitions */

static int WriteMoveTo(FILE *fdes, at_real_coord *pt, float y_offset)
{
  int recsize = sizeof(uint32_t) * 4;

  if (fdes != NULL) {
    write32(fdes, ENMT_MOVETO);
    write32(fdes, (uint32_t)recsize);
    write32(fdes, (uint32_t)X_FLOAT_TO_UI32(pt->x));
    write32(fdes, (uint32_t)Y_FLOAT_TO_UI32(pt->y));
  }
  return recsize;
}

static int WriteLineTo(FILE *fdes, spline_type *spl, float y_offset)
{
  int recsize = sizeof(uint32_t) * 4;

  if (fdes != NULL) {
    write32(fdes, ENMT_LINETO);
    write32(fdes, (uint32_t)recsize);
    write32(fdes, (uint32_t)X_FLOAT_TO_UI32(END_POINT(*spl).x));
    write32(fdes, (uint32_t)Y_FLOAT_TO_UI32(END_POINT(*spl).y));
  }
  return recsize;
}

/* CorelDraw 9 can't handle PolyLineTo nor PolyLineTo16, so the polyline is
   written as single lines instead. */
static int MyWritePolyLineTo(FILE *fdes, spline_type *spl, int nlines, float y_offset)
{
  int i;
  int recsize = nlines * WriteLineTo(NULL, NULL, y_offset);

  if (fdes != NULL) {
    for (i = 0; i < nlines; i++) {
      WriteLineTo(fdes, &spl[i], y_offset);
    }
  }
  return recsize;
}

/* CorelDraw 9 can't handle PolyBezierTo, so the curves are normally written
   with the 16-bit PolyBezierTo16 instead.  Its points are signed 16-bit,
   though, so a coordinate past 32767 wrapped (#558 lifted the image dimension
   limit to 2^24, which made that reachable; issue #591).  When the picture is
   too large to fit, WIDE selects the 32-bit PolyBezierTo, which every EMF
   reader supports, at the cost of the CorelDraw-9 workaround for that one
   file.  A picture that fits keeps using PolyBezierTo16 byte-for-byte. */
static int WritePolyBezierTo(FILE *fdes, spline_type *spl, int ncurves, float y_offset,
                             gboolean wide)
{
  int i;
  /* size_t so the record-size product is computed in a wide type, as the
     original sizeof(uint16_t) * ncurves * 6 was */
  size_t ptbytes = wide ? sizeof(uint32_t) : sizeof(uint16_t);
  int recsize = sizeof(uint32_t) * 7 + ptbytes * ncurves * 6;

  if (fdes != NULL) {
    write32(fdes, wide ? ENMT_POLYBEZIERTO : ENMT_POLYBEZIERTO16);
    write32(fdes, (uint32_t)recsize);
    write32(fdes, (uint32_t)0x0);
    write32(fdes, (uint32_t)0x0);
    write32(fdes, (uint32_t)0xFFFFFFFF);
    write32(fdes, (uint32_t)0xFFFFFFFF);
    write32(fdes, (uint32_t)ncurves * 3);

    for (i = 0; i < ncurves; i++) {
      if (wide) {
        write32(fdes, X_FLOAT_TO_UI32(CONTROL1(spl[i]).x));
        write32(fdes, Y_FLOAT_TO_UI32(CONTROL1(spl[i]).y));
        write32(fdes, X_FLOAT_TO_UI32(CONTROL2(spl[i]).x));
        write32(fdes, Y_FLOAT_TO_UI32(CONTROL2(spl[i]).y));
        write32(fdes, X_FLOAT_TO_UI32(END_POINT(spl[i]).x));
        write32(fdes, Y_FLOAT_TO_UI32(END_POINT(spl[i]).y));
      } else {
        write16(fdes, (uint16_t)X_FLOAT_TO_UI16(CONTROL1(spl[i]).x));
        write16(fdes, (uint16_t)Y_FLOAT_TO_UI16(CONTROL1(spl[i]).y));
        write16(fdes, (uint16_t)X_FLOAT_TO_UI16(CONTROL2(spl[i]).x));
        write16(fdes, (uint16_t)Y_FLOAT_TO_UI16(CONTROL2(spl[i]).y));
        write16(fdes, (uint16_t)X_FLOAT_TO_UI16(END_POINT(spl[i]).x));
        write16(fdes, (uint16_t)Y_FLOAT_TO_UI16(END_POINT(spl[i]).y));
      }
    }
  }
  return recsize;
}

static int WriteSetPolyFillMode(FILE *fdes)
{
  int recsize = sizeof(uint32_t) * 3;

  if (fdes != NULL) {
    write32(fdes, ENMT_SETPOLYFILLMODE);
    write32(fdes, (uint32_t)recsize);
    write32(fdes, (uint32_t)FM_ALTERNATE);
  }
  return recsize;
}

static int WriteBeginPath(FILE *fdes)
{
  int recsize = sizeof(uint32_t) * 2;

  if (fdes != NULL) {
    write32(fdes, ENMT_BEGINPATH);
    write32(fdes, (uint32_t)recsize);
  }
  return recsize;
}

static int WriteCloseFigure(FILE *fdes)
{
  int recsize = sizeof(uint32_t) * 2;

  if (fdes != NULL) {
    write32(fdes, ENMT_CLOSEFIGURE);
    write32(fdes, (uint32_t)recsize);
  }
  return recsize;
}

static int WriteEndPath(FILE *fdes)
{
  int recsize = sizeof(uint32_t) * 2;

  if (fdes != NULL) {
    write32(fdes, ENMT_ENDPATH);
    write32(fdes, (uint32_t)recsize);
  }
  return recsize;
}

static int WriteFillPath(FILE *fdes)
{
  int recsize = sizeof(uint32_t) * 6;

  if (fdes != NULL) {
    write32(fdes, ENMT_FILLPATH);
    write32(fdes, (uint32_t)recsize);
    write32(fdes, (uint32_t)0x0);
    write32(fdes, (uint32_t)0x0);
    write32(fdes, (uint32_t)0xFFFFFFFF);
    write32(fdes, (uint32_t)0xFFFFFFFF);
  }
  return recsize;
}

static int WriteStrokePath(FILE *fdes)
{
  int recsize = sizeof(uint32_t) * 6;

  if (fdes != NULL) {
    write32(fdes, ENMT_STROKEPATH);
    write32(fdes, (uint32_t)recsize);
    write32(fdes, (uint32_t)0x0);
    write32(fdes, (uint32_t)0x0);
    write32(fdes, (uint32_t)0xFFFFFFFF);
    write32(fdes, (uint32_t)0xFFFFFFFF);
  }
  return recsize;
}

static int WriteCreateSolidPen(FILE *fdes, int hndNum, uint32_t colref)
{
  int recsize = sizeof(uint32_t) * 7;

  if (fdes != NULL) {
    write32(fdes, ENMT_CREATEPEN);
    write32(fdes, (uint32_t)recsize);
    write32(fdes, (uint32_t)hndNum);
    write32(fdes, (uint32_t)0x0); /* solid pen style */
    write32(fdes, (uint32_t)0x0); /* 1 pixel ...  */
    write32(fdes, (uint32_t)0x0); /* ... pen size */
    write32(fdes, colref);
  }
  return recsize;
}

static int WriteCreateSolidBrush(FILE *fdes, int hndNum, uint32_t colref)
{
  int recsize = sizeof(uint32_t) * 6;

  if (fdes != NULL) {
    write32(fdes, ENMT_CREATEBRUSHINDIRECT);
    write32(fdes, (uint32_t)recsize);
    write32(fdes, (uint32_t)hndNum);
    write32(fdes, (uint32_t)0x0); /* solid brush style */
    write32(fdes, colref);
    write32(fdes, (uint32_t)0x0); /* ignored when solid */
  }
  return recsize;
}

static int WriteSelectObject(FILE *fdes, int hndNum)
{
  int recsize = sizeof(uint32_t) * 3;

  if (fdes != NULL) {
    write32(fdes, ENMT_SELECTOBJECT);
    write32(fdes, (uint32_t)recsize);
    write32(fdes, (uint32_t)hndNum);
  }
  return recsize;
}

/* SPH: Added 10/14/04 to prevent resource overflow when large number of colors used */
static int WriteDeleteObject(FILE *fdes, int hndNum)
{
  int recsize = sizeof(uint32_t) * 3;

  if (fdes != NULL) {
    write32(fdes, ENMT_DELETEOBJECT);
    write32(fdes, (uint32_t)recsize);
    write32(fdes, (uint32_t)hndNum);
  }
  return recsize;
}

static int WriteEndOfMetafile(FILE *fdes)
{
  int recsize = sizeof(uint32_t) * 5;

  if (fdes != NULL) {
    write32(fdes, ENMT_EOF);
    write32(fdes, (uint32_t)recsize);
    write32(fdes, (uint32_t)0);
    write32(fdes, (uint32_t)recsize - sizeof(uint32_t));
    write32(fdes, (uint32_t)recsize);
  }
  return recsize;
}

static int WriteHeader(FILE *fdes, gchar *name, int width, int height, int fsize, int nrec,
                       int nhand)
{
  int i, recsize;
  size_t desclen;
  const char *editor = at_version(TRUE);

  desclen = (strlen(editor) + strlen(name) + 3);
  recsize = sizeof(uint32_t) * 25 + (desclen * 2) + ((desclen * 2) % 4);

  if (fdes != NULL) {
    write32(fdes, ENMT_HEADER);
    write32(fdes, (uint32_t)recsize);
    /* pixel bounds */
    write32(fdes, (uint32_t)0);
    write32(fdes, (uint32_t)0);
    write32(fdes, (uint32_t)width);
    write32(fdes, (uint32_t)height);
    /* millimeter bounds (compute in 64 bits: width * WDEVMLMTR * 100 overflows
       a 32-bit product well below the 2^24 image limit lifted in #558, #591) */
    write32(fdes, (uint32_t)0);
    write32(fdes, (uint32_t)0);
    write32(fdes, (uint32_t)((uint64_t)width * WDEVMLMTR * 100 / WDEVPIXEL));
    write32(fdes, (uint32_t)((uint64_t)height * HDEVMLMTR * 100 / HDEVPIXEL));
    /* signature " EMF" */
    write32(fdes, (uint32_t)0x464D4520);
    /* current version */
    write32(fdes, (uint32_t)0x00010000);
    /* file size */
    write32(fdes, (uint32_t)fsize);
    /* number of records */
    write32(fdes, (uint32_t)nrec);
    /* number of handles */
    write16(fdes, (uint16_t)nhand);
    /* reserved */
    write16(fdes, (uint16_t)0);
    /* size of description */
    write32(fdes, (uint32_t)desclen);
    /* description offset */
    write32(fdes, (uint32_t)100);
    /* palette entries */
    write32(fdes, (uint32_t)0);
    /* device width & height in pixel & millimeters */
    write32(fdes, (uint32_t)WDEVPIXEL);
    write32(fdes, (uint32_t)HDEVPIXEL);
    write32(fdes, (uint32_t)WDEVMLMTR);
    write32(fdes, (uint32_t)HDEVMLMTR);
    /* pixel format & opengl (not used) */
    write32(fdes, (uint32_t)0);
    write32(fdes, (uint32_t)0);
    write32(fdes, (uint32_t)0);
    /* description string in Unicode */
    for (i = 0; editor[i]; i++) {
      write16(fdes, ((uint16_t)(editor[i] & 0x07F)));
    }
    write16(fdes, (uint16_t)0);
    for (i = 0; name[i]; i++) {
      write16(fdes, ((uint16_t)(name[i] & 0x07F)));
    }
    write32(fdes, (uint32_t)0);
    if ((desclen * 2) % 4)
      write16(fdes, (uint16_t)0);
  }
  return recsize;
}

/* EMF stats collector */

/* Each spline is written as a separate vector, and every pen and brush is
   deleted as soon as it is deselected from the device context, so that
   images with many colours do not run out of GDI handles. */
static void GetEmfStats(EMFStats *stats, gchar *name, spline_list_array_type shape, gboolean wide)
{
  unsigned int this_list, this_spline;
  GArray *color_list = NULL; /* colours (uint32_t) in order of first use */
  int ncolors = 0;
  int nrecords = 0;
  int filesize = 0;
  uint32_t last_color = 0xFFFFFFFF, curr_color;
  spline_list_type curr_list;
  spline_type curr_spline;
  int last_degree;
  int nlines;

  // visit each spline-list
  for (this_list = 0; this_list < SPLINE_LIST_ARRAY_LENGTH(shape); this_list++) {
    curr_list = SPLINE_LIST_ARRAY_ELT(shape, this_list);
    curr_color = MAKE_COLREF(curr_list.color.r, curr_list.color.g, curr_list.color.b);
    if (this_list == 0 || curr_color != last_color) {
      if (!SearchColor(color_list, curr_color)) {
        ncolors++;
        AddColor(&color_list, curr_color);
      }
      if (shape.centerline) {
        nrecords += 2;
        filesize += (WriteCreateSolidPen(NULL, 0, 0) + WriteSelectObject(NULL, 0));
        if (this_list != 0) {
          nrecords++;
          filesize += WriteDeleteObject(NULL, 0);
        }
      } else {
        nrecords++;
        filesize += WriteSelectObject(NULL, 0);
      }

      nrecords += 2;
      filesize += (WriteCreateSolidBrush(NULL, 0, 0) + WriteSelectObject(NULL, 0));
      if (this_list != 0) {
        nrecords++;
        filesize += WriteDeleteObject(NULL, 0);
      }

      last_color = curr_color;
    }
    // emf stats :: BeginPath
    nrecords += 1;
    filesize += WriteBeginPath(NULL);
    // emf stats :: MoveTo
    nrecords++;
    filesize += WriteMoveTo(NULL, NULL, 0);
    // visit each spline
    this_spline = 0;
    last_degree = -1;
    // the outer loop iterates through spline
    // groups of the same degree
    while (this_spline < SPLINE_LIST_LENGTH(curr_list)) {
      nlines = 0;
      curr_spline = SPLINE_LIST_ELT(curr_list, this_spline);
      last_degree = ((int)SPLINE_DEGREE(curr_spline));

      // the inner loop iterates through lists
      // of spline having the same degree
      while (last_degree == ((int)SPLINE_DEGREE(curr_spline))) {
        nlines++;
        this_spline++;
        if (this_spline >= SPLINE_LIST_LENGTH(curr_list))
          break;
        curr_spline = SPLINE_LIST_ELT(curr_list, this_spline);
      }
      if (last_degree == LINEARTYPE) {
        // emf stats :: PolyLineTo
        nrecords += nlines;
        filesize += MyWritePolyLineTo(NULL, NULL, nlines, 0);
      } else {
        // emf stats :: PolyBezierTo
        nrecords++;
        filesize += WritePolyBezierTo(NULL, NULL, nlines, 0, wide);
      }
    }

    // emf stats :: CloseFigure of a closed centerline
    if (shape.centerline && !curr_list.open) {
      nrecords++;
      filesize += WriteCloseFigure(NULL);
    }

    // emf stats :: EndPath + FillPath
    nrecords += 2;
    filesize += WriteEndPath(NULL) + WriteFillPath(NULL);
  }

  // cleanup Pen and Brush, which OutputEmf() deletes only if it selected
  // them: an empty shape selects none (#485)
  if (SPLINE_LIST_ARRAY_LENGTH(shape) > 0) {
    if (shape.centerline) {
      nrecords++;
      filesize += WriteDeleteObject(NULL, 0);
    }

    nrecords++;
    filesize += WriteDeleteObject(NULL, 0);
  }

  // emf stats :: header + footer
  nrecords += 2;
  filesize += WriteEndOfMetafile(NULL) + WriteHeader(NULL, name, 0, 0, 0, 0, 0);

  // emf stats :: SetPolyFillMode
  nrecords++;
  filesize += WriteSetPolyFillMode(NULL);

  stats->ncolors = ncolors;
  stats->nrecords = nrecords;
  stats->filesize = filesize;

  // convert the color list into a color table
  ColorListToColorTable(&color_list, &stats->color_table, ncolors);
}

// EMF output

static void OutputEmf(FILE *fdes, EMFStats *stats, gchar *name, int width, int height,
                      spline_list_array_type shape, gboolean wide)
{
  unsigned int this_list, this_spline;
  int color_index, last_index = 0;
  uint32_t last_color = 0xFFFFFFFF, curr_color;
  spline_list_type curr_list;
  spline_type curr_spline;
  int last_degree;
  int nlines;

  // output EMF header
  WriteHeader(fdes, name, width, height, stats->filesize, stats->nrecords,
              (stats->ncolors * 2) + 1);

  float y_offset = SCALE * height;

  // output fill mode
  WriteSetPolyFillMode(fdes);

  // visit each spline-list
  for (this_list = 0; this_list < SPLINE_LIST_ARRAY_LENGTH(shape); this_list++) {
    curr_list = SPLINE_LIST_ARRAY_ELT(shape, this_list);

    // output pen & brush selection
    curr_color = MAKE_COLREF(curr_list.color.r, curr_list.color.g, curr_list.color.b);
    if (this_list == 0 || curr_color != last_color) {

      color_index = ColorLookUp(curr_color, stats->color_table, stats->ncolors);
      if (shape.centerline) {
        WriteCreateSolidPen(fdes, MK_PEN(color_index), stats->color_table[color_index]);
        WriteSelectObject(fdes, MK_PEN(color_index));
        if (this_list != 0)
          WriteDeleteObject(fdes, MK_PEN(last_index));
      } else
        WriteSelectObject(fdes, STOCK_NULL_PEN);

      WriteCreateSolidBrush(fdes, MK_BRUSH(color_index), stats->color_table[color_index]);
      WriteSelectObject(fdes, MK_BRUSH(color_index));
      if (this_list != 0)
        WriteDeleteObject(fdes, MK_BRUSH(last_index));

      last_color = curr_color;
      last_index = color_index;
    }
    // output a BeginPath for current shape
    WriteBeginPath(fdes);

    // output MoveTo first point
    curr_spline = SPLINE_LIST_ELT(curr_list, 0);
    WriteMoveTo(fdes, &(START_POINT(curr_spline)), y_offset);

    // visit each spline
    this_spline = 0;
    // the outer loop iterates through spline
    // groups of the same degree
    while (this_spline < SPLINE_LIST_LENGTH(curr_list)) {
      nlines = 0;
      curr_spline = SPLINE_LIST_ELT(curr_list, this_spline);
      last_degree = ((int)SPLINE_DEGREE(curr_spline));

      // the inner loop iterates through lists
      // of spline having the same degree
      while (last_degree == ((int)SPLINE_DEGREE(curr_spline))) {
        nlines++;
        this_spline++;
        if (this_spline >= SPLINE_LIST_LENGTH(curr_list))
          break;
        curr_spline = SPLINE_LIST_ELT(curr_list, this_spline);
      }
      if (last_degree == LINEARTYPE) {
        // output PolyLineTo
        MyWritePolyLineTo(fdes, &(SPLINE_LIST_ELT(curr_list, this_spline - nlines)), nlines,
                          y_offset);
      } else {
        // output PolyBezierTo
        WritePolyBezierTo(fdes, &(SPLINE_LIST_ELT(curr_list, this_spline - nlines)), nlines,
                          y_offset, wide);
      }
    }

    /* A closed centerline, such as a ring, ends where it starts: close the
       figure, so that its stroke joins there (#482).  */
    if (shape.centerline && !curr_list.open)
      WriteCloseFigure(fdes);

    // output EndPath
    WriteEndPath(fdes);

    if (shape.centerline || curr_list.open)
      // output StrokePath
      WriteStrokePath(fdes);
    else
      // output StrokePath
      WriteFillPath(fdes);
  }

  // cleanup DC; nothing was selected for an empty shape
  if (SPLINE_LIST_ARRAY_LENGTH(shape) > 0) {
    if (shape.centerline)
      WriteDeleteObject(fdes, MK_PEN(last_index));
    WriteDeleteObject(fdes, MK_BRUSH(last_index));
  }

  // output EndOfMetafile
  WriteEndOfMetafile(fdes);

  // delete color table
  g_free(stats->color_table);
}

int output_emf_writer(FILE *file, gchar *name, int llx, int lly, int urx, int ury,
                      at_output_opts_type *opts, spline_list_array_type shape, at_msg_func msg_func,
                      gpointer msg_data, gpointer user_data)
{
  EMFStats stats;
  /* PolyBezierTo16's points are signed 16-bit; use the 32-bit PolyBezierTo
     when the picture is too large to fit them (issue #591). */
  gboolean wide = (urx > 32767 || ury > 32767);

  /* Get EMF stats */
  GetEmfStats(&stats, name, shape, wide);

  /* Output EMF */
  OutputEmf(file, &stats, name, urx, ury, shape, wide);

  return 0;
}
