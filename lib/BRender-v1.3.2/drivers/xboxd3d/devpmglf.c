/*
 * Device pixelmap implementation, front/screen edition.
 */

#include "drv.h"
#include <brassert.h>
#include <string.h>

/*
 * Default dispatch table for device (defined at end of file)
 */
static const struct br_device_pixelmap_dispatch devicePixelmapFrontDispatch;

// static br_error custom_query(br_value* pvalue, void** extra, br_size_t* pextra_size, void* block, struct br_tv_template_entry* tep) {
//     const br_device_pixelmap* self = block;

//     switch (tep->token) {
//     case BRT_OPENGL_EXT_PROCS_P:
//         pvalue->p = (void*)&self->asFront.ext_procs;
//         break;
//     default:
//         return BRE_UNKNOWN;
//     }

//     return BRE_OK;
// }

// static const br_tv_custom custom = {
//     .query = custom_query,
//     .set = NULL,
//     .extra_size = NULL,
// };

/*
 * Device pixelmap info. template
 */
#define F(f) offsetof(br_device_pixelmap, f)
#define FF(f) offsetof(br_device_pixelmap, asFront.f)
static struct br_tv_template_entry devicePixelmapFrontTemplateEntries[] = {
    { BRT(WIDTH_I32), F(pm_width), BRTV_QUERY | BRTV_ALL, BRTV_CONV_I32_U16, 0 },
    { BRT(HEIGHT_I32), F(pm_height), BRTV_QUERY | BRTV_ALL, BRTV_CONV_I32_U16, 0 },
    { BRT(PIXEL_TYPE_U8), F(pm_type), BRTV_QUERY | BRTV_ALL, BRTV_CONV_I32_U8, 0 },
    { BRT(OUTPUT_FACILITY_O), F(output_facility), BRTV_QUERY | BRTV_ALL, BRTV_CONV_COPY, 0 },
    { BRT(FACILITY_O), F(output_facility), BRTV_QUERY, BRTV_CONV_COPY, 0 },
    { BRT(IDENTIFIER_CSTR), F(pm_identifier), BRTV_QUERY | BRTV_ALL, BRTV_CONV_COPY, 0 },
    { BRT(MSAA_SAMPLES_I32), F(msaa_samples), BRTV_QUERY | BRTV_ALL, BRTV_CONV_COPY, 0 },
    { BRT(OPENGL_CALLBACKS_P), 0, BRTV_QUERY | BRTV_ALL, BRTV_CONV_DIRECT },

    {
        BRT_CLUT_O,
        0,
        F(clut),
        BRTV_QUERY | BRTV_ALL,
        BRTV_CONV_COPY,
    }
};
#undef FF
#undef F

struct pixelmapNewTokens {
    br_int_32 width;
    br_int_32 height;
    br_int_32 pixel_bits;
    br_uint_8 pixel_type;
    int msaa_samples;
    br_device_gl_callback_procs* callbacks;
    const char* vertex_shader;
    const char* fragment_shader;
};

#define F(f) offsetof(struct pixelmapNewTokens, f)
static struct br_tv_template_entry pixelmapNewTemplateEntries[] = {
    { BRT(WIDTH_I32), F(width), BRTV_SET, BRTV_CONV_COPY },
    { BRT(HEIGHT_I32), F(height), BRTV_SET, BRTV_CONV_COPY },
    { BRT(PIXEL_BITS_I32), F(pixel_bits), BRTV_SET, BRTV_CONV_COPY },
    { BRT(PIXEL_TYPE_U8), F(pixel_type), BRTV_SET, BRTV_CONV_COPY },
    { BRT(MSAA_SAMPLES_I32), F(msaa_samples), BRTV_SET, BRTV_CONV_COPY },
    { BRT(OPENGL_CALLBACKS_P), F(callbacks), BRTV_SET, BRTV_CONV_COPY },
    { BRT(OPENGL_FRAGMENT_SHADER_STR), F(fragment_shader), BRTV_SET, BRTV_CONV_COPY }
};
#undef F

