/*
 * SPDX-FileCopyrightText: © 2000 Enrico Persiani
 * SPDX-FileCopyrightText: © 2000 Johannes.Schindelin
 * SPDX-FileCopyrightText: © 2000 MenTaLguY
 * SPDX-FileCopyrightText: © 2000-2003 Martin Weber
 * SPDX-FileCopyrightText: © 2000-2003 Masatake YAMATO
 * SPDX-FileCopyrightText: © 2001 Per Grahn
 * SPDX-FileCopyrightText: © 2017-2025 Peter Lemenkov
 * SPDX-FileCopyrightText: © 2020 Han Mertens
 * SPDX-FileCopyrightText: © 2020 uglygus
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* main.c: main driver for autotrace -- convert bitmaps to splines. */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif /* Def: HAVE_CONFIG_H */

#include "autotrace.h"
#include "logreport.h"
#include <getopt.h>
#include "filename.h"
#include "atou.h"
#include "input.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#endif
#ifndef O_BINARY
#define O_BINARY 0
#endif

#undef N_
#include "intl.h"
#ifdef ENABLE_NLS
#include <locale.h>
#endif
#include <glib.h>
#include <glib/gstdio.h>

/* Pointers to functions based on input format.  (-input-format)  */
static at_bitmap_reader *input_reader = NULL;

/* The name of the file we're going to write.  (-output-file) */

static char *output_name = (char *)"";

/* The output function. (-output-format) */
static at_spline_writer *output_writer = NULL;

/* Whether to print version information */
static gboolean printed_version;

/* Whether to dump a bitmap file */
static gboolean dumping_bitmap = FALSE;

/* Report tracing status in real time (--report-progress) */
static gboolean report_progress = FALSE;
#define dot_printer_max_column 50
#define dot_printer_char '|'
static void dot_printer(gfloat percentage, gpointer client_data);

static char *read_command_line(int, char *[], at_fitting_opts_type **, at_input_opts_type *,
                               at_output_opts_type *);

static void dump(at_bitmap *bitmap, FILE *fp);

/* Create NAME for writing with an explicit mode of 0644 (the umask still
   applies), rather than the 0666 that fopen() would ask for, and as a
   binary stream.  Returns NULL with errno set on failure.  */
static FILE *create_output_file(const char *name);

static void input_list_formats(FILE *file);
static void output_list_formats(FILE *file);

static void exception_handler(const gchar *msg, at_msg_type type, gpointer data);
static void exit_on_error(GError *error) G_GNUC_NORETURN;

#define DEFAULT_FORMAT "eps"

int main(int argc, char *argv[])
{
  at_fitting_opts_type *fitting_opts;
  at_input_opts_type *input_opts;
  at_output_opts_type *output_opts;
  char *input_name;
  at_splines_type *splines;
  at_bitmap *bitmap;
  FILE *output_file;
  FILE *dump_file;
  GError *error = NULL;

  at_progress_func progress_reporter = NULL;
  int progress_stat = 0;

  /* Initialize logging first */
  init_logging();

  autotrace_init();

#ifdef ENABLE_NLS
  setlocale(LC_ALL, "");
  bindtextdomain(PACKAGE, LOCALEDIR);
  textdomain(PACKAGE);
#endif /* Def: ENABLE_NLS */

  fitting_opts = at_fitting_opts_new();
  input_opts = at_input_opts_new();
  output_opts = at_output_opts_new();

  input_name = read_command_line(argc, argv, &fitting_opts, input_opts, output_opts);

  if (output_name != NULL && input_name != NULL && 0 == g_ascii_strcasecmp(output_name, input_name))
    FATAL(_("Input and output file may not be the same"));

  /* Set input_reader if it is not set in command line args */
  if (!input_reader)
    input_reader = at_input_get_handler(input_name);

  /* Set output_writer if it is not set in command line args
     Step1. Guess from a file name.
     Step2. Use default. */
  if (!output_writer)
    output_writer = at_output_get_handler(output_name);
  if (!output_writer) {
    output_writer = at_output_get_handler_by_suffix(DEFAULT_FORMAT);
    if (output_writer == NULL)
      FATAL(_("Default format %s is not supported"), DEFAULT_FORMAT);
  }

  /* Open output file */
  if (!strcmp(output_name, "")) {
    output_file = stdout;
#ifdef _WIN32
    /* stdout is a text stream on Windows and would turn every LF into
       CR LF, which corrupts the binary formats.  */
    _setmode(_fileno(stdout), _O_BINARY);
#endif
  } else {
    output_file = create_output_file(output_name);
    if (output_file == NULL) {
      int err = errno;
      perror(output_name);
      at_input_opts_free(input_opts);
      at_output_opts_free(output_opts);
      at_fitting_opts_free(fitting_opts);
      exit(err);
    }
  }

  /* Open the main input file.  */
  if (input_reader != NULL) {
    bitmap = at_bitmap_read_with_error(input_reader, input_name, input_opts, exception_handler,
                                       NULL, &error);
    if (bitmap == NULL) {
      at_input_opts_free(input_opts);
      at_output_opts_free(output_opts);
      at_fitting_opts_free(fitting_opts);
      exit_on_error(error);
    }

    at_input_opts_free(input_opts);
  } else
    FATAL(_("Unsupported input format"));

  if (report_progress) {
    progress_reporter = dot_printer;
    fprintf(stderr, "%-15s", input_name);
  };

  splines = at_splines_trace(bitmap, fitting_opts, exception_handler, NULL, progress_reporter,
                             &progress_stat, NULL, NULL, &error);
  if (splines == NULL) {
    at_bitmap_free(bitmap);
    at_output_opts_free(output_opts);
    at_fitting_opts_free(fitting_opts);
    exit_on_error(error);
  }

  /* Dump loaded bitmap if needed */
  if (dumping_bitmap) {
    gboolean gray = at_bitmap_get_planes(bitmap) == 1;
    g_autofree gchar *input_rootname = remove_suffix(input_name);
    g_autofree gchar *dumpfile_name =
        g_strconcat(input_rootname, gray ? ".dump.pgm" : ".dump.ppm", NULL);

    dump_file = create_output_file(dumpfile_name);
    if (dump_file == NULL) {
      int err = errno;
      perror(dumpfile_name);
      at_bitmap_free(bitmap);
      at_splines_free(splines);
      at_output_opts_free(output_opts);
      at_fitting_opts_free(fitting_opts);
      exit(err);
    }
    fprintf(dump_file, "%s\n# Created by AutoTrace\n%d %d\n255\n", gray ? "P5" : "P6",
            at_bitmap_get_width(bitmap), at_bitmap_get_height(bitmap));
    dump(bitmap, dump_file);
    fclose(dump_file);
  }

  /* A failed write, such as one to a full disk, used to go unnoticed.  */
  if (!at_splines_write_with_error(output_writer, output_file, output_name, output_opts, splines,
                                   exception_handler, NULL, &error)) {
    at_bitmap_free(bitmap);
    at_splines_free(splines);
    at_output_opts_free(output_opts);
    at_fitting_opts_free(fitting_opts);
    exit_on_error(error);
  }
  at_output_opts_free(output_opts);

  if (output_file != stdout && fclose(output_file) != 0) {
    at_bitmap_free(bitmap);
    at_splines_free(splines);
    at_fitting_opts_free(fitting_opts);
    exit_on_error(g_error_new(AT_ERROR, AT_ERROR_FAILED, _("Writing %s failed: %s"), output_name,
                              g_strerror(errno)));
  }

  at_splines_free(splines);
  at_bitmap_free(bitmap);
  at_fitting_opts_free(fitting_opts);

  if (report_progress)
    fputs("\n", stderr);

  return 0;
}

