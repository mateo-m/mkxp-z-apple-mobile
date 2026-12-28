/*
 ** bitmap.cpp
 **
 ** This file is part of mkxp.
 **
 ** Copyright (C) 2013 - 2021 Amaryllis Kulla <ancurio@mapleshrine.eu>
 **
 ** mkxp is free software: you can redistribute it and/or modify
 ** it under the terms of the GNU General Public License as published by
 ** the Free Software Foundation, either version 2 of the License, or
 ** (at your option) any later version.
 **
 ** mkxp is distributed in the hope that it will be useful,
 ** but WITHOUT ANY WARRANTY; without even the implied warranty of
 ** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 ** GNU General Public License for more details.
 **
 ** You should have received a copy of the GNU General Public License
 ** along with mkxp.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "bitmap.h"

#include <memory>
#include <SDL.h>
#include <SDL_image.h>
#include <SDL_ttf.h>
#include <SDL_rect.h>
#include <SDL_surface.h>

#include <pixman.h>

#include <EGL/egl.h>

#include "gl-util.h"
#include "gl-meta.h"
#include "quad.h"
#include "quadarray.h"
#include "transform.h"
#include "exception.h"

#include "sharedstate.h"
#include "glstate.h"
#include "texpool.h"
#include "shader.h"
#include "filesystem.h"
#include "font.h"
#include "eventthread.h"
#include "graphics.h"
#include "system.h"
#include "util/util.h"

#include "debugwriter.h"

#include "sigslot/signal.hpp"

#include <math.h>
#include <algorithm>
#include <functional>
#include <limits>

extern "C" {
#include "libnsgif/libnsgif.h"
}

#define GUARD_MEGA \
{ \
if (p->megaSurface) \
throw Exception(Exception::MKXPError, \
"Operation not supported for mega surfaces"); \
}

#define GUARD_ANIMATED \
{ \
if (p->animation.enabled) \
throw Exception(Exception::MKXPError, \
"Operation not supported for animated bitmaps"); \
}

#define GUARD_UNANIMATED \
{ \
if (!p->animation.enabled) \
throw Exception(Exception::MKXPError, \
"Operation not supported for static bitmaps"); \
}

#define OUTLINE_SIZE 1

static int effectivePageLimit()
{
    return std::max(1, std::min(glState.caps.maxTexSize, glState.caps.realMaxTexSize));
}

/* Normalize (= ensure width and
 * height are positive) */
static IntRect normalizedRect(const IntRect &rect)
{
    IntRect norm = rect;
    
    if (norm.w < 0)
    {
        norm.w = -norm.w;
        norm.x -= norm.w;
    }
    
    if (norm.h < 0)
    {
        norm.h = -norm.h;
        norm.y -= norm.h;
    }
    
    return norm;
}


// libnsgif loading callbacks, taken pretty much straight from their tests

static void *gif_bitmap_create(int width, int height)
{
    /* ensure a stupidly large bitmap is not created */
    return calloc(width * height, 4);
}


static void gif_bitmap_set_opaque(void *bitmap, bool opaque)
{
    (void) opaque;  /* unused */
    (void) bitmap;  /* unused */
    assert(bitmap);
}


static bool gif_bitmap_test_opaque(void *bitmap)
{
    (void) bitmap;  /* unused */
    assert(bitmap);
    return false;
}


static unsigned char *gif_bitmap_get_buffer(void *bitmap)
{
    assert(bitmap);
    return (unsigned char *)bitmap;
}


static void gif_bitmap_destroy(void *bitmap)
{
    assert(bitmap);
    free(bitmap);
}


static void gif_bitmap_modified(void *bitmap)
{
    (void) bitmap;  /* unused */
    assert(bitmap);
    return;
}

// --------------------

/* A second Ruby thread has no GL context, and GL calls do nothing on it */
static bool hasContext()
{
    return eglGetCurrentContext() != EGL_NO_CONTEXT;
}

struct BitmapPrivate
{
    Bitmap *self;
    
    struct {
        int width;
        int height;
        
        bool enabled;
        bool playing;
        bool needsReset;
        bool loop;
        std::vector<TEXFBO> frames;
        float fps;
        int lastFrame;
        double startTime, playTime;
        
        inline unsigned int currentFrameIRaw() {
            if (fps <= 0) return lastFrame;
            return floor(lastFrame + (playTime / (1 / fps)));
        }
        
        unsigned int currentFrameI() {
            if (!playing || needsReset) return lastFrame;
            int i = currentFrameIRaw();
            return (loop) ? fmod(i, frames.size()) : (i > (int)frames.size() - 1) ? (int)frames.size() - 1 : i;
        }
        
        inline TEXFBO &currentFrame() {
            int i = currentFrameI();
            return frames[i];
        }
        
        inline void play() {
            playing = true;
            needsReset = true;
        }
        
        inline void stop() {
            lastFrame = currentFrameI();
            playing = false;
        }
        
        inline void seek(int frame) {
            lastFrame = clamp(frame, 0, (int)frames.size());
        }
        
        void updateTimer() {
            if (needsReset) {
                lastFrame = currentFrameI();
                playTime = 0;
                startTime = shState->runTime();
                needsReset = false;
                return;
            }
            
            playTime = shState->runTime() - startTime;
            return;
        }
    } animation;
    
    sigslot::connection prepareCon;
    
    TEXFBO gl;

    /* GPU page grid used when width or height exceeds effectivePageLimit(). */
    BitmapPageGrid pageGrid;
    std::vector<TEXFBO> pages;
    
    Font *font;
    
    /* Transient CPU surface used only when forceMega is set (currently
     * drawText's temporary text bitmap). Oversized user bitmaps live on
     * the GPU in `pages` instead. */
    SDL_Surface *megaSurface;
    
    /* A cached version of the bitmap in client memory, for
     * getPixel calls. Is invalidated any time the bitmap
     * is modified */
    SDL_Surface *surface;
    SDL_PixelFormat *format;
    
    /* The 'tainted' area describes which parts of the
     * bitmap are not cleared, ie. don't have 0 opacity.
     * Uses 32-bit coordinates so tall paged bitmaps (> 32767 px)
     * never overflow int16_t. */
    pixman_region32_t tainted;

    /* A text draw onto drawn pixels costs two render passes. ANGLE on Metal
     * ends a command buffer after each 16 passes, and the thread then waits
     * for the GPU. */
    std::vector<IntRect> heldTextRects;
    IntRect heldTextBox;

    /* The part of `surface` that set_pixel changed and that the texture does
     * not have yet. ANGLE on Metal makes a new buffer for each upload, so one
     * upload per pixel makes a game that sets a whole picture wait seconds. */
    IntRect heldPixelBox;

    /* A copy of `surface` from before another thread could paint on it. If
     * there is one, the pixels of `heldPixelBox` come from here. */
    SDL_Surface *heldSurface;

    /* Nothing changed the bitmap since the last clear, so each pixel is 0 */
    bool blank;

    /* `surface` does not have the pixels of the texture: it was read from the
     * high-res copy, or it was read or painted on a thread without a GL
     * context. An upload of a box from it would change other pixels. */
    bool surfaceDiffers;

    // For high-resolution texture replacement.
    Bitmap *selfHires;
    Bitmap *selfLores;
    bool assumingRubyGC;
    
    BitmapPrivate(Bitmap *self)
    : self(self),
    megaSurface(0),
    selfHires(0),
    selfLores(0),
    surface(0),
    heldSurface(0),
    blank(false),
    surfaceDiffers(false),
    assumingRubyGC(false)
    {
        format = SDL_AllocFormat(SDL_PIXELFORMAT_ABGR8888);
        
        animation.width = 0;
        animation.height = 0;
        animation.enabled = false;
        animation.playing = false;
        animation.loop = true;
        animation.playTime = 0;
        animation.startTime = 0;
        animation.fps = 0;
        animation.lastFrame = 0;
        
        /* The slots of the other groups read bitmap textures */
        prepareCon = shState->prepareDraw.connect(&BitmapPrivate::prepare, this, -1);
        
        font = &shState->defaultFont();
        pixman_region32_init(&tainted);
    }
    
    ~BitmapPrivate()
    {
        prepareCon.disconnect();
        SDL_FreeFormat(format);
        pixman_region32_fini(&tainted);
    }

    bool isPaged() const
    {
        return !pages.empty();
    }

    int totalWidth() const
    {
        if (megaSurface)
            return megaSurface->w;
        if (isPaged())
            return pageGrid.totalW;
        if (animation.enabled)
            return animation.width;
        return gl.width;
    }

    int totalHeight() const
    {
        if (megaSurface)
            return megaSurface->h;
        if (isPaged())
            return pageGrid.totalH;
        if (animation.enabled)
            return animation.height;
        return gl.height;
    }

    void allocPages(int w, int h)
    {
        pageGrid = BitmapPageGrid::build(w, h, effectivePageLimit());
        pages.reserve(pageGrid.pageCount());
        try {
            for (int i = 0; i < pageGrid.pageCount(); ++i)
            {
                BitmapPageRect b = pageGrid.pageBounds(i);
                pages.push_back(shState->texPool().request(b.w, b.h));
            }
        } catch (...) {
            releasePages();
            throw;
        }
    }

    void releasePages()
    {
        for (TEXFBO &pg : pages)
            shState->texPool().release(pg);
        pages.clear();
        pageGrid = BitmapPageGrid();
    }

    void uploadSurfaceToPages(SDL_Surface *surf)
    {
        for (int i = 0; i < pageGrid.pageCount(); ++i)
        {
            BitmapPageRect b = pageGrid.pageBounds(i);
            TEX::bind(pages[i].tex);
            if (pageGrid.cols == 1 && surf->pitch == b.w * 4)
            {
                const uint8_t *src = (const uint8_t *)surf->pixels + (size_t)b.y * surf->pitch;
                TEX::uploadImage(b.w, b.h, src, GL_RGBA);
            }
            else if (::gl.unpack_subimage && surf->pitch == surf->w * 4)
            {
                ::gl.PixelStorei(GL_UNPACK_ROW_LENGTH, surf->w);
                ::gl.PixelStorei(GL_UNPACK_SKIP_PIXELS, b.x);
                ::gl.PixelStorei(GL_UNPACK_SKIP_ROWS, b.y);
                TEX::uploadSubImage(0, 0, b.w, b.h, surf->pixels, GL_RGBA);
                GLMeta::subRectImageEnd();
            }
            else
            {
                std::vector<uint8_t> tmp((size_t)b.w * b.h * 4);
                for (int r = 0; r < b.h; ++r)
                {
                    const uint8_t *srcRow = (const uint8_t *)surf->pixels
                        + (size_t)(b.y + r) * surf->pitch + (size_t)b.x * 4;
                    memcpy(tmp.data() + (size_t)r * b.w * 4, srcRow, (size_t)b.w * 4);
                }
                TEX::uploadImage(b.w, b.h, tmp.data(), GL_RGBA);
            }
        }
    }

    void readPagesToBuffer(uint8_t *dst, int dstPitch) const
    {
        for (int i = 0; i < pageGrid.pageCount(); ++i)
        {
            BitmapPageRect b = pageGrid.pageBounds(i);
            FBO::bind(pages[i].fbo);
            glState.viewport.pushSet(IntRect(0, 0, b.w, b.h));
            if (pageGrid.cols == 1 && dstPitch == b.w * 4)
            {
                ::gl.ReadPixels(0, 0, b.w, b.h, GL_RGBA, GL_UNSIGNED_BYTE,
                                dst + (size_t)b.y * dstPitch);
            }
            else
            {
                std::vector<uint8_t> tmp((size_t)b.w * b.h * 4);
                ::gl.ReadPixels(0, 0, b.w, b.h, GL_RGBA, GL_UNSIGNED_BYTE, tmp.data());
                for (int r = 0; r < b.h; ++r)
                {
                    memcpy(dst + (size_t)(b.y + r) * dstPitch + (size_t)b.x * 4,
                           tmp.data() + (size_t)r * b.w * 4,
                           (size_t)b.w * 4);
                }
            }
            glState.viewport.pop();
        }
    }

    void readPixels(void *output)
    {
        if (isPaged())
        {
            readPagesToBuffer((uint8_t *)output, self->width() * 4);
            return;
        }

        FBO::bind(getGLTypes().fbo);
        ::gl.ReadPixels(0, 0, self->width(), self->height(), GL_RGBA, GL_UNSIGNED_BYTE, output);
    }

    TEXFBO &getGLTypes() {
        return (animation.enabled) ? animation.currentFrame() : gl;
    }
    
    void prepare()
    {
        uploadHeldPixels();

        if (!animation.enabled || !animation.playing) return;
        
        animation.updateTimer();
    }
    
    void allocSurface()
    {
        surface = SDL_CreateRGBSurface(0, totalWidth(), totalHeight(), format->BitsPerPixel,
                                       format->Rmask, format->Gmask,
                                       format->Bmask, format->Amask);
        SDL_SetSurfaceBlendMode(surface, SDL_BLENDMODE_NONE);
        surfaceDiffers = false;
    }
    
    void clearTaintedArea()
    {
        pixman_region32_fini(&tainted);
        pixman_region32_init(&tainted);
    }
    
    void addTaintedArea(const IntRect &rect)
    {
        IntRect norm = normalizedRect(rect);
        pixman_region32_union_rect
        (&tainted, &tainted, norm.x, norm.y, norm.w, norm.h);
    }
    
    void substractTaintedArea(const IntRect &rect)
    {
        if (!touchesTaintedArea(rect))
            return;
        
        IntRect norm = normalizedRect(rect);
        pixman_region32_t m_reg;
        pixman_region32_init_rect(&m_reg, norm.x, norm.y, norm.w, norm.h);
        
        pixman_region32_subtract(&tainted, &tainted, &m_reg);
        
        pixman_region32_fini(&m_reg);
    }
    
    bool touchesTaintedArea(const IntRect &rect)
    {
        IntRect norm = normalizedRect(rect);
        pixman_box32_t box;
        box.x1 = norm.x;
        box.y1 = norm.y;
        box.x2 = norm.x + norm.w;
        box.y2 = norm.y + norm.h;
        
        pixman_region_overlap_t result =
        pixman_region32_contains_rectangle(&tainted, &box);
        
        return result != PIXMAN_REGION_OUT;
    }
    
    void bindTexture(ShaderBase &shader, bool substituteLoresSize = true)
    {
        if (selfHires) {
            selfHires->bindTex(shader, substituteLoresSize);
            return;
        }

        if (isPaged()) {
            bindPageTex(0, shader);
            return;
        }

        if (animation.enabled) {
            if (selfLores) {
                Debug() << "BUG: High-res BitmapPrivate bindTexture for animations not implemented";
            }

            TEXFBO cframe = animation.currentFrame();
            TEX::bind(cframe.tex);
            shader.setTexSize(Vec2i(cframe.width, cframe.height));
            return;
        }
        TEX::bind(gl.tex);
        if (selfLores && substituteLoresSize) {
            shader.setTexSize(Vec2i(selfLores->width(), selfLores->height()));
        }
        else {
            shader.setTexSize(Vec2i(gl.width, gl.height));
        }
    }

    void bindPageTex(int pageIndex, ShaderBase &shader) const
    {
        const TEXFBO &pg = pages[pageIndex];
        TEX::bind(pg.tex);
        shader.setTexSize(Vec2i(pg.width, pg.height));
    }
    
    void bindFBO()
    {
        FBO::bind((animation.enabled) ? animation.currentFrame().fbo : gl.fbo);
    }
    
    void pushSetViewport(ShaderBase &shader) const
    {
        glState.viewport.pushSet(IntRect(0, 0, gl.width, gl.height));
        shader.applyViewportProj();
    }
    
    void popViewport() const
    {
        glState.viewport.pop();
    }
    
    void blitQuad(Quad &quad)
    {
        glState.blend.pushSet(false);
        quad.draw();
        glState.blend.pop();
    }
    
    void fillRect(const IntRect &rect,
                  const Vec4 &color)
    {
        IntRect norm = normalizedRect(rect);
        if (isPaged())
        {
            glState.scissorTest.pushSet(true);
            glState.scissorBox.push();
            glState.clearColor.pushSet(color);
            pageGrid.forEachSlice(norm.x, norm.y, norm.w, norm.h, [&](const BitmapPageSlice &s) {
                FBO::bind(pages[s.pageIndex].fbo);
                glState.scissorBox.set(IntRect(s.localRect.x, s.localRect.y,
                                               s.localRect.w, s.localRect.h));
                FBO::clear();
            });
            glState.clearColor.pop();
            glState.scissorBox.pop();
            glState.scissorTest.pop();
            return;
        }

        bindFBO();
        
        glState.scissorTest.pushSet(true);
        glState.scissorBox.pushSet(norm);
        glState.clearColor.pushSet(color);
        
        FBO::clear();
        
        glState.clearColor.pop();
        glState.scissorBox.pop();
        glState.scissorTest.pop();
    }
    
    static void ensureFormat(SDL_Surface *&surf, Uint32 format)
    {
        if (surf->format->format == format)
            return;
        
        SDL_Surface *surfConv = SDL_ConvertSurfaceFormat(surf, format, 0);
        SDL_FreeSurface(surf);
        surf = surfConv;
    }
    
    void onModified(bool freeSurface = true)
    {
        if (surface && freeSurface && (heldPixelBox.w == 0 || heldSurface))
        {
            SDL_FreeSurface(surface);
            surface = 0;
        }
        
        blank = false;
        self->modified();
    }

    bool holdText(const SDL_Surface *text, IntRect textRect, IntRect destRect);
    void drawOwnHeldText();
    void dropHeldText();

    bool holdPixel(int x, int y);
    void uploadSurfaceRect(SDL_Surface *source, const IntRect &rect);
    void uploadHeldPixels();
    void dropHeldPixels();
    void keepHeldPixels();

    void drawOwnHeld()
    {
        drawOwnHeldText();
        uploadHeldPixels();

        /* GLMeta::blitSource can read the texture of the high-res copy.
         * Without a context, the draw would only drop the held text. */
        if (selfHires && !selfHires->isDisposed() && hasContext())
        {
            selfHires->p->drawOwnHeldText();
            selfHires->p->uploadHeldPixels();
        }
    }
};

static BitmapPrivate *heldTextOwner = 0;

/* The held texts of the owner, blended together. A row has the width of the
 * owner. Each pixel is zero while no bitmap holds text. */
static std::vector<uint32_t> heldTextPixels;

/* The most pixels of a bitmap that gets a CPU copy for its held changes */
static const size_t heldMaxPixels = 2048 * 2048;

/* A draw of the held texts copies and uploads the box around them. On an
 * iPhone 13 Pro, a box of 300 000 pixels takes less time than one more draw,
 * and a box of 1 000 000 pixels takes more. */
static const int heldTextMaxBoxPixels = 640 * 480;

static IntRect boxAround(const IntRect &a, const IntRect &b)
{
    int left = std::min(a.x, b.x);
    int top = std::min(a.y, b.y);
    int right = std::max(a.x + a.w, b.x + b.w);
    int bottom = std::max(a.y + a.h, b.y + b.h);
    return IntRect(left, top, right - left, bottom - top);
}

struct BitmapOpenHandler : FileSystem::OpenHandler
{
    // Non-GIF
    SDL_Surface *surface;
    
    // GIF
    std::string error;
    gif_animation *gif;
    unsigned char *gif_data;
    size_t gif_data_size;
    
    
    BitmapOpenHandler()
    : surface(0), gif(0), gif_data(0), gif_data_size(0)
    {}

    ~BitmapOpenHandler()
    {
        closeGif();
    }

    void closeGif()
    {
        if (gif) {
            gif_finalise(gif);
            delete gif;
        }
        delete[] gif_data;
        /* Null both so a later tryRead call on the next
         * candidate file does not see stale pointers. */
        gif = 0;
        gif_data = 0;
    }
    
