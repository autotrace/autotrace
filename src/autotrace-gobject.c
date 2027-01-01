/*
 * SPDX-FileCopyrightText: © 2026 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* autotrace-gobject.c: the GObject-Introspection-friendly API declared in
   autotrace-gobject.h.  A thin wrapper over the classic at_* engine; it adds no
   tracing logic of its own, only GLib-idiomatic types and I/O.

   The opaque AutotraceBitmap / AutotraceResult handles are the engine's
   at_bitmap / at_spline_list_array_type objects behind a cast; these two macros
   name the conversion. */

/* open_memstream() is POSIX.1-2008 and fopencookie() is a GNU extension; under
   -std=c17 both declarations are hidden unless we ask for the API before the
   first system header.  _GNU_SOURCE is a superset of _POSIX_C_SOURCE 200809L,
   so it keeps open_memstream() visible too. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "config.h"
#include "autotrace-private.h"

#include "autotrace-gobject.h"
#include "private.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define AT_BITMAP(b) ((at_bitmap *)(b))
#define AT_SPLINES(r) ((at_spline_list_array_type *)(r))

/* --- Library (thin re-exports of at_* entry points) ---------------------- */

const gchar *autotrace_version(gboolean long_format)
{
  return at_version(long_format);
}

void autotrace_set_log_level(GLogLevelFlags level)
{
  at_set_log_level(level);
}

/* --- Bitmap (boxed over at_bitmap) --------------------------------------- */

/**
 * autotrace_bitmap_copy: (skip)
 * @bitmap: a bitmap
 *
 * Returns: (transfer full): a deep copy of @bitmap
 */
AutotraceBitmap *autotrace_bitmap_copy(AutotraceBitmap *bitmap)
{
  return bitmap ? (AutotraceBitmap *)at_bitmap_copy(AT_BITMAP(bitmap)) : NULL;
}

void autotrace_bitmap_free(AutotraceBitmap *bitmap)
{
  at_bitmap_free(AT_BITMAP(bitmap)); /* at_bitmap_free(NULL) is a no-op */
}

G_DEFINE_BOXED_TYPE(AutotraceBitmap, autotrace_bitmap, autotrace_bitmap_copy, autotrace_bitmap_free)

/**
 * autotrace_bitmap_new:
 * @width: width in pixels, &gt; 0
 * @height: height in pixels, &gt; 0
 * @channels: samples per pixel: 1 (grey) or 3 (RGB)
 * @data: the pixels, @width * @height * @channels bytes, row-major from the
 *   top-left; copied, so it may be freed afterwards
 *
 * Returns: (transfer full) (nullable): a new bitmap, or %NULL if @data is the
 *   wrong size
 */
AutotraceBitmap *autotrace_bitmap_new(guint width, guint height, guint channels, GBytes *data)
{
  g_return_val_if_fail(data != NULL, NULL);
  g_return_val_if_fail(width > 0 && height > 0 && channels > 0, NULL);
  /* at_bitmap_new now takes 32-bit width and height (issue #558), but reject
     dimensions whose coordinates would lose precision as 32-bit floats, or
     whose byte count would overflow gsize, before allocating. */
  g_return_val_if_fail(at_bitmap_dimensions_ok(width, height, channels), NULL);

  gsize size = 0;
  gconstpointer bytes = g_bytes_get_data(data, &size);
  gsize need = (gsize)width * (gsize)height * (gsize)channels;
  if (size != need)
    return NULL;

  at_bitmap *bitmap = at_bitmap_new(width, height, channels);
  if (bitmap == NULL)
    return NULL;
  if (size > 0)
    memcpy(bitmap->bitmap, bytes, size);
  return (AutotraceBitmap *)bitmap;
}

/**
 * autotrace_bitmap_new_from_file:
 * @file: the image file; its format is taken from the name's extension
 * @error: return location for an error, or %NULL
 *
 * Returns: (transfer full) (nullable): a new bitmap, or %NULL with @error set
 *   (AT_ERROR domain) if the format is unknown or the file can't be read
 */
