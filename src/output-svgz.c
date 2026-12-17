/*
 * SPDX-FileCopyrightText: © 2026 AutoTrace contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* output-svgz.c: compressed SVG output (issue #352).

   A `.svgz' file is a gzip-compressed `.svg'.  Rather than duplicate the SVG
   writer, this writes the plain SVG to a temporary file with output_svg_writer
   and then gzip-deflates it into the caller's stream with zlib.  Decompressing
   the result gives exactly what the `.svg' writer would have produced. */

#include "output-svgz.h"
#include "output-svg.h"
#include "logreport.h"
#include <glib.h>
#include <zlib.h>

#define SVGZ_CHUNK 16384

int output_svgz_writer(FILE *file, gchar *name, int llx, int lly, int urx, int ury,
                       at_output_opts_type *opts, at_spline_list_array_type shape,
                       at_msg_func msg_func, gpointer msg_data, gpointer user_data)
{
  FILE *tmp;
  z_stream zs;
  int status, zret, result = -1;
  guchar inbuf[SVGZ_CHUNK], outbuf[SVGZ_CHUNK];

  tmp = tmpfile();
  if (tmp == NULL) {
    LOG("svgz: could not open a temporary file\n");
    return -1;
  }

  /* Produce the plain SVG, then rewind to read it back. */
  status =
      output_svg_writer(tmp, name, llx, lly, urx, ury, opts, shape, msg_func, msg_data, user_data);
  if (status != 0) {
    fclose(tmp);
    return status;
  }
  /* output_svg_writer() returns 0 without checking its fprintf()s, so a write
     error (a full temporary filesystem) would otherwise go unnoticed: rewind()
     clears the error indicator, and we would compress only the prefix that was
     written and report success.  Flush and check before rewinding. */
  if (fflush(tmp) != 0 || ferror(tmp)) {
    LOG("svgz: error writing the temporary SVG\n");
    fclose(tmp);
    return -1;
  }
  rewind(tmp);

  /* Deflate with a gzip wrapper: windowBits 15 + 16. */
  memset(&zs, 0, sizeof(zs));
  if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) !=
      Z_OK) {
    LOG("svgz: could not initialise zlib\n");
    fclose(tmp);
    return -1;
  }

  do {
    size_t have_in = fread(inbuf, 1, SVGZ_CHUNK, tmp);
    int flush;
    if (ferror(tmp)) {
      LOG("svgz: error reading temporary file\n");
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
  deflateEnd(&zs);
  fclose(tmp);
  return result;
}