br_device_pixelmap* DevicePixelmapGLAllocateFront(br_device* dev, br_output_facility* outfcty, br_token_value* tv) {
    br_device_pixelmap* self;
    br_int_32 count;
    IDirect3DDevice8* d3d;
    HVIDEO hVideo;
    struct pixelmapNewTokens pt = {
        .width = -1,
        .height = -1,
        .pixel_bits = -1,
        .pixel_type = BR_PMT_MAX,
        .msaa_samples = 0,
        .callbacks = NULL,
        .vertex_shader = NULL,
        .fragment_shader = NULL
    };
    char tmp[80];

    if (dev->templates.pixelmapNewTemplate == NULL) {
        dev->templates.pixelmapNewTemplate = BrTVTemplateAllocate(dev, pixelmapNewTemplateEntries,
            BR_ASIZE(pixelmapNewTemplateEntries));
    }

    BrTokenValueSetMany(&pt, &count, NULL, tv, dev->templates.pixelmapNewTemplate);

    if (pt.callbacks == NULL || pt.callbacks->get_proc_address == NULL || pt.width <= 0 || pt.height <= 0)
        return NULL;

    if ((pt.pixel_type = DeviceGLTypeOrBits(pt.pixel_type, pt.pixel_bits)) == BR_PMT_MAX)
        return NULL;

    /* the platform hands over its D3D device through the "get proc address" callback */
    d3d = (IDirect3DDevice8*)pt.callbacks->get_proc_address("IDirect3DDevice8");
    if (d3d == NULL) {
        BR_ERROR0("XBOXD3D: no D3D device");
        return NULL;
    }

    self = BrResAllocate(dev->res, sizeof(br_device_pixelmap), BR_MEMORY_OBJECT);
    memset(self, 0, sizeof(*self));
    BrSprintfN(tmp, sizeof(tmp) - 1, "Xbox:Screen:%dx%d", pt.width, pt.height);
    self->pm_identifier = BrResStrDup(self, tmp);
    self->dispatch = &devicePixelmapFrontDispatch;
    self->device = dev;
    self->output_facility = outfcty;
    self->use_type = BRT_NONE;
    self->msaa_samples = 0;
    self->screen = self;
    self->clut = dev->clut;

    self->pm_type = pt.pixel_type;
    self->pm_width = pt.width;
    self->pm_height = pt.height;
    self->pm_flags |= BR_PMF_NO_ACCESS;

    self->asFront.callbacks = *pt.callbacks;

    hVideo = &self->asFront.video;
    if (VIDEO_Open(hVideo, d3d) == NULL) {
        BrResFreeNoCallback(self);
        return NULL;
    }
    /* the game's picture, as big as fits, 4:3 in the middle */
    {
        float sx = (float)hVideo->bb_width / pt.width;
        float sy = (float)hVideo->bb_height / pt.height;
        hVideo->pic_scale = sx < sy ? sx : sy;
        hVideo->pic_x = (int)((hVideo->bb_width - pt.width * hVideo->pic_scale) / 2);
        hVideo->pic_y = (int)((hVideo->bb_height - pt.height * hVideo->pic_scale) / 2);
    }
    BrLogPrintf("XBOXD3D: %dx%d picture at %d,%d x%.2f on %dx%d\n", pt.width, pt.height, hVideo->pic_x,
        hVideo->pic_y, hVideo->pic_scale, hVideo->bb_width, hVideo->bb_height);

    self->asFront.num_refs = 0;

    IDirect3DDevice8_Clear(d3d, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF000000, 1.0f, 0);
    StoredGLInvalidate();

    ObjectContainerAddFront(self->output_facility, (br_object*)self);
    return self;
}

static void BR_CMETHOD_DECL(br_device_pixelmap_glf, free)(br_object* _self) {
    br_device_pixelmap* self = (br_device_pixelmap*)_self;

    //BrLogPrintf("GLREND: Freeing %s\n", self->pm_identifier);

    //UASSERT(self->asFront.num_refs == 0);


    VIDEO_Close(&self->asFront.video);

    // TODO: uncomment
    // ObjectContainerRemove(self->output_facility, (br_object*)self);

    DevicePixelmapGLFree(self);

    BrResFreeNoCallback(self);
}

const char* BR_CMETHOD_DECL(br_device_pixelmap_glf, identifier)(br_object* self) {
    return ((br_device_pixelmap*)self)->pm_identifier;
}