AutotraceBitmap *autotrace_bitmap_new_from_file(GFile *file, GError **error)
{
  g_return_val_if_fail(G_IS_FILE(file), NULL);
  g_return_val_if_fail(error == NULL || *error == NULL, NULL);

  gchar *path = g_file_get_path(file);
  if (path == NULL) {
    g_set_error_literal(error, AT_ERROR, AT_ERROR_OPEN, "autotrace can only read a local file");
    return NULL;
  }

  at_bitmap_reader *reader = at_input_get_handler(path);
  if (reader == NULL) {
    g_set_error(error, AT_ERROR, AT_ERROR_FORMAT, "no input handler for '%s'", path);
    g_free(path);
    return NULL;
  }

  at_bitmap *bitmap = at_bitmap_read_with_error(reader, path, NULL, NULL, NULL, error);
  g_free(path);
  return (AutotraceBitmap *)bitmap;
}

guint autotrace_bitmap_get_width(AutotraceBitmap *bitmap)
{
  g_return_val_if_fail(bitmap != NULL, 0);
  return at_bitmap_get_width(AT_BITMAP(bitmap));
}

guint autotrace_bitmap_get_height(AutotraceBitmap *bitmap)
{
  g_return_val_if_fail(bitmap != NULL, 0);
  return at_bitmap_get_height(AT_BITMAP(bitmap));
}

/* --- Options (GObject over at_fitting_opts_type) ------------------------- */

struct _AutotraceOptions {
  GObject parent_instance;
  at_fitting_opts_type *opts;
};

G_DEFINE_FINAL_TYPE(AutotraceOptions, autotrace_options, G_TYPE_OBJECT)

enum {
  PROP_0,
  PROP_COLOR_COUNT,
  PROP_CENTERLINE,
  PROP_CENTERLINE_METHOD,
  PROP_PRESERVE_WIDTH,
  PROP_ERROR_THRESHOLD,
  PROP_FILTER_ITERATIONS,
  PROP_CORNER_THRESHOLD,
  PROP_DESPECKLE_LEVEL,
  PROP_DESPECKLE_TIGHTNESS,
  PROP_BACKGROUND_COLOR,
  N_PROPS
};

static GParamSpec *autotrace_options_props[N_PROPS];

static void autotrace_options_init(AutotraceOptions *self)
{
  self->opts = at_fitting_opts_new(); /* real defaults; properties override */
}

static void autotrace_options_finalize(GObject *object)
{
  AutotraceOptions *self = AUTOTRACE_OPTIONS(object);
  at_fitting_opts_free(self->opts);
  G_OBJECT_CLASS(autotrace_options_parent_class)->finalize(object);
}

static void autotrace_options_set_property(GObject *object, guint prop_id, const GValue *value,
                                           GParamSpec *pspec)
{
  AutotraceOptions *self = AUTOTRACE_OPTIONS(object);
  at_fitting_opts_type *o = self->opts;

  switch (prop_id) {
  case PROP_COLOR_COUNT:
    o->color_count = g_value_get_uint(value);
    break;
  case PROP_CENTERLINE:
    o->centerline = g_value_get_boolean(value);
    break;
  case PROP_CENTERLINE_METHOD: {
    const gchar *s = g_value_get_string(value);
    o->centerline_method =
        (s && g_ascii_strcasecmp(s, "cat") == 0) ? AT_CENTERLINE_CAT : AT_CENTERLINE_ROSENFELD;
    break;
  }
  case PROP_PRESERVE_WIDTH:
    o->preserve_width = g_value_get_boolean(value);
    break;
  case PROP_ERROR_THRESHOLD:
    o->error_threshold = (gfloat)g_value_get_double(value);
    break;
  case PROP_FILTER_ITERATIONS:
    o->filter_iterations = g_value_get_uint(value);
    break;
  case PROP_CORNER_THRESHOLD:
    o->corner_threshold = (gfloat)g_value_get_double(value);
    break;
  case PROP_DESPECKLE_LEVEL:
    o->despeckle_level = g_value_get_uint(value);
    break;
  case PROP_DESPECKLE_TIGHTNESS:
    o->despeckle_tightness = (gfloat)g_value_get_double(value);
    break;
  case PROP_BACKGROUND_COLOR: {
    const gchar *s = g_value_get_string(value);
    if (o->background_color != NULL) {
      at_color_free(o->background_color);
      o->background_color = NULL;
    }
    if (s != NULL && *s != '\0')
      o->background_color = at_color_parse(s, NULL); /* NULL on a bad string */
    break;
  }
  default:
    G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
  }
}

