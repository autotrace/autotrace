/* gradient.h: detect a linear colour gradient and trace it as one shape.

   SPDX-FileCopyrightText: © 2026 Peter Lemenkov

   SPDX-License-Identifier: LGPL-2.1-or-later */

#ifndef GRADIENT_H
#define GRADIENT_H

#include "autotrace.h"
#include "fit.h"
#include "input.h"

/* If BITMAP as a whole is a single linear colour gradient (issue #440),
   return a spline list array holding one rectangle that covers the image,
   with its `gradient' member set; otherwise return NULL and let normal
   tracing run.  The caller owns the result and frees it with
   at_splines_free().  */
extern at_splines_type *detect_image_gradient(at_bitmap *bitmap, fitting_opts_type *fitting_opts);

#endif /* not GRADIENT_H */
