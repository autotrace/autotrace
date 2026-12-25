#!/usr/bin/env python3

# SPDX-FileCopyrightText: © 2026 Peter Lemenkov
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""AutoTrace: trace the active image to editable vector paths, inside GIMP.

This is a GIMP 3 plug-in that vectorises a layer with libautotrace, driving the
library in-process through its GObject-Introspection API
(``gi.repository.Autotrace``).  It works on any platform where libautotrace and
its typelib are installed.

The visible image is handed to the library as raw pixels in memory -- no
temporary files, and no separate ``autotrace`` program -- traced, and the
resulting SVG is imported as editable GIMP paths.  Optionally the same SVG is
rasterised into a new layer.
"""

import sys

import gi

gi.require_version("Gimp", "3.0")
from gi.repository import Gimp  # noqa: E402
gi.require_version("Gegl", "0.4")
from gi.repository import Gegl  # noqa: E402
gi.require_version("GdkPixbuf", "2.0")
from gi.repository import GdkPixbuf  # noqa: E402
from gi.repository import Gio  # noqa: E402
from gi.repository import GLib  # noqa: E402
from gi.repository import GObject  # noqa: E402

gi.require_version("Autotrace", "5.0")
from gi.repository import Autotrace  # noqa: E402

ERROR_DOMAIN = GLib.quark_from_string("autotrace-gimp")


def _(message):
    return GLib.dgettext(None, message)


def N_(message):
    return message


def _on_progress(fraction, _user_data):
    Gimp.progress_update(fraction)


def trace(procedure, run_mode, image, drawables, config, data):
    if run_mode == Gimp.RunMode.INTERACTIVE:
        gi.require_version("GimpUi", "3.0")
        from gi.repository import GimpUi

        GimpUi.init("python-fu-autotrace")
        dialog = GimpUi.ProcedureDialog(procedure=procedure, config=config)
        dialog.fill(None)
        if not dialog.run():
            dialog.destroy()
            return procedure.new_return_values(Gimp.PDBStatusType.CANCEL, GLib.Error())
        dialog.destroy()

    opts = Autotrace.Options(
        color_count=config.get_property("color-count"),
        centerline=config.get_property("centerline"),
        centerline_method=("cat" if config.get_property("centerline-cat") else "rosenfeld"),
        preserve_width=config.get_property("preserve-width"),
        error_threshold=config.get_property("error-threshold"),
        filter_iterations=config.get_property("filter-iterations"),
        despeckle_level=config.get_property("despeckle-level"),
        despeckle_tightness=config.get_property("despeckle-tightness"),
        background_color=("FFFFFF" if config.get_property("drop-white-background") else ""),
    )
    merge_paths = config.get_property("merge-paths")
    render_layer = config.get_property("render-layer")

    Gimp.context_push()
    image.undo_group_start()

    status = Gimp.PDBStatusType.SUCCESS
    error = GLib.Error()
    try:
        # Flatten a throwaway copy so transparency is composited over the
        # background; everything here stays in memory, no files are written.
        scratch = image.duplicate()
        # The pixels are read as R'G'B' u8 below; convert indexed images to RGB
        # first so the palette is resolved before flattening.
        if scratch.get_base_type() == Gimp.ImageBaseType.INDEXED:
            scratch.convert_rgb()
        layer = scratch.flatten()
        width = layer.get_width()
        height = layer.get_height()

        # The tracing engine stores coordinates as 32-bit floats, so it caps
        # each dimension at 2**24 px (issue #558).  Report that clearly rather
        # than letting the bitmap constructor fail with "returned NULL".
        if width > 16777216 or height > 16777216:
            scratch.delete()
            raise ValueError(_("AutoTrace cannot trace an image larger than 16777216 pixels "
                               "in either dimension; this one is %d\u00d7%d.") % (width, height))

        # Read the composited pixels straight out of GEGL as packed R'G'B' u8.
        rect = Gegl.Rectangle.new(0, 0, width, height)
        pixels = bytes(layer.get_buffer().get(rect, 1.0, "R'G'B' u8", Gegl.AbyssPolicy.CLAMP))
        scratch.delete()

        # Trace in-process through the GObject API.
        Gimp.progress_init(_("AutoTrace: tracing\u2026"))
        Autotrace.init()
        # Match the autotrace program's init_logging(): set a log level and
        # enable message filtering.  Without it libautotrace's fitting stage
        # runs single-threaded (fit.c n_threads() returns 1 unless a level is
        # set) and formats per-point debug messages only to discard them.
        Autotrace.set_log_level(GLib.LogLevelFlags.LEVEL_WARNING)
        bitmap = Autotrace.Bitmap.new(width, height, 3, GLib.Bytes.new(pixels))
        result = Autotrace.trace(bitmap, opts, None, _on_progress, None)
        svg = result.to_bytes("svg").get_data()
        Gimp.progress_update(1.0)

        # Import the traced outlines as editable GIMP paths.
        image.import_paths_from_string(svg.decode("utf-8"), len(svg), merge_paths, True)

        # Optionally rasterise the same SVG into a new layer.
        if render_layer:
            stream = Gio.MemoryInputStream.new_from_bytes(GLib.Bytes.new(svg))
            pixbuf = GdkPixbuf.Pixbuf.new_from_stream_at_scale(stream, width, height, False, None)
            base_type = image.get_base_type()
            if base_type == Gimp.ImageBaseType.RGB:
                rendered = Gimp.Layer.new_from_pixbuf(image, _("AutoTrace"), pixbuf,
                                                      100.0, Gimp.LayerMode.NORMAL, 0.0, 1.0)
            else:
                # Gimp.Layer.new_from_pixbuf accepts only RGB images, so for a
                # grey or indexed image build a layer in the image's own mode
                # and copy the rasterised pixels through GEGL, which converts
                # the RGBA data to grey or to the image's colour map.
                layer_type = (Gimp.ImageType.GRAYA_IMAGE
                              if base_type == Gimp.ImageBaseType.GRAY
                              else Gimp.ImageType.INDEXEDA_IMAGE)
                rendered = Gimp.Layer.new(image, _("AutoTrace"), width, height,
                                          layer_type, 100.0, Gimp.LayerMode.NORMAL)
                if not pixbuf.get_has_alpha():
                    pixbuf = pixbuf.add_alpha(False, 0, 0, 0)
                stride = pixbuf.get_rowstride()
                raw = pixbuf.get_pixels()
                row = width * 4
                packed = b"".join(raw[y * stride:y * stride + row] for y in range(height))
                buffer = rendered.get_buffer()
                buffer.set(Gegl.Rectangle.new(0, 0, width, height), "R'G'B'A u8", packed)
                buffer.flush()
                rendered.update(0, 0, width, height)
            image.insert_layer(rendered, None, -1)

        Gimp.displays_flush()
    except GLib.Error as err:
        status = Gimp.PDBStatusType.EXECUTION_ERROR
        error = err
    except Exception as err:  # noqa: BLE001 - report any failure back to GIMP
        status = Gimp.PDBStatusType.EXECUTION_ERROR
        error = GLib.Error.new_literal(ERROR_DOMAIN, str(err), 0)
    finally:
        image.undo_group_end()
        Gimp.context_pop()

    return procedure.new_return_values(status, error)


class AutoTrace(Gimp.PlugIn):
    def do_set_i18n(self, procname):
        return False

    def do_query_procedures(self):
        return ["plug-in-autotrace"]

    def do_create_procedure(self, name):
        procedure = Gimp.ImageProcedure.new(self, name, Gimp.PDBProcType.PLUGIN, trace, None)
        procedure.set_image_types("RGB*, GRAY*, INDEXED*")
        procedure.set_sensitivity_mask(Gimp.ProcedureSensitivityMask.DRAWABLE |
                                       Gimp.ProcedureSensitivityMask.DRAWABLES)
        procedure.set_documentation(
            _("Trace the image to vector paths with AutoTrace"),
            _("Vectorise the image with libautotrace and import the result as "
              "editable paths, optionally with a rendered layer."),
            name)
        procedure.set_menu_label(_("_AutoTrace\u2026"))
        procedure.set_attribution("Peter Lemenkov", "Peter Lemenkov", "2026")
        procedure.add_menu_path("<Image>/Filters/Render")

        flags = GObject.ParamFlags.READWRITE
        procedure.add_int_argument(
            "color-count", _("_Colors"),
            _("Number of colors to reduce to, 0 keeps them all"), 0, 256, 0, flags)
        procedure.add_boolean_argument(
            "centerline", _("C_enterline"),
            _("Trace a centerline (strokes) instead of outlines"), False, flags)
        procedure.add_boolean_argument(
            "centerline-cat", _("Use CAT centerline _method"),
            _("Use the chordal-axis centerline method (only when Centerline is on)"), False, flags)
        procedure.add_boolean_argument(
            "preserve-width", _("Preserve line _width"),
            _("Keep stroke width on a centerline trace"), False, flags)
        procedure.add_double_argument(
            "error-threshold", _("Error _threshold"),
            _("Subdivide curves that are off by more pixels than this"), 0.0, 100.0, 2.0, flags)
        procedure.add_int_argument(
            "filter-iterations", _("Filter _iterations"),
            _("Smoothing passes before fitting"), 0, 100, 4, flags)
        procedure.add_int_argument(
            "despeckle-level", _("_Despeckle level"),
            _("Speckle size to drop, 0 disables despeckling"), 0, 20, 0, flags)
        procedure.add_double_argument(
            "despeckle-tightness", _("Despeckle ti_ghtness"),
            _("Despeckle color tightness"), 0.0, 8.0, 2.0, flags)
        procedure.add_boolean_argument(
            "drop-white-background", _("Ignore white _background"),
            _("Treat white as the background and leave it untraced"), True, flags)
        procedure.add_boolean_argument(
            "merge-paths", _("_Merge into one path"),
            _("Import all outlines as a single path rather than one per color"), False, flags)
        procedure.add_boolean_argument(
            "render-layer", _("Also add a _rendered layer"),
            _("Add a raster layer rendered from the traced SVG"), True, flags)

        return procedure


Gimp.main(AutoTrace.__gtype__, sys.argv)
