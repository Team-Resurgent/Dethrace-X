/*
 * Geometry format for version 1 models
 */
#include "brassert.h"
#include "drv.h"
#include "formats.h"
#include "state.h"
#include <math.h>
#include <string.h>

/*
 * Default dispatch table for geometry type (defined at and of file)
 */
static const struct br_geometry_stored_dispatch geometryStoredDispatch;

/*
 * Geometry format info. template
 */
#define F(f) offsetof(br_geometry_stored, f)

static struct br_tv_template_entry templateEntries[] = {
    { BRT(IDENTIFIER_CSTR), F(identifier), BRTV_QUERY | BRTV_ALL, BRTV_CONV_COPY },
    { BRT(GEOMETRY_V1_MODEL), F(gv1model), BRTV_QUERY | BRTV_ALL, BRTV_CONV_COPY },
    { BRT(SHARED_B), F(shared), BRTV_QUERY | BRTV_ALL, BRTV_CONV_COPY },
};
#undef F

static HVIDEO stored_video(br_renderer* r) {
    return &r->pixelmap->screen->asFront.video;
}

static IDirect3DVertexBuffer8* build_vb(HVIDEO hVideo, const struct v11model* model, size_t total_vertices,
    int* vb_class) {
    IDirect3DVertexBuffer8* vb;
    gl_vertex_f* v;

    *vb_class = -1;
    if (total_vertices == 0)
        return NULL;
    vb = VIDEO_VertexBufferGet(hVideo, total_vertices * sizeof(gl_vertex_f), vb_class);
    if (vb == NULL)
        return NULL;
    /* new, or pooled and the GPU is done with it; one in a slab is written without dropping the GPU's vertex cache
       (it was dropped once when the frame's given-back ones were reused, VIDEO_FrameDone): the smoke alone remakes
       ~100 models a frame, and a drop each stalls the GPU */
    IDirect3DVertexBuffer8_Lock(vb, 0, 0, (BYTE**)&v,
        D3DLOCK_NOOVERWRITE | (*vb_class == VIDEO_VB_SUB ? D3DLOCK_NOFLUSH : 0));
    for (br_uint_16 i = 0; i < model->ngroups; ++i) {
        const struct v11group* gp = model->groups + i;
        for (br_uint_16 n = 0; n < gp->nvertices; ++n, ++v) {
            br_colour c = gp->vertex_colours != NULL ? gp->vertex_colours[n] : 0xFFFFFFFF;
            v->x = gp->position[n].v[0];
            v->y = gp->position[n].v[1];
            v->z = gp->position[n].v[2];
            /* BRender's colours are 0xAARRGGBB already */
            v->colour = (DWORD)c;
            v->u = gp->map[n].v[0];
            v->v = gp->map[n].v[1];
        }
    }
    IDirect3DVertexBuffer8_Unlock(vb);
    return vb;
}

static br_uint_16* build_indices(br_geometry_stored* self, const struct v11model* model, size_t total_faces,
    gl_groupinfo* groups) {
    br_uint_16* idx = BrResAllocate(self, total_faces * 3 * sizeof(br_uint_16) + 2, BR_MEMORY_OBJECT_DATA);
    br_uint_16* next = idx;
    br_uint_16 offset = 0;
    br_uint_32 at = 0;

    for (br_uint_16 i = 0; i < model->ngroups; ++i) {
        const struct v11group* gp = model->groups + i;

        for (br_uint_16 f = 0; f < gp->nfaces; ++f) {
            const br_vector3_u16* fp = gp->vertex_numbers + f;
            *next++ = fp->v[0] + offset;
            *next++ = fp->v[1] + offset;
            *next++ = fp->v[2] + offset;
        }

        groups[i].count = (br_uint_32)gp->nfaces * 3;
        groups[i].offset = at;
        groups[i].group = model->groups + i;
        at += (br_uint_32)gp->nfaces * 3;
        offset += model->groups[i].nvertices;
    }
    return idx;
}