static void autotrace_options_get_property(GObject *object, guint prop_id, GValue *value,
                                           GParamSpec *pspec)
{
  AutotraceOptions *self = AUTOTRACE_OPTIONS(object);
  const at_fitting_opts_type *o = self->opts;

  switch (prop_id) {
  case PROP_COLOR_COUNT:
    g_value_set_uint(value, o->color_count);
    break;
  case PROP_CENTERLINE:
    g_value_set_boolean(value, o->centerline);
    break;
  case PROP_CENTERLINE_METHOD:
    g_value_set_string(value, o->centerline_method == AT_CENTERLINE_CAT ? "cat" : "rosenfeld");
    break;
  case PROP_PRESERVE_WIDTH:
    g_value_set_boolean(value, o->preserve_width);
    break;
  case PROP_ERROR_THRESHOLD:
    g_value_set_double(value, o->error_threshold);
    break;
  case PROP_FILTER_ITERATIONS:
    g_value_set_uint(value, o->filter_iterations);
    break;
  case PROP_CORNER_THRESHOLD:
    g_value_set_double(value, o->corner_threshold);
    break;
  case PROP_DESPECKLE_LEVEL:
    g_value_set_uint(value, o->despeckle_level);
    break;
  case PROP_DESPECKLE_TIGHTNESS:
    g_value_set_double(value, o->despeckle_tightness);
    break;
  case PROP_BACKGROUND_COLOR:
    if (o->background_color == NULL) {
      g_value_set_string(value, "");
    } else {
      gchar hex[7];
      g_snprintf(hex, sizeof hex, "%02X%02X%02X", o->background_color->r, o->background_color->g,
                 o->background_color->b);
      g_value_set_string(value, hex);
    }
    break;
  default:
    G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
  }
}

static void autotrace_options_class_init(AutotraceOptionsClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS(klass);
  object_class->finalize = autotrace_options_finalize;
  object_class->set_property = autotrace_options_set_property;
  object_class->get_property = autotrace_options_get_property;

  GParamFlags f = G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS;
  autotrace_options_props[PROP_COLOR_COUNT] =
      g_param_spec_uint("color-count", "Color count",
                        "Number of colors to reduce to (0 = no reduction)", 0, 256, 0, f);
  autotrace_options_props[PROP_CENTERLINE] = g_param_spec_boolean(
      "centerline", "Centerline", "Trace a centerline, not an outline", FALSE, f);
  autotrace_options_props[PROP_CENTERLINE_METHOD] =
      g_param_spec_string("centerline-method", "Centerline method",
                          "Centerline algorithm: \"rosenfeld\" or \"cat\"", "rosenfeld", f);
  autotrace_options_props[PROP_PRESERVE_WIDTH] = g_param_spec_boolean(
      "preserve-width", "Preserve width", "Keep stroke width on a centerline trace", FALSE, f);
  autotrace_options_props[PROP_ERROR_THRESHOLD] = g_param_spec_double(
      "error-threshold", "Error threshold", "Subdivide curves off by more pixels than this", 0.0,
      G_MAXDOUBLE, 2.0, f);
  autotrace_options_props[PROP_FILTER_ITERATIONS] = g_param_spec_uint(
      "filter-iterations", "Filter iterations", "Smoothing passes before fitting", 0, 1000, 4, f);
  autotrace_options_props[PROP_CORNER_THRESHOLD] = g_param_spec_double(
      "corner-threshold", "Corner threshold", "Corner angle, in degrees", 0.0, 360.0, 100.0, f);
  autotrace_options_props[PROP_DESPECKLE_LEVEL] = g_param_spec_uint(
      "despeckle-level", "Despeckle level", "Speckle size to drop (0 = none)", 0, 20, 0, f);
  autotrace_options_props[PROP_DESPECKLE_TIGHTNESS] = g_param_spec_double(
      "despeckle-tightness", "Despeckle tightness", "Despeckle color tightness", 0.0, 8.0, 2.0, f);
  autotrace_options_props[PROP_BACKGROUND_COLOR] =
      g_param_spec_string("background-color", "Background color",
                          "\"RRGGBB\" hex color to drop, or \"\" for none", "", f);

  g_object_class_install_properties(object_class, N_PROPS, autotrace_options_props);
}

