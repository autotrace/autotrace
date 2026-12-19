/*
 * SPDX-FileCopyrightText: © 2026 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* autotrace-gobject.h: a consistent, GObject-Introspection-friendly API over
   libautotrace, for Python / JavaScript / Vala clients -- for example a GIMP 3
   plug-in that traces in-process instead of spawning the autotrace program.

   It is a thin wrapper over the classic at_* engine, which is unchanged.
   Everything here is named autotrace_* / Autotrace* (no at_ in the binding
   surface), takes and returns GLib types (GBytes, GFile, GCancellable, GError),
   and introspects cleanly: the typedefs are registered GBoxed/GObject types and
   there is no FILE* or raw buffer in the signatures.

   Typical use (Python):

     from gi.repository import Autotrace, Gio
     Autotrace.init()
     bmp  = Autotrace.Bitmap.new_from_file(Gio.File.new_for_path("logo.png"))
     opts = Autotrace.Options(color_count=8, centerline=True)
     res  = Autotrace.trace(bmp, opts, None, None)
     svg  = res.to_bytes("svg").get_data()
*/

#ifndef AUTOTRACE_GOBJECT_H
#define AUTOTRACE_GOBJECT_H

#include <gio/gio.h>
#include <glib-object.h>

#include "autotrace.h"

G_BEGIN_DECLS

/* Initialise the library; call once before anything else here.  This is the
   same autotrace_init() declared in autotrace.h, re-declared so the binding
   exposes it as Autotrace.init(). */
void autotrace_init(void);

/* The autotrace version string; if @long_format is TRUE it carries build
   details.  Autotrace.version() in the binding. */
const gchar *autotrace_version(gboolean long_format);

/* Drop messages below @level in the "autotrace" GLib log domain (see
   at_set_log_level in autotrace.h).  Autotrace.set_log_level() in the binding. */
void autotrace_set_log_level(GLogLevelFlags level);

/* --- Bitmap: an image to trace (opaque, boxed) --------------------------- *
 *
 * The handle types are opaque structs so GObject-Introspection registers them
 * as the boxed types AutotraceBitmap / AutotraceResult.  A pointer to one is
 * really a pointer to the engine's at_bitmap / at_spline_list_array_type; the
 * wrapper only casts, it never copies the struct into its own layout. */

typedef struct _AutotraceBitmap AutotraceBitmap;

#define AUTOTRACE_TYPE_BITMAP (autotrace_bitmap_get_type())
GType autotrace_bitmap_get_type(void);

/* A bitmap of WIDTH x HEIGHT pixels, CHANNELS samples each (1 = grey, 3 = RGB).
   DATA holds WIDTH*HEIGHT*CHANNELS bytes, row-major from the top-left; its
   contents are copied, so DATA may be freed afterwards.  Returns NULL if DATA
   is the wrong size. */
AutotraceBitmap *autotrace_bitmap_new(guint width, guint height, guint channels, GBytes *data);

/* Read a bitmap from FILE, its format taken from the name's extension.  Returns
   NULL and sets ERROR (AT_ERROR domain) if the format is unknown or the file
   can't be read. */
AutotraceBitmap *autotrace_bitmap_new_from_file(GFile *file, GError **error);

AutotraceBitmap *autotrace_bitmap_copy(AutotraceBitmap *bitmap);
void autotrace_bitmap_free(AutotraceBitmap *bitmap);

guint autotrace_bitmap_get_width(AutotraceBitmap *bitmap);
guint autotrace_bitmap_get_height(AutotraceBitmap *bitmap);

/* --- Options: tracing settings (a GObject; each setting is a property) ---- *
 *
 * Construct with defaults and override properties, e.g. in Python
 *   Autotrace.Options(color_count=8, centerline=True)
 * or in C with g_object_new().  The properties mirror the most-used fields of
 * at_fitting_opts_type:
 *
 *   color-count         guint    0 (no reduction) .. 256
 *   centerline          boolean  trace a centerline rather than an outline
 *   centerline-method   string   "rosenfeld" (default) or "cat"
 *   preserve-width      boolean  keep stroke width on a centerline trace
 *   error-threshold     double   subdivide curves off by more than this
 *   filter-iterations   guint    smoothing passes before fitting
 *   corner-threshold    double   corner angle, in degrees
 *   despeckle-level     guint    0 .. 20
 *   despeckle-tightness double   0.0 .. 8.0
 *   background-color    string   "RRGGBB" hex to drop, or "" for none
 */

#define AUTOTRACE_TYPE_OPTIONS (autotrace_options_get_type())
G_DECLARE_FINAL_TYPE(AutotraceOptions, autotrace_options, AUTOTRACE, OPTIONS, GObject)

AutotraceOptions *autotrace_options_new(void);

/* --- Result: the traced splines (opaque, boxed) -------------------------- */

typedef struct _AutotraceResult AutotraceResult;

#define AUTOTRACE_TYPE_RESULT (autotrace_result_get_type())
GType autotrace_result_get_type(void);

AutotraceResult *autotrace_result_copy(AutotraceResult *result);
void autotrace_result_free(AutotraceResult *result);

/* Serialise RESULT to vector FORMAT ("svg", "eps", "dxf", ...; chosen by the
   output handler for that suffix) as freshly allocated bytes.  Returns NULL and
   sets ERROR (AT_ERROR domain) for an unknown format or a writer failure. */
GBytes *autotrace_result_to_bytes(AutotraceResult *result, const gchar *format, GError **error);

/* --- Tracing ------------------------------------------------------------- */

/* Called repeatedly during a trace with a fraction in 0.0 .. 1.0. */
typedef void (*AutotraceProgressFunc)(gfloat fraction, gpointer user_data);

/* Trace BITMAP with OPTIONS (NULL = defaults).  BITMAP is not modified (it is
   traced through a private copy).  If CANCELLABLE is cancelled the trace stops
   and returns NULL with AT_ERROR_CANCELLED.  PROGRESS, if non-NULL, is called
   with the completion fraction.  Returns NULL and sets ERROR on failure. */
AutotraceResult *autotrace_trace(AutotraceBitmap *bitmap, AutotraceOptions *options,
                                 GCancellable *cancellable, AutotraceProgressFunc progress,
                                 gpointer user_data, GError **error);

G_END_DECLS

#endif /* not AUTOTRACE_GOBJECT_H */
