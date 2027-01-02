// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

#include <TargetConditionals.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

// The size that ANGLE gives the next drawable (calcExpectedDrawableSize in
// SurfaceMtl.mm). The layer's drawableSize changes later than its bounds.
extern "C" void mkxp_getNextDrawableSize(void *layer, int *w, int *h, float *scale) {
    CAMetalLayer *metalLayer = (__bridge CAMetalLayer *)layer;
    const CGSize size = metalLayer.bounds.size;
    const CGFloat contentsScale = metalLayer.contentsScale;
    *w = (int)(size.width * contentsScale);
    *h = (int)(size.height * contentsScale);
    *scale = (float)contentsScale;
}

// ANGLE's GL_MAX_TEXTURE_SIZE can exceed the actual Metal device limit
// (e.g. ANGLE reports 16384 on simulator where Metal only supports 8192).
// Query the real limit by checking Metal GPU family support.
extern "C" int mkxp_getMetalMaxTextureSize(void) {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) return 4096;

#if TARGET_OS_SIMULATOR
    // Simulator Metal devices have stricter limits than the host GPU.
    // The GPU family checks report the host Mac's capabilities, not
    // the simulated device's. Hardcode the known simulator limit.
    return 8192;
#else
    // Real devices: use GPU family to determine the documented limit.
    // Apple3+ (A9 and later): 16384
    // Apple2 (A8): 8192
    // Apple1 (A7): 4096
    if ([device supportsFamily:MTLGPUFamilyApple3])
        return 16384;
    if ([device supportsFamily:MTLGPUFamilyApple2])
        return 8192;
    return 4096;
#endif
}
