/*
 * Copyright (C) 1999, 2000, 2001 Martin Weber
 * SPDX-FileCopyrightText: © 2000-2001 Martin Weber
 * SPDX-FileCopyrightText: © 2000-2003 Masatake YAMATO
 * SPDX-FileCopyrightText: © 2013 Jaroslav Škarvada
 * SPDX-FileCopyrightText: © 2017-2025 Peter Lemenkov
 * SPDX-FileCopyrightText: © 2018 Jürgen Weigert
 * SPDX-FileCopyrightText: © 2021 Matthew Pruett
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "logreport.h"
#include "autotrace-private.h"
#include <glib.h>
#include "input-bmp.h"
#include "private.h"

#define BI_RGB 0
#define BI_RLE8 1
#define BI_RLE4 2
#define BI_BITFIELDS 3
#define BI_ALPHABITFIELDS 4

#define BitSet(byte, bit) (((byte) & (bit)) == (bit))

#define ReadOK(file, buffer, len) (fread(buffer, len, 1, file) != 0)

struct Bitmap_File_Head_Struct {
  char zzMagic[2];       /* 00 "BM" */
  unsigned long bfSize;  /* 02 */
  unsigned short zzHotX; /* 06 */
  unsigned short zzHotY; /* 08 */
  unsigned long bfOffs;  /* 0A */
  unsigned long biSize;  /* 0E */
} Bitmap_File_Head;

struct Bitmap_Head_Struct {
  long biWidth;            /* 12 */
  long biHeight;           /* 16, negative for top-down rows */
  unsigned short biPlanes; /* 1A */
  unsigned short biBitCnt; /* 1C */
  unsigned long biCompr;   /* 1E */
  unsigned long biSizeIm;  /* 22 */
  unsigned long biXPels;   /* 26 */
  unsigned long biYPels;   /* 2A */
  unsigned long biClrUsed; /* 2E */
  unsigned long biClrImp;  /* 32 */
  unsigned long masks[4];  /* 36 */
  /* 3A */
} Bitmap_Head;

typedef struct {
  unsigned long mask;
  unsigned long shiftin;
  float max_value;
} Bitmap_Channel;

static void setMasksDefault(unsigned short biBitCnt, Bitmap_Channel *masks)
{
  switch (biBitCnt) {
  case 32:
    masks[0].mask = 0x00ff0000;
    masks[0].shiftin = 16;
    masks[0].max_value = (float)255.0;
    masks[1].mask = 0x0000ff00;
    masks[1].shiftin = 8;
    masks[1].max_value = (float)255.0;
    masks[2].mask = 0x000000ff;
    masks[2].shiftin = 0;
    masks[2].max_value = (float)255.0;
    masks[3].mask = 0x00000000;
    masks[3].shiftin = 0;
    masks[3].max_value = (float)0.0;
    break;

  case 24:
    masks[0].mask = 0xff0000;
    masks[0].shiftin = 16;
    masks[0].max_value = (float)255.0;
    masks[1].mask = 0x00ff00;
    masks[1].shiftin = 8;
    masks[1].max_value = (float)255.0;
    masks[2].mask = 0x0000ff;
    masks[2].shiftin = 0;
    masks[2].max_value = (float)255.0;
    masks[3].mask = 0x0;
    masks[3].shiftin = 0;
    masks[3].max_value = (float)0.0;
    break;

  case 16:
    masks[0].mask = 0x7c00;
    masks[0].shiftin = 10;
    masks[0].max_value = (float)31.0;
    masks[1].mask = 0x03e0;
    masks[1].shiftin = 5;
    masks[1].max_value = (float)31.0;
    masks[2].mask = 0x001f;
    masks[2].shiftin = 0;
    masks[2].max_value = (float)31.0;
    masks[3].mask = 0x0;
    masks[3].shiftin = 0;
    masks[3].max_value = (float)0.0;
    break;

  default:
    break;
  }
}

static long ToL(unsigned char *);
static short ToS(unsigned char *);
static int ReadColorMap(FILE *, unsigned char[256][3], int, int, gboolean *, at_exception_type *);
static gboolean ReadChannelMasks(unsigned long *, Bitmap_Channel *, unsigned int);
static unsigned char *ReadImage(FILE *, int, int, unsigned char[256][3], int, int, int, int,
                                gboolean, const Bitmap_Channel *, at_exception_type *);