    bool tryRead(SDL_RWops &ops, const char *ext)
    {
        if (IMG_isGIF(&ops)) {
            // Use libnsgif to initialise the gif data
            gif = new gif_animation;
            
            gif_bitmap_callback_vt gif_bitmap_callbacks = {
                gif_bitmap_create,
                gif_bitmap_destroy,
                gif_bitmap_get_buffer,
                gif_bitmap_set_opaque,
                gif_bitmap_test_opaque,
                gif_bitmap_modified
            };
            
            gif_create(gif, &gif_bitmap_callbacks);
            
            gif_data_size = ops.size(&ops);
            
            gif_data = new unsigned char[gif_data_size];
            ops.seek(&ops, 0, RW_SEEK_SET);
            ops.read(&ops, gif_data, gif_data_size, 1);
            /* The whole file is in gif_data now. Close the ops here,
             * because no later branch reads from it again. The non-GIF
             * branch closes through IMG_LoadTyped_RW (freesrc=1). */
            SDL_RWclose(&ops);

            int status;
            do {
                status = gif_initialise(gif, gif_data_size, gif_data);
                if (status != GIF_OK && status != GIF_WORKING) {
                    closeGif();
                    error = "Failed to initialize GIF (Error " + std::to_string(status) + ")";
                    return false;
                }
            } while (status != GIF_OK);
            
            // Decode the first frame
            status = gif_decode_frame(gif, 0);
            if (status != GIF_OK && status != GIF_WORKING) {
                error = "Failed to decode first GIF frame. (Error " + std::to_string(status) + ")";
                closeGif();
                return false;
            }

            if (gif->frame_count == 1) {
                const int w = gif->width;
                const int h = gif->height;
                SDL_Surface *frame = SDL_CreateRGBSurfaceWithFormatFrom(
                    gif->frame_image, w, h, 32, w * 4, SDL_PIXELFORMAT_ABGR8888);
                surface = SDL_DuplicateSurface(frame);
                SDL_FreeSurface(frame);
                closeGif();
            }
        } else {
            surface = IMG_LoadTyped_RW(&ops, 1, ext);
        }
        return (surface || gif);
    }
};

Bitmap::Bitmap(const char *filename)
{
    std::string hiresPrefix = "Hires/";
    std::string filenameStd = filename;
    Bitmap *hiresBitmap = nullptr;
    // TODO: once C++20 is required, switch to filenameStd.starts_with(hiresPrefix)
    if (shState->config().enableHires && filenameStd.compare(0, hiresPrefix.size(), hiresPrefix) != 0) {
        // Look for a high-res version of the file.
        std::string hiresFilename = hiresPrefix + filenameStd;
        try {
            hiresBitmap = new Bitmap(hiresFilename.c_str());
        }
        catch (const Exception &e)
        {
            Debug() << "No high-res Bitmap found at" << hiresFilename;
            hiresBitmap = nullptr;
        }
    }

    BitmapOpenHandler handler;
    try {
        shState->fileSystem().openRead(handler, filename);
        
        if (!handler.error.empty()) {
            // Not loaded with SDL, but I want it to be caught with the same exception type
            throw Exception(Exception::SDLError, "Error loading image '%s': %s", filename, handler.error.c_str());
        }
        else if (!handler.gif && !handler.surface) {
            throw Exception(Exception::SDLError, "Error loading image '%s': %s",
                            filename, SDL_GetError());
        }
    } catch (const Exception &e) {
        if (hiresBitmap)
            delete hiresBitmap;
        throw e;
    }
    
    if (handler.gif) {
        const int gifMax = effectivePageLimit();
        if (handler.gif->width > (uint32_t)gifMax || handler.gif->height > (uint32_t)gifMax)
        {
            if (hiresBitmap)
                delete hiresBitmap;
            throw Exception(Exception::MKXPError, "Animation too large (%ix%i, max %ix%i)",
                            handler.gif->width, handler.gif->height, gifMax, gifMax);
        }
        
        p = new BitmapPrivate(this);
        
        p->selfHires = hiresBitmap;
        
        p->animation.enabled = true;
        p->animation.width = handler.gif->width;
        p->animation.height = handler.gif->height;
        
        // Guess framerate based on the first frame's delay
        p->animation.fps = 1 / ((float)handler.gif->frames[handler.gif->decoded_frame].frame_delay / 100);
        if (p->animation.fps < 0) p->animation.fps = shState->graphics().getFrameRate();
        
        // Loop gif (Either it's looping or it's not, at the moment)
        p->animation.loop = handler.gif->loop_count >= 0;
        
        int fcount = handler.gif->frame_count;
        int fcount_partial = handler.gif->frame_count_partial;
        if (fcount > fcount_partial) {
            Debug() << "Non-fatal error reading" << filename << ": Only decoded" << fcount_partial << "out of" << fcount << "frames";
        }
        for (int i = 0; i < fcount_partial; i++) {
            if (i > 0) {
                int status = gif_decode_frame(handler.gif, i);
                if (status != GIF_OK && status != GIF_WORKING) {
                    releaseResources();
                    
                    throw Exception(Exception::MKXPError, "Failed to decode GIF frame %i out of %i (Status %i)",
                                    i + 1, fcount_partial, status);
                }
            }
            
            TEXFBO texfbo;
            try {
                texfbo = shState->texPool().request(p->animation.width, p->animation.height);
            }
            catch (const Exception &e)
            {
                releaseResources();
                
                throw e;
            }
            
            TEX::bind(texfbo.tex);
            TEX::uploadImage(p->animation.width, p->animation.height, handler.gif->frame_image, GL_RGBA);
            p->animation.frames.push_back(texfbo);
        }
        if (p->selfHires != nullptr)
            p->selfHires->setLores(this);
        p->addTaintedArea(rect());
        return;
    }

    SDL_Surface *imgSurf = handler.surface;

    initFromSurface(imgSurf, hiresBitmap, false);
}

Bitmap::Bitmap(int width, int height, bool isHires)
{
    if (width <= 0 || height <= 0)
        throw Exception(Exception::RGSSError, "failed to create bitmap");

    const int pageLimit = effectivePageLimit();
    if (width > pageLimit || height > pageLimit)
    {
        p = new BitmapPrivate(this);
        try {
            p->allocPages(width, height);
        } catch (...) {
            delete p;
            throw;
        }
        clear();
        return;
    }

    Bitmap *hiresBitmap = nullptr;

    if (shState->config().enableHires && !isHires) {
        // Create a high-res version as well.
        double scalingFactor = shState->config().textureScalingFactor;
        int hiresWidth = (int)lround(scalingFactor * width);
        int hiresHeight = (int)lround(scalingFactor * height);
        hiresBitmap = new Bitmap(hiresWidth, hiresHeight, true);
    }

    TEXFBO tex;
    try {
        tex = shState->texPool().request(width, height);
    } catch (const Exception &e) {
        if (hiresBitmap)
            delete hiresBitmap;
        throw e;
    }
    
    p = new BitmapPrivate(this);
    p->gl = tex;
    p->selfHires = hiresBitmap;
    if (p->selfHires != nullptr) {
        p->selfHires->setLores(this);
        if (!p->selfHires->isPaged())
            p->gl.selfHires = &p->selfHires->getGLTypes();
    }
    
    clear();
}

Bitmap::Bitmap(void *pixeldata, int width, int height)
{
    if (width <= 0 || height <= 0)
        throw Exception(Exception::RGSSError, "failed to create bitmap");

    p = new BitmapPrivate(this);
    SDL_Surface *surface = SDL_CreateRGBSurface(0, width, height, p->format->BitsPerPixel,
                                                p->format->Rmask,
                                                p->format->Gmask,
                                                p->format->Bmask,
                                                p->format->Amask);
    
    if (!surface) {
        delete p;
        throw Exception(Exception::SDLError, "Error creating Bitmap: %s",
                        SDL_GetError());
    }
    
    memcpy(surface->pixels, pixeldata, (size_t)width * height * (p->format->BitsPerPixel / 8));

    const int pageLimit = effectivePageLimit();
    if (surface->w > pageLimit || surface->h > pageLimit)
    {
        try {
            p->allocPages(surface->w, surface->h);
        } catch (...) {
            SDL_FreeSurface(surface);
            delete p;
            throw;
        }
        p->uploadSurfaceToPages(surface);
        SDL_FreeSurface(surface);
    }
    else
    {
        TEXFBO tex;
        
        try
        {
            tex = shState->texPool().request(surface->w, surface->h);
        }
        catch (const Exception &e)
        {
            SDL_FreeSurface(surface);
            delete p;
            throw e;
        }
        
        p->gl = tex;
        
        TEX::bind(p->gl.tex);
        TEX::uploadImage(p->gl.width, p->gl.height, surface->pixels, GL_RGBA);
        
        SDL_FreeSurface(surface);
    }
    
    p->addTaintedArea(rect());
}

// frame is -2 for "any and all", -1 for "current", anything else for a specific frame
Bitmap::Bitmap(const Bitmap &other, int frame)
{
    other.guardDisposed();
    other.p->drawOwnHeld();
    other.ensureNonMega();
    if (frame > -2) other.ensureAnimated();
    
    std::unique_ptr<Bitmap> hiresCopy;
    if (other.hasHires()) {
        if (frame > -2)
            Debug() << "BUG: High-res Bitmap from animation not implemented";
        else
            hiresCopy.reset(new Bitmap(*other.p->selfHires));
    }

    p = new BitmapPrivate(this);

    // TODO: Clean me up
    if (other.isPaged()) {
        try {
            p->allocPages(other.width(), other.height());
        } catch (...) {
            delete p;
            throw;
        }
        for (int i = 0; i < p->pageGrid.pageCount(); ++i)
        {
            BitmapPageRect b = p->pageGrid.pageBounds(i);
            IntRect r(0, 0, b.w, b.h);
            GLMeta::blitBegin(p->pages[i], false, SameScale);
            GLMeta::blitSource(other.p->pages[i], SameScale);
            GLMeta::blitRectangle(r, r);
            GLMeta::blitEnd();
        }
    }
    else if (!other.isAnimated() || frame >= -1) {
        try {
            p->gl = shState->texPool().request(other.width(), other.height());
        } catch (const Exception &e) {
            delete p;
            throw e;
        }
        
        GLMeta::blitBegin(p->gl, false, SameScale);
        // Blit just the current frame of the other animated bitmap
        if (!other.isAnimated() || frame == -1) {
            GLMeta::blitSource(other.getGLTypes(), SameScale);
        }
        else {
            auto &frames = other.getFrames();
            GLMeta::blitSource(frames[clamp(frame, 0, (int)frames.size() - 1)], SameScale);
        }
        GLMeta::blitRectangle(rect(), rect());
        GLMeta::blitEnd();
    }
    else {
        p->animation.enabled = true;
        p->animation.fps = other.getAnimationFPS();
        p->animation.width = other.width();
        p->animation.height = other.height();
        p->animation.lastFrame = 0;
        p->animation.playTime = 0;
        p->animation.startTime = 0;
        p->animation.loop = other.getLooping();
        
        for (TEXFBO &sourceframe : other.getFrames()) {
            TEXFBO newframe;
            try {
                newframe = shState->texPool().request(p->animation.width, p->animation.height);
            } catch(const Exception &e) {
                releaseResources();
                throw e;
            }
            
            GLMeta::blitBegin(newframe, false, SameScale);
            GLMeta::blitSource(sourceframe, SameScale);
            GLMeta::blitRectangle(rect(), rect());
            GLMeta::blitEnd();
            
            p->animation.frames.push_back(newframe);
        }
    }

    if (hiresCopy) {
        p->selfHires = hiresCopy.release();
        p->selfHires->setLores(this);
        if (!p->selfHires->isPaged())
            p->gl.selfHires = &p->selfHires->getGLTypes();
    }
    
    p->addTaintedArea(rect());
}

Bitmap::Bitmap(TEXFBO &other)
{
    Bitmap *hiresBitmap = nullptr;

    if (other.selfHires != nullptr) {
        // Create a high-res version as well.
        hiresBitmap = new Bitmap(*other.selfHires);
    }

    TEXFBO tex;
    try {
        tex = shState->texPool().request(other.width, other.height);
    } catch (const Exception &e) {
        if (hiresBitmap)
            delete hiresBitmap;
        throw e;
    }

    p = new BitmapPrivate(this);
    p->gl = tex;
    p->selfHires = hiresBitmap;

    if (p->selfHires != nullptr) {
        p->selfHires->setLores(this);
        if (!p->selfHires->isPaged())
            p->gl.selfHires = &p->selfHires->getGLTypes();
    }

    // Skip blitting to lores texture, since only the hires one will be displayed.
    if (p->selfHires == nullptr) {
        GLMeta::blitBegin(p->gl, false, SameScale);
        GLMeta::blitSource(other, SameScale);
        GLMeta::blitRectangle(rect(), rect());
        GLMeta::blitEnd();
    }

    p->addTaintedArea(rect());
}

Bitmap::Bitmap(SDL_Surface *imgSurf, SDL_Surface *imgSurfHires, bool forceMega)
{
    Bitmap *hiresBitmap = nullptr;

    if (imgSurfHires != nullptr) {
        // Create a high-res version as well.
        hiresBitmap = new Bitmap(imgSurfHires, nullptr);
    }

    initFromSurface(imgSurf, hiresBitmap, forceMega);
}

Bitmap::~Bitmap()
{
    dispose();

    loresDispCon.disconnect();
}

void Bitmap::initFromSurface(SDL_Surface *imgSurf, Bitmap *hiresBitmap, bool forceMega)
{
    BitmapPrivate::ensureFormat(imgSurf, SDL_PIXELFORMAT_ABGR8888);

    const int pageLimit = effectivePageLimit();
    if (forceMega)
    {
        /* Transient CPU surface (used only by drawText). */
        p = new BitmapPrivate(this);
        p->selfHires = hiresBitmap;
        p->megaSurface = imgSurf;
        SDL_SetSurfaceBlendMode(p->megaSurface, SDL_BLENDMODE_NONE);
    }
    else if (imgSurf->w > pageLimit || imgSurf->h > pageLimit)
    {
        /* Oversized image: split into GPU page textures and free CPU surface. */
        p = new BitmapPrivate(this);
        p->selfHires = hiresBitmap;
        try
        {
            p->allocPages(imgSurf->w, imgSurf->h);
        }
        catch (...)
        {
            if (hiresBitmap)
                delete hiresBitmap;
            SDL_FreeSurface(imgSurf);
            delete p;
            throw;
        }
        p->uploadSurfaceToPages(imgSurf);
        SDL_FreeSurface(imgSurf);
    }
    else
    {
        /* Regular surface */
        TEXFBO tex;
        
        try
        {
            tex = shState->texPool().request(imgSurf->w, imgSurf->h);
        }
        catch (const Exception &e)
        {
            if (hiresBitmap)
                delete hiresBitmap;
            SDL_FreeSurface(imgSurf);
            throw e;
        }
        
        p = new BitmapPrivate(this);
        p->selfHires = hiresBitmap;
        p->gl = tex;
        if (p->selfHires != nullptr && !p->selfHires->isPaged()) {
            p->gl.selfHires = &p->selfHires->getGLTypes();
        }
        
        TEX::bind(p->gl.tex);
        TEX::uploadImage(p->gl.width, p->gl.height, imgSurf->pixels, GL_RGBA);
        
        SDL_FreeSurface(imgSurf);
    }
    
    if (p->selfHires != nullptr)
        p->selfHires->setLores(this);

    p->addTaintedArea(rect());
}

int Bitmap::width() const
{
    guardDisposed();
    return p->totalWidth();
}

int Bitmap::height() const
{
    guardDisposed();
    return p->totalHeight();
}

bool Bitmap::hasHires() const{
    guardDisposed();

    return p->selfHires;
}

DEF_ATTR_RD_SIMPLE(Bitmap, Hires, Bitmap*, p->selfHires)

void Bitmap::setHires(Bitmap *hires) {
    guardDisposed();
    p->drawOwnHeld();

    Debug() << "BUG: High-res Bitmap setHires not fully implemented, expect bugs";
    if (p->selfHires && !p->selfHires->isDisposed())
        p->selfHires->setLores(nullptr);
    if (hires)
        hires->setLores(this);
    p->selfHires = hires;
    p->gl.selfHires = (hires && !hires->isPaged()) ? &hires->getGLTypes() : nullptr;
}

void Bitmap::setLores(Bitmap *lores) {
    guardDisposed();

    loresDispCon.disconnect();
    p->selfLores = lores;
    if (!lores)
        return;
    loresDispCon = lores->wasDisposed.connect(&Bitmap::loresDisposal, this);

    if (p->font && p->font != &shState->defaultFont())
        p->font->setHiresMult((float)width() / (float)lores->width());
}

bool Bitmap::isMega() const{
    guardDisposed();
    
    return p->megaSurface;
}

bool Bitmap::isAnimated() const {
    guardDisposed();
    
    return p->animation.enabled;
}

IntRect Bitmap::rect() const
{
    guardDisposed();
    
    return IntRect(0, 0, width(), height());
}

void Bitmap::blt(int x, int y,
                 const Bitmap &source, const IntRect &rect,
                 int opacity)
{
    if (source.isDisposed())
        return;
    
    stretchBlt(IntRect(x, y, abs(rect.w), abs(rect.h)),
               source, rect, opacity);
}

static bool shrinkRects(float &sourcePos, float &sourceLen, const int &sBitmapLen,
                         float &destPos, float &destLen, const int &dBitmapLen, bool normalize = false)
{
    float sStart = sourceLen > 0 ? sourcePos : sourceLen + sourcePos;
    float sEnd = sourceLen > 0 ? sourceLen + sourcePos : sourcePos;
    float sLength = sEnd - sStart;
    
    if (sStart >= 0 && sEnd < sBitmapLen)
        return false;
    
    if (sStart >= sBitmapLen || sEnd < 0)
        return true;
    
    float dStart = destLen > 0 ? destPos: destLen + destPos;
    float dEnd = destLen > 0 ? destLen + destPos : destPos;
    float dLength = dEnd - dStart;
    
    float delta = sEnd - sBitmapLen;
    float dDelta;
    if (delta > 0)
    {
        dDelta = (delta / sLength) * dLength;
        sLength -= delta;
        sEnd = sBitmapLen;
        dEnd -= dDelta;
        dLength -= dDelta;
    }
    if (sStart < 0)
    {
        dDelta = (sStart / sLength) * dLength;
        sLength += sStart;
        sStart = 0;
        dStart -= dDelta;
        dLength += dDelta;
    }
    
    if (!normalize)
    {
        sourcePos = sourceLen > 0 ? sStart : sEnd;
        sourceLen = sourceLen > 0 ? sLength : -sLength;
        destPos = destLen > 0  ? dStart : dEnd;
        destLen = destLen > 0 ? dLength : -dLength;
    }
    else
    {
        // Ensure the source rect has positive dimensions, for blitting from mega surfaces
        destPos = (destLen > 0 == sourceLen > 0) ? dStart : dEnd;
        destLen = (destLen > 0 == sourceLen > 0) ? dLength : -dLength;
        sourcePos = sStart;
        sourceLen = sLength;
    }
    
    return false;
}

static bool shrinkRects(int &sourcePos, int &sourceLen, const int &sBitmapLen,
                         int &destPos, int &destLen, const int &dBitmapLen)
{
    float fSourcePos = sourcePos;
    float fSourceLen = sourceLen;
    float fDestPos = destPos;
    float fDestLen = destLen;
    
    bool ret = shrinkRects(fSourcePos, fSourceLen, sBitmapLen, fDestPos, fDestLen, dBitmapLen, true);
    
    if (!ret)
        ret = shrinkRects(fDestPos, fDestLen, dBitmapLen, fSourcePos, fSourceLen, sBitmapLen);
    
    sourcePos = round(fSourcePos);
    sourceLen = round(fSourceLen);
    destPos = round(fDestPos);
    destLen = round(fDestLen);
    
    return ret || sourceLen == 0 || destLen == 0;
}

