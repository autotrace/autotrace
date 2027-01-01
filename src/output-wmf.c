/*
 * SPDX-FileCopyrightText: © 2026 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/*
**  WMF (16-bit Windows Metafile) output.
**
**  WMF is the predecessor of EMF (see output-emf.c).  Unlike EMF it has no
**  curve record, so every Bézier is flattened into a polyline here.
**
**  A filled outline is drawn with a solid brush and a null (no-outline) pen.
**  Consecutive contours of the same colour are emitted together as one
**  META_POLYPOLYGON filled with the alternate (even-odd) rule, so that a hole
**  -- a child contour of the same colour, as autotrace produces for a ring or
**  a letter such as O -- is cut out of its parent rather than painted over it.
**  A centerline or open contour is stroked instead, with a solid pen, as a
**  separate META_POLYLINE.
**
**  The file is a placeable (Aldus) WMF, so its bounding box and resolution
**  travel with it.  WMF coordinates are 16-bit signed, so an image larger than
**  32767 in either dimension is scaled down uniformly to fit; the bounds and
**  the geometry are scaled by the same factor, so the picture is preserved.
**
**  Like EMF, the format's header carries the total file size and the size of
**  the largest record, so the body is walked twice: once with a NULL stream to
**  size it, then again to write it.  The walk is deterministic, so the two
**  passes agree.
**
**  All multi-byte values are little-endian, as the format requires.
**
**  Two of the format's 16-bit limits are reached only by inputs that a real
**  trace never produces; each still yields a valid metafile, just an imperfect
**  rendering, because the format cannot represent the geometry faithfully:
**    - an aspect ratio beyond about 65534:1 (e.g. 1x65535): fitting the long
**      axis into 16 bits scales the short axis below one unit, so a thin shape
**      can collapse to zero-width geometry inside its (floored) one-unit extent;
**    - a single same-colour component (one outer contour) with more than 65534
**      holes: its contours cannot fit in one POLYPOLYGON record, and a hole
**      moved to a second record is alternate-filled solid rather than cut out.
*/

#include <math.h>
#include <stdio.h>
#include "byteorder.h"
#include "spline.h"
#include "autotrace-private.h"
#include "output-wmf.h"
#include <glib.h>

/* WMF record function numbers */
#define META_SETWINDOWORG 0x020B
#define META_SETWINDOWEXT 0x020C
#define META_SETPOLYFILLMODE 0x0106
#define META_CREATEPENINDIRECT 0x02FA
#define META_CREATEBRUSHINDIRECT 0x02FC
#define META_SELECTOBJECT 0x012D
#define META_DELETEOBJECT 0x01F0
#define META_POLYLINE 0x0325
#define META_POLYPOLYGON 0x0538
#define META_EOF 0x0000

/* Pen and brush styles */
#define PS_SOLID 0
#define PS_NULL 5
#define BS_SOLID 0
#define BS_NULL 1

#define FM_ALTERNATE 1

/* Object-table slots.  The two null objects are created once and kept; the
   solid pen and brush are recreated on every colour change, reusing the same
   two slots. */
#define OBJ_NULL_PEN 0
#define OBJ_NULL_BRUSH 1
#define OBJ_SOLID_PEN 2
#define OBJ_SOLID_BRUSH 3
#define WMF_MAX_OBJECTS 4

/* The 16-bit signed coordinate range. */
#define WMF_COORD_MAX 32767
#define WMF_COORD_MIN (-32768)

/* WMF count fields (points per polygon, polygons per record) are 16-bit, so no
   single record may hold more than this many of either. */
#define WMF_MAX_COUNT 0xFFFF

/* A COLORREF is 0x00BBGGRR; write32() emits it little-endian, i.e. R,G,B,0. */
#define MAKE_COLREF(r, g, b)                                                                       \
  (((guint32)(r) & 0xFF) | (((guint32)(g) & 0xFF) << 8) | (((guint32)(b) & 0xFF) << 16))

/* Flattening: a cubic is split into segments no longer than WMF_FLATNESS
   logical units along its control polygon, clamped to a sane range. */
#define WMF_FLATNESS 2.0
#define WMF_MIN_STEPS 1
#define WMF_MAX_STEPS 72

typedef struct {
  gint16 x;
  gint16 y;
} WmfPoint;