/**
 * autotrace_options_new:
 *
 * Returns: (transfer full): tracing options set to their defaults
 */
AutotraceOptions *autotrace_options_new(void)
{
  return g_object_new(AUTOTRACE_TYPE_OPTIONS, NULL);
}

/* --- Result (boxed over at_spline_list_array_type) ----------------------- */

/**
 * autotrace_result_copy: (skip)
 * @result: a trace result
 *
 * Returns: (transfer full): a deep copy of @result
 */
AutotraceResult *autotrace_result_copy(AutotraceResult *result)
{
  if (result == NULL)
    return NULL;

  at_spline_list_array_type *src = AT_SPLINES(result);
  at_spline_list_array_type *copy = g_new(at_spline_list_array_type, 1);
  *copy = *src; /* scalars, bbox, centerline/preserve_width/width_weight_factor */
  copy->background_color = src->background_color ? at_color_copy(src->background_color) : NULL;

  if (src->length > 0 && src->data != NULL) {
    copy->data = g_memdup2(src->data, (gsize)src->length * sizeof(at_spline_list_type));
    for (unsigned i = 0; i < src->length; i++) {
      const at_spline_list_type *s = &src->data[i];
      at_spline_list_type *d = &copy->data[i];
      d->data = (s->length > 0 && s->data)
                    ? g_memdup2(s->data, (gsize)s->length * sizeof(at_spline_type))
                    : NULL;
      if (s->gradient != NULL) {
        d->gradient = g_memdup2(s->gradient, sizeof(at_gradient));
        d->gradient->stops = (s->gradient->n_stops > 0 && s->gradient->stops)
                                 ? g_memdup2(s->gradient->stops,
                                             (gsize)s->gradient->n_stops * sizeof(at_gradient_stop))
                                 : NULL;
      }
    }
  } else {
    copy->data = NULL;
  }
  return (AutotraceResult *)copy;
}

void autotrace_result_free(AutotraceResult *result)
{
  if (result != NULL)
    at_splines_free(AT_SPLINES(result));
}

G_DEFINE_BOXED_TYPE(AutotraceResult, autotrace_result, autotrace_result_copy, autotrace_result_free)

#ifdef HAVE_FOPENCOOKIE
/* A growable in-memory sink for fopencookie().  Unlike open_memstream(), which
   on glibc truncates silently when its buffer cannot be grown (realloc returns
   NULL) and leaves neither ferror() nor fflush() able to report it, this owns
   the buffer and records the allocation failure in `oom`, so a short serialise
   is always detected -- see autotrace_result_to_bytes(). */
typedef struct {
  char *buf;
  size_t len, cap;
  gboolean oom;
} mem_sink;

static ssize_t mem_sink_write(void *cookie, const char *data, size_t size)
{
  mem_sink *s = cookie;
  if (s->oom)
    return -1;
  if (size > SIZE_MAX - s->len) { /* would overflow the length */
    s->oom = TRUE;
    errno = ENOMEM;
    return -1;
  }
  if (s->len + size > s->cap) {
    size_t cap = s->cap ? s->cap : 4096;
    while (cap < s->len + size) {
      if (cap > SIZE_MAX / 2) {
        cap = s->len + size; /* final step: no doubling headroom left */
        break;
      }
      cap *= 2;
    }
    char *nb = g_try_realloc(s->buf, cap);
    if (nb == NULL) {
      s->oom = TRUE;
      errno = ENOMEM;
      return -1;
    }
    s->buf = nb;
    s->cap = cap;
  }
  memcpy(s->buf + s->len, data, size);
  s->len += size;
  return (ssize_t)size;
}
#endif