at_bitmap input_bmp_reader(gchar *filename, at_input_opts_type *opts, at_msg_func msg_func,
                           gpointer msg_data, gpointer user_data)
{
  FILE *fd;
  unsigned char buffer[128];
  int ColormapSize, rowbytes, Maps;
  gboolean Grey = FALSE;
  gboolean topdown = FALSE;
  /* Zeroed: ReadColorMap() fills only the entries the file declares, and a
     pixel index beyond them must read black, not stack garbage.  */
  unsigned char ColorMap[256][3] = {{0}};
  at_bitmap image = at_bitmap_init(0, 0, 0, 1);
  unsigned char *image_storage;
  at_exception_type exp = at_exception_new(msg_func, msg_data);
  char magick[2];
  Bitmap_Channel masks[4];

  fd = fopen(filename, "rb");

  if (!fd) {
    at_exception_fatal_code(&exp, AT_ERROR_OPEN, "Can't open %s: %s", filename, g_strerror(errno));
    return image; /* nothing to close yet */
  }

  /* It is a File. Now is it a Bitmap? Read the shortest possible header. */

  if (!ReadOK(fd, magick, 2) ||
      !(!strncmp(magick, "BA", 2) || !strncmp(magick, "BM", 2) || !strncmp(magick, "IC", 2) ||
        !strncmp(magick, "PT", 2) || !strncmp(magick, "CI", 2) || !strncmp(magick, "CP", 2))) {
    at_exception_fatal_code(&exp, AT_ERROR_FORMAT, "BMP: %s is not a valid BMP file", filename);
    goto cleanup;
  }

  while (!strncmp(magick, "BA", 2)) {
    if (!ReadOK(fd, buffer, 12)) {
      at_exception_fatal_code(&exp, AT_ERROR_FORMAT, "BMP: %s is not a valid BMP file", filename);
      goto cleanup;
    }

    if (!ReadOK(fd, magick, 2)) {
      at_exception_fatal_code(&exp, AT_ERROR_FORMAT, "BMP: %s is not a valid BMP file", filename);
      goto cleanup;
    }
  }

  if (!ReadOK(fd, buffer, 12)) ////
  {
    at_exception_fatal_code(&exp, AT_ERROR_FORMAT, "BMP: %s is not a valid BMP file", filename);
    goto cleanup;
  }

  /* bring them to the right byteorder. Not too nice, but it should work */

  Bitmap_File_Head.bfSize = ToL(&buffer[0x00]);
  Bitmap_File_Head.zzHotX = ToS(&buffer[0x04]);
  Bitmap_File_Head.zzHotY = ToS(&buffer[0x06]);
  Bitmap_File_Head.bfOffs = ToL(&buffer[0x08]);

  if (!ReadOK(fd, buffer, 4)) {
    at_exception_fatal_code(&exp, AT_ERROR_FORMAT, "BMP: %s is not a valid BMP file", filename);
    goto cleanup;
  }

  Bitmap_File_Head.biSize = ToL(&buffer[0x00]);

  /* What kind of bitmap is it? */

  if (Bitmap_File_Head.biSize == 12) { /* OS/2 1.x ? */
    if (!ReadOK(fd, buffer, 8)) {
      at_exception_fatal_code(&exp, AT_ERROR_FORMAT, "BMP: can't read the header of %s", filename);
      goto cleanup;
    }

    Bitmap_Head.biWidth = ToS(&buffer[0x00]);  /* 12 */
    Bitmap_Head.biHeight = ToS(&buffer[0x02]); /* 14 */
    Bitmap_Head.biPlanes = ToS(&buffer[0x04]); /* 16 */
    Bitmap_Head.biBitCnt = ToS(&buffer[0x06]); /* 18 */
    Bitmap_Head.biCompr = 0;
    Bitmap_Head.biSizeIm = 0;
    Bitmap_Head.biXPels = Bitmap_Head.biYPels = 0;
    Bitmap_Head.biClrUsed = 0;
    Bitmap_Head.biClrImp = 0;
    Bitmap_Head.masks[0] = 0;
    Bitmap_Head.masks[1] = 0;
    Bitmap_Head.masks[2] = 0;
    Bitmap_Head.masks[3] = 0;

    memset(masks, 0, sizeof(masks));
    Maps = 3;

  } else if (Bitmap_File_Head.biSize == 40) { /* Windows 3.x */
    if (!ReadOK(fd, buffer, 36)) {
      at_exception_fatal_code(&exp, AT_ERROR_FORMAT, "BMP: can't read the header of %s", filename);
      goto cleanup;
    }

    Bitmap_Head.biWidth = ToL(&buffer[0x00]);   /* 12 */
    Bitmap_Head.biHeight = ToL(&buffer[0x04]);  /* 16 */
    Bitmap_Head.biPlanes = ToS(&buffer[0x08]);  /* 1A */
    Bitmap_Head.biBitCnt = ToS(&buffer[0x0A]);  /* 1C */
    Bitmap_Head.biCompr = ToL(&buffer[0x0C]);   /* 1E */
    Bitmap_Head.biSizeIm = ToL(&buffer[0x10]);  /* 22 */
    Bitmap_Head.biXPels = ToL(&buffer[0x14]);   /* 26 */
    Bitmap_Head.biYPels = ToL(&buffer[0x18]);   /* 2A */
    Bitmap_Head.biClrUsed = ToL(&buffer[0x1C]); /* 2E */
    Bitmap_Head.biClrImp = ToL(&buffer[0x20]);  /* 32 */
    Bitmap_Head.masks[0] = 0;
    Bitmap_Head.masks[1] = 0;
    Bitmap_Head.masks[2] = 0;
    Bitmap_Head.masks[3] = 0;

    Maps = 4;
    memset(masks, 0, sizeof(masks));

    if (Bitmap_Head.biCompr == BI_BITFIELDS) {
      if (!ReadOK(fd, buffer, 3 * sizeof(unsigned long))) {
        at_exception_fatal_code(&exp, AT_ERROR_FORMAT, "BMP: can't read the header of %s",
                                filename);
        goto cleanup;
      }

      Bitmap_Head.masks[0] = ToL(&buffer[0x00]);
      Bitmap_Head.masks[1] = ToL(&buffer[0x04]);
      Bitmap_Head.masks[2] = ToL(&buffer[0x08]);

      ReadChannelMasks(&Bitmap_Head.masks[0], masks, 3);
    } else if (Bitmap_Head.biCompr == BI_RGB) {
      setMasksDefault(Bitmap_Head.biBitCnt, masks);
    } else if ((Bitmap_Head.biCompr != BI_RLE4) && (Bitmap_Head.biCompr != BI_RLE8)) {
      /* BI_ALPHABITFIELDS, etc. */
      at_exception_fatal_code(&exp, AT_ERROR_UNSUPPORTED, "BMP: %s uses an unsupported compression",
                              filename);
      goto cleanup;
    }
  } else if (Bitmap_File_Head.biSize >= 56 && Bitmap_File_Head.biSize <= 64) {
    /* enhanced Windows format with bit masks */

    if (!ReadOK(fd, buffer, Bitmap_File_Head.biSize - 4)) {

      at_exception_fatal_code(&exp, AT_ERROR_FORMAT, "BMP: can't read the header of %s", filename);
      goto cleanup;
    }

    Bitmap_Head.biWidth = ToL(&buffer[0x00]);   /* 12 */
    Bitmap_Head.biHeight = ToL(&buffer[0x04]);  /* 16 */
    Bitmap_Head.biPlanes = ToS(&buffer[0x08]);  /* 1A */
    Bitmap_Head.biBitCnt = ToS(&buffer[0x0A]);  /* 1C */
    Bitmap_Head.biCompr = ToL(&buffer[0x0C]);   /* 1E */
    Bitmap_Head.biSizeIm = ToL(&buffer[0x10]);  /* 22 */
    Bitmap_Head.biXPels = ToL(&buffer[0x14]);   /* 26 */
    Bitmap_Head.biYPels = ToL(&buffer[0x18]);   /* 2A */
    Bitmap_Head.biClrUsed = ToL(&buffer[0x1C]); /* 2E */
    Bitmap_Head.biClrImp = ToL(&buffer[0x20]);  /* 32 */
    Bitmap_Head.masks[0] = ToL(&buffer[0x24]);  /* 36 */
    Bitmap_Head.masks[1] = ToL(&buffer[0x28]);  /* 3A */
    Bitmap_Head.masks[2] = ToL(&buffer[0x2C]);  /* 3E */
    Bitmap_Head.masks[3] = ToL(&buffer[0x30]);  /* 42 */

    Maps = 4;
    ReadChannelMasks(&Bitmap_Head.masks[0], masks, 4);
  } else if (Bitmap_File_Head.biSize == 108 || Bitmap_File_Head.biSize == 124) {
    /* BMP Version 4 or 5 */

    if (!ReadOK(fd, buffer, Bitmap_File_Head.biSize - 4)) {
      at_exception_fatal_code(&exp, AT_ERROR_FORMAT, "BMP: can't read the header of %s", filename);
      goto cleanup;
    }

    Bitmap_Head.biWidth = ToL(&buffer[0x00]);
    Bitmap_Head.biHeight = ToL(&buffer[0x04]);
    Bitmap_Head.biPlanes = ToS(&buffer[0x08]);
    Bitmap_Head.biBitCnt = ToS(&buffer[0x0A]);
    Bitmap_Head.biCompr = ToL(&buffer[0x0C]);
    Bitmap_Head.biSizeIm = ToL(&buffer[0x10]);
    Bitmap_Head.biXPels = ToL(&buffer[0x14]);
    Bitmap_Head.biYPels = ToL(&buffer[0x18]);
    Bitmap_Head.biClrUsed = ToL(&buffer[0x1C]);
    Bitmap_Head.biClrImp = ToL(&buffer[0x20]);
    Bitmap_Head.masks[0] = ToL(&buffer[0x24]);
    Bitmap_Head.masks[1] = ToL(&buffer[0x28]);
    Bitmap_Head.masks[2] = ToL(&buffer[0x2C]);
    Bitmap_Head.masks[3] = ToL(&buffer[0x30]);

    Maps = 4;

    if (Bitmap_Head.biCompr == BI_BITFIELDS) {
      ReadChannelMasks(&Bitmap_Head.masks[0], masks, 4);
    } else if (Bitmap_Head.biCompr == BI_RGB) {
      setMasksDefault(Bitmap_Head.biBitCnt, masks);
    }
  } else {
    at_exception_fatal_code(&exp, AT_ERROR_FORMAT, "BMP: can't read the header of %s", filename);
    goto cleanup;
  }

  /* Valid options 1, 4, 8, 16, 24, 32 */
  /* 16 is awful, we should probably shoot whoever invented it */

  switch (Bitmap_Head.biBitCnt) {
  case 1:
  case 2:
  case 4:
  case 8:
  case 16:
  case 24:
  case 32:
    break;
  default:
    at_exception_fatal_code(&exp, AT_ERROR_FORMAT, "BMP: %s is not a valid BMP file", filename);
    goto cleanup;
  }

  /* There should be some colors used! */

  ColormapSize = (Bitmap_File_Head.bfOffs - Bitmap_File_Head.biSize - 14) / Maps;

  if ((Bitmap_Head.biClrUsed == 0) && (Bitmap_Head.biBitCnt <= 8)) {
    ColormapSize = Bitmap_Head.biClrUsed = 1 << Bitmap_Head.biBitCnt;
  }

  if (ColormapSize > 256)
    ColormapSize = 256;

  /* Sanity checks */

  if (Bitmap_Head.biHeight == 0 || Bitmap_Head.biWidth == 0) {
    at_exception_fatal_code(&exp, AT_ERROR_FORMAT, "BMP: %s is not a valid BMP file", filename);
    goto cleanup;
  }

  /* biHeight may be negative, but -2147483648 is dangerous because:
         -2147483648 == -(-2147483648) */
  if (Bitmap_Head.biWidth < 0 || Bitmap_Head.biHeight == -2147483648) {
    at_exception_fatal_code(&exp, AT_ERROR_FORMAT, "BMP: %s is not a valid BMP file", filename);
    goto cleanup;
  }

  /* A negative height means the rows are stored top-down instead of
     bottom-up.  Read with the absolute height and flip the result.  */
  if (Bitmap_Head.biHeight < 0) {
    topdown = TRUE;
    Bitmap_Head.biHeight = -Bitmap_Head.biHeight;
  }

  if (Bitmap_Head.biPlanes != 1) {
    at_exception_fatal_code(&exp, AT_ERROR_FORMAT, "BMP: %s is not a valid BMP file", filename);
    goto cleanup;
  }

  if (Bitmap_Head.biClrUsed > 256 && Bitmap_Head.biBitCnt <= 8) {
    at_exception_fatal_code(&exp, AT_ERROR_FORMAT, "BMP: %s is not a valid BMP file", filename);
    goto cleanup;
  }

  /* Coordinates run through the fitter as 32-bit floats, so a dimension must
     stay within AT_MAX_IMAGE_DIMENSION (issue #558).  The total pixel count is
     bounded more tightly just below, where width*height*4 is kept within
     INT_MAX so the reader's own size arithmetic cannot overflow.  */
  if (Bitmap_Head.biWidth > AT_MAX_IMAGE_DIMENSION ||
      Bitmap_Head.biHeight > AT_MAX_IMAGE_DIMENSION) {
    at_exception_fatal_code(&exp, AT_ERROR_UNSUPPORTED, "BMP: %s is too large", filename);
    goto cleanup;
  }

  /* protect against integer overflows caused by malicious BMPs */
  /* use divisions in comparisons to avoid type overflows */

  if (((unsigned long)Bitmap_Head.biWidth) > (unsigned int)0x7fffffff / Bitmap_Head.biBitCnt ||
      ((unsigned long)Bitmap_Head.biWidth) >
          ((unsigned int)0x7fffffff / Bitmap_Head.biHeight) / 4) {
    at_exception_fatal_code(&exp, AT_ERROR_FORMAT, "BMP: %s is not a valid BMP file", filename);
    goto cleanup;
  }

  /* Windows and OS/2 declare filler so that rows are a multiple of
   * word length (32 bits == 4 bytes)
   */

  unsigned long overflowTest = Bitmap_Head.biWidth * Bitmap_Head.biBitCnt;
  if (overflowTest / Bitmap_Head.biWidth != Bitmap_Head.biBitCnt) {
    at_exception_fatal_code(&exp, AT_ERROR_UNSUPPORTED, "BMP: %s is too wide", filename);
    goto cleanup;
  }

  rowbytes = ((Bitmap_Head.biWidth * Bitmap_Head.biBitCnt - 1) / 32) * 4 + 4;

  DEBUG("Size: %lu, Colors: %lu, Bits: %u, Width: %ld, Height: %ld, Comp: %lu, Zeile: %d",
        Bitmap_File_Head.bfSize, Bitmap_Head.biClrUsed, Bitmap_Head.biBitCnt, Bitmap_Head.biWidth,
        Bitmap_Head.biHeight, Bitmap_Head.biCompr, rowbytes);

  if (Bitmap_Head.biBitCnt <= 8) {
    DEBUG("Colormap read");
    /* Get the Colormap */
    if (!ReadColorMap(fd, ColorMap, ColormapSize, Maps, &Grey, &exp))
      goto cleanup;
  }

  fseek(fd, Bitmap_File_Head.bfOffs, SEEK_SET);

  /* Get the Image and return the ID or -1 on error */
  image_storage =
      ReadImage(fd, Bitmap_Head.biWidth, Bitmap_Head.biHeight, ColorMap, Bitmap_Head.biClrUsed,
                Bitmap_Head.biBitCnt, Bitmap_Head.biCompr, rowbytes, Grey, masks, &exp);

  if (topdown && image_storage) {
    /* ReadImage() stored the rows bottom-up; swap them into place. */
    size_t rowstride = (size_t)Bitmap_Head.biWidth * (Grey ? 1 : 3);
    g_autofree unsigned char *row = g_malloc(rowstride);
    long top, bottom;

    for (top = 0, bottom = Bitmap_Head.biHeight - 1; top < bottom; top++, bottom--) {
      memcpy(row, image_storage + top * rowstride, rowstride);
      memcpy(image_storage + top * rowstride, image_storage + bottom * rowstride, rowstride);
      memcpy(image_storage + bottom * rowstride, row, rowstride);
    }
  }

  image = at_bitmap_init(image_storage, Bitmap_Head.biWidth, Bitmap_Head.biHeight, Grey ? 1 : 3);
cleanup:
  fclose(fd);
  return (image);
}