/* Object-table state carried through the walk. */
typedef struct {
  int cur_pen;
  int cur_brush;
  guint32 last_color;
  gboolean have_color;
  gboolean created;
} ObjState;

/* endianness-independent IO */

static gboolean write16(FILE *fdes, guint16 data)
{
  guchar buf[2];

  at_put_u16le(buf, data);
  return fwrite(buf, 1, sizeof buf, fdes) == sizeof buf;
}

static gboolean write32(FILE *fdes, guint32 data)
{
  guchar buf[4];

  at_put_u32le(buf, data);
  return fwrite(buf, 1, sizeof buf, fdes) == sizeof buf;
}

/* coordinate conversion: WMF uses 16-bit logical coordinates, the device space
   is top-down (so the trace's y, with its origin at the bottom, is flipped),
   and everything is scaled to fit the signed range. */

static gint16 clamp_i16(long v)
{
  if (v > WMF_COORD_MAX)
    return WMF_COORD_MAX;
  if (v < WMF_COORD_MIN)
    return WMF_COORD_MIN;
  return (gint16)v;
}

static gint16 to_x(double x, double scale)
{
  return clamp_i16(lround(x * scale));
}

static gint16 to_y(double y, int height, double scale)
{
  return clamp_i16(lround(((double)height - y) * scale));
}

/* A scaled dimension for the window extent and the placeable bounding box.  An
   extreme aspect ratio can round the short axis down to zero; a zero extent is
   a degenerate (division-by-zero) mapping for a reader, so keep it at least
   one unit. */
static gint16 scaled_extent(int dim, double scale)
{
  long v = lround((double)dim * scale);

  if (v < 1)
    v = 1;
  return clamp_i16(v);
}

/* record writers: each returns the record size in 16-bit words and, when
   fdes is not NULL, writes the record.  A record is rdSize (2 words) +
   rdFunction (1 word) + parameters. */

static int w_setwindoworg(FILE *fdes, gint16 x, gint16 y)
{
  int words = 5;

  if (fdes != NULL) {
    write32(fdes, (guint32)words);
    write16(fdes, META_SETWINDOWORG);
    write16(fdes, (guint16)y);
    write16(fdes, (guint16)x);
  }
  return words;
}

static int w_setwindowext(FILE *fdes, gint16 width, gint16 height)
{
  int words = 5;

  if (fdes != NULL) {
    write32(fdes, (guint32)words);
    write16(fdes, META_SETWINDOWEXT);
    write16(fdes, (guint16)height);
    write16(fdes, (guint16)width);
  }
  return words;
}

static int w_setpolyfillmode(FILE *fdes)
{
  int words = 4;

  if (fdes != NULL) {
    write32(fdes, (guint32)words);
    write16(fdes, META_SETPOLYFILLMODE);
    write16(fdes, FM_ALTERNATE);
  }
  return words;
}

static int w_createpen(FILE *fdes, guint16 style, guint32 colref)
{
  int words = 8;

  if (fdes != NULL) {
    write32(fdes, (guint32)words);
    write16(fdes, META_CREATEPENINDIRECT);
    write16(fdes, style);
    write16(fdes, 0); /* pen width x (0 = one pixel) */
    write16(fdes, 0); /* pen width y */
    write32(fdes, colref);
  }
  return words;
}

static int w_createbrush(FILE *fdes, guint16 style, guint32 colref)
{
  int words = 7;

  if (fdes != NULL) {
    write32(fdes, (guint32)words);
    write16(fdes, META_CREATEBRUSHINDIRECT);
    write16(fdes, style);
    write32(fdes, colref);
    write16(fdes, 0); /* hatch (ignored for solid/null) */
  }
  return words;
}

static int w_selectobject(FILE *fdes, guint16 idx)
{
  int words = 4;

  if (fdes != NULL) {
    write32(fdes, (guint32)words);
    write16(fdes, META_SELECTOBJECT);
    write16(fdes, idx);
  }
  return words;
}

static int w_deleteobject(FILE *fdes, guint16 idx)
{
  int words = 4;

  if (fdes != NULL) {
    write32(fdes, (guint32)words);
    write16(fdes, META_DELETEOBJECT);
    write16(fdes, idx);
  }
  return words;
}

