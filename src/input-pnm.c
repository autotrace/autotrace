/*
 * Copyright (C) 1999, 2000, 2001 Erik Nygren
 * SPDX-FileCopyrightText: © 2000-2002 Martin Weber
 * SPDX-FileCopyrightText: © 2000-2003 Masatake YAMATO
 * SPDX-FileCopyrightText: © 2017-2025 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/*
 * The pnm reading and writing code was written from scratch by Erik Nygren
 * (nygren@mit.edu) based on the specifications in the man pages and
 * does not contain any code from the netpbm or pbmplus distributions.
 */

#include "autotrace.h"
#include "autotrace-private.h"
#include "input-pnm.h"
#include "input.h"
#include "logreport.h"
#include "private.h"
#include <ctype.h>
#include <errno.h>
#include <glib.h>
#include <math.h>
#include <stdio.h>

/* Declare local data types
 */

typedef struct _PNMScanner {
  FILE *fd;           /* The file descriptor of the file being read */
  char cur;           /* The current character in the input stream */
  int eof;            /* Have we reached end of file? */
  char *inbuf;        /* Input buffer - initially 0 */
  int inbufsize;      /* Size of input buffer */
  int inbufvalidsize; /* Size of input buffer with valid data */
  int inbufpos;       /* Position in input buffer */
} PNMScanner;

typedef struct _PNMInfo {
  unsigned int xres, yres; /* The size of the image */
  int maxval;              /* For ascii image files, the max value
                            * which we need to normalize to */
  int np;                  /* Number of image planes (0 for pbm) */
  int asciibody;           /* 1 if ascii body, 0 if raw body */
  /* Routine to use to load the pnm body */
  void (*loader)(PNMScanner *, struct _PNMInfo *, unsigned char *, at_exception_type *excep);
} PNMInfo;

#define BUFLEN                                                                                     \
  512 /* The input buffer size for data returned                                                   \
       * from the scanner.  Note that lines                                                        \
       * aren't allowed to be over 256 characters                                                  \
       * by the spec anyways so this shouldn't                                                     \
       * be an issue. */

/* Declare some local functions.
 */

static void pnm_load_ascii(PNMScanner *scan, PNMInfo *info, unsigned char *pixel_rgn,
                           at_exception_type *excep);
static void pnm_load_raw(PNMScanner *scan, PNMInfo *info, unsigned char *pixel_rgn,
                         at_exception_type *excep);
static void pnm_load_rawpbm(PNMScanner *scan, PNMInfo *info, unsigned char *pixel_rgn,
                            at_exception_type *excep);

static void pnmscanner_destroy(PNMScanner *s);
static void pnmscanner_createbuffer(PNMScanner *s, unsigned int bufsize);
static void pnmscanner_getchar(PNMScanner *s);
static void pnmscanner_eatwhitespace(PNMScanner *s);
static void pnmscanner_gettoken(PNMScanner *s, unsigned char *buf, unsigned int bufsize);
static void pnmscanner_getsmalltoken(PNMScanner *s, unsigned char *buf);

static PNMScanner *pnmscanner_create(FILE *fd);

#define pnmscanner_eof(s) ((s)->eof)
#define pnmscanner_fd(s) ((s)->fd)

static struct struct_pnm_types {
  char name;
  int np;
  int asciibody;
  int maxval;
  void (*loader)(PNMScanner *, struct _PNMInfo *, unsigned char *pixel_rgn,
                 at_exception_type *excep);
} pnm_types[] = {{'1', 0, 1, 1, pnm_load_ascii},   /* ASCII PBM */
                 {'2', 1, 1, 255, pnm_load_ascii}, /* ASCII PGM */
                 {'3', 3, 1, 255, pnm_load_ascii}, /* ASCII PPM */
                 {'4', 0, 0, 1, pnm_load_rawpbm},  /* RAW   PBM */
                 {'5', 1, 0, 255, pnm_load_raw},   /* RAW   PGM */
                 {'6', 3, 0, 255, pnm_load_raw},   /* RAW   PPM */
                 {0, 0, 0, 0, NULL}};

