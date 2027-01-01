/*
 * Copyright (C) 2000, 2001, 2002 Martin Weber
 * SPDX-FileCopyrightText: © 2000-2004 Masatake YAMATO
 * SPDX-FileCopyrightText: © 2001 Per Grahn
 * SPDX-FileCopyrightText: © 2001-2003 Martin Weber
 * SPDX-FileCopyrightText: © 2017-2025 Peter Lemenkov
 * SPDX-FileCopyrightText: © 2021 Harald van Dijk
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef AUTOTRACE_H
#define AUTOTRACE_H

#include <stdio.h>

#include "types.h"
#include "color.h"

#ifdef __cplusplus
extern "C" {
#endif /* __cplusplus */

#ifndef N_
#define N_(x) x
#endif /* Not def: N_ */

/* ===================================================================== *
 * Typedefs
 * ===================================================================== */

/* Third degree is the highest we deal with.  */
enum _at_polynomial_degree {
  AT_LINEARTYPE = 1,
  AT_QUADRATICTYPE = 2,
  AT_CUBICTYPE = 3,
  AT_PARALLELELLIPSETYPE = 4,
  AT_ELLIPSETYPE = 5,
  AT_CIRCLETYPE = 6
  /* AT_CIRCLETYPE and AT_ELLIPSETYPE are not a count of control points but
     a tag: the spline is an arc, produced by -recognize-arcs, and its point
     array v[] is packed rather than holding a Bezier.  For AT_CIRCLETYPE,
     v[0] is the centre and v[1].x the radius.  For AT_ELLIPSETYPE, v[0] is
     the centre, v[1] the two semi-axes (x along the rotated axis, y across
     it) and v[2].x the rotation in radians, counter-clockwise from +x.  A
     writer that cannot express an arc never sees one: the library flattens
     it to cubic Beziers first.  AT_PARALLELELLIPSETYPE is unused. */
};

enum _at_msg_type {
  AT_MSG_NOT_SET = 0, /* is used in autotrace internally */
  AT_MSG_FATAL = 1,
  AT_MSG_WARNING,
};

/* How a -centerline trace reduces each stroke to a path.
   AT_CENTERLINE_ROSENFELD, the default, thins the pixels in place (the
   historical behaviour).  AT_CENTERLINE_CAT builds a chordal axis from a
   constrained Delaunay triangulation of the outline, which stays clean where
   several strokes meet (issue #350).  New methods are added at the end.  */
enum _at_centerline_method {
  AT_CENTERLINE_ROSENFELD = 0,
  AT_CENTERLINE_CAT,
};

/* The colour space the -color-count median cut measures colour distance in.
   AT_COLOR_SPACE_RGB, the default, keeps the historical weighted-RGB metric,
   and its output is byte-for-byte what it has always been.  AT_COLOR_SPACE_OKLAB
   chooses the reduced palette in the perceptual OKLab space (issue #580), so
   the kept colours are spaced by how different they look rather than by raw
   channel distance.  New spaces are added at the end.  */
enum _at_color_space {
  AT_COLOR_SPACE_RGB = 0,
  AT_COLOR_SPACE_OKLAB,
};

typedef struct _at_fitting_opts_type at_fitting_opts_type;
typedef struct _at_input_opts_type at_input_opts_type;
typedef struct _at_output_opts_type at_output_opts_type;
typedef struct _at_bitmap at_bitmap;
typedef enum _at_polynomial_degree at_polynomial_degree;
typedef struct _at_spline_type at_spline_type;
typedef struct _at_spline_list_type at_spline_list_type;
typedef struct _at_spline_list_array_type at_spline_list_array_type;
#define at_splines_type at_spline_list_array_type
typedef enum _at_msg_type at_msg_type;
typedef enum _at_centerline_method at_centerline_method;
typedef enum _at_color_space at_color_space;
typedef struct _at_gradient_stop at_gradient_stop;
typedef struct _at_gradient at_gradient;
typedef enum _at_gradient_type at_gradient_type;

/* A Bezier spline can be represented as four points in the real plane:
   a starting point, ending point, and two control points.  The
   curve always lies in the convex hull defined by the four points.  It
   is also convenient to save the divergence of the spline from the
   straight line defined by the endpoints.  */
struct _at_spline_type {
  at_real_coord v[4]; /* The control points.  */
  at_polynomial_degree degree;
  gfloat linearity;
};

/* The shape of an at_gradient (issue #440).  LINEAR is the original kind and
   is zero, so code that leaves TYPE unset gets a linear gradient.  */
enum _at_gradient_type { AT_GRADIENT_LINEAR = 0, AT_GRADIENT_RADIAL };

/* A colour gradient a writer may fill an outline with instead of a flat
   colour (issue #440).  STOPS[i].offset is a fraction from 0 to 1, and the
   geometry is in the same coordinate system as the spline points.

   - A LINEAR gradient runs along the line from P1 (offset 0) to P2 (offset 1).
   - A RADIAL gradient runs from its focal point P2 (offset 0) outward to the
     circle centred on P1 with radius RADIUS (offset 1).  P2 equal to P1 is the
     common centred case.  TYPE and RADIUS are unused by a linear gradient.

   Only writers that can express a gradient use it; the others fall back to
   COLOR.  */
struct _at_gradient_stop {
  gfloat offset;
  at_color color;
};

struct _at_gradient {
  at_real_coord p1, p2;
  unsigned n_stops;
  at_gradient_stop *stops;
  at_gradient_type type;
  gfloat radius;
};

/* Each outline in a character is typically represented by many
   splines.  So, here is a list structure for that:  */
struct _at_spline_list_type {
  at_spline_type *data;
  unsigned length;
  gboolean clockwise;
  at_color color;
  gboolean open;
  /* A linear gradient fill, or NULL to fill with COLOR as before (#440).  */
  at_gradient *gradient;
};

/* Each character is in general made up of many outlines. So here is one
   more list structure.  */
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

/* Fitting option.
   With using at_fitting_opts_doc macro, the description of
   each option could be get. e.g. at_fitting_opts_doc(background_color) */
