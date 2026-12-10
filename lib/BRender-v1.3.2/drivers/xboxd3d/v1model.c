/*
 * Drawing a model group: BRender's state as the NV2A's fixed function (what glrend's shaders do).
 *
 *  colour:  textured: the texture, times the prelit vertex colour (lit, prelit) or the surface colour (lit);
 *           untextured: the surface colour, times the vertex colour when lit and prelit;
 *           lit with a diffuse factor and a light on: the lights per vertex, as softrend (draw_shaded)
 *  alpha:   the primitive's alpha when blending; colour-keyed textures lose their black texels (alpha 0 in the
 *           palette, alpha test)
 *  fog:     glrend's exp2 of depth over yon, as table fog on eye depth
 *  culling: none, as glrend (matches the 3dfx drivers)
 */
#include "brassert.h"
#include "drv.h"
#include <math.h>
#include <string.h>

/* glrend: the 3dfx driver's fog table, approximated */
#define FOGGING_EMULATE_3DFX_DENSITY_MULTIPLIER 80

/* ---------------------------------------------------------------- a cache of what the device has */

#define RS_CACHE 256
#define TSS_CACHE 32

static struct {
    br_boolean valid;
    DWORD rs[RS_CACHE];
    br_boolean rs_set[RS_CACHE];
    DWORD tss[TSS_CACHE];
    br_boolean tss_set[TSS_CACHE];
    IDirect3DBaseTexture8* tex;
    IDirect3DPalette8* pal;
    IDirect3DVertexBuffer8* vb;
    br_matrix4 world;
    br_matrix4 proj;
    br_boolean world_set, proj_set;
    br_matrix23 map;
    br_boolean map_set, map_on;
} sCache;

void StoredGLInvalidate(void) {
    memset(&sCache, 0, sizeof(sCache));
}

/* a vertex buffer header about to be reused for another: not taken for the one already set */
void StoredGLForgetVertexBuffer(IDirect3DVertexBuffer8* vb) {
    if (sCache.vb == vb)
        sCache.vb = NULL;
}

static void rs(IDirect3DDevice8* dev, D3DRENDERSTATETYPE s, DWORD v) {
    if ((unsigned)s < RS_CACHE) {
        if (sCache.rs_set[s] && sCache.rs[s] == v)
            return;
        sCache.rs[s] = v;
        sCache.rs_set[s] = BR_TRUE;
    }
    IDirect3DDevice8_SetRenderState(dev, s, v);
}

static void tss(IDirect3DDevice8* dev, D3DTEXTURESTAGESTATETYPE s, DWORD v) {
    if ((unsigned)s < TSS_CACHE) {
        if (sCache.tss_set[s] && sCache.tss[s] == v)
            return;
        sCache.tss[s] = v;
        sCache.tss_set[s] = BR_TRUE;
    }
    IDirect3DDevice8_SetTextureStageState(dev, 0, s, v);
}

static DWORD f2dw(float f) {
    DWORD d;
    memcpy(&d, &f, 4);
    return d;
}

static DWORD byte_of(float f) {
    int i = (int)(f * 255.0f + 0.5f);
    return (DWORD)(i < 0 ? 0 : i > 255 ? 255 : i);
}

/* ---------------------------------------------------------------- state */

