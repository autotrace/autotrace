/*
 * SPDX-FileCopyrightText: © 2026 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* Unit test for the layout-independent C accessors (issues #566 and #574), run
   by "make check" via tests/other-accessors/run.  It builds a bitmap with
   at_bitmap_new_from_data(), traces it, and walks the result with the
   at_splines_* accessor functions, checking each value against the AT_SPLINE_*
   macros that read the struct members directly -- so the accessors are proven
   to return exactly what a layout-dependent client would read.  The zero-copy
   view accessors (#574 stage 2, at_splines_spline_array / _output_gradient) are
   checked the same way: the borrowed array must be the outline's own data and
   carry the same count and points as the per-point accessor.  It also checks
   that at_bitmap_new_from_data() copies its input (the source buffer is freed
   before tracing) and that out-of-range indices return zeroed values (or
   NULL/0 for the view accessors) rather than crashing.

   For the fitting-option accessors (#574) it sets each tunable through its
   setter and checks that the getter and the struct member both report the new
   value, and that the background_color and palette accessors copy their input,
   free the previous value on overwrite and clear it when given NULL.  It does
   the same for the at_output_opts_type and at_input_opts_type accessors and
   checks that the at_color per-component getters return the struct members.  It
   needs no input files. */

#include "autotrace.h"
#include "output.h"
/* A white-box test: it checks each accessor against the struct member it reads,
   so it needs the member layout from the private header (the public structs are
   opaque, issue #574). */
#include "autotrace-private.h"

#include <glib.h>
#include <string.h>