struct _at_fitting_opts_type {
#define at_doc__background_color                                                                   \
  N_("background-color <hexadezimal>: the color of the background that "                           \
     "should be ignored, for example FFFFFF; "                                                     \
     "default is no background color.")
  at_color *background_color;

#define at_doc__charcode                                                                           \
  N_("charcode <unsigned>: code of character to load from GF file, "                               \
     "allowed are 0..255; default is the first character in font.")
  unsigned charcode;

#define at_doc__color_count                                                                        \
  N_("color-count <unsigned>: number of colors a color bitmap is reduced to, "                     \
     "it does not work on grayscale, allowed are 1..256; "                                         \
     "default is 0, that means not color reduction is done.")
  unsigned color_count;

#define at_doc__corner_always_threshold                                                            \
  N_("corner-always-threshold <angle-in-degrees>: if the angle at a pixel is "                     \
     "less than this, it is considered a corner, even if it is within "                            \
     "`corner-surround' pixels of another corner; default is 60. ")
  gfloat corner_always_threshold;

#define at_doc__corner_surround                                                                    \
  N_("corner-surround <unsigned>: number of pixels on either side of a "                           \
     "point to consider when determining if that point is a corner; "                              \
     "default is 4. ")
  unsigned corner_surround;

#define at_doc__corner_threshold                                                                   \
  N_("corner-threshold <angle-in-degrees>: if a pixel, its predecessor(s), "                       \
     "and its successor(s) meet at an angle smaller than this, it's a "                            \
     "corner; default is 100. ")
  gfloat corner_threshold;

#define at_doc__error_threshold                                                                    \
  N_("error-threshold <real>: subdivide fitted curves that are off by "                            \
     "more pixels than this; default is 2.0. ")
  gfloat error_threshold;

#define at_doc__filter_iterations                                                                  \
  N_("filter-iterations <unsigned>: smooth the curve this many times "                             \
     "before fitting; default is 4.")
  unsigned filter_iterations;

#define at_doc__line_reversion_threshold                                                           \
  N_("line-reversion-threshold <real>: if a spline is closer to a straight "                       \
     "line than this, weighted by the square of the curve length, keep it a "                      \
     "straight line even if it is a list with curves; default is .01. ")
  gfloat line_reversion_threshold;

#define at_doc__line_threshold                                                                     \
  N_("line-threshold <real>: if the spline is not more than this far away "                        \
     "from the straight line defined by its endpoints,"                                            \
     "then output a straight line; default is 1. ")
  gfloat line_threshold;

#define at_doc__remove_adjacent_corners                                                            \
  N_("remove-adjacent-corners: remove corners that are adjacent; "                                 \
     "default doesn't remove.")
  gboolean remove_adjacent_corners;

#define at_doc__tangent_surround                                                                   \
  N_("tangent-surround <unsigned>: number of points on either side of a "                          \
     "point to consider when computing the tangent at that point; "                                \
     " default is 3.")
  unsigned tangent_surround;

#define at_doc__despeckle_level N_("despeckle-level <unsigned>: 0..20; default is no despeckling. ")
  unsigned despeckle_level;

#define at_doc__despeckle_tightness N_("despeckle-tightness <real>: 0.0..8.0; default is 2.0. ")
  gfloat despeckle_tightness;

#define at_doc__noise_removal N_("noise-removal <real>: 1.0..0.0; default is 0.99. ")
  gfloat noise_removal;

#define at_doc__smoothness                                                                         \
  N_("smoothness <real>: edge-preserving smoothing radius for photographs, in "                    \
     "pixels; 0 (the default) is off.  Applied before colour reduction. ")
  gfloat smoothness;

#define at_doc__centerline                                                                         \
  N_("centerline: trace a character's centerline, rather than its outline. ")
  gboolean centerline;

#define at_doc__centerline_clean                                                                   \
  N_("centerline-clean: for a centerline trace, snap anti-aliased edge pixels "                    \
     "to the nearer flat colour first (as snap-antialiasing does), so an "                         \
     "anti-aliased or multi-colour image gives one centreline per stroke "                         \
     "instead of an extra line along every colour band; default doesn't.  "                        \
     "Only affects centerline.")
  gboolean centerline_clean;

#define at_doc__preserve_width                                                                     \
  N_("preserve-width: whether to preserve linewith with centerline fitting; "                      \
     "default doesn't preserve.")
  gboolean preserve_width;

#define at_doc__width_weight_factor                                                                \
  N_("width-weight-factor <real>: weight factor for fitting the linewidth.")
  gfloat width_weight_factor;

#define at_doc__snap_antialiasing                                                                  \
  N_("snap-antialiasing: give anti-aliased edge pixels the nearer of the "                         \
     "flat colours on either side before tracing; default doesn't.")
  gboolean snap_antialiasing;

#define at_doc__keep_knees                                                                         \
  N_("keep-knees: don't remove the one-pixel steps (knees) of each outline "                       \
     "before fitting; default removes them.")
  gboolean keep_knees;

#define at_doc__subpixel_edges                                                                     \
  N_("subpixel-edges: place each outline edge at the sub-pixel position read "                     \
     "from the anti-aliased pixels across it, rather than at a whole-pixel "                       \
     "boundary; default doesn't.  Best combined with snap-antialiasing.")
  gboolean subpixel_edges;

#define at_doc__restore_corners                                                                    \
  N_("restore-corners: put back a sharp corner that anti-aliasing or blur has "                    \
     "rounded, by fitting a line to the edge on either side of the bend and "                      \
     "moving the corner to their intersection; a smooth curve is left alone.  "                    \
     "default doesn't.  Best combined with subpixel-edges.")
  gboolean restore_corners;

#define at_doc__gradients                                                                          \
  N_("gradients: when the whole image, or a region of it over a flat "                             \
     "background, is a single linear colour gradient, write it as one shape "                      \
     "with a gradient fill (SVG, PDF, EPS) rather than a stack of flat colour "                    \
     "bands; other output formats fall back to a flat colour.  default "                           \
     "doesn't.")
  gboolean gradients;

#define at_doc__recognize_lines                                                                    \
  N_("recognize-lines: straighten an edge that is nearly straight into an "                        \
     "exact line, and square up a line that runs within 2.5 degrees of "                           \
     "horizontal or vertical onto that axis, for cleaner technical drawings, "                     \
     "logos and CNC/laser art; default doesn't.")
  gboolean recognize_lines;

#define at_doc__recognize_arcs                                                                     \
  N_("recognize-arcs: replace a closed outline that is really a circle or an "                     \
     "ellipse with a single exact arc, for cleaner technical drawings, logos "                     \
     "and CNC/laser art; default doesn't.")
  gboolean recognize_arcs;

/* Appended at the end of the struct so no earlier member's offset shifts: this
   is a 0.50.0 interface addition (see AGENTS.md "Versioning and releases"), and
   the soname bumps to libautotrace.so.5 in that release commit, not here. */
#define at_doc__centerline_method                                                                  \
  N_("centerline-method <rosenfeld|cat>: how a -centerline trace reduces each "                    \
     "stroke to a path: `rosenfeld' (the default) thins the pixels in place; "                     \
     "`cat' builds a chordal axis from a triangulation of the outline, which "                     \
     "stays clean where several strokes meet.  `cat' wants a clean outline: on "                   \
     "anti-aliased art combine it with -centerline-clean, or its fringe can add "                  \
     "stray branches.  Only affects centerline.")
  at_centerline_method centerline_method;

#define at_doc__adaptive_threshold                                                                 \
  N_("adaptive-threshold: binarise the image to black and white with a local "                     \
     "(Bradley-Roth) threshold before tracing, so scanned or unevenly-lit "                        \
     "line art traces cleanly where a single global cutoff would drop faint "                      \
     "strokes or flood shadows; default doesn't.")
  gboolean adaptive_threshold;

#define at_doc__adaptive_threshold_window                                                          \
  N_("adaptive-threshold-window <unsigned>: side length in pixels of the "                         \
     "block whose mean each pixel is compared against for -adaptive-threshold; "                   \
     "default 0 auto-derives about 1/8 of the shorter image dimension.")
  unsigned adaptive_threshold_window;

#define at_doc__adaptive_threshold_sensitivity                                                     \
  N_("adaptive-threshold-sensitivity <real>: for -adaptive-threshold, how far "                    \
     "below the local mean (as a percentage) a pixel must be to count as "                         \
     "foreground; 0..100, default 15.")
  gfloat adaptive_threshold_sensitivity;

#define at_doc__palette                                                                            \
  N_("palette <hex,...>: snap every pixel to the nearest colour of this fixed "                    \
     "palette (nearest in the perceptual OKLab space) before tracing, for "                        \
     "brand colours or a limited ink set; the value is a comma-separated list "                    \
     "of RRGGBB hex colours.  -palette-file reads the same list from a file.  "                    \
     "Default: no palette.")
  at_color *palette;
  unsigned palette_count;

#define at_doc__color_space                                                                        \
  N_("color-space <rgb|oklab>: the colour space the -color-count quantisation "                    \
     "measures colour distance in when it reduces the image to that many "                         \
     "colours.  oklab groups colours by how different they look (the "                             \
     "perceptual OKLab space); rgb uses raw channel distance.  Has no effect "                     \
     "without -color-count.  Default: rgb.")
  at_color_space color_space;

#define at_doc__simplify_tolerance                                                                 \
  N_("simplify <real>: after fitting, re-fit each smooth run of curves with "                      \
     "the fewest cubic Beziers that stay within this many pixels of the "                          \
     "fitted path, cutting node count and file size with no visible change.  "                     \
     "Corners are kept; 0 (the default) turns the pass off.")
  gfloat simplify_tolerance;

#define at_doc__watershed                                                                          \
  N_("watershed: form colour regions with an edge-aware hierarchical "                             \
     "watershed instead of median-cut colour quantisation.  Regions follow "                       \
     "object boundaries rather than flat colour bins, which suits photographs "                    \
     "and complex art; -watershed-detail sets how many regions and "                               \
     "-watershed-min-area removes specks.  Replaces -color-count.  Default: "                      \
     "off.")
  gboolean watershed;

#define at_doc__watershed_detail                                                                   \
  N_("watershed-detail <unsigned>: how finely -watershed cuts the region "                         \
     "hierarchy.  The target region count is 2^(detail/25.5), so every 25 or "                     \
     "so roughly doubles it and 0 collapses the image to one region.  Has no "                     \
     "effect without -watershed.  Default: 128.")
  unsigned watershed_detail;

#define at_doc__watershed_min_area                                                                 \
  N_("watershed-min-area <unsigned>: with -watershed, absorb any region "                          \
     "smaller than this many pixels into its most colour-similar neighbour, "                      \
     "to remove specks.  0 or 1 keeps every region.  Default: 16.")
  unsigned watershed_min_area;

#define at_doc__deblock                                                                            \
  N_("deblock: smooth away the 8x8 block-edge artefacts of a JPEG (or a copy "                     \
     "of one) before tracing, so a slowly shaded area does not trace as a "                        \
     "staircase along the block grid.  The grid's phase is found from the "                        \
     "image, so a cropped JPEG, whose blocks no longer start at the corner, "                      \
     "works too; large steps, which are real edges, are kept, and an image "                       \
     "with no block grid is left unchanged.  Default: off.")
  gboolean deblock;

