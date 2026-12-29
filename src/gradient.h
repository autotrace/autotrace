/* gradient.h: detect a linear colour gradient and trace it as one shape.

   SPDX-FileCopyrightText: © 2026 Peter Lemenkov

   SPDX-License-Identifier: LGPL-2.1-or-later */

#ifndef GRADIENT_H
#define GRADIENT_H

#include "autotrace.h"
#include "fit.h"
#include "input.h"
#include "progress.h"

/* If BITMAP as a whole is a single linear colour gradient (issue #440),
   return a spline list array holding one rectangle that covers the image,
   with its `gradient' member set; otherwise return NULL and let normal
   tracing run.  The caller owns the result and frees it with
   at_splines_free().  */
extern at_splines_type *detect_image_gradient(at_bitmap *bitmap, fitting_opts_type *fitting_opts,
                                              cancel_hook *cancel);

/* If part of BITMAP is a single linear colour gradient over a flat background
   -- a button, or a shaded logo or text on a canvas (issue #440) -- hard-
   segment BITMAP in place into that background colour plus one flat marker
   colour covering the gradient region, store the fitted linear gradient in
   *GRAD_OUT (the caller frees its `stops' and the struct) and the marker
   colour in *MARKER_OUT, and return TRUE.  Otherwise leave BITMAP unchanged
   and return FALSE.  After tracing, the caller attaches the gradient with
   attach_region_gradient() to every outline whose flat colour is the marker,
   so the region is written as one gradient-filled shape instead of a stack of
   flat bands.  This is the whole-image detector's region-level counterpart;
   it fits a colour plane to the foreground alone.  First cut: one foreground
   gradient over a flat background; other region layouts (several gradients, a
   gradient sky behind detailed foreground) fall through to normal tracing.
   Polls CANCEL during its full-image passes and returns FALSE if cancelled
   (the caller checks CANCEL to tell a cancel from "no gradient").  AVOID_BG,
   when non-NULL, is the caller's -background-color: the marker is kept distinct
   from it as well as from the detected background, since find_outline_pixels()
   drops every pixel of the caller's background colour.  */
extern gboolean detect_foreground_gradient(at_bitmap *bitmap, const at_color *avoid_bg,
                                           at_color *marker_out, at_gradient **grad_out,
                                           cancel_hook *cancel);

/* The radial counterpart of detect_foreground_gradient(): part of BITMAP is a
   single RADIAL gradient over a flat background -- a shaded sphere, a button
   highlight, a spotlight on a canvas (issues #440, #602).  Same machinery (find
   the background, fit the model to the foreground alone, validate at full
   density, hard-segment in place to one marker colour over the background), but
   with the nonlinear centre-and-clamped-ramp fit of the whole-image radial
   detector in place of the colour plane.  Stores the fitted radial gradient in
   *GRAD_OUT and the marker in *MARKER_OUT and returns TRUE, or leaves BITMAP
   unchanged and returns FALSE.  A radial foreground's colour plane is flat, so
   detect_foreground_gradient() bails before mutating and this runs next on the
   pristine bitmap; the caller attaches the gradient with
   attach_region_gradient() as for the linear case.  Polls CANCEL like the
   linear detector.  */
extern gboolean detect_foreground_radial_gradient(at_bitmap *bitmap, const at_color *avoid_bg,
                                                  at_color *marker_out, at_gradient **grad_out,
                                                  cancel_hook *cancel);

/* After tracing, fill every outline in SPLINES whose flat colour equals MARKER
   with its own copy of GRAD (issue #440 region gradients).  A region with a
   hole (a gradient ring or frame) traces as an outer outline and an
   oppositely-wound hole, both in the marker colour; each gets the gradient, and
   the SVG, PDF and EPS writers emit the outer outline and its holes as one
   compound gradient path, so the hole subtracts (as it does for a flat colour)
   whether or not -background-color drops the background.  */
extern void attach_region_gradient(at_splines_type *splines, const at_color *marker,
                                   const at_gradient *grad);

/* TRUE when gradients A and B are equal in endpoints and stops.  Two NULLs are
   equal; a NULL and a non-NULL are not.  The writers group only outlines with
   equal gradients into one compound path, since the public per-outline gradient
   field lets a caller give two regions the same fallback colour but different
   gradients.  */
extern gboolean at_gradient_equal(const at_gradient *a, const at_gradient *b);

/* TRUE when outline I of SHAPE begins a new gradient-filled compound path: it
   carries a gradient and is a closed fill (CENTERLINE is false and the outline
   is not open), and it is the first outline or differs from the one before it
   in colour, in gradient, or in being such a fill.  A region's outer contour
   and its holes share a colour and a gradient and are consecutive, so they make
   one compound path and the holes subtract (issue #440).  The writers emit a
   gradient definition for each leader and continue its path with the following
   outlines of the same colour and gradient.  */
extern gboolean at_gradient_fill_leads(const at_splines_type *shape, unsigned i,
                                       gboolean centerline);

/* Build the axial (linear, type 2) shading dictionary for GRADIENT, in the
   `<< /ShadingType 2 ... >>' syntax that PDF and PostScript share.  The PDF
   writer names it in the page's /Shading resources and paints it with `sh',
   the EPS writer passes it to `shfill'.  The endpoints are emitted in
   autotrace's internal bottom-up coordinates, which both formats use directly
   (unlike SVG, which flips y).  The caller owns the returned GString.  */
extern GString *at_gradient_shading_dict(const at_gradient *gradient);

#endif /* not GRADIENT_H */
