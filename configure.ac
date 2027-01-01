dnl SPDX-FileCopyrightText: © 2014 Khaled Hosny
dnl SPDX-FileCopyrightText: © 2017-2025 Peter Lemenkov
dnl SPDX-FileCopyrightText: © 2018 Juergen Weigert
dnl SPDX-FileCopyrightText: © 2018 Jürgen Weigert
dnl SPDX-FileCopyrightText: © 2020 Sacha Chua
dnl SPDX-FileCopyrightText: © 2023 Mamoru TASAKA
dnl SPDX-FileCopyrightText: © 2024 Rui Chen
dnl SPDX-FileCopyrightText: © 2024 Ryan Carsten Schmidt
dnl
dnl SPDX-License-Identifier: LGPL-2.1-or-later

# configure.ac for autotrace
#
# Author: Masatake YAMATO (yamato@redhat.com)
#
AC_INIT([autotrace],[0.50.0])
AC_CONFIG_SRCDIR([src/main.c])
AM_INIT_AUTOMAKE([subdir-objects])
AC_CONFIG_MACRO_DIR([m4])

PACKAGE=autotrace
#
# version setting up for Automake
#
dnl VERSION is not acceptable; it conflicts
dnl with a variable defined in VC++.
AUTOTRACE_VERSION=$PACKAGE_VERSION
AC_DEFINE_UNQUOTED(PACKAGE, "$PACKAGE", [Package name])
AC_SUBST(PACKAGE)
AC_DEFINE_UNQUOTED(AUTOTRACE_VERSION,"$AUTOTRACE_VERSION", [Package version])
AC_SUBST(AUTOTRACE_VERSION)

#
# version setting up for libtool
#
LT_CURRENT=5
LT_REVISION=0
LT_AGE=0
dnl AC_SUBST(LT_RELEASE)
AC_SUBST(LT_CURRENT)
AC_SUBST(LT_REVISION)
AC_SUBST(LT_AGE)
dnl AC_SUBST(LT_CURRENT_MINUS_AGE)

dnl The GObject-Introspection namespace version is tied to the library's
dnl soname major (LT_CURRENT - LT_AGE): it changes exactly when the ABI breaks
dnl incompatibly and the soname bumps, which is when parallel-installable, newly
dnl versioned bindings are wanted.  Derived here so there is nothing to bump by
dnl hand -- the release commit that raises LT_CURRENT moves it on its own.
AUTOTRACE_SONAME_MAJOR=`expr $LT_CURRENT - $LT_AGE`
AUTOTRACE_API_VERSION=$AUTOTRACE_SONAME_MAJOR.0
AC_SUBST(AUTOTRACE_API_VERSION)

AC_PROG_CC
LT_INIT

# Try to set C17 standard
AC_MSG_CHECKING([for C17 support])
OLD_CFLAGS="$CFLAGS"
CFLAGS="$CFLAGS -std=c17"
AC_COMPILE_IFELSE(
    [AC_LANG_PROGRAM([[]], [[]])],
    [AC_MSG_RESULT([yes])],
    [AC_MSG_RESULT([no])
     AC_MSG_ERROR([C17 support is required but not available])]
)

# Make C17 standard required
AC_SUBST([AM_CFLAGS], ["-std=c17 -Wall"])

PKG_PROG_PKG_CONFIG

AUTOTRACE_WEB=https://github.com/autotrace/autotrace
AC_DEFINE_UNQUOTED(AUTOTRACE_WEB, "$AUTOTRACE_WEB", [Project home page])

AM_MAINTAINER_MODE

AC_CONFIG_HEADERS(config.h)

AC_PROG_CPP
dnl AC_PROG_RANLIB
dnl AC_CANONICAL_HOST
dnl AC_ARG_PROGRAM
AM_SANITY_CHECK

AC_PROG_INSTALL
AC_CHECK_HEADERS(malloc.h)

dnl Translations: plain GNU gettext.  The languages come from po/LINGUAS and
dnl the xgettext settings from po/Makevars.
AM_GNU_GETTEXT_REQUIRE_VERSION([0.19.8])
AM_GNU_GETTEXT([external])
AC_SUBST([GETTEXT_PACKAGE], [$PACKAGE_NAME])
AC_DEFINE_UNQUOTED([GETTEXT_PACKAGE], "$GETTEXT_PACKAGE", [Define to the gettext package name.])

