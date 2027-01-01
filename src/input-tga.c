/*
 * Copyright (C) 1999, 2000, 2001 Martin Weber
 * SPDX-FileCopyrightText: © 2000-2002 Martin Weber
 * SPDX-FileCopyrightText: © 2000-2003 Masatake YAMATO
 * SPDX-FileCopyrightText: © 2017-2025 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* TODO: bitmap functions */

#include "autotrace.h"
#include "autotrace-private.h"
#include "input.h"
#include "logreport.h"
#include <errno.h>
#include <glib.h>
#include <stdio.h>
#include <string.h>

/* TODO:
   - Handle loading images that aren't 8 bits per channel.
*/

/* Round up a division to the nearest integer. */
#define ROUNDUP_DIVIDE(n, d) (((n) + (d - 1)) / (d))

#define INDEXED 1
#define INDEXEDA 2
#define GRAY 3
#define RGB 5

struct tga_header {
  unsigned char idLength;
  unsigned char colorMapType;

  /* The image type. */
#define TGA_TYPE_MAPPED 1
#define TGA_TYPE_COLOR 2
#define TGA_TYPE_GRAY 3
#define TGA_TYPE_MAPPED_RLE 9
#define TGA_TYPE_COLOR_RLE 10
#define TGA_TYPE_GRAY_RLE 11
  unsigned char imageType;

  /* Color Map Specification. */
  /* We need to separately specify high and low bytes to avoid endianness
     and alignment problems. */
  unsigned char colorMapIndexLo, colorMapIndexHi;
  unsigned char colorMapLengthLo, colorMapLengthHi;
  unsigned char colorMapSize;

  /* Image Specification. */
  unsigned char xOriginLo, xOriginHi;
  unsigned char yOriginLo, yOriginHi;

  unsigned char widthLo, widthHi;
  unsigned char heightLo, heightHi;

  unsigned char bpp;

  /* Image descriptor.
     3-0: attribute bpp
     4:   left-to-right ordering
     5:   top-to-bottom ordering
     7-6: zero
   */
#define TGA_DESC_ABITS 0x0f
#define TGA_DESC_HORIZONTAL 0x10
#define TGA_DESC_VERTICAL 0x20
  unsigned char descriptor;
};

static at_bitmap ReadImage(FILE *fp, struct tga_header *hdr, at_exception_type *exp);
at_bitmap input_tga_reader(gchar *filename, at_input_opts_type *opts, at_msg_func msg_func,
                           gpointer msg_data, gpointer user_data)
{
  FILE *fp;
  struct tga_header hdr;

  at_bitmap image = at_bitmap_init(0, 0, 0, 1);
  at_exception_type exp = at_exception_new(msg_func, msg_data);

  fp = fopen(filename, "rb");
  if (!fp) {
    at_exception_fatal_code(&exp, AT_ERROR_OPEN, "Can't open %s: %s", filename, g_strerror(errno));
    return image;
  }

  /* Read the header. */

  if (fread(&hdr, sizeof(hdr), 1, fp) != 1) {
    at_exception_fatal_code(&exp, AT_ERROR_FORMAT, "TGA: can't read the header of %s", filename);
    goto cleanup;
  }

  /* Skip the image ID field. */
  if (hdr.idLength && fseek(fp, hdr.idLength, SEEK_CUR)) {
    at_exception_fatal_code(&exp, AT_ERROR_FORMAT, "TGA: can't skip the ID field of %s", filename);
    goto cleanup;
  }

  image = ReadImage(fp, &hdr, &exp);
cleanup:
  fclose(fp);
  return image;
}

#define RLE_PACKETSIZE 0x80

/* The state of the RLE decoder for one image: a packet decoded beyond the
   end of the last read, to be copied out by the next one.  It belongs to
   the image being read, not to the reader: shared, it kept the size of the
   first image's pixels and the bytes left from the last image.  A pixel has
   at most 4 bytes.  */
typedef struct {
  unsigned char buf[RLE_PACKETSIZE * 4];
  int len, pos;
} rle_state;

static int std_fread(unsigned char *buf, int datasize, int nelems, FILE *fp, rle_state *state)
{
  (void)state;
  return fread(buf, datasize, nelems, fp);
}