/* Must give the pixels of shader/bitmapBlit.frag at full opacity */
static inline void blendPixel(uint8_t *dest, const uint8_t *source)
{
    if (dest[3] == 0 || source[3] == 255)
    {
        memcpy(dest, source, 4);
        return;
    }
    
    if (source[3] == 0)
        return;
    
    float co1 = source[3] / 255.0f;
    float co2 = dest[3] / 255.0f * (1.0f - co1);
    float alpha = co1 + co2;
    
    for (int i = 0; i < 3; ++i)
        dest[i] = (co1 * source[i] + co2 * dest[i]) / alpha + 0.5f;
    
    dest[3] = alpha * 255.0f + 0.5f;
}

bool BitmapPrivate::holdText(const SDL_Surface *text, IntRect textRect, IntRect destRect)
{
    if (isPaged() || destRect.w <= 0 || destRect.h <= 0)
        return false;
    
    if (shrinkRects(textRect.x, textRect.w, text->w, destRect.x, destRect.w, gl.width) ||
        shrinkRects(textRect.y, textRect.h, text->h, destRect.y, destRect.h, gl.height))
        return true;
    
    /* Text on cleared pixels needs no blend, and it is apart from each held
     * text, because a held text counts as drawn pixels. Without
     * GL_EXT_unpack_subimage, an upload of the box sends the whole
     * heldTextPixels. */
    if (!::gl.unpack_subimage || (size_t) gl.width * gl.height > heldMaxPixels ||
        !touchesTaintedArea(destRect))
        return false;
    
    IntRect box = destRect;
    if (heldTextOwner == this)
        box = boxAround(heldTextBox, destRect);
    
    if (heldTextOwner != this || box.w * box.h > heldTextMaxBoxPixels)
    {
        Bitmap::drawHeldText();
        
        size_t pixels = (size_t) gl.width * gl.height;
        if (heldTextPixels.size() < pixels)
            heldTextPixels.resize(pixels);
        
        heldTextOwner = this;
        box = destRect;
    }
    
    for (int y = 0; y < destRect.h; ++y)
    {
        const uint8_t *source = (const uint8_t*) text->pixels + (textRect.y + y) * text->pitch + textRect.x * 4;
        uint8_t *dest = (uint8_t*) &heldTextPixels[(size_t) (destRect.y + y) * gl.width + destRect.x];
        
        for (int x = 0; x < destRect.w; ++x)
            blendPixel(dest + x * 4, source + x * 4);
    }
    
    heldTextBox = box;
    heldTextRects.push_back(destRect);
    addTaintedArea(destRect);
    onModified();
    return true;
}

void BitmapPrivate::drawOwnHeldText()
{
    if (heldTextOwner == this)
        Bitmap::drawHeldText();
}

void BitmapPrivate::dropHeldText()
{
    if (heldTextOwner == this)
        heldTextOwner = 0;
    
    for (int y = heldTextBox.y; y < heldTextBox.y + heldTextBox.h; ++y)
        memset(&heldTextPixels[(size_t) y * gl.width + heldTextBox.x], 0,
               heldTextBox.w * sizeof(uint32_t));
    
    heldTextBox = IntRect();
    heldTextRects.clear();
}

bool BitmapPrivate::holdPixel(int x, int y)
{
    if (!surface && blank && !isPaged() && (size_t) gl.width * gl.height <= heldMaxPixels)
        allocSurface();

    if (!surface || surfaceDiffers)
        return false;

    const IntRect pixel(x, y, 1, 1);

    heldPixelBox = heldPixelBox.w == 0 ? pixel : boxAround(heldPixelBox, pixel);
    return true;
}

void BitmapPrivate::uploadSurfaceRect(SDL_Surface *source, const IntRect &rect)
{
    if (isPaged())
    {
        pageGrid.forEachSlice(rect.x, rect.y, rect.w, rect.h, [&](const BitmapPageSlice &s) {
            TEX::bind(pages[s.pageIndex].tex);
            GLMeta::subRectImageUpload(source->w, s.globalRect.x, s.globalRect.y,
                                       s.localRect.x, s.localRect.y,
                                       s.localRect.w, s.localRect.h,
                                       source, GL_RGBA);
            GLMeta::subRectImageEnd();
        });
    }
    else
    {
        TEX::bind(gl.tex);

        /* Extract the sub-rect from the (row-aligned, full-width) CPU
         * surface. `subRectImageUpload` handles both the GLES3 /
         * GL_EXT_unpack_subimage fast path (pixel-store state) and the
         * fallback path (SDL_BlitSurface into a tight scratch). The
         * paired `subRectImageEnd` is MANDATORY: without it, the unpack
         * row-length / skip state leaks into the next unrelated GL
         * texture upload and corrupts it silently. */
        GLMeta::subRectImageUpload(source->w, rect.x, rect.y, rect.x, rect.y, rect.w, rect.h, source, GL_RGBA);
        GLMeta::subRectImageEnd();
    }
}

void BitmapPrivate::uploadHeldPixels()
{
    /* The pixels wait for a use on a thread that has the context */
    if (heldPixelBox.w == 0 || !hasContext())
        return;

    uploadSurfaceRect(heldSurface ? heldSurface : surface, heldPixelBox);
    dropHeldPixels();
}

void BitmapPrivate::dropHeldPixels()
{
    SDL_FreeSurface(heldSurface);
    heldSurface = 0;
    heldPixelBox = IntRect();
}

/* Call this before a use that can change the pixels of `surface` */
void BitmapPrivate::keepHeldPixels()
{
    /* Test the box before the lock, because Graphics.update holds the lock for
     * most of a frame. No other thread can fill the box now: set_pixel needs
     * the GVL. */
    if (hasContext() || heldPixelBox.w == 0)
        return;

    /* The HM7 calls do not take the lock, and Graphics.update can upload the
     * held pixels at the same time. */
    GFX_LOCK;
    if (heldPixelBox.w != 0 && !heldSurface)
    {
        heldSurface = SDL_DuplicateSurface(surface);
        SDL_SetSurfaceBlendMode(heldSurface, SDL_BLENDMODE_NONE);
        surfaceDiffers = true;
    }
    GFX_UNLOCK;
}

void Bitmap::drawHeldText()
{
    BitmapPrivate *p = heldTextOwner;
    
    if (!p)
        return;
    
    heldTextOwner = 0;
    
    struct Drop
    {
        BitmapPrivate *p;
        ~Drop() { p->dropHeldText(); }
    } drop = { p };
    
    SDL_Surface *surf = SDL_CreateRGBSurfaceFrom
    (heldTextPixels.data(), p->gl.width, p->gl.height, p->format->BitsPerPixel, p->gl.width * 4,
     p->format->Rmask, p->format->Gmask, p->format->Bmask, p->format->Amask);
    
    if (!surf)
        throw Exception(Exception::SDLError, "Error creating text surface: %s",
                        SDL_GetError());
    
    Bitmap text(surf, nullptr, true);
    
    /* set_pixel draws the held text first, so held pixels are always older */
    p->uploadHeldPixels();
    p->self->stretchBlt(p->heldTextBox, text, p->heldTextBox, 255, false, &p->heldTextRects);
}

void Bitmap::stretchBlt(IntRect destRect,
                        const Bitmap &source, IntRect sourceRect,
                        int opacity, bool smooth)
{
    guardDisposed();
    
    if (source.isDisposed())
        return;
    
    p->drawOwnHeld();
    source.p->drawOwnHeld();
    stretchBlt(destRect, source, sourceRect, opacity, smooth, nullptr);
}

namespace {

struct TexPoolGuard
{
    std::vector<TEXFBO> owned;
    ~TexPoolGuard()
    {
        for (TEXFBO &t : owned)
            shState->texPool().release(t);
    }
    TEXFBO &request(int w, int h)
    {
        owned.push_back(shState->texPool().request(w, h));
        return owned.back();
    }
};

static void blitOneTexSliceToDest(
    BitmapPrivate *dstP,
    const BitmapPageGrid &dstGrid,
    TEXFBO &srcTex,
    const FloatRect &srcLocal,
    float dstX0, float dstY0, float dstW, float dstH,
    const IntRect &dstNormClip,
    int opacity,
    bool smooth,
    bool touchesTainted)
{
    int minX = std::max(dstNormClip.x, (int)floorf(std::min(dstX0, dstX0 + dstW)));
    int maxX = std::min(dstNormClip.x + dstNormClip.w, (int)ceilf(std::max(dstX0, dstX0 + dstW)));
    int minY = std::max(dstNormClip.y, (int)floorf(std::min(dstY0, dstY0 + dstH)));
    int maxY = std::min(dstNormClip.y + dstNormClip.h, (int)ceilf(std::max(dstY0, dstY0 + dstH)));
    if (maxX <= minX || maxY <= minY)
        return;

    const bool exact1to1 = (dstW == srcLocal.w && dstH == srcLocal.h &&
                            dstX0 == floorf(dstX0) && dstY0 == floorf(dstY0) &&
                            srcLocal.x == floorf(srcLocal.x) && srcLocal.y == floorf(srcLocal.y) &&
                            srcLocal.w == floorf(srcLocal.w) && srcLocal.h == floorf(srcLocal.h));

    dstGrid.forEachSlice(minX, minY, maxX - minX, maxY - minY, [&](const BitmapPageSlice &d) {
        TEXFBO &dstPage = dstP->isPaged() ? dstP->pages[d.pageIndex] : dstP->getGLTypes();
        IntRect dstBox(d.localRect.x, d.localRect.y, d.localRect.w, d.localRect.h);
        FloatRect dstLocal(dstX0 - (float)d.pageBounds.x,
                           dstY0 - (float)d.pageBounds.y,
                           dstW, dstH);

        if (opacity == 255 && !touchesTainted)
        {
            if (exact1to1)
            {
                IntRect srcSub((int)srcLocal.x + (d.globalRect.x - (int)dstX0),
                               (int)srcLocal.y + (d.globalRect.y - (int)dstY0),
                               d.globalRect.w,
                               d.globalRect.h);
                GLMeta::blitBegin(dstPage);
                GLMeta::blitSource(srcTex);
                GLMeta::blitRectangle(srcSub, dstBox, false);
                GLMeta::blitEnd();
            }
            else
            {
                SimpleShader &shader = shState->shaders().simple;
                shader.bind();
                TEX::bind(srcTex.tex);
                shader.setTexSize(Vec2i(srcTex.width, srcTex.height));
                shader.setTranslation(Vec2i());

                FBO::bind(dstPage.fbo);
                glState.viewport.pushSet(IntRect(0, 0, dstPage.width, dstPage.height));
                shader.applyViewportProj();
                glState.scissorTest.pushSet(true);
                glState.scissorBox.pushSet(dstBox);

                if (smooth)
                    TEX::setSmooth(true);

                Quad &quad = shState->gpQuad();
                quad.setTexPosRect(srcLocal, dstLocal);
                dstP->blitQuad(quad);

                if (smooth)
                    TEX::setSmooth(false);

                glState.scissorBox.pop();
                glState.scissorTest.pop();
                glState.viewport.pop();
            }
            return;
        }

        float normOpacity = (float)opacity / 255.0f;
        TEXFBO &gpTex = shState->gpTexFBO(dstBox.w, dstBox.h);

        GLMeta::blitBegin(gpTex, false, SameScale);
        GLMeta::blitSource(dstPage, SameScale);
        GLMeta::blitRectangle(dstBox, IntRect(0, 0, dstBox.w, dstBox.h));
        GLMeta::blitEnd();

        float srcTexW = (float)srcTex.width;
        float srcTexH = (float)srcTex.height;
        FloatRect bltSubRect(
            (srcLocal.x - (dstLocal.x - (float)dstBox.x) * (srcLocal.w / dstLocal.w)) / srcTexW,
            (srcLocal.y - (dstLocal.y - (float)dstBox.y) * (srcLocal.h / dstLocal.h)) / srcTexH,
            (srcTexW / srcLocal.w) * (dstLocal.w / (float)gpTex.width),
            (srcTexH / srcLocal.h) * (dstLocal.h / (float)gpTex.height));

        BltShader &shader = shState->shaders().blt;
        shader.bind();
        TEX::bind(srcTex.tex);
        shader.setTexSize(Vec2i(srcTex.width, srcTex.height));
        shader.setSource();
        shader.setDestination(gpTex.tex);
        shader.setSubRect(bltSubRect);
        shader.setOpacity(normOpacity);

        Quad &quad = shState->gpQuad();
        quad.setColor(Vec4(1, 1, 1, normOpacity));

        FBO::bind(dstPage.fbo);
        glState.viewport.pushSet(IntRect(0, 0, dstPage.width, dstPage.height));
        shader.applyViewportProj();
        glState.scissorTest.pushSet(true);
        glState.scissorBox.pushSet(dstBox);

        if (smooth)
            TEX::setSmooth(true);

        quad.setTexPosRect(srcLocal, dstLocal);
        dstP->blitQuad(quad);

        if (smooth)
            TEX::setSmooth(false);

        glState.scissorBox.pop();
        glState.scissorTest.pop();
        glState.viewport.pop();
    });
}

static void stretchBltPaged(
    BitmapPrivate *dstP,
    const Bitmap &source,
    const IntRect &destRect,
    const IntRect &sourceRect,
    int opacity,
    bool smooth,
    bool touchesTainted)
{
    IntRect srcR = sourceRect;
    IntRect dstR = destRect;
    if (srcR.w < 0)
    {
        srcR.x += srcR.w;
        srcR.w = -srcR.w;
        dstR.x += dstR.w;
        dstR.w = -dstR.w;
    }
    if (srcR.h < 0)
    {
        srcR.y += srcR.h;
        srcR.h = -srcR.h;
        dstR.y += dstR.h;
        dstR.h = -dstR.h;
    }
    if (srcR.w <= 0 || srcR.h <= 0 || dstR.w == 0 || dstR.h == 0)
        return;

    const BitmapPageGrid dstGrid = dstP->isPaged()
        ? dstP->pageGrid
        : BitmapPageGrid::build(dstP->totalWidth(), dstP->totalHeight(),
                                std::max(dstP->totalWidth(), dstP->totalHeight()));
    const IntRect dstNorm = normalizedRect(dstR);
    const float scaleX = (float)dstR.w / (float)srcR.w;
    const float scaleY = (float)dstR.h / (float)srcR.h;
    const int pageLimit = effectivePageLimit();

    SDL_Surface *srcSurf = source.megaSurface();
    if (srcSurf)
    {
        BitmapPageGrid srcGrid = BitmapPageGrid::build(srcSurf->w, srcSurf->h, pageLimit);

        auto uploadSurfChunk = [&](int ux, int uy, int uw, int uh, TEXFBO &chunkTex) {
            TEX::bind(chunkTex.tex);
            if (::gl.unpack_subimage && srcSurf->pitch == srcSurf->w * 4)
            {
                ::gl.PixelStorei(GL_UNPACK_ROW_LENGTH, srcSurf->w);
                ::gl.PixelStorei(GL_UNPACK_SKIP_PIXELS, ux);
                ::gl.PixelStorei(GL_UNPACK_SKIP_ROWS, uy);
                TEX::uploadSubImage(0, 0, uw, uh, srcSurf->pixels, GL_RGBA);
                GLMeta::subRectImageEnd();
            }
            else
            {
                std::vector<uint8_t> tmp((size_t)uw * uh * 4);
                for (int r = 0; r < uh; ++r)
                {
                    const uint8_t *row = (const uint8_t *)srcSurf->pixels
                        + (size_t)(uy + r) * srcSurf->pitch
                        + (size_t)ux * 4;
                    memcpy(tmp.data() + (size_t)r * uw * 4, row, (size_t)uw * 4);
                }
                TEX::uploadImage(uw, uh, tmp.data(), GL_RGBA);
            }
        };

        std::function<void(int, int, int, int)> emitSurfSub = [&](int gx, int gy, int gw, int gh) {
            const int padL = (smooth && gx > 0) ? 1 : 0;
            const int padR = (smooth && gx + gw < srcSurf->w) ? 1 : 0;
            const int padT = (smooth && gy > 0) ? 1 : 0;
            const int padB = (smooth && gy + gh < srcSurf->h) ? 1 : 0;

            if (gw + padL + padR > pageLimit && gw > 1)
            {
                int half = gw / 2;
                emitSurfSub(gx, gy, half, gh);
                emitSurfSub(gx + half, gy, gw - half, gh);
                return;
            }
            if (gh + padT + padB > pageLimit && gh > 1)
            {
                int half = gh / 2;
                emitSurfSub(gx, gy, gw, half);
                emitSurfSub(gx, gy + half, gw, gh - half);
                return;
            }

            TexPoolGuard poolGuard;
            const int uw = gw + padL + padR;
            const int uh = gh + padT + padB;
            TEXFBO &chunkTex = poolGuard.request(uw, uh);
            uploadSurfChunk(gx - padL, gy - padT, uw, uh, chunkTex);

            float dstX0 = (float)dstR.x + (float)(gx - srcR.x) * scaleX;
            float dstY0 = (float)dstR.y + (float)(gy - srcR.y) * scaleY;
            float dstW = (float)gw * scaleX;
            float dstH = (float)gh * scaleY;

            blitOneTexSliceToDest(dstP, dstGrid, chunkTex,
                                  FloatRect((float)padL, (float)padT, (float)gw, (float)gh),
                                  dstX0, dstY0, dstW, dstH, dstNorm,
                                  opacity, smooth, touchesTainted);
        };

        srcGrid.forEachSlice(srcR.x, srcR.y, srcR.w, srcR.h, [&](const BitmapPageSlice &s) {
            emitSurfSub(s.globalRect.x, s.globalRect.y, s.globalRect.w, s.globalRect.h);
        });
        return;
    }

    const BitmapPageGrid srcGrid = source.isPaged()
        ? source.pageGrid()
        : BitmapPageGrid::build(source.width(), source.height(),
                                std::max(source.width(), source.height()));

    /* Snapshot intersecting source pages when blitting a bitmap onto itself so
     * writes to destination pages never corrupt unread source pixels. When
     * smooth filtering is active, expand by 1 texel so neighbor halo reads
     * also sample the pre-blit snapshot. */
    TexPoolGuard snapGuard;
    std::vector<int> snapIndex;
    const bool selfBlit = (&source == dstP->self);
    if (selfBlit)
    {
        int snapX0 = smooth ? std::max(0, srcR.x - 1) : srcR.x;
        int snapY0 = smooth ? std::max(0, srcR.y - 1) : srcR.y;
        int snapX1 = smooth ? std::min(srcGrid.totalW, srcR.x + srcR.w + 1) : (srcR.x + srcR.w);
        int snapY1 = smooth ? std::min(srcGrid.totalH, srcR.y + srcR.h + 1) : (srcR.y + srcR.h);

        snapIndex.assign(srcGrid.pageCount(), -1);
        srcGrid.forEachSlice(snapX0, snapY0, snapX1 - snapX0, snapY1 - snapY0, [&](const BitmapPageSlice &s) {
            if (snapIndex[s.pageIndex] >= 0)
                return;
            TEXFBO &orig = source.isPaged() ? source.pageAt(s.pageIndex) : source.getGLTypes();
            TEXFBO &copy = snapGuard.request(orig.width, orig.height);
            IntRect full(0, 0, orig.width, orig.height);
            GLMeta::blitBegin(copy, false, SameScale);
            GLMeta::blitSource(orig, SameScale);
            GLMeta::blitRectangle(full, full);
            GLMeta::blitEnd();
            snapIndex[s.pageIndex] = (int)snapGuard.owned.size() - 1;
        });
    }

    auto getSrcPageTex = [&](int pageIndex) -> TEXFBO & {
        if (selfBlit)
            return snapGuard.owned[snapIndex[pageIndex]];
        return source.isPaged() ? source.pageAt(pageIndex) : source.getGLTypes();
    };

    const int srcPageLimit = source.isPaged() ? srcGrid.pageMax : pageLimit;

    srcGrid.forEachSlice(srcR.x, srcR.y, srcR.w, srcR.h, [&](const BitmapPageSlice &s) {
        std::function<void(int, int, int, int)> emitGpuSub = [&](int gx, int gy, int gw, int gh) {
            const bool touchesInternalPageEdge = smooth && source.isPaged() &&
                ((gx > 0 && gx == s.pageBounds.x) ||
                 (gx + gw < srcGrid.totalW && gx + gw == s.pageBounds.x + s.pageBounds.w) ||
                 (gy > 0 && gy == s.pageBounds.y) ||
                 (gy + gh < srcGrid.totalH && gy + gh == s.pageBounds.y + s.pageBounds.h));

            float dstX0 = (float)dstR.x + (float)(gx - srcR.x) * scaleX;
            float dstY0 = (float)dstR.y + (float)(gy - srcR.y) * scaleY;
            float dstW = (float)gw * scaleX;
            float dstH = (float)gh * scaleY;

            if (!touchesInternalPageEdge)
            {
                TEXFBO &srcTex = getSrcPageTex(s.pageIndex);
                blitOneTexSliceToDest(dstP, dstGrid, srcTex,
                                      FloatRect((float)(gx - s.pageBounds.x),
                                                (float)(gy - s.pageBounds.y),
                                                (float)gw, (float)gh),
                                      dstX0, dstY0, dstW, dstH, dstNorm,
                                      opacity, smooth, touchesTainted);
                return;
            }

            const int padL = (gx > 0) ? 1 : 0;
            const int padR = (gx + gw < srcGrid.totalW) ? 1 : 0;
            const int padT = (gy > 0) ? 1 : 0;
            const int padB = (gy + gh < srcGrid.totalH) ? 1 : 0;

            if (gw + padL + padR > srcPageLimit && gw > 1)
            {
                int half = gw / 2;
                emitGpuSub(gx, gy, half, gh);
                emitGpuSub(gx + half, gy, gw - half, gh);
                return;
            }
            if (gh + padT + padB > srcPageLimit && gh > 1)
            {
                int half = gh / 2;
                emitGpuSub(gx, gy, gw, half);
                emitGpuSub(gx, gy + half, gw, gh - half);
                return;
            }

            TexPoolGuard haloGuard;
            const int hx0 = gx - padL;
            const int hy0 = gy - padT;
            const int hw = gw + padL + padR;
            const int hh = gh + padT + padB;
            TEXFBO &halo = haloGuard.request(hw, hh);

            srcGrid.forEachSlice(hx0, hy0, hw, hh, [&](const BitmapPageSlice &piece) {
                TEXFBO &pieceTex = getSrcPageTex(piece.pageIndex);
                IntRect srcSub(piece.localRect.x, piece.localRect.y, piece.localRect.w, piece.localRect.h);
                IntRect dstSub(piece.globalRect.x - hx0, piece.globalRect.y - hy0,
                               piece.globalRect.w, piece.globalRect.h);
                GLMeta::blitBegin(halo, false, SameScale);
                GLMeta::blitSource(pieceTex, SameScale);
                GLMeta::blitRectangle(srcSub, dstSub, false);
                GLMeta::blitEnd();
            });

            blitOneTexSliceToDest(dstP, dstGrid, halo,
                                  FloatRect((float)padL, (float)padT, (float)gw, (float)gh),
                                  dstX0, dstY0, dstW, dstH, dstNorm,
                                  opacity, smooth, touchesTainted);
        };

        emitGpuSub(s.globalRect.x, s.globalRect.y, s.globalRect.w, s.globalRect.h);
    });
}

} // namespace