br_token BR_CMETHOD_DECL(br_device_pixelmap_glf, type)(br_object* self) {
    (void)self;
    return BRT_DEVICE_PIXELMAP;
}

br_boolean BR_CMETHOD_DECL(br_device_pixelmap_glf, isType)(br_object* self, br_token t) {
    (void)self;
    return (t == BRT_DEVICE_PIXELMAP) || (t == BRT_OBJECT);
}

br_device* BR_CMETHOD_DECL(br_device_pixelmap_glf, device)(br_object* self) {
    (void)self;
    return ((br_device_pixelmap*)self)->device;
}

br_size_t BR_CMETHOD_DECL(br_device_pixelmap_glf, space)(br_object* self) {
    (void)self;
    return sizeof(br_device_pixelmap);
}

struct br_tv_template* BR_CMETHOD_DECL(br_device_pixelmap_glf, templateQuery)(br_object* _self) {
    br_device_pixelmap* self = (br_device_pixelmap*)_self;

    if (self->device->templates.devicePixelmapFrontTemplate == NULL)
        self->device->templates.devicePixelmapFrontTemplate = BrTVTemplateAllocate(
            self->device, devicePixelmapFrontTemplateEntries, BR_ASIZE(devicePixelmapFrontTemplateEntries));

    return self->device->templates.devicePixelmapFrontTemplate;
}

br_error BR_CMETHOD_DECL(br_device_pixelmap_glf, resize)(br_device_pixelmap* self, br_int_32 width, br_int_32 height) {
    br_error err;

    self->pm_width = width;
    self->pm_height = height;
    return BRE_OK;
}

br_error BR_CMETHOD_DECL(br_device_pixelmap_glf, doubleBuffer)(br_device_pixelmap* self, br_device_pixelmap* src) {

    /*
     * Ignore self-blit.
     */
    if (self == src)
        return BRE_OK;

    if (ObjectDevice(src) != self->device)
        return BRE_UNSUPPORTED;

    if (self->use_type != BRT_NONE || src->use_type != BRT_OFFSCREEN) {
        return BRE_UNSUPPORTED;
    }

    // ensure all dirty pixel writes have been flushed
    BrPixelmapFlush((br_pixelmap*)src);

    DevicePixelmapGLSwapBuffers(self);

    /* the next frame starts black, and the platform's swap may have drawn with its own state */
    IDirect3DDevice8_Clear(self->asFront.video.dev, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER,
        0xFF000000, 1.0f, 0);
    StoredGLInvalidate();

    // prep for next frame
    BrRendererFrameBegin();

    GL_CHECK_ERROR();

    return BRE_OK;
}


/*
 * Default dispatch table for device pixelmap
 */
