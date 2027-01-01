/*
 * Copyright (C) 2001, 2002 Martin Weber
 * SPDX-FileCopyrightText: © 2000-2002 Martin Weber
 * SPDX-FileCopyrightText: © 2000-2003 Masatake YAMATO
 * SPDX-FileCopyrightText: © 2017-2025 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "thin-image.h"
#include "autotrace-private.h"
#include "logreport.h"
#include <glib.h>
#include <string.h>

#define PIXEL_SET(p, new) ((void)memcpy((p), (new), sizeof(Pixel)))
#define PIXEL_EQUAL(p1, p2) ((p1)[0] == (p2)[0] && (p1)[1] == (p2)[1] && (p1)[2] == (p2)[2])

typedef unsigned char Pixel[3]; /* RGB pixel data type */

static void thin3(at_bitmap *image, const Pixel colour, const Pixel bg_color, cancel_hook *cancel);
static void thin1(at_bitmap *image, unsigned char colour, unsigned char bg_color,
                  cancel_hook *cancel);

/* -------------------------------- ThinImage - Thin binary image. --------------------------- *
 *
 *    Description:
 *        Thins the supplied binary image using Rosenfeld's parallel
 *        thinning algorithm.
 *
 *    On Entry:
 *        image = Image to thin.
 *
 * -------------------------------------------------------------------------------------------- */

/* Direction masks:                  */
/*   N     S     W        E            */
static unsigned int masks[] = {0200, 0002, 0040, 0010};

/*    True if pixel neighbor map indicates the pixel is 8-simple and  */
/*    not an end point and thus can be deleted.  The neighborhood     */
/*    map is defined as an integer of bits abcdefghi with a non-zero  */
/*    bit representing a non-zero pixel.  The bit assignment for the  */
/*    neighborhood is:                                                */
/*                                                                    */
/*                            a b c                                   */
/*                            d e f                                   */
/*                            g h i                                   */

static unsigned char todelete[512] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 1, 1, 0, 1, 1, 1, 0, 0, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 0, 0, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 1, 1, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 0, 0, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};

void thin_image(at_bitmap *image, const at_color *bg, cancel_hook *cancel, at_exception_type *exp)
{
  /* This is nasty as we need to call thin once for each
   * colour in the image the way I do this is to keep a second
   * copy of the bitmap and to use this to keep
   * track of which colours have not yet been processed,
   * trades time for pathological case memory.....*/
  gint64 m, n, num_pixels;
  at_bitmap bm;
  g_autofree unsigned char *bm_data = NULL; // Autofree pointer
  unsigned int spp = AT_BITMAP_PLANES(image), width = AT_BITMAP_WIDTH(image),
               height = AT_BITMAP_HEIGHT(image);
  gsize size = (gsize)height * width * spp;
  at_color background = bg ? *bg : (at_color){0xff, 0xff, 0xff};

  /* Before the copy, which is as big as the image.  */
  if (cancel_requested(cancel))
    return;

  bm.height = image->height;
  bm.width = image->width;
  bm.np = image->np;
  bm_data = g_new(unsigned char, size);
  bm.bitmap = bm_data; // Point struct member to autofree'd memory
  memcpy(bm.bitmap, image->bitmap, size);
  /* that clones the image */

  num_pixels = (gint64)height * width;
  switch (spp) {
  case 3: {
    Pixel *ptr = (Pixel *)AT_BITMAP_BITS(&bm);
    Pixel bg_color;
    bg_color[0] = background.r;
    bg_color[1] = background.g;
    bg_color[2] = background.b;

    for (n = num_pixels - 1; n >= 0L; --n) {
      Pixel p;

      if (n % STEPS_PER_CANCEL_CHECK == 0 && cancel_requested(cancel))
        return;
      PIXEL_SET(p, ptr[n]);
      if (!PIXEL_EQUAL(p, bg_color)) {
        if (cancel_requested(cancel))
          return;
        /* we have a new colour in the image */
        DEBUG("Thinning colour (%x, %x, %x)\n", p[0], p[1], p[2]);
        for (m = n - 1; m >= 0L; --m) {
          if (m % STEPS_PER_CANCEL_CHECK == 0 && cancel_requested(cancel))
            return;
          if (PIXEL_EQUAL(ptr[m], p))
            PIXEL_SET(ptr[m], bg_color);
        }
        thin3(image, p, bg_color, cancel);
      }
    }
    break;
  }

  case 1: {
    unsigned char *ptr = AT_BITMAP_BITS(&bm);
    unsigned char bg_color;

    if (background.r == background.g && background.g == background.b)
      bg_color = background.r;
    else
      bg_color = at_color_luminance(&background);

    for (n = num_pixels - 1; n >= 0L; --n) {
      unsigned char c = ptr[n];
      if (n % STEPS_PER_CANCEL_CHECK == 0 && cancel_requested(cancel))
        return;
      if (c != bg_color) {
        if (cancel_requested(cancel))
          return;
        DEBUG("Thinning colour %x\n", c);
        for (m = n - 1; m >= 0L; --m) {
          if (m % STEPS_PER_CANCEL_CHECK == 0 && cancel_requested(cancel))
            return;
          if (ptr[m] == c)
            ptr[m] = bg_color;
        }
        thin1(image, c, bg_color, cancel);
      }
    }
    break;
  }

  default: {
    LOG("thin_image: %u-plane images are not supported", spp);
    at_exception_fatal(exp, "thin_image: wrong plane images are passed");
    break;
  }
  }
}

