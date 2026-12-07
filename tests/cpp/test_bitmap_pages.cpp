// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

#include "harness.h"
#include "display/bitmap-pages.h"

#include <cmath>
#include <vector>

TEST(bitmap_pages_fits_in_one_page)
{
    BitmapPageGrid g = BitmapPageGrid::build(256, 2048, 2048);
    CHECK(!g.isPaged());
    CHECK_EQ(1, g.pageCount());
    CHECK_EQ(1, g.cols);
    CHECK_EQ(1, g.rows);
    CHECK(g.pageBounds(0) == (BitmapPageRect{0, 0, 256, 2048}));
}

TEST(bitmap_pages_tall_tileset_vertical_strip)
{
    BitmapPageGrid g = BitmapPageGrid::build(256, 35500, 8192);
    CHECK(g.isPaged());
    CHECK_EQ(1, g.cols);
    CHECK_EQ(5, g.rows);
    CHECK_EQ(5, g.pageCount());
    CHECK(g.pageBounds(0) == (BitmapPageRect{0, 0, 256, 8192}));
    CHECK(g.pageBounds(3) == (BitmapPageRect{0, 24576, 256, 8192}));
    CHECK(g.pageBounds(4) == (BitmapPageRect{0, 32768, 256, 2732}));
    CHECK_EQ(0, g.pageIndexAt(0, 0));
    CHECK_EQ(0, g.pageIndexAt(255, 8191));
    CHECK_EQ(1, g.pageIndexAt(0, 8192));
    CHECK_EQ(4, g.pageIndexAt(128, 35499));
    CHECK_EQ(-1, g.pageIndexAt(0, 35500));
    CHECK_EQ(-1, g.pageIndexAt(-1, 0));
}

TEST(bitmap_pages_two_dimensional_grid)
{
    BitmapPageGrid g = BitmapPageGrid::build(5000, 4500, 2048);
    CHECK(g.isPaged());
    CHECK_EQ(3, g.cols);
    CHECK_EQ(3, g.rows);
    CHECK_EQ(9, g.pageCount());
    CHECK(g.pageBounds(2, 2) == (BitmapPageRect{4096, 4096, 904, 404}));
    CHECK_EQ(8, g.pageIndexAt(4999, 4499));
}

TEST(bitmap_pages_single_page_hit_and_seam_miss)
{
    BitmapPageGrid g = BitmapPageGrid::build(4096, 4096, 2048);
    BitmapPageSlice s;

    /* Tile strictly inside page (1, 1) */
    CHECK(g.singlePage(2048, 2048, 32, 32, s));
    CHECK_EQ(3, s.pageIndex);
    CHECK(s.localRect == (BitmapPageRect{0, 0, 32, 32}));
    CHECK(s.globalRect == (BitmapPageRect{2048, 2048, 32, 32}));

    /* Rect touching end of page (0, 0) without crossing */
    CHECK(g.singlePage(2016, 2016, 32, 32, s));
    CHECK_EQ(0, s.pageIndex);
    CHECK(s.localRect == (BitmapPageRect{2016, 2016, 32, 32}));

    /* Rect crossing horizontal and vertical seam */
    CHECK(!g.singlePage(2040, 2040, 16, 16, s));
    CHECK(!g.singlePage(2040, 10, 16, 16, s));
    CHECK(!g.singlePage(10, 2040, 16, 16, s));

    /* Empty or out-of-bounds */
    CHECK(!g.singlePage(0, 0, 0, 16, s));
    CHECK(!g.singlePage(-1, 0, 16, 16, s));
    CHECK(!g.singlePage(4090, 0, 16, 16, s));
}