/* With parts, the caller recorded each part as drawn area, and the blend
 * path draws only these parts of destRect */
void Bitmap::stretchBlt(IntRect destRect,
                        const Bitmap &source, IntRect sourceRect,
                        int opacity, bool smooth,
                        const std::vector<IntRect> *parts)
{
    guardDisposed();

    // Don't need this, right? This function is fine with megasurfaces it seems
    //GUARD_MEGA;

    if (source.isDisposed())
        return;

    if (hasHires()) {
        int destX, destY, destWidth, destHeight;
        destX = destRect.x * p->selfHires->width() / width();
        destY = destRect.y * p->selfHires->height() / height();
        destWidth = destRect.w * p->selfHires->width() / width();
        destHeight = destRect.h * p->selfHires->height() / height();

        p->selfHires->stretchBlt(IntRect(destX, destY, destWidth, destHeight), source, sourceRect, opacity);
        return;
    }

    if (source.hasHires()) {
        int sourceX, sourceY, sourceWidth, sourceHeight;
        sourceX = sourceRect.x * source.getHires()->width() / source.width();
        sourceY = sourceRect.y * source.getHires()->height() / source.height();
        sourceWidth = sourceRect.w * source.getHires()->width() / source.width();
        sourceHeight = sourceRect.h * source.getHires()->height() / source.height();

        stretchBlt(destRect, *source.getHires(), IntRect(sourceX, sourceY, sourceWidth, sourceHeight), opacity);
        return;
    }

    opacity = clamp(opacity, 0, 255);
    
    if (opacity == 0)
        return;
    
    if(shrinkRects(sourceRect.x, sourceRect.w, source.width(), destRect.x, destRect.w, width()))
        return;
    if(shrinkRects(sourceRect.y, sourceRect.h, source.height(), destRect.y, destRect.h, height()))
        return;
    
    /* Mega surface DESTINATION: pure CPU blit path.
     * The destination has no GL texture, so we must
     * operate entirely on SDL_Surfaces. */
    if (p->megaSurface)
    {
        SDL_Surface *srcSurfM = source.megaSurface();
        SDL_Surface *srcTmp = nullptr;
        
        if (srcSurfM)
        {
            /* Both source and dest are mega surfaces (or at least SDL) */
            srcTmp = nullptr; /* use srcSurfM directly */
        }
        else
        {
            /* Source is a GL texture (or paged GPU bitmap) — download it to a temp surface */
            int sw = source.width();
            int sh = source.height();
            srcTmp = SDL_CreateRGBSurface(0, sw, sh,
                p->format->BitsPerPixel,
                p->format->Rmask, p->format->Gmask,
                p->format->Bmask, p->format->Amask);
            if (!srcTmp) return;

            if (source.isPaged())
            {
                source.p->readPagesToBuffer((uint8_t *)srcTmp->pixels, srcTmp->pitch);
            }
            else
            {
                FBO::bind(source.getGLTypes().fbo);
                glState.viewport.pushSet(IntRect(0, 0, sw, sh));
                gl.ReadPixels(0, 0, sw, sh, GL_RGBA, GL_UNSIGNED_BYTE, srcTmp->pixels);
                glState.viewport.pop();
            }
            srcSurfM = srcTmp;
        }
        
        SDL_Rect sdlSrc = { sourceRect.x, sourceRect.y,
                            sourceRect.w, sourceRect.h };
        SDL_Rect sdlDst = { destRect.x, destRect.y,
                            destRect.w, destRect.h };
        
        if (opacity < 255)
            SDL_SetSurfaceAlphaMod(srcSurfM, (Uint8)opacity);
        
        if (sourceRect.w == destRect.w && sourceRect.h == destRect.h)
            SDL_BlitSurface(srcSurfM, &sdlSrc, p->megaSurface, &sdlDst);
        else
            SDL_BlitScaled(srcSurfM, &sdlSrc, p->megaSurface, &sdlDst);
        
        if (opacity < 255)
            SDL_SetSurfaceAlphaMod(srcSurfM, 255);
        
        if (srcTmp)
            SDL_FreeSurface(srcTmp);
        
        return;
    }
    
    bool touchesTaintedArea = p->touchesTaintedArea(destRect);

    const bool scaleIsOne = sourceRect.w == destRect.w && sourceRect.h == destRect.h;
    if (scaleIsOne) {
        smooth = false;
    }

    if (p->isPaged() || source.isPaged())
    {
        stretchBltPaged(p, source, destRect, sourceRect, opacity, smooth, touchesTaintedArea);
        if (!parts)
            p->addTaintedArea(destRect);
        p->onModified();
        return;
    }

    SDL_Surface *srcSurf = source.megaSurface();
    SDL_Surface *blitTemp = 0;
    bool unpack_subimage = srcSurf && gl.unpack_subimage;

    if (!srcSurf && opacity == 255 && !touchesTaintedArea)
    {
        /* Fast blit */
        // TODO: Use bitmapSmoothScaling/bitmapSmoothScalingDown configs for this.
        GLMeta::blitBegin(getGLTypes());
        GLMeta::blitSource(source.getGLTypes());
        GLMeta::blitRectangle(sourceRect, destRect, smooth);
        GLMeta::blitEnd();
    }
    else
    {
        if (srcSurf)
        {
            SDL_Rect srcRect = sourceRect;
            bool subImageFix = shState->config().subImageFix;
            bool srcRectTooBig = srcRect.w > glState.caps.maxTexSize ||
                                 srcRect.h > glState.caps.maxTexSize;
            bool srcSurfTooBig = !unpack_subimage && (
                                     srcSurf->w > glState.caps.maxTexSize || 
                                     srcSurf->h > glState.caps.maxTexSize
                                 );
            
            if (srcRectTooBig || srcSurfTooBig)
            {
                int error;
                if (srcRectTooBig)
                {
                    /* We have to resize it here anyway, so use software resizing */
                    blitTemp =
                        SDL_CreateRGBSurface(0, abs(destRect.w), abs(destRect.h), p->format->BitsPerPixel,
                                             p->format->Rmask, p->format->Gmask,
                                             p->format->Bmask, p->format->Amask);
                    if (!blitTemp)
                        throw Exception(Exception::SDLError, "Error creating temporary surface for blitting: %s",
                                        SDL_GetError());
                    
                    if (smooth)
                    {
                        error = SDL_SoftStretchLinear(srcSurf, &srcRect, blitTemp, 0);
                        smooth = false;
                    }
                    else
                    {
                        SDL_Rect tmpRect = {0, 0, blitTemp->w, blitTemp->h};
                        error = SDL_LowerBlitScaled(srcSurf, &srcRect, blitTemp, &tmpRect);
                    }
                    unpack_subimage = false;
                }
                else
                {
                    /* Just crop it, let the shader resize it later */
                    blitTemp =
                        SDL_CreateRGBSurface(0, sourceRect.w, sourceRect.h, p->format->BitsPerPixel,
                                             p->format->Rmask, p->format->Gmask,
                                             p->format->Bmask, p->format->Amask);
                    if (!blitTemp)
                        throw Exception(Exception::SDLError, "Error creating temporary surface for blitting: %s",
                                        SDL_GetError());
                    
                    SDL_Rect tmpRect = {0, 0, blitTemp->w, blitTemp->h};
                    error = SDL_LowerBlit(srcSurf, &srcRect, blitTemp, &tmpRect);
                }
                
                if (error)
                {
                    SDL_FreeSurface(blitTemp);
                    throw Exception(Exception::SDLError, "Failed to blit surface: %s", SDL_GetError());
                }
                
                srcSurf = blitTemp;
                
                sourceRect.w = srcSurf->w;
                sourceRect.h = srcSurf->h;
                sourceRect.x = 0;
                sourceRect.y = 0;
            }
            
            if (opacity == 255 && !touchesTaintedArea)
            {
                if (!subImageFix &&
                    sourceRect.w == destRect.w && sourceRect.h == destRect.h &&
                    (unpack_subimage || (srcSurf->w == sourceRect.w && srcSurf->h == sourceRect.h))
                   )
                {
                    /* No scaling needed */
                    TEX::bind(getGLTypes().tex);
                    if (unpack_subimage)
                    {
                        gl.PixelStorei(GL_UNPACK_ROW_LENGTH, srcSurf->w);
                        gl.PixelStorei(GL_UNPACK_SKIP_PIXELS, sourceRect.x);
                        gl.PixelStorei(GL_UNPACK_SKIP_ROWS, sourceRect.y);
                    }
                    TEX::uploadSubImage(destRect.x, destRect.y,
                                        destRect.w, destRect.h,
                                        srcSurf->pixels, GL_RGBA);
                    
                    if (unpack_subimage)
                        GLMeta::subRectImageEnd();
                }
                else
                {
                    /* Resizing or subImageFix involved: need to use intermediary TexFBO */
                    TEXFBO *gpTF;
                    if (unpack_subimage)
                        gpTF = &shState->gpTexFBO(sourceRect.w, sourceRect.h);
                    else
                        gpTF = &shState->gpTexFBO(srcSurf->w, srcSurf->h);
                    TEX::bind(gpTF->tex);
                    
                    if (unpack_subimage)
                    {
                        gl.PixelStorei(GL_UNPACK_ROW_LENGTH, srcSurf->w);
                        gl.PixelStorei(GL_UNPACK_SKIP_PIXELS, sourceRect.x);
                        gl.PixelStorei(GL_UNPACK_SKIP_ROWS, sourceRect.y);
                        sourceRect.x = 0;
                        sourceRect.y = 0;
                        TEX::uploadSubImage(0, 0, sourceRect.w, sourceRect.h, srcSurf->pixels, GL_RGBA);
                        GLMeta::subRectImageEnd();
                    }
                    else
                    {
                        TEX::uploadSubImage(0, 0, srcSurf->w, srcSurf->h, srcSurf->pixels, GL_RGBA);
                    }
                    
                    GLMeta::blitBegin(getGLTypes());
                    GLMeta::blitSource(*gpTF);
                    GLMeta::blitRectangle(sourceRect, destRect, smooth);
                    GLMeta::blitEnd();
                }
            }
        }
        if (opacity < 255 || touchesTaintedArea)
        {
            /* We're touching a tainted area or still need to reduce opacity */
             
            /* Fragment pipeline */
            float normOpacity = (float) opacity / 255.0f;
            
            TEXFBO &gpTex = shState->gpTexFBO(abs(destRect.w), abs(destRect.h));
            Vec2i gpTexSize;
            
            GLMeta::blitBegin(gpTex, false, SameScale);
            GLMeta::blitSource(getGLTypes(), SameScale);
            GLMeta::blitRectangle(destRect, IntRect(0, 0, abs(destRect.w), abs(destRect.h)));
            GLMeta::blitEnd();
            
            int sourceWidth, sourceHeight;
            FloatRect bltSubRect;
            if (srcSurf)
            {
                if (unpack_subimage)
                {
                    shState->ensureTexSize(sourceRect.w, sourceRect.h, gpTexSize);
                }
                else
                {
                    shState->ensureTexSize(srcSurf->w, srcSurf->h, gpTexSize);
                }
                sourceWidth = gpTexSize.x;
                sourceHeight = gpTexSize.y;
                
                shState->bindTex();
                
                if (unpack_subimage)
                {
                    gl.PixelStorei(GL_UNPACK_ROW_LENGTH, srcSurf->w);
                    gl.PixelStorei(GL_UNPACK_SKIP_PIXELS, sourceRect.x);
                    gl.PixelStorei(GL_UNPACK_SKIP_ROWS, sourceRect.y);
                    sourceRect.x = 0;
                    sourceRect.y = 0;
                    
                    TEX::uploadSubImage(0, 0, sourceRect.w, sourceRect.h, srcSurf->pixels, GL_RGBA);
                    GLMeta::subRectImageEnd();
                }
                else
                {
                    TEX::uploadSubImage(0, 0, srcSurf->w, srcSurf->h, srcSurf->pixels, GL_RGBA);
                }
            }
            else
            {
                sourceWidth = source.width();
                sourceHeight = source.height();
            }
            bltSubRect = FloatRect((float) sourceRect.x / sourceWidth,
                                   (float) sourceRect.y / sourceHeight,
                                   ((float) sourceWidth / sourceRect.w) * ((float) abs(destRect.w) / gpTex.width),
                                   ((float) sourceHeight / sourceRect.h) * ((float) abs(destRect.h) / gpTex.height));
            
            BltShader &shader = shState->shaders().blt;
            shader.bind();
            if (srcSurf)
            {
                shader.setTexSize(gpTexSize);
            }
            else
            {
                source.p->bindTexture(shader, false);
            }
            shader.setSource();
            shader.setDestination(gpTex.tex);
            shader.setSubRect(bltSubRect);
            shader.setOpacity(normOpacity);
            
            Quad &quad = shState->gpQuad();
            quad.setColor(Vec4(1, 1, 1, normOpacity));
            
            p->bindFBO();
            p->pushSetViewport(shader);
            
            if (smooth)
                TEX::setSmooth(true);
            
            if (parts)
            {
                for (const IntRect &part : *parts)
                {
                    quad.setTexPosRect(IntRect(part.x - destRect.x + sourceRect.x,
                                               part.y - destRect.y + sourceRect.y,
                                               part.w, part.h), part);
                    p->blitQuad(quad);
                }
            }
            else
            {
                quad.setTexPosRect(sourceRect, destRect);
                p->blitQuad(quad);
            }
            
            p->popViewport();
            
            if (smooth)
                TEX::setSmooth(false);
        }
    }
    
    if (blitTemp)
        SDL_FreeSurface(blitTemp);
    
    if (!parts)
        p->addTaintedArea(destRect);
    
    p->onModified();
}

void Bitmap::fillRect(int x, int y,
                      int width, int height,
                      const Vec4 &color)
{
    fillRect(IntRect(x, y, width, height), color);
}

void Bitmap::fillRect(const IntRect &rect, const Vec4 &color)
{
    guardDisposed();
    p->drawOwnHeld();
    
    GUARD_ANIMATED;
    
    if (p->megaSurface)
    {
        SDL_Rect sdlRect = { rect.x, rect.y, rect.w, rect.h };
        uint32_t pixel = SDL_MapRGBA(p->megaSurface->format,
            (uint8_t)(color.x * 255),
            (uint8_t)(color.y * 255),
            (uint8_t)(color.z * 255),
            (uint8_t)(color.w * 255));
        SDL_FillRect(p->megaSurface, &sdlRect, pixel);
        return;
    }
    
    if (hasHires()) {
        int destX, destY, destWidth, destHeight;
        destX = rect.x * p->selfHires->width() / width();
        destY = rect.y * p->selfHires->height() / height();
        destWidth = rect.w * p->selfHires->width() / width();
        destHeight = rect.h * p->selfHires->height() / height();

        p->selfHires->fillRect(IntRect(destX, destY, destWidth, destHeight), color);
    }

    p->fillRect(rect, color);
    
    if (color.w == 0)
    /* Clear op */
        p->substractTaintedArea(rect);
    else
    /* Fill op */
        p->addTaintedArea(rect);
    
    p->onModified();
}

void Bitmap::gradientFillRect(int x, int y,
                              int width, int height,
                              const Vec4 &color1, const Vec4 &color2,
                              bool vertical)
{
    gradientFillRect(IntRect(x, y, width, height), color1, color2, vertical);
}