static int w_polyline(FILE *fdes, const WmfPoint *pts, int npts)
{
  int words = 4 + 2 * npts;
  int i;

  if (fdes != NULL) {
    write32(fdes, (guint32)words);
    write16(fdes, META_POLYLINE);
    write16(fdes, (guint16)npts);
    for (i = 0; i < npts; i++) {
      write16(fdes, (guint16)pts[i].x);
      write16(fdes, (guint16)pts[i].y);
    }
  }
  return words;
}

/* One record holding polygons [start, start+count) of a colour group, filled as
   a single alternate-fill region so that holes are cut out.  polys is an array
   of GArray* of WmfPoint.  count must be <= WMF_MAX_COUNT. */
static int w_polypolygon(FILE *fdes, GPtrArray *polys, guint start, guint count)
{
  guint total_pts = 0;
  guint i;
  int words;

  for (i = 0; i < count; i++)
    total_pts += ((GArray *)g_ptr_array_index(polys, start + i))->len;

  words = 4 + (int)count + 2 * (int)total_pts;

  if (fdes != NULL) {
    write32(fdes, (guint32)words);
    write16(fdes, META_POLYPOLYGON);
    write16(fdes, (guint16)count);
    for (i = 0; i < count; i++)
      write16(fdes, (guint16)((GArray *)g_ptr_array_index(polys, start + i))->len);
    for (i = 0; i < count; i++) {
      GArray *poly = g_ptr_array_index(polys, start + i);
      guint k;
      for (k = 0; k < poly->len; k++) {
        WmfPoint p = g_array_index(poly, WmfPoint, k);
        write16(fdes, (guint16)p.x);
        write16(fdes, (guint16)p.y);
      }
    }
  }
  return words;
}

static int w_eof(FILE *fdes)
{
  int words = 3;

  if (fdes != NULL) {
    write32(fdes, (guint32)words);
    write16(fdes, META_EOF);
  }
  return words;
}

/* record-accounting helper: accumulate one record's size, count it, and track
   the largest. */
static void acc(int *total, int *nrec, int *maxrec, int words)
{
  *total += words;
  (*nrec)++;
  if (words > *maxrec)
    *maxrec = words;
}

/* Keep a point array within WMF's 16-bit count field by dropping points at a
   uniform stride (the first and last are always kept).  This only bites on a
   pathologically detailed single contour; normal contours are far smaller. */
static void decimate(GArray *pts, guint limit)
{
  guint stride, src, dst, n = pts->len;

  if (n <= limit)
    return;

  /* stride = ceil(n / (limit - 1)); the strided count is then <= limit - 1,
     leaving room for the forced last point. */
  stride = (n + (limit - 1) - 1) / (limit - 1);
  for (src = 0, dst = 0; src < n; src += stride, dst++)
    g_array_index(pts, WmfPoint, dst) = g_array_index(pts, WmfPoint, src);
  if (g_array_index(pts, WmfPoint, dst - 1).x != g_array_index(pts, WmfPoint, n - 1).x ||
      g_array_index(pts, WmfPoint, dst - 1).y != g_array_index(pts, WmfPoint, n - 1).y) {
    g_array_index(pts, WmfPoint, dst) = g_array_index(pts, WmfPoint, n - 1);
    dst++;
  }
  g_array_set_size(pts, dst);
}

/* Flatten one contour into a point array (16-bit, y flipped and scaled).  A
   straight segment contributes its end point; a cubic is sampled at a
   resolution set by its control-polygon length. */
