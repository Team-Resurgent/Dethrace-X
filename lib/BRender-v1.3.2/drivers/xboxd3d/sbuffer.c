/*
 * Stored buffer methods
 */
#include <stddef.h>
#include <string.h>

#include "brassert.h"
#include "drv.h"
#include <xgraphics.h>
#include <stdlib.h>
#include <xmmintrin.h>

/*
 * Default dispatch table for primitive state (defined at end of file)
 */
static struct br_buffer_stored_dispatch bufferStoredDispatch;

/*
 * Primitive state info. template
 */
#define F(f) offsetof(struct br_buffer_stored, f)
static struct br_tv_template_entry bufferStoredTemplateEntries[] = {
    { BRT(IDENTIFIER_CSTR), F(identifier), BRTV_QUERY | BRTV_ALL, BRTV_CONV_COPY },
};
#undef F

static HVIDEO buffer_video(br_buffer_stored* self) {
    return &self->renderer->pixelmap->screen->asFront.video;
}

/*
 * Set up a static device object
 */
struct br_buffer_stored* BufferStoredGLAllocate(br_renderer* renderer, br_token use, struct br_device_pixelmap* pm,
    br_token_value* tv) {
    struct br_buffer_stored* self;
    char* ident;

    switch (use) {
    case BRT_TEXTURE_O:
    case BRT_COLOUR_MAP_O:
        ident = "Colour-Map";
        break;
    default:
        return NULL;
    }

    self = BrResAllocate(renderer, sizeof(*self), BR_MEMORY_OBJECT);
    if (self == NULL)
        return NULL;

    self->dispatch = &bufferStoredDispatch;
    self->identifier = ident;
    self->device = ObjectDevice(renderer);
    self->renderer = renderer;
    self->tex = NULL;
    self->mipped = BR_FALSE;
    self->arena = BR_FALSE;
    self->mip_wanted = BR_FALSE;
    self->mip_next = NULL;
    self->templates = BrTVTemplateAllocate(self, (br_tv_template_entry*)bufferStoredTemplateEntries,
        BR_ASIZE(bufferStoredTemplateEntries));

    BufferStoredUpdate(self, pm, tv);

    ObjectContainerAddFront(renderer, (br_object*)self);
    return self;
}

static br_boolean is_pow2(int n) {
    return n > 0 && (n & (n - 1)) == 0;
}

static int pow2_above(int n) {
    int p = 1;
    while (p < n)
        p <<= 1;
    return p;
}

/*
 * A pixelmap whose sides aren't powers of 2 (swizzled textures must be) goes up as the next power of 2 up, nearest
 * texel: map coordinates are 0..1 over the picture, so it maps the same (what the game's PurifiedPixelmap does).
 */
static void* scaled_pow2(const br_pixelmap* pm, int elem_bytes, int w, int h) {
    br_uint_8* out = BrMemAllocate((br_size_t)w * h * elem_bytes, BR_MEMORY_SCRATCH);
    const br_uint_8* src = (const br_uint_8*)pm->pixels + pm->base_y * pm->row_bytes + pm->base_x * elem_bytes;
    int x, y;

    for (y = 0; y < h; y++) {
        const br_uint_8* row = src + (y * pm->height / h) * pm->row_bytes;
        br_uint_8* dst = out + (br_size_t)y * w * elem_bytes;
        for (x = 0; x < w; x++)
            memcpy(dst + x * elem_bytes, row + (x * pm->width / w) * elem_bytes, elem_bytes);
    }
    return out;
}

/*
 * Mipmaps, as the game's 3dfx version had them (gUse_mip_maps sets its materials' MAP_ANTIALIASING). 8-bit maps
 * loaded while XboxD3D_TextureMips has named the game's palette are noted; once the race has everything it needs,
 * XboxD3D_TextureMipsAdd gives them every level below theirs out of the memory there is to spare, biggest first (on a
 * 64 MB console the biggest tracks have room for some, the rest for all). Each texel is the four above it averaged
 * and matched to the nearest colour of that palette, or 0 (see-through) where most of the four are. A map with levels
 * keeps them when it is updated again. XboxD3D_TextureMips(NULL) ends the noting.
 */