/* Parse a real-valued option argument.  atof() honours LC_NUMERIC, so in a
   locale with a decimal comma "2.5" silently became 2; always parse in the
   C locale instead.  */
static gfloat parse_real(const gchar *s)
{
  gchar *end;
  gdouble value = g_ascii_strtod(s, &end);

  if (end == s || *end != '\0')
    FATAL(_("Invalid real number: '%s'"), s);

  return (gfloat)value;
}

/* Parse a resize dimension such as "10.5cm" or "200" into a positive
   length.  A unit suffix, if present, is returned in *UNIT and *HAS_UNIT is
   set; a bare number leaves both untouched.  Exits on a bad number, an
   unknown unit, or a value that isn't positive.  */
static gfloat parse_dimension(const gchar *s, at_output_dimension_unit *unit, gboolean *has_unit)
{
  static const struct {
    const char *suffix;
    at_output_dimension_unit unit;
  } units[] = {{"px", AT_UNIT_PX}, {"pt", AT_UNIT_PT}, {"pc", AT_UNIT_PC},    {"mm", AT_UNIT_MM},
               {"cm", AT_UNIT_CM}, {"in", AT_UNIT_IN}, {"%", AT_UNIT_PERCENT}};
  gchar *end;
  gdouble value = g_ascii_strtod(s, &end);

  if (end == s)
    FATAL(_("Invalid dimension: '%s'"), s);
  while (g_ascii_isspace(*end))
    end++;

  *has_unit = FALSE;
  if (*end != '\0') {
    for (gsize i = 0; i < G_N_ELEMENTS(units); i++)
      if (g_ascii_strcasecmp(end, units[i].suffix) == 0) {
        *unit = units[i].unit;
        *has_unit = TRUE;
        break;
      }
    if (!*has_unit)
      FATAL(_("Unknown unit in dimension '%s'; use px, pt, pc, mm, cm, in or %%"), s);
  }

  if (!(value > 0))
    FATAL(_("Dimension must be positive: '%s'"), s);

  return (gfloat)value;
}

/* Reading the options.  */

