/*
 * Copyright (C) 2000, 2001, 2002 Martin Weber
 * SPDX-FileCopyrightText: © 2000-2003 Masatake YAMATO
 * SPDX-FileCopyrightText: © 2001 Per Grahn
 * SPDX-FileCopyrightText: © 2001-2003 Martin Weber
 * SPDX-FileCopyrightText: © 2002 Ralf Stubner
 * SPDX-FileCopyrightText: © 2017-2025 Peter Lemenkov
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif /* Def: HAVE_CONFIG_H */
#include "intl.h"

#include "private.h"

#include "autotrace.h"
#include "autotrace-private.h"
#include "exception.h"
#include "logreport.h"

#include "fit.h"
#include "spline.h"
#include "arc.h"

#include "input.h"

#include <glib.h>
#include "image-header.h"
#include "image-proc.h"
#include "quantize.h"
#include "watershed.h"
#include "binarize.h"
#include "deblock.h"
#include "palette.h"
#include "thin-image.h"
#include "centerline-cat.h"
#include "despeckle.h"
#include "gradient.h"
#include "smooth.h"
#include "antialias.h"
#include "subpixel.h"
#include "refine.h"

#include <errno.h>
#include <locale.h>
#include <string.h>

#define AT_DEFAULT_DPI 72

at_fitting_opts_type *at_fitting_opts_new(void)
{
  at_fitting_opts_type *opts = g_new(at_fitting_opts_type, 1);
  *opts = new_fitting_opts();
  return opts;
}

at_fitting_opts_type *at_fitting_opts_copy(at_fitting_opts_type *original)
{
  at_fitting_opts_type *new_opts;
  if (original == NULL)
    return NULL;

  new_opts = at_fitting_opts_new();
  *new_opts = *original;
  if (original->background_color)
    new_opts->background_color = at_color_copy(original->background_color);
  /* The struct copy aliased the palette; give the copy its own (issue #580). */
  if (original->palette && original->palette_count)
    new_opts->palette =
        g_memdup2(original->palette, (gsize)original->palette_count * sizeof(at_color));
  else {
    new_opts->palette = NULL;
    new_opts->palette_count = 0;
  }
  return new_opts;
}

void at_fitting_opts_free(at_fitting_opts_type *opts)
{
  g_free(opts->background_color);
  g_free(opts->palette);
  g_free(opts);
}

/* Per-option accessors for at_fitting_opts_type (#574).

   A plain-C client has always set a tunable by assigning the struct member
   (opts->color_count = 8).  That makes the member layout part of the ABI, so a
   future release cannot add or reorder a field without breaking such clients.
   These getters and setters, one per tunable, let a client avoid the layout --
   the same decoupling #566 gave at_bitmap and the trace result -- so the
   structs can later become opaque (#574) without another break.

   Each setter stores the value exactly as a direct assignment would: the value
   is not validated or clamped (the CLI and the trace do that), so these are a
   drop-in for member access.  A NULL opts warns through g_critical and is a
   no-op (setters) or returns 0/FALSE/the default enum (getters).

   background_color and palette own heap memory, so their accessors copy:
   set_background_color deep-copies the colour (NULL clears it) and
   set_palette copies the array (NULL or a zero count clears it).  The getters
   return a borrowed pointer owned by opts; get_palette reports the entry count
   through its out-parameter (there is no separate palette_count setter, as the
   count and the array must change together).  */

const at_color *at_fitting_opts_get_background_color(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, NULL);
  return opts->background_color;
}

void at_fitting_opts_set_background_color(at_fitting_opts_type *opts, const at_color *color)
{
  at_color *copy;
  g_return_if_fail(opts);
  /* Copy before freeing the previous value: a caller may pass back the pointer
     get_background_color() returned, which aliases opts->background_color, so
     freeing first would read freed memory (#574 review). */
  copy = color ? at_color_copy(color) : NULL;
  g_free(opts->background_color);
  opts->background_color = copy;
}

const at_color *at_fitting_opts_get_palette(const at_fitting_opts_type *opts, unsigned int *count)
{
  g_return_val_if_fail(opts, NULL);
  if (count)
    *count = opts->palette_count;
  return opts->palette;
}

void at_fitting_opts_set_palette(at_fitting_opts_type *opts, const at_color *colors,
                                 unsigned int count)
{
  at_color *copy = NULL;
  g_return_if_fail(opts);
  /* Copy before freeing the previous palette: a caller may pass back the array
     get_palette() returned, which aliases opts->palette, so freeing first would
     read freed memory (#574 review). */
  if (colors && count)
    copy = g_memdup2(colors, (gsize)count * sizeof(at_color));
  g_free(opts->palette);
  opts->palette = copy;
  opts->palette_count = copy ? count : 0;
}

unsigned int at_fitting_opts_get_charcode(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, 0);
  return opts->charcode;
}

void at_fitting_opts_set_charcode(at_fitting_opts_type *opts, unsigned int charcode)
{
  g_return_if_fail(opts);
  opts->charcode = charcode;
}

unsigned int at_fitting_opts_get_color_count(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, 0);
  return opts->color_count;
}

void at_fitting_opts_set_color_count(at_fitting_opts_type *opts, unsigned int color_count)
{
  g_return_if_fail(opts);
  opts->color_count = color_count;
}

unsigned int at_fitting_opts_get_corner_surround(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, 0);
  return opts->corner_surround;
}

void at_fitting_opts_set_corner_surround(at_fitting_opts_type *opts, unsigned int corner_surround)
{
  g_return_if_fail(opts);
  opts->corner_surround = corner_surround;
}

unsigned int at_fitting_opts_get_filter_iterations(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, 0);
  return opts->filter_iterations;
}

void at_fitting_opts_set_filter_iterations(at_fitting_opts_type *opts,
                                           unsigned int filter_iterations)
{
  g_return_if_fail(opts);
  opts->filter_iterations = filter_iterations;
}

unsigned int at_fitting_opts_get_tangent_surround(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, 0);
  return opts->tangent_surround;
}

void at_fitting_opts_set_tangent_surround(at_fitting_opts_type *opts, unsigned int tangent_surround)
{
  g_return_if_fail(opts);
  opts->tangent_surround = tangent_surround;
}

unsigned int at_fitting_opts_get_despeckle_level(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, 0);
  return opts->despeckle_level;
}

void at_fitting_opts_set_despeckle_level(at_fitting_opts_type *opts, unsigned int despeckle_level)
{
  g_return_if_fail(opts);
  opts->despeckle_level = despeckle_level;
}

unsigned int at_fitting_opts_get_adaptive_threshold_window(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, 0);
  return opts->adaptive_threshold_window;
}

void at_fitting_opts_set_adaptive_threshold_window(at_fitting_opts_type *opts,
                                                   unsigned int adaptive_threshold_window)
{
  g_return_if_fail(opts);
  opts->adaptive_threshold_window = adaptive_threshold_window;
}

unsigned int at_fitting_opts_get_watershed_detail(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, 0);
  return opts->watershed_detail;
}

void at_fitting_opts_set_watershed_detail(at_fitting_opts_type *opts, unsigned int watershed_detail)
{
  g_return_if_fail(opts);
  opts->watershed_detail = watershed_detail;
}

unsigned int at_fitting_opts_get_watershed_min_area(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, 0);
  return opts->watershed_min_area;
}

void at_fitting_opts_set_watershed_min_area(at_fitting_opts_type *opts,
                                            unsigned int watershed_min_area)
{
  g_return_if_fail(opts);
  opts->watershed_min_area = watershed_min_area;
}

gfloat at_fitting_opts_get_corner_always_threshold(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, 0);
  return opts->corner_always_threshold;
}

void at_fitting_opts_set_corner_always_threshold(at_fitting_opts_type *opts,
                                                 gfloat corner_always_threshold)
{
  g_return_if_fail(opts);
  opts->corner_always_threshold = corner_always_threshold;
}

gfloat at_fitting_opts_get_corner_threshold(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, 0);
  return opts->corner_threshold;
}

void at_fitting_opts_set_corner_threshold(at_fitting_opts_type *opts, gfloat corner_threshold)
{
  g_return_if_fail(opts);
  opts->corner_threshold = corner_threshold;
}

gfloat at_fitting_opts_get_error_threshold(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, 0);
  return opts->error_threshold;
}

void at_fitting_opts_set_error_threshold(at_fitting_opts_type *opts, gfloat error_threshold)
{
  g_return_if_fail(opts);
  opts->error_threshold = error_threshold;
}

gfloat at_fitting_opts_get_line_reversion_threshold(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, 0);
  return opts->line_reversion_threshold;
}

void at_fitting_opts_set_line_reversion_threshold(at_fitting_opts_type *opts,
                                                  gfloat line_reversion_threshold)
{
  g_return_if_fail(opts);
  opts->line_reversion_threshold = line_reversion_threshold;
}

gfloat at_fitting_opts_get_line_threshold(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, 0);
  return opts->line_threshold;
}