/**
 * autotrace_result_to_bytes:
 * @result: a trace result
 * @format: a vector format: "svg", "eps", "dxf", ... (an output handler suffix)
 * @error: return location for an error, or %NULL
 *
 * Returns: (transfer full) (nullable): the serialised drawing, or %NULL with
 *   @error set (AT_ERROR domain) for an unknown format or a writer failure
 */
GBytes *autotrace_result_to_bytes(AutotraceResult *result, const gchar *format, GError **error)
{
  g_return_val_if_fail(result != NULL, NULL);
  g_return_val_if_fail(format != NULL, NULL);
  g_return_val_if_fail(error == NULL || *error == NULL, NULL);

  at_spline_writer *writer = at_output_get_handler_by_suffix(format);
  if (writer == NULL) {
    g_set_error(error, AT_ERROR, AT_ERROR_UNSUPPORTED, "no output handler for format '%s'", format);
    return NULL;
  }

  gchar *name = g_strconcat("image.", format, NULL);

#if defined(HAVE_FOPENCOOKIE)
  /* Serialise to a growing memory buffer we own.  When the buffer cannot be
     grown, mem_sink_write() returns -1, which sets the stream's error
     indicator, so the fflush()/ferror() guard inside at_splines_write_with_error()
     reports the failure -- the same guard that glibc's open_memstream() defeats
     by truncating silently without setting ferror().  mem_sink.oom is a second,
     independent check in case a libc does not propagate the short write. */
  mem_sink sink = {NULL, 0, 0, FALSE};
  cookie_io_functions_t io = {NULL, mem_sink_write, NULL, NULL};
  FILE *fp = fopencookie(&sink, "w", io);
  if (fp == NULL) {
    g_set_error(error, AT_ERROR, AT_ERROR_FAILED, "cannot open a memory stream: %s",
                g_strerror(errno));
    g_free(name);
    g_free(sink.buf);
    return NULL;
  }

  gboolean ok =
      at_splines_write_with_error(writer, fp, name, NULL, AT_SPLINES(result), NULL, NULL, error);
  g_free(name);

  /* fclose() flushes any buffered data through mem_sink_write() first. */
  if (fclose(fp) != 0 && ok) {
    g_set_error(error, AT_ERROR, AT_ERROR_FAILED, "cannot serialise the trace: %s",
                g_strerror(errno));
    ok = FALSE;
  }
  if (ok && sink.oom) {
    g_set_error_literal(error, AT_ERROR, AT_ERROR_FAILED, "out of memory serialising the trace");
    ok = FALSE;
  }
  if (!ok) {
    g_free(sink.buf);
    return NULL;
  }
  return g_bytes_new_take(sink.buf, sink.len);
#elif defined(HAVE_OPEN_MEMSTREAM)
  /* Serialise straight to a growing memory buffer: no temporary file. */
  char *buffer = NULL;
  size_t size = 0;
  FILE *fp = open_memstream(&buffer, &size);
  if (fp == NULL) {
    g_set_error(error, AT_ERROR, AT_ERROR_FAILED, "cannot open a memory stream: %s",
                g_strerror(errno));
    g_free(name);
    return NULL;
  }

  gboolean ok =
      at_splines_write_with_error(writer, fp, name, NULL, AT_SPLINES(result), NULL, NULL, error);
  g_free(name);

  /* open_memstream() updates buffer/size only when the stream is flushed, which
     fclose() does; close it unconditionally so the stream never leaks. */
  if (fclose(fp) != 0 && ok) {
    g_set_error(error, AT_ERROR, AT_ERROR_FAILED, "cannot serialise the trace: %s",
                g_strerror(errno));
    ok = FALSE;
  }
  if (!ok) {
    free(buffer);
    return NULL;
  }

  GBytes *bytes = g_bytes_new(buffer, size);
  free(buffer);
  return bytes;
#else
  /* No open_memstream() (e.g. Windows): round-trip through a temporary file. */
  FILE *fp = tmpfile();
  if (fp == NULL) {
    g_set_error(error, AT_ERROR, AT_ERROR_FAILED, "cannot open a temporary file: %s",
                g_strerror(errno));
    g_free(name);
    return NULL;
  }

  gboolean ok =
      at_splines_write_with_error(writer, fp, name, NULL, AT_SPLINES(result), NULL, NULL, error);
  g_free(name);
  if (!ok) {
    fclose(fp);
    return NULL;
  }

  if (fflush(fp) != 0 || fseek(fp, 0, SEEK_END) != 0) {
    g_set_error(error, AT_ERROR, AT_ERROR_FAILED, "cannot read back the trace: %s",
                g_strerror(errno));
    fclose(fp);
    return NULL;
  }
  long len = ftell(fp);
  if (len < 0) {
    g_set_error(error, AT_ERROR, AT_ERROR_FAILED, "cannot size the trace: %s", g_strerror(errno));
    fclose(fp);
    return NULL;
  }
  rewind(fp);

  guint8 *buffer = g_malloc((gsize)len);
  size_t got = fread(buffer, 1, (size_t)len, fp);
  fclose(fp);
  if (got != (size_t)len) {
    g_free(buffer);
    g_set_error_literal(error, AT_ERROR, AT_ERROR_FAILED, "short read of the trace");
    return NULL;
  }
  return g_bytes_new_take(buffer, (gsize)len);
#endif
}

