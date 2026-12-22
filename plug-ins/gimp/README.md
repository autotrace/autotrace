<!--
SPDX-FileCopyrightText: © 2026 Peter Lemenkov

SPDX-License-Identifier: GPL-2.0-or-later
-->

# AutoTrace plug-in for GIMP 3

`autotrace.py` is a GIMP 3 plug-in that vectorises the active image with
libautotrace and imports the result as editable **paths** (optionally with a
rendered raster layer as well).

It drives the library in-process through its GObject-Introspection API
(`gi.repository.Autotrace`, from the library's `--enable-introspection` build).
The visible image is passed to libautotrace as raw pixels in memory — no
temporary files, and no separate `autotrace` program — so it works on every
platform where libautotrace and its typelib are installed.

## Requirements

- GIMP 3 (tested against 3.2) with its Python/GObject-Introspection support.
- libautotrace built and installed **with introspection** (`./configure
  --enable-introspection`), which provides `Autotrace-5.0.typelib` and the
  shared library it names (`libautotrace.so.5`).

## Installing

GIMP loads a plug-in from its own subdirectory, named like the script, under a
plug-in search path. The per-user path is versioned by GIMP's release series —
`~/.config/GIMP/3.0/plug-ins` on GIMP 3.0, `~/.config/GIMP/3.2/plug-ins` on
3.2, and so on. The exact directory is listed in GIMP under **Edit ▸
Preferences ▸ Folders ▸ Plug-ins**. For GIMP 3.2:

```sh
mkdir -p ~/.config/GIMP/3.2/plug-ins/autotrace
cp autotrace.py ~/.config/GIMP/3.2/plug-ins/autotrace/
chmod +x ~/.config/GIMP/3.2/plug-ins/autotrace/autotrace.py
```

GIMP's Python must be able to import the `Autotrace` typelib. If libautotrace
is installed to a standard prefix, this already works. If it is in a custom
prefix or still in a build tree, point GIMP at it before launching, e.g.:

```sh
GI_TYPELIB_PATH=/path/to/build \
LD_LIBRARY_PATH=/path/to/build/.libs \
gimp
```

(where the build directory holds `Autotrace-5.0.typelib` and `.libs` holds
`libautotrace.so.5`). Restart GIMP after installing so it re-queries plug-ins.

## Using

**Filters ▸ Render ▸ AutoTrace…** The dialog exposes the common tracing
options:

| Option | Meaning |
|---|---|
| Colors | reduce to this many colors before tracing (0 keeps them all) |
| Centerline | trace strokes (a centerline) rather than filled outlines |
| Use CAT centerline method | the chordal-axis centerline (only with Centerline) |
| Preserve line width | keep stroke width on a centerline trace |
| Error threshold | subdivide curves off by more than this many pixels |
| Filter iterations | smoothing passes before fitting |
| Despeckle level / tightness | drop small speckles |
| Ignore white background | treat white as background and leave it untraced |
| Merge into one path | import all outlines as one path, not one per color |
| Also add a rendered layer | add a raster layer rendered from the traced SVG |

The traced paths appear in the image's **Paths** dialog, ready to edit, stroke,
or export.

## Status

This plug-in lives in the autotrace repository for now; it may later move to its
own project. It is never contributed into GIMP's own repositories, which do not
accept AI-assisted contributions.