void Bitmap::gradientFillRect(const IntRect &rect,
                              const Vec4 &color1, const Vec4 &color2,
                              bool vertical)
{
    guardDisposed();
    p->drawOwnHeld();
    
    GUARD_MEGA;
    GUARD_ANIMATED;
    
    if (hasHires()) {
        int destX, destY, destWidth, destHeight;
        destX = rect.x * p->selfHires->width() / width();
        destY = rect.y * p->selfHires->height() / height();
        destWidth = rect.w * p->selfHires->width() / width();
        destHeight = rect.h * p->selfHires->height() / height();

        p->selfHires->gradientFillRect(IntRect(destX, destY, destWidth, destHeight), color1, color2, vertical);
    }

    SimpleColorShader &shader = shState->shaders().simpleColor;
    shader.bind();
    shader.setTranslation(Vec2i());
    
    Quad &quad = shState->gpQuad();
    
    if (vertical)
    {
        quad.vert[0].color = color1;
        quad.vert[1].color = color1;
        quad.vert[2].color = color2;
        quad.vert[3].color = color2;
    }
    else
    {
        quad.vert[0].color = color1;
        quad.vert[3].color = color1;
        quad.vert[1].color = color2;
        quad.vert[2].color = color2;
    }
    
    quad.setPosRect(rect);

    if (p->isPaged())
    {
        IntRect norm = normalizedRect(rect);
        p->pageGrid.forEachSlice(norm.x, norm.y, norm.w, norm.h, [&](const BitmapPageSlice &s) {
            const TEXFBO &pg = p->pages[s.pageIndex];
            FBO::bind(pg.fbo);
            glState.viewport.pushSet(IntRect(0, 0, pg.width, pg.height));
            shader.applyViewportProj();
            shader.setTranslation(Vec2i(-s.pageBounds.x, -s.pageBounds.y));
            p->blitQuad(quad);
            glState.viewport.pop();
        });
    }
    else
    {
        p->bindFBO();
        p->pushSetViewport(shader);
        
        p->blitQuad(quad);
        
        p->popViewport();
    }
    
    p->addTaintedArea(rect);
    
    p->onModified();
}

void Bitmap::clearRect(int x, int y, int width, int height)
{
    clearRect(IntRect(x, y, width, height));
}

void Bitmap::clearRect(const IntRect &rect)
{
    guardDisposed();
    p->drawOwnHeld();
    
    GUARD_ANIMATED;
    
    if (p->megaSurface)
    {
        SDL_Rect sdlRect = { rect.x, rect.y, rect.w, rect.h };
        SDL_FillRect(p->megaSurface, &sdlRect, 0);
        return;
    }
    
    if (hasHires()) {
        int destX, destY, destWidth, destHeight;
        destX = rect.x * p->selfHires->width() / width();
        destY = rect.y * p->selfHires->height() / height();
        destWidth = rect.w * p->selfHires->width() / width();
        destHeight = rect.h * p->selfHires->height() / height();

        p->selfHires->clearRect(IntRect(destX, destY, destWidth, destHeight));
    }

    p->fillRect(rect, Vec4());
    p->substractTaintedArea(rect);
    
    p->onModified();
}

void Bitmap::blur()
{
    guardDisposed();
    p->drawOwnHeld();
    
    GUARD_MEGA;
    GUARD_ANIMATED;
    
    if (hasHires()) {
        p->selfHires->blur();
    }

    if (p->isPaged())
    {
        const BitmapPageGrid &grid = p->pageGrid;
        const int pageCount = grid.pageCount();
        TexPoolGuard auxGuard;
        for (int i = 0; i < pageCount; ++i)
        {
            BitmapPageRect b = grid.pageBounds(i);
            auxGuard.request(b.w, b.h);
        }

        BlurShader &shader = shState->shaders().blur;
        BlurShader::HPass &pass1 = shader.pass1;
        BlurShader::VPass &pass2 = shader.pass2;
        Quad &quad = shState->gpQuad();

        const int maxStrip = std::max(1, grid.pageMax - 2);

        glState.blend.pushSet(false);

        /* Pass 1: Horizontal 3-tap blur (1px left/right neighbor halo when cols > 1). */
        for (int r = 0; r < grid.rows; ++r)
        {
            for (int c = 0; c < grid.cols; ++c)
            {
                int idx = grid.indexOf(c, r);
                TEXFBO &srcPg = p->pages[idx];
                TEXFBO &dstPg = auxGuard.owned[idx];
                int pw = srcPg.width;
                int ph = srcPg.height;

                if (grid.cols == 1)
                {
                    FloatRect frect(0, 0, (float)pw, (float)ph);
                    quad.setTexPosRect(frect, frect);
                    glState.viewport.pushSet(IntRect(0, 0, pw, ph));
                    TEX::bind(srcPg.tex);
                    FBO::bind(dstPg.fbo);
                    pass1.bind();
                    pass1.setTexSize(Vec2i(pw, ph));
                    pass1.applyViewportProj();
                    quad.draw();
                    glState.viewport.pop();
                    continue;
                }

                for (int sx = 0; sx < pw; sx += maxStrip)
                {
                    int sw = std::min(maxStrip, pw - sx);
                    TEXFBO padded = shState->texPool().request(sw + 2, ph);

                    GLMeta::blitBegin(padded, false, SameScale);
                    GLMeta::blitSource(srcPg, SameScale);
                    GLMeta::blitRectangle(IntRect(sx, 0, sw, ph), IntRect(1, 0, sw, ph));
                    GLMeta::blitEnd();

                    /* Left halo */
                    GLMeta::blitBegin(padded, false, SameScale);
                    if (sx > 0)
                    {
                        GLMeta::blitSource(srcPg, SameScale);
                        GLMeta::blitRectangle(IntRect(sx - 1, 0, 1, ph), IntRect(0, 0, 1, ph));
                    }
                    else if (c > 0)
                    {
                        TEXFBO &leftPg = p->pages[grid.indexOf(c - 1, r)];
                        GLMeta::blitSource(leftPg, SameScale);
                        GLMeta::blitRectangle(IntRect(leftPg.width - 1, 0, 1, ph), IntRect(0, 0, 1, ph));
                    }
                    else
                    {
                        GLMeta::blitSource(srcPg, SameScale);
                        GLMeta::blitRectangle(IntRect(0, 0, 1, ph), IntRect(0, 0, 1, ph));
                    }
                    GLMeta::blitEnd();

                    /* Right halo */
                    GLMeta::blitBegin(padded, false, SameScale);
                    if (sx + sw < pw)
                    {
                        GLMeta::blitSource(srcPg, SameScale);
                        GLMeta::blitRectangle(IntRect(sx + sw, 0, 1, ph), IntRect(sw + 1, 0, 1, ph));
                    }
                    else if (c + 1 < grid.cols)
                    {
                        TEXFBO &rightPg = p->pages[grid.indexOf(c + 1, r)];
                        GLMeta::blitSource(rightPg, SameScale);
                        GLMeta::blitRectangle(IntRect(0, 0, 1, ph), IntRect(sw + 1, 0, 1, ph));
                    }
                    else
                    {
                        GLMeta::blitSource(srcPg, SameScale);
                        GLMeta::blitRectangle(IntRect(pw - 1, 0, 1, ph), IntRect(sw + 1, 0, 1, ph));
                    }
                    GLMeta::blitEnd();

                    quad.setTexPosRect(FloatRect(1, 0, (float)sw, (float)ph),
                                       FloatRect((float)sx, 0, (float)sw, (float)ph));
                    glState.viewport.pushSet(IntRect(0, 0, pw, ph));
                    TEX::bind(padded.tex);
                    FBO::bind(dstPg.fbo);
                    pass1.bind();
                    pass1.setTexSize(Vec2i(sw + 2, ph));
                    pass1.applyViewportProj();
                    quad.draw();
                    glState.viewport.pop();

                    shState->texPool().release(padded);
                }
            }
        }

        /* Pass 2: Vertical 3-tap blur (1px top/bottom neighbor halo when rows > 1). */
        for (int r = 0; r < grid.rows; ++r)
        {
            for (int c = 0; c < grid.cols; ++c)
            {
                int idx = grid.indexOf(c, r);
                TEXFBO &srcPg = auxGuard.owned[idx];
                TEXFBO &dstPg = p->pages[idx];
                int pw = srcPg.width;
                int ph = srcPg.height;

                if (grid.rows == 1)
                {
                    FloatRect frect(0, 0, (float)pw, (float)ph);
                    quad.setTexPosRect(frect, frect);
                    glState.viewport.pushSet(IntRect(0, 0, pw, ph));
                    TEX::bind(srcPg.tex);
                    FBO::bind(dstPg.fbo);
                    pass2.bind();
                    pass2.setTexSize(Vec2i(pw, ph));
                    pass2.applyViewportProj();
                    quad.draw();
                    glState.viewport.pop();
                    continue;
                }

                for (int sy = 0; sy < ph; sy += maxStrip)
                {
                    int sh = std::min(maxStrip, ph - sy);
                    TEXFBO padded = shState->texPool().request(pw, sh + 2);

                    GLMeta::blitBegin(padded, false, SameScale);
                    GLMeta::blitSource(srcPg, SameScale);
                    GLMeta::blitRectangle(IntRect(0, sy, pw, sh), IntRect(0, 1, pw, sh));
                    GLMeta::blitEnd();

                    /* Top halo */
                    GLMeta::blitBegin(padded, false, SameScale);
                    if (sy > 0)
                    {
                        GLMeta::blitSource(srcPg, SameScale);
                        GLMeta::blitRectangle(IntRect(0, sy - 1, pw, 1), IntRect(0, 0, pw, 1));
                    }
                    else if (r > 0)
                    {
                        TEXFBO &topPg = auxGuard.owned[grid.indexOf(c, r - 1)];
                        GLMeta::blitSource(topPg, SameScale);
                        GLMeta::blitRectangle(IntRect(0, topPg.height - 1, pw, 1), IntRect(0, 0, pw, 1));
                    }
                    else
                    {
                        GLMeta::blitSource(srcPg, SameScale);
                        GLMeta::blitRectangle(IntRect(0, 0, pw, 1), IntRect(0, 0, pw, 1));
                    }
                    GLMeta::blitEnd();

                    /* Bottom halo */
                    GLMeta::blitBegin(padded, false, SameScale);
                    if (sy + sh < ph)
                    {
                        GLMeta::blitSource(srcPg, SameScale);
                        GLMeta::blitRectangle(IntRect(0, sy + sh, pw, 1), IntRect(0, sh + 1, pw, 1));
                    }
                    else if (r + 1 < grid.rows)
                    {
                        TEXFBO &botPg = auxGuard.owned[grid.indexOf(c, r + 1)];
                        GLMeta::blitSource(botPg, SameScale);
                        GLMeta::blitRectangle(IntRect(0, 0, pw, 1), IntRect(0, sh + 1, pw, 1));
                    }
                    else
                    {
                        GLMeta::blitSource(srcPg, SameScale);
                        GLMeta::blitRectangle(IntRect(0, ph - 1, pw, 1), IntRect(0, sh + 1, pw, 1));
                    }
                    GLMeta::blitEnd();

                    quad.setTexPosRect(FloatRect(0, 1, (float)pw, (float)sh),
                                       FloatRect(0, (float)sy, (float)pw, (float)sh));
                    glState.viewport.pushSet(IntRect(0, 0, pw, ph));
                    TEX::bind(padded.tex);
                    FBO::bind(dstPg.fbo);
                    pass2.bind();
                    pass2.setTexSize(Vec2i(pw, sh + 2));
                    pass2.applyViewportProj();
                    quad.draw();
                    glState.viewport.pop();

                    shState->texPool().release(padded);
                }
            }
        }

        glState.blend.pop();

        p->addTaintedArea(this->rect());
        p->onModified();
        return;
    }

    // TODO: Is there some kind of blur radius that we need to handle for high-res mode?

    Quad &quad = shState->gpQuad();
    FloatRect rect(0, 0, width(), height());
    quad.setTexPosRect(rect, rect);
    
    TEXFBO auxTex = shState->texPool().request(width(), height());
    
    BlurShader &shader = shState->shaders().blur;
    BlurShader::HPass &pass1 = shader.pass1;
    BlurShader::VPass &pass2 = shader.pass2;
    
    glState.blend.pushSet(false);
    glState.viewport.pushSet(IntRect(0, 0, width(), height()));
    
    TEX::bind(p->gl.tex);
    FBO::bind(auxTex.fbo);
    
    pass1.bind();
    pass1.setTexSize(Vec2i(width(), height()));
    pass1.applyViewportProj();
    
    quad.draw();
    
    TEX::bind(auxTex.tex);
    p->bindFBO();
    
    pass2.bind();
    pass2.setTexSize(Vec2i(width(), height()));
    pass2.applyViewportProj();
    
    quad.draw();
    
    glState.viewport.pop();
    glState.blend.pop();
    
    shState->texPool().release(auxTex);
    
    p->addTaintedArea(this->rect());
    p->onModified();
}

void Bitmap::radialBlur(int angle, int divisions)
{
    guardDisposed();
    p->drawOwnHeld();
    
    GUARD_MEGA;
    GUARD_ANIMATED;
    
    if (hasHires()) {
        p->selfHires->radialBlur(angle, divisions);
        return;
    }

    angle     = clamp<int>(angle, 0, 359);
    divisions = clamp<int>(divisions, 2, 100);
    
    const int _width = width();
    const int _height = height();
    
    float angleStep = (float) angle / (divisions-1);
    float opacity   = 1.0f / divisions;
    float baseAngle = -((float) angle / 2);

    if (p->isPaged())
    {
        const BitmapPageGrid &grid = p->pageGrid;
        const int pageCount = grid.pageCount();
        TexPoolGuard newGuard;
        for (int i = 0; i < pageCount; ++i)
        {
            BitmapPageRect b = grid.pageBounds(i);
            newGuard.request(b.w, b.h);
        }

        glState.clearColor.pushSet(Vec4());
        for (int dIdx = 0; dIdx < pageCount; ++dIdx)
        {
            FBO::bind(newGuard.owned[dIdx].fbo);
            FBO::clear();
        }
        glState.clearColor.pop();

        ColorQuadArray qArray;
        qArray.resize(5);
        std::vector<Vertex> &vert = qArray.vertices;
        for (int k = 0; k < 4 * 5; ++k)
            vert[k].color = Vec4(1, 1, 1, opacity);

        auto drawBlurChunk = [&](const TEXFBO &tex, const FloatRect &texRect,
                                 int gx, int gy, int gw, int gh) {
            int q = 0;
            q += Quad::setTexPosRect(&vert[q * 4], texRect,
                                     FloatRect((float)gx, (float)gy, (float)gw, (float)gh));
            q += Quad::setTexPosRect(&vert[q * 4], texRect,
                                     FloatRect((float)gx, (float)-gy, (float)gw, (float)-gh));
            q += Quad::setTexPosRect(&vert[q * 4], texRect,
                                     FloatRect((float)gx, (float)(2 * _height - gy), (float)gw, (float)-gh));
            q += Quad::setTexPosRect(&vert[q * 4], texRect,
                                     FloatRect((float)-gx, (float)gy, (float)-gw, (float)gh));
            q += Quad::setTexPosRect(&vert[q * 4], texRect,
                                     FloatRect((float)(2 * _width - gx), (float)gy, (float)-gw, (float)gh));
            qArray.commit();

            glState.blendMode.pushSet(BlendAddition);
            SimpleMatrixShader &shader = shState->shaders().simpleMatrix;
            shader.bind();
            TEX::bind(tex.tex);
            shader.setTexSize(Vec2i(tex.width, tex.height));
            TEX::setSmooth(true);

            for (int dIdx = 0; dIdx < pageCount; ++dIdx)
            {
                BitmapPageRect db = grid.pageBounds(dIdx);
                FBO::bind(newGuard.owned[dIdx].fbo);
                glState.viewport.pushSet(IntRect(0, 0, db.w, db.h));
                shader.applyViewportProj();

                Transform trans;
                trans.setOrigin(Vec2(_width / 2.0f, _height / 2.0f));
                trans.setPosition(Vec2(_width / 2.0f - (float)db.x, _height / 2.0f - (float)db.y));

                for (int step = 0; step < divisions; ++step)
                {
                    trans.setRotation(baseAngle + step * angleStep);
                    shader.setMatrix(trans.getMatrix());
                    qArray.draw();
                }

                glState.viewport.pop();
            }

            TEX::setSmooth(false);
            glState.blendMode.pop();
        };

        for (int sIdx = 0; sIdx < pageCount; ++sIdx)
        {
            BitmapPageRect sb = grid.pageBounds(sIdx);
            std::function<void(int, int, int, int)> emitBlurSub = [&](int gx, int gy, int gw, int gh) {
                const bool touchesInternalPageEdge =
                    (gx > 0 && gx == sb.x) ||
                    (gx + gw < _width && gx + gw == sb.x + sb.w) ||
                    (gy > 0 && gy == sb.y) ||
                    (gy + gh < _height && gy + gh == sb.y + sb.h);

                if (!touchesInternalPageEdge)
                {
                    drawBlurChunk(p->pages[sIdx],
                                  FloatRect((float)(gx - sb.x), (float)(gy - sb.y), (float)gw, (float)gh),
                                  gx, gy, gw, gh);
                    return;
                }

                const int padL = (gx > 0) ? 1 : 0;
                const int padR = (gx + gw < _width) ? 1 : 0;
                const int padT = (gy > 0) ? 1 : 0;
                const int padB = (gy + gh < _height) ? 1 : 0;

                if (gw + padL + padR > grid.pageMax && gw > 1)
                {
                    int half = gw / 2;
                    emitBlurSub(gx, gy, half, gh);
                    emitBlurSub(gx + half, gy, gw - half, gh);
                    return;
                }
                if (gh + padT + padB > grid.pageMax && gh > 1)
                {
                    int half = gh / 2;
                    emitBlurSub(gx, gy, gw, half);
                    emitBlurSub(gx, gy + half, gw, gh - half);
                    return;
                }

                TexPoolGuard haloGuard;
                const int hx0 = gx - padL;
                const int hy0 = gy - padT;
                const int hw = gw + padL + padR;
                const int hh = gh + padT + padB;
                TEXFBO &halo = haloGuard.request(hw, hh);

                grid.forEachSlice(hx0, hy0, hw, hh, [&](const BitmapPageSlice &piece) {
                    IntRect srcSub(piece.localRect.x, piece.localRect.y,
                                   piece.localRect.w, piece.localRect.h);
                    IntRect dstSub(piece.globalRect.x - hx0, piece.globalRect.y - hy0,
                                   piece.globalRect.w, piece.globalRect.h);
                    GLMeta::blitBegin(halo, false, SameScale);
                    GLMeta::blitSource(p->pages[piece.pageIndex], SameScale);
                    GLMeta::blitRectangle(srcSub, dstSub, false);
                    GLMeta::blitEnd();
                });

                drawBlurChunk(halo,
                              FloatRect((float)padL, (float)padT, (float)gw, (float)gh),
                              gx, gy, gw, gh);
            };

            emitBlurSub(sb.x, sb.y, sb.w, sb.h);
        }

        std::swap(p->pages, newGuard.owned);
        p->addTaintedArea(rect());
        p->onModified();
        return;
    }
    
    ColorQuadArray qArray;
    qArray.resize(5);
    
    std::vector<Vertex> &vert = qArray.vertices;
    
    int i = 0;
    
    /* Center */
    FloatRect texRect(0, 0, _width, _height);
    FloatRect posRect(0, 0, _width, _height);
    
    i += Quad::setTexPosRect(&vert[i*4], texRect, posRect);
    
    /* Upper */
    posRect = FloatRect(0, 0, _width, -_height);
    
    i += Quad::setTexPosRect(&vert[i*4], texRect, posRect);
    
    /* Lower */
    posRect = FloatRect(0, _height*2, _width, -_height);
    
    i += Quad::setTexPosRect(&vert[i*4], texRect, posRect);
    
    /* Left */
    posRect = FloatRect(0, 0, -_width, _height);
    
    i += Quad::setTexPosRect(&vert[i*4], texRect, posRect);
    
    /* Right */
    posRect = FloatRect(_width*2, 0, -_width, _height);
    
    i += Quad::setTexPosRect(&vert[i*4], texRect, posRect);
    
    for (int i = 0; i < 4*5; ++i)
        vert[i].color = Vec4(1, 1, 1, opacity);
    
    qArray.commit();
    
    TEXFBO newTex = shState->texPool().request(_width, _height);
    
    FBO::bind(newTex.fbo);
    
    glState.clearColor.pushSet(Vec4());
    FBO::clear();
    
    Transform trans;
    trans.setOrigin(Vec2(_width / 2.0f, _height / 2.0f));
    trans.setPosition(Vec2(_width / 2.0f, _height / 2.0f));
    
    glState.blendMode.pushSet(BlendAddition);
    
    SimpleMatrixShader &shader = shState->shaders().simpleMatrix;
    shader.bind();
    
    p->bindTexture(shader, false);
    TEX::setSmooth(true);
    
    p->pushSetViewport(shader);
    
    for (int i = 0; i < divisions; ++i)
    {
        trans.setRotation(baseAngle + i*angleStep);
        shader.setMatrix(trans.getMatrix());
        qArray.draw();
    }
    
    p->popViewport();
    
    TEX::setSmooth(false);
    
    glState.blendMode.pop();
    glState.clearColor.pop();
    
    shState->texPool().release(p->gl);
    p->gl = newTex;
    
    p->addTaintedArea(rect());
    p->onModified();
}