/* Decode a bufferful of file. */
static int rle_fread(unsigned char *buf, int datasize, int nelems, FILE *fp, rle_state *state)
{
  int j, k;
  int buflen, count, bytes;
  unsigned char *p;

  /* Scale the buffer length. */
  buflen = nelems * datasize;

  j = 0;
  while (j < buflen) {
    if (state->pos < state->len) {
      /* Copy bytes from our previously decoded buffer. */
      bytes = MIN(buflen - j, state->len - state->pos);
      memcpy(buf + j, state->buf + state->pos, bytes);
      j += bytes;
      state->pos += bytes;

      /* If we used up all of our state bytes, then reset them. */
      if (state->pos >= state->len) {
        state->pos = 0;
        state->len = 0;
      }

      /* If we filled the buffer, then exit the loop. */
      if (j >= buflen)
        break;
    }

    /* Decode the next packet. */
    count = fgetc(fp);
    if (count == EOF) {
      return j / datasize;
    }

    /* Scale the byte length to the size of the data. */
    bytes = ((count & ~RLE_PACKETSIZE) + 1) * datasize;

    if (j + bytes <= buflen) {
      /* We can copy directly into the image buffer. */
      p = buf + j;
    } else {
      /* Decode it into the state buffer, which holds a packet of the
         largest pixels.  */
      p = state->buf;
    }

    if (count & RLE_PACKETSIZE) {
      /* Fill the buffer with the next value. */
      if (fread(p, datasize, 1, fp) != 1) {
        return j / datasize;
      }

      /* Optimized case for single-byte encoded data. */
      if (datasize == 1)
        memset(p + 1, *p, bytes - 1);
      else
        for (k = datasize; k < bytes; k += datasize)
          memcpy(p + k, p, datasize);
    } else {
      /* Read in the buffer. */
      if (fread(p, bytes, 1, fp) != 1) {
        return j / datasize;
      }
    }

    /* We may need to copy bytes from the state buffer. */
    if (p == state->buf)
      state->len = bytes;
    else
      j += bytes;
  }

  return nelems;
}

/* Whether what follows offset END of FP ends in a TGA 2.0 file's footer:
   26 bytes at the end of the file, the last 18 of them its signature.
   What comes between, the file's developer and extension areas, is not
   looked at.  */
static gboolean tga_footer_follows(FILE *fp, long end)
{
  static const char signature[] = "TRUEVISION-XFILE.";
  unsigned char footer[26];
  long at;

  if (end < 0 || fseek(fp, -(long)sizeof(footer), SEEK_END) != 0)
    return FALSE;
  at = ftell(fp);
  if (at < end || fread(footer, sizeof(footer), 1, fp) != 1)
    return FALSE;
  return memcmp(footer + 8, signature, sizeof(signature)) == 0;
}