static void apply_blend_mode(IDirect3DDevice8* dev, const state_stack* self) {
    switch (self->prim.blend_mode) {
    default:
    case BRT_BLEND_STANDARD:
    case BRT_BLEND_DIMMED:
        /* 3dfx blending mode 1: alpha * src + (1 - alpha) * dest */
        rs(dev, D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
        rs(dev, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
        break;
    case BRT_BLEND_SUMMED:
        /* 3dfx blending mode 4: alpha * src + dest */
        rs(dev, D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
        rs(dev, D3DRS_DESTBLEND, D3DBLEND_ONE);
        break;
    case BRT_BLEND_PREMULTIPLIED:
        /* 3dfx blending mode 2: src + (1 - alpha) * dest */
        rs(dev, D3DRS_SRCBLEND, D3DBLEND_ONE);
        rs(dev, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
        break;
    }
}

static DWORD depth_func(br_token t) {
    switch (t) {
    case BRT_LESS:
        return D3DCMP_LESS;
    case BRT_GREATER:
        return D3DCMP_GREATER;
    case BRT_LESS_OR_EQUAL:
        return D3DCMP_LESSEQUAL;
    case BRT_GREATER_OR_EQUAL:
        return D3DCMP_GREATEREQUAL;
    case BRT_EQUAL:
        return D3DCMP_EQUAL;
    case BRT_NOT_EQUAL:
        return D3DCMP_NOTEQUAL;
    case BRT_NEVER:
        return D3DCMP_NEVER;
    case BRT_ALWAYS:
        return D3DCMP_ALWAYS;
    default:
        return D3DCMP_LESS;
    }
}

/*
 * The surface's map transform (the funkotronics' scrolling textures, the sky's turn): D3D's texture transform, which
 * takes a 2D coordinate as (u, v, 1) as BRender does (softrend's APPLY_UV): u' = u m00 + v m10 + m20.
 */
static void set_map_transform(IDirect3DDevice8* dev, const br_matrix23* m) {
    br_boolean on = m->m[0][0] != 1.0f || m->m[0][1] != 0.0f || m->m[1][0] != 0.0f || m->m[1][1] != 1.0f
        || m->m[2][0] != 0.0f || m->m[2][1] != 0.0f;

    if (on && (!sCache.map_set || memcmp(&sCache.map, m, sizeof(*m)) != 0)) {
        D3DMATRIX t;
        memset(&t, 0, sizeof(t));
        t._11 = m->m[0][0];
        t._12 = m->m[0][1];
        t._21 = m->m[1][0];
        t._22 = m->m[1][1];
        t._31 = m->m[2][0];
        t._32 = m->m[2][1];
        t._33 = 1.0f;
        t._44 = 1.0f;
        IDirect3DDevice8_SetTransform(dev, D3DTS_TEXTURE0, &t);
        sCache.map = *m;
        sCache.map_set = BR_TRUE;
    }
    if (on != sCache.map_on || !sCache.valid) {
        IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_TEXTURETRANSFORMFLAGS,
            on ? D3DTTFF_COUNT2 : D3DTTFF_DISABLE);
        sCache.map_on = on;
    }
}

/*
 * Lit, not prelit, with a diffuse factor and a light on: shaded per vertex (draw_shaded), its colour in the vertices.
 * Otherwise a lit surface is its colour times the ambient factor, as glrend (whose per-vertex lighting is compiled out).
 */
#define SHADE_MAX_VERTICES 1024

static br_boolean shaded(const br_renderer* renderer, const state_stack* st, const gl_groupinfo* groupinfo) {
    const struct v11group* gp = groupinfo->group;
    int i;

    if (!st->surface.lighting || st->surface.prelighting || st->surface.kd <= 0.0f
        || st->surface.mapping_source == BRT_ENVIRONMENT_LOCAL || st->surface.mapping_source == BRT_ENVIRONMENT_INFINITE
        || renderer->state.cache.scene.num_clip_planes != 0)
        return BR_FALSE;
    if (gp == NULL || gp->position == NULL || gp->normal == NULL || gp->vertex_numbers == NULL
        || gp->nvertices > SHADE_MAX_VERTICES)
        return BR_FALSE;
    for (i = 0; i < renderer->state.lights_used; i++) {
        br_token t = renderer->state.current->light[i].type;
        if (t == BRT_DIRECT || t == BRT_POINT || t == BRT_SPOT)
            return BR_TRUE;
    }
    return BR_FALSE;
}

static void apply_state(HVIDEO hVideo, br_renderer* renderer, const state_stack* state, br_device_pixelmap* screen,
    br_boolean shade) {
    IDirect3DDevice8* dev = hVideo->dev;
    state_cache* cache = &renderer->state.cache;
    br_boolean textured = BR_FALSE, keyed = BR_FALSE, mipped = BR_FALSE, blending, lighting, prelit;
    IDirect3DBaseTexture8* tex = NULL;
    IDirect3DPalette8* pal = NULL;
    float r = 0.0f, g = 1.0f, b = 1.0f, alpha = 1.0f;
    DWORD colour_op, colour_arg1, colour_arg2 = D3DTA_CURRENT, alpha_op, filter;
    br_boolean depth_valid = BR_TRUE, depth_test = BR_TRUE;

    /* surface */
    if (state->surface.colour_source == BRT_SURFACE) {
        br_uint_32 colour = state->surface.colour;
        r = BR_RED(colour) / 255.0f;
        g = BR_GRN(colour) / 255.0f;
        b = BR_BLU(colour) / 255.0f;
    }
    lighting = state->surface.lighting != 0;
    prelit = state->surface.prelighting != 0;
    /* lit and not prelit: scaled by the ambient factor, as glrend's fragment stage (car shadows, track lights) */
    if (lighting && !prelit && !shade) {
        float ka = state->surface.ka;
        r *= ka;
        g *= ka;
        b *= ka;
    }
    /* primitive */
    rs(dev, D3DRS_COLORWRITEENABLE, (state->prim.flags & PRIMF_COLOUR_WRITE) ? D3DCOLORWRITEENABLE_ALL : 0);
    if (state->prim.colour_map != NULL) {
        br_buffer_stored* cm = state->prim.colour_map;
        tex = (IDirect3DBaseTexture8*)BufferStoredGLGetTexture(cm);
        if (tex != NULL) {
            textured = BR_TRUE;
            mipped = cm->mipped;
            keyed = (state->prim.flags & PRIMF_COLOUR_KEY) != 0;
            if (cm->palette_pointer != NULL)
                pal = VIDEO_Palette(hVideo, cm->palette_pointer);
        }
    }
    blending = (state->prim.flags & PRIMF_BLEND) || (state->prim.colour_map != NULL && state->prim.colour_map->blended);
    if (blending)
        alpha = state->prim.alpha_val / 255.0f;

    if (sCache.tex != tex) {
        IDirect3DDevice8_SetTexture(dev, 0, tex);
        sCache.tex = tex;
    }
    if (pal != NULL && sCache.pal != pal) {
        IDirect3DDevice8_SetPalette(dev, 0, pal);
        sCache.pal = pal;
    }
    set_map_transform(dev, &state->surface.map_transform);

    if (shade) {
        /* the vertices have the lit surface colour */
        colour_arg1 = textured ? D3DTA_TEXTURE : D3DTA_DIFFUSE;
        colour_op = textured ? D3DTOP_MODULATE : D3DTOP_SELECTARG1;
        colour_arg2 = D3DTA_DIFFUSE;
    } else if (textured) {
        colour_arg1 = D3DTA_TEXTURE;
        if (!lighting) {
            colour_op = D3DTOP_SELECTARG1;
        } else {
            colour_op = D3DTOP_MODULATE;
            colour_arg2 = prelit ? D3DTA_DIFFUSE : D3DTA_TFACTOR;
        }
    } else {
        colour_arg1 = D3DTA_TFACTOR;
        if (lighting && prelit) {
            colour_op = D3DTOP_MODULATE;
            colour_arg2 = D3DTA_DIFFUSE;
        } else {
            colour_op = D3DTOP_SELECTARG1;
        }
    }
    tss(dev, D3DTSS_COLOROP, colour_op);
    tss(dev, D3DTSS_COLORARG1, colour_arg1);
    tss(dev, D3DTSS_COLORARG2, colour_arg2);
    if (textured && keyed) {
        alpha_op = D3DTOP_MODULATE;
        tss(dev, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
        tss(dev, D3DTSS_ALPHAARG2, D3DTA_TFACTOR);
    } else {
        alpha_op = D3DTOP_SELECTARG1;
        tss(dev, D3DTSS_ALPHAARG1, D3DTA_TFACTOR);
    }
    tss(dev, D3DTSS_ALPHAOP, alpha_op);
    rs(dev, D3DRS_TEXTUREFACTOR, (byte_of(alpha) << 24) | (byte_of(r) << 16) | (byte_of(g) << 8) | byte_of(b));
    rs(dev, D3DRS_ALPHATESTENABLE, textured && keyed);

    filter = state->prim.filter == BRT_LINEAR ? D3DTEXF_LINEAR : D3DTEXF_POINT;
    tss(dev, D3DTSS_MAGFILTER, filter);
    tss(dev, D3DTSS_MINFILTER, filter);
    /* mipmapped materials (as the 3dfx renderer): the nearest level, both nearest and blended if MIP_INTERPOLATION */
    tss(dev, D3DTSS_MIPFILTER, !(mipped && state->prim.antialias == BRT_LINEAR) ? D3DTEXF_NONE
            : state->prim.mip_filter == BRT_LINEAR                          ? D3DTEXF_LINEAR
                                                                              : D3DTEXF_POINT);

    rs(dev, D3DRS_ALPHABLENDENABLE, blending);
    if (blending)
        apply_blend_mode(dev, state);

    /* fog: glrend's 1 - exp(-density (z / yon)^2) is D3D's exp2 with density sqrt(density) / yon */
    if (state->prim.fog_enabled && state->prim.fog_max > 0.0f && cache->scene.yon_z > 0.0f) {
        float density = (1.0f / state->prim.fog_max) * FOGGING_EMULATE_3DFX_DENSITY_MULTIPLIER;
        rs(dev, D3DRS_FOGENABLE, TRUE);
        rs(dev, D3DRS_FOGTABLEMODE, D3DFOG_EXP2);
        rs(dev, D3DRS_FOGDENSITY, f2dw(sqrtf(density) / cache->scene.yon_z));
        rs(dev, D3DRS_FOGCOLOR, 0xFF000000u | (state->prim.fog_colour & 0x00FFFFFF));
    } else {
        rs(dev, D3DRS_FOGENABLE, FALSE);
    }

    /* depth */
    if (state->valid & MASK_STATE_OUTPUT)
        depth_valid = state->output.depth != NULL;
    if (state->surface.force_front || state->surface.force_back)
        depth_test = BR_FALSE;
    if (depth_valid)
        /* w-buffered, as the 3dfx cards: the 16-bit depth buffer keeps its precision out to yon */
        rs(dev, D3DRS_ZENABLE, depth_test ? D3DZB_USEW : D3DZB_FALSE);
    rs(dev, D3DRS_ZWRITEENABLE, (state->prim.flags & PRIMF_DEPTH_WRITE) ? TRUE : FALSE);
    rs(dev, D3DRS_ZFUNC, depth_func(state->prim.depth_test));
}

static void apply_fixed(IDirect3DDevice8* dev) {
    rs(dev, D3DRS_LIGHTING, FALSE);
    rs(dev, D3DRS_CULLMODE, D3DCULL_NONE);
    rs(dev, D3DRS_ALPHAFUNC, D3DCMP_GREATER);
    rs(dev, D3DRS_ALPHAREF, 0);
    tss(dev, D3DTSS_ADDRESSU, D3DTADDRESS_WRAP);
    tss(dev, D3DTSS_ADDRESSV, D3DTADDRESS_WRAP);
    tss(dev, D3DTSS_TEXCOORDINDEX, 0);
    tss(dev, D3DTSS_COLORKEYOP, D3DTCOLORKEYOP_DISABLE);
    if (!sCache.valid) {
        IDirect3DDevice8_SetTextureStageState(dev, 1, D3DTSS_COLOROP, D3DTOP_DISABLE);
        IDirect3DDevice8_SetTextureStageState(dev, 1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
        sCache.valid = BR_TRUE;
    }
}

static void set_matrices(IDirect3DDevice8* dev, state_cache* cache) {
    /*
     * BRender's eye looks down -Z and its projection makes w = -z; D3D wants a projection with _34 = +1 for
     * eye-depth (W) fog: z is flipped in both, which leaves the picture as it was.
     */
    br_matrix4 world = cache->model.mv;
    br_matrix4 proj = cache->model.p;
    int i;

    for (i = 0; i < 4; i++)
        world.m[i][2] = -world.m[i][2];
    for (i = 0; i < 4; i++)
        proj.m[2][i] = -proj.m[2][i];

    if (!sCache.world_set || memcmp(&sCache.world, &world, sizeof(world)) != 0) {
        IDirect3DDevice8_SetTransform(dev, D3DTS_WORLD, (const D3DMATRIX*)&world);
        sCache.world = world;
        sCache.world_set = BR_TRUE;
    }
    if (!sCache.proj_set || memcmp(&sCache.proj, &proj, sizeof(proj)) != 0) {
        IDirect3DDevice8_SetTransform(dev, D3DTS_PROJECTION, (const D3DMATRIX*)&proj);
        sCache.proj = proj;
        sCache.proj_set = BR_TRUE;
    }
}

/*
 * Environment mapping, as the 3dfx game's front end (softrend's SurfaceMapEnvironmentLocal/Infinite) per vertex: the
 * eye reflected in the normal, turned into the environment's frame, then u from its bearing and v from its height.
 * The vertices go inline (DrawIndexedVerticesUP), so the stored ones the GPU may still be reading are left alone; the
 * map transform is the texture transform, as for every group.
 */
#define ENV_MAX_VERTICES 1024
static gl_vertex_f sEnvVertices[ENV_MAX_VERTICES];

static br_boolean draw_environment(IDirect3DDevice8* dev, br_renderer* renderer, const state_stack* st,
    const gl_groupinfo* groupinfo) {
    const struct v11group* gp = groupinfo->group;
    state_cache* cache = &renderer->state.cache;
    state_matrix* mx = &renderer->state.current->matrix;
    br_boolean local = st->surface.mapping_source == BRT_ENVIRONMENT_LOCAL;
    br_boolean frame = mx->view_to_environment_hint != BRT_DONT_CARE;
    const br_matrix4* em = &cache->model.environment;
    br_vector4 eye_m;
    br_vector3 eye_n;
    float l;
    int i;

    if (gp == NULL || gp->normal == NULL || gp->position == NULL || gp->nvertices > ENV_MAX_VERTICES)
        return BR_FALSE;

    StateGLUpdateModel(cache, mx);
    eye_m = cache->model.eye_m;
    l = sqrtf(eye_m.v[0] * eye_m.v[0] + eye_m.v[1] * eye_m.v[1] + eye_m.v[2] * eye_m.v[2]);
    l = l > 0.0f ? 1.0f / l : 0.0f;
    eye_n.v[0] = eye_m.v[0] * l;
    eye_n.v[1] = eye_m.v[1] * l;
    eye_n.v[2] = eye_m.v[2] * l;

    for (i = 0; i < gp->nvertices; i++) {
        const br_vector3* p = &gp->position[i];
        const br_vector3* n = &gp->normal[i];
        gl_vertex_f* out = &sEnvVertices[i];
        float e[3], r[3], wr[3], d, cu;

        if (local) {
            /* the eye from the vertex (a parallel view has the eye as a direction, w 0) */
            float w = eye_m.v[3];
            e[0] = eye_m.v[0] - p->v[0] * w;
            e[1] = eye_m.v[1] - p->v[1] * w;
            e[2] = eye_m.v[2] - p->v[2] * w;
            l = sqrtf(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
            l = l > 0.0f ? 1.0f / l : 0.0f;
            e[0] *= l;
            e[1] *= l;
            e[2] *= l;
        } else {
            e[0] = eye_n.v[0];
            e[1] = eye_n.v[1];
            e[2] = eye_n.v[2];
        }
        /* R = 2N(N.E) - E */
        d = 2.0f * (e[0] * n->v[0] + e[1] * n->v[1] + e[2] * n->v[2]);
        r[0] = n->v[0] * d - e[0];
        r[1] = n->v[1] * d - e[1];
        r[2] = n->v[2] * d - e[2];
        if (frame) {
            wr[0] = r[0] * em->m[0][0] + r[1] * em->m[1][0] + r[2] * em->m[2][0];
            wr[1] = r[0] * em->m[0][1] + r[1] * em->m[1][1] + r[2] * em->m[2][1];
            wr[2] = r[0] * em->m[0][2] + r[1] * em->m[1][2] + r[2] * em->m[2][2];
            l = sqrtf(wr[0] * wr[0] + wr[1] * wr[1] + wr[2] * wr[2]);
            l = l > 0.0f ? 1.0f / l : 0.0f;
            wr[0] *= l;
            wr[1] *= l;
            wr[2] *= l;
        } else {
            wr[0] = r[0];
            wr[1] = r[1];
            wr[2] = r[2];
        }
        /* BrAngleToScalar(BR_ATAN2(x, -z)): the bearing as a turn, 0 up to 1 */
        cu = atan2f(wr[0], -wr[2]) * 0.159154943f;
        if (cu < 0.0f)
            cu += 1.0f;

        out->x = p->v[0];
        out->y = p->v[1];
        out->z = p->v[2];
        out->colour = gp->vertex_colours != NULL ? (DWORD)gp->vertex_colours[i] : 0xFFFFFFFF;
        out->u = cu;
        out->v = -wr[1] * 0.5f + 0.5f;
    }

    IDirect3DDevice8_SetVertexShader(dev, GL_VERTEX_FVF);
    IDirect3DDevice8_DrawIndexedVerticesUP(dev, D3DPT_TRIANGLELIST, (UINT)gp->nfaces * 3, gp->vertex_numbers,
        sEnvVertices, sizeof(gl_vertex_f));
    /* an inline draw leaves stream 0 unset */
    sCache.vb = NULL;
    return BR_TRUE;
}

/*
 * The scene's clip planes (the game's car shadows: the faces under a car drawn again darkened, cut to the shadow's
 * outline). The NV2A's D3D has no user clip planes, so the group's triangles are cut on the CPU, as glrend's shader
 * keeps a pixel: dot(plane, the position times model-view times BRender's projection) >= 0. Each triangle is clipped
 * by each plane in turn (Sutherland-Hodgman), what is left drawn inline as a fan. Only shadows use clip planes, a
 * few dozen triangles a frame.
 */
#define CLIP_MAX_POLY (3 + MAX_STATE_CLIP_PLANES)
#define CLIP_MAX_OUT 1536

typedef struct {
    float p[3], c[4], uv[2], col[4];
} clip_vertex;

static gl_vertex_f sClipOut[CLIP_MAX_OUT];

static void clip_lerp(clip_vertex* out, const clip_vertex* a, const clip_vertex* b, float t) {
    int k;
    for (k = 0; k < 3; k++)
        out->p[k] = a->p[k] + (b->p[k] - a->p[k]) * t;
    for (k = 0; k < 4; k++) {
        out->c[k] = a->c[k] + (b->c[k] - a->c[k]) * t;
        out->col[k] = a->col[k] + (b->col[k] - a->col[k]) * t;
    }
    for (k = 0; k < 2; k++)
        out->uv[k] = a->uv[k] + (b->uv[k] - a->uv[k]) * t;
}

static DWORD clip_colour(const float* col) {
    return (byte_of(col[0]) << 24) | (byte_of(col[1]) << 16) | (byte_of(col[2]) << 8) | byte_of(col[3]);
}

static br_boolean draw_clipped(IDirect3DDevice8* dev, state_cache* cache, const gl_groupinfo* groupinfo) {
    const struct v11group* gp = groupinfo->group;
    const br_vector4* planes = cache->scene.clip_planes;
    int nplanes = (int)cache->scene.num_clip_planes;
    br_matrix4 m;
    int f, n = 0;

    if (gp == NULL || gp->position == NULL || gp->vertex_numbers == NULL)
        return BR_FALSE;

    /* BRender's row vectors: the position times model-view times projection */
    BrMatrix4Mul(&m, &cache->model.mv, &cache->model.p_br);

    for (f = 0; f < gp->nfaces; f++) {
        clip_vertex buf[2][CLIP_MAX_POLY];
        clip_vertex *in = buf[0], *out = buf[1], *t;
        int count = 3, i, pl;

        for (i = 0; i < 3; i++) {
            int vn = gp->vertex_numbers[f].v[i];
            const br_vector3* p = &gp->position[vn];
            br_colour c = gp->vertex_colours != NULL ? gp->vertex_colours[vn] : 0xFFFFFFFF;
            clip_vertex* v = &in[i];
            int j;

            v->p[0] = p->v[0];
            v->p[1] = p->v[1];
            v->p[2] = p->v[2];
            for (j = 0; j < 4; j++)
                v->c[j] = p->v[0] * m.m[0][j] + p->v[1] * m.m[1][j] + p->v[2] * m.m[2][j] + m.m[3][j];
            v->uv[0] = gp->map != NULL ? gp->map[vn].v[0] : 0.0f;
            v->uv[1] = gp->map != NULL ? gp->map[vn].v[1] : 0.0f;
            v->col[0] = ((c >> 24) & 0xFF) / 255.0f;
            v->col[1] = ((c >> 16) & 0xFF) / 255.0f;
            v->col[2] = ((c >> 8) & 0xFF) / 255.0f;
            v->col[3] = (c & 0xFF) / 255.0f;
        }

        for (pl = 0; pl < nplanes && count >= 3; pl++) {
            const br_vector4* q = &planes[pl];
            int kept = 0;
            for (i = 0; i < count; i++) {
                const clip_vertex* a = &in[i];
                const clip_vertex* b = &in[(i + 1) % count];
                float da = q->v[0] * a->c[0] + q->v[1] * a->c[1] + q->v[2] * a->c[2] + q->v[3] * a->c[3];
                float db = q->v[0] * b->c[0] + q->v[1] * b->c[1] + q->v[2] * b->c[2] + q->v[3] * b->c[3];
                if (da >= 0.0f)
                    out[kept++] = *a;
                if ((da >= 0.0f) != (db >= 0.0f))
                    clip_lerp(&out[kept++], a, b, da / (da - db));
            }
            count = kept;
            t = in;
            in = out;
            out = t;
        }

        for (i = 1; i + 1 < count; i++) {
            const clip_vertex* tri[3] = { &in[0], &in[i], &in[i + 1] };
            int k;
            if (n + 3 > CLIP_MAX_OUT) {
                IDirect3DDevice8_SetVertexShader(dev, GL_VERTEX_FVF);
                IDirect3DDevice8_DrawPrimitiveUP(dev, D3DPT_TRIANGLELIST, n / 3, sClipOut, sizeof(gl_vertex_f));
                n = 0;
            }
            for (k = 0; k < 3; k++, n++) {
                sClipOut[n].x = tri[k]->p[0];
                sClipOut[n].y = tri[k]->p[1];
                sClipOut[n].z = tri[k]->p[2];
                sClipOut[n].colour = clip_colour(tri[k]->col);
                sClipOut[n].u = tri[k]->uv[0];
                sClipOut[n].v = tri[k]->uv[1];
            }
        }
    }
    if (n > 0) {
        IDirect3DDevice8_SetVertexShader(dev, GL_VERTEX_FVF);
        IDirect3DDevice8_DrawPrimitiveUP(dev, D3DPT_TRIANGLELIST, n / 3, sClipOut, sizeof(gl_vertex_f));
    }
    /* an inline draw leaves stream 0 unset */
    sCache.vb = NULL;
    return BR_TRUE;
}

/*
 * BRender's lighting as softrend does it, per vertex in model space: the ambient factor (times the ambient lights, if
 * there are any), plus for each direct, point and spot light the diffuse factor times its intensity (1 / constant
 * attenuation) times the normal on the direction to it, in its colour; times the surface colour, at most 1. The
 * lights' directions and positions come in view space. No specular (Phong) part.
 */
typedef struct {
    br_token type;
    float d[3];      /* direct, spot: the light's direction, the way it is from what it lights */
    float p[3];      /* point, spot */
    float rgb[3];    /* colour times intensity */
    float cos_outer, cos_inner;
} shade_light;

static gl_vertex_f sShadeVertices[SHADE_MAX_VERTICES];

static void draw_shaded(IDirect3DDevice8* dev, br_renderer* renderer, const state_stack* st,
    const gl_groupinfo* groupinfo) {
    const struct v11group* gp = groupinfo->group;
    state_cache* cache = &renderer->state.cache;
    const br_matrix4* mv = &cache->model.mv;
    const br_matrix4* vm = &cache->model.view_to_model;
    shade_light lights[MAX_STATE_LIGHTS];
    float amb[3] = { 0.0f, 0.0f, 0.0f }, sr = 1.0f, sg = 1.0f, sb = 1.0f;
    float ka = st->surface.ka, kd = st->surface.kd;
    br_boolean ambient_light = BR_FALSE;
    int nl = 0, i, k;

    StateGLUpdateModel(cache, &renderer->state.current->matrix);
    if (st->surface.colour_source == BRT_SURFACE) {
        sr = BR_RED(st->surface.colour) / 255.0f;
        sg = BR_GRN(st->surface.colour) / 255.0f;
        sb = BR_BLU(st->surface.colour) / 255.0f;
    }

    for (i = 0; i < renderer->state.lights_used; i++) {
        const state_light* l = &renderer->state.current->light[i];
        shade_light* s = &lights[nl];
        float in = l->attenuation_c != 0.0f ? 1.0f / l->attenuation_c : 1.0f, len;
        float rgb[3] = { BR_RED(l->colour) / 255.0f * in, BR_GRN(l->colour) / 255.0f * in,
            BR_BLU(l->colour) / 255.0f * in };

        if (l->type == BRT_AMBIENT) {
            for (k = 0; k < 3; k++)
                amb[k] += ka * rgb[k];
            ambient_light = BR_TRUE;
            continue;
        }
        if (l->type != BRT_DIRECT && l->type != BRT_POINT && l->type != BRT_SPOT)
            continue;
        s->type = l->type;
        for (k = 0; k < 3; k++)
            s->rgb[k] = rgb[k];
        /* a direction into the model: times the transpose of model-to-view (softrend's BrMatrix34TApplyV) */
        for (k = 0; k < 3; k++)
            s->d[k] = mv->m[k][0] * l->direction.v[0] + mv->m[k][1] * l->direction.v[1] + mv->m[k][2] * l->direction.v[2];
        len = sqrtf(s->d[0] * s->d[0] + s->d[1] * s->d[1] + s->d[2] * s->d[2]);
        len = len > 0.0f ? 1.0f / len : 0.0f;
        for (k = 0; k < 3; k++)
            s->d[k] *= len;
        for (k = 0; k < 3; k++)
            s->p[k] = l->position.v[0] * vm->m[0][k] + l->position.v[1] * vm->m[1][k] + l->position.v[2] * vm->m[2][k]
                + vm->m[3][k];
        s->cos_outer = l->spot_outer;
        s->cos_inner = l->spot_inner;
        nl++;
    }
    if (!ambient_light)
        amb[0] = amb[1] = amb[2] = ka;

    for (i = 0; i < gp->nvertices; i++) {
        const br_vector3* p = &gp->position[i];
        const br_vector3* n = &gp->normal[i];
        gl_vertex_f* out = &sShadeVertices[i];
        float c[3] = { amb[0], amb[1], amb[2] };
        int j;

        for (j = 0; j < nl; j++) {
            const shade_light* s = &lights[j];
            float dot, f = kd;
            if (s->type == BRT_DIRECT) {
                dot = n->v[0] * s->d[0] + n->v[1] * s->d[1] + n->v[2] * s->d[2];
            } else {
                float e[3] = { s->p[0] - p->v[0], s->p[1] - p->v[1], s->p[2] - p->v[2] };
                float len = sqrtf(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
                len = len > 0.0f ? 1.0f / len : 0.0f;
                e[0] *= len;
                e[1] *= len;
                e[2] *= len;
                dot = n->v[0] * e[0] + n->v[1] * e[1] + n->v[2] * e[2];
                if (s->type == BRT_SPOT) {
                    /* the point's angle off the axis: none outside the outer cone, full inside the inner */
                    float a = e[0] * s->d[0] + e[1] * s->d[1] + e[2] * s->d[2];
                    if (a < s->cos_outer)
                        continue;
                    if (a < s->cos_inner && s->cos_inner > s->cos_outer)
                        f *= (a - s->cos_outer) / (s->cos_inner - s->cos_outer);
                }
            }
            if (dot <= 0.0f)
                continue;
            for (k = 0; k < 3; k++)
                c[k] += dot * f * s->rgb[k];
        }
        out->x = p->v[0];
        out->y = p->v[1];
        out->z = p->v[2];
        out->colour = 0xFF000000u | (byte_of(c[0] * sr) << 16) | (byte_of(c[1] * sg) << 8) | byte_of(c[2] * sb);
        out->u = gp->map != NULL ? gp->map[i].v[0] : 0.0f;
        out->v = gp->map != NULL ? gp->map[i].v[1] : 0.0f;
    }

    IDirect3DDevice8_SetVertexShader(dev, GL_VERTEX_FVF);
    IDirect3DDevice8_DrawIndexedVerticesUP(dev, D3DPT_TRIANGLELIST, (UINT)gp->nfaces * 3, gp->vertex_numbers,
        sShadeVertices, sizeof(gl_vertex_f));
    /* an inline draw leaves stream 0 unset */
    sCache.vb = NULL;
}

void StoredGLRenderGroup(br_geometry_stored* self, br_renderer* renderer, const gl_groupinfo* groupinfo) {
    state_cache* cache = &renderer->state.cache;
    br_device_pixelmap* screen = renderer->pixelmap->screen;
    HVIDEO hVideo = &screen->asFront.video;
    IDirect3DDevice8* dev = hVideo->dev;
    br_renderer_state_stored* stored = groupinfo->stored;
    const state_stack* st;
    br_boolean shade;

    if (self->vb == NULL || groupinfo->count == 0)
        return;

    /* Update the per-model cache (matrices) */
    StateGLUpdateModelView(cache, &renderer->state.current->matrix);

    apply_fixed(dev);
    set_matrices(dev, cache);

    if (stored) {
        st = &stored->state;
    } else {
        /* If there's no stored state, apply all states from global. */
        renderer->state.current->surface = groupinfo->default_state->state.surface;
        renderer->state.current->prim = groupinfo->default_state->state.prim;
        renderer->state.current->cull = groupinfo->default_state->state.cull;
        st = renderer->state.current;
    }
    shade = shaded(renderer, st, groupinfo);
    apply_state(hVideo, renderer, st, screen, shade);

    if (shade) {
        draw_shaded(dev, renderer, st, groupinfo);
    } else if (cache->scene.num_clip_planes != 0 && draw_clipped(dev, cache, groupinfo)) {
        /* drawn */
    } else if ((st->surface.mapping_source == BRT_ENVIRONMENT_LOCAL
                   || st->surface.mapping_source == BRT_ENVIRONMENT_INFINITE)
        && draw_environment(dev, renderer, st, groupinfo)) {
        /* drawn */
    } else if (self->uv_vb != NULL) {
        /* geometry shared with the game (gstored.c XboxD3D_GeometryStoredShare): positions and map coordinates in
           two streams, the colour all its vertices have, a persistent attribute (a vertex buffer's colours overwrite it) */
        if (sCache.vb != self->vb) {
            IDirect3DDevice8_SetStreamSource(dev, 0, self->vb, sizeof(br_vector3));
            IDirect3DDevice8_SetStreamSource(dev, 1, self->uv_vb, sizeof(br_vector2));
            sCache.vb = self->vb;
        }
        IDirect3DDevice8_SetVertexShader(dev, VIDEO_ShareShader(hVideo));
        IDirect3DDevice8_SetVertexDataColor(dev, D3DVSDE_DIFFUSE, self->share_colour);
        IDirect3DDevice8_DrawIndexedVertices(dev, D3DPT_TRIANGLELIST, groupinfo->count, self->indices + groupinfo->offset);
    } else {
        if (sCache.vb != self->vb) {
            IDirect3DDevice8_SetStreamSource(dev, 0, self->vb, sizeof(gl_vertex_f));
            sCache.vb = self->vb;
        }
        IDirect3DDevice8_SetVertexShader(dev, GL_VERTEX_FVF);
        IDirect3DDevice8_DrawIndexedVertices(dev, D3DPT_TRIANGLELIST, groupinfo->count, self->indices + groupinfo->offset);
    }

    renderer->scene_stats.face_group_count++;
    renderer->scene_stats.triangles_rendered_count += groupinfo->group->nfaces;
    renderer->scene_stats.triangles_drawn_count += groupinfo->group->nfaces;
    renderer->scene_stats.vertices_rendered_count += groupinfo->group->nfaces * 3;
}
