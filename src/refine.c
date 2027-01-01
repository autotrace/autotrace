/*
 * SPDX-FileCopyrightText: © 2027 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* refine.c: optional post-fit refinement of fitted Bezier control points
   against the input image (issue #354).  See refine.h for the contract.

   The method is DiffVG-style but numerical (no autodiff): render the fitted
   fills with cairo, measure the OKLab difference from the input, and move the
   control points down that gradient with Adam.  The gradient is estimated by
   forward differences; to keep it affordable, each probe re-renders only the
   small region a control point can affect, against a per-iteration full render
   cached once.  The render replicates output-svg.c exactly -- consecutive
   same-colour outlines form one compound path filled with the nonzero rule, so
   holes subtract -- because an optimiser will exploit any gap between the
   render it minimises and the one a viewer sees.

   Everything here is internal and compiled only when cairo is available.  When
   it is not, refine_splines() is a no-op and the trace is unchanged. */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "refine.h"

void refine_opts_default(refine_opts *ro)
{
  ro->iterations = 25;
  ro->learning_rate = 0.4;
  ro->regularizer = 0.1;
  ro->epsilon = 0.3;
  ro->max_step = 0.5;
  ro->trust = 2.0;
}

gboolean refine_available(void)
{
#ifdef HAVE_CAIRO
  return TRUE;
#else
  return FALSE;
#endif
}

#ifdef HAVE_CAIRO

#include "autotrace.h"
#include "autotrace-private.h"
#include "input.h"
#include "oklab.h"
#include "spline.h"

#include <cairo.h>
#include <glib.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- rendering */

static gboolean color_eq(at_color a, at_color b)
{
  return a.r == b.r && a.g == b.g && a.b == b.b;
}

/* A usable image surface: created, no error status, and with a pixel buffer.
   Cairo refuses dimensions past its limit (roughly 32767 per side) with an
   error surface whose data is NULL, which AutoTrace can hit since it supports
   bitmaps up to 2^24 per side; callers must not read pixels from such a one. */
static gboolean surface_ok(cairo_surface_t *s)
{
  return s && cairo_surface_status(s) == CAIRO_STATUS_SUCCESS &&
         cairo_image_surface_get_data(s) != NULL;
}

/* Draw one outline's path (move/curve/line/close) into CR, in spline (y-up)
   coordinates; the caller has set a y-flip transform. */
static void append_outline(cairo_t *cr, const at_spline_list_type *sl)
{
  cairo_move_to(cr, sl->data[0].v[0].x, sl->data[0].v[0].y);
  for (unsigned j = 0; j < sl->length; j++) {
    const at_spline_type *s = &sl->data[j];
    if (s->degree == AT_CUBICTYPE)
      cairo_curve_to(cr, s->v[1].x, s->v[1].y, s->v[2].x, s->v[2].y, s->v[3].x, s->v[3].y);
    else /* line, or anything we do not model as a curve: join to the end */
      cairo_line_to(cr, s->v[3].x, s->v[3].y);
  }
  cairo_close_path(cr);
}

/* Fill SPLINES into a cairo context already transformed to device space,
   grouping consecutive same-colour outlines into one nonzero-filled compound
   path, exactly as output-svg.c writes them. */
static void fill_splines(cairo_t *cr, const at_spline_list_array_type *sp)
{
  cairo_set_antialias(cr, CAIRO_ANTIALIAS_DEFAULT);
  cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);

  at_color group = {0, 0, 0};
  gboolean open = FALSE;
  for (unsigned i = 0; i < sp->length; i++) {
    const at_spline_list_type *sl = &sp->data[i];
    if (sl->length == 0)
      continue;
    if (open && !color_eq(sl->color, group)) {
      cairo_set_source_rgb(cr, group.r / 255.0, group.g / 255.0, group.b / 255.0);
      cairo_fill(cr);
      open = FALSE;
    }
    if (!open) {
      cairo_new_path(cr);
      group = sl->color;
      open = TRUE;
    }
    append_outline(cr, sl);
  }
  if (open) {
    cairo_set_source_rgb(cr, group.r / 255.0, group.g / 255.0, group.b / 255.0);
    cairo_fill(cr);
  }
}