  /* 0.60.0 interface additions, appended after the 0.50.0 block above so no
     earlier member's offset shifts; the soname bumps to libautotrace.so.6 in
     that release commit, not here (see AGENTS.md "Versioning and releases"). */
#define at_doc__refine                                                                             \
  N_("refine: after fitting, adjust the Bezier control points so the rendered "                    \
     "outline matches the input image more closely, at the same node count "                       \
     "(no splits or merges).  Helps most on anti-aliased art; needs a build "                      \
     "with cairo, and never makes a trace worse.  Default: off.")
  gboolean refine;
};

struct _at_input_opts_type {
  at_color *background_color;
  unsigned charcode; /* Character code used only in GF input. */
};

/* The unit a resize dimension (at_output_opts_type.new_width and
   .new_height) is given in: a CSS/SVG length unit.  AT_UNIT_PX is the SVG
   user unit, the same coordinates as the viewBox.  New units are added at
   the end.  */
typedef enum {
  AT_UNIT_PX,
  AT_UNIT_PT,
  AT_UNIT_PC,
  AT_UNIT_MM,
  AT_UNIT_CM,
  AT_UNIT_IN,
  AT_UNIT_PERCENT,
} at_output_dimension_unit;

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

typedef void (*at_msg_func)(const gchar *msg, at_msg_type msg_type, gpointer client_data);

