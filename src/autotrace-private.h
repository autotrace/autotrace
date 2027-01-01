/*
 * SPDX-FileCopyrightText: © 2027 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* Private definitions of the public opaque structs (issue #574).
 *
 * The installed headers present at_fitting_opts_type, at_output_opts_type,
 * at_spline_list_type, at_spline_list_array_type (at_splines_type) and
 * at_bitmap as opaque typedefs, so their member layout is no longer part of
 * the ABI and an added field never bumps the soname.  The library itself needs
 * the layout, so it includes this header; external clients use the at_*
 * accessor functions instead.  The leaf value types (at_spline_type,
 * at_gradient, at_gradient_stop, at_color, at_real_coord and the enums) stay
 * public and layout-frozen in the installed headers, so the member-access
 * macros (AT_BITMAP_*, AT_SPLINE_LIST_*) keep working in the library's own
 * translation units, which see the full types through this header.
 *
 * This header is NOT installed.
 */

#ifndef AUTOTRACE_PRIVATE_H
#define AUTOTRACE_PRIVATE_H

#include "autotrace.h"

#ifdef __cplusplus
extern "C" {
#endif /* __cplusplus */

struct _at_spline_list_type {
  at_spline_type *data;
  unsigned length;
  gboolean clockwise;
  at_color color;
  gboolean open;
  /* A linear gradient fill, or NULL to fill with COLOR as before (#440).  */
  at_gradient *gradient;
};

struct _at_spline_list_array_type {
  at_spline_list_type *data;
  unsigned length;

  /* splines bbox */
  unsigned int height, width;

  /* the values for following members are inherited from
     at_fitting_opts_type */
  at_color *background_color;
  gboolean centerline;
  gboolean preserve_width;
  gfloat width_weight_factor;
};

/* The fitting options.  The at_doc__<field> description macros stay in the
   installed autotrace.h next to at_fitting_opts_doc(); only the member layout
   is private. */
struct _at_fitting_opts_type {
  at_color *background_color;
  unsigned charcode;
  unsigned color_count;
  gfloat corner_always_threshold;
  unsigned corner_surround;
  gfloat corner_threshold;
  gfloat error_threshold;
  unsigned filter_iterations;
  gfloat line_reversion_threshold;
  gfloat line_threshold;
  gboolean remove_adjacent_corners;
  unsigned tangent_surround;
  unsigned despeckle_level;
  gfloat despeckle_tightness;
  gfloat noise_removal;
  gfloat smoothness;
  gboolean centerline;
  gboolean centerline_clean;
  gboolean preserve_width;
  gfloat width_weight_factor;
  gboolean snap_antialiasing;
  gboolean keep_knees;
  gboolean subpixel_edges;
  gboolean restore_corners;
  gboolean gradients;
  gboolean recognize_lines;
  gboolean recognize_arcs;
  /* Appended at the end of the struct so no earlier member's offset shifts: this
     is a 0.50.0 interface addition (see AGENTS.md "Versioning and releases"), and
     the soname bumps to libautotrace.so.5 in that release commit, not here. */
  at_centerline_method centerline_method;
  gboolean adaptive_threshold;
  unsigned adaptive_threshold_window;
  gfloat adaptive_threshold_sensitivity;
  at_color *palette;
  unsigned palette_count;
  at_color_space color_space;
  gfloat simplify_tolerance;
  gboolean watershed;
  unsigned watershed_detail;
  unsigned watershed_min_area;
  gboolean deblock;
  /* 0.60.0 interface additions, appended after the 0.50.0 block above so no
     earlier member's offset shifts; the soname bumps to libautotrace.so.6 in
     that release commit, not here (see AGENTS.md "Versioning and releases"). */
  gboolean refine;
};

struct _at_output_opts_type {
  int dpi; /* DPI is used only in MIF output. */
  /* SVG output: write each stroke of a centerline trace (one traced with
     at_fitting_opts_type.centerline) as its own path element, not as a
     subpath of the path of its colour.  Filled shapes are written as
     without it, as their holes are subpaths of their path.  FALSE as set
     by at_output_opts_new().  */
  gboolean svg_separate_paths;
  /* Resize (#52): the width and/or height of the output document, each in
     UNIT, or 0 to use the traced pixel size.  If only one is set, the
     other is scaled to keep the aspect ratio.  Only the SVG writer uses
     them: it writes them as the <svg> width and height with a viewBox of
     the traced pixel bounds, so the drawing scales.  at_output_opts_new()
     sets both to 0 (no resize) and UNIT to AT_UNIT_PX.  */
  gfloat new_width;
  gfloat new_height;
  at_output_dimension_unit unit;
  /* PDF output: compress the page content stream with the /FlateDecode
     filter (zlib), making the file smaller at some CPU cost.  Other
     writers ignore it.  FALSE as set by at_output_opts_new(), so the
     default .pdf output is unchanged.  */
  gboolean compress;
  /* DXF output: write each traced contour as one R13+ SPLINE entity that
     stores the cubic Bézier control points exactly, instead of the R12
     (AC1009) POLYLINE of flattened straight segments.  Other writers
     ignore it.  FALSE as set by at_output_opts_new(), so the default .dxf
     output is unchanged.  */
  gboolean dxf_splines;
};

struct _at_bitmap {
  unsigned int height;
  unsigned int width;
  unsigned char *bitmap;
  unsigned int np;
};

#ifdef __cplusplus
}
#endif /* __cplusplus */

#endif /* not AUTOTRACE_PRIVATE_H */