br_geometry_stored* GeometryStoredGLAllocate(br_geometry_v1_model* gv1model, const char* id, br_renderer* r, struct v11model* model) {
    size_t total_vertices, total_faces;
    br_geometry_stored* self;

    self = BrResAllocate(gv1model->renderer_facility->object_list, sizeof(*self), BR_MEMORY_OBJECT);
    self->dispatch = &geometryStoredDispatch;
    self->identifier = id;
    self->device = gv1model->device;
    self->gv1model = gv1model;
    ObjectContainerAddFront(gv1model->renderer_facility, (br_object*)self);

    self->model = model;
    self->shared = BR_TRUE;
    self->groups = BrResAllocate(self, sizeof(gl_groupinfo) * (model->ngroups ? model->ngroups : 1), BR_MEMORY_OBJECT_DATA);

    total_vertices = 0;
    total_faces = 0;
    for (br_uint_16 i = 0; i < model->ngroups; ++i) {
        total_vertices += model->groups[i].nvertices;
        total_faces += model->groups[i].nfaces;
    }

    self->nvertices = (br_uint_32)total_vertices;
    self->uv_vb = NULL;
    self->vb = build_vb(stored_video(r), model, total_vertices, &self->vb_class);
    self->indices = build_indices(self, model, total_faces, self->groups);
    self->renderer = r;
    return (br_geometry_stored*)self;
}

static void BR_CMETHOD(br_geometry_stored_gl, free)(br_object* _self) {
    br_geometry_stored* self = (br_geometry_stored*)_self;

    ObjectContainerRemove(self->gv1model->renderer_facility, (br_object*)self);
    if (self->vb_class == VIDEO_VB_SHARE)
        VIDEO_ShareHeadersGone(stored_video(self->renderer), self->vb, self->uv_vb);
    else
        VIDEO_VertexBufferPut(stored_video(self->renderer), self->vb, self->vb_class);
    self->vb = NULL;
    BrResFreeNoCallback(self);
}

static char* BR_CMETHOD(br_geometry_stored_gl, identifier)(br_object* self) {
    return ((br_geometry_stored*)self)->identifier;
}

static br_device* BR_CMETHOD(br_geometry_stored_gl, device)(br_object* self) {
    return ((br_geometry_stored*)self)->device;
}

static br_token BR_CMETHOD(br_geometry_stored_gl, type)(br_object* self) {
    return BRT_GEOMETRY_STORED;
}

static br_boolean BR_CMETHOD(br_geometry_stored_gl, isType)(br_object* self, br_token t) {
    return (t == BRT_GEOMETRY_STORED) || (t == BRT_GEOMETRY) || (t == BRT_OBJECT);
}

static br_int_32 BR_CMETHOD(br_geometry_stored_gl, space)(br_object* self) {
    return sizeof(br_geometry_stored);
}

static struct br_tv_template* BR_CMETHOD(br_geometry_stored_gl, templateQuery)(br_object* _self) {
    br_geometry_stored* self = (br_geometry_stored*)_self;

    if (self->device->templates.geometryStoredTemplate == NULL) {
        self->device->templates.geometryStoredTemplate = BrTVTemplateAllocate(self->device, templateEntries,
            BR_ASIZE(templateEntries));
    }

    return self->device->templates.geometryStoredTemplate;
}

static br_primitive* heapPrimitiveAdd(br_primitive_heap* heap, br_token type) {
    br_primitive* p = (br_primitive*)heap->current;

    ASSERT_MESSAGE("Out of heap space", p != NULL);

    p->type = type;

    heap->current += sizeof(br_primitive);
    return p;
}

enum {
    RM_FORCE_BACK = 0,
    RM_OPAQUE = 1,
    RM_TRANS = 2,
    RM_FORCE_FRONT = 3,
    RM_MAX = 4,
};

static int get_render_mode(const state_stack* state) {
    if (state->valid & MASK_STATE_SURFACE) {
        if (state->surface.force_back)
            return RM_FORCE_BACK;

        if (state->surface.force_front)
            return RM_FORCE_FRONT;

        /* Transparent? Defer. */
        if (state->surface.opacity < BR_SCALAR(1.0f))
            return RM_TRANS;
    }

    if (state->valid & MASK_STATE_PRIMITIVE) {
        /* Blend flags set? Defer.*/
        if (state->prim.flags & PRIMF_BLEND)
            return RM_TRANS;

        /* Has a blend table? Defer. */
        if (state->prim.index_blend != NULL)
            return RM_TRANS;

        if (state->prim.colour_map && state->prim.colour_map->source) {
            /* Keyed transparency? Defer. */
            if (state->prim.colour_map->source->flags & BR_PMF_KEYED_TRANSPARENCY)
                return RM_TRANS;
        }
    }

    return RM_OPAQUE;
}