static GArray *flatten_contour(spline_list_type *list, int height, double scale)
{
  GArray *pts = g_array_new(FALSE, FALSE, sizeof(WmfPoint));
  unsigned this_spline;
  spline_type first;
  WmfPoint p;

  if (SPLINE_LIST_LENGTH(*list) == 0)
    return pts;

  first = SPLINE_LIST_ELT(*list, 0);
  p.x = to_x(START_POINT(first).x, scale);
  p.y = to_y(START_POINT(first).y, height, scale);
  g_array_append_val(pts, p);

  for (this_spline = 0; this_spline < SPLINE_LIST_LENGTH(*list); this_spline++) {
    spline_type s = SPLINE_LIST_ELT(*list, this_spline);

    if (SPLINE_DEGREE(s) == LINEARTYPE) {
      p.x = to_x(END_POINT(s).x, scale);
      p.y = to_y(END_POINT(s).y, height, scale);
      g_array_append_val(pts, p);
    } else {
      double len, dx, dy;
      int n, k;

      dx = CONTROL1(s).x - START_POINT(s).x;
      dy = CONTROL1(s).y - START_POINT(s).y;
      len = hypot(dx, dy);
      dx = CONTROL2(s).x - CONTROL1(s).x;
      dy = CONTROL2(s).y - CONTROL1(s).y;
      len += hypot(dx, dy);
      dx = END_POINT(s).x - CONTROL2(s).x;
      dy = END_POINT(s).y - CONTROL2(s).y;
      len += hypot(dx, dy);

      n = (int)ceil(len * scale / WMF_FLATNESS);
      if (n < WMF_MIN_STEPS)
        n = WMF_MIN_STEPS;
      if (n > WMF_MAX_STEPS)
        n = WMF_MAX_STEPS;

      for (k = 1; k <= n; k++) {
        at_real_coord c = evaluate_spline(s, (gfloat)k / (gfloat)n);
        p.x = to_x(c.x, scale);
        p.y = to_y(c.y, height, scale);
        g_array_append_val(pts, p);
      }
    }
  }

  /* A closed centerline later appends its first point to close the polyline, so
     leave one slot spare for that. */
  decimate(pts, WMF_MAX_COUNT - 1);
  return pts;
}

/* Make the solid pen and brush of COLOR current, creating them and freeing the
   previous pair on a colour change.  The two null objects are created the first
   time.  Leaves the solid slots selected by nobody (the caller selects what it
   needs). */
static void ensure_color(FILE *fdes, guint32 color, ObjState *st, int *tot, int *nr, int *mx)
{
  if (st->have_color && color == st->last_color)
    return;

  if (st->created) {
    if (st->cur_pen != OBJ_NULL_PEN) {
      acc(tot, nr, mx, w_selectobject(fdes, OBJ_NULL_PEN));
      st->cur_pen = OBJ_NULL_PEN;
    }
    if (st->cur_brush != OBJ_NULL_BRUSH) {
      acc(tot, nr, mx, w_selectobject(fdes, OBJ_NULL_BRUSH));
      st->cur_brush = OBJ_NULL_BRUSH;
    }
    acc(tot, nr, mx, w_deleteobject(fdes, OBJ_SOLID_PEN));
    acc(tot, nr, mx, w_deleteobject(fdes, OBJ_SOLID_BRUSH));
  } else {
    acc(tot, nr, mx, w_createpen(fdes, PS_NULL, 0));
    acc(tot, nr, mx, w_createbrush(fdes, BS_NULL, 0));
  }
  acc(tot, nr, mx, w_createpen(fdes, PS_SOLID, color));
  acc(tot, nr, mx, w_createbrush(fdes, BS_SOLID, color));

  st->created = TRUE;
  st->have_color = TRUE;
  st->last_color = color;
  /* the solid slots are freshly created, so force a reselect */
  st->cur_pen = -1;
  st->cur_brush = -1;
}

/* Emit the accumulated same-colour filled contours as one alternate-fill
   META_POLYPOLYGON, then empty the group (freeing its polygons).  group_cw holds
   each contour's winding; it is used only to split a huge group safely. */
static void flush_fill_group(FILE *fdes, GPtrArray *group, GArray *group_cw, guint32 color,
                             gboolean color_valid, ObjState *st, int *tot, int *nr, int *mx)
{
  guint off;

  if (group->len == 0)
    return;

  if (color_valid)
    ensure_color(fdes, color, st, tot, nr, mx);
  if (st->cur_pen != OBJ_NULL_PEN) {
    acc(tot, nr, mx, w_selectobject(fdes, OBJ_NULL_PEN));
    st->cur_pen = OBJ_NULL_PEN;
  }
  if (st->cur_brush != OBJ_SOLID_BRUSH) {
    acc(tot, nr, mx, w_selectobject(fdes, OBJ_SOLID_BRUSH));
    st->cur_brush = OBJ_SOLID_BRUSH;
  }

  /* The polygon-count field is 16-bit, so a group with more polygons than that
     must be split across records.  Split only before a contour whose winding
     matches the group's first (an outer/positive contour): a hole has the
     opposite winding and always follows its parent, so this keeps each parent
     and its holes in one alternate-filled record rather than cutting the hole
     into a separate record where it would paint solid. */
  for (off = 0; off < group->len;) {
    guint count = group->len - off;

    if (count > WMF_MAX_COUNT) {
      gboolean ref = g_array_index(group_cw, gboolean, 0);
      guint end = off + WMF_MAX_COUNT; /* exclusive upper bound */

      while (end > off + 1 && g_array_index(group_cw, gboolean, end) != ref)
        end--;
      /* end == off + 1 means a single component exceeds the limit (absurd in
         practice): fall back to the hard cap, accepting the broken hole. */
      count = (end > off + 1) ? end - off : WMF_MAX_COUNT;
    }
    acc(tot, nr, mx, w_polypolygon(fdes, group, off, count));
    off += count;
  }

  /* g_ptr_array has a free func set by the caller, so removing clears them */
  g_ptr_array_set_size(group, 0);
  g_array_set_size(group_cw, 0);
}