void at_fitting_opts_set_line_threshold(at_fitting_opts_type *opts, gfloat line_threshold)
{
  g_return_if_fail(opts);
  opts->line_threshold = line_threshold;
}

gfloat at_fitting_opts_get_despeckle_tightness(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, 0);
  return opts->despeckle_tightness;
}

void at_fitting_opts_set_despeckle_tightness(at_fitting_opts_type *opts, gfloat despeckle_tightness)
{
  g_return_if_fail(opts);
  opts->despeckle_tightness = despeckle_tightness;
}

gfloat at_fitting_opts_get_noise_removal(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, 0);
  return opts->noise_removal;
}

void at_fitting_opts_set_noise_removal(at_fitting_opts_type *opts, gfloat noise_removal)
{
  g_return_if_fail(opts);
  opts->noise_removal = noise_removal;
}

gfloat at_fitting_opts_get_smoothness(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, 0);
  return opts->smoothness;
}

void at_fitting_opts_set_smoothness(at_fitting_opts_type *opts, gfloat smoothness)
{
  g_return_if_fail(opts);
  opts->smoothness = smoothness;
}

gfloat at_fitting_opts_get_width_weight_factor(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, 0);
  return opts->width_weight_factor;
}

void at_fitting_opts_set_width_weight_factor(at_fitting_opts_type *opts, gfloat width_weight_factor)
{
  g_return_if_fail(opts);
  opts->width_weight_factor = width_weight_factor;
}

gfloat at_fitting_opts_get_adaptive_threshold_sensitivity(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, 0);
  return opts->adaptive_threshold_sensitivity;
}

void at_fitting_opts_set_adaptive_threshold_sensitivity(at_fitting_opts_type *opts,
                                                        gfloat adaptive_threshold_sensitivity)
{
  g_return_if_fail(opts);
  opts->adaptive_threshold_sensitivity = adaptive_threshold_sensitivity;
}

gfloat at_fitting_opts_get_simplify_tolerance(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, 0);
  return opts->simplify_tolerance;
}

void at_fitting_opts_set_simplify_tolerance(at_fitting_opts_type *opts, gfloat simplify_tolerance)
{
  g_return_if_fail(opts);
  opts->simplify_tolerance = simplify_tolerance;
}

gboolean at_fitting_opts_get_remove_adjacent_corners(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, FALSE);
  return opts->remove_adjacent_corners;
}

void at_fitting_opts_set_remove_adjacent_corners(at_fitting_opts_type *opts,
                                                 gboolean remove_adjacent_corners)
{
  g_return_if_fail(opts);
  opts->remove_adjacent_corners = remove_adjacent_corners;
}

gboolean at_fitting_opts_get_centerline(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, FALSE);
  return opts->centerline;
}

void at_fitting_opts_set_centerline(at_fitting_opts_type *opts, gboolean centerline)
{
  g_return_if_fail(opts);
  opts->centerline = centerline;
}

gboolean at_fitting_opts_get_centerline_clean(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, FALSE);
  return opts->centerline_clean;
}

void at_fitting_opts_set_centerline_clean(at_fitting_opts_type *opts, gboolean centerline_clean)
{
  g_return_if_fail(opts);
  opts->centerline_clean = centerline_clean;
}

gboolean at_fitting_opts_get_preserve_width(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, FALSE);
  return opts->preserve_width;
}

void at_fitting_opts_set_preserve_width(at_fitting_opts_type *opts, gboolean preserve_width)
{
  g_return_if_fail(opts);
  opts->preserve_width = preserve_width;
}

gboolean at_fitting_opts_get_snap_antialiasing(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, FALSE);
  return opts->snap_antialiasing;
}

void at_fitting_opts_set_snap_antialiasing(at_fitting_opts_type *opts, gboolean snap_antialiasing)
{
  g_return_if_fail(opts);
  opts->snap_antialiasing = snap_antialiasing;
}

gboolean at_fitting_opts_get_keep_knees(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, FALSE);
  return opts->keep_knees;
}

void at_fitting_opts_set_keep_knees(at_fitting_opts_type *opts, gboolean keep_knees)
{
  g_return_if_fail(opts);
  opts->keep_knees = keep_knees;
}

gboolean at_fitting_opts_get_subpixel_edges(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, FALSE);
  return opts->subpixel_edges;
}

void at_fitting_opts_set_subpixel_edges(at_fitting_opts_type *opts, gboolean subpixel_edges)
{
  g_return_if_fail(opts);
  opts->subpixel_edges = subpixel_edges;
}

gboolean at_fitting_opts_get_restore_corners(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, FALSE);
  return opts->restore_corners;
}

void at_fitting_opts_set_restore_corners(at_fitting_opts_type *opts, gboolean restore_corners)
{
  g_return_if_fail(opts);
  opts->restore_corners = restore_corners;
}

gboolean at_fitting_opts_get_gradients(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, FALSE);
  return opts->gradients;
}

void at_fitting_opts_set_gradients(at_fitting_opts_type *opts, gboolean gradients)
{
  g_return_if_fail(opts);
  opts->gradients = gradients;
}

gboolean at_fitting_opts_get_recognize_lines(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, FALSE);
  return opts->recognize_lines;
}

void at_fitting_opts_set_recognize_lines(at_fitting_opts_type *opts, gboolean recognize_lines)
{
  g_return_if_fail(opts);
  opts->recognize_lines = recognize_lines;
}

gboolean at_fitting_opts_get_recognize_arcs(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, FALSE);
  return opts->recognize_arcs;
}

void at_fitting_opts_set_recognize_arcs(at_fitting_opts_type *opts, gboolean recognize_arcs)
{
  g_return_if_fail(opts);
  opts->recognize_arcs = recognize_arcs;
}

gboolean at_fitting_opts_get_adaptive_threshold(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, FALSE);
  return opts->adaptive_threshold;
}

void at_fitting_opts_set_adaptive_threshold(at_fitting_opts_type *opts, gboolean adaptive_threshold)
{
  g_return_if_fail(opts);
  opts->adaptive_threshold = adaptive_threshold;
}

gboolean at_fitting_opts_get_watershed(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, FALSE);
  return opts->watershed;
}

void at_fitting_opts_set_watershed(at_fitting_opts_type *opts, gboolean watershed)
{
  g_return_if_fail(opts);
  opts->watershed = watershed;
}

gboolean at_fitting_opts_get_deblock(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, FALSE);
  return opts->deblock;
}

void at_fitting_opts_set_deblock(at_fitting_opts_type *opts, gboolean deblock)
{
  g_return_if_fail(opts);
  opts->deblock = deblock;
}

gboolean at_fitting_opts_get_refine(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, FALSE);
  return opts->refine;
}

void at_fitting_opts_set_refine(at_fitting_opts_type *opts, gboolean refine)
{
  g_return_if_fail(opts);
  opts->refine = refine;
}

at_centerline_method at_fitting_opts_get_centerline_method(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, AT_CENTERLINE_ROSENFELD);
  return opts->centerline_method;
}

void at_fitting_opts_set_centerline_method(at_fitting_opts_type *opts,
                                           at_centerline_method centerline_method)
{
  g_return_if_fail(opts);
  opts->centerline_method = centerline_method;
}

at_color_space at_fitting_opts_get_color_space(const at_fitting_opts_type *opts)
{
  g_return_val_if_fail(opts, AT_COLOR_SPACE_RGB);
  return opts->color_space;
}

void at_fitting_opts_set_color_space(at_fitting_opts_type *opts, at_color_space color_space)
{
  g_return_if_fail(opts);
  opts->color_space = color_space;
}

/* Presets (issue #343).  Each sets only the options it names; the rest
   keep their defaults.  The values were chosen with the trace-quality
   corpus (tests/corpus); see the pull request that added them.  */

static void preset_lineart(at_fitting_opts_type *opts)
{
  opts->centerline = TRUE;
  opts->snap_antialiasing = TRUE;
  opts->despeckle_level = 2;
  opts->despeckle_tightness = 0.0;
  opts->noise_removal = 1.0;
}

static void preset_logo(at_fitting_opts_type *opts)
{
  opts->snap_antialiasing = TRUE;
  opts->error_threshold = 1.0;
  opts->keep_knees = TRUE;
}

static void preset_photo(at_fitting_opts_type *opts)
{
  opts->color_count = 32;
  opts->despeckle_level = 2;
  opts->smoothness = 2.0;
}

static void preset_scan(at_fitting_opts_type *opts)
{
  preset_logo(opts);
  opts->despeckle_level = 4;
  opts->despeckle_tightness = 0.0;
  opts->noise_removal = 1.0;
}