static const struct br_device_pixelmap_dispatch devicePixelmapFrontDispatch = {
    .__reserved0 = NULL,
    .__reserved1 = NULL,
    .__reserved2 = NULL,
    .__reserved3 = NULL,
    ._free = BR_CMETHOD_REF(br_device_pixelmap_glf, free),
    ._identifier = BR_CMETHOD_REF(br_device_pixelmap_glf, identifier),
    ._type = BR_CMETHOD_REF(br_device_pixelmap_glf, type),
    ._isType = BR_CMETHOD_REF(br_device_pixelmap_glf, isType),
    ._device = BR_CMETHOD_REF(br_device_pixelmap_glf, device),
    ._space = BR_CMETHOD_REF(br_device_pixelmap_glf, space),

    ._templateQuery = BR_CMETHOD_REF(br_device_pixelmap_glf, templateQuery),
    ._query = BR_CMETHOD_REF(br_object, query),
    ._queryBuffer = BR_CMETHOD_REF(br_object, queryBuffer),
    ._queryMany = BR_CMETHOD_REF(br_object, queryMany),
    ._queryManySize = BR_CMETHOD_REF(br_object, queryManySize),
    ._queryAll = BR_CMETHOD_REF(br_object, queryAll),
    ._queryAllSize = BR_CMETHOD_REF(br_object, queryAllSize),

    ._validSource = BR_CMETHOD_REF(br_device_pixelmap_mem, validSource),
    ._resize = BR_CMETHOD_REF(br_device_pixelmap_glf, resize),
    ._match = BR_CMETHOD_REF(br_device_pixelmap_gl, match),
    ._allocateSub = BR_CMETHOD_REF(br_device_pixelmap_fail, allocateSub),

    ._copy = BR_CMETHOD_REF(br_device_pixelmap_fail, copy),
    ._copyTo = BR_CMETHOD_REF(br_device_pixelmap_fail, copyTo),
    ._copyFrom = BR_CMETHOD_REF(br_device_pixelmap_fail, copyFrom),
    ._fill = BR_CMETHOD_REF(br_device_pixelmap_fail, fill),
    ._doubleBuffer = BR_CMETHOD_REF(br_device_pixelmap_glf, doubleBuffer),

    ._copyDirty = BR_CMETHOD_REF(br_device_pixelmap_fail, copyDirty),
    ._copyToDirty = BR_CMETHOD_REF(br_device_pixelmap_fail, copyToDirty),
    ._copyFromDirty = BR_CMETHOD_REF(br_device_pixelmap_fail, copyFromDirty),
    ._fillDirty = BR_CMETHOD_REF(br_device_pixelmap_fail, fillDirty),
    ._doubleBufferDirty = BR_CMETHOD_REF(br_device_pixelmap_fail, doubleBufferDirty),

    ._rectangle = BR_CMETHOD_REF(br_device_pixelmap_fail, rectangle),
    ._rectangle2 = BR_CMETHOD_REF(br_device_pixelmap_fail, rectangle2),
    ._rectangleCopy = BR_CMETHOD_REF(br_device_pixelmap_fail, rectangleCopyTo),
    ._rectangleCopyTo = BR_CMETHOD_REF(br_device_pixelmap_fail, rectangleCopyTo),
    ._rectangleCopyFrom = BR_CMETHOD_REF(br_device_pixelmap_fail, rectangleCopyFrom),
    ._rectangleStretchCopy = BR_CMETHOD_REF(br_device_pixelmap_fail, rectangleStretchCopyTo),
    ._rectangleStretchCopyTo = BR_CMETHOD_REF(br_device_pixelmap_fail, rectangleStretchCopyTo),
    ._rectangleStretchCopyFrom = BR_CMETHOD_REF(br_device_pixelmap_fail, rectangleStretchCopyFrom),
    ._rectangleFill = BR_CMETHOD_REF(br_device_pixelmap_fail, rectangleFill),
    ._pixelSet = BR_CMETHOD_REF(br_device_pixelmap_fail, pixelSet),
    ._line = BR_CMETHOD_REF(br_device_pixelmap_fail, line),
    ._copyBits = BR_CMETHOD_REF(br_device_pixelmap_fail, copyBits),

    ._text = BR_CMETHOD_REF(br_device_pixelmap_fail, text),
    ._textBounds = BR_CMETHOD_REF(br_device_pixelmap_gen, textBounds),

    ._rowSize = BR_CMETHOD_REF(br_device_pixelmap_fail, rowSize),
    ._rowQuery = BR_CMETHOD_REF(br_device_pixelmap_fail, rowQuery),
    ._rowSet = BR_CMETHOD_REF(br_device_pixelmap_fail, rowSet),

    ._pixelQuery = BR_CMETHOD_REF(br_device_pixelmap_fail, pixelQuery),
    ._pixelAddressQuery = BR_CMETHOD_REF(br_device_pixelmap_fail, pixelAddressQuery),

    ._pixelAddressSet = BR_CMETHOD_REF(br_device_pixelmap_fail, pixelAddressSet),
    ._originSet = BR_CMETHOD_REF(br_device_pixelmap_mem, originSet),

    ._flush = BR_CMETHOD_REF(br_device_pixelmap_fail, flush),
    ._synchronise = BR_CMETHOD_REF(br_device_pixelmap_fail, synchronise),
    ._directLock = BR_CMETHOD_REF(br_device_pixelmap_fail, directLock),
    ._directUnlock = BR_CMETHOD_REF(br_device_pixelmap_fail, directUnlock),
    ._getControls = BR_CMETHOD_REF(br_device_pixelmap_fail, getControls),
    ._setControls = BR_CMETHOD_REF(br_device_pixelmap_fail, setControls)
};