#define USAGE1                                                                                     \
  "Options:\
<input_name> must be a supported image file.\n\
  You can use '--' or '-' to start an option.\n\
  You can use any unambiguous abbreviation for an option name.\n\
  You can separate option names and values with '=' or ' '.\n\
\n\
-adaptive-threshold: binarise the image to black and white with a local\n\
    (Bradley-Roth) threshold before tracing, so scanned or unevenly-lit line\n\
    art traces cleanly where a single global cutoff would drop faint strokes\n\
    or flood shadows.  Default doesn't.\n\n\
-adaptive-threshold-window <unsigned>: side length in pixels of the block\n\
    whose mean each pixel is compared against for -adaptive-threshold;\n\
    default 0 auto-derives about 1/8 of the shorter image dimension.\n\n\
-adaptive-threshold-sensitivity <real>: for -adaptive-threshold, how far\n\
    below the local mean (percent) a pixel must be to count as foreground;\n\
    0..100, default 15.\n\n\
-background-color <hexadecimal>: the color of the background that should\n\
    be ignored, for example FFFFFF; default is no background color.\n\n\
-centerline: trace a character's centerline, rather than its outline.\n\n\
-centerline-clean: for a -centerline trace, snap anti-aliased edge pixels to\n\
    the nearer flat colour first (as -snap-antialiasing does), so an\n\
    anti-aliased or multi-colour image gives one centreline per stroke\n\
    rather than an extra line along every colour band.  Only affects\n\
    -centerline; default doesn't.\n\n\
-centerline-method <rosenfeld|cat>: how a -centerline trace reduces each\n\
    stroke to a path: 'rosenfeld' (the default) thins the pixels in place;\n\
    'cat' builds a chordal axis from a triangulation of the outline, which\n\
    stays clean where several strokes meet.  'cat' wants a clean outline: on\n\
    anti-aliased art combine it with -centerline-clean, or its fringe can add\n\
    stray branches.  Only affects -centerline.\n\n\
-charcode <unsigned>: code of character to load from GF font file.\n\n\
-color-count <unsigned>: number of colors a color bitmap is reduced to,\n\
    it does not work on grayscale, allowed are 1..256;\n\
    default is 0, that means no color reduction is done.\n\n\
-color-space <rgb|oklab>: color space the -color-count reduction measures\n\
    color distance in: oklab groups colors by how different they look (the\n\
    perceptual OKLab space), rgb by raw channel distance. Has no effect\n\
    without -color-count. Default is rgb.\n\n\
-compress: in PDF output, compress the page content stream with the\n\
    /FlateDecode filter, making the file smaller; other formats ignore it.\n\
    Default doesn't.\n\n\
-corner-always-threshold <angle-in-degrees>: if the angle at a pixel is\n\
    less than this, it is considered a corner, even if it is within\n\
    `corner-surround' pixels of another corner; default is 60.\n\n\
-corner-surround <unsigned>: number of pixels on either side of a\n\
    point to consider when determining if that point is a corner;\n\
    default is 4.\n\n\
-corner-threshold <angle-in-degrees>: if a pixel, its predecessor(s),\n\
    and its successor(s) meet at an angle smaller than this, it's a\n\
    corner; default is 100.\n\n\
-deblock: smooth away the 8x8 block-edge artefacts of a JPEG (or a copy of\n\
    one saved in another format) before tracing, so a slowly shaded area\n\
    does not trace as a staircase along the block grid.  The grid's phase is\n\
    found from the image, so a cropped JPEG works too; large steps, which are\n\
    real edges, are kept, and an image with no block grid is left unchanged.\n\
    Default doesn't.\n\n\
-despeckle-level <unsigned>: 0..20; default is 0: no despeckling.\n\
    Merge regions smaller than 2^(level-1) pixels into their most\n\
    similar neighbour, if its colour is close enough.\n\n\
-despeckle-tightness <real>: 0.0..8.0; default is 2.0.  Higher values\n\
    merge only regions of a similar colour.  With the defaults, black\n\
    specks on white stay; for black-and-white images, use\n\
    -despeckle-tightness 0 -noise-removal 1.\n\n\
-dpi <unsigned>: The dots per inch value in the input image, affects scaling\n\
    of mif output image\n\n\
-dxf-splines: in DXF output, write each contour as one R13 SPLINE entity\n\
    holding the cubic control points exactly, instead of the default R12\n\
    polyline of flattened straight segments; other formats ignore it.\n\n"