/* --- Tracing ------------------------------------------------------------- */

typedef struct {
  AutotraceProgressFunc func;
  gpointer user_data;
} ProgressBridge;

static void trace_progress_cb(gfloat fraction, gpointer data)
{
  ProgressBridge *bridge = data;
  bridge->func(fraction, bridge->user_data);
}

static gboolean trace_cancel_cb(gpointer data)
{
  return g_cancellable_is_cancelled(G_CANCELLABLE(data));
}

/**
 * autotrace_trace:
 * @bitmap: the image to trace; not modified
 * @options: (nullable): the tracing options, or %NULL for the defaults
 * @cancellable: (nullable): a #GCancellable, or %NULL
 * @progress: (scope call) (closure user_data) (nullable): called with the
 *   completion fraction (0.0 .. 1.0) during the trace, or %NULL
 * @user_data: data for @progress
 * @error: return location for an error, or %NULL
 *
 * Returns: (transfer full) (nullable): the traced splines, or %NULL with @error
 *   set -- AT_ERROR_CANCELLED if @cancellable was cancelled
 */
AutotraceResult *autotrace_trace(AutotraceBitmap *bitmap, AutotraceOptions *options,
                                 GCancellable *cancellable, AutotraceProgressFunc progress,
                                 gpointer user_data, GError **error)
{
  g_return_val_if_fail(bitmap != NULL, NULL);
  g_return_val_if_fail(options == NULL || AUTOTRACE_IS_OPTIONS(options), NULL);
  g_return_val_if_fail(cancellable == NULL || G_IS_CANCELLABLE(cancellable), NULL);
  g_return_val_if_fail(error == NULL || *error == NULL, NULL);

  /* at_splines_trace modifies its bitmap; trace a private copy so the caller's
     bitmap can be reused. */
  at_bitmap *scratch = at_bitmap_copy(AT_BITMAP(bitmap));
  if (scratch == NULL) {
    g_set_error_literal(error, AT_ERROR, AT_ERROR_FAILED, "out of memory copying the bitmap");
    return NULL;
  }

  at_fitting_opts_type *opts = options ? options->opts : NULL;
  gboolean own_opts = FALSE;
  if (opts == NULL) {
    opts = at_fitting_opts_new();
    own_opts = TRUE;
  }

  ProgressBridge bridge = {progress, user_data};
  at_splines_type *result = at_splines_trace(
      scratch, opts, NULL, NULL, progress ? trace_progress_cb : NULL, progress ? &bridge : NULL,
      cancellable ? trace_cancel_cb : NULL, cancellable, error);

  at_bitmap_free(scratch);
  if (own_opts)
    at_fitting_opts_free(opts);
  return (AutotraceResult *)result;
}
