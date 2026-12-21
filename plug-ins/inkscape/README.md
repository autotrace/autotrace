<!--
SPDX-FileCopyrightText: © 2026 Peter Lemenkov

SPDX-License-Identifier: GPL-2.0-or-later
-->

# AutoTrace extension for Inkscape

`autotrace.py` is an Inkscape 1.x **effect extension** that vectorises the
selected bitmap image(s) and inserts the resulting paths, as a group, directly
above each image — the way Inkscape's own *Trace Bitmap* dialog works. The
original image is kept below as a reference by default.

Unlike Inkscape's built-in *Trace Bitmap* (which needs Inkscape itself to have
been compiled `--with-autotrace`, something many distribution builds skip),
this extension talks to AutoTrace directly, through one of two back ends it
picks automatically per run:

- **In memory, through the GObject-Introspection bindings**
  (`gi.repository.Autotrace`), the same way the
  [GIMP 3 plug-in](../gimp/README.md) works: the pixels go straight to the
  library and come back as SVG, with no temporary file and no need for the
  `autotrace` program to be installed. This needs an AutoTrace built with
  `--enable-introspection` (its typelib ships from **0.50.0** on) and Pillow,
  so it is an optional fast path.
- **The `autotrace` command-line program**, used whenever the bindings aren't
  importable. This works against any installed AutoTrace, including the 0.40.x
  series, which ships no typelib.

Both back ends honour the same options and produce the same paths, so a
document traces identically whichever one runs.

## Requirements

At least one of the two back ends must be available:

- **The GObject-Introspection fast path** needs an AutoTrace built with
  `--enable-introspection` (0.50.0 and later), its GI typelib on the usual
  search path, and **[Pillow](https://python-pillow.org/)** (`python3-pil`) to
  unpack the pixels. 16-bit and float images fall through to the CLI path,
  which scales them down at full precision.
- **The CLI fallback** needs the **`autotrace`** program on your `PATH`. Pillow
  is optional here: when present the image is converted to PNG first, so
  formats such as JPEG, GIF or WebP work even against an AutoTrace built
  without ImageMagick; without it, the image is passed as-is (PNG always works;
  the rest need an ImageMagick-enabled AutoTrace).

In every case:

- **Inkscape 1.x** (tested with 1.4).

## Installation

Copy both files into your Inkscape **User extensions** folder:

```
autotrace.py
autotrace.inx
```

The folder is shown in Inkscape under *Edit ▸ Preferences ▸ System ▸ User
extensions*. By default it is:

| Platform | Folder |
|---|---|
| Linux   | `~/.config/inkscape/extensions/` |
| Windows | `%APPDATA%\inkscape\extensions\` |
| macOS   | `~/Library/Application Support/org.inkscape.Inkscape/config/inkscape/extensions/` |

Restart Inkscape afterwards.

## Usage

1. Select one or more raster images in the canvas.
2. Run **Extensions ▸ Images ▸ AutoTrace Bitmap…**.
3. Adjust the options and click *Apply*.

The trace is inserted as a group above each image and lined up with the image's
on-canvas position, scale and transform.

### Options

**Options tab**

| Option | AutoTrace flag | Notes |
|---|---|---|
| Number of colors | `-color-count` | 0 keeps every color; a small value suits photographs. |
| Background color | `-background-color` | Hex, default `ffffff`: white is treated as the background and left transparent (matching Inkscape's own default). Clear it to keep a filled background path. |
| Despeckle level | `-despeckle-level` | 0 disables despeckling. |
| Despeckle tightness | `-despeckle-tightness` | |
| Error threshold | `-error-threshold` | |
| Corner threshold | `-corner-threshold` | Degrees. |
| Filter iterations | `-filter-iterations` | |
| Keep the original image | — | When off, the traced group replaces the image. |

**Centerline tab**

| Option | AutoTrace flag | Notes |
|---|---|---|
| Trace centerlines | `-centerline` | Produces strokes instead of filled outlines. |
| Centerline method | `-centerline-method` | `rosenfeld` or `cat`. **Needs AutoTrace 0.50+**; on older versions the extension warns and uses the default method. |
| Preserve stroke width | `-preserve-width` | |

## License

GPL-2.0-or-later, like AutoTrace itself. See the SPDX headers in each file.