#define USAGE2                                                                                     \
  "\n\
-error-threshold <real>: subdivide fitted curves that are off by\n\
    more pixels than this; default is 2.0.\n\n\
-filter-iterations <unsigned>: smooth the curve this many times\n\
    before fitting; default is 4.\n\n\
-gradients: when the whole image, or a region of it over a flat background,\n\
    is a single linear colour gradient, write it as one shape with a gradient\n\
    fill (SVG, PDF, EPS) rather than a stack of flat colour bands; other\n\
    output formats fall back to a flat colour. Default doesn't.\n\n\
-input-format: Available formats: %s.\n\n\
-help: print this message.\n\n\
-keep-knees: keep the pixels where an outline steps one pixel aside and\n\
    back, which are removed before fitting by default.  That often traces\n\
    curves and anti-aliased edges more closely, with more and shorter\n\
    curves, but can round off sharp corners.\n\n\
-line-reversion-threshold <real>: if a spline is closer to a straight\n\
    line than this, weighted by the square of the curve length, keep it a\n\
    straight line even if it is a list with curves; default is .01.\n\n\
-line-threshold <real>: if the spline is not more than this far away\n\
    from the straight line defined by its endpoints,\n\
    then output a straight line; default is 1.\n\n\
-list-output-formats: print a list of supported output formats to stderr.\n\n\
-list-input-formats: print a list of supported input formats to stderr.\n\n\
-list-presets: print a list of the presets to stderr.\n\n\
-log <level>: print diagnostics of this level and above to stderr;\n\
    one of error, warning, info, debug; default is warning.\n\n\
-noise-removal <real>: 0.0..1.0; default is 0.99.  The base limit on the\n\
    colour difference that despeckling merges, as a fraction of the full\n\
    range; -despeckle-tightness adjusts it for each region size.\n\n\
-output-file <filename>: write to <filename>; the default, and\n\
    a <filename> of -, is standard output.\n\n\
-output-format <format>: use format <format> for the output file. Available formats:\n\
    %s\n\n\
-palette <hex,...>: snap every pixel to the nearest colour of this fixed\n\
    palette (nearest in the perceptual OKLab space) before tracing, for brand\n\
    colours or a limited ink set.  The value is a comma-separated list of\n\
    RRGGBB hex colours, for example FF0000,00FF00,0000FF.  Default: none.\n\n\
-palette-file <filename>: read the -palette list from <filename>: one RRGGBB\n\
    hex colour per line, blank lines and #-comments ignored.\n\n\
-preserve-width: preserve line width prior to thinning.\n\n\
-preset <name>: start from the options of the preset <name>, one of\n\
    lineart, logo, photo and scan (see -list-presets).  It applies before\n\
    every other option, wherever it is, so they change it.\n\n\
-recognize-lines: straighten an edge that is nearly straight into an exact\n\
    line, and square up a line that runs within 2.5 degrees of horizontal or\n\
    vertical onto that axis, for cleaner technical drawings, logos and\n\
    CNC/laser art.  Default doesn't.\n\n\
-recognize-arcs: replace a closed outline that is really a circle or an\n\
    ellipse with a single exact arc, for cleaner technical drawings, logos\n\
    and CNC/laser art.  Default doesn't.\n\n\
-refine: after fitting, adjust the Bezier control points so the rendered\n\
    outline matches the input image more closely, at the same node count (no\n\
    splits or merges).  Helps most on anti-aliased art; needs a build with\n\
    cairo, and never makes a trace worse.  Default doesn't.\n\n\
-remove-adjacent-corners: remove corners that are adjacent.\n\n\
-restore-corners: put back a sharp corner that anti-aliasing or blur has\n\
    rounded, by fitting a line to the edge on either side of the bend and\n\
    moving the corner to their intersection; a smooth curve is left alone.\n\
    Best combined with -subpixel-edges.  Default doesn't.\n\n\
-simplify <real>: after fitting, re-fit each smooth run of curves with the\n\
    fewest cubic Beziers that stay within this many pixels of the fitted\n\
    path, cutting node count and file size with no visible change. Corners\n\
    are kept. 0 (the default) turns the pass off.\n\n\
-smoothness <real>: edge-preserving smoothing radius for photographs, in\n\
    pixels; 0 (the default) is off.  Run before colour reduction, it\n\
    averages out sensor noise while keeping edges, so that -color-count\n\
    finds fewer, cleaner regions.  The photo preset sets it.\n\n\
-snap-antialiasing: give anti-aliased edge pixels the nearer of the flat\n\
    colours on either side before tracing, so that each edge becomes one\n\
    outline rather than many thin ones.  Images without a few flat colours,\n\
    such as most photographs, are traced unchanged.\n\n\
-subpixel-edges: place each outline edge at the sub-pixel position read from\n\
    the anti-aliased pixels across it, rather than at a whole-pixel boundary,\n\
    so that curves and diagonals follow the artwork more closely.  Best\n\
    combined with -snap-antialiasing.  Default doesn't.\n\n\
-svg-separate-paths: in SVG output, write each stroke of a -centerline\n\
    trace as its own path element.  By default the strokes of one colour\n\
    make up a single path, one subpath per stroke.\n\n\
-tangent-surround <unsigned>: number of points on either side of a\n\
    point to consider when computing the tangent at that point; default is 3.\n\n\
-report-progress: report tracing status in real time.\n\n\
-debug-bitmap: dump loaded bitmap to <input_name>.bitmap.ppm or pgm.\n\n\
-version: print the version number of this program.\n\n\
-W <dim>, -H <dim>: resize SVG output to this width (-W) or height (-H),\n\
    keeping the aspect ratio if only one is given.  <dim> is a number with\n\
    an optional unit: px (the default), pt, pc, mm, cm, in or %%.  The\n\
    drawing is scaled through a viewBox; other output formats ignore it.\n\
    For example, -W 10.5cm.\n\n\
-watershed: form colour regions with an edge-aware hierarchical watershed\n\
    instead of median-cut colour quantisation.  Regions follow object\n\
    boundaries rather than flat colour bins, which suits photographs and\n\
    complex art.  Replaces -color-count.  Default is off.\n\n\
-watershed-detail <unsigned>: how finely -watershed cuts the region\n\
    hierarchy; the target region count is 2^(detail/25.5), so every 25 or so\n\
    roughly doubles it and 0 collapses the image to one region.  No effect\n\
    without -watershed.  Default 128.\n\n\
-watershed-min-area <unsigned>: with -watershed, absorb any region smaller\n\
    than this many pixels into its most colour-similar neighbour, to remove\n\
    specks.  0 or 1 keeps every region.  Default 16.\n\n\
-width-weight-factor <real>: weight factor for fitting the linewidth.\n\n\
"