static const struct {
  const gchar *name;
  const gchar *description;
  void (*apply)(at_fitting_opts_type *opts);
} presets[] = {
    {"lineart",
     N_("drawn lines: snap anti-aliased edges, remove one-pixel specks and trace the "
        "centerlines"),
     preset_lineart},
    {"logo",
     N_("flat colours with anti-aliased edges, such as logos, icons and text: snap the edges and "
        "fit them closely"),
     preset_logo},
    {"photo",
     N_("photographs and gradients: reduce to 32 colours and merge one-pixel specks into "
        "similar neighbours"),
     preset_photo},
    {"scan", N_("scanned drawings and text: like logo, and remove specks of up to 7 pixels"),
     preset_scan},
};

/* The names of PRESETS, in the same order.  */
static const gchar *const preset_names[] = {"lineart", "logo", "photo", "scan", NULL};
G_STATIC_ASSERT(G_N_ELEMENTS(preset_names) == G_N_ELEMENTS(presets) + 1);

static int find_preset(const gchar *name)
{
  gsize i;
  if (name == NULL)
    return -1;
  for (i = 0; i < G_N_ELEMENTS(presets); i++)
    if (g_ascii_strcasecmp(presets[i].name, name) == 0)
      return (int)i;
  return -1;
}

at_fitting_opts_type *at_fitting_opts_new_preset(const gchar *name)
{
  int i = find_preset(name);
  at_fitting_opts_type *opts;
  if (i < 0)
    return NULL;
  opts = at_fitting_opts_new();
  presets[i].apply(opts);
  return opts;
}

const gchar *const *at_fitting_opts_preset_names(void)
{
  return preset_names;
}

const gchar *at_fitting_opts_preset_description(const gchar *name)
{
  int i = find_preset(name);
  return i < 0 ? NULL : _(presets[i].description);
}

at_input_opts_type *at_input_opts_new(void)
{
  at_input_opts_type *opts = g_new0(at_input_opts_type, 1);
  return opts;
}

at_input_opts_type *at_input_opts_copy(at_input_opts_type *original)
{
  at_input_opts_type *opts;
  opts = at_input_opts_new();
  *opts = *original;
  if (original->background_color)
    opts->background_color = at_color_copy(original->background_color);
  return opts;
}

void at_input_opts_free(at_input_opts_type *opts)
{
  g_free(opts->background_color);
  g_free(opts);
}

/* Per-option accessors for at_input_opts_type (#574), matching the
   at_fitting_opts_type and at_output_opts_type accessors, so a client can read
   and write an input option without reaching into the struct (which lets the
   layout change later, #574).  A NULL opts warns through g_critical and is a
   no-op (setters) or returns NULL/0 (getters).

   background_color owns heap memory: set_background_color deep-copies the
   colour (NULL clears it) and copies before freeing the previous value, so
   feeding back the getter's borrowed pointer is safe.  The getter returns a
   pointer owned by opts. */

const at_color *at_input_opts_get_background_color(const at_input_opts_type *opts)
{
  g_return_val_if_fail(opts, NULL);
  return opts->background_color;
}

void at_input_opts_set_background_color(at_input_opts_type *opts, const at_color *color)
{
  at_color *copy;
  g_return_if_fail(opts);
  /* Copy before freeing the previous value: a caller may pass back the pointer
     get_background_color() returned, which aliases opts->background_color, so
     freeing first would read freed memory (#574 review). */
  copy = color ? at_color_copy(color) : NULL;
  g_free(opts->background_color);
  opts->background_color = copy;
}

unsigned int at_input_opts_get_charcode(const at_input_opts_type *opts)
{
  g_return_val_if_fail(opts, 0);
  return opts->charcode;
}

void at_input_opts_set_charcode(at_input_opts_type *opts, unsigned int charcode)
{
  g_return_if_fail(opts);
  opts->charcode = charcode;
}

at_output_opts_type *at_output_opts_new(void)
{
  at_output_opts_type *opts = g_new(at_output_opts_type, 1);
  opts->dpi = AT_DEFAULT_DPI;
  opts->svg_separate_paths = FALSE;
  opts->new_width = 0;
  opts->new_height = 0;
  opts->unit = AT_UNIT_PX;
  opts->compress = FALSE;
  opts->dxf_splines = FALSE;
  return opts;
}

at_output_opts_type *at_output_opts_copy(at_output_opts_type *original)
{
  at_output_opts_type *opts = at_output_opts_new();
  *opts = *original;
  return opts;
}

void at_output_opts_free(at_output_opts_type *opts)
{
  g_free(opts);
}

/* Per-option accessors for at_output_opts_type (#574).

   These mirror the at_fitting_opts_type accessors above: one getter and one
   setter per option, so a client can read and write an output option without
   reaching into the struct, which lets the layout change later (#574) without
   breaking it.  Every field is a scalar, so each setter just assigns the value
   (no validation or clamping; the CLI and the writers do that) and each getter
   returns it.  A NULL opts warns through g_critical and is a no-op (setters) or
   returns 0/FALSE/the default enum (getters).  */

int at_output_opts_get_dpi(const at_output_opts_type *opts)
{
  g_return_val_if_fail(opts, 0);
  return opts->dpi;
}

void at_output_opts_set_dpi(at_output_opts_type *opts, int dpi)
{
  g_return_if_fail(opts);
  opts->dpi = dpi;
}

gboolean at_output_opts_get_svg_separate_paths(const at_output_opts_type *opts)
{
  g_return_val_if_fail(opts, FALSE);
  return opts->svg_separate_paths;
}

void at_output_opts_set_svg_separate_paths(at_output_opts_type *opts, gboolean svg_separate_paths)
{
  g_return_if_fail(opts);
  opts->svg_separate_paths = svg_separate_paths;
}

gfloat at_output_opts_get_new_width(const at_output_opts_type *opts)
{
  g_return_val_if_fail(opts, 0);
  return opts->new_width;
}

void at_output_opts_set_new_width(at_output_opts_type *opts, gfloat new_width)
{
  g_return_if_fail(opts);
  opts->new_width = new_width;
}

gfloat at_output_opts_get_new_height(const at_output_opts_type *opts)
{
  g_return_val_if_fail(opts, 0);
  return opts->new_height;
}

void at_output_opts_set_new_height(at_output_opts_type *opts, gfloat new_height)
{
  g_return_if_fail(opts);
  opts->new_height = new_height;
}

at_output_dimension_unit at_output_opts_get_unit(const at_output_opts_type *opts)
{
  g_return_val_if_fail(opts, AT_UNIT_PX);
  return opts->unit;
}

void at_output_opts_set_unit(at_output_opts_type *opts, at_output_dimension_unit unit)
{
  g_return_if_fail(opts);
  opts->unit = unit;
}

gboolean at_output_opts_get_compress(const at_output_opts_type *opts)
{
  g_return_val_if_fail(opts, FALSE);
  return opts->compress;
}

void at_output_opts_set_compress(at_output_opts_type *opts, gboolean compress)
{
  g_return_if_fail(opts);
  opts->compress = compress;
}

gboolean at_output_opts_get_dxf_splines(const at_output_opts_type *opts)
{
  g_return_val_if_fail(opts, FALSE);
  return opts->dxf_splines;
}

void at_output_opts_set_dxf_splines(at_output_opts_type *opts, gboolean dxf_splines)
{
  g_return_if_fail(opts);
  opts->dxf_splines = dxf_splines;
}

/* The client's message callback, and whether the reader reported a fatal
   error through it.  */
typedef struct {
  at_msg_func msg_func;
  gpointer msg_data;
  gboolean fatal;
} read_messages;

static void note_read_message(const gchar *msg, at_msg_type msg_type, gpointer data)
{
  read_messages *messages = data;

  if (msg_type == AT_MSG_FATAL)
    messages->fatal = TRUE;
  if (messages->msg_func)
    messages->msg_func(msg, msg_type, messages->msg_data);
}

at_bitmap *at_bitmap_read(at_bitmap_reader *reader, gchar *filename, at_input_opts_type *opts,
                          at_msg_func msg_func, gpointer msg_data)
{
  gboolean new_opts = FALSE;
  read_messages messages = {msg_func, msg_data, FALSE};
  at_bitmap *bitmap = g_new(at_bitmap, 1);
  if (opts == NULL) {
    opts = at_input_opts_new();
    new_opts = TRUE;
  }
  /* Readers report errors only through the callback, and return an empty
     bitmap (issue #414): watch the callback, and give the client NULL.
     Decide on the fatal message alone: an empty bitmap without one is a
     real result, such as a blank GF glyph (a font's space), whose metrics
     the UGS writer still needs.  */
  *bitmap = (*reader->func)(filename, opts, note_read_message, &messages, reader->data);
  if (new_opts)
    at_input_opts_free(opts);
  if (messages.fatal) {
    at_bitmap_free(bitmap);
    return NULL;
  }
  return bitmap;
}