at_bitmap input_pnm_reader(gchar *filename, at_input_opts_type *opts, at_msg_func msg_func,
                           gpointer msg_data, gpointer user_data)
{
  char buf[BUFLEN]; /* buffer for random things like scanning */
  PNMInfo *pnminfo;
  PNMScanner *volatile scan;
  int ctr;
  FILE *fd;
  at_bitmap bitmap = at_bitmap_init(NULL, 0, 0, 0);
  at_exception_type excep = at_exception_new(msg_func, msg_data);

  /* open the file */
  fd = fopen(filename, "rb");

  if (fd == NULL) {
    at_exception_fatal_code(&excep, AT_ERROR_OPEN, "Can't open %s: %s", filename,
                            g_strerror(errno));
    return (bitmap);
  }

  /* allocate the necessary structures, zeroed: an unknown PNM type (e.g. P7)
     leaves pnminfo->loader unset, and the check below must see it as NULL
     rather than reading uninitialised heap and calling it. */
  pnminfo = g_malloc0(sizeof(PNMInfo));

  scan = NULL;
  /* set error handling */

  scan = pnmscanner_create(fd);

  /* Get magic number */
  pnmscanner_gettoken(scan, (unsigned char *)buf, BUFLEN);
  if (pnmscanner_eof(scan)) {
    at_exception_fatal_code(&excep, AT_ERROR_FORMAT, "PNM: premature end of %s", filename);
    goto cleanup;
  }
  if (buf[0] != 'P' || buf[2]) {
    at_exception_fatal_code(&excep, AT_ERROR_FORMAT, "PNM: %s is not a PNM file", filename);
    goto cleanup;
  }

  /* Look up magic number to see what type of PNM this is */
  for (ctr = 0; pnm_types[ctr].name; ctr++)
    if (buf[1] == pnm_types[ctr].name) {
      pnminfo->np = pnm_types[ctr].np;
      pnminfo->asciibody = pnm_types[ctr].asciibody;
      pnminfo->maxval = pnm_types[ctr].maxval;
      pnminfo->loader = pnm_types[ctr].loader;
    }
  if (!pnminfo->loader) {
    at_exception_fatal_code(&excep, AT_ERROR_UNSUPPORTED, "PNM: %s is of an unsupported type P%c",
                            filename, buf[1]);
    goto cleanup;
  }

  pnmscanner_gettoken(scan, (unsigned char *)buf, BUFLEN);
  if (pnmscanner_eof(scan)) {
    at_exception_fatal_code(&excep, AT_ERROR_FORMAT, "PNM: premature end of %s", filename);
    goto cleanup;
  }
  pnminfo->xres = isdigit(*buf) ? atoi(buf) : 0;
  if (pnminfo->xres <= 0) {
    at_exception_fatal_code(&excep, AT_ERROR_FORMAT, "PNM: invalid width in %s", filename);
    goto cleanup;
  }

  pnmscanner_gettoken(scan, (unsigned char *)buf, BUFLEN);
  if (pnmscanner_eof(scan)) {
    at_exception_fatal_code(&excep, AT_ERROR_FORMAT, "PNM: premature end of %s", filename);
    goto cleanup;
  }
  pnminfo->yres = isdigit(*buf) ? atoi(buf) : 0;
  if (pnminfo->yres <= 0) {
    at_exception_fatal_code(&excep, AT_ERROR_FORMAT, "PNM: invalid height in %s", filename);
    goto cleanup;
  }

  if (pnminfo->np != 0) { /* pbm's don't have a maxval field */
    pnmscanner_gettoken(scan, (unsigned char *)buf, BUFLEN);
    if (pnmscanner_eof(scan)) {
      at_exception_fatal_code(&excep, AT_ERROR_FORMAT, "PNM: premature end of %s", filename);
      goto cleanup;
    }

    pnminfo->maxval = isdigit(*buf) ? atoi(buf) : 0;
    if (pnminfo->maxval <= 0) {
      at_exception_fatal_code(&excep, AT_ERROR_FORMAT, "PNM: invalid maximum value in %s",
                              filename);
      goto cleanup;
    }
    if (pnminfo->maxval > 255 && !pnminfo->asciibody) {
      at_exception_fatal_code(&excep, AT_ERROR_UNSUPPORTED,
                              "PNM: %s has more than 8 bits per sample, which AutoTrace "
                              "reads only from plain (ASCII) PNM files",
                              filename);
      goto cleanup;
    }
  }

  /* Coordinates run through the fitter as 32-bit floats, and the pixel buffer
     must fit gsize; reject anything too big (issue #558).  */
  if (!at_bitmap_dimensions_ok(pnminfo->xres, pnminfo->yres, (pnminfo->np) ? pnminfo->np : 1)) {
    at_exception_fatal_code(&excep, AT_ERROR_UNSUPPORTED, "PNM: %s is too large", filename);
    goto cleanup;
  }

  bitmap = at_bitmap_init(NULL, pnminfo->xres, pnminfo->yres, (pnminfo->np) ? (pnminfo->np) : 1);
  pnminfo->loader(scan, pnminfo, AT_BITMAP_BITS(&bitmap), &excep);

cleanup:
  /* Destroy the scanner */
  pnmscanner_destroy(scan);

  /* free the structures */
  g_free(pnminfo);

  /* close the file */
  fclose(fd);

  return (bitmap);
}