/* Parse a comma- or whitespace-separated list of RRGGBB hex colours into
   OPTS->palette / OPTS->palette_count, replacing any previous palette.  Dies
   (FATAL) on a malformed entry or an empty list (issue #580).  */
static void set_palette_from_list(at_fitting_opts_type *opts, const char *list)
{
  gchar **tokens = g_strsplit_set(list, ", \t\n\r", -1);
  at_color *pal = NULL;
  unsigned n = 0, i;

  for (i = 0; tokens[i] != NULL; i++) {
    g_autoptr(GError) error = NULL;
    at_color *c;

    if (tokens[i][0] == '\0') /* empty field between adjacent separators */
      continue;
    c = at_color_parse(tokens[i], &error);
    if (error)
      FATAL("%s", error->message);
    pal = g_renew(at_color, pal, n + 1);
    pal[n++] = *c;
    at_color_free(c);
  }
  g_strfreev(tokens);
  if (n == 0)
    FATAL(_("palette has no colours"));
  at_fitting_opts_set_palette(opts, pal, n); /* copies */
  g_free(pal);
}

/* As set_palette_from_list(), reading the list from PATH: one colour a line,
   with blank lines and #-to-end-of-line comments ignored.  */
static void set_palette_from_file(at_fitting_opts_type *opts, const char *path)
{
  g_autoptr(GError) error = NULL;
  gchar *contents = NULL;
  gchar *p;

  if (!g_file_get_contents(path, &contents, NULL, &error))
    FATAL("%s", error->message);
  /* Blank out #-comments so only colours reach set_palette_from_list().  */
  p = contents;
  while (*p != '\0') {
    if (*p == '#')
      while (*p != '\0' && *p != '\n')
        *p++ = ' ';
    else
      p++;
  }
  set_palette_from_list(opts, contents);
  g_free(contents);
}

/* We return the name of the image to process.  */

