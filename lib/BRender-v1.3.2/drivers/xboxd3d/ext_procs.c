#include "drv.h"
#include <brassert.h>

void DevicePixelmapGLGetViewport(br_device_pixelmap* self, int* x, int* y, float* width_multiplier,
    float* height_multiplier) {
    HVIDEO hVideo = &self->screen->asFront.video;
    *x = hVideo->pic_x;
    *y = hVideo->pic_y;
    *width_multiplier = hVideo->pic_scale;
    *height_multiplier = hVideo->pic_scale;
}

void DevicePixelmapGLSwapBuffers(br_device_pixelmap* self) {
    UASSERT(self->use_type == BRT_NONE);
    self->asFront.callbacks.swap_buffers((br_pixelmap*)self);
    VIDEO_FrameDone(&self->asFront.video);
}

void DevicePixelmapGLFree(br_device_pixelmap* self) {
    UASSERT(self->use_type == BRT_NONE);
}

/*
 * The picture the game draws, w x h, as big as fits in the middle of the display: the buffer made at the start
 * (BrPixelmapMatch) is the biggest, and a smaller picture is its top left part, on the same rows. Its depth buffer
 * and the screen follow. What the 2D overlay held outside the new picture is let go.
 */
void XboxD3D_SetPicture(br_pixelmap* back, int w, int h) {
    br_device_pixelmap* root = ((br_device_pixelmap*)back)->root;
    br_device_pixelmap* screen = root->screen;
    HVIDEO hVideo = &screen->asFront.video;
    float sx, sy;

    if (w > root->asBack.alloc_width)
        w = root->asBack.alloc_width;
    if (h > root->asBack.alloc_height)
        h = root->asBack.alloc_height;
    sx = (float)hVideo->bb_width / w;
    sy = (float)hVideo->bb_height / h;
    hVideo->pic_scale = sx < sy ? sx : sy;
    hVideo->pic_x = (int)((hVideo->bb_width - w * hVideo->pic_scale) / 2);
    hVideo->pic_y = (int)((hVideo->bb_height - h * hVideo->pic_scale) / 2);
    screen->pm_width = (br_uint_16)w;
    screen->pm_height = (br_uint_16)h;
    root->pm_width = (br_uint_16)w;
    root->pm_height = (br_uint_16)h;
    root->parent_height = (br_uint_16)h;
    if (root->asBack.depthbuffer != NULL) {
        root->asBack.depthbuffer->pm_width = (br_uint_16)w;
        root->asBack.depthbuffer->pm_height = (br_uint_16)h;
        root->asBack.depthbuffer->parent_height = (br_uint_16)h;
    }
    /* the copied overlay keeps what it isn't shown: made the key again (the direct one is cleared whole at each flush) */
    if (!root->asBack.direct && root->asBack.lockedPixels != NULL) {
        br_uint_16* px = root->asBack.lockedPixels;
        br_size_t n = (br_size_t)root->pm_row_bytes / 2 * root->asBack.alloc_height, i;
        for (i = 0; i < n; i++)
            px[i] = 0xF81F;
    }
    IDirect3DDevice8_Clear(hVideo->dev, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF000000, 1.0f, 0);
}