/* The GError domain of libautotrace, and its codes.  The functions that
   take a GError ** report failures through it (issue #345); the others,
   such as at_bitmap_read, through their at_msg_func as AT_MSG_FATAL.  New
   codes are added at the end.  */
#define AT_ERROR at_error_quark()
GQuark at_error_quark(void);
typedef enum {
  /* at_color_parse: the string isn't a colour.  */
  AT_ERROR_WRONG_COLOR_STRING,
  /* Any other failure; the message says what went wrong.  */
  AT_ERROR_FAILED,
  /* The client's test_cancel returned TRUE.  */
  AT_ERROR_CANCELLED,
  /* The file can't be opened: it doesn't exist, or isn't readable.  A
     read that fails after the file was opened, such as one that ends
     early, is AT_ERROR_FORMAT.  */
  AT_ERROR_OPEN,
  /* The file isn't valid for its format: a damaged or truncated file, or
     one of another format.  */
  AT_ERROR_FORMAT,
  /* The file is valid, but uses a variant or a size the reader doesn't
     handle.  */
  AT_ERROR_UNSUPPORTED,
} AtError;

/*
 * Autotrace initializer
 */
#define AUTOTRACE_INIT
void autotrace_init(void);

/*
 * IO Handler typedefs
 */

typedef struct _at_bitmap_reader at_bitmap_reader;
struct _at_bitmap_reader;

typedef struct _at_spline_writer at_spline_writer;
struct _at_spline_writer;

/*
 * Progress handler typedefs
 * 0.0 <= percentage <= 1.0
 */
typedef void (*at_progress_func)(gfloat percentage, gpointer client_data);

/*
 * Test cancel
 * Return TRUE if auto-tracing should be stopped.
 */
typedef gboolean (*at_testcancel_func)(gpointer client_data);

/* ===================================================================== *
 * Functions
 * ===================================================================== */

/* --------------------------------------------------------------------- *
 * Fitting option related
 *
 * TODO: internal data access, copy
 * --------------------------------------------------------------------- */
at_fitting_opts_type *at_fitting_opts_new(void);
at_fitting_opts_type *at_fitting_opts_copy(at_fitting_opts_type *original);
void at_fitting_opts_free(at_fitting_opts_type *opts);

/* Per-option accessors for at_fitting_opts_type (#574): a getter and a setter
   for every tunable, so a plain-C client can set and read an option without
   depending on the struct's member layout, the way #566 did for at_bitmap and
   the trace result.  A setter stores the value exactly as assigning the member
   would, without validating or clamping it (the CLI and the trace do that), so
   these are a drop-in for member access.  A NULL opts warns through g_critical
   and is a no-op (setters) or returns 0, FALSE or the default enum (getters).

   background_color and palette own heap memory: set_background_color
   deep-copies the colour and clears it when given NULL, and set_palette copies
   the array and clears it when given NULL or a zero count.  The getters return
   a pointer owned by opts; get_palette reports the entry count through *count
   (pass NULL to ignore it).  There is no separate palette_count setter, as the
   array and its count must change together.  */
const at_color *at_fitting_opts_get_background_color(const at_fitting_opts_type *opts);
void at_fitting_opts_set_background_color(at_fitting_opts_type *opts, const at_color *color);
const at_color *at_fitting_opts_get_palette(const at_fitting_opts_type *opts, unsigned int *count);
void at_fitting_opts_set_palette(at_fitting_opts_type *opts, const at_color *colors,
                                 unsigned int count);
unsigned int at_fitting_opts_get_charcode(const at_fitting_opts_type *opts);
void at_fitting_opts_set_charcode(at_fitting_opts_type *opts, unsigned int charcode);
unsigned int at_fitting_opts_get_color_count(const at_fitting_opts_type *opts);
void at_fitting_opts_set_color_count(at_fitting_opts_type *opts, unsigned int color_count);
unsigned int at_fitting_opts_get_corner_surround(const at_fitting_opts_type *opts);
void at_fitting_opts_set_corner_surround(at_fitting_opts_type *opts, unsigned int corner_surround);
unsigned int at_fitting_opts_get_filter_iterations(const at_fitting_opts_type *opts);
void at_fitting_opts_set_filter_iterations(at_fitting_opts_type *opts,
                                           unsigned int filter_iterations);
unsigned int at_fitting_opts_get_tangent_surround(const at_fitting_opts_type *opts);
void at_fitting_opts_set_tangent_surround(at_fitting_opts_type *opts,
                                          unsigned int tangent_surround);
unsigned int at_fitting_opts_get_despeckle_level(const at_fitting_opts_type *opts);
void at_fitting_opts_set_despeckle_level(at_fitting_opts_type *opts, unsigned int despeckle_level);
unsigned int at_fitting_opts_get_adaptive_threshold_window(const at_fitting_opts_type *opts);
void at_fitting_opts_set_adaptive_threshold_window(at_fitting_opts_type *opts,
                                                   unsigned int adaptive_threshold_window);
unsigned int at_fitting_opts_get_watershed_detail(const at_fitting_opts_type *opts);
void at_fitting_opts_set_watershed_detail(at_fitting_opts_type *opts,
                                          unsigned int watershed_detail);
unsigned int at_fitting_opts_get_watershed_min_area(const at_fitting_opts_type *opts);
void at_fitting_opts_set_watershed_min_area(at_fitting_opts_type *opts,
                                            unsigned int watershed_min_area);
gfloat at_fitting_opts_get_corner_always_threshold(const at_fitting_opts_type *opts);
void at_fitting_opts_set_corner_always_threshold(at_fitting_opts_type *opts,
                                                 gfloat corner_always_threshold);