static void thin3(at_bitmap *image, const Pixel colour, const Pixel bg_color, cancel_hook *cancel)
{
  Pixel *ptr, *y_ptr, *y1_ptr;
  unsigned int xsize, ysize; /* Image resolution             */
  unsigned int x, y;         /* Pixel location               */
  unsigned int i;            /* Pass index           */
  unsigned int pc = 0;       /* Pass count           */
  unsigned int count = 1;    /* Deleted pixel count          */
  unsigned int p, q;         /* Neighborhood maps of adjacent */
  /* cells                        */
  g_autofree unsigned char *qb = NULL; /* Neighborhood maps of previous */
  /* scanline                     */
  unsigned int m;          /* Deletion direction mask      */
  unsigned int check_rows; /* Rows between cancel checks   */

  DEBUG(" Thinning image.....\n ");
  xsize = AT_BITMAP_WIDTH(image);
  ysize = AT_BITMAP_HEIGHT(image);
  qb = g_new(unsigned char, xsize);
  qb[xsize - 1] = 0; /* Used for lower-right pixel   */
  check_rows = rows_per_cancel_check(xsize);
  ptr = (Pixel *)AT_BITMAP_BITS(image);

  while (count) { /* Scan image while deletions   */
    pc++;
    count = 0;

    for (i = 0; i < 4; i++) {

      m = masks[i];

      /* Build initial previous scan buffer.                  */
      p = PIXEL_EQUAL(ptr[0], colour);
      for (x = 0; x < xsize - 1; x++)
        qb[x] =
            (unsigned char)(p = ((p << 1) & 0006) | (unsigned int)PIXEL_EQUAL(ptr[x + 1], colour));

      /* Scan image for pixel deletion candidates.            */
      y_ptr = ptr;
      y1_ptr = ptr + xsize;
      for (y = 0; y < ysize - 1; y++, y_ptr += xsize, y1_ptr += xsize) {
        if (y % check_rows == 0 && cancel_requested(cancel))
          return;
        q = qb[0];
        p = ((q << 2) & 0330) | (unsigned int)PIXEL_EQUAL(y1_ptr[0], colour);

        for (x = 0; x < xsize - 1; x++) {
          q = qb[x];
          p = ((p << 1) & 0666) | ((q << 3) & 0110) |
              (unsigned int)PIXEL_EQUAL(y1_ptr[x + 1], colour);
          qb[x] = (unsigned char)p;
          if (((p & m) == 0) && todelete[p]) {
            count++; /* delete the pixel */
            PIXEL_SET(y_ptr[x], bg_color);
          }
        }

        /* Process right edge pixel.                        */
        p = (p << 1) & 0666;
        if ((p & m) == 0 && todelete[p]) {
          count++;
          PIXEL_SET(y_ptr[xsize - 1], bg_color);
        }
      }

      /* Process bottom scan line.  As in thin1(), pixels on the image
         border may be deleted in every pass: otherwise a stroke along the
         border is thinned from one side only, and its line ends up on the
         border or vanishes (issue #390).  */
      q = qb[0];
      p = ((q << 2) & 0330);

      y_ptr = ptr + (gsize)xsize * (ysize - 1);
      for (x = 0; x < xsize; x++) {
        q = qb[x];
        p = ((p << 1) & 0666) | ((q << 3) & 0110);
        if ((p & m) == 0 && todelete[p]) {
          count++;
          PIXEL_SET(y_ptr[x], bg_color);
        }
      }
    }
    DEBUG("ThinImage: pass %d, %d pixels deleted\n", pc, count);
  }
}

