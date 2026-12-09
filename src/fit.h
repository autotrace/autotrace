/*
 * SPDX-FileCopyrightText: © 2000-2001 Martin Weber
 * SPDX-FileCopyrightText: © 2000-2003 Masatake YAMATO
 * SPDX-FileCopyrightText: © 2017-2025 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* fit.h: convert the pixel representation to splines. */

#ifndef FIT_H
#define FIT_H

#include "autotrace.h"
#include "image-proc.h"
#include "pxl-outline.h"
#include "spline.h"
#include "exception.h"

/* See fit.c for descriptions of these variables, all of which can be
   set using options.  */
typedef at_fitting_opts_type fitting_opts_type;

/* Fit splines and lines to LIST.  */
extern spline_list_array_type fitted_splines(pixel_outline_list_type, fitting_opts_type *,
                                             at_distance_map *, unsigned short width,
                                             unsigned short height, const gfloat *subpixel_cov,
                                             at_exception_type *exception, at_progress_func,
                                             gpointer, at_testcancel_func, gpointer);

/* Get a new set of fitting options */
extern fitting_opts_type new_fitting_opts(void);

#endif /* not FIT_H */