gfloat at_fitting_opts_get_corner_threshold(const at_fitting_opts_type *opts);
void at_fitting_opts_set_corner_threshold(at_fitting_opts_type *opts, gfloat corner_threshold);
gfloat at_fitting_opts_get_error_threshold(const at_fitting_opts_type *opts);
void at_fitting_opts_set_error_threshold(at_fitting_opts_type *opts, gfloat error_threshold);
gfloat at_fitting_opts_get_line_reversion_threshold(const at_fitting_opts_type *opts);
void at_fitting_opts_set_line_reversion_threshold(at_fitting_opts_type *opts,
                                                  gfloat line_reversion_threshold);
gfloat at_fitting_opts_get_line_threshold(const at_fitting_opts_type *opts);
void at_fitting_opts_set_line_threshold(at_fitting_opts_type *opts, gfloat line_threshold);
gfloat at_fitting_opts_get_despeckle_tightness(const at_fitting_opts_type *opts);
void at_fitting_opts_set_despeckle_tightness(at_fitting_opts_type *opts,
                                             gfloat despeckle_tightness);
gfloat at_fitting_opts_get_noise_removal(const at_fitting_opts_type *opts);
void at_fitting_opts_set_noise_removal(at_fitting_opts_type *opts, gfloat noise_removal);
gfloat at_fitting_opts_get_smoothness(const at_fitting_opts_type *opts);
void at_fitting_opts_set_smoothness(at_fitting_opts_type *opts, gfloat smoothness);
gfloat at_fitting_opts_get_width_weight_factor(const at_fitting_opts_type *opts);
void at_fitting_opts_set_width_weight_factor(at_fitting_opts_type *opts,
                                             gfloat width_weight_factor);
gfloat at_fitting_opts_get_adaptive_threshold_sensitivity(const at_fitting_opts_type *opts);
void at_fitting_opts_set_adaptive_threshold_sensitivity(at_fitting_opts_type *opts,
                                                        gfloat adaptive_threshold_sensitivity);
gfloat at_fitting_opts_get_simplify_tolerance(const at_fitting_opts_type *opts);
void at_fitting_opts_set_simplify_tolerance(at_fitting_opts_type *opts, gfloat simplify_tolerance);
gboolean at_fitting_opts_get_remove_adjacent_corners(const at_fitting_opts_type *opts);
void at_fitting_opts_set_remove_adjacent_corners(at_fitting_opts_type *opts,
                                                 gboolean remove_adjacent_corners);
gboolean at_fitting_opts_get_centerline(const at_fitting_opts_type *opts);
void at_fitting_opts_set_centerline(at_fitting_opts_type *opts, gboolean centerline);
gboolean at_fitting_opts_get_centerline_clean(const at_fitting_opts_type *opts);
void at_fitting_opts_set_centerline_clean(at_fitting_opts_type *opts, gboolean centerline_clean);
gboolean at_fitting_opts_get_preserve_width(const at_fitting_opts_type *opts);
void at_fitting_opts_set_preserve_width(at_fitting_opts_type *opts, gboolean preserve_width);
gboolean at_fitting_opts_get_snap_antialiasing(const at_fitting_opts_type *opts);
void at_fitting_opts_set_snap_antialiasing(at_fitting_opts_type *opts, gboolean snap_antialiasing);
gboolean at_fitting_opts_get_keep_knees(const at_fitting_opts_type *opts);
void at_fitting_opts_set_keep_knees(at_fitting_opts_type *opts, gboolean keep_knees);
gboolean at_fitting_opts_get_subpixel_edges(const at_fitting_opts_type *opts);
void at_fitting_opts_set_subpixel_edges(at_fitting_opts_type *opts, gboolean subpixel_edges);
gboolean at_fitting_opts_get_restore_corners(const at_fitting_opts_type *opts);
void at_fitting_opts_set_restore_corners(at_fitting_opts_type *opts, gboolean restore_corners);
gboolean at_fitting_opts_get_gradients(const at_fitting_opts_type *opts);
void at_fitting_opts_set_gradients(at_fitting_opts_type *opts, gboolean gradients);
gboolean at_fitting_opts_get_recognize_lines(const at_fitting_opts_type *opts);
void at_fitting_opts_set_recognize_lines(at_fitting_opts_type *opts, gboolean recognize_lines);
gboolean at_fitting_opts_get_recognize_arcs(const at_fitting_opts_type *opts);
void at_fitting_opts_set_recognize_arcs(at_fitting_opts_type *opts, gboolean recognize_arcs);
gboolean at_fitting_opts_get_adaptive_threshold(const at_fitting_opts_type *opts);
void at_fitting_opts_set_adaptive_threshold(at_fitting_opts_type *opts,
                                            gboolean adaptive_threshold);
gboolean at_fitting_opts_get_watershed(const at_fitting_opts_type *opts);
void at_fitting_opts_set_watershed(at_fitting_opts_type *opts, gboolean watershed);
gboolean at_fitting_opts_get_deblock(const at_fitting_opts_type *opts);
void at_fitting_opts_set_deblock(at_fitting_opts_type *opts, gboolean deblock);
at_centerline_method at_fitting_opts_get_centerline_method(const at_fitting_opts_type *opts);
void at_fitting_opts_set_centerline_method(at_fitting_opts_type *opts,
                                           at_centerline_method centerline_method);
at_color_space at_fitting_opts_get_color_space(const at_fitting_opts_type *opts);
void at_fitting_opts_set_color_space(at_fitting_opts_type *opts, at_color_space color_space);
gboolean at_fitting_opts_get_refine(const at_fitting_opts_type *opts);
void at_fitting_opts_set_refine(at_fitting_opts_type *opts, gboolean refine);

/* Presets: typical sets of fitting options, by name.

   at_fitting_opts_new_preset returns new options with the values of the
   preset NAME (compared without regard to ASCII case), or NULL if there is
   no such preset.  The options a preset doesn't set keep the defaults of
   at_fitting_opts_new, and any option can be changed afterwards.  Free the
   result with at_fitting_opts_free.

   at_fitting_opts_preset_names returns the names of all presets, ending
   with NULL.  The array belongs to the library: don't modify or free it.

   at_fitting_opts_preset_description returns a translated one-line
   description of the preset NAME, or NULL if there is no such preset.
   Don't free it. */