static void pnm_load_ascii(PNMScanner *scan, PNMInfo *info, unsigned char *data,
                           at_exception_type *excep)
{
  unsigned char *d;
  unsigned int x;
  int i, b;
  int start, end, scanlines;
  int np;
  char buf[BUFLEN] = {0};

  np = (info->np) ? (info->np) : 1;

  /* Buffer reads to increase performance */
  pnmscanner_createbuffer(scan, 4096);

  start = 0;
  end = info->yres;
  scanlines = end - start;
  d = data;

  for (i = 0; i < scanlines; i++)
    for (x = 0; x < info->xres; x++) {
      for (b = 0; b < np; b++) {
        /* Truncated files will just have all 0's at the end of the images */
        if (pnmscanner_eof(scan)) {
          at_exception_fatal_code(excep, AT_ERROR_FORMAT, "PNM: premature end of file");
          return;
        }
        if (info->np)
          pnmscanner_gettoken(scan, (unsigned char *)buf, BUFLEN);
        else
          pnmscanner_getsmalltoken(scan, (unsigned char *)buf);
        switch (info->maxval) {
        case 255:
          d[b] = (unsigned char)(isdigit(*buf) ? atoi(buf) : 0);
          break;
        case 1:
          d[b] = (*buf == '0') ? 0xff : 0x00;
          break;
        default:
          d[b] = (unsigned char)(255.0 * (((double)(isdigit(*buf) ? atoi(buf) : 0)) /
                                          (double)(info->maxval)));
        }
      }

      d += np;
    }
}

static void pnm_load_raw(PNMScanner *scan, PNMInfo *info, unsigned char *data,
                         at_exception_type *excep)
{
  unsigned char *d;
  unsigned int i;
  unsigned int start, end, scanlines;
  FILE *fd;

  fd = pnmscanner_fd(scan);

  start = 0;
  end = info->yres;
  scanlines = end - start;
  d = data;

  for (i = 0; i < scanlines; i++) {
    gsize rowbytes = (gsize)info->xres * info->np;
    if (rowbytes != fread(d, 1, rowbytes, fd)) {
      at_exception_fatal_code(excep, AT_ERROR_FORMAT, "PNM: premature end of file");
      return;
    }

    if (info->maxval != 255) { /* Normalize if needed */
      gsize k;
      for (k = 0; k < rowbytes; k++)
        d[k] = (unsigned char)(255.0 * (double)(d[k]) / (double)(info->maxval));
    }

    d += rowbytes;
  }
}

static void pnm_load_rawpbm(PNMScanner *scan, PNMInfo *info, unsigned char *data,
                            at_exception_type *excep)
{
  unsigned char curbyte;
  unsigned char *d;
  unsigned int x, i;
  unsigned int start, end, scanlines;
  FILE *fd;
  unsigned int rowlen, bufpos;

  fd = pnmscanner_fd(scan);
  rowlen = (unsigned int)ceil((double)(info->xres) / 8.0);
  g_autofree unsigned char *buf = g_malloc(rowlen * sizeof(unsigned char));

  start = 0;
  end = info->yres;
  scanlines = end - start;
  d = data;

  for (i = 0; i < scanlines; i++) {
    if (rowlen != fread(buf, 1, rowlen, fd)) {
      at_exception_fatal_code(excep, AT_ERROR_FORMAT, "PNM: premature end of file");
      return;
    }
    bufpos = 0;
    curbyte = buf[0];

    for (x = 0; x < info->xres; x++) {
      if ((x % 8) == 0)
        curbyte = buf[bufpos++];
      d[x] = (curbyte & 0x80) ? 0x00 : 0xff;
      curbyte <<= 1;
    }

    d += info->xres;
  }
}

