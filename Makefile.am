# SPDX-FileCopyrightText: © 2000 Enrico Persiani
# SPDX-FileCopyrightText: © 2000 Johannes.Schindelin
# SPDX-FileCopyrightText: © 2000 MenTaLguY
# SPDX-FileCopyrightText: © 2000 Peter Cucka
# SPDX-FileCopyrightText: © 2000-2002 Martin Weber
# SPDX-FileCopyrightText: © 2000-2004 Masatake YAMATO
# SPDX-FileCopyrightText: © 2001 David A. Bartold
# SPDX-FileCopyrightText: © 2001 Kevin O' Gorman
# SPDX-FileCopyrightText: © 2001 Per Grahn
# SPDX-FileCopyrightText: © 2001 Steffen Politzky
# SPDX-FileCopyrightText: © 2002 R. P. C. Rodgers
# SPDX-FileCopyrightText: © 2005 Robin Adams
# SPDX-FileCopyrightText: © 2014 Khaled Hosny
# SPDX-FileCopyrightText: © 2017-2025 Peter Lemenkov
# SPDX-FileCopyrightText: © 2020 Sacha Chua
# SPDX-FileCopyrightText: © 2024 Ryan Carsten Schmidt
#
# SPDX-License-Identifier: LGPL-2.1-or-later

SUBDIRS = po
man_MANS = autotrace.1
EXTRA_DIST=$(man_MANS) \
	   tests \
	   plug-ins \
	   INSTALL_OSX.md \
	   README.md \
	   TODO \
	   autotrace.pc.in \
	   distribute \
	   doc/despeckle.txt \
	   src/input-magick.c \
	   src/input-magick.h \
	   src/input-png.c \
	   src/input-png.h \
	   src/autotrace-gobject.c \
	   src/autotrace-gobject.h \
	   src/output-pstoedit.c \
	   src/output-pstoedit.h

AUTOMAKE_OPTIONS = foreign

autotraceincludedir=$(includedir)/autotrace
lib_LTLIBRARIES=libautotrace.la
bin_PROGRAMS=autotrace

if HAVE_MAGICK
input_magick_src=src/input-magick.h src/input-magick.c
else
input_magick_src=
endif

if HAVE_LIBPNG
input_png_src=src/input-png.c src/input-png.h
else
input_png_src=
endif

if HAVE_MAGICK_READERS
input_native_src=
else
input_native_src=src/input-bmp.c src/input-bmp.h \
		   src/input-pnm.c src/input-pnm.h \
		   src/input-tga.c src/input-tga.h
endif

input_src=src/input-gf.c src/input-gf.h src/glyph-metrics.h \
	  $(input_magick_src) \
	  $(input_native_src) \
	  $(input_png_src)

if HAVE_LIBPSTOEDIT
output_pstoedit_src=src/output-pstoedit.h src/output-pstoedit.c
else
output_pstoedit_src=
endif
output_src=src/output-eps.c src/output-eps.h \
	   src/output-er.c src/output-er.h \
	   src/output-fig.c src/output-fig.h \
	   src/output-sk.c src/output-sk.h \
	   src/output-svg.c src/output-svg.h \
	   src/output-svgz.c src/output-svgz.h \
	   src/output-ugs.c src/output-ugs.h \
	   src/output-p2e.c src/output-p2e.h \
	   src/output-emf.c src/output-emf.h \
	   src/output-dxf.c src/output-dxf.h \
	   src/output-epd.c src/output-epd.h \
	   src/output-pdf.c src/output-pdf.h \
	   src/output-mif.c src/output-mif.h \
	   src/output-cgm.c src/output-cgm.h \
	   src/output-dr2d.c src/output-dr2d.h \
	   src/output-pov.c src/output-pov.h \
	   src/output-plt.c src/output-plt.h \
	   src/output-ild.c src/output-ild.h \
	   src/output-wmf.c src/output-wmf.h \
	   $(output_pstoedit_src)