/*
 * Determine which bucket to dump things into. At least four are needed
 * for the various render types.
 *
 * | Type        | Ratio | DT | Order |
 * |-------------|-------|----|-------|
 * | Force back  |  5%   |    | BtF   |
 * | Opaque      | 80%   | X  | FtB   |
 * | Transparent | 10%   | X  | BtF   |
 * | Force front |  5%   |    | BtF   |
 *
 * DT  = Depth Tested
 * BtF = Back-to-front
 * TtB = Front-to-back
 */
static br_uint_16 calculate_bucket(const br_order_table* ot, const state_stack* state, br_scalar* depth) {
    const br_scalar ratio_force_frontback = BR_SCALAR(0.05);
    const br_scalar ratio_transparent = BR_SCALAR(0.10);
    br_uint_16 count_forced, count_opaque, count_trans;
    int render_mode;
    br_scalar ot_size;
    br_uint_16 base, count;
    br_scalar tmp_depth;
    br_boolean force_btf = (state->valid & MASK_STATE_OUTPUT) && state->output.depth == NULL;

    ASSERT(BR_ADD(BR_MUL(ratio_force_frontback, BR_SCALAR(2)), ratio_transparent) < BR_SCALAR(1.0));

    render_mode = get_render_mode(state);

    /*
     * Case 1 - A single bucket.
     * Force back/front geometry to the back/front and pray
     * for the best
     */
    if (ot->size == 1) {
        if (render_mode == RM_FORCE_BACK)
            *depth = BR_SCALAR_MAX;
        else if (render_mode == RM_FORCE_FRONT)
            *depth = BR_SCALAR(0.0);
        return 0;
    }

    /*
     * Case 2 - 2 buckets.
     */
    if (ot->size == 2) {
        switch (render_mode) {
        case RM_FORCE_BACK:
            *depth = BR_SCALAR_MAX;
        case RM_OPAQUE:
        default:
            return 1;
        case RM_FORCE_FRONT:
            *depth = BR_SCALAR(0.0);
        case RM_TRANS:
            return 0;
        }
    }

    /*
     * Case 3 - 3 buckets.
     */
    if (ot->size == 3) {
        switch (render_mode) {
        case RM_FORCE_BACK:
            *depth = BR_SCALAR_MAX;
        case RM_OPAQUE:
        default:
            return 2;

        case RM_TRANS:
            return 1;
        case RM_FORCE_FRONT:
            return 0;
        }
    }

    /*
     * Case 4 - 4 buckets.
     */
    if (ot->size == 4) {
        switch (render_mode) {
        case RM_FORCE_BACK:
            return 3;
        case RM_OPAQUE:
        default:
            return 2;
        case RM_TRANS:
            return 1;
        case RM_FORCE_FRONT:
            return 0;
        }
    }

    /*
     * Case 5 - >4 buckets
     */
    ot_size = BR_SCALAR(ot->size);
    count_forced = (br_uint_16)ceilf(ot_size * ratio_force_frontback);
    count_trans = (br_uint_16)((float)(ot->size - (count_forced << 1)) - ceilf(ot_size * ratio_transparent));
    count_opaque = ot->size - count_trans - (count_forced << 1);

    ASSERT(count_forced + count_opaque + count_trans + count_forced == ot->size);

    tmp_depth = *depth;
    switch (render_mode) {
    case RM_FORCE_FRONT:
        base = 0;
        count = count_forced;
        break;
    case RM_TRANS:
        base = count_forced;
        count = count_opaque;
        break;
    case RM_OPAQUE:
    default:
        base = count_forced + count_trans;
        count = count_opaque;

        if (!force_btf)
            tmp_depth = -tmp_depth;
        break;
    case RM_FORCE_BACK:
        base = count_forced + count_trans + count_opaque;
        count = count_forced;
        break;
    }

    return base + BrZsPrimitiveBucketSelect(&tmp_depth, BR_PRIMITIVE_POINT, ot->min_z, ot->max_z, count, ot->type);
}