AC_CHECK_FUNCS([localtime_r open_memstream fmemopen fopencookie])

dnl
dnl GraphicsMagick
dnl
AC_ARG_WITH(magick,
  [AS_HELP_STRING([--with-magick=LIB],
   [select library to use for images (options: GraphicsMagick (default) or ImageMagick)])],
   ,[with_magick=GraphicsMagick])
AS_CASE([$with_magick],
	[yes|no|GraphicsMagick|ImageMagick], [],
	[AC_MSG_ERROR([--with-magick takes GraphicsMagick, ImageMagick, yes or no, not '$with_magick'])])

HAVE_MAGICK=yes
HAVE_MAGICK_READERS=no
MAGICK_LIBRARY=none
if test x"${with_magick}" = xno; then
  AC_MSG_WARN([*** GraphicsMagick or ImageMagick input handler is disabled (NOT RECOMMENDED).           ***])
  HAVE_MAGICK=no
else
  if test "x${with_magick}" = xyes; then
    with_magick=GraphicsMagick
  fi
  if test "x${with_magick}" = xGraphicsMagick; then
    PKG_CHECK_MODULES([GRAPHICSMAGICK],
      [GraphicsMagick >= 1.3.40],
      [HAVE_MAGICK=yes
       HAVE_GRAPHICSMAGICK=yes
       MAGICK_LIBRARY=GraphicsMagick
       AC_DEFINE(HAVE_GRAPHICSMAGICK, 1, [GraphicsMagick library is available.])
	 ],
      AC_MSG_WARN(GraphicsMagick >= 1.3.40 is not available. Falling back to ImageMagick...)
      [with_magick=ImageMagick]
    )
  fi
  if test "x${with_magick}" = xImageMagick; then
      dnl Only a version probe: the flags come from the IMAGEMAGICK check below,
      dnl so don't define a second set of IMAGEMAGICK7_* variables.
      AC_MSG_CHECKING([for ImageMagick >= 7.0.1])
      PKG_CHECK_EXISTS([ImageMagick >= 7.0.1],
	 [HAVE_IMAGEMAGICK7=yes
	  AC_DEFINE(HAVE_IMAGEMAGICK7, 1, [ImageMagick version 7 or higher is available.])
	  AC_MSG_RESULT([yes])
	 ],
	 [AC_MSG_RESULT([no])]
	)
      PKG_CHECK_MODULES([IMAGEMAGICK],
         [ImageMagick >= 5.2.1],
	 [HAVE_MAGICK=yes
	  HAVE_IMAGEMAGICK=yes
	  MAGICK_LIBRARY=ImageMagick
	  AC_DEFINE(HAVE_IMAGEMAGICK, 1, [ImageMagick library is available.])
	 ],
	AC_MSG_ERROR([Neither GraphicsMagick nor ImageMagick are available. Try recompiling with --without-magick.])
	)
  fi
  if test "x${HAVE_MAGICK}" = xyes; then
    AC_DEFINE(HAVE_MAGICK, 1, [GraphicsMagick or ImageMagick library is available or not])
	AC_ARG_ENABLE([magick-readers],
		      AS_HELP_STRING([--disable-magick-readers], [Don't use *Magick as a reader for BMP/PGM/PNM/PPM/TGA files])
	)
	AS_IF([test "x$enable_magick_readers" != "xno"], [
		   HAVE_MAGICK_READERS=yes
		   AC_DEFINE(HAVE_MAGICK_READERS, 1, [Use Magick readers for simple formats.])
	])
  fi
fi

AM_CONDITIONAL(HAVE_MAGICK, test "x$HAVE_MAGICK" = xyes)
AM_CONDITIONAL(HAVE_IMAGEMAGICK, test "x$HAVE_IMAGEMAGICK" = xyes)
AM_CONDITIONAL(HAVE_GRAPHICSMAGICK, test "x$HAVE_GRAPHICSMAGICK" = xyes)
AM_CONDITIONAL(HAVE_MAGICK_READERS, test "x$HAVE_MAGICK_READERS" = xyes)

dnl
dnl LIBPNG
dnl

AC_ARG_WITH(png,
[  --with-png  compile with png (default)
  --without-png  compile without png],,with_png=yes)
dnl Anything but yes and no used to disable it quietly (#494).
AS_CASE([$with_png], [yes|no], [],
	[AC_MSG_ERROR([--with-png takes yes or no, not '$with_png'; for a libpng installed elsewhere, add its pkgconfig directory to PKG_CONFIG_PATH])])

HAVE_LIBPNG=no
if test "x${with_png}" = xyes; then
	PKG_CHECK_MODULES([LIBPNG],[libpng],
		  [
		   HAVE_LIBPNG=yes
		   AC_DEFINE(HAVE_LIBPNG,1,[Define to 1 if the PNG library is available])
		   ],
		   [
		    AC_MSG_WARN([*** Cannot find libpng.            ***])
		    AC_MSG_WARN([*** PNG input handler is disabled. ***])
		    ]
		  )
else
		AC_MSG_WARN([*** libpng input handler is disabled.           ***])
fi
AM_CONDITIONAL(HAVE_LIBPNG, test $HAVE_LIBPNG = yes)

dnl
dnl cairo (optional: the -refine post-fit curve refinement, issue #354).
dnl Refinement renders the fitted fills with cairo -- the rasteriser librsvg
dnl draws SVG with -- and nudges the control points to match the input better.
dnl Without cairo the feature compiles to a no-op and -refine is rejected.
dnl
AC_ARG_WITH(cairo,
[  --with-cairo  compile with cairo for -refine curve refinement (default: auto)
  --without-cairo  compile without cairo (-refine unavailable)],,with_cairo=auto)
AS_CASE([$with_cairo], [yes|no|auto], [],
	[AC_MSG_ERROR([--with-cairo takes yes, no or auto, not '$with_cairo'])])

HAVE_CAIRO=no
if test "x${with_cairo}" != xno; then
	PKG_CHECK_MODULES([CAIRO],[cairo],
		  [
		   HAVE_CAIRO=yes
		   AC_DEFINE(HAVE_CAIRO,1,[Define to 1 if cairo is available for curve refinement])
		   ],
		   [
		    if test "x${with_cairo}" = xyes; then
		      AC_MSG_ERROR([--with-cairo given but cairo (cairo.pc) was not found])
		    fi
		    AC_MSG_WARN([*** cairo not found; -refine curve refinement disabled. ***])
		    ])
fi
AM_CONDITIONAL(HAVE_CAIRO, test $HAVE_CAIRO = yes)

dnl
dnl zlib (for the compressed-SVG .svgz writer, issue #352)
dnl
dnl Prefer pkg-config, but fall back to the plain library and header: on macOS
dnl zlib ships in the SDK with no zlib.pc (and Homebrew's is keg-only), so
dnl PKG_CHECK_MODULES alone would abort configure even though -lz works.
PKG_CHECK_MODULES([ZLIB],[zlib],[],[
	AC_CHECK_HEADER([zlib.h],[],
		[AC_MSG_ERROR([zlib.h not found; zlib is required for .svgz output])])
	AC_CHECK_LIB([z],[deflate],[ZLIB_LIBS="-lz"],
		[AC_MSG_ERROR([zlib (-lz) not found; zlib is required for .svgz output])])
	ZLIB_CFLAGS=""
	AC_SUBST([ZLIB_LIBS])
	AC_SUBST([ZLIB_CFLAGS])
])

dnl
dnl pstoedit library
dnl

HAVE_LIBPSTOEDIT=no
AC_ARG_WITH(pstoedit,
[  --with-pstoedit link with pstoedit library (default)
  --without-pstoedit do not link with pstoedit library],,with_pstoedit=yes)
dnl Anything but yes and no used to disable it quietly (#494).
AS_CASE([$with_pstoedit], [yes|no], [],
	[AC_MSG_ERROR([--with-pstoedit takes yes or no, not '$with_pstoedit'; for a pstoedit installed elsewhere, add its pkgconfig directory to PKG_CONFIG_PATH])])
if test "x${with_pstoedit}" = xyes; then
	PKG_CHECK_MODULES([LIBPSTOEDIT],
			  [pstoedit >= 3.32.0],
			  [
			   HAVE_LIBPSTOEDIT=yes
			   AC_DEFINE(HAVE_LIBPSTOEDIT,1,[Define to 1 if the pstoedit library is available])
			   ],
			  )
	dnl pstoedit.pc gives either the directory that holds pstoedll.h
	dnl (Fedora, Homebrew 4.4) or its parent (Homebrew 4.3), so look
	dnl for it both ways (#493).
	save_CPPFLAGS=$CPPFLAGS
	CPPFLAGS="$CPPFLAGS $LIBPSTOEDIT_CFLAGS"
	AC_CHECK_HEADERS([pstoedll.h pstoedit/pstoedll.h], [break])
	CPPFLAGS=$save_CPPFLAGS
	if test "x$ac_cv_header_pstoedll_h" != xyes &&
	   test "x$ac_cv_header_pstoedit_pstoedll_h" != xyes; then
		AC_MSG_ERROR([pstoedit found, but not its pstoedll.h])
	fi
else
AC_MSG_WARN([pstoedit output functions are disabled from command line.])
fi
AM_CONDITIONAL(HAVE_LIBPSTOEDIT, test x$HAVE_LIBPSTOEDIT = xyes)

dnl
dnl GLib2
dnl

dnl GLib 2.72 is the first release whose GArray counts its allocation in
dnl gsize and refuses an array too large for guint, instead of silently
dnl reallocating it to 16 bytes once it passes 2^31 bytes.  AutoTrace's own
dnl arrays can grow that large for big images.
PKG_CHECK_MODULES(GLIB2, glib-2.0 >= 2.72 gmodule-2.0 >= 2.72 gthread-2.0 >= 2.72 gobject-2.0 >= 2.72,
                  glib_ok=yes, glib_ok=no)
if test "x${glib_ok}" != "xyes"; then
   AC_MSG_ERROR([cannot find glib-2.0 >= 2.72])
else
   dnl Warn at build time about any GLib API deprecated by, or newer than,
   dnl the 2.72 floor, so the minimum stays honest.
   GLIB2_CFLAGS="$GLIB2_CFLAGS -DGLIB_VERSION_MIN_REQUIRED=GLIB_VERSION_2_72 -DGLIB_VERSION_MAX_ALLOWED=GLIB_VERSION_2_72"
fi

dnl GIO (part of the GLib stack, so always present when glib-2.0 is) backs the
dnl GObject API's GFile and GCancellable.  It is linked into libautotrace only
dnl when that API is built, i.e. under HAVE_INTROSPECTION (see Makefile.am).
PKG_CHECK_MODULES(GIO, gio-2.0 >= 2.72)

dnl --- GObject-Introspection (optional) ------------------------------------
dnl Build Autotrace-@VERSION@.typelib so libautotrace can be driven through
dnl GObject-Introspection from Python, JavaScript or Vala -- for example a
dnl GIMP 3 plug-in that calls the library directly instead of spawning the
dnl autotrace program.  It needs g-ir-scanner (gobject-introspection-devel);
dnl without it, or with --disable-introspection, the library builds unchanged.
dnl GOBJECT_INTROSPECTION_CHECK comes from introspection.m4, shipped by
dnl gobject-introspection's development package.  Guard it so autoreconf still
dnl works where that package is absent: there, HAVE_INTROSPECTION is simply
dnl false and the library builds without the bindings.
m4_ifdef([GOBJECT_INTROSPECTION_CHECK], [GOBJECT_INTROSPECTION_CHECK([1.54.0])],
         [AM_CONDITIONAL([HAVE_INTROSPECTION], [false])])

dnl When the GObject API is built, its installed header pulls in gio-2.0 and the
dnl library references GIO, so a consumer (above all one linking statically)
dnl needs gio-2.0 from autotrace.pc.  Export it only then.
AS_IF([test "x$found_introspection" = xyes],
      [AUTOTRACE_PC_GIO_REQUIRES=", gio-2.0 >= 2.72"], [AUTOTRACE_PC_GIO_REQUIRES=""])
AC_SUBST([AUTOTRACE_PC_GIO_REQUIRES])

dnl po/Makefile.in FIXME FIXME FIXME
AC_CONFIG_FILES([po/Makefile.in Makefile autotrace.pc])
AC_OUTPUT

echo "

Configuration:
	graphics/imagemagick output support:	$HAVE_MAGICK ($MAGICK_LIBRARY) (magick readers only: $HAVE_MAGICK_READERS)
	libpng output support:			$HAVE_LIBPNG
	pstoedit output support:		$HAVE_LIBPSTOEDIT

"
