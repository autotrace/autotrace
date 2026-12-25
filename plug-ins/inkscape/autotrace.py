#! /usr/bin/python3 -sP
# SPDX-FileCopyrightText: 2026 Peter Lemenkov <lemenkov@gmail.com>
#
# SPDX-License-Identifier: GPL-2.0-or-later
#
# AutoTrace effect extension for Inkscape 1.x.
#
# Vectorises the selected raster image(s) with AutoTrace and inserts the
# resulting paths, as a group, directly above each image.  The original image
# is kept below as a reference (optional), the way Inkscape's own Trace Bitmap
# dialog works.
#
# Two tracing back ends, chosen per run in this order:
#
#   1. In memory through the GObject-Introspection bindings
#      (`gi.repository.Autotrace`), the same way the GIMP 3 plug-in works --
#      raw pixels -> Autotrace.Bitmap -> trace -> SVG string, with no temporary
#      file and no dependency on the `autotrace' program being on PATH.  This
#      needs both the typelib (an AutoTrace built with --enable-introspection,
#      0.50.0 and later) and Pillow, so it is an optional fast path.
#
#   2. The `autotrace' command-line program (via a temporary PNG).  This is the
#      fallback and works against any installed AutoTrace, including the 0.40.x
#      series, which ships no typelib.
#
# Both paths honour the same options and feed the identical SVG to the shared
# placement/clip/paint logic, so a document traces the same way whichever ran.

"""Trace the selected bitmap image(s) with AutoTrace."""

import os
import re
import shutil
import subprocess
import tempfile
import warnings
import urllib.parse as urlparse
import urllib.request as urllib
from base64 import decodebytes

import inkex
from inkex import Transform
from inkex.localization import inkex_gettext as _

SVG_NS = "http://www.w3.org/2000/svg"

# mime minor part -> file extension, for the cases where they differ.
MIME_EXT = {"svg+xml": "svg", "jpeg": "jpg", "icon": "ico"}