static void thin1(at_bitmap *image, unsigned char colour, unsigned char bg_color,
                  cancel_hook *cancel)
{
  unsigned char *ptr, *y_ptr, *y1_ptr;
  unsigned int xsize, ysize; /* Image resolution             */
  unsigned int x, y;         /* Pixel location               */
  unsigned int i;            /* Pass index           */
  unsigned int pc = 0;       /* Pass count           */
  unsigned int count = 1;    /* Deleted pixel count          */
  unsigned int p, q;         /* Neighborhood maps of adjacent */
  /* cells                        */
  g_autofree unsigned char *qb = NULL; /* Neighborhood maps of previous */
  /* scanline                     */
  unsigned int m;          /* Deletion direction mask      */
  unsigned int check_rows; /* Rows between cancel checks   */

  DEBUG(" Thinning image.....\n ");
  xsize = AT_BITMAP_WIDTH(image);
  ysize = AT_BITMAP_HEIGHT(image);
  qb = g_new(unsigned char, xsize);
  qb[xsize - 1] = 0; /* Used for lower-right pixel   */
  check_rows = rows_per_cancel_check(xsize);
  ptr = AT_BITMAP_BITS(image);

  while (count) { /* Scan image while deletions   */
    pc++;
    count = 0;

    for (i = 0; i < 4; i++) {

      m = masks[i];

      /* Build initial previous scan buffer.                  */
      p = (ptr[0] == colour);
      for (x = 0; x < xsize - 1; x++)
        qb[x] = (unsigned char)(p = ((p << 1) & 0006) | (unsigned int)(ptr[x + 1] == colour));

      /* Scan image for pixel deletion candidates.            */
      y_ptr = ptr;
      y1_ptr = ptr + xsize;
      for (y = 0; y < ysize - 1; y++, y_ptr += xsize, y1_ptr += xsize) {
        if (y % check_rows == 0 && cancel_requested(cancel))
          return;
        q = qb[0];
        p = ((q << 2) & 0330) | (y1_ptr[0] == colour);

        for (x = 0; x < xsize - 1; x++) {
          q = qb[x];
          p = ((p << 1) & 0666) | ((q << 3) & 0110) | (unsigned int)(y1_ptr[x + 1] == colour);
          qb[x] = (unsigned char)p;
          if (((p & m) == 0) && todelete[p]) {
            count++;
            y_ptr[x] = bg_color; /* delete the pixel */
          }
        }

        /* Process right edge pixel.                        */
        p = (p << 1) & 0666;
        if ((p & m) == 0 && todelete[p]) {
          count++;
          y_ptr[xsize - 1] = bg_color;
        }
      }

      /* Process bottom scan line.                            */
      q = qb[0];
      p = ((q << 2) & 0330);

      y_ptr = ptr + (gsize)xsize * (ysize - 1);
      for (x = 0; x < xsize; x++) {
        q = qb[x];
        p = ((p << 1) & 0666) | ((q << 3) & 0110);
        if ((p & m) == 0 && todelete[p]) {
          count++;
          y_ptr[x] = bg_color;
        }
      }
    }
    DEBUG("thin1: pass %d, %d pixels deleted\n", pc, count);
  }
}