at_fitting_opts_type *at_fitting_opts_new_preset(const gchar *name);
const gchar *const *at_fitting_opts_preset_names(void);
const gchar *at_fitting_opts_preset_description(const gchar *name);

/* Gettextize */
#define at_fitting_opts_doc(opt) at_fitting_opts_doc_func(at_doc__##opt)
/* Don't use next function directly from clients */
const char *at_fitting_opts_doc_func(char *string);

/* --------------------------------------------------------------------- *
 * Input option related
 *
 * TODO: internal data access
 * --------------------------------------------------------------------- */
at_input_opts_type *at_input_opts_new(void);
at_input_opts_type *at_input_opts_copy(at_input_opts_type *original);
void at_input_opts_free(at_input_opts_type *opts);

/* Per-option accessors for at_input_opts_type (#574), matching the
   at_fitting_opts_type and at_output_opts_type accessors, so a client can read
   and write an input option without depending on the struct's member layout
   (which lets it change later, #574).  A NULL opts warns through g_critical and
   is a no-op (setters) or returns NULL/0 (getters).  set_background_color
   deep-copies the colour and clears it when given NULL; the getter returns a
   pointer owned by opts. */
const at_color *at_input_opts_get_background_color(const at_input_opts_type *opts);
void at_input_opts_set_background_color(at_input_opts_type *opts, const at_color *color);
unsigned int at_input_opts_get_charcode(const at_input_opts_type *opts);
void at_input_opts_set_charcode(at_input_opts_type *opts, unsigned int charcode);

/* --------------------------------------------------------------------- *
 * Output option related
 *
 * TODO: internal data access
 * --------------------------------------------------------------------- */
at_output_opts_type *at_output_opts_new(void);
at_output_opts_type *at_output_opts_copy(at_output_opts_type *original);
void at_output_opts_free(at_output_opts_type *opts);

/* Per-option accessors for at_output_opts_type (#574): a getter and a setter
   for every option, matching the at_fitting_opts_type accessors above, so a
   client can read and write an output option without depending on the struct's
   member layout (which lets it change later, #574).  Every option is a scalar,
   so a setter just stores the value and a getter returns it; neither validates
   or clamps (the CLI and the writers do that).  A NULL opts warns through
   g_critical and is a no-op (setters) or returns 0, FALSE or AT_UNIT_PX
   (getters).  */
int at_output_opts_get_dpi(const at_output_opts_type *opts);
void at_output_opts_set_dpi(at_output_opts_type *opts, int dpi);
gboolean at_output_opts_get_svg_separate_paths(const at_output_opts_type *opts);
void at_output_opts_set_svg_separate_paths(at_output_opts_type *opts, gboolean svg_separate_paths);
gfloat at_output_opts_get_new_width(const at_output_opts_type *opts);
void at_output_opts_set_new_width(at_output_opts_type *opts, gfloat new_width);
gfloat at_output_opts_get_new_height(const at_output_opts_type *opts);
void at_output_opts_set_new_height(at_output_opts_type *opts, gfloat new_height);
at_output_dimension_unit at_output_opts_get_unit(const at_output_opts_type *opts);
void at_output_opts_set_unit(at_output_opts_type *opts, at_output_dimension_unit unit);
gboolean at_output_opts_get_compress(const at_output_opts_type *opts);
void at_output_opts_set_compress(at_output_opts_type *opts, gboolean compress);
gboolean at_output_opts_get_dxf_splines(const at_output_opts_type *opts);
void at_output_opts_set_dxf_splines(at_output_opts_type *opts, gboolean dxf_splines);

/* --------------------------------------------------------------------- *
 * Bitmap related
 *
 * TODO: internal data access
 * --------------------------------------------------------------------- */

/* There is two way to build at_bitmap.
   1. Using input reader
      Use at_bitmap_read.
      at_input_get_handler_by_suffix or
      at_input_get_handler will help you to get at_bitmap_reader.
   2. Allocating a bitmap and rendering an image on it by yourself
      Use at_bitmap_new.

   In both case, you have to call at_bitmap_free when at_bitmap *
   data are no longer needed.  at_bitmap_free(NULL) does nothing.

   at_bitmap_read returns NULL when the reader reports an AT_MSG_FATAL
   error, which MSG_FUNC receives: the file can't be read, or isn't valid.
   That includes a file whose pixels were read but whose end is damaged.
   Older versions returned an empty or partial bitmap instead.  A bitmap
   of 0x0 pixels without an error is a valid result, for example a blank
   glyph of a GF font.

   The reader doesn't get MSG_FUNC and MSG_DATA themselves, but a callback
   of at_bitmap_read's that passes every message on to MSG_FUNC; a reader
   of the client's own (at_input_add_handler) mustn't keep them after it
   returns. */
at_bitmap *at_bitmap_read(at_bitmap_reader *reader, gchar *filename, at_input_opts_type *opts,
                          at_msg_func msg_func, gpointer msg_data);
/* WIDTH and HEIGHT must not exceed 16777216 (2^24): pixel coordinates are
   stored as signed int (at_coord) and must stay exact as 32-bit floats in the
   fitter.  A larger bitmap is rejected (at_bitmap_init returns an empty one and
   at_bitmap_new NULL).  */
at_bitmap *at_bitmap_new(unsigned int width, unsigned int height, unsigned int planes);
at_bitmap *at_bitmap_copy(const at_bitmap *src);

/* Build a bitmap from a caller-owned pixel buffer: WIDTH x HEIGHT pixels,
   PLANES bytes per pixel (1 = grey or 3 = RGB -- the plane counts the tracer
   accepts; quantize() and despeckle() reject any other), stored row-major with
   no padding, so DATA is WIDTH*HEIGHT*PLANES bytes long.  DATA is copied, so
   the caller keeps ownership of it; free the result with at_bitmap_free.
   Returns NULL if DATA is NULL, PLANES is not 1 or 3, or WIDTH*HEIGHT is 0.
   This saves a client filling the at_bitmap members by hand, so its code need
   not depend on the struct layout (issue #566). */
at_bitmap *at_bitmap_new_from_data(unsigned int width, unsigned int height, unsigned int planes,
                                   const unsigned char *data);

