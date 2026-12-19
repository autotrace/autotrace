/*
 * SPDX-FileCopyrightText: © 2026 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* cdt.h: constrained Delaunay triangulation of a polygon with holes.
   Input vertices are integer coordinates (pixel-derived); the geometric
   predicates are therefore exact.  Used to build the chordal axis for a
   centerline trace (issue #350). */

#ifndef CDT_H
#define CDT_H

#include <glib.h>

typedef struct {
  gint64 x, y;
} cdt_pt;

typedef struct _cdt_mesh cdt_mesh;

/* Build a triangulation of the points PTS[0..npts-1] that is Delaunay away
   from the NSEGS constraint edges SEG_A[k]--SEG_B[k] (index pairs into PTS),
   with every constraint edge present.  The constraint edges must form one or
   more simple, non-crossing, non-touching closed loops (a polygon outline and
   its holes); triangles are then flagged inside/outside the domain by an
   even-odd flood from the exterior.  Returns NULL on degenerate or non-simple
   input: fewer than three points, a duplicate point, an edge that crosses
   another edge, or loops that cross or touch at a vertex (detected as a vertex
   carrying other than two constraint edges). */
cdt_mesh *cdt_build(const cdt_pt *pts, int npts, const int *seg_a, const int *seg_b, int nsegs);

void cdt_free(cdt_mesh *m);

/* Number of triangles (including outside-domain ones; test with cdt_inside). */
int cdt_ntris(const cdt_mesh *m);

/* The three vertex indices of triangle T (CCW), into the original PTS. */
void cdt_tri_verts(const cdt_mesh *m, int t, int v[3]);

/* Whether triangle T lies inside the domain (between the outline and holes). */
gboolean cdt_inside(const cdt_mesh *m, int t);

/* Whether edge I of triangle T (the edge opposite vertex I) is a constraint
   edge.  Edge I connects vertices v[(I+1)%3] and v[(I+2)%3]. */
gboolean cdt_edge_constrained(const cdt_mesh *m, int t, int i);

/* Triangle across edge I of T, or -1 if none. */
int cdt_tri_neighbor(const cdt_mesh *m, int t, int i);

/* Whether triangle T is a live slot (not replaced during construction).
   Iterate triangles as: for t in [0, cdt_ntris) if cdt_tri_live(m, t). */
gboolean cdt_tri_live(const cdt_mesh *m, int t);

/* Coordinates of vertex VIDX (as given to cdt_build; indices past the input
   count are the internal super-triangle corners). */
cdt_pt cdt_point(const cdt_mesh *m, int vidx);

/* Exact orientation: >0 if A,B,C are counter-clockwise, <0 clockwise, 0
   collinear.  Exposed for tests. */
int cdt_orient2d(cdt_pt a, cdt_pt b, cdt_pt c);

/* Exact in-circle: >0 if D is inside the circumcircle of the CCW triangle
   A,B,C, <0 outside, 0 cocircular.  Exposed for tests. */
int cdt_incircle(cdt_pt a, cdt_pt b, cdt_pt c, cdt_pt d);

#endif /* not CDT_H */