TEST(bitmap_pages_for_each_slice_four_way_seam_and_clamping)
{
    BitmapPageGrid g = BitmapPageGrid::build(4096, 4096, 2048);
    std::vector<BitmapPageSlice> slices;
    g.forEachSlice(2040, 2044, 20, 10, [&](const BitmapPageSlice &s) {
        slices.push_back(s);
    });

    CHECK_EQ(4u, slices.size());
    CHECK_EQ(0, slices[0].pageIndex);
    CHECK(slices[0].globalRect == (BitmapPageRect{2040, 2044, 8, 4}));
    CHECK(slices[0].localRect == (BitmapPageRect{2040, 2044, 8, 4}));

    CHECK_EQ(1, slices[1].pageIndex);
    CHECK(slices[1].globalRect == (BitmapPageRect{2048, 2044, 12, 4}));
    CHECK(slices[1].localRect == (BitmapPageRect{0, 2044, 12, 4}));

    CHECK_EQ(2, slices[2].pageIndex);
    CHECK(slices[2].globalRect == (BitmapPageRect{2040, 2048, 8, 6}));
    CHECK(slices[2].localRect == (BitmapPageRect{2040, 0, 8, 6}));

    CHECK_EQ(3, slices[3].pageIndex);
    CHECK(slices[3].globalRect == (BitmapPageRect{2048, 2048, 12, 6}));
    CHECK(slices[3].localRect == (BitmapPageRect{0, 0, 12, 6}));

    /* Clamping outside bounds */
    slices.clear();
    g.forEachSlice(-10, -5, 20, 15, [&](const BitmapPageSlice &s) {
        slices.push_back(s);
    });
    CHECK_EQ(1u, slices.size());
    CHECK(slices[0].globalRect == (BitmapPageRect{0, 0, 10, 10}));

    /* Completely outside bounds */
    slices.clear();
    g.forEachSlice(4096, 0, 32, 32, [&](const BitmapPageSlice &s) {
        slices.push_back(s);
    });
    CHECK_EQ(0u, slices.size());
}

TEST(bitmap_pages_bush_transform_matches_full_bitmap_line)
{
    const int totalW = 5000;
    const int totalH = 4500;
    BitmapPageGrid g = BitmapPageGrid::build(totalW, totalH, 2048);

    /* Test both bushY=true (near 0/180 deg) and bushY=false (near 90/270 deg)
     * across an arbitrary page with non-square remainder dimensions. */
    const BitmapPageRect page = g.pageBounds(2, 2);

    /* bushY = true: y/H < S * (x/W) + I */
    const float slopeY = 0.42f;
    const float interceptY = 0.71f;
    BushPageParams py = transformBushForPage(true, slopeY, interceptY, totalW, totalH, page);

    for (int lx = 0; lx < page.w; lx += 137)
    {
        for (int ly = 0; ly < page.h; ly += 89)
        {
            float gx = (float)(page.x + lx) + 0.5f;
            float gy = (float)(page.y + ly) + 0.5f;
            float globalDiff = (gy / totalH) - (slopeY * (gx / totalW) + interceptY);

            float u = ((float)lx + 0.5f) / page.w;
            float v = ((float)ly + 0.5f) / page.h;
            float pageDiff = (v - (py.slope * u + py.intercept)) * ((float)page.h / totalH);

            CHECK(std::fabs(globalDiff - pageDiff) < 1e-5f);
        }
    }

    /* bushY = false: x/W < S * (y/H) + I */
    const float slopeX = -0.35f;
    const float interceptX = 1.15f;
    BushPageParams px = transformBushForPage(false, slopeX, interceptX, totalW, totalH, page);

    for (int lx = 0; lx < page.w; lx += 137)
    {
        for (int ly = 0; ly < page.h; ly += 89)
        {
            float gx = (float)(page.x + lx) + 0.5f;
            float gy = (float)(page.y + ly) + 0.5f;
            float globalDiff = (gx / totalW) - (slopeX * (gy / totalH) + interceptX);

            float u = ((float)lx + 0.5f) / page.w;
            float v = ((float)ly + 0.5f) / page.h;
            float pageDiff = (u - (px.slope * v + px.intercept)) * ((float)page.w / totalW);

            CHECK(std::fabs(globalDiff - pageDiff) < 1e-5f);
        }
    }
}