/* We have to export functions that supports internal datum
   access. Such functions might be useful for
   at_bitmap_new user. */
unsigned int at_bitmap_get_width(const at_bitmap *bitmap);
unsigned int at_bitmap_get_height(const at_bitmap *bitmap);
unsigned short at_bitmap_get_planes(const at_bitmap *bitmap);
void at_bitmap_get_color(const at_bitmap *bitmap, unsigned int row, unsigned int col,
                         at_color *color);
gboolean at_bitmap_equal_color(const at_bitmap *bitmap, unsigned int row, unsigned int col,
                               at_color *color);

/* The raw pixel buffer: width*height*planes bytes, row-major, one byte per
   channel, the same format at_bitmap_new_from_data() takes (NULL if BITMAP is
   NULL).  This is a documented data format rather than part of the struct
   layout (issue #574), so reading or filling pixels through it stays a
   pointer away even once the struct is opaque, with no copy.  The buffer is
   owned by BITMAP and valid until at_bitmap_free(). */
unsigned char *at_bitmap_get_bits(at_bitmap *bitmap);

void at_bitmap_free(at_bitmap *bitmap);

/* --------------------------------------------------------------------- *
 * Spline related
 *
 * Layout-independent access to a trace result is further down, under
 * "Reading a trace result without the struct layout" (issue #566).
 * --------------------------------------------------------------------- */
/* at_splines_new

   args:

   BITMAP is modified in at_splines_new according to opts. Therefore
   if you need the original bitmap image, you have to make a backup of
   BITMAP with using at_bitmap_copy.

   MSG_FUNC and MSG_DATA are used to notify a client errors and
   warning from autotrace. NULL is valid value for MSG_FUNC if
   the client is not interested in the notifications. */
at_splines_type *at_splines_new(at_bitmap *bitmap, at_fitting_opts_type *opts, at_msg_func msg_func,
                                gpointer msg_data);

/* at_splines_new_full

   args:

   NOTIFY_PROGRESS is called repeatedly inside at_splines_new_full
   to notify the progress of the execution. This might be useful for
   interactive applications. NOTIFY_PROGRESS is called following
   format:

   NOTIFY_PROGRESS (percentage, progress_data);

   test_cancel is called repeatedly inside at_splines_new_full
   to test whether the execution is canceled or not.
   If test_cancel returns TRUE, execution of at_splines_new_full
   is stopped as soon as possible and returns NULL. If test_cancel
   returns FALSE, nothing happens. test_cancel  is called following
   format:

   TEST_CANCEL (testcancel_data);

   NULL is valid value for notify_progress and/or test_cancel if
   you don't need to know the progress of the execution and/or
   cancel the execution */
at_splines_type *at_splines_new_full(at_bitmap *bitmap, at_fitting_opts_type *opts,
                                     at_msg_func msg_func, gpointer msg_data,
                                     at_progress_func notify_progress, gpointer progress_data,
                                     at_testcancel_func test_cancel, gpointer testcancel_data);

void at_splines_write(at_spline_writer *writer, FILE *writeto, gchar *file_name,
                      at_output_opts_type *opts, at_splines_type *splines, at_msg_func msg_func,
                      gpointer msg_data);

/* --- Reading a trace result without the struct layout (issue #566) ---------
 *
 * These accessors let a client walk a trace result (an at_splines_type, the
 * return of at_splines_new / at_splines_trace) without reading at_spline_*
 * struct members or the AT_SPLINE_* macros in output.h, so its code does not
 * depend on the layout of those public structs.  A result holds OUTLINEs
 * (filled regions, or open strokes for a centreline trace); each outline holds
 * SPLINEs; each spline holds four control points, index 0..3.  OUTLINE and
 * SPLINE arguments count from 0.  An out-of-range index yields 0, FALSE or a
 * zeroed value rather than an error; a NULL SPLINES is a programmer error (it
 * warns through g_critical and returns the same empty value).
 * --------------------------------------------------------------------- */

/* The bounding box of the whole result, in pixels (the traced bitmap's size).
   WIDTH and/or HEIGHT may be NULL when that dimension isn't wanted. */
void at_splines_get_size(const at_splines_type *splines, unsigned int *width, unsigned int *height);

/* TRUE for a centreline trace (-centerline / -centerline-method), whose
   outlines are open strokes rather than filled regions. */
gboolean at_splines_is_centerline(const at_splines_type *splines);

/* The number of outlines in the result. */
unsigned at_splines_output_count(const at_splines_type *splines);

/* TRUE for a trace that keeps stroke width (-preserve-width), and the
   width-weight factor that went with it, both inherited from the fitting
   options (see at_fitting_opts_get_preserve_width / _width_weight_factor).
   FALSE / 0 if SPLINES is NULL. */
gboolean at_splines_is_preserve_width(const at_splines_type *splines);
gfloat at_splines_width_weight_factor(const at_splines_type *splines);

/* The background colour that was ignored while tracing (-background-color): a
   borrowed read-only pointer owned by SPLINES and valid until at_splines_free,
   or NULL if none was set (or SPLINES is NULL).  Must not be modified or
   freed. */
const at_color *at_splines_background_color(const at_splines_type *splines);

/* The fill colour of outline OUTLINE (a zeroed colour if OUTLINE is out of
   range). */
at_color at_splines_output_color(const at_splines_type *splines, unsigned outline);

/* Whether outline OUTLINE is an open path (a stroke, not a closed region) and
   whether its points wind clockwise. */
gboolean at_splines_output_is_open(const at_splines_type *splines, unsigned outline);
gboolean at_splines_output_is_clockwise(const at_splines_type *splines, unsigned outline);

/* The number of splines in outline OUTLINE (0 if OUTLINE is out of range). */
unsigned at_splines_spline_count(const at_splines_type *splines, unsigned outline);

/* The degree of spline SPLINE in outline OUTLINE.  AT_LINEARTYPE / QUADRATIC /
   CUBIC are Bezier splines using that many of the control points; AT_CIRCLETYPE
   and AT_ELLIPSETYPE are arc tags whose points are packed, not Bezier controls
   (see the at_polynomial_degree comment).  0 if OUTLINE or SPLINE is out of
   range. */