libautotrace_la_SOURCES =\
                $(input_src) $(output_src) \
		src/fit.c \
		src/spline.c \
		src/curve.c \
		src/vector.c \
		src/color.c \
		src/autotrace.c \
		src/autotrace-private.h \
		src/output.c \
		src/input.c \
		src/pxl-outline.c \
		src/median.c \
		src/cdt.c \
		src/cdt.h \
		src/chordal-axis.c \
		src/chordal-axis.h \
		src/centerline-cat.c \
		src/centerline-cat.h \
		src/thin-image.c \
		src/logreport.c \
		src/filename.c \
		src/epsilon-equal.h \
		src/thin-image.h \
		src/quantize.h \
		src/image-header.h \
		src/fit.h \
		src/curve.h \
		src/vector.h \
		src/progress.h \
		src/pxl-outline.h \
		src/antialias.c \
		src/antialias.h \
		src/despeckle.c \
		src/despeckle.h \
		src/smooth.c \
		src/smooth.h \
		src/binarize.c \
		src/binarize.h \
		src/deblock.c \
		src/deblock.h \
		src/oklab.c \
		src/oklab.h \
		src/palette.c \
		src/palette.h \
		src/subpixel.c \
		src/subpixel.h \
		src/gradient.c \
		src/gradient.h \
		src/shapes.c \
		src/shapes.h \
		src/arc.c \
		src/arc.h \
		src/simplify.c \
		src/simplify.h \
		src/watershed.c \
		src/watershed.h \
		src/refine.c \
		src/refine.h \
		src/exception.c \
		src/image-proc.c \
		src/image-proc.h \
		src/module.c \
		src/private.h \
		src/intl.h

autotraceinclude_HEADERS=\
		src/types.h \
		src/autotrace.h \
		src/input.h \
		src/output.h \
		src/spline.h \
		src/exception.h \
		src/color.h

libautotrace_la_LDFLAGS = -version-info $(LT_CURRENT):$(LT_REVISION):$(LT_AGE) -no-undefined

# The libraries libautotrace itself calls, so that they end up as its
# NEEDED entries (and in libautotrace.la's dependency_libs).  Without them
# a program linking only -lautotrace, or loading it with dlopen(), fails
# with undefined symbols.
libautotrace_la_LIBADD =			\
		$(GRAPHICSMAGICK_LIBS)		\
		$(IMAGEMAGICK_LIBS)		\
		$(LIBPNG_LIBS)			\
		$(ZLIB_LIBS)			\
		$(LIBPSTOEDIT_LIBS)		\
		$(CAIRO_LIBS)			\
		$(GLIB2_LIBS)			\
		$(LTLIBINTL)			\
		-lm

#
# noinst_HEADERS: headers shared between lib and bin.
# File not installed and not shared should be in
# libautotrace_a_SOURCES.
noinst_HEADERS = src/byteorder.h                    \
		src/filename.h                      \
		src/logreport.h

autotrace_SOURCES=\
		src/atou.c				\
		src/atou.h				\
		src/main.c

AM_CPPFLAGS = -DG_LOG_DOMAIN=\"autotrace\" $(GRAPHICSMAGICK_CFLAGS) $(IMAGEMAGICK_CFLAGS) $(LIBPNG_CFLAGS) $(ZLIB_CFLAGS) $(LIBPSTOEDIT_CFLAGS) $(CAIRO_CFLAGS) $(GLIB2_CFLAGS) -DLOCALEDIR=\""$(datadir)/locale"\"

autotrace_LDADD =				\
		libautotrace.la			\
		$(GRAPHICSMAGICK_LIBS)		\
		$(IMAGEMAGICK_LIBS)		\
		$(LIBPNG_LIBS)		\
		$(ZLIB_LIBS)			\
		$(LIBPSTOEDIT_LIBS)		\
		$(CAIRO_LIBS)			\
		$(GLIB2_LIBS)			\
		$(POPT_LIBS)			\
		$(INTLLIBS)			\
		-lm

pkgconfigdir = $(libdir)/pkgconfig
pkgconfig_DATA= autotrace.pc