static br_colour sMipPalette[256];
static br_uint_32 sMipPacked[256]; /* red | green << 10 | blue << 20, so that 4 add up field by field; 0 for 0 */
static br_uint_8* sMipNearest; /* 15-bit colour -> palette index other than 0; 0 where not looked up yet */
static br_boolean sMipNow;
static br_buffer_stored* sMipWanted; /* maps noted for mipmaps */

void XboxD3D_TextureMips(br_pixelmap* palette) {
    const br_colour* p;
    int i;

    sMipNow = BR_FALSE;
    if (palette == NULL || palette->pixels == NULL || palette->width * palette->height < 256)
        return;
    p = (const br_colour*)palette->pixels;
    if (sMipNearest == NULL) {
        sMipNearest = BrMemCalloc(32768, 1, BR_MEMORY_DRIVER);
    } else if (memcmp(sMipPalette, p, sizeof(sMipPalette)) != 0) {
        memset(sMipNearest, 0, 32768);
    }
    for (i = 0; i < 256; i++) {
        sMipPalette[i] = p[i] & 0x00FFFFFF;
        sMipPacked[i] = i == 0 ? 0 : BR_RED(p[i]) | (br_uint_32)BR_GRN(p[i]) << 10 | (br_uint_32)BR_BLU(p[i]) << 20;
    }
    sMipNow = BR_TRUE;
}