/* A full-image render of SPLINES over a BG background. */
static cairo_surface_t *render_splines(const at_spline_list_array_type *sp, int w, int h,
                                       at_color bg)
{
  cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
  cairo_t *cr = cairo_create(surf);
  cairo_set_source_rgb(cr, bg.r / 255.0, bg.g / 255.0, bg.b / 255.0);
  cairo_paint(cr);
  cairo_translate(cr, 0, h);
  cairo_scale(cr, 1, -1);
  fill_splines(cr, sp);
  /* cairo_create() can hand back an error context under memory pressure while
     the surface still looks valid, which would make an empty render pass as a
     loss measurement; fold the context status into the surface check. */
  gboolean ok = cairo_status(cr) == CAIRO_STATUS_SUCCESS;
  cairo_destroy(cr);
  cairo_surface_flush(surf);
  if (!ok || !surface_ok(surf)) {
    cairo_surface_destroy(surf);
    return NULL;
  }
  return surf;
}

/* A render of SPLINES restricted to the device rectangle [rx,ry]+[rw,rh].
   Identical to the matching crop of render_splines(), so a control point's
   effect can be probed without redrawing the whole image. */
static cairo_surface_t *render_region(const at_spline_list_array_type *sp, int rx, int ry, int rw,
                                      int rh, int h, at_color bg)
{
  cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, rw, rh);
  cairo_t *cr = cairo_create(surf);
  cairo_set_source_rgb(cr, bg.r / 255.0, bg.g / 255.0, bg.b / 255.0);
  cairo_paint(cr);
  cairo_translate(cr, -rx, -ry);
  cairo_translate(cr, 0, h);
  cairo_scale(cr, 1, -1);
  fill_splines(cr, sp);
  gboolean ok = cairo_status(cr) == CAIRO_STATUS_SUCCESS;
  cairo_destroy(cr);
  cairo_surface_flush(surf);
  if (!ok || !surface_ok(surf)) {
    cairo_surface_destroy(surf);
    return NULL;
  }
  return surf;
}

/* ------------------------------------------------------------------ the loss */

/* Sum of squared OKLab distance between a surface region and the cached
   original OKLab, over the device rect [rx,ry]+[rw,rh].  SURF is either the
   full image (SX=SY=0) or a crop whose top-left is (SX,SY) in device space. */
static gdouble region_sqd(cairo_surface_t *surf, int sx, int sy, int rx, int ry, int rw, int rh,
                          const at_oklab *orig, int w, at_testcancel_func test_cancel,
                          gpointer testcancel_data, gboolean *cancelled)
{
  const unsigned char *data = cairo_image_surface_get_data(surf);
  int stride = cairo_image_surface_get_stride(surf);
  gdouble acc = 0.0;
  for (int dy = 0; dy < rh; dy++) {
    /* A full-image scan of a large bitmap would otherwise run every pixel before
       the caller's next cancel poll; check every 64 rows so a cancel is honoured
       inside the scan too.  The returned sum is discarded once cancelled, so an
       early return with the partial accumulator is fine.  The small per-slot
       probes pass a NULL hook and skip this. */
    if (cancelled && !*cancelled && (dy & 63) == 0 && test_cancel &&
        (*cancelled = test_cancel(testcancel_data)))
      return acc;
    const unsigned char *row = data + (gsize)(ry + dy - sy) * stride;
    for (int dx = 0; dx < rw; dx++) {
      /* CAIRO_FORMAT_ARGB32 is a native-endian 32-bit 0xAARRGGBB word, so read
         it as one word and mask the channels -- byte indexing would swap R and
         B on a big-endian host. */
      guint32 v;
      memcpy(&v, row + 4 * (rx + dx - sx), sizeof v);
      at_oklab c = at_srgb_to_oklab((v >> 16) & 0xff, (v >> 8) & 0xff, v & 0xff);
      acc += at_oklab_distance2(&c, &orig[(gsize)(ry + dy) * w + (rx + dx)]);
    }
  }
  return acc;
}

