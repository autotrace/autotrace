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

/* Build the axial (linear, type 2) shading dictionary for GRADIENT, in the
   `<< /ShadingType 2 ... >>' syntax that PDF and PostScript share.  The PDF
   writer names it in the page's /Shading resources and paints it with `sh',
   the EPS writer passes it to `shfill'.  The endpoints are emitted in
   autotrace's internal bottom-up coordinates, which both formats use directly
   (unlike SVG, which flips y).  The caller owns the returned GString.  */
extern GString *at_gradient_shading_dict(const at_gradient *gradient);

#endif /* not GRADIENT_H */