static at_bitmap ReadImage(FILE *fp, struct tga_header *hdr, at_exception_type *exp)
{
  at_bitmap image = at_bitmap_init(0, 0, 0, 1);
  unsigned char *alphas = NULL;

  unsigned short width, height, bpp, abpp, pbpp, nalphas;
  int j, k;
  int pelbytes;
  int rle;
  unsigned cmap_entries = 0; /* entries in CMAP */
  int itype;
  unsigned char *cmap = NULL;

  /* Find out whether the image is horizontally or vertically reversed. */
  char horzrev = (char)(hdr->descriptor & TGA_DESC_HORIZONTAL);
  char vertrev = (char)(!(hdr->descriptor & TGA_DESC_VERTICAL));

  image.bitmap = NULL;

  /* Reassemble the multi-byte values correctly, regardless of
     host endianness. */
  width = (hdr->widthHi << 8) | hdr->widthLo;
  height = (hdr->heightHi << 8) | hdr->heightLo;

  bpp = hdr->bpp;
  abpp = hdr->descriptor & TGA_DESC_ABITS;

  if (hdr->imageType == TGA_TYPE_COLOR || hdr->imageType == TGA_TYPE_COLOR_RLE)
    pbpp = MIN(bpp / 3, 8) * 3;
  else if (abpp < bpp)
    pbpp = bpp - abpp;
  else
    pbpp = bpp;

  if (abpp + pbpp != bpp) {
    /* Assume that the alpha bits were set incorrectly.  */
    int given = abpp;
    gchar *message;

    abpp = bpp - pbpp;
    message = g_strdup_printf("TGA: %d bit image with %d bit alpha in %d bits per pixel; "
                              "using %d bit alpha",
                              pbpp, given, bpp, abpp);
    at_exception_warning(exp, message);
    g_free(message);
  }

  rle = 0;
  switch (hdr->imageType) {
  case TGA_TYPE_MAPPED_RLE:
    rle = 1;
  case TGA_TYPE_MAPPED:
    itype = INDEXED;

    /* Find the size of palette elements. */
    pbpp = MIN(hdr->colorMapSize / 3, 8) * 3;
    if (pbpp < hdr->colorMapSize)
      abpp = hdr->colorMapSize - pbpp;
    else
      abpp = 0;

    if (bpp != 8) { /* We can only cope with 8-bit indices. */
      at_exception_fatal_code(exp, AT_ERROR_UNSUPPORTED,
                              "TGA: index sizes other than 8 bits are unimplemented");
      return image;
    }
    break;

  case TGA_TYPE_GRAY_RLE:
    rle = 1;
  case TGA_TYPE_GRAY:
    itype = GRAY;
    break;

  case TGA_TYPE_COLOR_RLE:
    rle = 1;
  case TGA_TYPE_COLOR:
    itype = RGB;
    break;

  default: {
    at_exception_fatal_code(exp, AT_ERROR_FORMAT, "TGA: unrecognized image type %d",
                            hdr->imageType);
    return image;
  }
  }

  if ((abpp && abpp != 8) || ((itype == RGB || itype == INDEXED) && pbpp != 24) ||
      (itype == GRAY && pbpp != 8)) {
    /* FIXME: We haven't implemented bit-packed fields yet. */
    at_exception_fatal_code(exp, AT_ERROR_UNSUPPORTED,
                            "TGA: channel sizes other than 8 bits are unimplemented");
    return image;
  }

  /* Check that we have a color map only when we need it. */
  if (itype == INDEXED) {
    if (hdr->colorMapType != 1) {
      at_exception_fatal_code(exp, AT_ERROR_FORMAT,
                              "TGA: indexed image has invalid color map type %d",
                              hdr->colorMapType);
      return image;
    }
  } else if (hdr->colorMapType != 0) {
    at_exception_fatal_code(exp, AT_ERROR_FORMAT,
                            "TGA: non-indexed image has invalid color map type %d",
                            hdr->colorMapType);
    return image;
  }

  nalphas = 0;
  if (hdr->colorMapType == 1) {
    /* We need to read in the colormap. */
    int index, colors;
    unsigned int length;

    index = (hdr->colorMapIndexHi << 8) | hdr->colorMapIndexLo;
    length = (hdr->colorMapLengthHi << 8) | hdr->colorMapLengthLo;

    if (length == 0) {
      at_exception_fatal_code(exp, AT_ERROR_FORMAT, "TGA: invalid color map length %d", length);
      return image;
    }

    pelbytes = ROUNDUP_DIVIDE(hdr->colorMapSize, 8);
    colors = length + index;
    cmap_entries = colors;
    cmap = g_malloc(colors * pelbytes);

    /* Zero the entries up to the beginning of the map. */
    memset(cmap, 0, index * pelbytes);

    /* Read in the rest of the colormap. */
    if (fread(cmap + (index * pelbytes), pelbytes, length, fp) != length) {
      at_exception_fatal_code(exp, AT_ERROR_FORMAT, "TGA: premature end of file in the color map");
      g_free(cmap);
      return image;
    }

    /* If we have an alpha channel, then create a mapping to the alpha
       values. */
    if (pelbytes > 3)
      alphas = g_malloc(colors);

    k = 0;
    for (j = 0; j < colors * pelbytes; j += pelbytes) {
      /* Swap from BGR to RGB. */
      unsigned char tmp = cmap[j];
      cmap[k++] = cmap[j + 2];
      cmap[k++] = cmap[j + 1];
      cmap[k++] = tmp;

      /* Take the alpha values out of the colormap. */
      if (alphas)
        alphas[nalphas++] = cmap[j + 3];
    }

    /* If the last color was transparent, then omit it from the
       mapping. */
    if (nalphas && alphas[nalphas - 1] == 0)
      colors--;

    /* Now pretend as if we only have 8 bpp. */
    abpp = 0;
    pbpp = 8;
    pelbytes = 1;
  } else
    pelbytes = 3;

  /* Calculate TGA bytes per pixel: 1 to 4, as the checks above allow only
     8-bit channels and an 8-bit alpha.  */
  bpp = ROUNDUP_DIVIDE(pbpp + abpp, 8);

  {
    /* The file's pixels are read as they are, BPP bytes each, into RAW,
       and only then turned into the bitmap's 3 bytes.  Reading them
       straight into the bitmap overflowed it when a pixel had more than 3
       bytes, as with an alpha channel.  Sizes are counted in gsize, as
       65535 by 65535 pixels overflow an int, and both buffers are
       allocated with g_try_malloc0_n(), which fails rather than wrap
       where gsize has 32 bits.  */
    gsize npix = (gsize)width * height;
    gsize rowbytes = (gsize)width * bpp;
    unsigned char *raw, *area = NULL;
    unsigned char *dst;
    unsigned x, y;
    rle_state state = {{0}, 0, 0};
    int (*myfread)(unsigned char *, int, int, FILE *, rle_state *) = rle ? rle_fread : std_fread;
    int badread = 0;
    long end;

    if (npix == 0) {
      g_free(cmap);
      g_free(alphas);
      return at_bitmap_init(NULL, width, height, 3);
    }

    raw = g_try_malloc0_n(height, rowbytes);
    if (raw != NULL)
      area = g_try_malloc0_n(npix, 3);
    if (area == NULL) {
      at_exception_fatal_code(exp, AT_ERROR_UNSUPPORTED, "TGA: image too large (%ux%u pixels)",
                              (unsigned)width, (unsigned)height);
      g_free(raw);
      g_free(cmap);
      g_free(alphas);
      return image;
    }

    /* Read a row at a time, so that a count of pixels fits an int.  What a
       short file leaves out stays 0, from the first pixel it has not got
       whole on.  */
    for (y = 0; y < height && !badread; y++) {
      int got = (*myfread)(raw + y * rowbytes, bpp, width, fp, &state);
      if (got != width) {
        /* Probably premature end of file. */
        at_exception_warning(exp, "TGA: premature end of file");
        badread = 1;
        memset(raw + y * rowbytes + (gsize)got * bpp, 0, (gsize)(width - got) * bpp);
      }
    }

    /* A TGA 2.0 file goes on after its pixels, up to its footer.  */
    end = ftell(fp);
    if (fgetc(fp) != EOF && !tga_footer_follows(fp, end)) {
      at_exception_warning(exp, "TGA: too much input data, ignoring extra datum");
    }

    image = at_bitmap_init(area, width, height, 3);
    dst = image.bitmap;
    for (y = 0; y < height; y++) {
      /* Bitmap rows run from the top and pixels from the left.  A file
         whose rows run from the bottom is mirrored vertically, and one
         whose pixels run from the right horizontally; one whose origin
         is the bottom right, both.  */
      unsigned sy = vertrev ? height - 1u - y : y;
      for (x = 0; x < width; x++) {
        unsigned sx = horzrev ? width - 1u - x : x;
        const unsigned char *src = raw + sy * rowbytes + (gsize)sx * bpp;

        if (itype == INDEXED) {
          /* An index beyond the colour map is black.  */
          if (src[0] < cmap_entries) {
            *dst++ = cmap[3 * src[0] + 0];
            *dst++ = cmap[3 * src[0] + 1];
            *dst++ = cmap[3 * src[0] + 2];
          } else {
            *dst++ = 0;
            *dst++ = 0;
            *dst++ = 0;
          }
        } else if (itype == GRAY) {
          /* Grey, then its alpha if it has one, which is dropped.  */
          *dst++ = src[0];
          *dst++ = src[0];
          *dst++ = src[0];
        } else {
          /* BGR, then its alpha if it has one, which is dropped.  */
          *dst++ = src[2];
          *dst++ = src[1];
          *dst++ = src[0];
        }
      }
    }
    g_free(raw);
  }

  g_free(cmap);
  g_free(alphas);

  return image;
} /* read_image */
