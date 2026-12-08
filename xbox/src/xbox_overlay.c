/* xbox_overlay.c -- HD shapes and text for the port's menu (xbox_menu.c), over the game's picture.
 *
 * The same drawing as the other ports' menus (Diddy-Kong-Racing-X's dkr_overlay.c), on this port's D3D device: laid
 * out in 960x720, the game's 4:3 picture as it is at 720p, and drawn at the display's own resolution. The text is
 * Fredoka (xbox/fonts, SIL Open Font License), embedded by tools/build.py and rasterised with stb_truetype when the
 * menu opens: each size at the display pixels it covers, into an A8 atlas, so a glyph is drawn texel for pixel. The
 * atlases are let go when the menu closes (ovl_free): the menu costs no memory while the game runs. */
#include "xbox_dethrace.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <xtl.h>

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "stb/stb_truetype.h"

#include "menu_font.h" /* kMenuFontTtf */

#define ATLAS_W 512
#define ATLAS_H 512
#define FIRST_CHAR 32
#define CHAR_COUNT 95 /* printable ASCII */
#define MAX_TEXT 96   /* characters drawn at once */
#define ROUND_STEPS 6 /* segments in a rounded corner */
#define CIRCLE_STEPS 24

/* the sizes, in layout pixels (the line's height) */
static const float kFontSize[OVL_FONT_COUNT] = { 34.0f, 54.0f, 26.0f };
/* drawn twice, a display pixel apart: bolder, for reading across a room */
static const int kFontBold[OVL_FONT_COUNT] = { 1, 1, 0 };

typedef struct {
    IDirect3DTexture8* texture;
    stbtt_packedchar chars[CHAR_COUNT];
    float ascent, descent; /* display pixels */
    float scale;           /* the size it was made at, in display pixels a layout pixel */
} tOvl_font;

typedef struct {
    float x, y, z, rhw;
    DWORD colour;
    float u, v;
} tOvl_vertex;
#define OVL_FVF (D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1)

static IDirect3DDevice8* sDev;
static tOvl_font sFonts[OVL_FONT_COUNT];
static stbtt_fontinfo sInfo;
static int sFontState; /* 0 not tried, 1 made, -1 failed */
static float sLeft, sTop, sScale; /* the layout's (0,0) on the display, and display pixels a layout pixel */
static int sDispW, sDispH;
static IDirect3DTexture8* sBound;
static int sBoundSet;

static float disp_x(float x) {
    return sLeft + x * sScale;
}

static float disp_y(float y) {
    return sTop + y * sScale;
}

/* D3D's colours are 0xAARRGGBB too */
static void vert(tOvl_vertex* v, float dx, float dy, unsigned colour) {
    v->x = dx - 0.5f;
    v->y = dy - 0.5f;
    v->z = 0.0f;
    v->rhw = 1.0f;
    v->colour = colour;
    v->u = v->v = 0.0f;
}

static unsigned mix(unsigned a, unsigned b, float t) {
    unsigned out = 0;
    int shift;

    for (shift = 0; shift < 32; shift += 8) {
        float ca = (float)((a >> shift) & 0xFF), cb = (float)((b >> shift) & 0xFF);
        out |= ((unsigned)(ca + (cb - ca) * t + 0.5f) & 0xFF) << shift;
    }
    return out;
}