/* -------------------------------------------------------- movable parameters */

/* A parameter the optimiser can move: one or two coincident control points
   that move together (an anchor shared by two splines has two copies), and the
   one or two splines whose rendered region it changes.  Each pt points into the
   live spline data, so writing it moves the real control point. */
typedef struct {
  at_real_coord *pt[2];
  int npt;
  const at_spline_type *spl[2];
  int nspl;
  gdouble x0, y0; /* the point's start position (for the trust region) */
} slot_t;

static void tangent_out(const at_spline_type *s, gdouble *tx, gdouble *ty)
{
  at_real_coord a = s->v[0], b = s->degree == AT_CUBICTYPE ? s->v[1] : s->v[3];
  *tx = b.x - a.x;
  *ty = b.y - a.y;
}
static void tangent_in(const at_spline_type *s, gdouble *tx, gdouble *ty)
{
  at_real_coord a = s->degree == AT_CUBICTYPE ? s->v[2] : s->v[0], b = s->v[3];
  *tx = b.x - a.x;
  *ty = b.y - a.y;
}

/* A join between two curves is smooth (movable) when the tangents are
   near-collinear; otherwise it is a corner and stays put. */
static gboolean is_corner(const at_spline_type *prev, const at_spline_type *next)
{
  gdouble ix, iy, ox, oy;
  tangent_in(prev, &ix, &iy);
  tangent_out(next, &ox, &oy);
  gdouble li = hypot(ix, iy), lo = hypot(ox, oy);
  if (li < 1e-6 || lo < 1e-6)
    return TRUE;
  return (ix * ox + iy * oy) / (li * lo) < 0.94; /* < cos(20 deg) */
}

/* A control point's position as one 64-bit key, for exact-match lookup. */
static guint64 pack_pos(at_real_coord p)
{
  guint32 xb, yb;
  gfloat fx = p.x, fy = p.y;
  memcpy(&xb, &fx, sizeof xb);
  memcpy(&yb, &fy, sizeof yb);
  return ((guint64)xb << 32) | yb;
}

/* The positions of control points shared by two different outlines: the two
   reversed copies of a border between adjacent colour regions, which
   fitted_splines() fits once and reuses in the other outline reversed, so the
   copies are bit-identical (issue #338).  Moving one copy and not the other
   would split the shared edge and let the background show through, so the
   refiner must leave those points frozen.  A point shared only within one
   outline (the anchor between its own consecutive segments) is not a border
   and is not collected here.  The caller owns the returned table. */
static GHashTable *shared_positions(const at_spline_list_array_type *sp)
{
  /* owner: position -> (outline index + 1); shared: the set of positions that
     turned up in a second outline.  Separate key copies so neither table frees
     the other's. */
  GHashTable *owner = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, NULL);
  GHashTable *shared = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, NULL);
  for (unsigned i = 0; i < sp->length; i++) {
    const at_spline_list_type *sl = &sp->data[i];
    for (unsigned j = 0; j < sl->length; j++) {
      const at_spline_type *s = &sl->data[j];
      /* a cubic uses all four points; a line only its endpoints (v[1],v[2]
         are unused and must not be matched) */
      int ks[4], nk = 0;
      ks[nk++] = 0;
      if (s->degree == AT_CUBICTYPE) {
        ks[nk++] = 1;
        ks[nk++] = 2;
      }
      ks[nk++] = 3;
      for (int ki = 0; ki < nk; ki++) {
        guint64 key = pack_pos(s->v[ks[ki]]);
        gpointer had = g_hash_table_lookup(owner, &key);
        if (!had) {
          guint64 *kk = g_new(guint64, 1);
          *kk = key;
          g_hash_table_insert(owner, kk, GUINT_TO_POINTER(i + 1));
        } else if (GPOINTER_TO_UINT(had) != i + 1 && !g_hash_table_contains(shared, &key)) {
          guint64 *kk = g_new(guint64, 1);
          *kk = key;
          g_hash_table_add(shared, kk);
        }
      }
    }
  }
  g_hash_table_destroy(owner);
  return shared;
}