static char *read_command_line(int argc, char *argv[], at_fitting_opts_type **fitting_opts_ref,
                               at_input_opts_type *input_opts, at_output_opts_type *output_opts)
{
  /* A local alias so the option-setting code below reads naturally; a -preset
     replaces the whole options object, which is published back through
     *fitting_opts_ref (the struct is opaque, so it cannot be copied in place). */
  at_fitting_opts_type *fitting_opts = *fitting_opts_ref;
  int g; /* `getopt' return code.  */
  int option_index;
  /* -W and -H share one unit; this tracks whether one was set explicitly,
     so a second, different unit is rejected rather than silently ignored.  */
  gboolean resize_unit_set = FALSE;
  struct option long_options[] = {{"adaptive-threshold", 0, 0, 0},
                                  {"adaptive-threshold-sensitivity", 1, 0, 0},
                                  {"adaptive-threshold-window", 1, 0, 0},
                                  {"background-color", 1, 0, 0},
                                  {"centerline", 0, 0, 0},
                                  {"centerline-clean", 0, 0, 0},
                                  {"centerline-method", 1, 0, 0},
                                  {"charcode", 1, 0, 0},
                                  {"color-count", 1, 0, 0},
                                  {"color-space", 1, 0, 0},
                                  {"compress", 0, 0, 0},
                                  {"corner-always-threshold", 1, 0, 0},
                                  {"corner-surround", 1, 0, 0},
                                  {"corner-threshold", 1, 0, 0},
                                  {"deblock", 0, 0, 0},
                                  {"debug-bitmap", 0, (int *)&dumping_bitmap, 1},
                                  {"despeckle-level", 1, 0, 0},
                                  {"despeckle-tightness", 1, 0, 0},
                                  {"dpi", 1, 0, 0},
                                  {"dxf-splines", 0, 0, 0},
                                  {"error-threshold", 1, 0, 0},
                                  {"filter-iterations", 1, 0, 0},
                                  {"gradients", 0, 0, 0},
                                  {"H", 1, 0, 0},
                                  {"help", 0, 0, 0},
                                  {"input-format", 1, 0, 0},
                                  {"keep-knees", 0, 0, 0},
                                  {"line-reversion-threshold", 1, 0, 0},
                                  {"line-threshold", 1, 0, 0},
                                  {"list-input-formats", 0, 0, 0},
                                  {"list-output-formats", 0, 0, 0},
                                  {"list-presets", 0, 0, 0},
                                  {"log", 1, 0, 0},
                                  {"noise-removal", 1, 0, 0},
                                  {"output-file", 1, 0, 0},
                                  {"output-format", 1, 0, 0},
                                  {"palette", 1, 0, 0},
                                  {"palette-file", 1, 0, 0},
                                  {"preserve-width", 0, 0, 0},
                                  {"preset", 1, 0, 0},
                                  {"recognize-lines", 0, 0, 0},
                                  {"recognize-arcs", 0, 0, 0},
                                  {"refine", 0, 0, 0},
                                  {"remove-adjacent-corners", 0, 0, 0},
                                  {"report-progress", 0, (int *)&report_progress, 1},
                                  {"restore-corners", 0, 0, 0},
                                  {"simplify", 1, 0, 0},
                                  {"smoothness", 1, 0, 0},
                                  {"snap-antialiasing", 0, 0, 0},
                                  {"subpixel-edges", 0, 0, 0},
                                  {"svg-separate-paths", 0, 0, 0},
                                  {"tangent-surround", 1, 0, 0},
                                  {"version", 0, (int *)&printed_version, 1},
                                  {"W", 1, 0, 0},
                                  {"watershed", 0, 0, 0},
                                  {"watershed-detail", 1, 0, 0},
                                  {"watershed-min-area", 1, 0, 0},
                                  {"width-weight-factor", 1, 0, 0},
                                  {0, 0, 0, 0}};

  /* Test whether getopt found an option ``A''.
     Assumes the option index is in the variable `option_index', and the
     option table in a variable `long_options'.  */

#define ARGUMENT_IS(a) (0 == g_ascii_strcasecmp(long_options[option_index].name, a))

  /* -preset applies before every other option, wherever it is, so that
     they change it (issue #343): a first pass looks only for it.  Errors
     are reported by the second pass.  The leading "-" makes the first
     pass return the other arguments in order (as 1) instead of moving
     them, which would make the second pass read them differently: a file
     name would become the argument of an option at the end that lacks
     one.  Setting optind to 0 restarts getopt in glibc, the BSDs and
     MinGW.  */
  opterr = 0;
  while ((g = getopt_long_only(argc, argv, "-", long_options, &option_index)) != EOF) {
    at_fitting_opts_type *preset;

    if (g != 0 || !ARGUMENT_IS("preset"))
      continue;
    preset = at_fitting_opts_new_preset(optarg);
    if (preset == NULL)
      FATAL(_("Preset %s doesn't exist; -list-presets lists them"), optarg);
    /* The last -preset wins, so start from the defaults each time.  The opts
       struct is opaque, so replace the whole object (taking ownership of
       PRESET) rather than copying its members, and publish it to the caller. */
    at_fitting_opts_free(fitting_opts);
    fitting_opts = preset;
    *fitting_opts_ref = fitting_opts;
  }
  opterr = 1;
  optind = 0;

  while (TRUE) {

    g = getopt_long_only(argc, argv, "", long_options, &option_index);

    if (g == EOF)
      break;

    if (g == '?')
      exit(1); /* Unknown option.  */

    assert(g == 0); /* We have no short option names.  */

    if (ARGUMENT_IS("background-color")) {
      g_autoptr(GError) error = NULL;

      at_color *bg = at_color_parse(optarg, &error);
      if (error)
        FATAL("%s", error->message);
      at_fitting_opts_set_background_color(fitting_opts, bg);
      /* input_opts is not opaque; hand it the parsed colour (set_ above copied
         it), so no extra copy or free is needed. */
      input_opts->background_color = bg;
    }

    else if (ARGUMENT_IS("compress"))
      at_output_opts_set_compress(output_opts, TRUE);

    else if (ARGUMENT_IS("centerline"))
      at_fitting_opts_set_centerline(fitting_opts, TRUE);

    else if (ARGUMENT_IS("centerline-clean"))
      at_fitting_opts_set_centerline_clean(fitting_opts, TRUE);

    else if (ARGUMENT_IS("centerline-method")) {
      if (0 == g_ascii_strcasecmp(optarg, "rosenfeld"))
        at_fitting_opts_set_centerline_method(fitting_opts, AT_CENTERLINE_ROSENFELD);
      else if (0 == g_ascii_strcasecmp(optarg, "cat"))
        at_fitting_opts_set_centerline_method(fitting_opts, AT_CENTERLINE_CAT);
      else
        FATAL(_("Unknown centerline method %s; use `rosenfeld' or `cat'"), optarg);
    }

    else if (ARGUMENT_IS("charcode")) {
      at_fitting_opts_set_charcode(fitting_opts, strtoul(optarg, 0, 0));
      input_opts->charcode = at_fitting_opts_get_charcode(fitting_opts);
    }

    else if (ARGUMENT_IS("color-count"))
      at_fitting_opts_set_color_count(fitting_opts, atou(optarg));

    else if (ARGUMENT_IS("color-space")) {
      if (0 == g_ascii_strcasecmp(optarg, "rgb"))
        at_fitting_opts_set_color_space(fitting_opts, AT_COLOR_SPACE_RGB);
      else if (0 == g_ascii_strcasecmp(optarg, "oklab"))
        at_fitting_opts_set_color_space(fitting_opts, AT_COLOR_SPACE_OKLAB);
      else
        FATAL(_("Unknown color space %s; use `rgb' or `oklab'"), optarg);
    }

    else if (ARGUMENT_IS("corner-always-threshold"))
      at_fitting_opts_set_corner_always_threshold(fitting_opts, parse_real(optarg));

    else if (ARGUMENT_IS("corner-surround"))
      at_fitting_opts_set_corner_surround(fitting_opts, atou(optarg));

    else if (ARGUMENT_IS("corner-threshold"))
      at_fitting_opts_set_corner_threshold(fitting_opts, parse_real(optarg));

    else if (ARGUMENT_IS("deblock"))
      at_fitting_opts_set_deblock(fitting_opts, TRUE);

    else if (ARGUMENT_IS("despeckle-level"))
      at_fitting_opts_set_despeckle_level(fitting_opts, atou(optarg));

    else if (ARGUMENT_IS("despeckle-tightness"))
      at_fitting_opts_set_despeckle_tightness(fitting_opts, parse_real(optarg));

    else if (ARGUMENT_IS("dpi"))
      at_output_opts_set_dpi(output_opts, atou(optarg));

    else if (ARGUMENT_IS("dxf-splines"))
      at_output_opts_set_dxf_splines(output_opts, TRUE);

    else if (ARGUMENT_IS("error-threshold"))
      at_fitting_opts_set_error_threshold(fitting_opts, parse_real(optarg));

    else if (ARGUMENT_IS("filter-iterations"))
      at_fitting_opts_set_filter_iterations(fitting_opts, atou(optarg));

    else if (ARGUMENT_IS("gradients"))
      at_fitting_opts_set_gradients(fitting_opts, TRUE);

    else if (ARGUMENT_IS("W") || ARGUMENT_IS("H")) {
      /* Resize the output to this width (-W) or height (-H), in SVG; see
         at_output_opts_type.new_width (issue #52).  */
      at_output_dimension_unit u = at_output_opts_get_unit(output_opts);
      gboolean has_unit;
      gfloat value = parse_dimension(optarg, &u, &has_unit);

      if (has_unit) {
        if (resize_unit_set && u != at_output_opts_get_unit(output_opts))
          FATAL(_("-W and -H must use the same unit"));
        at_output_opts_set_unit(output_opts, u);
        resize_unit_set = TRUE;
      }
      if (ARGUMENT_IS("W"))
        at_output_opts_set_new_width(output_opts, value);
      else
        at_output_opts_set_new_height(output_opts, value);
    }

    else if (ARGUMENT_IS("help")) {
      char *ishortlist, *oshortlist;
      fprintf(stderr, _("Usage: %s [options] <input_file_name>\n"), argv[0]);
      fprintf(stderr, USAGE1);
      fprintf(stderr, USAGE2, ishortlist = at_input_shortlist(),
              oshortlist = at_output_shortlist());
      g_free(ishortlist);
      g_free(oshortlist);
      fprintf(stderr, _("\nYou can get the source code of autotrace from \n%s\n"), at_home_site());
      exit(0);
    }

    else if (ARGUMENT_IS("input-format")) {
      input_reader = at_input_get_handler_by_suffix(optarg);
      if (!input_reader)
        FATAL(_("Input format %s is not supported"), optarg);
    }

    else if (ARGUMENT_IS("keep-knees"))
      at_fitting_opts_set_keep_knees(fitting_opts, TRUE);

    else if (ARGUMENT_IS("log"))
      set_log_level(optarg);

    else if (ARGUMENT_IS("line-reversion-threshold"))
      at_fitting_opts_set_line_reversion_threshold(fitting_opts, parse_real(optarg));

    else if (ARGUMENT_IS("line-threshold"))
      at_fitting_opts_set_line_threshold(fitting_opts, parse_real(optarg));

    else if (ARGUMENT_IS("list-input-formats")) {
      fprintf(stderr, _("Supported input formats:\n"));
      input_list_formats(stderr);
      exit(0);
    }

    else if (ARGUMENT_IS("list-output-formats")) {
      fprintf(stderr, _("Supported output formats:\n"));
      output_list_formats(stderr);
      exit(0);
    }

    else if (ARGUMENT_IS("list-presets")) {
      const gchar *const *name;
      fprintf(stderr, _("Presets:\n"));
      for (name = at_fitting_opts_preset_names(); *name != NULL; name++)
        fprintf(stderr, "  %-8s %s\n", *name, at_fitting_opts_preset_description(*name));
      exit(0);
    }

    else if (ARGUMENT_IS("noise-removal"))
      at_fitting_opts_set_noise_removal(fitting_opts, parse_real(optarg));

    else if (ARGUMENT_IS("output-file"))
      /* "-" is the usual spelling for standard output, which an empty
         name selects below.  */
      output_name = strcmp(optarg, "-") == 0 ? "" : optarg;

    else if (ARGUMENT_IS("output-format")) {
      output_writer = at_output_get_handler_by_suffix(optarg);
      if (output_writer == NULL)
        FATAL(_("Output format %s is not supported"), optarg);
    }

    else if (ARGUMENT_IS("preserve-width"))
      at_fitting_opts_set_preserve_width(fitting_opts, TRUE);

    else if (ARGUMENT_IS("preset"))
      ; /* Applied by the first pass above.  */

    else if (ARGUMENT_IS("adaptive-threshold"))
      at_fitting_opts_set_adaptive_threshold(fitting_opts, TRUE);

    else if (ARGUMENT_IS("adaptive-threshold-window"))
      at_fitting_opts_set_adaptive_threshold_window(fitting_opts, atou(optarg));

    else if (ARGUMENT_IS("adaptive-threshold-sensitivity"))
      at_fitting_opts_set_adaptive_threshold_sensitivity(fitting_opts, parse_real(optarg));

    else if (ARGUMENT_IS("palette"))
      set_palette_from_list(fitting_opts, optarg);

    else if (ARGUMENT_IS("palette-file"))
      set_palette_from_file(fitting_opts, optarg);

    else if (ARGUMENT_IS("snap-antialiasing"))
      at_fitting_opts_set_snap_antialiasing(fitting_opts, TRUE);

    else if (ARGUMENT_IS("subpixel-edges"))
      at_fitting_opts_set_subpixel_edges(fitting_opts, TRUE);

    else if (ARGUMENT_IS("remove-adjacent-corners"))
      at_fitting_opts_set_remove_adjacent_corners(fitting_opts, TRUE);

    else if (ARGUMENT_IS("restore-corners"))
      at_fitting_opts_set_restore_corners(fitting_opts, TRUE);

    else if (ARGUMENT_IS("recognize-lines"))
      at_fitting_opts_set_recognize_lines(fitting_opts, TRUE);

    else if (ARGUMENT_IS("recognize-arcs"))
      at_fitting_opts_set_recognize_arcs(fitting_opts, TRUE);

    else if (ARGUMENT_IS("refine"))
      at_fitting_opts_set_refine(fitting_opts, TRUE);

    else if (ARGUMENT_IS("simplify"))
      at_fitting_opts_set_simplify_tolerance(fitting_opts, parse_real(optarg));

    else if (ARGUMENT_IS("smoothness"))
      at_fitting_opts_set_smoothness(fitting_opts, parse_real(optarg));

    else if (ARGUMENT_IS("svg-separate-paths"))
      at_output_opts_set_svg_separate_paths(output_opts, TRUE);

    else if (ARGUMENT_IS("tangent-surround"))
      at_fitting_opts_set_tangent_surround(fitting_opts, atou(optarg));

    else if (ARGUMENT_IS("version"))
      printf(_("AutoTrace version %s.\n"), at_version(FALSE));

    else if (ARGUMENT_IS("watershed"))
      at_fitting_opts_set_watershed(fitting_opts, TRUE);

    else if (ARGUMENT_IS("watershed-detail"))
      at_fitting_opts_set_watershed_detail(fitting_opts, atou(optarg));

    else if (ARGUMENT_IS("watershed-min-area"))
      at_fitting_opts_set_watershed_min_area(fitting_opts, atou(optarg));

    else if (ARGUMENT_IS("width-weight-factor"))
      at_fitting_opts_set_width_weight_factor(fitting_opts, parse_real(optarg));

    /* Else it was just a flag; getopt has already done the assignment.  */
  }
  /* Just wanted to know the version number?  */
  if (printed_version && optind == argc)
    exit(0);

  /* Exactly one (non-empty) argument left?  */
  if (optind + 1 == argc && *argv[optind] != 0)
    return (argv[optind]);
  else {
    fprintf(stderr, "Usage: %s [options] <image_file_name>\n", argv[0]);
    fprintf(stderr, "(%s.)\n",
            optind == argc ? "Missing <image_name>" : "Too many <image_file_name>s");
    fputs("For more information, use ''-help''.\n", stderr);
    exit(1);
  }
  return NULL; /* stop warnings */
}