int main(void)
{
  int rc = 0;

  autotrace_init();

  /* A black square on a white ground: a handful of outlines and splines. */
  unsigned int W = 60, H = 60;
  unsigned char *px = g_malloc((gsize)W * H * 3);
  memset(px, 0xff, (gsize)W * H * 3);
  for (int y = 10; y < 50; y++)
    for (int x = 10; x < 50; x++) {
      unsigned char *p = px + (((gsize)y * W) + x) * 3;
      p[0] = p[1] = p[2] = 0;
    }

  at_bitmap *bm = at_bitmap_new_from_data(W, H, 3, px);
  memset(px, 0x7f, (gsize)W * H * 3); /* scribble on the source: must be copied */
  g_free(px);
  if (bm == NULL) {
    g_printerr("at_bitmap_new_from_data returned NULL\n");
    return 1;
  }
  if (at_bitmap_get_width(bm) != W || at_bitmap_get_height(bm) != H ||
      at_bitmap_get_planes(bm) != 3) {
    g_printerr("bitmap dimensions wrong after new_from_data\n");
    return 1;
  }
  /* The raw-buffer accessor (#574): non-NULL, stable across calls, and holding
     the copied pixels -- the white background at byte 0, the black square at
     the centre -- proving it hands back the live buffer, not a copy. */
  unsigned char *bits = at_bitmap_get_bits(bm);
  if (bits == NULL || at_bitmap_get_bits(bm) != bits || bits[0] != 0xff ||
      bits[(((gsize)30 * W) + 30) * 3] != 0x00) {
    g_printerr("at_bitmap_get_bits returned the wrong buffer\n");
    return 1;
  }

  /* Degenerate or unsupported inputs must be rejected, not crash.  (A small
     stack buffer, since px has been freed above.) */
  unsigned char probe[3] = {0, 0, 0};
  if (at_bitmap_new_from_data(1, 1, 3, NULL) != NULL ||
      at_bitmap_new_from_data(0, 0, 3, probe) != NULL ||
      at_bitmap_new_from_data(1, 1, 2, probe) != NULL ||
      at_bitmap_new_from_data(1, 1, 4, probe) != NULL ||
      /* Over the 2^24 (16777216) dimension cap: rejected before the size is
         computed, so the tiny probe buffer is never read (issue #558). */
      at_bitmap_new_from_data(16777217, 1, 3, probe) != NULL ||
      at_bitmap_new_from_data(1, 16777217, 3, probe) != NULL) {
    g_printerr("at_bitmap_new_from_data accepted a bad request\n");
    return 1;
  }

  /* at_bitmap_new() must return NULL (not an empty, non-NULL bitmap) for
     oversized dimensions, per its documented contract (issue #558). */
  if (at_bitmap_new(16777217, 1, 1) != NULL || at_bitmap_new(1, 16777217, 1) != NULL) {
    g_printerr("at_bitmap_new accepted an oversized request\n");
    return 1;
  }

  at_fitting_opts_type *opts = at_fitting_opts_new();
  at_splines_type *sp = at_splines_new(bm, opts, NULL, NULL);
  if (sp == NULL) {
    g_printerr("at_splines_new returned NULL\n");
    return 1;
  }

  /* Result-level accessors versus the struct. */
  if (at_splines_output_count(sp) != AT_SPLINE_LIST_ARRAY_LENGTH(sp)) {
    g_printerr("output_count disagrees with the macro\n");
    rc = 1;
  }
  unsigned int gw = 0, gh = 0;
  at_splines_get_size(sp, &gw, &gh);
  if (gw != sp->width || gh != sp->height) {
    g_printerr("get_size disagrees with the struct\n");
    rc = 1;
  }
  if (at_splines_is_centerline(sp) != sp->centerline) {
    g_printerr("is_centerline disagrees with the struct\n");
    rc = 1;
  }
  /* The remaining result-level members (#574): both read the same field, so an
     exact comparison is right, and the background colour is a borrowed pointer. */
  if (at_splines_is_preserve_width(sp) != sp->preserve_width ||
      at_splines_width_weight_factor(sp) != sp->width_weight_factor ||
      at_splines_background_color(sp) != sp->background_color) {
    g_printerr("preserve_width/width_weight_factor/background_color disagrees with the struct\n");
    rc = 1;
  }
  /* A NULL width/height out-parameter must be tolerated. */
  at_splines_get_size(sp, NULL, NULL);

  if (at_splines_output_count(sp) == 0) {
    g_printerr("the trace produced no outlines\n");
    rc = 1;
  }

  for (unsigned i = 0; i < at_splines_output_count(sp); i++) {
    at_spline_list_type *lst = AT_SPLINE_LIST_ARRAY_ELT(sp, i);
    at_color ac = at_splines_output_color(sp, i), *mc = AT_SPLINE_LIST_COLOR(lst);

    if (at_splines_spline_count(sp, i) != AT_SPLINE_LIST_LENGTH(lst)) {
      g_printerr("spline_count disagrees at outline %u\n", i);
      rc = 1;
    }
    if (ac.r != mc->r || ac.g != mc->g || ac.b != mc->b) {
      g_printerr("output_color disagrees at outline %u\n", i);
      rc = 1;
    }
    if (at_splines_output_is_open(sp, i) != (gboolean)AT_SPLINE_LIST_IS_OPENED(lst)) {
      g_printerr("output_is_open disagrees at outline %u\n", i);
      rc = 1;
    }
    if (at_splines_output_is_clockwise(sp, i) != lst->clockwise) {
      g_printerr("output_is_clockwise disagrees at outline %u\n", i);
      rc = 1;
    }

    for (unsigned j = 0; j < at_splines_spline_count(sp, i); j++) {
      at_spline_type *s = AT_SPLINE_LIST_ELT(lst, j);

      if (at_splines_spline_degree(sp, i, j) != AT_SPLINE_DEGREE(s)) {
        g_printerr("spline_degree disagrees at %u/%u\n", i, j);
        rc = 1;
      }
      for (unsigned k = 0; k < 4; k++) {
        at_real_coord a = at_splines_spline_point(sp, i, j, k);
        if (a.x != s->v[k].x || a.y != s->v[k].y || a.z != s->v[k].z) {
          g_printerr("spline_point disagrees at %u/%u/%u\n", i, j, k);
          rc = 1;
        }
      }
    }

    /* Zero-copy view (#574 stage 2): the array it returns must have the same
       count as spline_count and the same points as the per-point accessor, and
       be the outline's own data (not a copy).  The gradient accessor must match
       the member (NULL on this flat trace). */
    unsigned vn = 999;
    const at_spline_type *va = at_splines_spline_array(sp, i, &vn);
    if (vn != at_splines_spline_count(sp, i) || va != lst->data) {
      g_printerr("spline_array disagrees at outline %u\n", i);
      rc = 1;
    }
    for (unsigned j = 0; va && j < vn; j++)
      for (unsigned k = 0; k < 4; k++) {
        at_real_coord a = at_splines_spline_point(sp, i, j, k);
        if (va[j].v[k].x != a.x || va[j].v[k].y != a.y || va[j].v[k].z != a.z ||
            va[j].degree != at_splines_spline_degree(sp, i, j)) {
          g_printerr("spline_array value disagrees at %u/%u/%u\n", i, j, k);
          rc = 1;
        }
      }
    if (at_splines_output_gradient(sp, i) != lst->gradient) {
      g_printerr("output_gradient disagrees at outline %u\n", i);
      rc = 1;
    }
  }

  /* Out-of-range indices return zeroed values, not a crash. */
  at_real_coord oob = at_splines_spline_point(sp, 9999, 9999, 9);
  if (oob.x != 0.0f || oob.y != 0.0f || oob.z != 0.0f || at_splines_spline_count(sp, 9999) != 0 ||
      at_splines_spline_degree(sp, 9999, 0) != 0 || at_splines_output_is_open(sp, 9999) != FALSE) {
    g_printerr("out-of-range access did not return a zeroed value\n");
    rc = 1;
  }

  /* The view accessors (#574 stage 2) reject an out-of-range outline the same
     way: NULL with *count 0, and a NULL count out-parameter is tolerated. */
  unsigned oobn = 999;
  if (at_splines_spline_array(sp, 9999, &oobn) != NULL || oobn != 0 ||
      at_splines_spline_array(sp, 9999, NULL) != NULL ||
      at_splines_output_gradient(sp, 9999) != NULL) {
    g_printerr("out-of-range view access did not return NULL/0\n");
    rc = 1;
  }

  at_splines_free(sp);

  /* Fitting-option accessors (#574).  Each setter must store exactly what a
     member assignment would, so set a distinct value through the setter and
     check that both the getter and the struct member report it.  The float
     values are all exactly representable, so they round-trip bit-for-bit and an
     exact comparison is correct. */
  at_fitting_opts_type *fo = at_fitting_opts_new();

#define CK(field, val)                                                                             \
  do {                                                                                             \
    at_fitting_opts_set_##field(fo, (val));                                                        \
    if (at_fitting_opts_get_##field(fo) != (val) || fo->field != (val)) {                          \
      g_printerr("fitting-opts accessor round-trip failed: %s\n", #field);                         \
      rc = 1;                                                                                      \
    }                                                                                              \
  } while (0)

  CK(charcode, 65u);
  CK(color_count, 8u);
  CK(corner_surround, 5u);
  CK(filter_iterations, 7u);
  CK(tangent_surround, 2u);
  CK(despeckle_level, 3u);
  CK(adaptive_threshold_window, 17u);
  CK(watershed_detail, 200u);
  CK(watershed_min_area, 9u);
  CK(corner_always_threshold, 55.0f);
  CK(corner_threshold, 95.0f);
  CK(error_threshold, 1.5f);
  CK(line_reversion_threshold, 0.0625f);
  CK(line_threshold, 1.25f);
  CK(despeckle_tightness, 3.5f);
  CK(noise_removal, 0.875f);
  CK(smoothness, 2.0f);
  CK(width_weight_factor, 0.5f);
  CK(adaptive_threshold_sensitivity, 12.0f);
  CK(simplify_tolerance, 0.75f);
  CK(remove_adjacent_corners, TRUE);
  CK(centerline, TRUE);
  CK(centerline_clean, TRUE);
  CK(preserve_width, TRUE);
  CK(snap_antialiasing, TRUE);
  CK(keep_knees, TRUE);
  CK(subpixel_edges, TRUE);
  CK(restore_corners, TRUE);
  CK(gradients, TRUE);
  CK(recognize_lines, TRUE);
  CK(recognize_arcs, TRUE);
  CK(adaptive_threshold, TRUE);
  CK(watershed, TRUE);
  CK(deblock, TRUE);
  CK(refine, TRUE);
  CK(centerline_method, AT_CENTERLINE_CAT);
  CK(color_space, AT_COLOR_SPACE_OKLAB);
#undef CK

  /* background_color: the setter deep-copies, so a freed or stack source stays
     valid; overwriting frees the previous (valgrind checks); NULL clears. */
  at_color *bc = at_color_new(1, 2, 3);
  at_fitting_opts_set_background_color(fo, bc);
  const at_color *gbc = at_fitting_opts_get_background_color(fo);
  if (gbc == NULL || gbc == bc || gbc != fo->background_color || gbc->r != 1 || gbc->g != 2 ||
      gbc->b != 3) {
    g_printerr("background_color accessor failed\n");
    rc = 1;
  }
  at_color_free(bc);
  at_color *bc2 = at_color_new(9, 9, 9);
  at_fitting_opts_set_background_color(fo, bc2); /* must free the previous copy */
  at_color_free(bc2);
  at_fitting_opts_set_background_color(fo, NULL);
  if (at_fitting_opts_get_background_color(fo) != NULL) {
    g_printerr("background_color not cleared by NULL\n");
    rc = 1;
  }

  /* palette: the setter copies the array; get reports the count; overwriting
     frees the previous; NULL or a zero count clears. */
  at_color pal[3] = {{10, 20, 30}, {40, 50, 60}, {70, 80, 90}};
  at_fitting_opts_set_palette(fo, pal, 3);
  unsigned int pc = 0;
  const at_color *gp = at_fitting_opts_get_palette(fo, &pc);
  if (gp == NULL || gp == pal || gp != fo->palette || pc != 3 || fo->palette_count != 3 ||
      gp[1].r != 40 || gp[1].g != 50 || gp[1].b != 60) {
    g_printerr("palette accessor failed\n");
    rc = 1;
  }
  (void)at_fitting_opts_get_palette(fo, NULL); /* NULL count tolerated */
  at_fitting_opts_set_palette(fo, pal, 1);     /* overwrite frees the previous */
  at_fitting_opts_set_palette(fo, NULL, 0);    /* clear */
  if (at_fitting_opts_get_palette(fo, &pc) != NULL || pc != 0) {
    g_printerr("palette not cleared\n");
    rc = 1;
  }

  /* Aliasing: feeding a getter's borrowed result straight back into the setter
     must copy before freeing the previous value, not use-after-free (#574
     review).  valgrind/ASan proves there is no freed read; the value must also
     survive intact. */
  at_color *abc = at_color_new(5, 6, 7);
  at_fitting_opts_set_background_color(fo, abc);
  at_color_free(abc);
  at_fitting_opts_set_background_color(fo, at_fitting_opts_get_background_color(fo));
  const at_color *rbc = at_fitting_opts_get_background_color(fo);
  if (rbc == NULL || rbc->r != 5 || rbc->g != 6 || rbc->b != 7) {
    g_printerr("background_color aliased round-trip corrupted the value\n");
    rc = 1;
  }

  at_color apal[2] = {{11, 22, 33}, {44, 55, 66}};
  at_fitting_opts_set_palette(fo, apal, 2);
  at_fitting_opts_set_palette(fo, at_fitting_opts_get_palette(fo, NULL), 2);
  unsigned int rc2 = 0;
  const at_color *rpal = at_fitting_opts_get_palette(fo, &rc2);
  if (rpal == NULL || rc2 != 2 || rpal[0].r != 11 || rpal[0].g != 22 || rpal[0].b != 33 ||
      rpal[1].r != 44 || rpal[1].g != 55 || rpal[1].b != 66) {
    g_printerr("palette aliased round-trip corrupted the value\n");
    rc = 1;
  }

  at_fitting_opts_free(fo);

  /* Output-option accessors (#574).  Every option is a scalar, so the same
     round-trip check applies: set a distinct value, then require the getter and
     the struct member to agree.  The floats are exactly representable. */
  at_output_opts_type *oo = at_output_opts_new();

#define CKO(field, val)                                                                            \
  do {                                                                                             \
    at_output_opts_set_##field(oo, (val));                                                         \
    if (at_output_opts_get_##field(oo) != (val) || oo->field != (val)) {                           \
      g_printerr("output-opts accessor round-trip failed: %s\n", #field);                          \
      rc = 1;                                                                                      \
    }                                                                                              \
  } while (0)

  CKO(dpi, 300);
  CKO(svg_separate_paths, TRUE);
  CKO(new_width, 128.0f);
  CKO(new_height, 256.0f);
  CKO(unit, AT_UNIT_MM);
  CKO(compress, TRUE);
  CKO(dxf_splines, TRUE);
#undef CKO

  at_output_opts_free(oo);

  /* Input-option accessors (#574): charcode is a scalar; background_color owns
     heap memory and must deep-copy, free the previous on overwrite, clear on
     NULL and survive an aliased getter-to-setter round-trip. */
  at_input_opts_type *io = at_input_opts_new();
  at_input_opts_set_charcode(io, 66u);
  if (at_input_opts_get_charcode(io) != 66u || io->charcode != 66u) {
    g_printerr("input-opts charcode accessor round-trip failed\n");
    rc = 1;
  }
  at_color *ibc = at_color_new(7, 8, 9);
  at_input_opts_set_background_color(io, ibc);
  const at_color *gibc = at_input_opts_get_background_color(io);
  if (gibc == NULL || gibc == ibc || gibc != io->background_color || gibc->r != 7 || gibc->g != 8 ||
      gibc->b != 9) {
    g_printerr("input-opts background_color accessor failed\n");
    rc = 1;
  }
  at_color_free(ibc);
  at_color *ibc2 = at_color_new(1, 1, 1);
  at_input_opts_set_background_color(io, ibc2); /* must free the previous copy */
  at_color_free(ibc2);
  at_input_opts_set_background_color(io, at_input_opts_get_background_color(io)); /* aliased */
  const at_color *ribc = at_input_opts_get_background_color(io);
  if (ribc == NULL || ribc->r != 1 || ribc->g != 1 || ribc->b != 1) {
    g_printerr("input-opts background_color aliased round-trip corrupted the value\n");
    rc = 1;
  }
  at_input_opts_set_background_color(io, NULL);
  if (at_input_opts_get_background_color(io) != NULL) {
    g_printerr("input-opts background_color not cleared by NULL\n");
    rc = 1;
  }
  at_input_opts_free(io);

  /* at_color per-component getters (#574): each must return the struct member. */
  at_color *col = at_color_new(12, 34, 56);
  if (at_color_get_r(col) != col->r || at_color_get_r(col) != 12 || at_color_get_g(col) != col->g ||
      at_color_get_g(col) != 34 || at_color_get_b(col) != col->b || at_color_get_b(col) != 56) {
    g_printerr("at_color component getter disagrees with the struct\n");
    rc = 1;
  }
  at_color_free(col);

  at_fitting_opts_free(opts);
  at_bitmap_free(bm);
  return rc;
}