/* the nearest colour other than 0 (see-through where keyed) to a 15-bit one (5 bits each of red, green, blue) */
static br_uint_8 mip_nearest(int key) {
    int r = ((key >> 10) & 31) << 3 | 4, g = ((key >> 5) & 31) << 3 | 4, b = (key & 31) << 3 | 4;
    int i, best = 1;
    long best_d = 0x7FFFFFFF;

    if (sMipNearest[key] != 0)
        return sMipNearest[key];
    for (i = 1; i < 256; i++) {
        br_colour c = sMipPalette[i];
        long dr = (long)BR_RED(c) - r, dg = (long)BR_GRN(c) - g, db = (long)BR_BLU(c) - b;
        long d = dr * dr * 3 + dg * dg * 4 + db * db * 2;
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    sMipNearest[key] = (br_uint_8)best;
    return (br_uint_8)best;
}

/* one texel of the level below from its n (4 or 2) above */
static br_uint_8 mip_texel(const br_uint_8* t, int n) {
    /* x / k for k 1 to 4 and x up to 4 * 255, exactly, as a multiply */
    static const unsigned int over[5] = {0, 65536, 32768, 21846, 16384};
    br_uint_32 sum = 0;
    unsigned int k;
    int zeros = 0, i;

    if (t[0] == t[1] && (n == 2 || (t[0] == t[2] && t[0] == t[3])))
        return t[0];
    for (i = 0; i < n; i++) {
        zeros += t[i] == 0;
        sum += sMipPacked[t[i]];
    }
    if (zeros * 2 > n)
        return 0;
    k = over[n - zeros];
    return mip_nearest(((((sum & 1023) * k) >> 16) >> 3) << 10 | (((((sum >> 10) & 1023) * k) >> 16) >> 3) << 5
                       | ((((sum >> 20) * k) >> 16) >> 3));
}

/* the level below a w x h one (pitch bytes a row) */
static void mip_down(const br_uint_8* src, int pitch, int w, int h, br_uint_8* dst) {
    int dw = w > 1 ? w / 2 : 1, dh = h > 1 ? h / 2 : 1;
    int sx = w > 1 ? 2 : 1, sy = h > 1 ? 2 : 1;
    int x, y;
    br_uint_8 t[4];

    for (y = 0; y < dh; y++) {
        const br_uint_8* row = src + y * sy * pitch;
        for (x = 0; x < dw; x++) {
            const br_uint_8* p = row + x * sx;
            t[0] = p[0];
            t[1] = sx == 2 ? p[1] : p[pitch];
            t[2] = p[(sy - 1) * pitch];
            t[3] = p[(sy - 1) * pitch + sx - 1];
            *dst++ = mip_texel(t, sx * sy);
        }
    }
}

/*
 * The same with both levels swizzled: the texture's address bits interleave x and y from x0 and y0 up, so while both
 * sides are 2 or more each 2 x 2 block is 4 texels in a row and the blocks go in the level below's own order; with one
 * side 1 it is a line, pairs in a row.
 */
static void mip_down_swizzled(const br_uint_8* src, int w, int h, br_uint_8* dst) {
    int n = w > 1 && h > 1 ? 4 : 2;
    int i, count = (w > 1 ? w / 2 : 1) * (h > 1 ? h / 2 : 1);

    if (n == 4) {
        /* most often four colours, none see-through: their sum's top 5 bits a field are the average's */
        for (i = 0; i < count; i++, src += 4) {
            br_uint_8 t0 = src[0], t1 = src[1], t2 = src[2], t3 = src[3];
            if (t0 == t1 && t0 == t2 && t0 == t3) {
                *dst++ = t0;
            } else if (t0 != 0 && t1 != 0 && t2 != 0 && t3 != 0) {
                br_uint_32 sum = sMipPacked[t0] + sMipPacked[t1] + sMipPacked[t2] + sMipPacked[t3];
                int key = ((sum >> 5) & 31) << 10 | ((sum >> 15) & 31) << 5 | ((sum >> 25) & 31);
                br_uint_8 v = sMipNearest[key];
                *dst++ = v != 0 ? v : mip_nearest(key);
            } else {
                *dst++ = mip_texel(src, 4);
            }
        }
        return;
    }
    for (i = 0; i < count; i++, src += n)
        *dst++ = mip_texel(src, n);
}

/* levels 1 on of tex from the w x h 8-bit pixels */
static void mip_levels(IDirect3DTexture8* tex, const br_uint_8* pixels, int pitch, int w, int h) {
    UINT level, levels = IDirect3DTexture8_GetLevelCount(tex);
    int w1 = w > 1 ? w / 2 : 1, h1 = h > 1 ? h / 2 : 1;
    br_uint_8 *a, *b, *cur;
    D3DLOCKED_RECT lr;

    a = BrMemAllocate(w1 * h1 + (w1 > 1 ? w1 / 2 : 1) * (h1 > 1 ? h1 / 2 : 1), BR_MEMORY_SCRATCH);
    b = a + w1 * h1;
    cur = NULL;
    for (level = 1; level < levels; level++) {
        br_uint_8* dst = (level & 1) ? a : b;
        if (cur == NULL)
            mip_down(pixels, pitch, w, h, dst);
        else
            mip_down(cur, w, w, h, dst);
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
        IDirect3DTexture8_LockRect(tex, level, &lr, NULL, 0);
        XGSwizzleRect(dst, w, NULL, lr.pBits, w, h, NULL, 1);
        IDirect3DTexture8_UnlockRect(tex, level);
        cur = dst;
    }
    BrMemFree(a);
}

/* texture memory is write-combined, not cached for the CPU: read once, 16 bytes a read, 8 reads at a time */
static void copy_from_texture(void* dst, const void* src, br_size_t n) {
    const float* s = (const float*)src;
    float* d = (float*)dst;
    br_size_t i, blocks = ((br_size_t)s & 15) == 0 ? n / 128 : 0;

    for (i = 0; i < blocks; i++, s += 32, d += 32) {
        __m128 a0 = _mm_load_ps(s), a1 = _mm_load_ps(s + 4), a2 = _mm_load_ps(s + 8), a3 = _mm_load_ps(s + 12);
        __m128 a4 = _mm_load_ps(s + 16), a5 = _mm_load_ps(s + 20), a6 = _mm_load_ps(s + 24), a7 = _mm_load_ps(s + 28);
        _mm_storeu_ps(d, a0);
        _mm_storeu_ps(d + 4, a1);
        _mm_storeu_ps(d + 8, a2);
        _mm_storeu_ps(d + 12, a3);
        _mm_storeu_ps(d + 16, a4);
        _mm_storeu_ps(d + 20, a5);
        _mm_storeu_ps(d + 24, a6);
        _mm_storeu_ps(d + 28, a7);
    }
    memcpy(d, s, n - blocks * 128);
}

/* the texture given back, to the pool or the arena */
static void texture_put(br_buffer_stored* self) {
    if (self->arena)
        VIDEO_ArenaTexturePut(buffer_video(self), self->tex);
    else
        VIDEO_TexturePut(buffer_video(self), self->tex);
    self->tex = NULL;
    self->arena = BR_FALSE;
}

static br_size_t page_round(br_size_t n) {
    return (n + 4095) & ~(br_size_t)4095;
}

/* bytes of a w x h 8-bit texture with all its levels */
static br_size_t mip_chain_bytes(int w, int h) {
    br_size_t n = 0;
    for (;;) {
        n += (br_size_t)w * h;
        if (w == 1 && h == 1)
            return n;
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
    }
}

/*
 * Mipmaps the noted maps, biggest first, while what is free (free_now()) stays above keep. Returns how many.
 */
static int mip_bigger_first(const void* a, const void* b) {
    br_size_t sa = (*(br_buffer_stored* const*)a)->tex_bytes, sb = (*(br_buffer_stored* const*)b)->tex_bytes;
    return sa < sb ? 1 : sa > sb ? -1 : 0;
}

/*
 * Room for a map's levels: with it done (its old texture gone, fresh bytes taken for the new one and the GPU's copy,
 * held bytes now, given back at the end) keep must still be free; while it is made (the copy and the scratch, made
 * bytes) MIP_FLOOR must, for whatever else wants memory meanwhile.
 */
#define MIP_FLOOR (2 * 1024 * 1024)
static br_boolean free_now_ok(unsigned long (*free_now)(void), unsigned long keep, br_size_t old, br_size_t held,
    br_size_t fresh, br_size_t made) {
    unsigned long avail = free_now();
    return avail + old + held >= keep + fresh + 8192 && avail >= fresh + made + MIP_FLOOR;
}

int XboxD3D_TextureMipsAdd(unsigned long (*free_now)(void), unsigned long keep) {
    br_buffer_stored *b, **list;
    HVIDEO hVideo = NULL;
    int done = 0, left = 0, count = 0, i;
    br_size_t added = 0, gpu_bytes = 0;
    br_uint_8* gpu_copy = NULL;
    DWORD tick0 = GetTickCount();

    for (b = sMipWanted; b != NULL; b = b->mip_next) {
        if (b->tex != NULL && !b->mipped) {
            hVideo = buffer_video(b);
            break;
        }
    }
    if (hVideo == NULL || sMipNearest == NULL)
        return 0;
    IDirect3DDevice8_BlockUntilIdle(hVideo->dev);
    VIDEO_FrameDone(hVideo);

    for (b = sMipWanted; b != NULL; b = b->mip_next)
        count++;
    list = BrMemAllocate(count * sizeof(*list) + 1, BR_MEMORY_SCRATCH);
    if (list == NULL)
        return 0;
    count = 0;
    for (b = sMipWanted; b != NULL; b = b->mip_next) {
        D3DSURFACE_DESC desc;
        if (b->tex == NULL || b->mipped || IDirect3DTexture8_GetLevelCount(b->tex) != 1)
            continue;
        IDirect3DTexture8_GetLevelDesc(b->tex, 0, &desc);
        if (desc.Format != D3DFMT_P8)
            continue;
        b->tex_bytes = desc.Size;
        list[count++] = b;
    }
    qsort(list, count, sizeof(*list), mip_bigger_first);

    for (i = 0; i < count; i++) {
        D3DSURFACE_DESC desc;
        D3DLOCKED_RECT lr;
        IDirect3DTexture8* tex;
        br_uint_8 *scratch, *src, *cur, *next;
        UINT level, levels = 1;
        int w, h, w1, h1, side;
        br_size_t n1, n2, copy_needed;

        b = list[i];
        IDirect3DTexture8_GetLevelDesc(b->tex, 0, &desc);
        w = desc.Width;
        h = desc.Height;
        for (side = w > h ? w : h; side > 1; side >>= 1)
            levels++;
        w1 = w > 1 ? w / 2 : 1;
        h1 = h > 1 ? h / 2 : 1;
        n1 = (br_size_t)w1 * h1;
        n2 = (br_size_t)(w1 > 1 ? w1 / 2 : 1) * (h1 > 1 ? h1 / 2 : 1);
        /*
         * Each map's level 0 is read from cached memory the GPU copies it to: the CPU reads texture memory
         * (write-combined) at some 14 MB a second. That memory is made again, smaller, as the maps get smaller.
         */
        if (gpu_copy != NULL && (gpu_bytes < desc.Size || gpu_bytes / 2 >= page_round(desc.Size))) {
            XPhysicalFree(gpu_copy);
            gpu_copy = NULL;
        }
        copy_needed = gpu_copy == NULL ? page_round(desc.Size) : 0;
        if (free_now_ok(free_now, keep, page_round(desc.Size), gpu_copy != NULL ? gpu_bytes : 0,
                VIDEO_ArenaNeed(w, h, levels, D3DFMT_P8),
                copy_needed + n1 + n2)
            == BR_FALSE)
            continue;
        if (gpu_copy == NULL) {
            gpu_copy = XPhysicalAlloc(page_round(desc.Size), MAXULONG_PTR, 0, PAGE_READWRITE);
            gpu_bytes = page_round(desc.Size);
            if (gpu_copy != NULL)
                __asm wbinvd
        }
        scratch = BrMemAllocate(n1 + n2 + (gpu_copy ? 0 : desc.Size) + 4, BR_MEMORY_SCRATCH);
        tex = scratch == NULL ? NULL : VIDEO_ArenaTextureGet(hVideo, w, h, levels, D3DFMT_P8);
        if (tex == NULL) {
            if (scratch != NULL)
                BrMemFree(scratch);
            break;
        }
        if (gpu_copy != NULL) {
            /* none of gpu_copy is in the CPU's caches as the GPU writes it (or a write back could land on what it
               wrote; the CPU only reads it), and the CPU's caches are emptied before it reads */
            IDirect3DTexture8 hdr;
            IDirect3DSurface8 *from, *to;
            XGSetTextureHeader(desc.Width, desc.Height, 1, 0, D3DFMT_P8, D3DPOOL_DEFAULT, &hdr, 0, 0);
            D3DResource_Register((D3DResource*)&hdr, gpu_copy);
            IDirect3DTexture8_GetSurfaceLevel(b->tex, 0, &from);
            IDirect3DTexture8_GetSurfaceLevel(&hdr, 0, &to);
            IDirect3DDevice8_CopyRects(hVideo->dev, from, NULL, 0, to, NULL);
            IDirect3DSurface8_Release(to);
            IDirect3DSurface8_Release(from);
            IDirect3DDevice8_BlockUntilIdle(hVideo->dev);
            __asm wbinvd
            src = gpu_copy;
        } else {
            src = scratch + n1 + n2;
            IDirect3DTexture8_LockRect(b->tex, 0, &lr, NULL, D3DLOCK_READONLY);
            copy_from_texture(src, lr.pBits, desc.Size);
            IDirect3DTexture8_UnlockRect(b->tex, 0);
        }
        IDirect3DTexture8_LockRect(tex, 0, &lr, NULL, 0);
        memcpy(lr.pBits, src, desc.Size); /* level 0 is laid out the same either way */
        IDirect3DTexture8_UnlockRect(tex, 0);
        /* each level from the one above: the first from level 0, then back and forth in the scratch */
        cur = src;
        for (level = 1; level < levels; level++) {
            next = (level & 1) ? scratch : scratch + n1;
            mip_down_swizzled(cur, w, h, next);
            w = w > 1 ? w / 2 : 1;
            h = h > 1 ? h / 2 : 1;
            IDirect3DTexture8_LockRect(tex, level, &lr, NULL, 0);
            memcpy(lr.pBits, next, w * h);
            IDirect3DTexture8_UnlockRect(tex, level);
            cur = next;
        }
        BrMemFree(scratch);
        VIDEO_TextureRelease(hVideo, b->tex);
        b->tex = tex;
        b->arena = BR_TRUE;
        b->mipped = BR_TRUE;
        added += mip_chain_bytes(desc.Width, desc.Height) - desc.Size;
        done++;
    }
    BrMemFree(list);
    if (gpu_copy != NULL)
        XPhysicalFree(gpu_copy);
    for (b = sMipWanted; b != NULL; b = b->mip_next)
        left += b->tex != NULL && !b->mipped;
    StoredGLInvalidate();
    BrLogPrintf("XBOXD3D: %d maps mipmapped (+%lu KB) in %lu ms, %d left as they were for want of room\n", done,
        (unsigned long)(added / 1024), (unsigned long)(GetTickCount() - tick0), left);
    return done;
}

/*
 * The pixelmap is a plain BRender memory pixelmap: its pixels into a swizzled texture (P8 ones go through the
 * device CLUT's palette when drawn, so palette changes need no new upload).
 */
static br_error updateMemory(br_buffer_stored* self, br_pixelmap* pm) {
    HVIDEO hVideo = buffer_video(self);
    D3DFORMAT format;
    br_int_32 elem_bytes;
    D3DSURFACE_DESC desc;
    D3DLOCKED_RECT lr;
    br_error r;
    int w, h;
    void* scaled = NULL;
    const br_uint_8* pixels;
    br_int_32 pitch;
    UINT levels = 1;

    if ((pm->flags & BR_PMF_NO_ACCESS) || pm->pixels == NULL)
        return BRE_FAIL;

    r = VIDEOI_BrPixelmapGetTypeDetails(pm->type, &format, &elem_bytes, &self->blended);
    if (r != BRE_OK)
        return r;

    w = pm->width;
    h = pm->height;
    pixels = (const br_uint_8*)pm->pixels + pm->base_y * pm->row_bytes + pm->base_x * elem_bytes;
    pitch = pm->row_bytes;
    if (!is_pow2(w) || !is_pow2(h)) {
        w = pow2_above(w);
        h = pow2_above(h);
        scaled = scaled_pow2(pm, elem_bytes, w, h);
        pixels = scaled;
        pitch = w * elem_bytes;
    }
    if (sMipNow && !self->mip_wanted && format == D3DFMT_P8 && (w > 1 || h > 1)) {
        self->mip_wanted = BR_TRUE;
        self->mip_next = sMipWanted;
        sMipWanted = self;
    }
    if (format == D3DFMT_P8 && self->mipped && sMipNearest != NULL && (w > 1 || h > 1)) {
        int side;
        for (side = w > h ? w : h; side > 1; side >>= 1)
            levels++;
    }

    if (self->tex != NULL) {
        IDirect3DTexture8_GetLevelDesc(self->tex, 0, &desc);
        /* a new size, or the GPU still drawing with it (a texture changed every frame): another one, the old one
           going back to the pool to be used again once the GPU is done with it, rather than waiting for that */
        if (desc.Width != (UINT)w || desc.Height != (UINT)h || desc.Format != format
            || IDirect3DTexture8_GetLevelCount(self->tex) != levels
            || IDirect3DResource8_IsBusy((IDirect3DResource8*)self->tex)) {
            texture_put(self);
        }
    }
    if (self->tex == NULL) {
        self->tex = VIDEO_TextureGet(hVideo, w, h, levels, format);
        if (self->tex == NULL) {
            BrLogPrintf("XBOXD3D: no %dx%d texture\n", w, h);
            if (scaled != NULL)
                BrMemFree(scaled);
            return BRE_FAIL;
        }
    }
    IDirect3DTexture8_LockRect(self->tex, 0, &lr, NULL, 0);
    XGSwizzleRect(pixels, pitch, NULL, lr.pBits, w, h, NULL, elem_bytes);
    IDirect3DTexture8_UnlockRect(self->tex, 0);
    if (levels > 1)
        mip_levels(self->tex, pixels, pitch, w, h);
    self->mipped = levels > 1;
    if (scaled != NULL)
        BrMemFree(scaled);

    self->paletted_source_dirty = BR_FALSE;
    self->palette_pointer = pm->type == BR_PMT_INDEX_8 ? ObjectDevice(self)->clut : NULL;
    self->source = pm;
    self->source_flags = pm->flags;
    return BRE_OK;
}

static br_error BR_CMETHOD_DECL(br_buffer_stored_gl, update)(struct br_buffer_stored* self,
    struct br_device_pixelmap* pm, br_token_value* tv) {
    br_device* pm_device;
    (void)tv;

    if (pm->pm_type != BR_PMT_INDEX_8 && pm->pm_type != BR_PMT_RGB_565) {
        return BRE_FAIL;
    }

    /*
     * Find out where the pixelmap comes from
     */
    pm_device = ObjectDevice(pm);
    if (pm_device == NULL) {
        br_error r = updateMemory(self, (br_pixelmap*)pm);
        return r;
    } else if (pm_device == self->device) {
        ASSERT(self->source == NULL || self->source == pm);
        self->source = (br_pixelmap*)pm;
        self->source_flags = pm->pm_flags;
        return BRE_OK;
    } else {
        /*
         * The pixelmap is from another device, we can't use it
         */
        return BRE_FAIL;
    }
}

static void BR_CMETHOD_DECL(br_buffer_stored_gl, free)(br_object* _self) {
    br_buffer_stored* self = (br_buffer_stored*)_self;

    texture_put(self);
    if (self->mip_wanted) {
        br_buffer_stored** link = &sMipWanted;
        while (*link != NULL && *link != self)
            link = &(*link)->mip_next;
        if (*link != NULL)
            *link = self->mip_next;
        self->mip_wanted = BR_FALSE;
    }

    ObjectContainerRemove(self->renderer, (br_object*)self);
    /* glrend leaves the object (and its template) to the renderer: one more each time a map is removed */
    BrResFreeNoCallback(self);
}

static const char* BR_CMETHOD_DECL(br_buffer_stored_gl, identifier)(br_object* self) {
    return ((br_buffer_stored*)self)->identifier;
}

static br_token BR_CMETHOD_DECL(br_buffer_stored_gl, type)(br_object* self) {
    (void)self;
    return BRT_BUFFER_STORED;
}

static br_boolean BR_CMETHOD_DECL(br_buffer_stored_gl, isType)(br_object* self, br_token t) {
    (void)self;
    return (t == BRT_BUFFER_STORED) || (t == BRT_OBJECT);
}

static br_device* BR_CMETHOD_DECL(br_buffer_stored_gl, device)(br_object* self) {
    return ((br_buffer_stored*)self)->device;
}

static br_size_t BR_CMETHOD_DECL(br_buffer_stored_gl, space)(br_object* self) {
    return BrResSizeTotal(self);
}

static struct br_tv_template* BR_CMETHOD_DECL(br_buffer_stored_gl, templateQuery)(br_object* _self) {
    return ((br_buffer_stored*)_self)->templates;
}

IDirect3DTexture8* BufferStoredGLGetTexture(br_buffer_stored* self) {
    if (self->source != NULL && ObjectDevice(self->source) == self->device)
        return NULL; /* rendering from a device pixelmap: not done */
    return self->tex;
}

/*
 * Default dispatch table for device
 */
static struct br_buffer_stored_dispatch bufferStoredDispatch = {
    .__reserved0 = NULL,
    .__reserved1 = NULL,
    .__reserved2 = NULL,
    .__reserved3 = NULL,
    ._free = BR_CMETHOD_REF(br_buffer_stored_gl, free),
    ._identifier = BR_CMETHOD_REF(br_buffer_stored_gl, identifier),
    ._type = BR_CMETHOD_REF(br_buffer_stored_gl, type),
    ._isType = BR_CMETHOD_REF(br_buffer_stored_gl, isType),
    ._device = BR_CMETHOD_REF(br_buffer_stored_gl, device),
    ._space = BR_CMETHOD_REF(br_buffer_stored_gl, space),

    ._templateQuery = BR_CMETHOD_REF(br_buffer_stored_gl, templateQuery),
    ._query = BR_CMETHOD_REF(br_object, query),
    ._queryBuffer = BR_CMETHOD_REF(br_object, queryBuffer),
    ._queryMany = BR_CMETHOD_REF(br_object, queryMany),
    ._queryManySize = BR_CMETHOD_REF(br_object, queryManySize),
    ._queryAll = BR_CMETHOD_REF(br_object, queryAll),
    ._queryAllSize = BR_CMETHOD_REF(br_object, queryAllSize),

    ._update = BR_CMETHOD_REF(br_buffer_stored_gl, update),
};