ACLOCAL_AMFLAGS = -I m4

# Helper programs that exercise libautotrace directly, for tests the
# autotrace program can't reach: its message handler exits on any fatal
# error, and it sets its own log level.  The tests find them next to
# $(bin_PROGRAMS).
check_PROGRAMS = tests/helpers/read-missing tests/helpers/log-level \
		 tests/helpers/inkscape-calls tests/helpers/gerror \
		 tests/helpers/cdt-test tests/helpers/chordal-axis-test \
		 tests/helpers/centerline-cat-test tests/helpers/accessors-test
tests_helpers_cdt_test_SOURCES = tests/helpers/cdt-test.c
tests_helpers_cdt_test_CPPFLAGS = $(AM_CPPFLAGS) -I$(srcdir)/src
tests_helpers_cdt_test_LDADD = libautotrace.la $(GLIB2_LIBS) -lm
tests_helpers_chordal_axis_test_SOURCES = tests/helpers/chordal-axis-test.c
tests_helpers_chordal_axis_test_CPPFLAGS = $(AM_CPPFLAGS) -I$(srcdir)/src
tests_helpers_chordal_axis_test_LDADD = libautotrace.la $(GLIB2_LIBS) -lm
tests_helpers_centerline_cat_test_SOURCES = tests/helpers/centerline-cat-test.c
tests_helpers_centerline_cat_test_CPPFLAGS = $(AM_CPPFLAGS) -I$(srcdir)/src
tests_helpers_centerline_cat_test_LDADD = libautotrace.la $(GLIB2_LIBS) -lm
tests_helpers_accessors_test_SOURCES = tests/helpers/accessors-test.c
tests_helpers_accessors_test_CPPFLAGS = $(AM_CPPFLAGS) -I$(srcdir)/src
tests_helpers_accessors_test_LDADD = libautotrace.la $(GLIB2_LIBS) -lm
tests_helpers_read_missing_SOURCES = tests/helpers/read-missing.c
tests_helpers_read_missing_CPPFLAGS = $(AM_CPPFLAGS) -I$(srcdir)/src
tests_helpers_read_missing_LDADD = libautotrace.la $(GLIB2_LIBS)
tests_helpers_log_level_SOURCES = tests/helpers/log-level.c
tests_helpers_log_level_CPPFLAGS = $(AM_CPPFLAGS) -I$(srcdir)/src
tests_helpers_log_level_LDADD = libautotrace.la $(GLIB2_LIBS)
tests_helpers_inkscape_calls_SOURCES = tests/helpers/inkscape-calls.c
tests_helpers_inkscape_calls_CPPFLAGS = $(AM_CPPFLAGS) -I$(srcdir)/src
tests_helpers_inkscape_calls_LDADD = libautotrace.la $(GLIB2_LIBS)
tests_helpers_gerror_SOURCES = tests/helpers/gerror.c
tests_helpers_gerror_CPPFLAGS = $(AM_CPPFLAGS) -I$(srcdir)/src
tests_helpers_gerror_LDADD = libautotrace.la $(GLIB2_LIBS)

# The refinement helper only makes sense when the library has cairo (otherwise
# refine_splines() is a no-op); its tests/other-refine/run skips when absent.
if HAVE_CAIRO
check_PROGRAMS += tests/helpers/refine-test
tests_helpers_refine_test_SOURCES = tests/helpers/refine-test.c
tests_helpers_refine_test_CPPFLAGS = $(AM_CPPFLAGS) -I$(srcdir)/src
tests_helpers_refine_test_LDADD = libautotrace.la $(GLIB2_LIBS) -lm
endif

# EXTRA_DIST ships tests/ as a whole, which would include the helpers'
# in-tree build products and break an out-of-tree build of the tarball.
dist-hook:
	cd $(distdir)/tests/helpers && \
	  rm -rf .deps .libs .dirstamp *.o read-missing read-missing.exe \
	    log-level log-level.exe inkscape-calls inkscape-calls.exe \
	    gerror gerror.exe cdt-test cdt-test.exe \
	    chordal-axis-test chordal-axis-test.exe \
	    centerline-cat-test centerline-cat-test.exe \
	    accessors-test accessors-test.exe \
	    refine-test refine-test.exe