at_polynomial_degree at_splines_spline_degree(const at_splines_type *splines, unsigned outline,
                                              unsigned spline);

/* Control point POINT (0..3) of spline SPLINE in outline OUTLINE (a zeroed
   coordinate if any index is out of range). */
at_real_coord at_splines_spline_point(const at_splines_type *splines, unsigned outline,
                                      unsigned spline, unsigned point);

/* --- Zero-copy read-back view (issue #574, stage 2) ------------------------
 *
 * at_splines_spline_point copies one point per call; these hand back a borrowed
 * read-only pointer to an outline's own contiguous spline array, and to its
 * gradient fill, so a client walks a large result with no per-point call or
 * copy.  The pointer is owned by SPLINES, valid until at_splines_free, and must
 * not be modified or freed.  It reads through the at_spline_type and at_gradient
 * value types, so making the structs opaque (#574) keeps those leaf value types
 * public and layout-frozen and makes only the container structs opaque. */

/* The array of COUNT splines of outline OUTLINE (NULL, *COUNT 0, if OUTLINE is
   out of range or empty).  COUNT may be NULL.  Equivalent to reading each point
   with at_splines_spline_point but without the per-point call. */
const at_spline_type *at_splines_spline_array(const at_splines_type *splines, unsigned outline,
                                              unsigned *count);

/* The gradient fill of OUTLINE (#440), or NULL for a flat colour fill (see
   at_splines_output_color) or an out-of-range OUTLINE. */
const at_gradient *at_splines_output_gradient(const at_splines_type *splines, unsigned outline);

/* The same as at_bitmap_read, at_splines_new_full and at_splines_write,
   but they report a failure through ERROR, in the AT_ERROR domain, as
   GLib functions do (issue #345).  ERROR may be NULL; if it isn't, *ERROR
   must be NULL.  MSG_FUNC gets only the warnings (AT_MSG_WARNING), and
   may be NULL too.

   at_bitmap_read_with_error returns NULL and sets ERROR when the file
   can't be read or isn't valid.

   at_splines_trace returns NULL and sets ERROR to AT_ERROR_CANCELLED when
   TEST_CANCEL stopped it, or to another code when tracing failed.

   at_splines_write_with_error returns FALSE and sets ERROR when the writer
   fails, or when writing to WRITETO fails (for example, the disk is full).
   To find the latter, it flushes WRITETO, and checks its error indicator.
   If that was already set before the call, a failure of this write can't
   be told from the earlier one, and only the writer's own failures are
   reported: call clearerr (WRITETO) first.  It doesn't close WRITETO.  */
at_bitmap *at_bitmap_read_with_error(at_bitmap_reader *reader, gchar *filename,
                                     at_input_opts_type *opts, at_msg_func msg_func,
                                     gpointer msg_data, GError **error);
at_splines_type *at_splines_trace(at_bitmap *bitmap, at_fitting_opts_type *opts,
                                  at_msg_func msg_func, gpointer msg_data,
                                  at_progress_func notify_progress, gpointer progress_data,
                                  at_testcancel_func test_cancel, gpointer testcancel_data,
                                  GError **error);
gboolean at_splines_write_with_error(at_spline_writer *writer, FILE *writeto, gchar *file_name,
                                     at_output_opts_type *opts, at_splines_type *splines,
                                     at_msg_func msg_func, gpointer msg_data, GError **error);

void at_splines_free(at_splines_type *splines);

/* --------------------------------------------------------------------- *
 * Input related
 * --------------------------------------------------------------------- */
at_bitmap_reader *at_input_get_handler(gchar *filename);
at_bitmap_reader *at_input_get_handler_by_suffix(const gchar *suffix);

const char **at_input_list_new(void);
void at_input_list_free(const char **list);

/* at_input_shortlist
   return value: Do free by yourself */
char *at_input_shortlist(void);

/* --------------------------------------------------------------------- *
 * Output related
 * --------------------------------------------------------------------- */
at_spline_writer *at_output_get_handler(gchar *filename);
at_spline_writer *at_output_get_handler_by_suffix(const gchar *suffix);
const char **at_output_list_new(void);
void at_output_list_free(const char **list);

/* at_output_shortlist
   return value: Do free by yourself */
char *at_output_shortlist(void);

/* --------------------------------------------------------------------- *
 * Misc
 * --------------------------------------------------------------------- */

/* at_version

   args:
   LONG_FORMAT == TRUE: "AutoTrace version x.y"
   LONG_FORMAT == FALSE: "x.y"

   return value: Don't free. It is allocated statically */
const char *at_version(gboolean long_format);

/* at_home_site

   return value: Don't free. It is allocated statically */
const char *at_home_site(void);

/* at_set_log_level

   libautotrace logs through GLib in the "autotrace" log domain.  Tracing
   writes a debugging message for nearly every point and spline, and
   formatting them takes much of the running time, so a client that
   doesn't want them should say so:

     at_set_log_level(G_LOG_LEVEL_WARNING);

   The messages libautotrace writes that are less severe than LEVEL, one
   of G_LOG_LEVEL_ERROR, G_LOG_LEVEL_CRITICAL, G_LOG_LEVEL_WARNING,
   G_LOG_LEVEL_MESSAGE, G_LOG_LEVEL_INFO and G_LOG_LEVEL_DEBUG, are then
   not generated at all, so a log handler of the client's never sees
   them.  With several level flags, the least severe of them counts, so
   G_LOG_LEVEL_MASK keeps every message.  This function doesn't affect
   GLib's own messages, such as the criticals of a failed
   g_return_if_fail(), which go to the client's handlers as usual.

   Without a call, every message is generated and passed to g_log(), as
   before this function existed.  A LEVEL with none of the six flags, for
   example (GLogLevelFlags)0, restores that default.

   It also lets fitting use one thread per processor: while every debugging
   message is generated, it uses one, since g_log() serialises the
   threads.  The setting is global; call it before tracing, not while
   at_splines_new_full() runs.  */
void at_set_log_level(GLogLevelFlags level);

#ifdef __cplusplus
}
#endif /* __cplusplus */
#endif /* AUTOTRACE_H */