static gboolean ReadColorMap(FILE *fd, unsigned char buffer[256][3], int number, int size,
                             gboolean *Grey, at_exception_type *exp)
{
  int i;
  unsigned char rgb[4];

  *Grey = (number > 2);
  for (i = 0; i < number; i++) {
    if (!ReadOK(fd, rgb, size)) {
      at_exception_fatal_code(exp, AT_ERROR_FORMAT, "BMP: bad colour map");
      return FALSE;
    }

    /* Bitmap save the colors in another order! But change only once! */

    buffer[i][0] = rgb[2];
    buffer[i][1] = rgb[1];
    buffer[i][2] = rgb[0];
    *Grey = ((*Grey) && (rgb[0] == rgb[1]) && (rgb[1] == rgb[2]));
  }
cleanup:
  return TRUE;
}

static gboolean ReadChannelMasks(unsigned long *tmp, Bitmap_Channel *masks, unsigned int channels)
{
  unsigned int i;

  for (i = 0; i < channels; i++) {
    unsigned int mask;
    int nbits, offset, bit;

    mask = (unsigned int)tmp[i];
    masks[i].mask = mask;
    nbits = 0;
    offset = -1;

    for (bit = 0; bit < 32; bit++) {
      if (mask & 1) {
        nbits++;
        if (offset == -1)
          offset = bit;
      }

      mask = mask >> 1;
    }

    masks[i].shiftin = offset;
    masks[i].max_value = (float)((1 << nbits) - 1);

#ifdef _DEBUG
    LOG4("Channel %d mask %08x in %d max_val %d\n", i, masks[i].mask, masks[i].shiftin,
         (int)masks[i].max_value);
#endif
  }

  return TRUE;
}