void Bitmap::clear()
{
    guardDisposed();
    p->dropHeldText();
    /* Without a context, the clear leaves the texture as it is. */
    if (hasContext())
        p->dropHeldPixels();
    
    GUARD_ANIMATED;
    
    if (p->megaSurface)
    {
        SDL_FillRect(p->megaSurface, NULL, 0);
        return;
    }
    
    if (hasHires()) {
        p->selfHires->clear();
    }

    if (p->isPaged())
    {
        glState.clearColor.pushSet(Vec4());
        for (const TEXFBO &pg : p->pages)
        {
            FBO::bind(pg.fbo);
            FBO::clear();
        }
        glState.clearColor.pop();
    }
    else
    {
        p->bindFBO();
        
        glState.clearColor.pushSet(Vec4());
        
        FBO::clear();
        
        glState.clearColor.pop();
    }
    
    p->clearTaintedArea();
    
    p->onModified();
    p->blank = hasContext();
}

static uint32_t &getPixelAt(SDL_Surface *surf, SDL_PixelFormat *form, int x, int y)
{
    size_t offset = x*form->BytesPerPixel + y*surf->pitch;
    uint8_t *bytes = (uint8_t*) surf->pixels + offset;
    
    return *((uint32_t*) bytes);
}

/* RGB channels skip fully clear pixels. A block of only clear pixels keeps
 * their color. */
static Color averagePixels(const uint8_t *pixels, int width, const IntRect &block)
{
    double sum[4] = {};
    double clearSum[3] = {};
    int visible = 0;

    for (int y = block.y; y < block.y + block.h; ++y) {
        for (int x = block.x; x < block.x + block.w; ++x) {
            const uint8_t *pixel = pixels + ((size_t)y * width + x) * 4;
            double *rgbSum = pixel[3] ? sum : clearSum;
            for (int i = 0; i < 3; ++i)
                rgbSum[i] += pixel[i];
            sum[3] += pixel[3];
            visible += pixel[3] ? 1 : 0;
        }
    }

    const int total = block.w * block.h;
    const double *rgb = visible ? sum : clearSum;
    const int rgbCount = visible ? visible : total;
    return Color(rgb[0] / rgbCount, rgb[1] / rgbCount, rgb[2] / rgbCount, sum[3] / total);
}

/* The pixels of the src-sized picture that pixel x, y of the dst-sized one shows */
static IntRect blockAt(int x, int y, const Vec2i &dst, const Vec2i &src)
{
    const auto scaled = [](int pos, int to, int from) { return (int)((int64_t)pos * to / from); };
    const int left = scaled(x, src.x, dst.x);
    const int top = scaled(y, src.y, dst.y);
    return IntRect(left, top, std::max(1, scaled(x + 1, src.x, dst.x) - left),
                   std::max(1, scaled(y + 1, src.y, dst.y) - top));
}

static void resizePixels(const uint8_t *src, const Vec2i &srcSize, uint8_t *dst, const Vec2i &dstSize)
{
    for (int y = 0; y < dstSize.y; ++y) {
        for (int x = 0; x < dstSize.x; ++x) {
            const Color color = averagePixels(src, srcSize.x, blockAt(x, y, dstSize, srcSize));
            *dst++ = (uint8_t)lround(color.red);
            *dst++ = (uint8_t)lround(color.green);
            *dst++ = (uint8_t)lround(color.blue);
            *dst++ = (uint8_t)lround(color.alpha);
        }
    }
}

Color Bitmap::getPixel(int x, int y) const
{
    guardDisposed();
    
    /* bitmapGetPixel takes the graphics lock only for a bitmap that has no
     * copy of its pixels on the CPU. A bitmap that holds text gives none. */
    p->drawOwnHeldText();
    
    GUARD_ANIMATED;
    
    if (p->megaSurface)
    {
        if (x < 0 || y < 0 || x >= p->megaSurface->w || y >= p->megaSurface->h)
            return Vec4();
        
        uint32_t pixel = getPixelAt(p->megaSurface, p->format, x, y);
        return Color((pixel >> p->format->Rshift) & 0xFF,
                     (pixel >> p->format->Gshift) & 0xFF,
                     (pixel >> p->format->Bshift) & 0xFF,
                     (pixel >> p->format->Ashift) & 0xFF);
    }
    
    if (x < 0 || y < 0 || x >= width() || y >= height())
        return Vec4();

    if (hasHires()) {
        Debug() << "GAME BUG: Game is calling getPixel on low-res Bitmap; you may want to patch the game to improve graphics quality.";

        const Vec2i hiresSize(p->selfHires->width(), p->selfHires->height());
        const SDL_Surface *surf = p->selfHires->readSurface();
        return averagePixels((const uint8_t *)surf->pixels, hiresSize.x,
                             blockAt(x, y, Vec2i(width(), height()), hiresSize));
    }

    uint32_t pixel = getPixelAt(readSurface(), p->format, x, y);
    
    return Color((pixel >> p->format->Rshift) & 0xFF,
                 (pixel >> p->format->Gshift) & 0xFF,
                 (pixel >> p->format->Bshift) & 0xFF,
                 (pixel >> p->format->Ashift) & 0xFF);
}

void Bitmap::setPixel(int x, int y, const Color &color)
{
    guardDisposed();
    p->drawOwnHeldText();
    
    GUARD_ANIMATED;
    
    if (p->megaSurface)
    {
        if (x < 0 || y < 0 || x >= p->megaSurface->w || y >= p->megaSurface->h)
            return;
        
        uint32_t &surfPixel = getPixelAt(p->megaSurface, p->format, x, y);
        surfPixel = SDL_MapRGBA(p->format,
            (uint8_t)clamp<double>(color.red,   0, 255),
            (uint8_t)clamp<double>(color.green, 0, 255),
            (uint8_t)clamp<double>(color.blue,  0, 255),
            (uint8_t)clamp<double>(color.alpha, 0, 255));
        return;
    }
    
    if (x < 0 || y < 0 || x >= width() || y >= height())
        return;

    if (hasHires()) {
        Debug() << "GAME BUG: Game is calling setPixel on low-res Bitmap; you may want to patch the game to improve graphics quality.";

        const IntRect block = blockAt(x, y, Vec2i(width(), height()),
                                      Vec2i(p->selfHires->width(), p->selfHires->height()));
        for (int thisX = block.x; thisX < block.x + block.w; thisX++) {
            for (int thisY = block.y; thisY < block.y + block.h; thisY++) {
                p->selfHires->setPixel(thisX, thisY, color);
            }
        }
    }

    uint8_t pixel[] =
    {
        (uint8_t) clamp<double>(color.red,   0, 255),
        (uint8_t) clamp<double>(color.green, 0, 255),
        (uint8_t) clamp<double>(color.blue,  0, 255),
        (uint8_t) clamp<double>(color.alpha, 0, 255)
    };

    if (!p->holdPixel(x, y))
    {
        p->uploadHeldPixels();

        if (p->isPaged())
        {
            int idx = p->pageGrid.pageIndexAt(x, y);
            BitmapPageRect b = p->pageGrid.pageBounds(idx);
            TEX::bind(p->pages[idx].tex);
            TEX::uploadSubImage(x - b.x, y - b.y, 1, 1, &pixel, GL_RGBA);
        }
        else
        {
            TEX::bind(p->gl.tex);
            TEX::uploadSubImage(x, y, 1, 1, &pixel, GL_RGBA);
        }
    }
    
    p->addTaintedArea(IntRect(x, y, 1, 1));
    
    /* Setting just a single pixel is no reason to throw away the
     * whole cached surface; we can just apply the same change */
    
    if (p->surface)
    {
        uint32_t &surfPixel = getPixelAt(p->surface, p->format, x, y);
        surfPixel = SDL_MapRGBA(p->format, pixel[0], pixel[1], pixel[2], pixel[3]);
    }
    
    p->onModified(false);
}

bool Bitmap::getRaw(void *output, int output_size) const
{
    if (output_size != width()*height()*4) return false;
    
    guardDisposed();
    p->drawOwnHeld();
    
    if (!p->animation.enabled && hasHires()) {
        const Vec2i hiresSize(p->selfHires->width(), p->selfHires->height());
        if (hiresSize == Vec2i(width(), height()))
            return p->selfHires->getRaw(output, output_size);

        Debug() << "GAME BUG: Game is calling getRaw on low-res Bitmap; you may want to patch the game to improve graphics quality.";
        const SDL_Surface *surf = p->selfHires->readSurface();
        resizePixels((const uint8_t *)surf->pixels, hiresSize, (uint8_t *)output, Vec2i(width(), height()));
        return true;
    }

    if (!p->animation.enabled && (p->surface || p->megaSurface)) {
        void *src = (p->megaSurface) ? p->megaSurface->pixels : p->surface->pixels;
        memcpy(output, src, output_size);
    }
    else {
        p->readPixels(output);
    }
    return true;
}

void Bitmap::replaceRaw(void *pixel_data, int size)
{
    guardDisposed();
    p->drawOwnHeld();
    
    GUARD_MEGA;
    
    int w = width();
    int h = height();
    int requiredsize = w*h*4;
    
    if (size != w*h*4)
        throw Exception(Exception::MKXPError, "Replacement bitmap data is not large enough (given %i bytes, need %i)", size, requiredsize);

    if (hasHires()) {
        const Vec2i hiresSize(p->selfHires->width(), p->selfHires->height());
        if (hiresSize == Vec2i(w, h)) {
            p->selfHires->replaceRaw(pixel_data, size);
        }
        else {
            Debug() << "GAME BUG: Game is calling replaceRaw on low-res Bitmap; you may want to patch the game to improve graphics quality.";
            std::vector<uint8_t> scaled((size_t)hiresSize.x * hiresSize.y * 4);
            resizePixels((const uint8_t *)pixel_data, Vec2i(w, h), scaled.data(), hiresSize);
            p->selfHires->replaceRaw(scaled.data(), (int)scaled.size());
        }
    }

    if (p->isPaged())
    {
        for (int i = 0; i < p->pageGrid.pageCount(); ++i)
        {
            BitmapPageRect b = p->pageGrid.pageBounds(i);
            TEX::bind(p->pages[i].tex);
            if (p->pageGrid.cols == 1)
            {
                const uint8_t *src = (const uint8_t *)pixel_data + (size_t)b.y * w * 4;
                TEX::uploadImage(b.w, b.h, src, GL_RGBA);
            }
            else if (::gl.unpack_subimage)
            {
                ::gl.PixelStorei(GL_UNPACK_ROW_LENGTH, w);
                ::gl.PixelStorei(GL_UNPACK_SKIP_PIXELS, b.x);
                ::gl.PixelStorei(GL_UNPACK_SKIP_ROWS, b.y);
                TEX::uploadSubImage(0, 0, b.w, b.h, pixel_data, GL_RGBA);
                GLMeta::subRectImageEnd();
            }
            else
            {
                std::vector<uint8_t> tmp((size_t)b.w * b.h * 4);
                for (int r = 0; r < b.h; ++r)
                {
                    const uint8_t *srcRow = (const uint8_t *)pixel_data
                        + ((size_t)(b.y + r) * w + b.x) * 4;
                    memcpy(tmp.data() + (size_t)r * b.w * 4, srcRow, (size_t)b.w * 4);
                }
                TEX::uploadImage(b.w, b.h, tmp.data(), GL_RGBA);
            }
        }
    }
    else
    {
        TEX::bind(getGLTypes().tex);
        TEX::uploadImage(w, h, pixel_data, GL_RGBA);
    }
    
    taintArea(IntRect(0,0,w,h));
    p->onModified();
}

void Bitmap::uploadCPURect(int x, int y, int w, int h)
{
    guardDisposed();
    p->drawOwnHeld();

    /* Mega surfaces have no GPU texture; painting on them is valid
     * but there's nothing to sync. Callers that hold a mega-surface
     * handle directly use the CPU pixels for CPU blits only. */
    if (p->megaSurface)
        return;

    /* Animated bitmaps multiplex multiple textures through
     * getGLTypes(); we have no current use-case for CPU-painting
     * into an animation frame's shadow, and the sync semantics are
     * unclear. Bail loudly rather than silently write into the
     * wrong frame. */
    GUARD_ANIMATED;

    if (hasHires()) {
        if (p->selfHires->width() == width() && p->selfHires->height() == height()) {
            p->selfHires->uploadCPURect(x, y, w, h);
            taintArea(IntRect(x, y, w, h));
            p->onModified(false);
        }
        else if (p->surface) {
            replaceRaw(p->surface->pixels, width() * height() * 4);
        }
        return;
    }

    /* The source of truth is the CPU shadow surface. If no caller
     * has triggered its allocation yet (via getPixel / loadSurface() /
     * similar), there's nothing to upload. This should not happen
     * in practice for the paint-then-commit use-case, because the
     * caller must have already obtained the surface pointer to
     * write into it. */
    if (!p->surface)
        return;

    int bw = p->surface->w;
    int bh = p->surface->h;

    /* Clamp to the surface bounds. A caller who over-reports the
     * dirty rect should not cause a GL error or an out-of-bounds
     * pixel read, just a (slightly) larger upload than needed. */
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x >= bw || y >= bh || w <= 0 || h <= 0)
        return;
    if (x + w > bw) w = bw - x;
    if (y + h > bh) h = bh - y;

    p->uploadSurfaceRect(p->surface, IntRect(x, y, w, h));
    if (!hasContext())
        p->surfaceDiffers = true;

    taintArea(IntRect(x, y, w, h));

    /* Preserve the shadow surface. This is the whole point of this
     * method: the next frame's caller can paint directly into the
     * same p->surface without the engine first doing a full-texture
     * glReadPixels to re-materialize it. Contrast with replaceRaw,
     * which calls onModified(true) and forces exactly that round-
     * trip every frame. */
    p->onModified(false);
}

void Bitmap::saveToFile(const char *filename)
{
    guardDisposed();
    p->drawOwnHeld();
    
    SDL_Surface *surf = SDL_CreateRGBSurface(0, width(), height(),p->format->BitsPerPixel, p->format->Rmask,p->format->Gmask,p->format->Bmask,p->format->Amask);
    
    if (!surf)
        throw Exception(Exception::SDLError, "Failed to prepare bitmap for saving: %s", SDL_GetError());
    
    getRaw(surf->pixels, surf->w * surf->h * 4);
    
    // Try and determine the intended image format from the filename extension
    const char *period = strrchr(filename, '.');
    int filetype = 0;
    if (period) {
        period++;
        std::string ext;
        for (int i = 0; i < (int)strlen(period); i++) {
            ext += tolower(period[i]);
        }
        
        if (!ext.compare("png")) {
            filetype = 1;
        }
        else if (!ext.compare("jpg") || !ext.compare("jpeg")) {
            filetype = 2;
        }
    }
    
    std::string fn_normalized = shState->fileSystem().normalize(filename, 1, 1);
    int rc;
    switch (filetype) {
        case 2:
            rc = IMG_SaveJPG(surf, fn_normalized.c_str(), 90);
            break;
        case 1:
            rc = IMG_SavePNG(surf, fn_normalized.c_str());
            break;
        case 0: default:
            rc = SDL_SaveBMP(surf, fn_normalized.c_str());
            break;
    }
    
    SDL_FreeSurface(surf);
    
    if (rc) throw Exception(Exception::SDLError, "%s", SDL_GetError());
}

void Bitmap::hueChange(int hue)
{
    guardDisposed();
    p->drawOwnHeld();
    
    GUARD_MEGA;
    GUARD_ANIMATED;
    
    if (hasHires()) {
        p->selfHires->hueChange(hue);
        return;
    }

    if ((hue % 360) == 0)
        return;

    if (p->isPaged())
    {
        TexPoolGuard newGuard;
        for (int i = 0; i < p->pageGrid.pageCount(); ++i)
        {
            BitmapPageRect b = p->pageGrid.pageBounds(i);
            newGuard.request(b.w, b.h);
        }

        HueShader &shader = shState->shaders().hue;
        shader.bind();
        shader.setHueAdjust(wrapRange(hue, 0, 359) / 360.0f);

        Quad &quad = shState->gpQuad();
        quad.setColor(Vec4(1, 1, 1, 1));

        for (int i = 0; i < p->pageGrid.pageCount(); ++i)
        {
            BitmapPageRect b = p->pageGrid.pageBounds(i);
            FloatRect texRect(0, 0, (float)b.w, (float)b.h);
            quad.setTexPosRect(texRect, texRect);

            FBO::bind(newGuard.owned[i].fbo);
            glState.viewport.pushSet(IntRect(0, 0, b.w, b.h));
            shader.applyViewportProj();
            p->bindPageTex(i, shader);
            p->blitQuad(quad);
            glState.viewport.pop();
        }

        TEX::unbind();
        std::swap(p->pages, newGuard.owned);
        p->onModified();
        return;
    }
    
    TEXFBO newTex = shState->texPool().request(width(), height());
    
    FloatRect texRect(rect());
    
    Quad &quad = shState->gpQuad();
    quad.setTexPosRect(texRect, texRect);
    quad.setColor(Vec4(1, 1, 1, 1));
    
    HueShader &shader = shState->shaders().hue;
    shader.bind();
    /* Shader expects normalized value */
    shader.setHueAdjust(wrapRange(hue, 0, 359) / 360.0f);
    
    FBO::bind(newTex.fbo);
    p->pushSetViewport(shader);
    p->bindTexture(shader, false);
    
    p->blitQuad(quad);
    
    p->popViewport();
    
    TEX::unbind();
    
    shState->texPool().release(p->gl);
    p->gl = newTex;
    
    p->onModified();
}

void Bitmap::drawText(int x, int y,
                      int width, int height,
                      const char *str, int align)
{
    drawText(IntRect(x, y, width, height), str, align);
}

static std::string fixupString(const char *str)
{
    std::string s(str);
    
    /* RMXP actually draws LF as a "missing gylph" box,
     * but since we might have accidentally converted CRs
     * to LFs when editing scripts on a Unix OS, treat them
     * as white space too */
    for (size_t i = 0; i < s.size(); ++i)
        if (s[i] == '\r' || s[i] == '\n')
            s[i] = ' ';
    
    return s;
}

