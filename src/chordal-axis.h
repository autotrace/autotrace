/*
 * SPDX-FileCopyrightText: © 2026 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* chordal-axis.h: the chordal axis (an approximate medial axis / centerline)
   of the domain of a constrained Delaunay triangulation.  The second step of
   the Chordal Axis Transform centerline for issue #350; see cdt.h for the
   first.  Not wired into the tracing pipeline yet. */

#ifndef CHORDAL_AXIS_H
#define CHORDAL_AXIS_H

#include <glib.h>

#include "cdt.h"

typedef struct {
  double x, y;
} ca_pt;

typedef struct _ca_axis ca_axis;

/* Build the chordal axis of the inside-domain triangles of M.  Each inside
   triangle is classified by how many of its edges are chords (interior edges
   shared with another inside triangle, i.e. not outline/hole boundary):

     1 chord  -- terminal: the tip of a branch;
     2 chords -- sleeve:   the middle of a branch;
     3 chords -- junction: a branch point.

   The axis connects the midpoints of the chords, meeting a branch's boundary
   tip at the triangle's apex vertex and meeting at a junction triangle's
   centroid.  The result is a set of polylines (branches): an open one runs
   between two tips/junctions, a closed one traces a loop (a ring-shaped
   domain).  Returns NULL if M is NULL or has no inside triangles.

   PRUNE_LEN removes the short spur branches a blunt (e.g. rectangular) stroke
   end leaves running out to each corner: a leaf branch (one ending at a tip)
   whose far end is a junction and whose length is below PRUNE_LEN is dropped,
   repeatedly, so the two corner spurs of a flat end go and the main axis runs
   to the end.  A long branch, and an isolated branch between two tips, are
   kept.  Pass 0 for no pruning.  A good value is the stroke's mean thickness. */
ca_axis *ca_build(const cdt_mesh *m, double prune_len);

void ca_free(ca_axis *a);

/* Number of polylines (branches). */
int ca_npaths(const ca_axis *a);

/* Number of points in polyline I. */
int ca_path_len(const ca_axis *a, int i);

/* Point J of polyline I. */
ca_pt ca_path_point(const ca_axis *a, int i, int j);

/* Whether polyline I is closed (its last point coincides with its first). */
gboolean ca_path_closed(const ca_axis *a, int i);

#endif /* not CHORDAL_AXIS_H */