static br_boolean want_defer(const state_hidden* hidden) {
    if (hidden->type != BRT_BUCKET_SORT)
        return BR_FALSE;

    if (hidden->divert == BRT_NONE)
        return BR_FALSE;

    if (hidden->divert == BRT_ALL)
        return BR_TRUE;

    UASSERT(hidden->divert == BRT_BLENDED);

    return hidden->order_table != NULL && hidden->heap != NULL;
}

static br_error V1Model_RenderStored(struct br_geometry_stored* self, br_renderer* renderer, br_boolean on_screen, br_renderer_state_stored* default_state) {
    state_stack* state;
    br_primitive* prim;
    br_vector3 pos;
    br_boolean defer;
    br_scalar distance_from_zero;

    state = renderer->state.current;

    BrVector3Set(&pos, state->matrix.model_to_view.m[3][0], state->matrix.model_to_view.m[3][1],
        state->matrix.model_to_view.m[3][2]);
    distance_from_zero = BrVector3Length(&pos);

    defer = want_defer(&state->hidden);

    for (int i = 0; i < self->model->ngroups; ++i) {
        struct v11group* group = self->model->groups + i;
        gl_groupinfo* groupinfo = self->groups + i;
        br_renderer_state_stored* stored = (br_renderer_state_stored*)group->stored;

        /*
         * TODO: I *think* the group's material may change in between here and build_ibo()
         *  so always set this here.
         */
        groupinfo->stored = stored;
        groupinfo->default_state = default_state;

        if (defer) {
            br_order_table* ot = state->hidden.order_table;
            br_uint_16 bucket;
            state_stack* tmpstate;

            tmpstate = BrPoolBlockAllocate(renderer->state_pool);

            prim = heapPrimitiveAdd(state->hidden.heap, BRT_GEOMETRY_STORED);
            prim->stored = stored;
            prim->v[0] = self;
            prim->v[1] = tmpstate;
            prim->v[2] = groupinfo;

            /* the lights are not looked at past the scene's start */
            memcpy(tmpstate, state, STATE_STACK_HEAD_SIZE);

            /*
             * If the user set a function defer to them.
             */
            if (state->hidden.insert_fn != NULL) {
                state->hidden.insert_fn(prim, state->hidden.insert_arg1, state->hidden.insert_arg2,
                    state->hidden.insert_arg3, ot, &prim->depth);
                continue;
            }

            bucket = calculate_bucket(ot, stored ? &stored->state : state, &distance_from_zero);
            prim->depth = distance_from_zero;
            BrZsOrderTablePrimitiveInsert(ot, prim, bucket);
        } else {
            StoredGLRenderGroup(self, renderer, groupinfo);
        }
    }
    renderer->frame_stats.model_count++;
    return BRE_OK;
}

static br_error BR_CMETHOD(br_geometry_stored_gl, render)(br_geometry_stored* self, br_renderer* renderer, struct br_renderer_state_stored* default_state) {
    return V1Model_RenderStored(self, renderer, BR_FALSE, default_state);
}

static br_error BR_CMETHOD(br_geometry_stored_gl, renderOnScreen)(br_geometry_stored* self, br_renderer* renderer, struct br_renderer_state_stored* default_state) {
    return V1Model_RenderStored(self, renderer, BR_TRUE, default_state);
}

static const struct br_geometry_stored_dispatch geometryStoredDispatch = {
    .__reserved0 = NULL,
    .__reserved1 = NULL,
    .__reserved2 = NULL,
    .__reserved3 = NULL,
    ._free = BR_CMETHOD(br_geometry_stored_gl, free),
    ._identifier = BR_CMETHOD(br_geometry_stored_gl, identifier),
    ._type = BR_CMETHOD(br_geometry_stored_gl, type),
    ._isType = BR_CMETHOD(br_geometry_stored_gl, isType),
    ._device = BR_CMETHOD(br_geometry_stored_gl, device),
    ._space = BR_CMETHOD(br_geometry_stored_gl, space),

    ._templateQuery = BR_CMETHOD(br_geometry_stored_gl, templateQuery),
    ._query = BR_CMETHOD(br_object, query),
    ._queryBuffer = BR_CMETHOD(br_object, queryBuffer),
    ._queryMany = BR_CMETHOD(br_object, queryMany),
    ._queryManySize = BR_CMETHOD(br_object, queryManySize),
    ._queryAll = BR_CMETHOD(br_object, queryAll),
    ._queryAllSize = BR_CMETHOD(br_object, queryAllSize),

    ._render = BR_CMETHOD(br_geometry_stored_gl, render),
    ._renderOnScreen = BR_CMETHOD(br_geometry_stored_gl, renderOnScreen),
};