static void applyShadow(SDL_Surface *&in, const SDL_PixelFormat &fm, const SDL_Color &c, int offset)
{
    SDL_Surface *out = SDL_CreateRGBSurface
    (0, in->w+offset, in->h+offset, fm.BitsPerPixel, fm.Rmask, fm.Gmask, fm.Bmask, fm.Amask);
    
    float fr = c.r / 255.0f;
    float fg = c.g / 255.0f;
    float fb = c.b / 255.0f;
    
    /* We allocate an output surface one pixel wider and higher than the input,
     * (implicitly) blit a copy of the input with RGB values set to black into
     * it with x/y offset by 1, then blend the input surface over it at origin
     * (0,0) using the bitmap blit equation (see shader/bitmapBlit.frag) */
    
    for (int y = 0; y < in->h+offset; ++y)
        for (int x = 0; x < in->w+offset; ++x)
        {
            /* src: input pixel, shd: shadow pixel */
            uint32_t src = 0, shd = 0;
            
            /* Output pixel location */
            uint32_t *outP = ((uint32_t*) ((uint8_t*) out->pixels + y*out->pitch)) + x;
            
            if (y < in->h && x < in->w)
                src = ((uint32_t*) ((uint8_t*) in->pixels + y*in->pitch))[x];
            
            if (y >= offset && x >= offset)
                shd = ((uint32_t*) ((uint8_t*) in->pixels + (y-offset)*in->pitch))[x-offset];
            
            /* Set shadow pixel RGB values to 0 (black) */
            shd &= fm.Amask;
            
            if (x < offset || y < offset)
            {
                *outP = src;
                continue;
            }
            
            if (x >= in->w || y >= in->h)
            {
                *outP = shd;
                continue;
            }
            
            /* Input and shadow alpha values */
            uint8_t srcA, shdA;
            srcA = (src & fm.Amask) >> fm.Ashift;
            shdA = (shd & fm.Amask) >> fm.Ashift;
            
            if (srcA == 255 || shdA == 0)
            {
                *outP = src;
                continue;
            }
            
            if (srcA == 0 && shdA == 0)
            {
                *outP = 0;
                continue;
            }
            
            float fSrcA = srcA / 255.0f;
            float fShdA = shdA / 255.0f;
            
            /* Because opacity == 1, co1 == fSrcA */
            float co2 = fShdA * (1.0f - fSrcA);
            /* Result alpha */
            float fa = fSrcA + co2;
            /* Temp value to simplify arithmetic below */
            float co3 = fSrcA / fa;
            
            /* Result colors */
            uint8_t r, g, b, a;
            
            r = clamp<float>(fr * co3, 0, 1) * 255.0f;
            g = clamp<float>(fg * co3, 0, 1) * 255.0f;
            b = clamp<float>(fb * co3, 0, 1) * 255.0f;
            a = clamp<float>(fa, 0, 1) * 255.0f;
            
            *outP = SDL_MapRGBA(&fm, r, g, b, a);
        }
    
    /* Store new surface in the input pointer */
    SDL_FreeSurface(in);
    in = out;
}

/* An implementation of the bitmap blit equation (see shader/bitmapBlit.frag),
 * modified for combining text with its outline. */
static inline void blendText(SDL_Surface *txtSrf, const SDL_Rect &inRect, const SDL_Color &inColor,
                           SDL_Surface *outSrf, const SDL_Rect &outRect, const SDL_Color &outColor, bool hasShadow)
{
    size_t offset = (inRect.x * txtSrf->format->BytesPerPixel) + (inRect.y * txtSrf->pitch);
    uint8_t *txtStart = (uint8_t*)txtSrf->pixels + offset;
    offset = (outRect.x * outSrf->format->BytesPerPixel) + (outRect.y * outSrf->pitch);
    uint8_t *outStart = (uint8_t*)outSrf->pixels + offset;
    
    // SDL_TTF sets every pixel to the same RGB value and just adjusts the alpha
    float txtR = inColor.r;
    float txtG = inColor.g;
    float txtB = inColor.b;
    float outR = outColor.r;
    float outG = outColor.g;
    float outB = outColor.b;
    
    /* SDL_ttf blends the glyphs together, which causes overlapping
     * transparent pixels to get too opaque. RGSS probably does it, too,
     * and you'd probably have to zoom in to see it, but if you do see it
     * then it looks kind of ugly so we'll fix it.
     * I don't know if it can actually happen for non-outline text,
     * but we'll handle it, too, just in case.
     * We don't do it for non-outline text if there's a shadow, because I'm not sure how to do this workaround with shadows. */
    uint32_t fullTxtPixel = SDL_MapRGBA(outSrf->format, inColor.r, inColor.g, inColor.b, inColor.a);
    uint32_t fullOutPixel = SDL_MapRGBA(outSrf->format, outColor.r, outColor.g, outColor.b, outColor.a);
    
    for (int i=0; i < inRect.h; ++i)
    {
        uint32_t *txtPixel = (uint32_t*)(txtStart + i*txtSrf->pitch);
        uint32_t *outPixel = (uint32_t*)(outStart + i*outSrf->pitch);
        for (int j=0; j < inRect.w; ++j)
        {
            uint8_t txtA = (*txtPixel >> txtSrf->format->Ashift) & 0xFF;
            uint8_t outA = (*outPixel >> outSrf->format->Ashift) & 0xFF;
            
            if (txtA >= inColor.a)
            {
                if (hasShadow)
                {
                    *outPixel = *txtPixel;
                }
                else
                {
                    *outPixel = fullTxtPixel;
                }
            } else if (outA == 0) {
                *outPixel = *txtPixel;
            } else if (txtA != 0) {
                /* Use the full text opacity instead of 255. */
                int32_t co1 = (int)txtA * inColor.a;
                int32_t co2 = (int)std::min(outA, outColor.a) * (inColor.a - txtA);
                
                /* Result alpha */
                int32_t fa = co1 + co2;
                
                /* Result colors */
                uint8_t r, g, b, a;
                
                float faInv = 1.0f / fa;
                float co3 = co1 * faInv;
                float co4 = co2 * faInv;

                if (hasShadow)
                {
                    txtR = (*txtPixel >> txtSrf->format->Rshift) & 0xFF;
                    txtG = (*txtPixel >> txtSrf->format->Gshift) & 0xFF;
                    txtB = (*txtPixel >> txtSrf->format->Bshift) & 0xFF;
                }

                // Adding a small number to combat floating point errors.
                r = std::min<int>((txtR * co3 + outR * co4) + 0.001f, 255);
                g = std::min<int>((txtG * co3 + outG * co4) + 0.001f, 255);
                b = std::min<int>((txtB * co3 + outB * co4) + 0.001f, 255);
                
                /* RGSS seems to not round, but our blit shader seemingly does. */
                a = fa / inColor.a;
                
                *outPixel = SDL_MapRGBA(outSrf->format, r, g, b, a);
            } else if (outA > outColor.a) {
                /* SDL_ttf blends the glyphs together, which causes overlapping
                 * transparent pixels to get too opaque. */
                *outPixel = fullOutPixel;
            }
            
            ++txtPixel;
            ++outPixel;
        }
    }
}

void Bitmap::drawText(const IntRect &rect, const char *str, int align)
{
    guardDisposed();
    
    GUARD_MEGA;
    GUARD_ANIMATED;
    
    // RGSS doesn't let you draw text backwards
    if (rect.w <= 0 || rect.h <= 0 || rect.x >= width() || rect.y >= height() ||
        rect.w < -rect.x || rect.h < -rect.y)
        return;
    
    if (hasHires()) {
        p->selfHires->guardDisposed();
        p->selfHires->setFont(getFont());

        int rectX = rect.x * p->selfHires->width() / width();
        int rectY = rect.y * p->selfHires->height() / height();
        int rectWidth = rect.w * p->selfHires->width() / width();
        int rectHeight = rect.h * p->selfHires->height() / height();

        p->selfHires->drawText(IntRect(rectX, rectY, rectWidth, rectHeight), str, align);

        return;
    }

    std::string fixed = fixupString(str);
    str = fixed.c_str();
    
    if (*str == '\0')
        return;
    
    if (str[0] == ' ' && str[1] == '\0')
        return;
    
    TTF_Font *sdlFont = p->font->getSdlFont(0);
    const Color &fontColor = p->font->getColor();
    const Color &outColor = p->font->getOutColor();
    
    SDL_Color c = fontColor.toSDLColor();
    
    if (c.a == 0)
        return;
    
    // RGSS crops the the text slightly if there's an outline
    int scaledOutlineSize = 0;
    SDL_Color co;
    if (p->font->getOutline()) {
        // Handle high-res for outline.
        if (p->selfLores) {
            scaledOutlineSize = OUTLINE_SIZE * width() / p->selfLores->width();
        } else {
            scaledOutlineSize = OUTLINE_SIZE;
        }
        
        /* RGSS's outline is drawn by blitting a complete set of text four times, offset diagonally.
         * However, this looks very ugly in hires mode, so instead we'll fake the effect by
         * precomputing the final outline and text colors. */
        co = outColor.toSDLColor();

        if (c.a != 255) {
            Debug() << "BUG: Bitmap drawText with outline and translucent text is broken";
        }

        if (c.a != 255 || co.a != 255) {
            /* Step 1: Compute the outline alpha by layering it onto itself */
            uint8_t out_alpha = ((int)co.a * (int)c.a) / 255;
            
            int co1 = out_alpha * 255;
            int co2 = out_alpha * (255 - out_alpha);
            int fa = co1 + co2;
            co.a = (fa + 1 + (fa >> 8)) >> 8;
            /* Use this instead if we decide we want to round 
             * RGSS seems to not round, but our blit shader seemingly does. */
            //co.a = (fa + 128 + ((fa + 128) >> 8)) >> 8;
            
            if (c.a != 255) {
                /* Step 2: Compute the opacity of the outline that would have been drawn behind the text.
                 * In RGSS, there's a 1 pixel wide region at the edge of the text that only has
                 * 2 layers of outline instead of the 4 layers that's behind most of the text,
                 * which combined with the outlines having less opaque corners from how they're drawn
                 * slightly affects the appearance of the text. We can't replicate this in a way that
                 * looks nice in hires mode, however, this will have to be good enough. */
                uint8_t out_alpha_full = co.a; // compute outline alpha - 4 layers
                for (int i = 0; i < 2; ++i) {
                    int co1 = out_alpha * 255;
                    int co2 = out_alpha_full * (255 - out_alpha);
                    int fa = co1 + co2;
                    out_alpha_full = (fa + 1 + (fa >> 8)) >> 8;
                    /* Use this instead if we decide we want to round 
                     * RGSS seems to not round, but our blit shader seemingly does. */
                    //out_alpha_full = (fa + 128 + ((fa + 128) >> 8)) >> 8;
                }
                
                /* Step 3: Calculate the text color using out_alpha_full in place of co.a. */
                int co1 = c.a * 255;
                int co2 = out_alpha_full * (255 - c.a);
                int fa = co1 + co2;
                
                float faInv = 1.0f / fa;
                float co3 = co1 * faInv;
                float co4 = co2 * faInv;
                // Adding a small number to combat floating point errors.
                c.r = std::min<int>((c.r * co3 + co.r * co4) + 0.001f, 255);
                c.g = std::min<int>((c.g * co3 + co.g * co4) + 0.001f, 255);
                c.b = std::min<int>((c.b * co3 + co.g * co4) + 0.001f, 255);
                
                c.a = (fa + 1 + (fa >> 8)) >> 8;
                /* Use this instead if we decide we want to round 
                 * RGSS seems to not round, but our blit shader seemingly does. */
                //c.a = (fa + 128 + ((fa + 128) >> 8)) >> 8;
            }
        }
    }
    int doubleOutlineSize = scaledOutlineSize * 2;
    
    // Use the output of textSize to determine squeezing, since textSize tends to be used to determine
    // rect dimensions.
    // Also use it to determine position, because freetype sometimes treats the last character as
    // being a pixel wider than it should be, and which textSize is currently set to compensate for.
    int alignmentWidth, alignmentHeight;
    {
        const IntRect &text_size = textSize(str);
        alignmentWidth = text_size.w;
        alignmentHeight = text_size.h;
        
        if (!alignmentWidth)
            return;
    }
    
    // Trim the text to only fill double the rect width
    int charLimit = 0;
    float squeezeLimit = 0.5f;
    if (TTF_MeasureUTF8(sdlFont, str, std::min(width() - rect.x, rect.w) / squeezeLimit, nullptr, &charLimit) == 0)
    {
        if (charLimit != fixed.size())
        {
            /* TTF_MeasureUTF8 returns the charLimit in codepoints, not bytes,
             * so we have to calculate where that limit is ourselves.
             * Grabbing a few codepoints past the limit in case the next
             * character is a multi codepoint character.*/
            charLimit += 4;
            for(std::string::iterator it=fixed.begin(); it!=fixed.end() && *it != '\0'; ++it)
            {
                /* The first byte of a multibyte character starts with the first
                 * two bits set to 11, with subsequent bytes starting with 10.
                 * Single byte characters start with 0.*/
                if ((*it & 0xC0) != 0x80)
                {
                    if (charLimit-- == 0)
                    {
                        *it = '\0';
                        break;
                    }
                }
            }
        }
    }
    
    SDL_Surface *txtSurf;
    
    if (p->font->isSolid())
        txtSurf = TTF_RenderUTF8_Solid(sdlFont, str, c);
    else
        txtSurf = TTF_RenderUTF8_Blended(sdlFont, str, c);
    
    if (!txtSurf)
        throw Exception(Exception::SDLError, "Error creating text: %s",
                        SDL_GetError());
    
    p->ensureFormat(txtSurf, SDL_PIXELFORMAT_ABGR8888);
    
    if (p->font->getShadow())
    {
        int scaledShadowSize = 1;
        if (p->selfLores) {
            scaledShadowSize = scaledShadowSize * width() / p->selfLores->width();
        }

        applyShadow(txtSurf, *p->format, c, scaledShadowSize);
    }
    
    int alignX = rect.x;
    
    switch (align)
    {
        default:
        case Left :
            break;
            
        case Center :
            // Yes, half of the outline size.
            alignX += (rect.w - (alignmentWidth + scaledOutlineSize)) / 2;
            break;
            
        case Right :
            // I don't know why it's double the outline size, but it is.
            alignX += rect.w - alignmentWidth - doubleOutlineSize;
            break;
    }
    
    if (alignX < rect.x)
        alignX = rect.x;
    
    int alignY = rect.y + ((rect.h - alignmentHeight) / 2) - scaledOutlineSize;
    
    alignY = std::max(alignY, rect.y);
    
    /* FIXME: RGSS begins squeezing the text before it fills the rect.
     * While this is extremely undesirable, a number of games will understandably
     * have made the rects bigger to compensate, so we should probably match it */
    float squeeze = (float) rect.w / alignmentWidth;
    
    squeeze = clamp(squeeze, squeezeLimit, 1.0f);

    if (scaledOutlineSize)
    {
        SDL_Surface *outline;
        TTF_Font *sdlOutline;
        try {
            sdlOutline = p->font->getSdlFont(scaledOutlineSize);
        } catch (const Exception &e) {
            SDL_FreeSurface(txtSurf);
            throw e;
        }
        if (p->font->isSolid())
            outline = TTF_RenderUTF8_Solid(sdlOutline, str, co);
        else
            outline = TTF_RenderUTF8_Blended(sdlOutline, str, co);
        
        if (!outline) {
            SDL_FreeSurface(txtSurf);
            throw Exception(Exception::SDLError, "Error creating text outline: %s",
                            SDL_GetError());
        }
        
        p->ensureFormat(outline, SDL_PIXELFORMAT_ABGR8888);

        // Enterbrain's runtime crops the top row and left column of the text
        // when blitting it onto the outline. We allow the user to optionally
        // disable this cropping, since it's arguably quite ugly.
        int outlineCropUndo = shState->config().fontOutlineCrop ? 0 : scaledOutlineSize;

        /* outline should always be at least doubleOutlineSize bigger than txtSurf,
         * but we may as well validate it here anyway. */
        SDL_Rect inRect = {scaledOutlineSize - outlineCropUndo, scaledOutlineSize - outlineCropUndo,
                           std::min<int>({(int)(rect.w / squeeze) - doubleOutlineSize,
                                          txtSurf->w - scaledOutlineSize,
                                          outline->w - doubleOutlineSize
                                         }) + outlineCropUndo,
                           std::min<int>({rect.h - doubleOutlineSize,
                                          txtSurf->h - scaledOutlineSize,
                                          outline->h - doubleOutlineSize
                                         }) + outlineCropUndo};
        SDL_Rect outRect = {doubleOutlineSize - outlineCropUndo, doubleOutlineSize - outlineCropUndo, 0, 0};
        
        blendText(txtSurf, inRect, c, outline, outRect, co, p->font->getShadow());
        SDL_FreeSurface(txtSurf);
        txtSurf = outline;
    }
    
    IntRect destRect(alignX, alignY,
                    std::min(rect.w, (int)(txtSurf->w * squeeze)),
                    std::min(rect.h, txtSurf->h));
    
    destRect.w = std::min(destRect.w, width() - destRect.x);
    destRect.h = std::min(destRect.h, height() - destRect.y);
    
    IntRect sourceRect(scaledOutlineSize, scaledOutlineSize, destRect.w / squeeze, destRect.h);
    
    Bitmap txtBitmap(txtSurf, nullptr, true);
    bool smooth = squeeze != 1.0f;
    
    p->uploadHeldPixels();

    if (!smooth && p->holdText(txtSurf, sourceRect, destRect))
        return;
    
    if (p->touchesTaintedArea(destRect))
        p->drawOwnHeldText();
    
    stretchBlt(destRect, txtBitmap, sourceRect, 255, smooth, nullptr);
}

/* http://www.lemoda.net/c/utf8-to-ucs2/index.html */
static uint16_t utf8_to_ucs2(const char *_input,
                             const char **end_ptr)
{
    const unsigned char *input =
    reinterpret_cast<const unsigned char*>(_input);
    *end_ptr = _input;
    
    if (input[0] == 0)
        return -1;
    
    if (input[0] < 0x80)
    {
        *end_ptr = _input + 1;
        
        return input[0];
    }
    
    if ((input[0] & 0xE0) == 0xE0)
    {
        if (input[1] == 0 || input[2] == 0)
            return -1;
        
        *end_ptr = _input + 3;
        
        return (input[0] & 0x0F)<<12 |
        (input[1] & 0x3F)<<6  |
        (input[2] & 0x3F);
    }
    
    if ((input[0] & 0xC0) == 0xC0)
    {
        if (input[1] == 0)
            return -1;
        
        *end_ptr = _input + 2;
        
        return (input[0] & 0x1F)<<6  |
        (input[1] & 0x3F);
    }
    
    return -1;
}

IntRect Bitmap::textSize(const char *str)
{
    guardDisposed();
    
    GUARD_MEGA;
    GUARD_ANIMATED;
    
    // TODO: High-res Bitmap textSize not implemented, but I think it's the same as low-res?
    // Need to double-check this.

    TTF_Font *sdlFont = p->font->getSdlFont(0);
    
    // freetype sometimes treats the last character of the string as being
    // a pixel wider than it should be. Adding a space at the end and then
    // removing it's width should make character-by-character text
    // more accurate.
    std::string fixed = fixupString(str) + " ";
    
    int w, h;
    TTF_SizeUTF8(sdlFont, fixed.c_str(), &w, &h);
    
    int ws;
    TTF_SizeUTF8(sdlFont, " ", &ws, 0);
    w -= ws;
    
    /* If str is one character long, *endPtr == 0 */
    const char *endPtr;
    uint16_t ucs2 = utf8_to_ucs2(str, &endPtr);
    
    /* For cursive characters, returning the advance
     * as width yields better results */
    if (p->font->getItalic() && *endPtr == '\0')
        TTF_GlyphMetrics(sdlFont, ucs2, 0, 0, 0, 0, &w);

	if (shState->config().fontHeightReporting == 0) {
		if(!w) {
			h = 0;
		} else {
			/* RGSS normalizes the reported heights.
			 * Use abs(ascent) + abs(descent) instead of TTF_FontHeight
			 * to handle fonts with buggy positive descender values
			 * (e.g. hhea.descent = +512 instead of -512), where
			 * TTF_FontHeight (ascent - descent) gives half the correct value. */
			h = abs(TTF_FontAscent(sdlFont)) + abs(TTF_FontDescent(sdlFont));
		}
	}
    
    return IntRect(0, 0, w, h);
}

