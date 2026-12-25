/*
 * SPDX-FileCopyrightText: © 2026 Peter Lemenkov
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/* watershed.c: hierarchical-watershed colour-region segmentation.  See
   watershed.h for the references and the contract.

   The pass has two halves, as in the "Playing with Kruskal" method:

     build   -- a minimum-spanning-tree Kruskal pass over the 4-connected
                pixel graph builds a binary partition tree; each merge gets a
                volume-extinction "persistence" (saliency);
     cut     -- a single detail level chooses a persistence threshold; every
                merge at or below it is kept, so the tree is cut into the
                target number of regions, each painted its mean colour.

   All of it is integer arithmetic on flat arrays (no heap, no graph library):
   edges are counting-sorted into 256 weight buckets, and the hierarchy is a
   flat parent/altitude representation in which a node's index is always above
   its children's, so leaves-to-root and root-to-leaves passes are plain
   ascending or descending loops.  Overflow care: a region's area fits guint32
   (at most the pixel count), but a volume is an area times an altitude
   difference summed up the tree, so volumes are guint64.  */

#include "config.h"

#include "watershed.h"
#include "input.h"
#include "logreport.h"
#include <glib.h>
#include <math.h>
#include <string.h>

/* A pixel graph with N = W*H leaf nodes has at most 2N-1 tree nodes and
   N-1 tree edges.  Node ids are guint32 and must not overflow, so refuse a
   pixel count whose doubled node count would not fit; such an image (over a
   gigapixel) is far larger than anything that fits in memory anyway, and its
   plain RGB buffer alone could not have been read in.  */
#define WATERSHED_MAX_PIXELS (1u << 30)

/* ---- union-find over flat guint32 parents, with path halving ---- */

static guint32 uf_find(guint32 *parent, guint32 x)
{
  while (parent[x] != x) {
    parent[x] = parent[parent[x]];
    x = parent[x];
  }
  return x;
}

/* The L-infinity colour difference of two pixels (0..255), the edge weight.
   SPP is 1 (grey) or 3 (RGB).  */
static inline guint8 edge_weight(const guchar *px, gsize a, gsize b, unsigned spp)
{
  const guchar *pa = px + a * spp, *pb = px + b * spp;
  unsigned i, d, m = 0;
  for (i = 0; i < spp; i++) {
    d = (unsigned)(pa[i] > pb[i] ? pa[i] - pb[i] : pb[i] - pa[i]);
    if (d > m)
      m = d;
  }
  return (guint8)m;
}

/* Mean of channel C (0..2) over region R's non-background pixels.  When the
   region has no non-background pixel it is all background, so its mean is the
   background colour itself (0 when none was given).  */
static inline double region_mean(const guint64 *rsum, const guint32 *rcnt, const at_color *bg,
                                 guint32 r, unsigned c)
{
  if (rcnt[r] > 0)
    return (double)rsum[(gsize)r * 3 + c] / rcnt[r];
  if (bg)
    return c == 0 ? bg->r : (c == 1 ? bg->g : bg->b);
  return 0.0;
}