/* a texture (a font's alpha, tinted by the vertex colour) or none */
static void bind(IDirect3DTexture8* tex) {
    if (sBoundSet && tex == sBound) {
        return;
    }
    sBound = tex;
    sBoundSet = 1;
    IDirect3DDevice8_SetTexture(sDev, 0, (IDirect3DBaseTexture8*)tex);
    IDirect3DDevice8_SetTextureStageState(sDev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    IDirect3DDevice8_SetTextureStageState(sDev, 0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    IDirect3DDevice8_SetTextureStageState(sDev, 0, D3DTSS_ALPHAOP, tex != NULL ? D3DTOP_MODULATE : D3DTOP_SELECTARG1);
    IDirect3DDevice8_SetTextureStageState(sDev, 0, D3DTSS_ALPHAARG1, tex != NULL ? D3DTA_TEXTURE : D3DTA_DIFFUSE);
    IDirect3DDevice8_SetTextureStageState(sDev, 0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
}

static void draw(const tOvl_vertex* v, int count, IDirect3DTexture8* tex) {
    bind(tex);
    IDirect3DDevice8_DrawPrimitiveUP(sDev, D3DPT_TRIANGLELIST, count / 3, v, sizeof(*v));
}

void ovl_begin(void* d3d_device, float pic_x, float pic_y, float pic_w, float pic_h, int disp_w, int disp_h) {
    D3DVIEWPORT8 vp;

    sDev = (IDirect3DDevice8*)d3d_device;
    sScale = pic_h / OVL_H;
    sLeft = pic_x + (pic_w - OVL_W * sScale) * 0.5f;
    sTop = pic_y;
    sDispW = disp_w;
    sDispH = disp_h;
    sBoundSet = 0;
    vp.X = 0;
    vp.Y = 0;
    vp.Width = disp_w;
    vp.Height = disp_h;
    vp.MinZ = 0.0f;
    vp.MaxZ = 1.0f;
    IDirect3DDevice8_SetViewport(sDev, &vp);
    IDirect3DDevice8_SetVertexShader(sDev, OVL_FVF);
    IDirect3DDevice8_SetRenderState(sDev, D3DRS_LIGHTING, FALSE);
    IDirect3DDevice8_SetRenderState(sDev, D3DRS_CULLMODE, D3DCULL_NONE);
    IDirect3DDevice8_SetRenderState(sDev, D3DRS_ZENABLE, D3DZB_FALSE);
    IDirect3DDevice8_SetRenderState(sDev, D3DRS_FOGENABLE, FALSE);
    IDirect3DDevice8_SetRenderState(sDev, D3DRS_SPECULARENABLE, FALSE);
    IDirect3DDevice8_SetRenderState(sDev, D3DRS_ALPHATESTENABLE, FALSE);
    IDirect3DDevice8_SetRenderState(sDev, D3DRS_STENCILENABLE, FALSE);
    IDirect3DDevice8_SetRenderState(sDev, D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_ALL);
    IDirect3DDevice8_SetRenderState(sDev, D3DRS_ALPHABLENDENABLE, TRUE);
    IDirect3DDevice8_SetRenderState(sDev, D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    IDirect3DDevice8_SetRenderState(sDev, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    IDirect3DDevice8_SetTextureStageState(sDev, 0, D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP);
    IDirect3DDevice8_SetTextureStageState(sDev, 0, D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP);
    IDirect3DDevice8_SetTextureStageState(sDev, 0, D3DTSS_MAGFILTER, D3DTEXF_POINT);
    IDirect3DDevice8_SetTextureStageState(sDev, 0, D3DTSS_MINFILTER, D3DTEXF_POINT);
    IDirect3DDevice8_SetTextureStageState(sDev, 0, D3DTSS_MIPFILTER, D3DTEXF_NONE);
    IDirect3DDevice8_SetTextureStageState(sDev, 0, D3DTSS_TEXCOORDINDEX, 0);
    IDirect3DDevice8_SetTextureStageState(sDev, 0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
    IDirect3DDevice8_SetTextureStageState(sDev, 0, D3DTSS_COLORKEYOP, D3DTCOLORKEYOP_DISABLE);
    IDirect3DDevice8_SetTextureStageState(sDev, 1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    IDirect3DDevice8_SetTextureStageState(sDev, 1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
}

void ovl_end(void) {
    IDirect3DDevice8_SetTexture(sDev, 0, NULL);
    IDirect3DDevice8_SetRenderState(sDev, D3DRS_ALPHABLENDENABLE, FALSE);
    IDirect3DDevice8_SetTextureStageState(sDev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    IDirect3DDevice8_SetTextureStageState(sDev, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice8_SetTextureStageState(sDev, 0, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    sBoundSet = 0;
}

void ovl_rect(float x0, float y0, float x1, float y1, unsigned top, unsigned bottom) {
    tOvl_vertex q[6];
    float l, t, r, b;

    /* across the whole layout: across the whole display, a 16:9 one too */
    if (x0 <= 0.0f && x1 >= OVL_W && y0 <= 0.0f && y1 >= OVL_H) {
        l = 0.0f;
        r = (float)sDispW;
        t = 0.0f;
        b = (float)sDispH;
    } else {
        /* on whole display pixels, for clean edges */
        l = floorf(disp_x(x0) + 0.5f);
        r = floorf(disp_x(x1) + 0.5f);
        t = floorf(disp_y(y0) + 0.5f);
        b = floorf(disp_y(y1) + 0.5f);
    }
    vert(&q[0], l, t, top);
    vert(&q[1], r, t, top);
    vert(&q[2], r, b, bottom);
    vert(&q[3], l, t, top);
    vert(&q[4], r, b, bottom);
    vert(&q[5], l, b, bottom);
    draw(q, 6, NULL);
}

void ovl_round_rect(float x0, float y0, float x1, float y1, float radius, unsigned top, unsigned bottom) {
    /* the outline, corner by corner, then a fan from the middle */
    static const float kCorner[4][2] = { { 1, -1 }, { 1, 1 }, { -1, 1 }, { -1, -1 } };
    float px[4 * (ROUND_STEPS + 1)], py[4 * (ROUND_STEPS + 1)];
    tOvl_vertex tris[3 * 4 * (ROUND_STEPS + 1)];
    float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
    float h = y1 - y0;
    int n = 0, c, s, i, k = 0;

    if (radius * 2.0f > x1 - x0) {
        radius = (x1 - x0) * 0.5f;
    }
    if (radius * 2.0f > h) {
        radius = h * 0.5f;
    }
    for (c = 0; c < 4; c++) {
        /* the corner's centre, and its quarter turn: top right, bottom right, bottom left, top left */
        float ox = kCorner[c][0] > 0 ? x1 - radius : x0 + radius;
        float oy = kCorner[c][1] > 0 ? y1 - radius : y0 + radius;
        float a0 = -1.5707963f + c * 1.5707963f;

        for (s = 0; s <= ROUND_STEPS; s++) {
            float a = a0 + 1.5707963f * s / ROUND_STEPS;
            px[n] = ox + cosf(a) * radius;
            py[n] = oy + sinf(a) * radius;
            n++;
        }
    }
    for (i = 0; i < n; i++) {
        int j = (i + 1) % n;
        vert(&tris[k++], disp_x(cx), disp_y(cy), mix(top, bottom, (cy - y0) / h));
        vert(&tris[k++], disp_x(px[i]), disp_y(py[i]), mix(top, bottom, (py[i] - y0) / h));
        vert(&tris[k++], disp_x(px[j]), disp_y(py[j]), mix(top, bottom, (py[j] - y0) / h));
    }
    draw(tris, k, NULL);
}

void ovl_circle(float cx, float cy, float radius, unsigned colour) {
    tOvl_vertex tris[3 * CIRCLE_STEPS];
    int i, k = 0;

    for (i = 0; i < CIRCLE_STEPS; i++) {
        float a0 = 6.2831853f * i / CIRCLE_STEPS, a1 = 6.2831853f * (i + 1) / CIRCLE_STEPS;
        vert(&tris[k++], disp_x(cx), disp_y(cy), colour);
        vert(&tris[k++], disp_x(cx + cosf(a0) * radius), disp_y(cy + sinf(a0) * radius), colour);
        vert(&tris[k++], disp_x(cx + cosf(a1) * radius), disp_y(cy + sinf(a1) * radius), colour);
    }
    draw(tris, k, NULL);
}

void ovl_tri(float x0, float y0, float x1, float y1, float x2, float y2, unsigned colour) {
    tOvl_vertex t[3];

    vert(&t[0], disp_x(x0), disp_y(y0), colour);
    vert(&t[1], disp_x(x1), disp_y(y1), colour);
    vert(&t[2], disp_x(x2), disp_y(y2), colour);
    draw(t, 3, NULL);
}

/* Each size rasterised for this display: glyphs whose alpha is their coverage, which the vertex colour tints. */
static int fonts_make(void) {
    int f, y, ascent, descent, gap;

    if (sFontState) {
        return sFontState > 0;
    }
    sFontState = -1;
    if (sDev == NULL || !stbtt_InitFont(&sInfo, kMenuFontTtf, stbtt_GetFontOffsetForIndex(kMenuFontTtf, 0))) {
        return 0;
    }
    stbtt_GetFontVMetrics(&sInfo, &ascent, &descent, &gap);
    for (f = 0; f < OVL_FONT_COUNT; f++) {
        tOvl_font* font = &sFonts[f];
        float px = kFontSize[f] * sScale;
        float em = stbtt_ScaleForPixelHeight(&sInfo, px);
        unsigned char* alpha = (unsigned char*)calloc(ATLAS_W * ATLAS_H, 1);
        stbtt_pack_context pc;
        D3DLOCKED_RECT lr;

        if (alpha == NULL) {
            ovl_free();
            return 0;
        }
        if (!stbtt_PackBegin(&pc, alpha, ATLAS_W, ATLAS_H, 0, 1, NULL)) {
            free(alpha);
            ovl_free();
            return 0;
        }
        stbtt_PackFontRange(&pc, kMenuFontTtf, 0, px, FIRST_CHAR, CHAR_COUNT, font->chars);
        stbtt_PackEnd(&pc);
        if (FAILED(IDirect3DDevice8_CreateTexture(sDev, ATLAS_W, ATLAS_H, 1, 0, D3DFMT_LIN_A8, 0, &font->texture))) {
            font->texture = NULL;
            free(alpha);
            ovl_free();
            return 0;
        }
        IDirect3DTexture8_LockRect(font->texture, 0, &lr, NULL, 0);
        for (y = 0; y < ATLAS_H; y++) {
            memcpy((char*)lr.pBits + y * lr.Pitch, alpha + y * ATLAS_W, ATLAS_W);
        }
        IDirect3DTexture8_UnlockRect(font->texture, 0);
        free(alpha);
        font->ascent = ascent * em;
        font->descent = descent * em;
        font->scale = sScale;
    }
    sFontState = 1;
    return 1;
}

/* the fonts' textures: made again the next time the menu draws */
void ovl_free(void) {
    int f;

    if (sDev != NULL) {
        IDirect3DDevice8_SetTexture(sDev, 0, NULL);
        IDirect3DDevice8_BlockUntilIdle(sDev);
    }
    for (f = 0; f < OVL_FONT_COUNT; f++) {
        if (sFonts[f].texture != NULL) {
            IDirect3DTexture8_Release(sFonts[f].texture);
            sFonts[f].texture = NULL;
        }
    }
    sFontState = 0;
    sBoundSet = 0;
}

float ovl_text_width(int font, const char* text) {
    float x = 0.0f;
    int prev = 0;

    if (font < 0 || font >= OVL_FONT_COUNT || !fonts_make()) {
        return 0.0f;
    }
    for (; *text; text++) {
        int c = (unsigned char)*text;
        if (c < FIRST_CHAR || c >= FIRST_CHAR + CHAR_COUNT) {
            continue;
        }
        if (prev) {
            x += stbtt_GetCodepointKernAdvance(&sInfo, prev, c)
                * stbtt_ScaleForPixelHeight(&sInfo, kFontSize[font] * sFonts[font].scale);
        }
        x += sFonts[font].chars[c - FIRST_CHAR].xadvance;
        prev = c;
    }
    /* display pixels, back to the layout's */
    return x / sFonts[font].scale;
}

void ovl_text(int font, float x, float y, const char* text, unsigned colour, int align) {
    /* static: too big for a small stack, and the menu draws on one thread */
    static tOvl_vertex verts[6 * MAX_TEXT];
    tOvl_font* f;
    float pen, base, width, em;
    int n = 0, prev = 0, i;

    if (font < 0 || font >= OVL_FONT_COUNT || !fonts_make() || sFonts[font].texture == NULL) {
        return;
    }
    f = &sFonts[font];
    width = ovl_text_width(font, text);
    if (align == OVL_ALIGN_CENTRE) {
        x -= width * 0.5f;
    } else if (align == OVL_ALIGN_RIGHT) {
        x -= width;
    }
    pen = floorf(disp_x(x) + 0.5f);
    base = floorf(disp_y(y) + (f->ascent + f->descent) * 0.5f + 0.5f);
    em = stbtt_ScaleForPixelHeight(&sInfo, kFontSize[font] * f->scale);
    for (; *text && n < MAX_TEXT; text++) {
        int c = (unsigned char)*text;
        stbtt_aligned_quad q;
        float gx = 0.0f, gy = 0.0f;

        if (c < FIRST_CHAR || c >= FIRST_CHAR + CHAR_COUNT) {
            continue;
        }
        if (prev) {
            pen += floorf(stbtt_GetCodepointKernAdvance(&sInfo, prev, c) * em + 0.5f);
        }
        prev = c;
        stbtt_GetPackedQuad(f->chars, ATLAS_W, ATLAS_H, c - FIRST_CHAR, &gx, &gy, &q, 1);
        if (q.x1 > q.x0) {
            tOvl_vertex* v = &verts[n * 6];
            /* a linear texture takes texel coordinates */
            float s0 = q.s0 * ATLAS_W, s1 = q.s1 * ATLAS_W, t0 = q.t0 * ATLAS_H, t1 = q.t1 * ATLAS_H;

            vert(&v[0], pen + q.x0, base + q.y0, colour);
            vert(&v[1], pen + q.x1, base + q.y0, colour);
            vert(&v[2], pen + q.x1, base + q.y1, colour);
            vert(&v[3], pen + q.x0, base + q.y0, colour);
            vert(&v[4], pen + q.x1, base + q.y1, colour);
            vert(&v[5], pen + q.x0, base + q.y1, colour);
            v[0].u = s0; v[0].v = t0;
            v[1].u = s1; v[1].v = t0;
            v[2].u = s1; v[2].v = t1;
            v[3].u = s0; v[3].v = t0;
            v[4].u = s1; v[4].v = t1;
            v[5].u = s0; v[5].v = t1;
            n++;
        }
        pen += floorf(f->chars[c - FIRST_CHAR].xadvance + 0.5f);
    }
    if (n > 0) {
        draw(verts, n * 6, f->texture);
        if (kFontBold[font]) {
            for (i = 0; i < n * 6; i++) {
                verts[i].x += 1.0f; /* one display pixel on */
            }
            draw(verts, n * 6, f->texture);
        }
    }
}