static gboolean is_shared(GHashTable *shared, at_real_coord p)
{
  guint64 key = pack_pos(p);
  return g_hash_table_contains(shared, &key);
}

/* Collect the movable parameters of SP into the caller's SLOTS array (which
   must hold at least 3 per spline): the two control handles of every cubic,
   and the anchors of smooth curve-curve joins.  Corners, line-art anchors,
   gradient-filled outlines and the control points of a shared region border
   (SHARED) are left frozen. */
static int collect_slots(const at_spline_list_array_type *sp, GHashTable *shared, slot_t *slots)
{
  int n = 0;
  for (unsigned i = 0; i < sp->length; i++) {
    at_spline_list_type *sl = &sp->data[i];
    if (sl->open || sl->gradient) /* stroked or gradient fill: leave geometry */
      continue;
    for (unsigned j = 0; j < sl->length; j++) {
      at_spline_type *s = &sl->data[j];
      if (s->degree != AT_CUBICTYPE)
        continue;
      for (int k = 1; k <= 2; k++) {
        if (is_shared(shared, s->v[k])) /* a shared border's handle: freeze */
          continue;
        slots[n].npt = 1;
        slots[n].pt[0] = &s->v[k];
        slots[n].nspl = 1;
        slots[n].spl[0] = s;
        slots[n].x0 = s->v[k].x;
        slots[n].y0 = s->v[k].y;
        n++;
      }
    }
    for (unsigned j = 0; j < sl->length; j++) {
      at_spline_type *prev = &sl->data[j];
      at_spline_type *next = &sl->data[(j + 1) % sl->length];
      /* only a smooth join between two curves moves; a join touching a
         straight segment is already on the correct edge and must not move */
      if (prev->degree != AT_CUBICTYPE || next->degree != AT_CUBICTYPE)
        continue;
      if (is_corner(prev, next))
        continue;
      if (is_shared(shared, prev->v[3])) /* a shared border's anchor: freeze */
        continue;
      slots[n].npt = 2;
      slots[n].pt[0] = &prev->v[3];
      slots[n].pt[1] = &next->v[0];
      slots[n].nspl = 2;
      slots[n].spl[0] = prev;
      slots[n].spl[1] = next;
      slots[n].x0 = prev->v[3].x;
      slots[n].y0 = prev->v[3].y;
      n++;
    }
  }
  return n;
}

/* Device-space bbox of a spline's 4 control points, padded and clamped to the
   image.  Device y is flipped: dy = h - y. */
static void spline_region(const at_spline_type *s, int w, int h, gdouble pad, int *rx, int *ry,
                          int *rw, int *rh)
{
  gdouble xmin = 1e9, xmax = -1e9, ymin = 1e9, ymax = -1e9;
  for (int k = 0; k < 4; k++) {
    gdouble x = s->v[k].x, dy = h - s->v[k].y;
    if (x < xmin)
      xmin = x;
    if (x > xmax)
      xmax = x;
    if (dy < ymin)
      ymin = dy;
    if (dy > ymax)
      ymax = dy;
  }
  int x0 = (int)floor(xmin - pad), y0 = (int)floor(ymin - pad);
  int x1 = (int)ceil(xmax + pad), y1 = (int)ceil(ymax + pad);
  if (x0 < 0)
    x0 = 0;
  if (y0 < 0)
    y0 = 0;
  if (x1 > w)
    x1 = w;
  if (y1 > h)
    y1 = h;
  *rx = x0;
  *ry = y0;
  *rw = x1 > x0 ? x1 - x0 : 0;
  *rh = y1 > y0 ? y1 - y0 : 0;
}

/* Union of the regions of a slot's splines (1 for a handle, 2 for an anchor). */
static void slot_region(const slot_t *sl, int w, int h, gdouble pad, int *rx, int *ry, int *rw,
                        int *rh)
{
  int x0 = w, y0 = h, x1 = 0, y1 = 0;
  for (int k = 0; k < sl->nspl; k++) {
    int ax, ay, aw, ah;
    spline_region(sl->spl[k], w, h, pad, &ax, &ay, &aw, &ah);
    if (aw == 0 || ah == 0)
      continue;
    if (ax < x0)
      x0 = ax;
    if (ay < y0)
      y0 = ay;
    if (ax + aw > x1)
      x1 = ax + aw;
    if (ay + ah > y1)
      y1 = ay + ah;
  }
  *rx = x0;
  *ry = y0;
  *rw = x1 > x0 ? x1 - x0 : 0;
  *rh = y1 > y0 ? y1 - y0 : 0;
}

