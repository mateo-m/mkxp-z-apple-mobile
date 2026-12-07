// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

/*
** bitmap-pages.h
**
** Pure C++ page layout math for GPU-paged bitmaps. Splits a bitmap
** larger than the GPU texture limit into a grid of textures whose
** dimensions never exceed the limit. Has no GL or SDL dependencies so
** host tests can verify every edge case directly.
*/

#ifndef BITMAP_PAGES_H
#define BITMAP_PAGES_H

#include <algorithm>
#include <cmath>

struct BitmapPageRect
{
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;

    bool operator==(const BitmapPageRect &o) const
    {
        return x == o.x && y == o.y && w == o.w && h == o.h;
    }
};

struct BitmapPageSlice
{
    int pageIndex = 0;
    int col = 0;
    int row = 0;
    /* Full bounds of this page in bitmap coordinates. */
    BitmapPageRect pageBounds;
    /* Intersection of the queried rect with this page, in bitmap coordinates. */
    BitmapPageRect globalRect;
    /* Same intersection in page-local coordinates ([0, pageBounds.w) x [0, pageBounds.h)). */
    BitmapPageRect localRect;
};

struct BitmapPageGrid
{
    int totalW = 0;
    int totalH = 0;
    int pageMax = 0;
    int cols = 0;
    int rows = 0;

    static BitmapPageGrid build(int width, int height, int maxPageDim)
    {
        BitmapPageGrid g;
        if (width <= 0 || height <= 0)
            return g;
        g.totalW = width;
        g.totalH = height;
        g.pageMax = std::max(1, maxPageDim);
        g.cols = (width + g.pageMax - 1) / g.pageMax;
        g.rows = (height + g.pageMax - 1) / g.pageMax;
        return g;
    }

    bool isPaged() const
    {
        return cols > 1 || rows > 1;
    }

    int pageCount() const
    {
        return cols * rows;
    }

    int indexOf(int col, int row) const
    {
        return row * cols + col;
    }

    BitmapPageRect pageBounds(int col, int row) const
    {
        int x = col * pageMax;
        int y = row * pageMax;
        int w = std::min(pageMax, totalW - x);
        int h = std::min(pageMax, totalH - y);
        return { x, y, w, h };
    }

    BitmapPageRect pageBounds(int index) const
    {
        if (cols <= 0 || index < 0 || index >= pageCount())
            return {};
        return pageBounds(index % cols, index / cols);
    }

    int pageIndexAt(int x, int y) const
    {
        if (x < 0 || y < 0 || x >= totalW || y >= totalH || pageMax <= 0)
            return -1;
        return indexOf(x / pageMax, y / pageMax);
    }

    /* Fast path: true when [x, y, w, h) is non-empty, within bitmap bounds,
     * and fits inside a single page. */
    bool singlePage(int x, int y, int w, int h, BitmapPageSlice &out) const
    {
        if (w <= 0 || h <= 0 || pageMax <= 0)
            return false;
        if (x < 0 || y < 0 || x + w > totalW || y + h > totalH)
            return false;

        int c0 = x / pageMax;
        int r0 = y / pageMax;
        int c1 = (x + w - 1) / pageMax;
        int r1 = (y + h - 1) / pageMax;
        if (c0 != c1 || r0 != r1)
            return false;

        out.col = c0;
        out.row = r0;
        out.pageIndex = indexOf(c0, r0);
        out.pageBounds = pageBounds(c0, r0);
        out.globalRect = { x, y, w, h };
        out.localRect = { x - out.pageBounds.x, y - out.pageBounds.y, w, h };
        return true;
    }

    /* Visit every page that [x, y, w, h) intersects, clamped to bitmap bounds. */
    template <typename Fn>
    void forEachSlice(int x, int y, int w, int h, Fn &&fn) const
    {
        if (w <= 0 || h <= 0 || totalW <= 0 || totalH <= 0 || pageMax <= 0)
            return;

        int x0 = std::max(0, x);
        int y0 = std::max(0, y);
        int x1 = std::min(totalW, x + w);
        int y1 = std::min(totalH, y + h);
        if (x0 >= x1 || y0 >= y1)
            return;

        int c0 = x0 / pageMax;
        int r0 = y0 / pageMax;
        int c1 = (x1 - 1) / pageMax;
        int r1 = (y1 - 1) / pageMax;

        for (int r = r0; r <= r1; ++r)
        {
            for (int c = c0; c <= c1; ++c)
            {
                BitmapPageRect pb = pageBounds(c, r);
                int gx0 = std::max(x0, pb.x);
                int gy0 = std::max(y0, pb.y);
                int gx1 = std::min(x1, pb.x + pb.w);
                int gy1 = std::min(y1, pb.y + pb.h);

                BitmapPageSlice slice;
                slice.pageIndex = indexOf(c, r);
                slice.col = c;
                slice.row = r;
                slice.pageBounds = pb;
                slice.globalRect = { gx0, gy0, gx1 - gx0, gy1 - gy0 };
                slice.localRect = { gx0 - pb.x, gy0 - pb.y, gx1 - gx0, gy1 - gy0 };
                fn(slice);
            }
        }
    }
};

struct BushPageParams
{
    float slope;
    float intercept;
};

/* Transform normalized full-bitmap bush line parameters
 *   bushY ? (yNorm < slope * xNorm + intercept)
 *         : (xNorm < slope * yNorm + intercept)
 * into normalized page-local coordinates (u, v) in [0, 1]. */
inline BushPageParams transformBushForPage(bool bushY, float slope, float intercept,
                                           int totalW, int totalH,
                                           const BitmapPageRect &page)
{
    if (totalW <= 0 || totalH <= 0 || page.w <= 0 || page.h <= 0)
        return { slope, intercept };

    if (bushY)
    {
        float pageSlope = slope * ((float)page.w / (float)totalW)
                                * ((float)totalH / (float)page.h);
        float pageIntercept = (intercept * (float)totalH
                               + slope * (float)page.x * ((float)totalH / (float)totalW)
                               - (float)page.y) / (float)page.h;
        return { pageSlope, pageIntercept };
    }
    else
    {
        float pageSlope = slope * ((float)page.h / (float)totalH)
                                * ((float)totalW / (float)page.w);
        float pageIntercept = (intercept * (float)totalW
                               + slope * (float)page.y * ((float)totalW / (float)totalH)
                               - (float)page.x) / (float)page.w;
        return { pageSlope, pageIntercept };
    }
}

#endif // BITMAP_PAGES_H