/*static gint32
ReadImage(FILE                 *fd,
        const gchar          *filename,
        gint                  width,
        gint                  height,
        guchar                cmap[256][3],
        gint                  ncols,
        gint                  bpp,
        gint                  compression,
        gint                  rowbytes,
        gboolean              gray,
        const BitmapChannel  *masks,
        GError              **error)*/

static unsigned char *ReadImage(FILE *fd, int width, int height, unsigned char cmap[256][3],
                                int ncols, int bpp, int compression, int rowbytes, gboolean Grey,
                                const Bitmap_Channel *masks, at_exception_type *exp)
{
  unsigned char v, n;
  int xpos = 0;
  int ypos = 0;
  unsigned char *image;
  unsigned char *temp, *row_buf;
  long rowstride, channels;
  unsigned short rgb;
  int i, i_max, j;
  int total_bytes_read;
  unsigned int px32;
  /* Whether the file ended before the bitmap did (#433).  */
  gboolean truncated = FALSE;
  /* Bytes of pixels in a row of 16, 24 or 32 bpp, without the padding to a
     multiple of 4.  */
  int pixbytes = width * (bpp / 8);

  if (!(compression == BI_RGB || (bpp == 8 && compression == BI_RLE8) ||
        (bpp == 4 && compression == BI_RLE4) || (bpp == 16 && compression == BI_BITFIELDS) ||
        (bpp == 32 && compression == BI_BITFIELDS))) {
    at_exception_fatal_code(exp, AT_ERROR_UNSUPPORTED,
                            "BMP: unsupported combination of %u bits per pixel and compression %u",
                            (unsigned)bpp, (unsigned)compression);
    return NULL;
  }

  if (bpp >= 16) { /* color image */
    /* Only red, green and blue are stored, whatever the masks say: an alpha
       mask is ignored (AutoTrace has no alpha channel), and the bitmap is
       handed on as 3-channel.  */
    channels = 3;
  } else if (Grey) /* Grey image */
  {
    channels = 1;
  } else { /* indexed image */
    channels = 1;
  }
  /* Zero-filled, so that pixels an RLE bitmap leaves unspecified (skipped
     by a delta record or an early end of line or bitmap) show up as the
     zeroth palette entry.  */
  image = g_malloc0(width * height * channels * sizeof(unsigned char));
  row_buf = g_malloc(rowbytes);
  rowstride = width * channels;

  ypos = height - 1; /* Bitmaps begin in the lower left corner */

  switch (bpp) {

  case 32: {
    while (TRUE) {
      /* A row of 4-byte pixels needs no padding.  */
      if (!ReadOK(fd, row_buf, pixbytes)) {
        truncated = TRUE;
        break;
      }
      temp = image + (ypos * rowstride);
      for (xpos = 0; xpos < width; ++xpos) {
        px32 = ToL(&row_buf[xpos * 4]);
        unsigned char red = *(temp++) =
            ((px32 & masks[0].mask) >> masks[0].shiftin) * 255.0 / masks[0].max_value + 0.5;
        unsigned char green = *(temp++) =
            ((px32 & masks[1].mask) >> masks[1].shiftin) * 255.0 / masks[1].max_value + 0.5;
        unsigned char blue = *(temp++) =
            ((px32 & masks[2].mask) >> masks[2].shiftin) * 255.0 / masks[2].max_value + 0.5;
        /* currently alpha channels are not supported by AutoTrace, thus simply ignored */
        /*if (channels > 3)
         *(temp++) = ((px32 & masks[3].mask) >> masks[3].shiftin) * 255.0 / masks[3].max_value +
         * 0.5;*/
      }

      if (ypos == 0)
        break;

      --ypos; /* next line */
    }
  } break;

  case 24: {
    while (TRUE) {
      if (!ReadOK(fd, row_buf, pixbytes)) {
        truncated = TRUE;
        break;
      }
      /* Then the padding to a multiple of 4.  If the file ends inside the
         last row's padding, nothing of the picture is missing (#462); if
         it ends inside an earlier one, the next row's read fails.  */
      if (rowbytes > pixbytes)
        (void)ReadOK(fd, row_buf + pixbytes, rowbytes - pixbytes);
      temp = image + (ypos * rowstride);
      for (xpos = 0; xpos < width; ++xpos) {
        *(temp++) = row_buf[xpos * 3 + 2];
        *(temp++) = row_buf[xpos * 3 + 1];
        *(temp++) = row_buf[xpos * 3];
      }

      if (ypos == 0)
        break;

      --ypos; /* next line */
    }
  } break;

  case 16: {
    while (TRUE) {
      if (!ReadOK(fd, row_buf, pixbytes)) {
        truncated = TRUE;
        break;
      }
      /* Then the padding to a multiple of 4.  If the file ends inside the
         last row's padding, nothing of the picture is missing (#462); if
         it ends inside an earlier one, the next row's read fails.  */
      if (rowbytes > pixbytes)
        (void)ReadOK(fd, row_buf + pixbytes, rowbytes - pixbytes);
      temp = image + (ypos * rowstride);
      for (xpos = 0; xpos < width; ++xpos) {
        rgb = ToS(&row_buf[xpos * 2]);
        *(temp++) = ((rgb & masks[0].mask) >> masks[0].shiftin) * 255.0 / masks[0].max_value + 0.5;
        *(temp++) = ((rgb & masks[1].mask) >> masks[1].shiftin) * 255.0 / masks[1].max_value + 0.5;
        *(temp++) = ((rgb & masks[2].mask) >> masks[2].shiftin) * 255.0 / masks[2].max_value + 0.5;
        /* currently alpha channels are not supported by AutoTrace, thus simply ignored */
        /*if (channels > 3)
         *(temp++) = ((rgb & masks[3].mask) >> masks[3].shiftin) * 255.0 / masks[3].max_value +
         * 0.5;*/
      }

      if (ypos == 0)
        break;

      --ypos; /* next line */
    }
  } break;

  case 8:
  case 4:
  case 2:
  case 1: {
    if (compression == 0) {
      while (TRUE) {
        if (!ReadOK(fd, &v, 1)) {
          truncated = TRUE;
          break;
        }
        for (i = 1; (i <= (8 / bpp)) && (xpos < width); i++, xpos++) {
          temp = image + (ypos * rowstride) + (xpos * channels);
          *temp = (v & (((1 << bpp) - 1) << (8 - (i * bpp)))) >> (8 - (i * bpp));
        }

        if (xpos == width) {
          ReadOK(fd, row_buf, rowbytes - 1 - (width * bpp - 1) / 8);
          ypos--;
          xpos = 0;
        }
        if (ypos < 0)
          break;
      }
      break;
    } else {
      /* compressed image (either RLE8 or RLE4) */
      while (ypos >= 0 && xpos <= width) {
        if (!ReadOK(fd, row_buf, 2)) {
          /* After the last row, only the end-of-line and end-of-bitmap
             records are missing, and nothing of the picture.  */
          if (!(ypos == 0 && xpos >= width))
            truncated = TRUE;
          break;
        }

        if ((unsigned char)row_buf[0] != 0)
        /* Count + Color - record */
        {
          /* encoded mode run -
           *   row_buf[0] == run_length
           *   row_buf[1] == pixel data
           */
          for (j = 0; ((unsigned char)j < (unsigned char)row_buf[0]) && (xpos < width);) {
            for (i = 1; ((i <= (8 / bpp)) && (xpos < width) &&
                         ((unsigned char)j < (unsigned char)row_buf[0]));
                 i++, xpos++, j++) {
              temp = image + (ypos * rowstride) + (xpos * channels);
              *temp = (unsigned char)((row_buf[1] & (((1 << bpp) - 1) << (8 - (i * bpp)))) >>
                                      (8 - (i * bpp)));
            }
          }
        }
        if ((row_buf[0] == 0) && (row_buf[1] > 2))
        /* uncompressed record */
        {
          n = row_buf[1];
          total_bytes_read = 0;

          for (j = 0; j < n; j += (8 / bpp)) {
            /* read the next byte in the record */
            if (!ReadOK(fd, &v, 1)) {
              truncated = TRUE;
              break;
            }

            total_bytes_read++;

            /* read all pixels from that byte */
            i_max = 8 / bpp;
            if (n - j < i_max) {
              i_max = n - j;
            }

            i = 1;
            while ((i <= i_max) && (xpos < width)) {
              temp = image + (ypos * rowstride) + (xpos * channels);
              *temp = (v >> (8 - (i * bpp))) & ((1 << bpp) - 1);
              i++;
              xpos++;
            }
          }
          if (truncated)
            break;

          /* absolute mode runs are padded to 16-bit alignment */
          if (total_bytes_read % 2)
            fread(&v, 1, 1, fd); // ReadOk
        }
        if (((unsigned char)row_buf[0] == 0) && ((unsigned char)row_buf[1] == 0))
        /* Line end */
        {
          ypos--;
          xpos = 0;
        }
        if (((unsigned char)row_buf[0] == 0) && ((unsigned char)row_buf[1] == 1))
        /* Bitmap end */
        {
          break;
        }
        if (((unsigned char)row_buf[0] == 0) && ((unsigned char)row_buf[1] == 2))
        /* Deltarecord */
        {
          if (!ReadOK(fd, row_buf, 2)) {
            truncated = TRUE;
            break;
          }
          xpos += (unsigned char)row_buf[0];
          ypos -= (unsigned char)row_buf[1];
        }
      }
      break;
    }
  } break;
  default:
    /* This is very bad, we should not be here */
    break;
  }

  /* What was decoded is kept, and the rest is left as it was zero-filled
     above, but the client should know that the picture is incomplete.  */
  if (truncated)
    at_exception_warning(exp, "BMP: the file ends before the bitmap does");

  if (bpp <= 8) {
    unsigned char *temp2, *temp3;
    unsigned char index;
    temp2 = temp = image;
    image = g_malloc(width * height * 3 * sizeof(unsigned char)); //???
    temp3 = image;
    for (ypos = 0; ypos < height; ypos++) {
      for (xpos = 0; xpos < width; xpos++) {
        index = *temp2++;
        *temp3++ = cmap[index][0];
        if (!Grey) {
          *temp3++ = cmap[index][1];
          *temp3++ = cmap[index][2];
        }
      }
    }
    g_free(temp);
  }

  g_free(row_buf);
  return image;
}

/* Read little-endian integers from a header buffer.  memcpy plus GLib's byte
   order macros avoid shifting a byte into the sign bit of an int, which is
   undefined behaviour.  The results are what the shifts produced in
   practice: 32-bit values are sign-extended into long. */
static long ToL(unsigned char *puffer)
{
  guint32 v;

  memcpy(&v, puffer, sizeof v);
  return (gint32)GUINT32_FROM_LE(v);
}

static short ToS(unsigned char *puffer)
{
  guint16 v;

  memcpy(&v, puffer, sizeof v);
  return (gint16)GUINT16_FROM_LE(v);
}