/* ----------------------------------------------------------- the descent */

gboolean refine_splines(at_spline_list_array_type *sp, const at_bitmap *original,
                        const refine_opts *ro, at_testcancel_func test_cancel,
                        gpointer testcancel_data, at_progress_func notify_progress,
                        gpointer progress_data)
{
  if (!sp || !original || !ro || ro->iterations <= 0 || sp->centerline)
    return FALSE;

  int w = AT_BITMAP_WIDTH(original), h = AT_BITMAP_HEIGHT(original);
  int np = AT_BITMAP_PLANES(original);
  /* One-plane grey and three-plane RGB are the only bitmap kinds AutoTrace
     produces; a grey original is read with R=G=B below so it refines too. */
  if (w <= 0 || h <= 0 || (np != 1 && np != 3))
    return FALSE;

  /* This renderer reproduces output-svg.c exactly only for closed, flat-filled
     poly-Bezier outlines.  Anything it would draw differently from the real
     output -- a gradient fill, an open (stroked) outline, or a packed circle/
     ellipse primitive (#349, whose v[] holds centre+radii, not control points)
     -- would make the optimiser, and the no-regression gate, judge against the
     wrong image.  If the array contains any such outline, leave it untouched. */
  gsize total = 0;
  for (unsigned i = 0; i < sp->length; i++) {
    at_spline_list_type *sl = &sp->data[i];
    total += sl->length;
    if (sl->open || sl->gradient)
      return FALSE;
    for (unsigned j = 0; j < sl->length; j++) {
      at_polynomial_degree deg = sl->data[j].degree;
      if (deg != AT_LINEARTYPE && deg != AT_CUBICTYPE)
        return FALSE;
    }
  }
  if (total == 0)
    return FALSE;

  /* Poll cancellation once the flag is not yet set; once it has fired we stop
     calling the hook, so a client that reports a cancel only once still works
     (issue #407).  The whole pass is polled -- the setup below renders a full
     probe and allocates and fills a w*h OKLab buffer, so an already-cancelled
     request must bail before that work, and the gradient loop is polled so a
     cancel mid-pass is seen without waiting for it to finish. */
  gboolean cancelled = FALSE;
#define REFINE_POLL() (!cancelled && test_cancel && (cancelled = test_cancel(testcancel_data)))

  if (REFINE_POLL())
    return TRUE;

  GHashTable *shared = shared_positions(sp);
  slot_t *slots = g_new(slot_t, 3 * total + 1);
  int n = collect_slots(sp, shared, slots);
  g_hash_table_destroy(shared);
  if (n == 0) {
    g_free(slots);
    return FALSE;
  }

  at_color bg = {0xff, 0xff, 0xff};
  if (sp->background_color)
    bg = *sp->background_color;

  if (REFINE_POLL()) {
    g_free(slots);
    return TRUE;
  }

  /* Cairo refuses a surface past its size limit; bail (leaving the trace
     unchanged) rather than read pixels from a NULL error surface.  Every later
     render is this size, so this probe guards their size -- but not a later
     out-of-memory failure, which each render below is checked for. */
  cairo_surface_t *probe = render_splines(sp, w, h, bg);
  gboolean probe_ok = surface_ok(probe);
  cairo_surface_destroy(probe);
  if (!probe_ok) {
    g_free(slots);
    return FALSE;
  }

  const gdouble PAD = ro->trust + 3.0, SCALE = 1e4 / ((gdouble)w * h);
  const gdouble lam = ro->regularizer, eps = ro->epsilon;

  if (REFINE_POLL()) {
    g_free(slots);
    return TRUE;
  }

  /* the input in OKLab, once */
  gsize npix = (gsize)w * h;
  at_oklab *orig = g_new(at_oklab, npix);
  for (int y = 0; y < h; y++) {
    if (y % 64 == 0 && REFINE_POLL()) {
      g_free(orig);
      g_free(slots);
      return TRUE;
    }
    for (int x = 0; x < w; x++) {
      unsigned char *p = AT_BITMAP_PIXEL(original, y, x);
      orig[(gsize)y * w + x] =
          np == 1 ? at_srgb_to_oklab(p[0], p[0], p[0]) : at_srgb_to_oklab(p[0], p[1], p[2]);
    }
  }

  gdouble *m = g_new0(gdouble, 2 * n), *v = g_new0(gdouble, 2 * n);
  gdouble *g = g_new0(gdouble, 2 * n);
  const gdouble b1 = 0.9, b2 = 0.999, e = 1e-8;
  gdouble L0 = -1;
  /* If a full render fails (out of memory), stop and revert to the fit: a loss
     can't be measured without it, so the pass must not keep a half-optimised
     result it cannot judge. */
  gboolean render_failed = FALSE;

  for (int it = 0; it < ro->iterations; it++) {
    if (REFINE_POLL())
      break;
    /* one full render per iteration caches the base loss region lookups */
    cairo_surface_t *full = render_splines(sp, w, h, bg);
    if (!surface_ok(full)) {
      cairo_surface_destroy(full);
      render_failed = TRUE;
      break;
    }
    gdouble base_data =
        region_sqd(full, 0, 0, 0, 0, w, h, orig, w, test_cancel, testcancel_data, &cancelled) *
        SCALE;
    if (cancelled) {
      cairo_surface_destroy(full);
      break;
    }
    if (L0 < 0) {
      gdouble disp = 0;
      for (int i = 0; i < n; i++) {
        gdouble dx = slots[i].pt[0]->x - slots[i].x0, dy = slots[i].pt[0]->y - slots[i].y0;
        disp += dx * dx + dy * dy;
      }
      L0 = base_data + lam * disp / n;
    }

    /* pass 1: localised forward-difference gradient */
    for (int i = 0; i < n; i++) {
      if (REFINE_POLL())
        break;
      int rx, ry, rw, rh;
      slot_region(&slots[i], w, h, PAD, &rx, &ry, &rw, &rh);
      gdouble base_reg =
          rw && rh ? region_sqd(full, 0, 0, rx, ry, rw, rh, orig, w, NULL, NULL, NULL) : 0;
      for (int d = 0; d < 2; d++) {
        gfloat orig_c = d == 0 ? slots[i].pt[0]->x : slots[i].pt[0]->y;
        gdouble c0 = d == 0 ? slots[i].x0 : slots[i].y0;
        for (int k = 0; k < slots[i].npt; k++) {
          gfloat *c = d == 0 ? &slots[i].pt[k]->x : &slots[i].pt[k]->y;
          *c = orig_c + (gfloat)eps;
        }
        gdouble gdata = 0;
        if (rw && rh) {
          cairo_surface_t *rsurf = render_region(sp, rx, ry, rw, rh, h, bg);
          if (surface_ok(rsurf)) {
            gdouble pert_reg = region_sqd(rsurf, rx, ry, rx, ry, rw, rh, orig, w, NULL, NULL, NULL);
            gdata = (pert_reg - base_reg) * SCALE / eps;
          }
          cairo_surface_destroy(rsurf);
        }
        /* analytic gradient of the displacement penalty */
        gdouble greg = lam / n *
                       ((orig_c + eps - c0) * (orig_c + eps - c0) - (orig_c - c0) * (orig_c - c0)) /
                       eps;
        g[2 * i + d] = gdata + greg;
        for (int k = 0; k < slots[i].npt; k++) {
          gfloat *c = d == 0 ? &slots[i].pt[k]->x : &slots[i].pt[k]->y;
          *c = orig_c;
        }
      }
    }
    cairo_surface_destroy(full);
    if (cancelled)
      break;

    /* pass 2: Adam step + trust-region projection */
    for (int i = 0; i < n; i++) {
      gdouble nv[2];
      for (int d = 0; d < 2; d++) {
        int idx = 2 * i + d;
        m[idx] = b1 * m[idx] + (1 - b1) * g[idx];
        v[idx] = b2 * v[idx] + (1 - b2) * g[idx] * g[idx];
        gdouble mh = m[idx] / (1 - pow(b1, it + 1));
        gdouble vh = v[idx] / (1 - pow(b2, it + 1));
        gdouble step = ro->learning_rate * mh / (sqrt(vh) + e);
        if (step > ro->max_step)
          step = ro->max_step;
        if (step < -ro->max_step)
          step = -ro->max_step;
        gdouble cur = d == 0 ? slots[i].pt[0]->x : slots[i].pt[0]->y;
        nv[d] = cur - step;
      }
      gdouble dx = nv[0] - slots[i].x0, dy = nv[1] - slots[i].y0;
      gdouble r = sqrt(dx * dx + dy * dy);
      if (r > ro->trust) {
        nv[0] = slots[i].x0 + dx * ro->trust / r;
        nv[1] = slots[i].y0 + dy * ro->trust / r;
      }
      for (int k = 0; k < slots[i].npt; k++) {
        slots[i].pt[k]->x = (gfloat)nv[0];
        slots[i].pt[k]->y = (gfloat)nv[1];
      }
    }
    /* Report progress over the pass, so a client does not sit at the value
       trace_bitmap() left (the caller reserves a slice of its range for us). */
    if (notify_progress)
      notify_progress((gfloat)(it + 1) / ro->iterations, progress_data);
  }
  /* Poll once more: a cancel requested from the last progress callback, or
     after the loop ran to completion, must still be honoured before the final
     gate does another full render and returns success. */
  (void)REFINE_POLL();
#undef REFINE_POLL

  /* Cancelled: the caller discards SPLINES, so skip the gate and just free. */
  if (cancelled) {
    g_free(m);
    g_free(v);
    g_free(g);
    g_free(orig);
    g_free(slots);
    return TRUE;
  }

  /* final loss, and the no-regression gate.  Revert to the fit unless a final
     render succeeds and shows the loss dropped (or if a render failed above). */
  gboolean revert = render_failed;
  if (!revert) {
    cairo_surface_t *full = render_splines(sp, w, h, bg);
    if (!surface_ok(full))
      revert = TRUE;
    else {
      gdouble disp1 = 0;
      for (int i = 0; i < n; i++) {
        gdouble dx = slots[i].pt[0]->x - slots[i].x0, dy = slots[i].pt[0]->y - slots[i].y0;
        disp1 += dx * dx + dy * dy;
      }
      gdouble L1 =
          region_sqd(full, 0, 0, 0, 0, w, h, orig, w, test_cancel, testcancel_data, &cancelled) *
              SCALE +
          lam * disp1 / n;
      revert = L1 >= L0;
    }
    cairo_surface_destroy(full);
    /* A cancel requested during the final full-image scan is honoured too: the
       caller discards the splines, so free and report cancellation. */
    if (cancelled) {
      g_free(m);
      g_free(v);
      g_free(g);
      g_free(orig);
      g_free(slots);
      return TRUE;
    }
  }

  if (revert)
    for (int i = 0; i < n; i++)
      for (int k = 0; k < slots[i].npt; k++) {
        slots[i].pt[k]->x = (gfloat)slots[i].x0;
        slots[i].pt[k]->y = (gfloat)slots[i].y0;
      }

  g_free(m);
  g_free(v);
  g_free(g);
  g_free(orig);
  g_free(slots);
  return FALSE;
}

#else /* not HAVE_CAIRO */

gboolean refine_splines(at_spline_list_array_type *sp, const at_bitmap *original,
                        const refine_opts *ro, at_testcancel_func test_cancel,
                        gpointer testcancel_data, at_progress_func notify_progress,
                        gpointer progress_data)
{
  (void)sp;
  (void)original;
  (void)ro;
  (void)test_cancel;
  (void)testcancel_data;
  (void)notify_progress;
  (void)progress_data;
  return FALSE;
}

#endif /* HAVE_CAIRO */