/* Walk the whole shape, emitting (fdes != NULL) or sizing (fdes == NULL) every
   record.  Returns the total size of the records in 16-bit words and reports
   the record count, the largest record, and the object-table high-water mark,
   all of which the header needs. */
static int wmf_body(FILE *fdes, int width, int height, double scale, spline_list_array_type shape,
                    int *nrec_out, int *maxrec_out, int *nobj_out)
{
  unsigned this_list;
  int total = 0, nrec = 0, maxrec = 0;
  ObjState st = {-1, -1, 0, FALSE, FALSE};
  GPtrArray *group = g_ptr_array_new_with_free_func((GDestroyNotify)g_array_unref);
  GArray *group_cw = g_array_new(FALSE, FALSE, sizeof(gboolean)); /* winding per group member */
  guint32 group_color = 0;
  gboolean group_color_valid = FALSE;

  acc(&total, &nrec, &maxrec, w_setwindoworg(fdes, 0, 0));
  acc(&total, &nrec, &maxrec,
      w_setwindowext(fdes, scaled_extent(width, scale), scaled_extent(height, scale)));
  acc(&total, &nrec, &maxrec, w_setpolyfillmode(fdes));

  for (this_list = 0; this_list < SPLINE_LIST_ARRAY_LENGTH(shape); this_list++) {
    spline_list_type list = SPLINE_LIST_ARRAY_ELT(shape, this_list);
    gboolean stroke = shape.centerline || list.open;
    guint32 color = MAKE_COLREF(list.color.r, list.color.g, list.color.b);
    GArray *pts = flatten_contour(&list, height, scale);

    if (stroke) {
      /* a stroke draws on top, so flush any pending fill first */
      flush_fill_group(fdes, group, group_cw, group_color, group_color_valid, &st, &total, &nrec,
                       &maxrec);
      group_color_valid = FALSE;

      /* a closed centerline (a ring) is closed by repeating its first point */
      if (!list.open && pts->len > 0) {
        WmfPoint p0 = g_array_index(pts, WmfPoint, 0);
        g_array_append_val(pts, p0);
      }
      if (pts->len >= 2) {
        ensure_color(fdes, color, &st, &total, &nrec, &maxrec);
        if (st.cur_pen != OBJ_SOLID_PEN) {
          acc(&total, &nrec, &maxrec, w_selectobject(fdes, OBJ_SOLID_PEN));
          st.cur_pen = OBJ_SOLID_PEN;
        }
        if (st.cur_brush != OBJ_NULL_BRUSH) {
          acc(&total, &nrec, &maxrec, w_selectobject(fdes, OBJ_NULL_BRUSH));
          st.cur_brush = OBJ_NULL_BRUSH;
        }
        acc(&total, &nrec, &maxrec, w_polyline(fdes, &g_array_index(pts, WmfPoint, 0), pts->len));
      }
      g_array_free(pts, TRUE);
    } else {
      /* a filled contour: start or extend the current same-colour group */
      if (pts->len < 3) {
        g_array_free(pts, TRUE);
        continue;
      }
      if (group->len > 0 && (!group_color_valid || color != group_color)) {
        flush_fill_group(fdes, group, group_cw, group_color, group_color_valid, &st, &total, &nrec,
                         &maxrec);
      }
      group_color = color;
      group_color_valid = TRUE;
      g_ptr_array_add(group, pts); /* group takes ownership */
      g_array_append_val(group_cw, list.clockwise);
    }
  }

  flush_fill_group(fdes, group, group_cw, group_color, group_color_valid, &st, &total, &nrec,
                   &maxrec);
  g_ptr_array_free(group, TRUE);
  g_array_free(group_cw, TRUE);

  if (st.created) {
    /* deselect and free the solid objects (the null objects are left in the
       table; the file ends immediately after) */
    if (st.cur_pen != OBJ_NULL_PEN)
      acc(&total, &nrec, &maxrec, w_selectobject(fdes, OBJ_NULL_PEN));
    if (st.cur_brush != OBJ_NULL_BRUSH)
      acc(&total, &nrec, &maxrec, w_selectobject(fdes, OBJ_NULL_BRUSH));
    acc(&total, &nrec, &maxrec, w_deleteobject(fdes, OBJ_SOLID_PEN));
    acc(&total, &nrec, &maxrec, w_deleteobject(fdes, OBJ_SOLID_BRUSH));
  }

  acc(&total, &nrec, &maxrec, w_eof(fdes));

  *nrec_out = nrec;
  *maxrec_out = maxrec;
  *nobj_out = st.created ? WMF_MAX_OBJECTS : 0;
  return total;
}