/*
 * Dethrace-X: the prepared model a stored one draws from was moved (the game trims a static track model to what is
 * still read once its vertices are on the GPU). 1 when it is one of ours and now points at the new one.
 */
int XboxD3D_GeometryStoredSetModel(void* stored, struct v11model* model) {
    br_geometry_stored* self = (br_geometry_stored*)stored;

    if (self == NULL || self->dispatch != &geometryStoredDispatch || self->model == NULL
        || self->model->ngroups != model->ngroups)
        return 0;
    self->model = model;
    for (int i = 0; i < model->ngroups; ++i)
        self->groups[i].group = model->groups + i;
    return 1;
}

/* The model's positions and map coordinates, all groups one after another, moved to memory the game reads them from
   as well (the track trim, world.c TrimTrackModel, points its groups there) and drawn from as two streams in place of
   the vertex buffer. Only a model whose vertices are all one colour (the track's are 0x00FFFFFF), a persistent
   attribute then: more would need a third stream for what little it saves. 0, and nothing changed, if it is not one or there is no room. */
static HVIDEO sShareVideo;

int XboxD3D_GeometryStoredShare(void* stored, br_vector3** pPositions, br_vector2** pMaps) {
    br_geometry_stored* self = (br_geometry_stored*)stored;
    const struct v11model* model;
    size_t total_vertices = 0, at = 0;
    br_vector3* pos;
    br_vector2* uv;
    br_colour colour = 0xFFFFFFFF;
    int have_colour = 0;

    if (self == NULL || self->dispatch != &geometryStoredDispatch || self->model == NULL || self->vb == NULL
        || self->vb_class == VIDEO_VB_SHARE)
        return 0;
    model = self->model;
    for (br_uint_16 i = 0; i < model->ngroups; ++i) {
        const struct v11group* gp = model->groups + i;
        if (gp->position == NULL || gp->map == NULL)
            return 0;
        for (br_uint_16 n = 0; n < gp->nvertices; ++n) {
            br_colour c = gp->vertex_colours != NULL ? gp->vertex_colours[n] : 0xFFFFFFFF;
            if (!have_colour) {
                colour = c;
                have_colour = 1;
            } else if (c != colour) {
                return 0;
            }
        }
        total_vertices += gp->nvertices;
    }
    if (total_vertices == 0 || VIDEO_ShareShader(stored_video(self->renderer)) == 0)
        return 0;
    pos = VIDEO_ShareAlloc(total_vertices * (sizeof(br_vector3) + sizeof(br_vector2)));
    if (pos == NULL)
        return 0;
    uv = (br_vector2*)(pos + total_vertices);
    for (br_uint_16 i = 0; i < model->ngroups; ++i) {
        const struct v11group* gp = model->groups + i;
        memcpy(pos + at, gp->position, gp->nvertices * sizeof(br_vector3));
        memcpy(uv + at, gp->map, gp->nvertices * sizeof(br_vector2));
        at += gp->nvertices;
    }
    sShareVideo = stored_video(self->renderer);
    VIDEO_VertexBufferPut(sShareVideo, self->vb, self->vb_class);
    VIDEO_ShareHeader(&self->share_hdr[0], pos);
    VIDEO_ShareHeader(&self->share_hdr[1], uv);
    self->vb = &self->share_hdr[0];
    self->uv_vb = &self->share_hdr[1];
    self->vb_class = VIDEO_VB_SHARE;
    self->share_colour = (DWORD)colour;
    *pPositions = pos;
    *pMaps = uv;
    return 1;
}

/* a track's models all shared: ready for the GPU */
void XboxD3D_GeometryShareDone(void) {
    if (sShareVideo != NULL)
        VIDEO_ShareDone(sShareVideo);
}

/* the track's models gone */
void XboxD3D_GeometryShareFree(void) {
    if (sShareVideo != NULL)
        VIDEO_ShareFree(sShareVideo);
}