at_bitmap *at_bitmap_new(unsigned int width, unsigned int height, unsigned int planes)
{
  at_bitmap *bitmap;

  /* Honour the documented NULL-on-rejection contract: at_bitmap_init() would
     return an empty (NULL-data) bitmap for oversized dimensions, but a caller
     that only checks the returned pointer would then write through a NULL
     bitmap->bitmap (issue #558). */
  if (!at_bitmap_dimensions_ok(width, height, planes))
    return NULL;
  bitmap = g_new(at_bitmap, 1);
  *bitmap = at_bitmap_init(NULL, width, height, planes);
  return bitmap;
}

at_bitmap *at_bitmap_new_from_data(unsigned int width, unsigned int height, unsigned int planes,
                                   const unsigned char *data)
{
  at_bitmap *bitmap;
  gsize size;

  g_return_val_if_fail(data != NULL, NULL);
  /* Only the plane counts the tracer handles: quantize() (src/median.c) and
     despeckle() (src/despeckle.c), which the default options run, reject
     anything but 1 (grey) or 3 (RGB) with a fatal error.  Fail here, at the
     call the client controls, rather than deep inside the trace. */
  g_return_val_if_fail(planes == 1 || planes == 3, NULL);
  /* Reject oversized dimensions -- coordinates must stay exact as 32-bit
     floats, and width*height*planes must fit gsize -- before computing the
     size (issue #558). */
  g_return_val_if_fail(at_bitmap_dimensions_ok(width, height, planes), NULL);
  size = (gsize)width * height * planes;
  if (size == 0)
    return NULL;

  bitmap = at_bitmap_new(width, height, planes);
  if (bitmap == NULL)
    return NULL;
  memcpy(bitmap->bitmap, data, size);
  return bitmap;
}

at_bitmap *at_bitmap_copy(const at_bitmap *src)
{
  at_bitmap *dist;
  unsigned int width, height, planes;

  width = at_bitmap_get_width(src);
  height = at_bitmap_get_height(src);
  planes = at_bitmap_get_planes(src);

  dist = at_bitmap_new(width, height, planes);
  memcpy(dist->bitmap, src->bitmap, (gsize)width * height * planes);
  return dist;
}

gboolean at_bitmap_dimensions_ok(unsigned int width, unsigned int height, unsigned int planes)
{
  if (width > AT_MAX_IMAGE_DIMENSION || height > AT_MAX_IMAGE_DIMENSION)
    return FALSE;
  /* width * height * planes <= G_MAXSIZE, tested without overflowing the
     product (the whole point is that it may overflow on a 32-bit build). */
  if (planes != 0 && height != 0 && (gsize)width > G_MAXSIZE / planes / height)
    return FALSE;
  return TRUE;
}

at_bitmap at_bitmap_init(unsigned char *area, unsigned int width, unsigned int height,
                         unsigned int planes)
{
  at_bitmap bitmap;
  gsize size;

  /* Reject dimensions whose byte size would overflow gsize before computing
     it (issue #558).  The readers and at_bitmap_new() reject these at the
     point they can report an error; guard the shared allocator too, so a bad
     size can never reach g_new0() and under-allocate. */
  if (!at_bitmap_dimensions_ok(width, height, planes)) {
    bitmap.bitmap = NULL;
    bitmap.width = 0;
    bitmap.height = 0;
    bitmap.np = 0;
    return bitmap;
  }
  size = (gsize)width * height * planes;

  if (area)
    bitmap.bitmap = area;
  else {
    if (0 == (gsize)width * height)
      bitmap.bitmap = NULL;
    else
      bitmap.bitmap = g_new0(unsigned char, size);
  }

  bitmap.width = width;
  bitmap.height = height;
  bitmap.np = planes;
  return bitmap;
}

void at_bitmap_free(at_bitmap *bitmap)
{
  if (bitmap == NULL)
    return;
  g_free(bitmap->bitmap);
  g_free(bitmap);
}

unsigned int at_bitmap_get_width(const at_bitmap *bitmap)
{
  return bitmap->width;
}

unsigned int at_bitmap_get_height(const at_bitmap *bitmap)
{
  return bitmap->height;
}

unsigned short at_bitmap_get_planes(const at_bitmap *bitmap)
{
  /* Here we use cast rather changing the type definition of
     at_bitmap::np to keep binary compatibility. */
  return (unsigned short)bitmap->np;
}

unsigned char *at_bitmap_get_bits(at_bitmap *bitmap)
{
  g_return_val_if_fail(bitmap != NULL, NULL);
  return bitmap->bitmap;
}

void at_bitmap_get_color(const at_bitmap *bitmap, unsigned int row, unsigned int col,
                         at_color *color)
{
  unsigned char *p;
  g_return_if_fail(color);
  g_return_if_fail(bitmap);

  p = AT_BITMAP_PIXEL(bitmap, row, col);
  if (at_bitmap_get_planes(bitmap) >= 3)
    at_color_set(color, p[0], p[1], p[2]);
  else
    at_color_set(color, p[0], p[0], p[0]);
}

gboolean at_bitmap_equal_color(const at_bitmap *bitmap, unsigned int row, unsigned int col,
                               at_color *color)
{
  at_color c;

  g_return_val_if_fail(bitmap, FALSE);
  g_return_val_if_fail(color, FALSE);

  at_bitmap_get_color(bitmap, row, col, &c);
  return at_color_equal(&c, color);
}

at_splines_type *at_splines_new(at_bitmap *bitmap, at_fitting_opts_type *opts, at_msg_func msg_func,
                                gpointer msg_data)
{
  return at_splines_new_full(bitmap, opts, msg_func, msg_data, NULL, NULL, NULL, NULL);
}

/* The share of the progress that -snap-antialiasing reports.  The later
   steps report the rest through rest_progress(), so that the client's
   progress still runs once from 0 to 1.  */
#define SNAP_PROGRESS 0.1f

typedef struct {
  at_progress_func notify_progress;
  gpointer progress_data;
} client_progress;

static void snap_progress(gfloat percentage, gpointer data)
{
  client_progress *client = data;
  client->notify_progress(SNAP_PROGRESS * percentage, client->progress_data);
}

static void rest_progress(gfloat percentage, gpointer data)
{
  client_progress *client = data;
  client->notify_progress(SNAP_PROGRESS + (1 - SNAP_PROGRESS) * percentage, client->progress_data);
}

/* Above this many distinct colours, a centerline trace warns (see below).
   Anti-aliased or photographic input runs to hundreds of colours; a drawing
   meant to be centerlined per colour has only a handful, so this catches the
   former without nagging the latter. */
#define CENTERLINE_COLOUR_HINT 16

/* Count the distinct colours in BITMAP, stopping once more than CAP are
   found: the callers only need to know whether a threshold is exceeded, and
   a tight cap bounds the work and memory on a large image.  The scan can
   visit every pixel, so it polls CANCEL like the other per-pixel passes and
   stops early when the client cancels; the caller then sees cancel->cancelled
   and returns NULL. */
static unsigned int count_colours_capped(const at_bitmap *bitmap, unsigned int cap,
                                         cancel_hook *cancel)
{
  unsigned int width = at_bitmap_get_width(bitmap);
  unsigned int height = at_bitmap_get_height(bitmap);
  GHashTable *seen = g_hash_table_new(g_direct_hash, g_direct_equal);
  unsigned int n = 0;
  size_t steps = 0;

  for (unsigned int row = 0; row < height && n <= cap; row++) {
    for (unsigned int col = 0; col < width; col++) {
      at_color c;
      guint key;

      if (steps++ % STEPS_PER_CANCEL_CHECK == STEPS_PER_CANCEL_CHECK - 1 &&
          cancel_requested(cancel))
        goto done;
      at_bitmap_get_color(bitmap, row, col, &c);
      key = ((guint)c.r << 16) | ((guint)c.g << 8) | (guint)c.b;
      if (g_hash_table_add(seen, GUINT_TO_POINTER(key)) && ++n > cap)
        break;
    }
  }

done:
  g_hash_table_destroy(seen);
  return n;
}

/* trace_bitmap modifies its argument BITMAP when snap_antialiased,
   despeckle, quantize and/or thin_image are invoked. */