check-local:
	AUTOTRACE="$(abs_builddir)/$(bin_PROGRAMS)" $(srcdir)/tests/runtests.sh

# --- GObject-Introspection API (optional) ----------------------------------
# A GObject-Introspection-friendly API over libautotrace (issue #355): a GIMP 3
# plug-in, or any Python/JavaScript/Vala client, can trace in-process instead of
# spawning the autotrace program.  It is a thin wrapper (src/autotrace-gobject.c)
# over the classic at_* engine, exposing Autotrace* GObject/GBoxed types and
# GBytes/GFile/GCancellable/GError.  Built only when configure found g-ir-scanner
# (GOBJECT_INTROSPECTION_CHECK); without it, or with --disable-introspection, the
# library and its dependencies build exactly as before.
if HAVE_INTROSPECTION
libautotrace_la_SOURCES += src/autotrace-gobject.c
autotraceinclude_HEADERS += src/autotrace-gobject.h
libautotrace_la_LIBADD += $(GIO_LIBS)
AM_CPPFLAGS += $(GIO_CFLAGS)

# The namespace version rides the soname major (AUTOTRACE_API_VERSION, derived
# in configure.ac from LT_CURRENT - LT_AGE): "Autotrace-5.0" today, and it rises
# on its own whenever a release commit bumps the soname.  The value lives only
# in that one derived variable, so there is no versioned makefile variable to
# churn.  Custom rules (rather than Makefile.introspection) keep the version out
# of the variable names.
autotrace_gir = Autotrace-@AUTOTRACE_API_VERSION@.gir
autotrace_typelib = Autotrace-@AUTOTRACE_API_VERSION@.typelib

# The scanner runs in a throwaway subdirectory: g-ir-scanner implicitly adds the
# current directory to the linker's search path, and the top build directory
# holds an "autotrace" program (the libtool wrapper) that would shadow -lautotrace
# and break the link.  From an empty subdir there is no such file, so --library=
# autotrace resolves to libautotrace and the scanner records the right soname
# (libautotrace.so.4) in the .gir.  Everything else is referenced by absolute
# path; the temp dir is removed whether the scan succeeds or fails.
$(autotrace_gir): libautotrace.la src/autotrace-gobject.h src/autotrace-gobject.c Makefile
	$(AM_V_GEN)d=`mktemp -d "$(abs_top_builddir)/gir-scan.XXXXXX"` \
	&& ( cd "$$d" && $(INTROSPECTION_SCANNER) \
		--namespace=Autotrace \
		--nsversion=@AUTOTRACE_API_VERSION@ \
		--identifier-prefix=Autotrace \
		--symbol-prefix=autotrace \
		--warn-all \
		--include=GObject-2.0 \
		--include=Gio-2.0 \
		--no-libtool \
		--library=autotrace \
		--library-path=$(abs_top_builddir)/.libs \
		--c-include="autotrace/autotrace-gobject.h" \
		--pkg-export=autotrace \
		--output=$(abs_top_builddir)/$@ \
		$(GLIB2_CFLAGS) $(GIO_CFLAGS) -I$(abs_top_builddir) -I$(abs_top_srcdir)/src \
		$(abs_top_srcdir)/src/autotrace-gobject.h \
		$(abs_top_srcdir)/src/autotrace-gobject.c ) ; \
	st=$$?; rm -rf "$$d"; exit $$st

$(autotrace_typelib): $(autotrace_gir)
	$(AM_V_GEN) $(INTROSPECTION_COMPILER) --includedir=. $< -o $@

girdir = $(datadir)/gir-1.0
gir_DATA = $(autotrace_gir)
typelibdir = $(libdir)/girepository-1.0
typelib_DATA = $(autotrace_typelib)

all-local: $(autotrace_typelib)
CLEANFILES = $(autotrace_gir) $(autotrace_typelib)
endif
