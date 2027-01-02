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

/* Bounding box of one colour's pixels (inclusive). */
typedef struct {
  unsigned int x0, y0, x1, y1;
} colour_bbox;

/* Thin one 3-plane colour within its bounding box BB.  Cropping to the tight
   box is exact: no pixel of COLOUR lies outside it, so every such pixel's
   neighbours beyond the box are a different colour, which thin3() already
   treats as background -- the same as the image edge.  thin3() only ever
   writes COLOUR pixels (setting deleted ones to BG_COLOR), so copying the whole
   cropped region back leaves the other colours untouched. */
static void thin3_bbox(at_bitmap *image, const Pixel colour, const Pixel bg_color,
                       const colour_bbox *bb, cancel_hook *cancel)
{
  unsigned int width = AT_BITMAP_WIDTH(image);
  unsigned int w = bb->x1 - bb->x0 + 1, h = bb->y1 - bb->y0 + 1, y;
  at_bitmap sub;
  g_autofree unsigned char *sub_data = g_new(unsigned char, (gsize)w *h * 3);

  sub.width = w;
  sub.height = h;
  sub.np = 3;
  sub.bitmap = sub_data;
  for (y = 0; y < h; y++) {
    if (cancel_requested(cancel))
      return;
    memcpy(sub_data + (gsize)y * w * 3, image->bitmap + ((gsize)(bb->y0 + y) * width + bb->x0) * 3,
           (gsize)w * 3);
  }
  thin3(&sub, colour, bg_color, cancel);
  /* On cancellation the traced result is discarded, so skip the write-back
     rather than copy a large crop the caller will throw away (#623). */
  for (y = 0; y < h; y++) {
    if (cancel_requested(cancel))
      return;
    memcpy(image->bitmap + ((gsize)(bb->y0 + y) * width + bb->x0) * 3, sub_data + (gsize)y * w * 3,
           (gsize)w * 3);
  }
}

/* As thin3_bbox() but for a 1-plane (grey) image. */
static void thin1_bbox(at_bitmap *image, unsigned char colour, unsigned char bg_color,
                       const colour_bbox *bb, cancel_hook *cancel)
{
  unsigned int width = AT_BITMAP_WIDTH(image);
  unsigned int w = bb->x1 - bb->x0 + 1, h = bb->y1 - bb->y0 + 1, y;
  at_bitmap sub;
  g_autofree unsigned char *sub_data = g_new(unsigned char, (gsize)w *h);

  sub.width = w;
  sub.height = h;
  sub.np = 1;
  sub.bitmap = sub_data;
  for (y = 0; y < h; y++) {
    if (cancel_requested(cancel))
      return;
    memcpy(sub_data + (gsize)y * w, image->bitmap + (gsize)(bb->y0 + y) * width + bb->x0, (gsize)w);
  }
  thin1(&sub, colour, bg_color, cancel);
  /* On cancellation the traced result is discarded, so skip the write-back
     rather than copy a large crop the caller will throw away (#623). */
  for (y = 0; y < h; y++) {
    if (cancel_requested(cancel))
      return;
    memcpy(image->bitmap + (gsize)(bb->y0 + y) * width + bb->x0, sub_data + (gsize)y * w, (gsize)w);
  }
}

/* Record that colour KEY has a pixel at (X, Y), extending its bounding box. */
static void note_colour(GHashTable *boxes, guint key, unsigned int x, unsigned int y)
{
  colour_bbox *bb = g_hash_table_lookup(boxes, GUINT_TO_POINTER(key));
  if (bb == NULL) {
    bb = g_new(colour_bbox, 1);
    bb->x0 = bb->x1 = x;
    bb->y0 = bb->y1 = y;
    g_hash_table_insert(boxes, GUINT_TO_POINTER(key), bb);
  } else {
    if (x < bb->x0)
      bb->x0 = x;
    if (x > bb->x1)
      bb->x1 = x;
    if (y < bb->y0)
      bb->y0 = y;
    if (y > bb->y1)
      bb->y1 = y;
  }
}

void thin_image(at_bitmap *image, const at_color *bg, cancel_hook *cancel, at_exception_type *exp)
{
  /* Thin once per distinct non-background colour.  Rather than rescan the whole
     image for every colour (which made a many-coloured image pathologically
     slow, #621), enumerate the colours and their bounding boxes in one pass and
     thin each colour inside its own box.  The colours are independent -- thin3()
     and thin1() only touch pixels equal to the colour -- so the order does not
     matter and the result is identical to the old per-colour full-image scan. */
  unsigned int spp = AT_BITMAP_PLANES(image), width = AT_BITMAP_WIDTH(image),
               height = AT_BITMAP_HEIGHT(image);
  gint64 n, num_pixels = (gint64)height * width;
  at_color background = bg ? *bg : (at_color){0xff, 0xff, 0xff};
  GHashTable *boxes;
  GHashTableIter iter;
  gpointer key, val;

  if (cancel_requested(cancel))
    return;

  if (spp != 3 && spp != 1) {
    LOG("thin_image: %u-plane images are not supported", spp);
    at_exception_fatal(exp, "thin_image: wrong plane images are passed");
    return;
  }

  boxes = g_hash_table_new_full(NULL, NULL, NULL, g_free);

  if (spp == 3) {
    Pixel *ptr = (Pixel *)AT_BITMAP_BITS(image);
    Pixel bg_color;
    bg_color[0] = background.r;
    bg_color[1] = background.g;
    bg_color[2] = background.b;

    for (n = 0; n < num_pixels; n++) {
      if (n % STEPS_PER_CANCEL_CHECK == 0 && cancel_requested(cancel)) {
        g_hash_table_destroy(boxes);
        return;
      }
      if (!PIXEL_EQUAL(ptr[n], bg_color)) {
        guint k = ((guint)ptr[n][0] << 16) | ((guint)ptr[n][1] << 8) | (guint)ptr[n][2];
        note_colour(boxes, k, (unsigned int)(n % width), (unsigned int)(n / width));
      }
    }

    g_hash_table_iter_init(&iter, boxes);
    while (g_hash_table_iter_next(&iter, &key, &val)) {
      guint k = GPOINTER_TO_UINT(key);
      Pixel colour = {(unsigned char)(k >> 16), (unsigned char)(k >> 8), (unsigned char)k};
      if (cancel_requested(cancel))
        break;
      DEBUG("Thinning colour (%x, %x, %x)\n", colour[0], colour[1], colour[2]);
      thin3_bbox(image, colour, bg_color, (const colour_bbox *)val, cancel);
    }
  } else { /* spp == 1 */
    unsigned char *ptr = AT_BITMAP_BITS(image);
    unsigned char bg_color;

    if (background.r == background.g && background.g == background.b)
      bg_color = background.r;
    else
      bg_color = at_color_luminance(&background);

    for (n = 0; n < num_pixels; n++) {
      if (n % STEPS_PER_CANCEL_CHECK == 0 && cancel_requested(cancel)) {
        g_hash_table_destroy(boxes);
        return;
      }
      if (ptr[n] != bg_color)
        note_colour(boxes, (guint)ptr[n], (unsigned int)(n % width), (unsigned int)(n / width));
    }

    g_hash_table_iter_init(&iter, boxes);
    while (g_hash_table_iter_next(&iter, &key, &val)) {
      unsigned char colour = (unsigned char)GPOINTER_TO_UINT(key);
      if (cancel_requested(cancel))
        break;
      DEBUG("Thinning colour %x\n", colour);
      thin1_bbox(image, colour, bg_color, (const colour_bbox *)val, cancel);
    }
  }

  g_hash_table_destroy(boxes);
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