DEF_ATTR_RD_SIMPLE(Bitmap, Font, Font&, *p->font)

void Bitmap::setFont(Font &value)
{
    *p->font = value;
}

void Bitmap::setInitFont(Font *value)
{
    if (value != &shState->defaultFont()) {
        if (p->selfLores)
            value->setHiresMult((float)width() / (float)p->selfLores->width());
        else
            value->setHiresMult(1.0f);
    }

    p->font = value;
}

TEXFBO &Bitmap::getGLTypes() const
{
    return p->getGLTypes();
}

bool Bitmap::isPaged() const
{
    guardDisposed();
    return p->isPaged();
}

const BitmapPageGrid &Bitmap::pageGrid() const
{
    guardDisposed();
    return p->pageGrid;
}

TEXFBO &Bitmap::pageAt(int index) const
{
    guardDisposed();
    return p->pages[index];
}

void Bitmap::bindPageTex(int pageIndex, ShaderBase &shader) const
{
    guardDisposed();
    p->bindPageTex(pageIndex, shader);
}

void Bitmap::copyPagedRectToFBO(TEXFBO &dst, int srcX, int srcY, int srcW, int srcH) const
{
    guardDisposed();
    if (!p->isPaged() || srcW <= 0 || srcH <= 0)
        return;

    FBO::bind(dst.fbo);
    glState.viewport.pushSet(IntRect(0, 0, srcW, srcH));
    glState.scissorTest.pushSet(false);
    glState.blend.pushSet(false);

    SimpleShader &sh = shState->shaders().simple;
    sh.bind();
    sh.applyViewportProj();
    sh.setTranslation(Vec2i(0, 0));

    Quad &q = shState->gpQuad();
    p->pageGrid.forEachSlice(srcX, srcY, srcW, srcH, [&](const BitmapPageSlice &piece) {
        bindPageTex(piece.pageIndex, sh);
        FloatRect texRect((float)piece.localRect.x, (float)piece.localRect.y,
                          (float)piece.localRect.w, (float)piece.localRect.h);
        FloatRect posRect((float)(piece.globalRect.x - srcX),
                          (float)(piece.globalRect.y - srcY),
                          (float)piece.globalRect.w,
                          (float)piece.globalRect.h);
        q.setTexPosRect(texRect, posRect);
        q.draw();
    });

    glState.blend.pop();
    glState.scissorTest.pop();
    glState.viewport.pop();
}

void Bitmap::drawPagedQuad(ShaderBase &shader, const Vec2i &translation,
                           const FloatRect &srcRect, const FloatRect &dstRect,
                           const Vec4 &color, bool smooth) const
{
    guardDisposed();
    if (srcRect.w <= 0.0f || srcRect.h <= 0.0f || dstRect.w <= 0.0f || dstRect.h <= 0.0f)
        return;

    const Bitmap *drawBm = hasHires() ? getHires() : this;
    if (!drawBm->isPaged())
        return;

    const float sx = (width() > 0)
        ? (float)drawBm->width() / (float)width() : 1.0f;
    const float sy = (height() > 0)
        ? (float)drawBm->height() / (float)height() : 1.0f;

    const float ex0 = srcRect.x * sx;
    const float ey0 = srcRect.y * sy;
    const float ew = srcRect.w * sx;
    const float eh = srcRect.h * sy;
    const int ix0 = clamp((int)floorf(ex0), 0, drawBm->width());
    const int iy0 = clamp((int)floorf(ey0), 0, drawBm->height());
    const int ix1 = clamp((int)ceilf(ex0 + ew), 0, drawBm->width());
    const int iy1 = clamp((int)ceilf(ey0 + eh), 0, drawBm->height());
    if (ix1 <= ix0 || iy1 <= iy0)
        return;

    const BitmapPageGrid &grid = drawBm->pageGrid();
    const int haloRadius = smooth ? 1 : 0;
    Quad &q = shState->gpQuad();

    auto emitChunk = [&](float cx0, float cy0, float cx1, float cy1,
                         float texOriginX, float texOriginY) {
        const float u0 = (cx0 - ex0) / ew;
        const float u1 = (cx1 - ex0) / ew;
        const float v0 = (cy0 - ey0) / eh;
        const float v1 = (cy1 - ey0) / eh;
        q.setColor(color);
        q.setTexPosRect(
            FloatRect(cx0 - texOriginX, cy0 - texOriginY, cx1 - cx0, cy1 - cy0),
            FloatRect(dstRect.x + u0 * dstRect.w, dstRect.y + v0 * dstRect.h,
                      (u1 - u0) * dstRect.w, (v1 - v0) * dstRect.h));
        q.draw();
    };

    grid.forEachSlice(ix0, iy0, ix1 - ix0, iy1 - iy0, [&](const BitmapPageSlice &s) {
        const float gx0 = std::max(ex0, (float)s.globalRect.x);
        const float gx1 = std::min(ex0 + ew, (float)(s.globalRect.x + s.globalRect.w));
        const float gy0 = std::max(ey0, (float)s.globalRect.y);
        const float gy1 = std::min(ey0 + eh, (float)(s.globalRect.y + s.globalRect.h));
        if (gx1 <= gx0 || gy1 <= gy0)
            return;

        std::function<void(float, float, float, float)> emitSub =
            [&](float cx0, float cy0, float cx1, float cy1) {
            const int subIx0 = clamp((int)floorf(cx0), s.pageBounds.x, s.pageBounds.x + s.pageBounds.w);
            const int subIy0 = clamp((int)floorf(cy0), s.pageBounds.y, s.pageBounds.y + s.pageBounds.h);
            const int subIx1 = clamp((int)ceilf(cx1), s.pageBounds.x, s.pageBounds.x + s.pageBounds.w);
            const int subIy1 = clamp((int)ceilf(cy1), s.pageBounds.y, s.pageBounds.y + s.pageBounds.h);
            const int iw = subIx1 - subIx0;
            const int ih = subIy1 - subIy0;
            if (iw <= 0 || ih <= 0)
                return;

            const bool needsHalo = haloRadius > 0 &&
                ((s.pageBounds.x > 0 && subIx0 - s.pageBounds.x < haloRadius) ||
                 (s.pageBounds.x + s.pageBounds.w < grid.totalW &&
                  s.pageBounds.x + s.pageBounds.w - subIx1 < haloRadius) ||
                 (s.pageBounds.y > 0 && subIy0 - s.pageBounds.y < haloRadius) ||
                 (s.pageBounds.y + s.pageBounds.h < grid.totalH &&
                  s.pageBounds.y + s.pageBounds.h - subIy1 < haloRadius));

            if (!needsHalo)
            {
                drawBm->bindPageTex(s.pageIndex, shader);
                if (smooth)
                    TEX::setSmooth(true);
                emitChunk(cx0, cy0, cx1, cy1, (float)s.pageBounds.x, (float)s.pageBounds.y);
                if (smooth)
                    TEX::setSmooth(false);
                return;
            }

            const int padL = std::min(haloRadius, subIx0);
            const int padR = std::min(haloRadius, grid.totalW - subIx1);
            const int padT = std::min(haloRadius, subIy0);
            const int padB = std::min(haloRadius, grid.totalH - subIy1);

            if (iw + padL + padR > grid.pageMax && iw > 1)
            {
                float mid = (float)(subIx0 + iw / 2);
                emitSub(cx0, cy0, mid, cy1);
                emitSub(mid, cy0, cx1, cy1);
                return;
            }
            if (ih + padT + padB > grid.pageMax && ih > 1)
            {
                float mid = (float)(subIy0 + ih / 2);
                emitSub(cx0, cy0, cx1, mid);
                emitSub(cx0, mid, cx1, cy1);
                return;
            }

            const int hx0 = subIx0 - padL;
            const int hy0 = subIy0 - padT;
            const int hw = iw + padL + padR;
            const int hh = ih + padT + padB;

            FBO::ID prevFBO = FBO::boundFramebufferID;
            TEXFBO halo = shState->texPool().request(hw, hh);
            try
            {
                drawBm->copyPagedRectToFBO(halo, hx0, hy0, hw, hh);
                FBO::bind(prevFBO);

                shader.bind();
                shader.applyViewportProj();
                shader.setTranslation(translation);
                TEX::bind(halo.tex);
                shader.setTexSize(Vec2i(hw, hh));
                if (smooth)
                    TEX::setSmooth(true);
                emitChunk(cx0, cy0, cx1, cy1, (float)hx0, (float)hy0);
                if (smooth)
                    TEX::setSmooth(false);
            }
            catch (...)
            {
                FBO::bind(prevFBO);
                shState->texPool().release(halo);
                throw;
            }
            shState->texPool().release(halo);
        };

        emitSub(gx0, gy0, gx1, gy1);
    });

    q.setColor(Vec4(1, 1, 1, 1));
}

/* With a high-res copy, the low-res surface is not what getPixel reads */
SDL_Surface *Bitmap::surface() const
{
    /* A frame that draws the held text frees the surface, and it runs while
     * other Ruby threads run. With nullptr, bitmapGetPixel takes the lock. */
    return hasHires() || p->heldTextBox.w != 0 ? nullptr : p->surface;
}

SDL_Surface *Bitmap::readSurface() const
{
    SDL_Surface *loaded = surface();
    return loaded ? loaded : loadSurface();
}

SDL_Surface *Bitmap::loadSurface() const
{
    guardDisposed();
    p->drawOwnHeldText();

    GUARD_ANIMATED;

    if (p->megaSurface)
        return p->megaSurface;

    if (hasHires() && p->selfHires->width() == width() && p->selfHires->height() == height())
        return p->selfHires->loadSurface();

    p->keepHeldPixels();

    if (hasHires())
    {
        /* blt draws on the high-res copy only, so pixels read before can be old */
        if (!p->surface)
            p->allocSurface();
        getRaw(p->surface->pixels, width() * height() * 4);
        p->surfaceDiffers = true;
    }
    else if (!p->surface)
    {
        p->uploadHeldPixels();
        p->allocSurface();
        p->readPixels(p->surface->pixels);
        p->surfaceDiffers = !hasContext();
    }

    return p->surface;
}

SDL_Surface *Bitmap::megaSurface() const
{
    if (hasHires()) {
        if (p->megaSurface) {
            Debug() << "BUG: High-res Bitmap megaSurface not implemented (low-res has megaSurface)";
        }
        if (p->selfHires->megaSurface()) {
            Debug() << "BUG: High-res Bitmap megaSurface not implemented (high-res has megaSurface)";
        }
    }

    return p->megaSurface;
}

void Bitmap::ensureNonMega() const
{
    if (isDisposed())
        return;
    
    GUARD_MEGA;
}

void Bitmap::ensureNonAnimated() const
{
    if (isDisposed())
        return;
    
    GUARD_ANIMATED;
}

void Bitmap::ensureAnimated() const
{
    if (isDisposed())
        return;
    
    GUARD_UNANIMATED;
}

void Bitmap::stop()
{
    guardDisposed();
    
    GUARD_UNANIMATED;
    if (!p->animation.playing) return;
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap stop not implemented";
    }

    p->animation.stop();
}

void Bitmap::play()
{
    guardDisposed();
    
    GUARD_UNANIMATED;
    if (p->animation.playing) return;

    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap play not implemented";
    }

    p->animation.play();
}

bool Bitmap::isPlaying() const
{
    guardDisposed();
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap isPlaying not implemented";
    }

    if (!p->animation.playing)
        return false;
    
    if (p->animation.loop)
        return true;
    
    return p->animation.currentFrameIRaw() < p->animation.frames.size();
}

void Bitmap::gotoAndStop(int frame)
{
    guardDisposed();
    
    GUARD_UNANIMATED;
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap gotoAndStop not implemented";
    }

    p->animation.stop();
    p->animation.seek(frame);
}
void Bitmap::gotoAndPlay(int frame)
{
    guardDisposed();
    
    GUARD_UNANIMATED;
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap gotoAndPlay not implemented";
    }

    p->animation.stop();
    p->animation.seek(frame);
    p->animation.play();
}

int Bitmap::numFrames() const
{
    guardDisposed();
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap numFrames not implemented";
    }

    if (!p->animation.enabled) return 1;
    return (int)p->animation.frames.size();
}

int Bitmap::currentFrameI() const
{
    guardDisposed();
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap currentFrameI not implemented";
    }

    if (!p->animation.enabled) return 0;
    return p->animation.currentFrameI();
}

int Bitmap::addFrame(Bitmap &source, int position)
{
    guardDisposed();
    source.guardDisposed();
    p->drawOwnHeld();
    source.p->drawOwnHeld();
    
    GUARD_MEGA;

    if (p->isPaged() || source.isPaged())
        throw Exception(Exception::MKXPError, "Animated bitmaps larger than the texture limit are not supported");

    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap addFrame dest not implemented";
    }

    if (source.hasHires()) {
        Debug() << "BUG: High-res Bitmap addFrame source not implemented";
    }

    if (source.height() != height() || source.width() != width())
        throw Exception(Exception::MKXPError, "Animations with varying dimensions are not supported (%ix%i vs %ix%i)",
                        source.width(), source.height(), width(), height());
    
    TEXFBO newframe = shState->texPool().request(source.width(), source.height());
    
    // Convert the bitmap into an animated bitmap if it isn't already one
    if (!p->animation.enabled) {
        p->animation.width = p->gl.width;
        p->animation.height = p->gl.height;
        p->animation.enabled = true;
        p->animation.lastFrame = 0;
        p->animation.playTime = 0;
        p->animation.startTime = 0;
        
        if (p->animation.fps <= 0)
            p->animation.fps = shState->graphics().getFrameRate();
        
        p->animation.frames.push_back(p->gl);
        
        if (p->surface)
            SDL_FreeSurface(p->surface);
        p->surface = 0;
        p->dropHeldPixels();
        p->blank = false;
        p->gl = TEXFBO();
    }
    
    if (source.surface()) {
        TEX::bind(newframe.tex);
        TEX::uploadImage(source.width(), source.height(), source.surface()->pixels, GL_RGBA);
    }
    else {
        GLMeta::blitBegin(newframe, false, SameScale);
        GLMeta::blitSource(source.getGLTypes(), SameScale);
        GLMeta::blitRectangle(rect(), rect());
        GLMeta::blitEnd();
    }
    
    int ret;
    
    if (position < 0) {
        p->animation.frames.push_back(newframe);
        ret = (int)p->animation.frames.size();
    }
    else {
        p->animation.frames.insert(p->animation.frames.begin() + clamp(position, 0, (int)p->animation.frames.size()), newframe);
        ret = position;
    }
    
    return ret;
}

void Bitmap::removeFrame(int position) {
    guardDisposed();
    
    GUARD_UNANIMATED;
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap removeFrame not implemented";
    }

    int pos = (position < 0) ? (int)p->animation.frames.size() - 1 : clamp(position, 0, (int)(p->animation.frames.size() - 1));
    shState->texPool().release(p->animation.frames[pos]);
    p->animation.frames.erase(p->animation.frames.begin() + pos);
    
    // Change the animated bitmap back to a normal one if there's only one frame left
    if (p->animation.frames.size() == 1) {
        
        p->animation.enabled = false;
        p->animation.playing = false;
        p->animation.width = 0;
        p->animation.height = 0;
        p->animation.lastFrame = 0;
        
        p->gl = p->animation.frames[0];
        p->animation.frames.erase(p->animation.frames.begin());
        
        FBO::bind(p->gl.fbo);
        taintArea(rect());
    }
}

void Bitmap::nextFrame()
{
    guardDisposed();
    
    GUARD_UNANIMATED;
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap nextFrame not implemented";
    }

    stop();
    if ((uint32_t)p->animation.lastFrame >= p->animation.frames.size() - 1)  {
        if (!p->animation.loop) return;
        p->animation.lastFrame = 0;
        return;
    }
    
    p->animation.lastFrame++;
}

void Bitmap::previousFrame()
{
    guardDisposed();
    
    GUARD_UNANIMATED;
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap previousFrame not implemented";
    }

    stop();
    if (p->animation.lastFrame <= 0) {
        if (!p->animation.loop) {
            p->animation.lastFrame = 0;
            return;
        }
        p->animation.lastFrame = (int)p->animation.frames.size() - 1;
        return;
    }
    
    p->animation.lastFrame--;
}

void Bitmap::setAnimationFPS(float FPS)
{
    guardDisposed();
    
    GUARD_MEGA;
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap setAnimationFPS not implemented";
    }

    bool restart = p->animation.playing;
    p->animation.stop();
    p->animation.fps = (FPS < 0) ? 0 : FPS;
    if (restart) p->animation.play();
}

std::vector<TEXFBO> &Bitmap::getFrames() const
{
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap getFrames not implemented";
    }

    return p->animation.frames;
}

float Bitmap::getAnimationFPS() const
{
    guardDisposed();
    
    GUARD_MEGA;
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap getAnimationFPS not implemented";
    }

    return p->animation.fps;
}

void Bitmap::setLooping(bool loop)
{
    guardDisposed();
    
    GUARD_MEGA;
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap setLooping not implemented";
    }

    p->animation.loop = loop;
}

bool Bitmap::getLooping() const
{
    guardDisposed();
    
    GUARD_MEGA;
    
    if (hasHires()) {
        Debug() << "BUG: High-res Bitmap getLooping not implemented";
    }

    return p->animation.loop;
}

void Bitmap::bindTex(ShaderBase &shader, bool substituteLoresSize)
{
    // Hires mode is handled by p->bindTexture.

    p->bindTexture(shader, substituteLoresSize);
}

void Bitmap::taintArea(const IntRect &rect)
{
    if (hasHires()) {
        int destX, destY, destWidth, destHeight;
        destX = rect.x * p->selfHires->width() / width();
        destY = rect.y * p->selfHires->height() / height();
        destWidth = rect.w * p->selfHires->width() / width();
        destHeight = rect.h * p->selfHires->height() / height();

        p->selfHires->taintArea(IntRect(destX, destY, destWidth, destHeight));
    }

    p->addTaintedArea(rect);
}

int Bitmap::maxSize(){
    return std::numeric_limits<int>::max();
}

int Bitmap::realMaxSize(){
    return effectivePageLimit();
}

void Bitmap::assumeRubyGC()
{
    p->assumingRubyGC = true;
}

void Bitmap::releaseResources()
{
    p->dropHeldText();
    p->dropHeldPixels();

    loresDispCon.disconnect();
    if (p->selfLores && !p->selfLores->isDisposed() && p->selfLores->p && p->selfLores->p->selfHires == this)
    {
        p->selfLores->p->selfHires = nullptr;
        p->selfLores->p->gl.selfHires = nullptr;
    }
    p->selfLores = nullptr;
    p->gl.selfHires = nullptr;
    
    if (p->selfHires && !p->assumingRubyGC) {
        delete p->selfHires;
    }
    p->selfHires = nullptr;

    if (p->surface) {
        SDL_FreeSurface(p->surface);
        p->surface = 0;
    }

    if (p->megaSurface)
        SDL_FreeSurface(p->megaSurface);
    else if (p->isPaged())
        p->releasePages();
    else if (p->animation.enabled) {
        p->animation.enabled = false;
        p->animation.playing = false;
        for (TEXFBO &tex : p->animation.frames)
            shState->texPool().release(tex);
    }
    else
        shState->texPool().release(p->gl);
    
    delete p;
}

void Bitmap::loresDisposal()
{
    loresDispCon.disconnect();
    dispose();
}