static at_splines_type *trace_bitmap(at_bitmap *bitmap, at_fitting_opts_type *opts,
                                     at_msg_func msg_func, gpointer msg_data,
                                     at_progress_func notify_progress, gpointer progress_data,
                                     at_testcancel_func test_cancel, gpointer testcancel_data)
{
  client_progress client = {notify_progress, progress_data};
  image_header_type image_header;
  /* Allocated just before fitting, so that every earlier exit returns NULL
     (issue #372).  */
  at_splines_type *splines = NULL;
  pixel_outline_list_type pixels;
  QuantizeObj *myQuant = NULL; /* currently not used */
  at_exception_type exp = at_exception_new(msg_func, msg_data);
  at_distance_map dist_map, *dist = NULL;
  gfloat *subpixel_cov = NULL;
  /* A partial-image gradient found before colour reduction (#440): the flat
     marker colour its region was flattened to, and the gradient to attach to
     that region's outline after fitting.  NULL when none fired.  */
  at_color region_marker = {0, 0, 0};
  at_gradient *region_gradient = NULL;
  /* Every pass asks the client through CANCEL, which remembers a TRUE:
     after a pass, the check below must not ask the client again, since it
     may say TRUE only once (issue #407).  The passes that take a callback
     get remembered_cancel() in place of the client's.  */
  cancel_hook cancel = {test_cancel, testcancel_data, FALSE, 0};
  at_testcancel_func ask_cancel = test_cancel ? remembered_cancel : NULL;

#define CANCELP (cancel_requested(&cancel))
#define FATALP (at_exception_got_fatal(&exp))
#define FREE_SPLINE()                                                                              \
  do {                                                                                             \
    if (splines) {                                                                                 \
      at_splines_free(splines);                                                                    \
      splines = NULL;                                                                              \
    }                                                                                              \
  } while (0)

#define CANCEL_THEN_CLEANUP_DIST()                                                                 \
  if (CANCELP)                                                                                     \
    goto cleanup_dist;
#define CANCEL_THEN_CLEANUP_PIXELS()                                                               \
  if (CANCELP) {                                                                                   \
    FREE_SPLINE();                                                                                 \
    goto cleanup_pixels;                                                                           \
  }

#define FATAL_THEN_RETURN()                                                                        \
  if (FATALP) {                                                                                    \
    g_free(subpixel_cov);                                                                          \
    return NULL;                                                                                   \
  }
#define FATAL_THEN_CLEANUP_DIST()                                                                  \
  if (FATALP)                                                                                      \
    goto cleanup_dist;
#define FATAL_THEN_CLEANUP_PIXELS()                                                                \
  if (FATALP) {                                                                                    \
    FREE_SPLINE();                                                                                 \
    goto cleanup_pixels;                                                                           \
  }

  /* For sub-pixel edge placement (#348/#435), capture the coverage field
     from the original pixels now, before snap-antialiasing, despeckling and
     colour reduction erase the anti-aliased blend band it reads.  Region
     outlines only; a centreline runs through pixel centres.  */
  if (opts->subpixel_edges && !opts->centerline)
    subpixel_cov = subpixel_coverage(bitmap);

  /* Remove JPEG 8x8 block-edge artefacts before any later pass (smoothing,
     colour reduction, the outline finders) can mistake the block grid for
     structure and trace a slow gradient as a staircase (issue #437).  The
     strength follows how many colours the trace will keep.  A no-op on an
     image with no block grid. */
  if (opts->deblock) {
    deblock_mode mode = opts->adaptive_threshold ? DEBLOCK_BLACK_AND_WHITE
                                                 : (opts->color_count > 0 && opts->color_count <= 16
                                                        ? DEBLOCK_FEW_COLORS
                                                        : DEBLOCK_MANY_COLORS);
    deblock_bitmap(bitmap, mode, &cancel);
    if (cancel.cancelled) {
      g_free(subpixel_cov);
      return NULL;
    }
  }

  /* Edge-preserving smoothing first, so that colour reduction sees fewer,
     cleaner regions in a noisy photograph (issue #441).  */
  if (opts->smoothness > 0.0) {
    smooth_bitmap(bitmap, opts->smoothness, &cancel, &exp);
    FATAL_THEN_RETURN();
    if (cancel.cancelled) {
      g_free(subpixel_cov);
      return NULL;
    }
  }

  /* Adaptive (local) binarisation for scanned or unevenly-lit line art
     (issue #579).  After any smoothing (which quietens grey noise first) and
     before colour reduction, so the tracer sees a clean two-colour image. */
  if (opts->adaptive_threshold) {
    binarize_adaptive(bitmap, opts->adaptive_threshold_window, opts->adaptive_threshold_sensitivity,
                      opts->background_color, &cancel);
    if (cancel.cancelled) {
      g_free(subpixel_cov);
      return NULL;
    }
  }

  /* Snap to a fixed palette (issue #580): reduce the image to the client's
     colours before tracing, so the tracer forms one region per palette
     colour.  After any binarisation, as another colour-reduction step. */
  if (opts->palette && opts->palette_count) {
    /* A centerline trace treats white as the background even when none is set
       (thin_image and the centerline finders, autotrace.1), so keep the canvas
       white rather than snapping it to a palette colour and then tracing it. */
    at_color white = {255, 255, 255};
    const at_color *bg =
        opts->background_color ? opts->background_color : (opts->centerline ? &white : NULL);

    snap_to_palette(bitmap, opts->palette, opts->palette_count, bg, &cancel);
    if (cancel.cancelled) {
      g_free(subpixel_cov);
      return NULL;
    }
  }

  /* Snap for an explicit -snap-antialiasing, and also for a -centerline trace
     told to clean its input (-centerline-clean).  A centerline is traced per
     colour region, so collapsing an anti-aliased edge band into one flat
     colour here is what turns an anti-aliased stroke into a single centreline
     rather than an extra line along every band (issue #350).  Before
     despeckling, so that what remains of an edge is one colour.  */
  if (opts->snap_antialiasing || (opts->centerline && opts->centerline_clean)) {
    if (!snap_antialiased(bitmap, notify_progress ? snap_progress : NULL, &client, ask_cancel,
                          &cancel, NULL)) {
      g_free(subpixel_cov);
      return NULL;
    }
    if (notify_progress) {
      notify_progress = rest_progress;
      progress_data = &client;
    }
  }

  if (opts->despeckle_level > 0) {
    despeckle(bitmap, opts->despeckle_level, opts->despeckle_tightness, opts->noise_removal,
              &cancel, &exp);
    FATAL_THEN_RETURN();
    if (cancel.cancelled) {
      g_free(subpixel_cov);
      return NULL;
    }
  }

  image_header.width = at_bitmap_get_width(bitmap);
  image_header.height = at_bitmap_get_height(bitmap);

  /* When the whole image is one linear gradient, write it as a single shape
     with a gradient fill rather than a stack of flat bands (#440).  This runs
     before colour reduction, which would turn the gradient into bands, and
     only for filled output; a gradient fill has no meaning for a centerline. */
  /* A fixed palette (issue #580) promises output in exactly the client's
     colours; gradient fitting synthesises interpolated stop colours, so skip
     it when a palette is active, as for median cut below. */
  if (opts->gradients && !opts->centerline && !(opts->palette && opts->palette_count)) {
    at_splines_type *grad_splines = detect_image_gradient(bitmap, opts, &cancel);
    if (grad_splines != NULL) {
      g_free(subpixel_cov);
      if (notify_progress)
        notify_progress(1.0, progress_data);
      return grad_splines;
    }
    /* detect_image_gradient() honours the cancel hook in its passes and returns
       NULL on cancel; stop here as the later passes would (NULL splines).  */
    if (cancel.cancelled) {
      g_free(subpixel_cov);
      return NULL;
    }
    /* Not a whole-image gradient: try a gradient region over a flat
       background (a button or shaded logo on a canvas, #440).  On success the
       bitmap is hard-segmented into the marker and the background, so colour
       reduction below is skipped, and the gradient is attached to the marker
       region's outline after fitting.  */
    if (detect_foreground_gradient(bitmap, opts->background_color, &region_marker, &region_gradient,
                                   &cancel) == FALSE) {
      if (cancel.cancelled) {
        g_free(subpixel_cov);
        return NULL;
      }
      /* Not a linear region either: try a RADIAL gradient region -- a shaded
         sphere or a spotlight on a canvas (#440/#602).  A radial foreground's
         colour plane is flat, so the linear detector above bailed before
         touching the bitmap, and this runs on the pristine image; on success
         the bitmap is likewise hard-segmented and the gradient attached after
         fitting.  */
      if (detect_foreground_radial_gradient(bitmap, opts->background_color, &region_marker,
                                            &region_gradient, &cancel) == FALSE &&
          cancel.cancelled) {
        g_free(subpixel_cov);
        return NULL;
      }
    }
  }

  /* A fixed palette (issue #580) has already reduced the image to exactly the
     client's colours; median cut would shift them to histogram-bin centres
     (ff0000 -> ff0101) and defeat the exact match, so skip it then. */
  if (region_gradient != NULL) {
    /* The bitmap is already hard-segmented into the gradient region's marker
       and the background (#440); colour reduction would only shift those two
       colours (and defeat the marker match below), so skip it.  */
  } else if (opts->watershed && !(opts->palette && opts->palette_count)) {
    /* An edge-aware hierarchical watershed forms the colour regions instead
       of median cut (issue #582); like quantize() it rewrites the bitmap to
       flat region colours, so the rest of the pipeline is unchanged.  A fixed
       palette (issue #580) takes precedence over both region-formers: it has
       already snapped the bitmap to the client's exact colours, and the
       watershed region means would be colours outside that palette.  A
       centerline trace treats white as the background even when none is set
       (thin_image and the centerline finders, autotrace.1), so pass white in
       that case, as the palette branch above does, to keep the canvas white
       rather than recolouring it to a near-white region mean and tracing it. */
    at_color white = {255, 255, 255};
    at_color *bg =
        opts->background_color ? opts->background_color : (opts->centerline ? &white : NULL);
    watershed_segment(bitmap, opts->watershed_detail, opts->watershed_min_area, bg, &cancel, &exp);
    FATAL_THEN_RETURN();
    if (cancel.cancelled) {
      g_free(subpixel_cov);
      return NULL;
    }
  } else if (opts->color_count > 0 && !(opts->palette && opts->palette_count)) {
    quantize(bitmap, opts->color_count, opts->background_color, &myQuant,
             opts->color_space == AT_COLOR_SPACE_OKLAB, &cancel, &exp);
    if (myQuant)
      quantize_object_free(myQuant); /* currently not used */
    FATAL_THEN_RETURN();
    if (cancel.cancelled) {
      g_free(subpixel_cov);
      return NULL;
    }
  }

  /* A centerline is traced for every colour region separately, so an
     anti-aliased or photographic image, whose edges are a band of
     intermediate colours, produces a stray line along each of them rather
     than one line down the stroke (issue #350).  Colour reduction collapses
     those bands; when the caller asked for none, warn once and point at the
     options that do it.  The warning only hints -- a genuinely multi-colour
     drawing centerlined on purpose trips neither branch, having few colours,
     and setting either option silences it.  The count is taken after any
     snapping above, so -centerline-clean silences it precisely when that
     snapping brought the colours down to the threshold; an image still above
     it afterwards (issue #350) gets the hint, now pointing only at
     -color-count, since snapping has already been tried and was not enough. */
  if (opts->centerline && opts->color_count == 0 && !opts->snap_antialiasing) {
    unsigned int ncolours = count_colours_capped(bitmap, CENTERLINE_COLOUR_HINT, &cancel);
    if (cancel.cancelled) {
      g_free(subpixel_cov);
      return NULL;
    }
    if (ncolours > CENTERLINE_COLOUR_HINT) {
      gchar *msg =
          opts->centerline_clean
              ? g_strdup_printf("-centerline-clean still leaves this image with more than %d "
                                "colours, so each colour region is traced separately; use "
                                "-color-count 2 to trace a single centreline",
                                CENTERLINE_COLOUR_HINT)
              : g_strdup_printf("-centerline traces each colour region separately, and this image "
                                "has more than %d colours, so anti-aliased edges become extra "
                                "lines; use -color-count 2 or -snap-antialiasing to trace a single "
                                "centreline",
                                CENTERLINE_COLOUR_HINT);
      at_exception_warning(&exp, msg);
      g_free(msg);
    }
  }

  if (opts->centerline) {
    if (opts->preserve_width) {
      /* Preserve line width prior to thinning.  The width is measured to
         the background, which is white unless the options say otherwise,
         as for the thinning below (#475).  */
      dist_map = new_distance_map(bitmap, opts->background_color, /*padded= */ TRUE, &cancel, &exp);
      dist = &dist_map;
      FATAL_THEN_CLEANUP_DIST();
    }
    /* Hereafter, dist is allocated. dist must be freed if
       the execution is canceled or exception is raised;
       use FATAL_THEN_CLEANUP_DIST. */
    /* The CAT method (below) works from the untouched outline, so only the
       Rosenfeld method thins the bitmap here (issue #350). */
    if (opts->centerline_method == AT_CENTERLINE_ROSENFELD) {
      if (!cancel.cancelled)
        thin_image(bitmap, opts->background_color, &cancel, &exp);
      FATAL_THEN_CLEANUP_DIST()
      if (cancel.cancelled)
        goto cleanup_dist;
    }
  }

  /* Hereafter, pixels is allocated. pixels must be freed if
     the execution is canceled; use CANCEL_THEN_CLEANUP_PIXELS. */
  if (opts->centerline) {
    /* Both methods treat the background as white when none is given, so the
       white canvas is not itself traced as a stroke. */
    at_color white = {0xff, 0xff, 0xff};
    at_color *background_color = opts->background_color ? opts->background_color : &white;
    if (opts->centerline_method == AT_CENTERLINE_CAT)
      pixels = find_centerline_pixels_cat(bitmap, background_color, notify_progress, progress_data,
                                          ask_cancel, &cancel, &exp);
    else
      pixels = find_centerline_pixels(bitmap, *background_color, notify_progress, progress_data,
                                      ask_cancel, &cancel, &exp);
  } else
    pixels = find_outline_pixels(bitmap, opts->background_color, notify_progress, progress_data,
                                 ask_cancel, &cancel, &exp);
  FATAL_THEN_CLEANUP_DIST();
  CANCEL_THEN_CLEANUP_DIST();

  splines = g_new(at_splines_type, 1);
  *splines =
      fitted_splines(pixels, opts, dist, image_header.width, image_header.height, subpixel_cov,
                     &exp, notify_progress, progress_data, ask_cancel, &cancel);
  FATAL_THEN_CLEANUP_PIXELS();
  CANCEL_THEN_CLEANUP_PIXELS();

  /* Give the gradient region's outline its gradient fill (#440).  */
  if (region_gradient != NULL)
    attach_region_gradient(splines, &region_marker, region_gradient);

  if (notify_progress)
    notify_progress(1.0, progress_data);

cleanup_pixels:
  free_pixel_outline_list(&pixels);
cleanup_dist:
  if (dist)
    free_distance_map(dist);
  if (region_gradient != NULL) {
    g_free(region_gradient->stops);
    g_free(region_gradient);
  }
  g_free(subpixel_cov);
  return splines;
#undef CANCELP
#undef FATALP
#undef FREE_SPLINE
#undef CANCEL_THEN_CLEANUP_DIST
#undef CANCEL_THEN_CLEANUP_PIXELS

#undef FATAL_THEN_RETURN
#undef FATAL_THEN_CLEANUP_DIST
#undef FATAL_THEN_CLEANUP_PIXELS
}

