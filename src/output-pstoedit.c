/*
 * Copyright (C) 2002, 2003 Masatake YAMATO
 * SPDX-FileCopyrightText: © 2002-2003 Martin Weber
 * SPDX-FileCopyrightText: © 2002-2003 Masatake YAMATO
 * SPDX-FileCopyrightText: © 2017-2025 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif /* Def: HAVE_CONFIG_H */

#include "autotrace.h"
#include "autotrace-private.h"
#include "output.h"
#include "output-pstoedit.h"
#include "logreport.h"

#include <stdio.h>
#include <unistd.h>
#include <glib/gstdio.h>

/* pstoedit.h is a C++ header; pstoedll.h is the C-compatible description of
   the plain C entry points, meant for clients like us.  Depending on
   pstoedit.pc, the -I it gives reaches it directly or as pstoedit/.  */
#ifdef HAVE_PSTOEDLL_H
#include <pstoedll.h>
#else
#include <pstoedit/pstoedll.h>
#endif

extern pstoedit_checkversion_func pstoedit_checkversion;
extern pstoedit_plainC_func pstoedit_plainC;
extern getPstoeditDriverInfo_plainC_func getPstoeditDriverInfo_plainC;
extern clearPstoeditDriverInfo_plainC_func clearPstoeditDriverInfo_plainC;

static int output_pstoedit_writer(FILE *file, gchar *name, int llx, int lly, int urx, int ury,
                                  at_output_opts_type *opts, at_spline_list_array_type shape,
                                  at_msg_func msg_func, gpointer msg_data, gpointer user_data);

static gchar *make_temporary_file(const gchar *template, int *fd);

/* This output routine uses two temporary files to keep the
   both the command line syntax of autotrace and the
   pstoedit API.

   shape -> bo file(tmpfile_name_p2e)
   -> specified formatted file(tmpfile_name_pstoedit)
   -> file */
static int output_pstoedit_writer(FILE *file, gchar *name, int llx, int lly, int urx, int ury,
                                  at_output_opts_type *opts, at_spline_list_array_type shape,
                                  at_msg_func msg_func, gpointer msg_data, gpointer user_data)
{
  at_spline_writer *p2e_writer = NULL;
  int p2e_fd = -1;
  g_autofree gchar *tmpfile_name_p2e = make_temporary_file("at-bo-XXXXXX", &p2e_fd);
  g_autofree gchar *tmpfile_name_pstoedit = make_temporary_file("at-fo-XXXXXX", NULL);
  g_autofree gchar *contents = NULL;
  gsize length;
  const gchar *symbolicname = (const gchar *)user_data;
  const char *argv[] = {
      "pstoedit", // argv[0] - program name
      "-f",       // format flag
      symbolicname,
      "-bo",                // backend options flag
      tmpfile_name_p2e,     // input file
      tmpfile_name_pstoedit // output file
  };
  FILE *tmpfile;
  int result = -1;

  if (tmpfile_name_p2e == NULL || tmpfile_name_pstoedit == NULL)
    goto cleanup;

  /*
   * shape -> bo file
   */
  tmpfile = fdopen(p2e_fd, "w");
  if (tmpfile == NULL)
    goto cleanup;
  p2e_fd = -1; /* now owned by tmpfile */
  p2e_writer = at_output_get_handler_by_suffix("p2e");
  at_splines_write(p2e_writer, tmpfile, tmpfile_name_p2e, opts, &shape, msg_func, msg_data);
  fclose(tmpfile);

  /*
   * bo file -> specified formatted file
   */
  pstoedit_plainC(G_N_ELEMENTS(argv), argv, NULL);

  /*
   * specified formatted file(tmpfile_name_pstoedit) -> file
   */
  if (g_file_get_contents(tmpfile_name_pstoedit, &contents, &length, NULL)) {
    fwrite(contents, 1, length, file);
    result = 0;
  }

cleanup:
  if (p2e_fd >= 0)
    close(p2e_fd);
  if (tmpfile_name_pstoedit)
    g_remove(tmpfile_name_pstoedit);
  if (tmpfile_name_p2e)
    g_remove(tmpfile_name_p2e);
  return result;
}

/* pstoedit drivers not offered as output formats: the debugging and
   PostScript pass-through back ends, and the two whose suffixes clash
   with autotrace's own SVG and AI writers.  */
static const gchar *const unusable_writers[] = {
    "sam", "dbg", "gs", "psf", "fps", "ps", "spsc", "debug", "dump", "ps2as", "svg", "ai", NULL};

static gboolean unusable_writer_p(const gchar *suffix)
{
  return g_strv_contains(unusable_writers, suffix);
}

/* Create an empty, private file named after TEMPLATE in the temporary
   directory and return its name, or NULL if that fails.  The open
   descriptor is stored in *FD when FD is not NULL and closed otherwise.  */
static gchar *make_temporary_file(const gchar *template, int *fd)
{
  gchar *name = NULL;
  int tmpfd = g_file_open_tmp(template, &name, NULL);

  if (tmpfd < 0)
    return NULL;
  if (fd)
    *fd = tmpfd;
  else
    close(tmpfd);
  return name;
}

int install_output_pstoedit_writers(void)
{
  struct DriverDescription_S *dd_start, *dd_tmp;

  /* The interface number is checked for equality: the struct layout below
     is the one from the header we were compiled against, so the library
     must be the same generation.  */
  if (!pstoedit_checkversion(pstoeditdllversion)) {
    WARNING("this autotrace was built for pstoedit interface %u, which the installed "
            "pstoedit library does not provide; pstoedit output formats are disabled",
            pstoeditdllversion);
    return 0;
  }

  dd_start = getPstoeditDriverInfo_plainC();

  if (dd_start) {
    dd_tmp = dd_start;
    while (dd_tmp->symbolicname) {
      if (unusable_writer_p(dd_tmp->suffix)) {
        dd_tmp++;
        continue;
      }
      if (!at_output_get_handler_by_suffix(dd_tmp->suffix))
        at_output_add_handler_full(dd_tmp->suffix, dd_tmp->explanation, output_pstoedit_writer, 0,
                                   g_strdup(dd_tmp->symbolicname), g_free);
      if (!at_output_get_handler_by_suffix(dd_tmp->symbolicname))
        at_output_add_handler_full(dd_tmp->symbolicname, dd_tmp->explanation,
                                   output_pstoedit_writer, 0, g_strdup(dd_tmp->symbolicname),
                                   g_free);
      dd_tmp++;
    }
  }
  clearPstoeditDriverInfo_plainC(dd_start);
  return 0;
}