/* Print a NULL-terminated list of suffix/description pairs, with the
   suffixes right-aligned to the longest one so that the descriptions line
   up.  */
static void print_format_list(FILE *file, const char **list)
{
  const char **pair;
  int width = 0;

  for (pair = list; *pair; pair += 2) {
    int len = (int)strlen(pair[0]);
    if (len > width)
      width = len;
  }
  for (pair = list; *pair; pair += 2)
    fprintf(file, "%*s %s\n", width, pair[0], pair[1]);
}

static void input_list_formats(FILE *file)
{
  const char **list = at_input_list_new();

  print_format_list(file, list);
  at_input_list_free(list);
}

static void output_list_formats(FILE *file)
{
  const char **list = at_output_list_new();

  print_format_list(file, list);
  at_output_list_free(list);
}

static void dot_printer(gfloat percentage, gpointer client_data)
{
  int *current = (int *)client_data;
  float unit = (float)1.0 / (float)(dot_printer_max_column);
  int maximum = (int)(percentage / unit);

  while (*current < maximum) {
    fputc(dot_printer_char, stderr);
    (*current)++;
  }
}

static FILE *create_output_file(const char *name)
{
  int fd = g_open(name, O_WRONLY | O_CREAT | O_TRUNC | O_BINARY, 0644);
  FILE *file;

  if (fd < 0)
    return NULL;
  file = fdopen(fd, "wb");
  if (file == NULL)
    g_close(fd, NULL);
  return file;
}

static void dump(at_bitmap *bitmap, FILE *fp)
{
  gsize size = (gsize)at_bitmap_get_width(bitmap) * at_bitmap_get_height(bitmap) *
               at_bitmap_get_planes(bitmap);

  fwrite(at_bitmap_get_bits(bitmap), 1, size, fp);
}

/* Print the message of a failed read, trace or write, and stop with exit
   status 1, as a fatal message used to (issue #345).  */
static void exit_on_error(GError *error)
{
  /* After -report-progress's dots, start a line of its own.  */
  if (report_progress)
    fputs("\n", stderr);
  fprintf(stderr, "%s\n", error ? error->message : _("Unknown error"));
  exit(1);
}

/* The library's warnings.  A fatal message no longer comes here: the
   functions above return it as a GError.  */
static void exception_handler(const gchar *msg, at_msg_type type, gpointer data)
{
  if (type == AT_MSG_FATAL) {
    fprintf(stderr, "%s\n", msg);
    exit(1);
  } else if (type == AT_MSG_WARNING)
    fprintf(stderr, "%s\n", msg);
  else
    exception_handler(_("Wrong type of msg"), AT_MSG_FATAL, NULL);
}