/* An RGB copy of the one-plane BITMAP.  */
static at_bitmap *rgb_copy(const at_bitmap *bitmap, cancel_hook *cancel)
{
  unsigned int width = at_bitmap_get_width(bitmap), height = at_bitmap_get_height(bitmap);
  gsize n = (gsize)width * height, i;
  at_bitmap *rgb;

  /* The copy of a big bitmap takes seconds: let the client cancel it.  */
  if (cancel_requested(cancel))
    return NULL;
  rgb = at_bitmap_new(width, height, 3);
  for (i = 0; i < n; i++) {
    if (i % STEPS_PER_CANCEL_CHECK == STEPS_PER_CANCEL_CHECK - 1 && cancel_requested(cancel)) {
      at_bitmap_free(rgb);
      return NULL;
    }
    memset(rgb->bitmap + 3 * i, bitmap->bitmap[i], 3);
  }
  return rgb;
}

/* A cancellable deep copy of BITMAP's pixels, for the -refine snapshot of the
   untouched input (issue #354).  A big image is slow to copy and can be large,
   so -- like rgb_copy() -- this checks CANCEL before allocating and while
   copying, and returns NULL if the client cancels (the caller then checks
   was_cancelled()) or the allocation fails, rather than doing the work after a
   cancel has already been asked for. */
static at_bitmap *refine_snapshot(const at_bitmap *bitmap, cancel_hook *cancel)
{
  unsigned width = at_bitmap_get_width(bitmap), height = at_bitmap_get_height(bitmap);
  unsigned planes = at_bitmap_get_planes(bitmap);
  gsize rowbytes = (gsize)width * planes;
  unsigned step = rows_per_cancel_check(width);
  at_bitmap *copy;

  if (cancel_requested(cancel))
    return NULL;
  copy = at_bitmap_new(width, height, planes);
  for (unsigned y = 0; y < height; y++) {
    if (y && y % step == 0 && cancel_requested(cancel)) {
      at_bitmap_free(copy);
      return NULL;
    }
    memcpy(copy->bitmap + (gsize)y * rowbytes, bitmap->bitmap + (gsize)y * rowbytes, rowbytes);
  }
  return copy;
}

/* The tail of the progress range reserved for the refinement pass, so a client
   watching notify_progress does not sit at 1.0 through it (issue #354). */
#define REFINE_PROGRESS 0.9f

/* Scale a child pass's [0,1] progress into a sub-range [lo,hi] of the whole. */
typedef struct {
  at_progress_func notify;
  gpointer data;
  gfloat lo, hi;
} progress_range;

static void ranged_progress(gfloat fraction, gpointer data)
{
  progress_range *r = data;
  r->notify(r->lo + (r->hi - r->lo) * fraction, r->data);
}

/* at_splines_new_full modifies its argument BITMAP when snap_antialiased,
   despeckle, quantize and/or thin_image are invoked, except as below. */