/* The placeable (Aldus) pre-header: a magic key, the bounding box in logical
   units, the units-per-inch, and a checksum over the ten words before it. */
static void write_placeable_header(FILE *fdes, int width, int height, double scale)
{
  guint16 words[10];
  guint16 checksum = 0;
  int i;

  words[0] = (guint16)(0x9AC6CDD7 & 0xFFFF);        /* key, low word */
  words[1] = (guint16)(0x9AC6CDD7 >> 16);           /* key, high word */
  words[2] = 0;                                     /* handle (unused) */
  words[3] = 0;                                     /* bounding box: left */
  words[4] = 0;                                     /* top */
  words[5] = (guint16)scaled_extent(width, scale);  /* right */
  words[6] = (guint16)scaled_extent(height, scale); /* bottom */
  words[7] = 96;                                    /* logical units per inch */
  words[8] = 0;                                     /* reserved, low word */
  words[9] = 0;                                     /* reserved, high word */

  for (i = 0; i < 10; i++) {
    write16(fdes, words[i]);
    checksum ^= words[i];
  }
  write16(fdes, checksum);
}

/* The standard METAHEADER (9 words): size and largest-record size are in
   16-bit words and include this header. */
static void write_metaheader(FILE *fdes, int body_words, int maxrec, int nobj)
{
  write16(fdes, 1);                         /* type: metafile in memory */
  write16(fdes, 9);                         /* header size in words */
  write16(fdes, 0x0300);                    /* version: Windows 3.0 */
  write32(fdes, (guint32)(9 + body_words)); /* total size in words */
  write16(fdes, (guint16)nobj);             /* max objects in the table */
  write32(fdes, (guint32)maxrec);           /* largest record in words */
  write16(fdes, 0);                         /* number of parameters (unused) */
}

int output_wmf_writer(FILE *file, gchar *name, int llx, int lly, int urx, int ury,
                      at_output_opts_type *opts, spline_list_array_type shape, at_msg_func msg_func,
                      gpointer msg_data, gpointer user_data)
{
  int width = urx, height = ury;
  int maxdim = width > height ? width : height;
  double scale = 1.0;
  int nrec, maxrec, nobj;
  int body_words;

  (void)name;
  (void)llx;
  (void)lly;
  (void)opts;
  (void)msg_func;
  (void)msg_data;
  (void)user_data;

  /* WMF coordinates are 16-bit signed: scale a larger image down to fit, so
     that geometry and bounds stay consistent instead of being clipped. */
  if (maxdim > WMF_COORD_MAX)
    scale = (double)WMF_COORD_MAX / (double)maxdim;

  /* size the body first (the headers carry the totals) */
  body_words = wmf_body(NULL, width, height, scale, shape, &nrec, &maxrec, &nobj);

  write_placeable_header(file, width, height, scale);
  write_metaheader(file, body_words, maxrec, nobj);
  wmf_body(file, width, height, scale, shape, &nrec, &maxrec, &nobj);

  return 0;
}
