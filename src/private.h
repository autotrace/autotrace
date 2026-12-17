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
#endif /* Not def: PRIVATE_H */