at_splines_type *at_splines_new_full(at_bitmap *bitmap, at_fitting_opts_type *opts,
                                     at_msg_func msg_func, gpointer msg_data,
                                     at_progress_func notify_progress, gpointer progress_data,
                                     at_testcancel_func test_cancel, gpointer testcancel_data)
{
  const at_color *bg = opts->background_color;
  cancel_hook cancel = {test_cancel, testcancel_data, FALSE, 0};
  at_bitmap *rgb;
  at_splines_type *splines;

  /* -refine compares the rendered result against the untouched input, but the
     tracing passes mutate BITMAP in place, so snapshot it first (issue #354).
     Only snapshot when refinement can actually run: refine_available() is false
     in a build without cairo, where the copy would be pure overhead.  The
     snapshot is cancellable, so an already-cancelled request does no work. */
  gboolean refining = opts->refine && bitmap->bitmap != NULL && refine_available();
  at_bitmap *refine_orig = NULL;
  if (refining) {
    refine_orig = refine_snapshot(bitmap, &cancel);
    if (refine_orig == NULL) {
      if (was_cancelled(&cancel))
        return NULL;
      refining = FALSE; /* allocation failed: trace without refining */
    }
  }

  /* Reserve the tail of the progress range for refinement, so tracing reports
     up to REFINE_PROGRESS and the refiner carries it the rest of the way. */
  progress_range trace_range = {notify_progress, progress_data, 0.0f, REFINE_PROGRESS};
  at_progress_func trace_notify = notify_progress;
  gpointer trace_data = progress_data;
  if (refining && notify_progress) {
    trace_notify = ranged_progress;
    trace_data = &trace_range;
  }

  /* No pixel of a grey bitmap equals a background colour that isn't grey,
     but each pass reduced such a colour to a grey of its own: the red
     channel, the luminance, or nothing at all (issue #421).  Trace an RGB
     copy instead, so that the result is the same as for an RGB image of
     the same pixels.  The client's bitmap is then left as it was.  */
  if (!(bg && at_bitmap_get_planes(bitmap) == 1 && (bg->r != bg->g || bg->g != bg->b)) ||
      bitmap->bitmap == NULL) {
    splines = trace_bitmap(bitmap, opts, msg_func, msg_data, trace_notify, trace_data, test_cancel,
                           testcancel_data);
  } else {
    /* A cancel during the copy is final, as in trace_bitmap() (issue #407).  */
    rgb = rgb_copy(bitmap, &cancel);
    if (rgb == NULL) {
      if (refine_orig)
        at_bitmap_free(refine_orig);
      return NULL;
    }
    splines = trace_bitmap(rgb, opts, msg_func, msg_data, trace_notify, trace_data, test_cancel,
                           testcancel_data);
    at_bitmap_free(rgb);
  }

  /* The refinement pass: last, so it polishes the final node set (after any
     -simplify).  It only moves control points, keeps the node count, and
     reverts itself if it would not improve the rendered result.  It can be
     long, so it honours the client's cancel through the same remembered hook
     as the rest of the trace: on cancel it returns TRUE and we discard the
     splines and report cancellation with NULL (issues #372, #407). */
  if (splines && refine_orig) {
    refine_opts ro;
    refine_opts_default(&ro);
    progress_range refine_range = {notify_progress, progress_data, REFINE_PROGRESS, 1.0f};
    gboolean cancelled = refine_splines(splines, refine_orig, &ro, remembered_cancel, &cancel,
                                        notify_progress ? ranged_progress : NULL,
                                        notify_progress ? &refine_range : NULL);
    /* Honour cancellation even when refinement was skipped: refine_splines()
       returns FALSE without polling for a centerline, a gradient or arc fill,
       or a degenerate array, so poll once here so a cancel requested around
       that still yields the documented NULL (issues #372, #407). */
    if (cancelled || cancel_requested(&cancel)) {
      at_splines_free(splines);
      at_bitmap_free(refine_orig);
      return NULL;
    }
  }
  if (refine_orig)
    at_bitmap_free(refine_orig);
  /* Tracing was scaled to end at REFINE_PROGRESS when refining, so deliver the
     final 1.0 here -- the refiner reports it only when it has iterations to
     run, not when it is a no-op, and the client must still reach 100%. */
  if (refining && notify_progress && splines)
    notify_progress(1.0f, progress_data);
  return splines;
}

/* at_splines_write, returning the writer's status: 0 for success.  */
static int write_splines(at_spline_writer *writer, FILE *writeto, gchar *file_name,
                         at_output_opts_type *opts, at_splines_type *splines, at_msg_func msg_func,
                         gpointer msg_data)
{
  int status;
  gboolean new_opts = FALSE;
  int llx, lly, urx, ury;
  llx = 0;
  lly = 0;
  urx = splines->width;
  ury = splines->height;

  if (!file_name)
    file_name = "";

  if (opts == NULL) {
    new_opts = TRUE;
    opts = at_output_opts_new();
  }

  /* The writers format numbers with printf(), which must produce a decimal
     point whatever the caller's locale says.  Switch LC_NUMERIC to "C" for
     the duration of the write only: a library must not leave its host's
     locale changed.  */
  g_autofree gchar *saved_locale = g_strdup(setlocale(LC_NUMERIC, NULL));
  setlocale(LC_NUMERIC, "C");
  /* A writer that cannot read an arc spline (every one but SVG) is handed a
     copy with each arc flattened to cubic Beziers, so it sees only the
     shapes it understands (issue #349).  The copy shares gradients with the
     original and is freed with free_flattened_arcs(). */
  if (!writer->handles_arcs && spline_list_array_has_arcs(*splines)) {
    at_splines_type flat = flatten_arcs(*splines);
    status = (*writer->func)(writeto, file_name, llx, lly, urx, ury, opts, flat, msg_func, msg_data,
                             writer->data);
    free_flattened_arcs(&flat);
  } else {
    status = (*writer->func)(writeto, file_name, llx, lly, urx, ury, opts, *splines, msg_func,
                             msg_data, writer->data);
  }
  if (saved_locale)
    setlocale(LC_NUMERIC, saved_locale);

  if (new_opts)
    at_output_opts_free(opts);
  return status;
}

void at_splines_write(at_spline_writer *writer, FILE *writeto, gchar *file_name,
                      at_output_opts_type *opts, at_splines_type *splines, at_msg_func msg_func,
                      gpointer msg_data)
{
  write_splines(writer, writeto, file_name, opts, splines, msg_func, msg_data);
}

/* The functions with a GError (issue #345) call the ones without, with
   these callbacks in place of the client's.  The old functions are left
   as they were, so that their clients see no change.  */

typedef struct {
  at_msg_func msg_func;
  gpointer msg_data;
  GError *error; /* From the first fatal message.  */
  at_testcancel_func test_cancel;
  gpointer testcancel_data;
  gboolean cancelled; /* Whether test_cancel ever returned TRUE.  */
} error_catcher;

/* Pass warnings on to the client, and keep the first fatal message as the
   error, with the code its reporter gave it.  The client doesn't get the
   fatal messages: it gets the error.  */
static void catch_messages(const gchar *msg, at_msg_type msg_type, gpointer data)
{
  error_catcher *catcher = data;

  if (msg_type == AT_MSG_FATAL) {
    if (catcher->error == NULL)
      catcher->error = g_error_new_literal(AT_ERROR, at_exception_current_code(), msg ? msg : "");
  } else if (catcher->msg_func)
    catcher->msg_func(msg, msg_type, catcher->msg_data);
}

/* Ask the client, and remember whether it ever said TRUE.  */
static gboolean catch_cancel(gpointer data)
{
  error_catcher *catcher = data;

  if (catcher->test_cancel(catcher->testcancel_data)) {
    catcher->cancelled = TRUE;
    return TRUE;
  }
  return FALSE;
}

at_bitmap *at_bitmap_read_with_error(at_bitmap_reader *reader, gchar *filename,
                                     at_input_opts_type *opts, at_msg_func msg_func,
                                     gpointer msg_data, GError **error)
{
  error_catcher catcher = {msg_func, msg_data, NULL, NULL, NULL, FALSE};
  at_bitmap *bitmap;

  g_return_val_if_fail(error == NULL || *error == NULL, NULL);
  bitmap = at_bitmap_read(reader, filename, opts, catch_messages, &catcher);
  /* at_bitmap_read returns NULL exactly when there was a fatal message.  */
  if (catcher.error)
    g_propagate_error(error, catcher.error);
  return bitmap;
}