void watershed_segment(at_bitmap *bitmap, unsigned detail, unsigned min_area,
                       const at_color *bg_color, cancel_hook *cancel, at_exception_type *exp)
{
  unsigned spp = AT_BITMAP_PLANES(bitmap);
  unsigned w = AT_BITMAP_WIDTH(bitmap), h = AT_BITMAP_HEIGHT(bitmap);
  gsize n = (gsize)w * h;
  guchar *px = AT_BITMAP_BITS(bitmap);

  guint32 *euv_u = NULL, *euv_v = NULL, *sorted = NULL;
  guint8 *ew = NULL;
  guint32 *node_parent = NULL, *child0 = NULL, *child1 = NULL;
  guint8 *alt = NULL;
  guint32 *mst_u = NULL, *mst_v = NULL, *comp_node = NULL, *nuf = NULL, *area = NULL;
  guint64 *volume = NULL, *corrected = NULL, *pers = NULL;
  guint32 *order = NULL;
  guint32 *puf = NULL, *label = NULL;
  guint32 *rarea = NULL, *rcnt = NULL, *ruf = NULL;
  guint64 *rsum = NULL;
  gsize m_all, m, i, p;
  unsigned check_rows;

  if (spp != 1 && spp != 3) {
    LOG("watershed: %u-plane images are not supported", spp);
    at_exception_fatal(exp, "watershed: wrong plane images are passed");
    return;
  }
  if (n < 2)
    return; /* nothing to segment */
  if (n > WATERSHED_MAX_PIXELS) {
    LOG("watershed: image too large (%lu pixels)", (unsigned long)n);
    return; /* leave the bitmap unchanged */
  }

  check_rows = rows_per_cancel_check(w);

  /* ---- 1. build the edge list (4-connectivity: right + down) ---- */
  m_all = (gsize)(w - 1) * h + (gsize)w * (h - 1);
  euv_u = g_new(guint32, m_all);
  euv_v = g_new(guint32, m_all);
  ew = g_new(guint8, m_all);
  {
    gsize e = 0;
    unsigned row, col;
    for (row = 0; row < h; row++) {
      if (row % check_rows == 0 && cancel_requested(cancel))
        goto done;
      for (col = 0; col < w; col++) {
        gsize q = (gsize)row * w + col;
        if (col + 1 < w) {
          euv_u[e] = (guint32)q;
          euv_v[e] = (guint32)(q + 1);
          ew[e] = edge_weight(px, q, q + 1, spp);
          e++;
        }
        if (row + 1 < h) {
          euv_u[e] = (guint32)q;
          euv_v[e] = (guint32)(q + w);
          ew[e] = edge_weight(px, q, q + w, spp);
          e++;
        }
      }
    }
    m_all = e; /* equals the formula; kept explicit */
  }

  /* ---- 2. stable counting sort of edges by weight (256 buckets) ---- */
  sorted = g_new(guint32, m_all);
  {
    gsize counts[256] = {0}, start[256], acc = 0;
    int b;
    for (i = 0; i < m_all; i++) {
      if ((i & 0xfffff) == 0 && cancel_requested(cancel))
        goto done;
      counts[ew[i]]++;
    }
    for (b = 0; b < 256; b++) {
      start[b] = acc;
      acc += counts[b];
    }
    for (i = 0; i < m_all; i++) {
      if ((i & 0xfffff) == 0 && cancel_requested(cancel))
        goto done;
      sorted[start[ew[i]]++] = (guint32)i; /* stable: ascending i within a bucket */
    }
  }

  /* ---- 3. Kruskal -> binary partition tree by altitude ---- */
  /* Leaves 0..n-1 are pixels; internal nodes n..2n-2 are created in ascending
     altitude order.  parent[2n-1], alt[2n-1], child{0,1}[n-1], mst edge k ->
     node n+k joining pixels (mst_u[k], mst_v[k]).  */
  node_parent = g_new(guint32, 2 * n - 1);
  alt = g_new0(guint8, 2 * n - 1);
  child0 = g_new(guint32, n - 1);
  child1 = g_new(guint32, n - 1);
  mst_u = g_new(guint32, n - 1);
  mst_v = g_new(guint32, n - 1);
  comp_node = g_new(guint32, n);
  nuf = g_new(guint32, n);
  for (i = 0; i < 2 * n - 1; i++) {
    if ((i & 0xfffff) == 0 && cancel_requested(cancel))
      goto done;
    node_parent[i] = (guint32)i; /* root points to itself */
  }
  for (p = 0; p < n; p++) {
    if ((p & 0xfffff) == 0 && cancel_requested(cancel))
      goto done;
    nuf[p] = (guint32)p;
    comp_node[p] = (guint32)p; /* each pixel's component is its leaf node */
  }
  m = 0; /* number of MST edges accepted so far */
  for (i = 0; i < m_all; i++) {
    guint32 eid = sorted[i];
    guint32 ru, rv, node, cu, cv;
    /* Poll before the early-continue: most late edges are redundant
       (ru == rv), so a poll after the continue would not bound the interval
       between checks -- a large noisy image can skip over a million edges
       between two polls.  */
    if ((i & 0xffff) == 0 && cancel_requested(cancel))
      goto done;
    ru = uf_find(nuf, euv_u[eid]);
    rv = uf_find(nuf, euv_v[eid]);
    if (ru == rv)
      continue;
    node = (guint32)(n + m); /* new internal node */
    cu = comp_node[ru];
    cv = comp_node[rv];
    node_parent[cu] = node;
    node_parent[cv] = node;
    child0[m] = cu;
    child1[m] = cv;
    alt[node] = ew[eid];
    mst_u[m] = euv_u[eid];
    mst_v[m] = euv_v[eid];
    /* union the pixel components; the surviving root represents NODE */
    nuf[rv] = ru;
    comp_node[ru] = node;
    m++;
  }
  /* A 4-connected grid is one component, so m == n-1 and the root is 2n-2. */
  g_free(euv_u);
  euv_u = NULL;
  g_free(euv_v);
  euv_v = NULL;
  g_free(ew);
  ew = NULL;
  g_free(sorted);
  sorted = NULL;
  g_free(nuf);
  nuf = NULL;
  g_free(comp_node);
  comp_node = NULL;

  /* ---- 4. area and volume, leaves -> root ---- */
  area = g_new0(guint32, 2 * n - 1);
  volume = g_new0(guint64, 2 * n - 1);
  for (p = 0; p < n; p++)
    area[p] = 1;
  {
    gsize root = 2 * n - 2;
    for (i = 0; i < root; i++) { /* every node but the root has a parent > i */
      guint32 par = node_parent[i];
      if ((i & 0xfffff) == 0 && cancel_requested(cancel))
        goto done;
      area[par] += area[i];
      volume[i] += (guint64)area[i] * (guint8)(alt[par] - alt[i]);
      volume[par] += volume[i];
    }
  }

  /* ---- 5. plateau correction + per-edge persistence ---- */
  /* Nodes whose altitude equals their parent's sit on an equal-weight plateau;
     their raw volume is not a basin measure, so replace it with the larger of
     their children's corrected volumes.  Persistence of merge k is then the
     smaller of its two children's corrected volumes (the level at which the
     smaller basin ceases to exist on its own).  */
  corrected = g_new0(guint64, 2 * n - 1);
  pers = g_new(guint64, n - 1);
  {
    gsize root = 2 * n - 2;
    /* A leaf's corrected volume is its own extinction volume (area 1 times the
       altitude at which it merges), not zero: a high-contrast single pixel
       then has a positive persistence and a fine cut can keep it, instead of
       its first merge always scoring zero and being taken at every level.  */
    for (i = 0; i < n; i++)
      corrected[i] = volume[i];
    for (i = n; i <= root; i++) {
      guint32 c0 = child0[i - n], c1 = child1[i - n];
      guint64 v = volume[i];
      if ((i & 0xfffff) == 0 && cancel_requested(cancel))
        goto done;
      if (i != root && alt[i] == alt[node_parent[i]]) {
        guint64 a = corrected[c0], b = corrected[c1];
        v = a > b ? a : b;
      }
      corrected[i] = v;
      /* edge k = i-n joins c0, c1 */
      pers[i - n] = corrected[c0] < corrected[c1] ? corrected[c0] : corrected[c1];
    }
  }
  g_free(volume);
  volume = NULL;
  g_free(corrected);
  corrected = NULL;
  g_free(area);
  area = NULL;
  g_free(alt);
  alt = NULL;
  g_free(node_parent);
  node_parent = NULL;
  g_free(child0);
  child0 = NULL;
  g_free(child1);
  child1 = NULL;

  /* ---- 6. order edges ascending by (persistence, index) ---- */
  order = g_new(guint32, m);
  for (i = 0; i < m; i++)
    order[i] = (guint32)i;
  /* Sort the edge indices ascending by 64-bit persistence (ties keep their
     index order), with a stable LSD radix sort over the eight key bytes.  A
     plain qsort would be one uninterruptible call; this polls the cancel hook
     between passes, so a request arriving here is answered promptly, and it is
     O(m) and deterministic.  */
  {
    guint32 *tmp = g_new(guint32, m);
    guint32 *src = order, *dst = tmp, *sw;
    int shift;
    for (shift = 0; shift < 64; shift += 8) {
      gsize counts[256] = {0}, acc = 0;
      int b;
      if (cancel_requested(cancel)) {
        g_free(tmp);
        goto done;
      }
      for (i = 0; i < m; i++)
        counts[(pers[src[i]] >> shift) & 0xff]++;
      for (b = 0; b < 256; b++) {
        gsize c = counts[b];
        counts[b] = acc;
        acc += c;
      }
      for (i = 0; i < m; i++) {
        guint32 e = src[i];
        dst[counts[(pers[e] >> shift) & 0xff]++] = e;
      }
      sw = src;
      src = dst;
      dst = sw;
    }
    if (src != order) /* eight passes is even, so src is order; guard anyway */
      memcpy(order, src, m * sizeof(*order));
    g_free(tmp);
  }

  /* ---- 7. cut: keep the lowest-persistence merges, by rank ---- */
  {
    /* Map the detail level to a target region count, then union the
       lowest-persistence merges by RANK, not by a persistence value.
       Thresholding on a value would union every merge tied at the minimum
       persistence, so the finest cut could never separate a checkerboard or a
       two-pixel image; by rank, a target of N keeps every region (no merge)
       and a target of 1 unions all.  The target is clamped in floating point
       before the integer cast, so a large detail cannot overflow it.  */
    double t = pow(2.0, (double)detail / 25.5);
    gsize target, merges, j;
    if (!(t >= 1.0)) /* also catches NaN */
      t = 1.0;
    if (t > (double)n)
      t = (double)n;
    target = (gsize)(t + 0.5);
    if (target < 1)
      target = 1;
    if (target > n)
      target = n;
    merges = n - target; /* union this many lowest-persistence edges (0..m) */

    puf = g_new(guint32, n);
    for (p = 0; p < n; p++)
      puf[p] = (guint32)p;
    for (j = 0; j < merges; j++) {
      guint32 e = order[j];
      guint32 ra, rb;
      if ((j & 0xffff) == 0 && cancel_requested(cancel))
        goto done;
      ra = uf_find(puf, mst_u[e]);
      rb = uf_find(puf, mst_v[e]);
      if (ra != rb)
        puf[rb] = ra;
    }
  }
  g_free(order);
  order = NULL;
  g_free(pers);
  pers = NULL;
  g_free(mst_u);
  mst_u = NULL;
  g_free(mst_v);
  mst_v = NULL;

  /* ---- 8. compact region ids (raster order of first appearance) ---- */
  label = g_new(guint32, n);
  {
    guint32 *remap = g_new(guint32, n);
    guint32 k = 0;
    for (p = 0; p < n; p++)
      remap[p] = G_MAXUINT32;
    for (p = 0; p < n; p++) {
      guint32 r;
      if ((p & 0xfffff) == 0 && cancel_requested(cancel)) {
        g_free(remap);
        goto done;
      }
      r = uf_find(puf, (guint32)p);
      if (remap[r] == G_MAXUINT32)
        remap[r] = k++;
      label[p] = remap[r];
    }
    g_free(remap);
    g_free(puf);
    puf = NULL;

    /* Per-region totals.  rarea is the full pixel count (the size the
       min-area test uses); the colour mean is taken over the NON-background
       pixels only (rsum over rcnt), exactly as quantize()'s histogram leaves
       the ignored colour out, so a region spanning foreground and an ignored
       canvas is coloured by its foreground and cannot be erased by it.  */
    rarea = g_new0(guint32, k);
    rcnt = g_new0(guint32, k);
    rsum = g_new0(guint64, (gsize)k * 3);
    for (p = 0; p < n; p++) {
      guint32 r = label[p];
      const guchar *s = px + p * spp;
      gboolean is_bg;
      if ((p & 0xfffff) == 0 && cancel_requested(cancel))
        goto done;
      is_bg = bg_color && s[0] == bg_color->r &&
              (spp == 1 || (s[1] == bg_color->g && s[2] == bg_color->b));
      rarea[r]++;
      if (!is_bg) {
        rcnt[r]++;
        rsum[(gsize)r * 3 + 0] += s[0];
        if (spp == 3) {
          rsum[(gsize)r * 3 + 1] += s[1];
          rsum[(gsize)r * 3 + 2] += s[2];
        }
      }
    }

    /* ---- 9. absorb regions below MIN_AREA into the nearest neighbour ---- */
    ruf = g_new(guint32, k);
    for (i = 0; i < k; i++)
      ruf[i] = (guint32)i;
    if (min_area > 1) {
      /* Sweep the grid; for each undersized root find its colour-closest
         neighbour root, then merge.  Repeat until a sweep merges nothing.  */
      gboolean progressed = TRUE;
      while (progressed) {
        guint32 *best = g_new(guint32, k);
        double *bestd = g_new(double, k);
        guint32 row, col;
        progressed = FALSE;
        for (i = 0; i < k; i++) {
          best[i] = G_MAXUINT32;
          bestd[i] = HUGE_VAL;
        }
        for (row = 0; row < h; row++) {
          if (row % check_rows == 0 && cancel_requested(cancel)) {
            g_free(best);
            g_free(bestd);
            goto done;
          }
          for (col = 0; col < w; col++) {
            gsize q = (gsize)row * w + col;
            guint32 rq = uf_find(ruf, label[q]);
            unsigned d2;
            for (d2 = 0; d2 < 2; d2++) {
              gsize nb;
              guint32 rn;
              double dist;
              unsigned c;
              if (d2 == 0) {
                if (col + 1 >= w)
                  continue;
                nb = q + 1;
              } else {
                if (row + 1 >= h)
                  continue;
                nb = q + w;
              }
              rn = uf_find(ruf, label[nb]);
              if (rn == rq)
                continue;
              /* L1 distance between the two region mean colours.  The counts
                 must be divided out, not cross-multiplied in, or a candidate
                 neighbour's size would bias the choice away from the
                 colour-closest one.  */
              dist = 0.0;
              for (c = 0; c < (spp == 3 ? 3u : 1u); c++)
                dist += fabs(region_mean(rsum, rcnt, bg_color, rq, c) -
                             region_mean(rsum, rcnt, bg_color, rn, c));
              if (rarea[rq] < min_area && dist < bestd[rq]) {
                bestd[rq] = dist;
                best[rq] = rn;
              }
              if (rarea[rn] < min_area && dist < bestd[rn]) {
                bestd[rn] = dist;
                best[rn] = rq;
              }
            }
          }
        }
        for (i = 0; i < k; i++) {
          guint32 r = uf_find(ruf, (guint32)i);
          guint32 into;
          if (r != i || rarea[r] >= min_area || best[i] == G_MAXUINT32)
            continue;
          into = uf_find(ruf, best[i]);
          if (into == r)
            continue;
          /* Absorb a speck only into an equal-or-larger neighbour, never a
             larger region into a smaller one.  When every region is below the
             threshold (e.g. a tiny foreground dot beside a slightly larger
             background), this makes the smallest be the one removed, instead
             of the order of region ids deciding which absorbs which.  */
          if (rarea[into] < rarea[r])
            continue;
          rarea[into] += rarea[r];
          /* If the destination is an all-background region, the absorbed speck
             is being removed into the ignored canvas: don't hand the
             background the speck's foreground colour, or the paint pass would
             recreate the speck it was meant to remove.  Keep the destination
             background (its mean stays the background colour, so the speck's
             pixels drop out).  Otherwise carry the colour across as usual.  */
          if (rcnt[into] > 0) {
            rcnt[into] += rcnt[r];
            rsum[(gsize)into * 3 + 0] += rsum[(gsize)r * 3 + 0];
            rsum[(gsize)into * 3 + 1] += rsum[(gsize)r * 3 + 1];
            rsum[(gsize)into * 3 + 2] += rsum[(gsize)r * 3 + 2];
          }
          rarea[r] = 0;
          rcnt[r] = 0;
          ruf[r] = into;
          progressed = TRUE;
        }
        g_free(best);
        g_free(bestd);
      }
    }

    /* ---- 10. paint every pixel its (possibly merged) region's mean ---- */
    /* Last chance to cancel before any pixel is written: a request that
       arrived during the read-only compaction, statistics or min-area scans is
       answered here, leaving the bitmap untouched.  The paint itself is the one
       pass that writes, and runs to completion once begun.  */
    if (cancel_requested(cancel))
      goto done;
    for (p = 0; p < n; p++) {
      guint32 r = uf_find(ruf, label[p]);
      guchar *d = px + p * spp;
      guint8 mr, mg, mb;
      mr = (guint8)(region_mean(rsum, rcnt, bg_color, r, 0) + 0.5);
      mg = (guint8)(region_mean(rsum, rcnt, bg_color, r, 1) + 0.5);
      mb = (guint8)(region_mean(rsum, rcnt, bg_color, r, 2) + 0.5);
      if (spp == 3) {
        guint8 o0 = d[0], o1 = d[1], o2 = d[2];
        if (bg_color) {
          long dm = (long)(o0 - mr) * (o0 - mr) + (long)(o1 - mg) * (o1 - mg) +
                    (long)(o2 - mb) * (o2 - mb);
          long db = (long)(o0 - bg_color->r) * (o0 - bg_color->r) +
                    (long)(o1 - bg_color->g) * (o1 - bg_color->g) +
                    (long)(o2 - bg_color->b) * (o2 - bg_color->b);
          if (db <= dm) {
            d[0] = bg_color->r;
            d[1] = bg_color->g;
            d[2] = bg_color->b;
            continue;
          }
        }
        d[0] = mr;
        d[1] = mg;
        d[2] = mb;
      } else {
        guint8 o0 = d[0];
        if (bg_color) {
          long dm = (long)(o0 - mr) * (o0 - mr);
          long db = (long)(o0 - bg_color->r) * (o0 - bg_color->r);
          if (db <= dm) {
            d[0] = bg_color->r;
            continue;
          }
        }
        d[0] = mr;
      }
    }
  }

done:
  g_free(euv_u);
  g_free(euv_v);
  g_free(ew);
  g_free(sorted);
  g_free(node_parent);
  g_free(alt);
  g_free(child0);
  g_free(child1);
  g_free(mst_u);
  g_free(mst_v);
  g_free(comp_node);
  g_free(nuf);
  g_free(area);
  g_free(volume);
  g_free(corrected);
  g_free(pers);
  g_free(order);
  g_free(puf);
  g_free(label);
  g_free(rarea);
  g_free(rcnt);
  g_free(ruf);
  g_free(rsum);
}
