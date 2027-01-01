/*
 * SPDX-FileCopyrightText: © 2026 AutoTrace contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* output-svgz.c: compressed SVG output (issue #352).

   A `.svgz' file is a gzip-compressed `.svg'.  Rather than duplicate the SVG
   writer, this runs output_svg_writer into an in-memory buffer (open_memstream)
   and then gzip-deflates it into the caller's stream with zlib.  Where
   open_memstream/fmemopen are unavailable it falls back to a temporary file.
   Decompressing the result gives exactly what the `.svg' writer would have
   produced. */

/* open_memstream() and fmemopen() are POSIX.1-2008; with -std=c17 and no
   AC_USE_SYSTEM_EXTENSIONS they are hidden unless we ask for them. */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "config.h"
#include "autotrace-private.h"

#include "output-svgz.h"
#include "output-svg.h"
#include "logreport.h"
#include <glib.h>
#include <glib/gstdio.h>
#include <zlib.h>

#define SVGZ_CHUNK 16384

#if defined(HAVE_OPEN_MEMSTREAM) && defined(HAVE_FMEMOPEN)
#define SVGZ_IN_MEMORY 1
#endif

int output_svgz_writer(FILE *file, gchar *name, int llx, int lly, int urx, int ury,
                       at_output_opts_type *opts, at_spline_list_array_type shape,
                       at_msg_func msg_func, gpointer msg_data, gpointer user_data)
{
  FILE *tmp;
  z_stream zs;
  int status, zret, result = -1, inited = 0;
  guchar inbuf[SVGZ_CHUNK], outbuf[SVGZ_CHUNK];
#ifdef SVGZ_IN_MEMORY
  char *svg = NULL;
  size_t svg_len = 0;
#else
  gchar *tmppath = NULL;
#endif

  /* Produce the plain SVG into a buffer we can read back and compress. */
#ifdef SVGZ_IN_MEMORY
  /* Keep it entirely in memory: no temporary file is created. */
  {
    FILE *mem = open_memstream(&svg, &svg_len);
    if (mem == NULL) {
      LOG("svgz: could not open an in-memory stream\n");
      return -1;
    }
    status = output_svg_writer(mem, name, llx, lly, urx, ury, opts, shape, msg_func, msg_data,
                               user_data);
    if (status == 0 && (fflush(mem) != 0 || ferror(mem))) {
      LOG("svgz: error writing the SVG\n");
      status = -1;
    }
    fclose(mem); /* flushes and sets svg/svg_len even on error */
    if (status != 0) {
      free(svg);
      return status;
    }
    /* open_memstream() grows its buffer with the C library's malloc/realloc,
       which return NULL on failure; glibc then truncates the stream WITHOUT
       setting its error indicator, and output_svg_writer() does not check its
       fprintf() results, so the fflush()/ferror() above cannot catch it (a
       full disk is caught on the temporary-file path below, where ferror()
       does fire).  A complete SVG always ends with the closing tag, so a buffer
       that does not is a truncated serialisation -- treat it as a failure
       rather than compressing a partial SVG and reporting success. */
    {
      static const char svg_tail[] = "</svg>\n";
      const size_t tail_len = sizeof(svg_tail) - 1;
      if (svg == NULL || svg_len < tail_len ||
          memcmp(svg + svg_len - tail_len, svg_tail, tail_len) != 0) {
        LOG("svgz: the SVG serialisation came out truncated (out of memory?)\n");
        free(svg);
        return -1;
      }
    }
    tmp = fmemopen(svg, svg_len, "rb");
    if (tmp == NULL) {
      LOG("svgz: could not reopen the in-memory SVG\n");
      free(svg);
      return -1;
    }
  }
#else
  /* No open_memstream(): fall back to a temporary file placed in the system
     temporary directory (g_file_open_tmp(), unlike tmpfile(), honours TMPDIR
     and works on Windows). */
  {
    GError *gerr = NULL;
    int fd = g_file_open_tmp("autotraceXXXXXX.svg", &tmppath, &gerr);
    if (fd < 0) {
      LOG("svgz: could not open a temporary file\n");
      g_clear_error(&gerr);
      return -1;
    }
    tmp = fdopen(fd, "wb+");
    if (tmp == NULL) {
      LOG("svgz: could not open a temporary file\n");
      g_close(fd, NULL);
      g_unlink(tmppath);
      g_free(tmppath);
      return -1;
    }
    status = output_svg_writer(tmp, name, llx, lly, urx, ury, opts, shape, msg_func, msg_data,
                               user_data);
    if (status == 0 && (fflush(tmp) != 0 || ferror(tmp))) {
      LOG("svgz: error writing the temporary SVG\n");
      status = -1;
    }
    if (status != 0) {
      fclose(tmp);
      g_unlink(tmppath);
      g_free(tmppath);
      return status;
    }
    rewind(tmp);
  }
#endif

  /* Deflate with a gzip wrapper: windowBits 15 + 16. */
  memset(&zs, 0, sizeof(zs));
  if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) !=
      Z_OK) {
    LOG("svgz: could not initialise zlib\n");
    goto done;
  }
  inited = 1;

  do {
    size_t have_in = fread(inbuf, 1, SVGZ_CHUNK, tmp);
    int flush;
    if (ferror(tmp)) {
      LOG("svgz: error reading the buffered SVG\n");
      goto done;
    }
    flush = feof(tmp) ? Z_FINISH : Z_NO_FLUSH;
    zs.next_in = inbuf;
    zs.avail_in = (uInt)have_in;

    /* Run deflate until it stops filling the output buffer. */
    do {
      zs.next_out = outbuf;
      zs.avail_out = SVGZ_CHUNK;
      zret = deflate(&zs, flush);
      if (zret == Z_STREAM_ERROR) {
        LOG("svgz: zlib stream error\n");
        goto done;
      }
      size_t have_out = SVGZ_CHUNK - zs.avail_out;
      if (have_out != 0 && fwrite(outbuf, 1, have_out, file) != have_out) {
        LOG("svgz: error writing compressed output\n");
        goto done;
      }
    } while (zs.avail_out == 0);

    if (flush == Z_FINISH)
      break;
  } while (1);

  if (zret == Z_STREAM_END)
    result = 0;

done:
  if (inited)
    deflateEnd(&zs);
  fclose(tmp);
#ifdef SVGZ_IN_MEMORY
  free(svg);
#else
  g_unlink(tmppath);
  g_free(tmppath);
#endif
  return result;
}