at_splines_type *at_splines_trace(at_bitmap *bitmap, at_fitting_opts_type *opts,
                                  at_msg_func msg_func, gpointer msg_data,
                                  at_progress_func notify_progress, gpointer progress_data,
                                  at_testcancel_func test_cancel, gpointer testcancel_data,
                                  GError **error)
{
  error_catcher catcher = {msg_func, msg_data, NULL, test_cancel, testcancel_data, FALSE};
  at_splines_type *splines;

  g_return_val_if_fail(error == NULL || *error == NULL, NULL);
  splines = at_splines_new_full(bitmap, opts, catch_messages, &catcher, notify_progress,
                                progress_data, test_cancel ? catch_cancel : NULL, &catcher);
  if (splines != NULL) {
    /* A fatal message always makes it return NULL, but be safe.  */
    g_clear_error(&catcher.error);
    return splines;
  }
  /* A fatal error wins over a cancel at the same time.  */
  if (catcher.error)
    g_propagate_error(error, catcher.error);
  else if (catcher.cancelled)
    g_set_error_literal(error, AT_ERROR, AT_ERROR_CANCELLED, _("Tracing was cancelled"));
  else
    g_set_error_literal(error, AT_ERROR, AT_ERROR_FAILED, _("Tracing failed"));
  return NULL;
}

/* Set ERROR for a failed write of FILE_NAME, which may be NULL or empty,
   for the REASON, which may be NULL.  Whole sentences, so that they can be
   translated.  */
static void set_write_error(GError **error, const gchar *file_name, const gchar *reason)
{
  gboolean named = file_name != NULL && *file_name != '\0';

  if (named && reason)
    g_set_error(error, AT_ERROR, AT_ERROR_FAILED, _("Writing %s failed: %s"), file_name, reason);
  else if (named)
    g_set_error(error, AT_ERROR, AT_ERROR_FAILED, _("Writing %s failed"), file_name);
  else if (reason)
    g_set_error(error, AT_ERROR, AT_ERROR_FAILED, _("Writing the output failed: %s"), reason);
  else
    g_set_error_literal(error, AT_ERROR, AT_ERROR_FAILED, _("Writing the output failed"));
}

gboolean at_splines_write_with_error(at_spline_writer *writer, FILE *writeto, gchar *file_name,
                                     at_output_opts_type *opts, at_splines_type *splines,
                                     at_msg_func msg_func, gpointer msg_data, GError **error)
{
  error_catcher catcher = {msg_func, msg_data, NULL, NULL, NULL, FALSE};
  gboolean had_error;
  int status;

  g_return_val_if_fail(error == NULL || *error == NULL, FALSE);
  /* Only a failure of this write counts, not one the stream already had.  */
  had_error = ferror(writeto) != 0;
  status = write_splines(writer, writeto, file_name, opts, splines, catch_messages, &catcher);
  if (catcher.error) {
    g_propagate_error(error, catcher.error);
    return FALSE;
  }
  if (status != 0) {
    set_write_error(error, file_name, NULL);
    return FALSE;
  }
  if (!had_error) {
    gboolean failed = fflush(writeto) != 0;
    int saved_errno = errno;
    if (failed || ferror(writeto)) {
      set_write_error(error, file_name, failed ? g_strerror(saved_errno) : NULL);
      return FALSE;
    }
  }
  return TRUE;
}

void at_splines_free(at_splines_type *splines)
{
  free_spline_list_array(splines);
  if (splines->background_color)
    at_color_free(splines->background_color);
  g_free(splines);
}

/* --- Reading a trace result without the struct layout (issue #566) --------- */

/* The outline at OUTLINE, or NULL if SPLINES is NULL or OUTLINE is past its
   end.  Callers above have already rejected a NULL SPLINES with g_critical. */
static const at_spline_list_type *at_output_at(const at_splines_type *splines, unsigned outline)
{
  if (splines == NULL || outline >= splines->length)
    return NULL;
  return &splines->data[outline];
}

void at_splines_get_size(const at_splines_type *splines, unsigned int *width, unsigned int *height)
{
  g_return_if_fail(splines != NULL);
  if (width)
    *width = splines->width;
  if (height)
    *height = splines->height;
}

gboolean at_splines_is_centerline(const at_splines_type *splines)
{
  g_return_val_if_fail(splines != NULL, FALSE);
  return splines->centerline;
}

unsigned at_splines_output_count(const at_splines_type *splines)
{
  g_return_val_if_fail(splines != NULL, 0);
  return splines->length;
}

gboolean at_splines_is_preserve_width(const at_splines_type *splines)
{
  g_return_val_if_fail(splines != NULL, FALSE);
  return splines->preserve_width;
}

gfloat at_splines_width_weight_factor(const at_splines_type *splines)
{
  g_return_val_if_fail(splines != NULL, 0.0f);
  return splines->width_weight_factor;
}

const at_color *at_splines_background_color(const at_splines_type *splines)
{
  g_return_val_if_fail(splines != NULL, NULL);
  return splines->background_color;
}

at_color at_splines_output_color(const at_splines_type *splines, unsigned outline)
{
  at_color zero = {0, 0, 0};
  const at_spline_list_type *o;

  g_return_val_if_fail(splines != NULL, zero);
  o = at_output_at(splines, outline);
  return o ? o->color : zero;
}

gboolean at_splines_output_is_open(const at_splines_type *splines, unsigned outline)
{
  const at_spline_list_type *o;

  g_return_val_if_fail(splines != NULL, FALSE);
  o = at_output_at(splines, outline);
  return o ? o->open : FALSE;
}

gboolean at_splines_output_is_clockwise(const at_splines_type *splines, unsigned outline)
{
  const at_spline_list_type *o;

  g_return_val_if_fail(splines != NULL, FALSE);
  o = at_output_at(splines, outline);
  return o ? o->clockwise : FALSE;
}

unsigned at_splines_spline_count(const at_splines_type *splines, unsigned outline)
{
  const at_spline_list_type *o;

  g_return_val_if_fail(splines != NULL, 0);
  o = at_output_at(splines, outline);
  return o ? o->length : 0;
}

at_polynomial_degree at_splines_spline_degree(const at_splines_type *splines, unsigned outline,
                                              unsigned spline)
{
  const at_spline_list_type *o;

  g_return_val_if_fail(splines != NULL, 0);
  o = at_output_at(splines, outline);
  if (o == NULL || spline >= o->length)
    return 0;
  return o->data[spline].degree;
}

at_real_coord at_splines_spline_point(const at_splines_type *splines, unsigned outline,
                                      unsigned spline, unsigned point)
{
  at_real_coord zero = {0.0f, 0.0f, 0.0f};
  const at_spline_list_type *o;

  g_return_val_if_fail(splines != NULL, zero);
  o = at_output_at(splines, outline);
  if (o == NULL || spline >= o->length || point >= 4)
    return zero;
  return o->data[spline].v[point];
}

/* --- Zero-copy read-back view (issue #574, stage 2) ------------------------
 *
 * at_splines_spline_point() above copies one control point per call, so a
 * client that walks every point of a large trace pays a function call per
 * point.  These hand back a borrowed, read-only pointer to an outline's own
 * contiguous spline array (and, separately, to its gradient fill), so a client
 * iterates in a tight loop with no per-point call and no copy.
 *
 * The pointer is owned by SPLINES and is valid until at_splines_free().  The
 * client must not modify or free it.  Reading through it uses the at_spline_type
 * and at_gradient value types (and at_real_coord, at_color), so the plan to make
 * the public structs opaque (#574) keeps those small leaf value types public and
 * layout-frozen, and makes only the *container* structs (at_splines_type,
 * at_spline_list_type) opaque -- which these accessors already hide. */

/* The outline's array of COUNT splines, or NULL with *COUNT 0 when OUTLINE is
   out of range or the outline is empty.  COUNT may be NULL. */
const at_spline_type *at_splines_spline_array(const at_splines_type *splines, unsigned outline,
                                              unsigned *count)
{
  const at_spline_list_type *o;

  if (count)
    *count = 0;
  g_return_val_if_fail(splines != NULL, NULL);
  o = at_output_at(splines, outline);
  if (o == NULL || o->length == 0)
    return NULL;
  if (count)
    *count = o->length;
  return o->data;
}

/* The gradient fill of OUTLINE, or NULL when the outline is filled with a flat
   colour (at_splines_output_color) or OUTLINE is out of range.  The #440 writers
   read it to emit a gradient; #566 exposed no way to see it. */
const at_gradient *at_splines_output_gradient(const at_splines_type *splines, unsigned outline)
{
  const at_spline_list_type *o;

  g_return_val_if_fail(splines != NULL, NULL);
  o = at_output_at(splines, outline);
  return o ? o->gradient : NULL;
}

const char *at_version(gboolean long_format)
{
  if (long_format)
    return "AutoTrace version " AUTOTRACE_VERSION;

  return AUTOTRACE_VERSION;
}

const char *at_home_site(void)
{
  return AUTOTRACE_WEB;
}

void autotrace_init(void)
{
  static int initialized = 0;
  if (!initialized) {
#ifdef ENABLE_NLS
    /* Only register our message catalogue.  Selecting the locale is the
       host program's decision, not the library's.  */
    bindtextdomain(PACKAGE, LOCALEDIR);
#endif /* Def: ENABLE_NLS */

    /* Initialize subsystems */
    at_input_init();
    at_output_init();
    at_module_init();

    initialized = 1;
  }
}

const char *at_fitting_opts_doc_func(char *string)
{
  return _(string);
}
