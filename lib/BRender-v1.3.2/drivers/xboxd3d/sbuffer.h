/*
 * Stored buffer structure
 */
#ifndef _SBUFFER_H_
#define _SBUFFER_H_

#ifdef __cplusplus
extern "C" {
#endif

#ifdef BR_BUFFER_STORED_PRIVATE

/*
 * Block structure
 */
typedef struct br_buffer_stored {
    /*
     * Dispatch table
     */
    struct br_buffer_stored_dispatch *dispatch;

    /*
     * Standard object identifier
     */
    const char *identifier;

    br_device   *device;
    br_renderer *renderer;

    /*
     * Source pixelmap
     */
    br_pixelmap *source;

    /*
     * Copy of source flags
     */
    br_uint_16 source_flags;

    /*
     * The texture: P8 (through the device CLUT's palette) or R5G6B5, swizzled
     */
    IDirect3DTexture8* tex;
    br_boolean blended;

    /*
     * Loaded while XboxD3D_TextureMips was on (in sMipWanted's list): mipmapped by XboxD3D_TextureMipsAdd if there
     * is room; once mipped, kept so when updated again
     */
    br_boolean mip_wanted;
    br_boolean mipped;
    br_boolean arena; /* its texture is VIDEO_ArenaTextureGet's */
    struct br_buffer_stored* mip_next;
    br_size_t tex_bytes; /* level 0's, while sorting */

    /*
     * Object query templates.
     * FIXME: These should be stored on the device, but that can't
     *  be done until everything's ported to C.
     */
    struct br_tv_template *templates;

    br_boolean paletted_source_dirty;
    br_uint_32 palette_revision;
    struct br_device_clut *palette_pointer;

} br_buffer_stored;

#endif

#ifdef __cplusplus
};
#endif
#endif