/**************** FILE SCANNER UTILITIES **************/

/* pnmscanner_create ---
 *    Creates a new scanner based on a file descriptor.  The
 *    look ahead buffer is one character initially.
 */
static PNMScanner *pnmscanner_create(FILE *fd)
{
  PNMScanner *s = g_malloc(sizeof(PNMScanner));
  s->fd = fd;
  s->inbuf = 0;
  s->eof = !fread(&(s->cur), 1, 1, s->fd);
  return (s);
}

/* pnmscanner_destroy ---
 *    Destroys a scanner and its resources.  Doesn't close the fd.
 */
static void pnmscanner_destroy(PNMScanner *s)
{
  g_free(s->inbuf);
  g_free(s);
}

/* pnmscanner_createbuffer ---
 *    Creates a buffer so we can do buffered reads.
 */
static void pnmscanner_createbuffer(PNMScanner *s, unsigned int bufsize)
{
  s->inbuf = g_malloc(sizeof(char) * bufsize);
  s->inbufsize = bufsize;
  s->inbufpos = 0;
  s->inbufvalidsize = fread(s->inbuf, 1, bufsize, s->fd);
}

/* pnmscanner_gettoken ---
 *    Gets the next token, eating any leading whitespace.
 */
static void pnmscanner_gettoken(PNMScanner *s, unsigned char *buf, unsigned int bufsize)
{
  unsigned int ctr = 0;

  pnmscanner_eatwhitespace(s);
  /* Leave room for the terminator: stop at ctr == bufsize - 1 so buf[ctr] below
     is the last valid byte, never buf[bufsize] (one past a BUFLEN buffer).  */
  while (!(s->eof) && !isspace(s->cur) && (s->cur != '#') && (ctr + 1 < bufsize)) {
    buf[ctr++] = s->cur;
    pnmscanner_getchar(s);
  }
  buf[ctr] = '\0';
}

/* pnmscanner_getsmalltoken ---
 *    Gets the next char, eating any leading whitespace.
 */
static void pnmscanner_getsmalltoken(PNMScanner *s, unsigned char *buf)
{
  pnmscanner_eatwhitespace(s);
  if (!(s->eof) && !isspace(s->cur) && (s->cur != '#')) {
    *buf = s->cur;
    pnmscanner_getchar(s);
  }
}

/* pnmscanner_getchar ---
 *    Reads a character from the input stream
 */
static void pnmscanner_getchar(PNMScanner *s)
{
  if (s->inbuf) {
    s->cur = s->inbuf[s->inbufpos++];
    if (s->inbufpos >= s->inbufvalidsize) {
      if (s->inbufsize > s->inbufvalidsize)
        s->eof = 1;
      else
        s->inbufvalidsize = fread(s->inbuf, 1, s->inbufsize, s->fd);
      s->inbufpos = 0;
    }
  } else
    s->eof = !fread(&(s->cur), 1, 1, s->fd);
}

/* pnmscanner_eatwhitespace ---
 *    Eats up whitespace from the input and returns when done or eof.
 *    Also deals with comments.
 */
static void pnmscanner_eatwhitespace(PNMScanner *s)
{
  int state = 0;

  while (!(s->eof) && (state != -1)) {
    switch (state) {
    case 0: /* in whitespace */
      if (s->cur == '#') {
        state = 1; /* goto comment */
        pnmscanner_getchar(s);
      } else if (!isspace(s->cur))
        state = -1;
      else
        pnmscanner_getchar(s);
      break;

    case 1: /* in comment */
      if (s->cur == '\n')
        state = 0; /* goto whitespace */
      pnmscanner_getchar(s);
      break;
    }
  }
}
