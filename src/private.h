/*
 * Copyright (C) 2003 Martin Weber
 * Copyright (C) 2003 Masatake YAMATO
 * SPDX-FileCopyrightText: © 2003 Masatake YAMATO
 * SPDX-FileCopyrightText: © 2017-2018 Peter Lemenkov
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef PRIVATE_H
#define PRIVATE_H

#include "autotrace.h"
#include "input.h"
#include "output.h"

struct _at_bitmap_reader {
  at_input_func func;
  gpointer data;
};

struct _at_spline_writer {
  at_output_func func;
  gpointer data;
  /* TRUE if this writer reads arc splines (AT_CIRCLETYPE/AT_ELLIPSETYPE)
     itself; otherwise the library flattens them to cubics before the
     writer runs.  Set at registration (module.c). */
  gboolean handles_arcs;
};

int at_input_init(void);
/* Set the reader that at_input_get_handler() returns for a file name whose
   suffix no reader is registered for.  */
void at_input_set_fallback_handler(at_input_func reader, gpointer user_data);
int at_output_init(void);
int at_param_init(void);
int at_module_init(void);

/* The largest width or height AutoTrace accepts for an image (issue #558).
   Two limits meet at 2^24: pixel coordinates run through the fitting code as
   32-bit floats (at_real_coord), whose 24-bit mantissa holds every integer up
   to 2^24 exactly but not beyond, so larger coordinates would make distinct
   pixels collapse; and it keeps a bitmap's byte size well inside a 64-bit
   gsize.  16777216 px is 256 times the old 65535 limit -- ample for the long
   high-resolution scans #558 is about -- so nothing real is lost.  */
#define AT_MAX_IMAGE_DIMENSION (1 << 24)

/* TRUE if an image this size can be stored and traced: each axis within
   AT_MAX_IMAGE_DIMENSION, and the width*height*planes byte count within gsize
   (which it can exceed on a 32-bit build even when each axis is in range).  */
gboolean at_bitmap_dimensions_ok(unsigned int width, unsigned int height, unsigned int planes);
#endif /* Not def: PRIVATE_H */
