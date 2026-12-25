/*
 * Copyright (C) 2000, 2001 Martin Weber
 * SPDX-FileCopyrightText: © 2000-2001 Martin Weber
 * SPDX-FileCopyrightText: © 2000-2003 Masatake YAMATO
 * SPDX-FileCopyrightText: © 2014 Khaled Hosny
 * SPDX-FileCopyrightText: © 2017-2025 Peter Lemenkov
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef AT_TYPES_H
#define AT_TYPES_H

#include <stdint.h>
#include <glib.h>

#ifdef __cplusplus
extern "C" {
#endif /* __cplusplus */

/* Cartesian points.  Signed so that coordinate differences (b.x - a.x, used
   throughout corner detection and fitting) promote to signed arithmetic, as
   they did when the fields were gushort.  Widened from gushort to lift the
   65535 px image-size limit (issue #558); the input readers cap dimensions at
   16777216 (2^24), so a coordinate always fits and stays exact when the fitter
   converts it to a 32-bit float (at_real_coord). */
typedef struct _at_coord {
  gint x, y;
} at_coord;

typedef struct _at_real_coord {
  gfloat x, y, z;
} at_real_coord;

#ifdef __cplusplus
}
#endif /* __cplusplus */
#endif /* not AT_TYPES_H */