class AutoTrace(inkex.EffectExtension):
    """Run autotrace on every selected <image> and insert the paths."""

    # GObject-Introspection namespace version.  It follows the library soname
    # (LT_CURRENT - LT_AGE in configure.ac), so it bumps only at an incompatible
    # release; keep it in step with the GIMP plug-in's require_version().
    GI_VERSION = "5.0"

    def __init__(self):
        super().__init__()
        self._help_text = None
        self._gi = None  # cached (Autotrace, GLib) module tuple, or False

    def add_arguments(self, pars):
        pars.add_argument("--tab")  # notebook selector; unused
        pars.add_argument("--color_count", type=int, default=0)
        pars.add_argument("--background_color", default="ffffff")
        pars.add_argument("--despeckle_level", type=int, default=0)
        pars.add_argument("--despeckle_tightness", type=float, default=2.0)
        pars.add_argument("--error_threshold", type=float, default=2.0)
        pars.add_argument("--corner_threshold", type=int, default=100)
        pars.add_argument("--filter_iterations", type=int, default=4)
        pars.add_argument("--keep_image", type=inkex.Boolean, default=True)
        pars.add_argument("--centerline", type=inkex.Boolean, default=False)
        pars.add_argument("--centerline_method", default="rosenfeld")
        pars.add_argument("--preserve_width", type=inkex.Boolean, default=False)

    def effect(self):
        images = self.svg.selection.filter(inkex.Image)
        if not images:
            raise inkex.AbortExtension(
                _("Select one or more bitmap images to trace.")
            )
        for image in images:
            data, ext = self.decode(image)
            if data is None:
                continue  # decode() already reported why
            # Prefer the in-memory GObject path; fall back to the CLI when the
            # typelib or Pillow is absent, or the pixels can't be decoded here.
            svg_text = self.trace_in_memory(data)
            if svg_text is None:
                svg_text = self.trace_cli(data, ext)
            if svg_text is not None:
                self.insert_trace(image, svg_text)

    # -- tracing in memory through the GObject API -------------------------

    def gobject_api(self):
        """Return (Autotrace, GLib) if the introspection bindings import, else
        None.  Cached, so the typelib is probed at most once per run."""
        if self._gi is None:
            self._gi = False
            try:
                import gi

                gi.require_version("Autotrace", self.GI_VERSION)
                from gi.repository import Autotrace, GLib

                self._gi = (Autotrace, GLib)
            except (ImportError, ValueError):
                # No typelib (released AutoTrace without introspection, or an
                # older one), or a namespace-version mismatch: use the CLI.
                self._gi = False
        return self._gi or None

    def trace_in_memory(self, data):
        """Trace DATA's pixels through the GObject API and return the SVG, or
        None to tell the caller to fall back to the CLI."""
        api = self.gobject_api()
        if api is None:
            return None
        try:
            from PIL import Image as PILImage
        except ImportError:
            return None  # the GObject path needs Pillow to unpack the pixels
        autotrace, glib = api
        try:
            decoded = self.rgb_pixels(PILImage, data)
        except inkex.AbortExtension:
            raise  # a bad option (e.g. background colour) is not a decode miss
        except Exception:  # noqa: BLE001
            # Pillow could not read this image; let the CLI path try the bytes
            # as-is (it may reach ImageMagick or a reader Pillow lacks).
            return None
        if decoded is None:
            return None  # a mode better handled by the CLI (see rgb_pixels)
        width, height, pixels = decoded
        # The tracing engine stores coordinates as 32-bit floats, capping each
        # dimension at 2**24 px (issue #558).
        if width > 16777216 or height > 16777216:
            raise inkex.AbortExtension(
                _(
                    "AutoTrace cannot trace an image larger than 16777216 px in "
                    "either dimension; this one is {}\u00d7{}."
                ).format(width, height)
            )
        autotrace.init()
        # Match the CLI program's init_logging(): filter at warning level.  Left
        # unset, libautotrace generates (and GLib then discards) every per-point
        # debug message, and src/fit.c runs the fit single-threaded -- it only
        # parallelises when a log level has been set (see n_threads()).
        autotrace.set_log_level(glib.LogLevelFlags.LEVEL_WARNING)
        bitmap = autotrace.Bitmap.new(width, height, 3, glib.Bytes.new(pixels))
        if bitmap is None:
            return None  # unexpected bad geometry; let the CLI path try
        try:
            result = autotrace.trace(bitmap, self.gobject_options(autotrace), None, None, None)
            svg = result.to_bytes("svg").get_data()
        except glib.Error as exc:
            raise inkex.AbortExtension(_("AutoTrace failed: {}").format(exc.message))
        return svg.decode("utf-8")

    def rgb_pixels(self, pil_image, data):
        """Decode DATA into (width, height, packed R'G'B' u8 bytes), or None if
        the CLI path should handle it instead.

        Transparency is composited against the chosen background colour (white
        when none is set), matching what AutoTrace's own PNG reader does, so the
        in-memory and CLI paths see the same opaque pixels.

        Pillow mangles 16-bit and float samples on a plain convert("RGB") (an
        "I;16" grey collapses to near-black/white), whereas AutoTrace's reader
        scales them down correctly.  Rather than reproduce that scaling (which
        would pull in NumPy), defer those modes to the CLI path, which traces
        them at full precision.  The common 8-bit modes are handled here."""
        import io

        background = self.background_hex()
        if background:
            red, green, blue = (int(background[i : i + 2], 16) for i in (0, 2, 4))
        else:
            red = green = blue = 0xFF  # empty -> white, like the reader's default
        with pil_image.open(io.BytesIO(data)) as image:
            # "I", "I;16*" (16-/32-bit integer) and "F" (float) samples exceed
            # 8 bits; hand them to the CLI path rather than clip them here.
            if image.mode == "F" or image.mode.startswith("I"):
                return None
            # An alpha channel, or a tRNS chunk Pillow exposes as the
            # "transparency" key -- a palette index, a grey value or an RGB
            # colour key.  AutoTrace's own PNG reader composites tRNS for every
            # colour type, and Pillow honours all of these on convert("RGBA"),
            # so composite them here too rather than baking the hidden colour in.
            has_alpha = image.mode in ("RGBA", "LA", "PA") or "transparency" in image.info
            if has_alpha:
                image = image.convert("RGBA")
                base = pil_image.new("RGBA", image.size, (red, green, blue, 255))
                rgb = pil_image.alpha_composite(base, image).convert("RGB")
            else:
                rgb = image.convert("RGB")
            width, height = rgb.size
            return width, height, rgb.tobytes()

    def background_hex(self):
        """The background colour as six hex digits, or "" to keep the
        background.  Aborts on a malformed non-empty value the way the CLI
        program does -- `at_color_parse` (src/color.c) wants exactly six hex
        digits -- so both back ends reject a typo instead of the GObject setter
        silently turning it into no background removal."""
        value = self.options.background_color.strip().lstrip("#")
        if value and not re.fullmatch(r"[0-9a-fA-F]{6}", value):
            raise inkex.AbortExtension(
                _(
                    "Invalid background colour '{}': use six hexadecimal digits "
                    "(RRGGBB), or leave it empty to keep the background."
                ).format(self.options.background_color.strip())
            )
        return value

    def gobject_options(self, autotrace):
        """Map the extension's parameters onto an Autotrace.Options."""
        opt = self.options
        background = self.background_hex()
        method = opt.centerline_method if opt.centerline else "rosenfeld"
        return autotrace.Options(
            color_count=max(opt.color_count, 0),
            centerline=bool(opt.centerline),
            centerline_method=method or "rosenfeld",
            preserve_width=bool(opt.centerline and opt.preserve_width),
            error_threshold=opt.error_threshold,
            corner_threshold=float(opt.corner_threshold),
            filter_iterations=max(opt.filter_iterations, 0),
            despeckle_level=max(opt.despeckle_level, 0),
            despeckle_tightness=opt.despeckle_tightness,
            background_color=background,
        )

    # -- tracing with the command-line program -----------------------------

    def trace_cli(self, data, ext):
        """Trace DATA by shelling out to the `autotrace' program and return the
        SVG.  The fallback when the GObject path is unavailable."""
        exe = shutil.which("autotrace")
        if exe is None:
            raise inkex.AbortExtension(
                _(
                    "Tracing needs either AutoTrace's GObject-introspection "
                    "bindings (with Pillow) or the 'autotrace' program on your "
                    "PATH; neither was found. Install AutoTrace and try again."
                )
            )
        with tempfile.TemporaryDirectory(prefix="autotrace-ink-") as tmp:
            src = os.path.join(tmp, "input." + ext)
            with open(src, "wb") as handle:
                handle.write(data)
            src = self.normalise(src, tmp)
            out = os.path.join(tmp, "trace.svg")
            cmd = (
                [exe]
                + self.autotrace_args(exe)
                + ["-output-format", "svg", "-output-file", out, src]
            )
            try:
                proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
            except OSError as exc:
                raise inkex.AbortExtension(
                    _("Could not run autotrace: {}").format(exc)
                )
            if proc.returncode != 0 or not os.path.isfile(out):
                raise inkex.AbortExtension(
                    _("autotrace failed: {}").format(
                        proc.stderr.strip() or proc.returncode
                    )
                )
            with open(out, "r", encoding="utf-8") as handle:
                return handle.read()

    def autotrace_args(self, exe):
        """Build the autotrace option list from the extension's parameters."""
        opt = self.options
        args = []
        if opt.color_count > 0:
            args += ["-color-count", str(opt.color_count)]
        if opt.centerline:
            args.append("-centerline")
            if opt.preserve_width:
                args.append("-preserve-width")
            if opt.centerline_method and opt.centerline_method != "rosenfeld":
                if self.supports(exe, "-centerline-method"):
                    args += ["-centerline-method", opt.centerline_method]
                else:
                    inkex.errormsg(
                        _(
                            "This AutoTrace is too old for '-centerline-method "
                            "{}'; using the default method."
                        ).format(opt.centerline_method)
                    )
        if opt.despeckle_level > 0:
            args += [
                "-despeckle-level",
                str(opt.despeckle_level),
                "-despeckle-tightness",
                str(opt.despeckle_tightness),
            ]
        args += [
            "-error-threshold",
            str(opt.error_threshold),
            "-corner-threshold",
            str(opt.corner_threshold),
            "-filter-iterations",
            str(opt.filter_iterations),
        ]
        background = self.background_hex()
        if background:
            args += ["-background-color", background]
        return args

    def supports(self, exe, flag):
        """Whether the installed autotrace advertises FLAG in its -help."""
        if self._help_text is None:
            try:
                proc = subprocess.run(
                    [exe, "-help"], capture_output=True, text=True, check=False
                )
                self._help_text = (proc.stdout or "") + (proc.stderr or "")
            except OSError:
                # If -help can't be run, assume the flag is unavailable.
                self._help_text = ""
        return flag in self._help_text

    @staticmethod
    def normalise(path, tmp):
        """Convert the image to PNG with Pillow when it is available, so any
        input format works even against an AutoTrace built without
        ImageMagick.  Best-effort: fall back to the original file."""
        try:
            from PIL import Image as PILImage
        except ImportError:
            return path
        try:
            png = os.path.join(tmp, "input-normalised.png")
            with PILImage.open(path) as image:
                # Keep 8/16-bit grey, paletted and RGB(A) modes as they are --
                # PNG and autotrace's reader handle them, and converting 16-bit
                # "I"/"I;16" to RGB would clip 0..65535 down to white.  Convert
                # only the modes PNG can't store (CMYK, YCbCr, F, ...) to RGB,
                # otherwise the save would raise and we'd fall back to a format a
                # non-ImageMagick autotrace can't read.
                if image.mode not in ("1", "L", "LA", "P", "RGB", "RGBA", "I", "I;16"):
                    image = image.convert("RGB")
                with warnings.catch_warnings():
                    # Pillow warns that saving mode "I" is deprecated; it still
                    # writes a valid 16-bit PNG, and the warning must not reach
                    # Inkscape, which treats the extension's stderr as an error.
                    warnings.simplefilter("ignore")
                    image.save(png, "PNG")
            return png
        except Exception:
            # Pillow could not read it; let autotrace try the original bytes.
            return path

    # -- reading the image -------------------------------------------------

    def decode(self, image):
        """Return (bytes, extension) for an <image>, embedded or linked."""
        href = image.get("xlink:href") or image.get("href")
        if not href:
            inkex.errormsg(_("{}: image has no href.").format(image.get_id()))
            return None, None
        if href.startswith("data:"):
            try:
                meta, b64 = href[5:].split(",", 1)
                mimetype = meta.split(";", 1)[0]
                data = decodebytes(b64.encode("utf-8"))
            except (ValueError, IndexError):
                inkex.errormsg(
                    _("{}: invalid embedded image data.").format(image.get_id())
                )
                return None, None
            return data, self.mime_ext(mimetype)
        # A linked image: resolve its path.  Keep a UNC authority from a
        # file://server/share URI (urlparse puts the server in netloc), and
        # resolve a relative link against the *original* document's directory
        # (DOCUMENT_PATH) -- not the temporary copy Inkscape hands an effect
        # extension as input_file.
        parsed = urlparse.urlparse(href)
        local = urllib.url2pathname(parsed.path)
        if parsed.netloc and parsed.netloc.lower() != "localhost" and os.name == "nt":
            # Windows UNC link file://server/share/... -> \\server\share\...
            # (built by hand: url2pathname rejects a non-localhost authority on
            # POSIX, and on a POSIX host a remote file isn't reachable anyway).
            local = "\\\\" + parsed.netloc + local
        document = self.document_path()
        cwd = os.path.dirname(document) if document else None
        path = self.absolute_href(local or "", cwd=cwd)
        if not os.path.isfile(path):
            path = image.get("sodipodi:absref", path)
        if not os.path.isfile(path):
            inkex.errormsg(
                _("{}: linked file not found: {}").format(image.get_id(), path)
            )
            return None, None
        with open(path, "rb") as handle:
            data = handle.read()
        return data, (os.path.splitext(path)[1].lstrip(".") or "png")

    @staticmethod
    def mime_ext(mimetype):
        """File extension (no dot) for an image mime type."""
        part = mimetype.split("/", 1)[-1].split("+")[0]
        return MIME_EXT.get(part, part) or "png"

    # -- inserting the result ----------------------------------------------

    def insert_trace(self, image, svg_text):
        """Parse autotrace's SVG and insert its paths above IMAGE, scaled and
        placed to line up with the image's box."""
        root = inkex.load_svg(svg_text).getroot()
        pixel_w = self.to_float(root.get("width"))
        pixel_h = self.to_float(root.get("height"))
        paths = root.findall("{%s}path" % SVG_NS)
        if not paths or pixel_w <= 0 or pixel_h <= 0:
            inkex.errormsg(
                _("{}: autotrace produced no paths.").format(image.get_id())
            )
            return

        box_w = image.width or pixel_w
        box_h = image.height or pixel_h
        box_x = image.left or 0.0
        box_y = image.top or 0.0

        # autotrace works in pixel space (y-down, same as SVG).  Map that onto
        # the image's box the way the renderer places the bitmap -- honouring
        # preserveAspectRatio -- in the image's own (pre-transform) coordinates.
        preserve = image.get("preserveAspectRatio")
        scale_x, scale_y, off_x, off_y = self.fit_transform(
            preserve, box_w, box_h, pixel_w, pixel_h
        )
        inner = inkex.Group()
        inner.transform = Transform(translate=(box_x + off_x, box_y + off_y)) @ Transform(
            scale=(scale_x, scale_y)
        )
        for path in paths:
            element = inkex.PathElement()
            element.set("d", path.get("d"))
            style = path.get("style")
            if style:
                # A centerline trace without -preserve-width emits a stroke with
                # no stroke-width (the standalone SVG defaults to 1).  Pin it to
                # 1 so the paths don't inherit a surprising width -- e.g. 0 -- and
                # vanish when they land inside a group that sets one.
                if (
                    "stroke:" in style
                    and "stroke:none" not in style
                    and "stroke-width" not in style
                ):
                    style = style.rstrip("; ") + "; stroke-width:1;"
                element.set("style", style)
            inner.add(element)

        # Clips that apply in the image's own (pre-transform) space: the
        # preserveAspectRatio viewport (slice only) and the image's own
        # clip-path.  Nesting clip groups intersects them; the outer group then
        # carries the image's transform.
        content = inner
        if self.is_slice(preserve):
            # A `slice' fit overflows the viewport, and the renderer clips the
            # image to it; clip the trace the same way.
            content = self.clip_group(
                content, self.viewport_clip(box_x, box_y, box_w, box_h)
            )
        image_clip = image.get("clip-path")
        if image_clip:
            # The image was cropped with an explicit clip-path; crop the trace
            # the same way rather than exposing what was hidden.
            content = self.clip_group(
                content, self.resolve_clip(image_clip, box_x, box_y, box_w, box_h)
            )

        if content is inner:
            # No clips: fold the image's transform into the single group.
            inner.transform = image.transform @ inner.transform
            group = inner
        else:
            group = inkex.Group()
            group.transform = image.transform
            group.add(content)

        # Render with the standalone SVG's default paint so paint properties set
        # on an ancestor group can't suppress or alter the trace: autotrace's
        # path styles rely on these defaults and don't emit them, so without this
        # a destination fill-opacity, stroke-opacity, fill-rule, dashing, cap or
        # join could change or hide the result.  A path's own style still wins
        # (e.g. -preserve-width centerlines keep their round caps).
        group.set(
            "style",
            "fill-opacity:1;stroke-opacity:1;fill-rule:nonzero;"
            "stroke-dasharray:none;stroke-dashoffset:0;"
            "stroke-linecap:butt;stroke-linejoin:miter;stroke-miterlimit:4;"
            "marker:none",
        )
        group.label = "AutoTrace: " + (image.label or image.get_id())
        image.addnext(group)
        if not self.options.keep_image:
            # Move the image's id onto the replacement so <use> clones
            # (xlink:href="#id") keep resolving instead of dangling once the
            # image is gone.
            clone_id = image.get_id()
            image.delete()
            group.set_id(clone_id)

    def viewport_clip(self, x, y, width, height):
        """Create a rectangular clipPath in <defs> and return its url(#id)."""
        clip = inkex.ClipPath()
        self.svg.defs.append(clip)  # attach before set_random_id()
        rect = inkex.Rectangle()
        rect.set("x", str(x))
        rect.set("y", str(y))
        rect.set("width", str(width))
        rect.set("height", str(height))
        clip.append(rect)
        clip.set_random_id("autotrace-clip")
        return "url(#%s)" % clip.get_id()

    @staticmethod
    def clip_group(child, clip_ref):
        """Wrap CHILD in an (un-transformed) group carrying CLIP_REF."""
        group = inkex.Group()
        group.set("clip-path", clip_ref)
        group.add(child)
        return group

    def resolve_clip(self, clip_ref, box_x, box_y, box_w, box_h):
        """Return a clip-path reference usable on the trace group.

        A userSpaceOnUse clip is reused as-is.  An objectBoundingBox one is
        relative to the bounding box of whatever element references it, so
        reusing it on the trace (whose bbox differs from the image's) would
        clip against the wrong box; rebuild it in user space against the
        image's box instead."""
        match = re.match(r"\s*url\(\s*['\"]?#([^\s'\")]+)['\"]?\s*\)", clip_ref or "")
        if not match:
            return clip_ref
        source = self.svg.getElementById(match.group(1))
        if source is None or source.get("clipPathUnits") != "objectBoundingBox":
            return clip_ref
        new_clip = inkex.ClipPath()
        self.svg.defs.append(new_clip)  # attach before set_random_id()
        # clip-rule is inherited, so a rule set on the source container (as an
        # attribute or in its style) must be carried over or the copied shapes
        # would fall back to nonzero and clip differently.
        clip_rule = source.get("clip-rule")
        rule_in_style = re.search(r"clip-rule\s*:\s*([^;]+)", source.get("style") or "")
        if rule_in_style:
            clip_rule = rule_in_style.group(1).strip()
        if clip_rule:
            new_clip.set("clip-rule", clip_rule)
        # objectBoundingBox -> user space against the image's box, after the
        # source clipPath's own transform.  Compose it onto each child's
        # transform: a clipPath's content model forbids <g>, so the shapes stay
        # direct children (a <g> wrapper would be dropped by SVG renderers).
        base = Transform(translate=(box_x, box_y)) @ Transform(scale=(box_w, box_h))
        source_transform = source.get("transform")
        if source_transform:
            base = base @ Transform(source_transform)
        for child in source:
            copy = child.copy()
            copy.transform = base @ copy.transform
            new_clip.append(copy)
        new_clip.set_random_id("autotrace-clip")
        return "url(#%s)" % new_clip.get_id()

    @staticmethod
    def fit_transform(preserve, box_w, box_h, pixel_w, pixel_h):
        """Return (scale_x, scale_y, offset_x, offset_y) mapping a pixel_w x
        pixel_h bitmap into a box_w x box_h viewport, the way an SVG renderer
        places an <image> for the given preserveAspectRatio value."""
        tokens = (preserve or "xMidYMid meet").split()
        if tokens and tokens[0] == "defer":
            tokens = tokens[1:]
        align = tokens[0] if tokens else "xMidYMid"
        meet = tokens[1] if len(tokens) > 1 else "meet"
        scale_x = box_w / pixel_w
        scale_y = box_h / pixel_h
        if align == "none":
            return scale_x, scale_y, 0.0, 0.0
        # Uniform scale: fit inside (meet) or cover (slice).
        scale = min(scale_x, scale_y) if meet != "slice" else max(scale_x, scale_y)
        offset_x = 0.0
        if "xMid" in align:
            offset_x = (box_w - pixel_w * scale) / 2.0
        elif "xMax" in align:
            offset_x = box_w - pixel_w * scale
        offset_y = 0.0
        if "YMid" in align:
            offset_y = (box_h - pixel_h * scale) / 2.0
        elif "YMax" in align:
            offset_y = box_h - pixel_h * scale
        return scale, scale, offset_x, offset_y

    @staticmethod
    def is_slice(preserve):
        """Whether PRESERVE asks for a `slice' fit (which overflows and is
        clipped to the viewport)."""
        tokens = (preserve or "").split()
        if tokens and tokens[0] == "defer":
            tokens = tokens[1:]
        return len(tokens) > 1 and tokens[1] == "slice"

    @staticmethod
    def to_float(value):
        """Leading number of VALUE (autotrace emits a bare pixel count)."""
        if not value:
            return 0.0
        digits = ""
        for char in str(value):
            if char.isdigit() or char in ".-":
                digits += char
            else:
                break
        try:
            return float(digits)
        except ValueError:
            return 0.0


if __name__ == "__main__":
    AutoTrace().run()
