/*
 * Geometry format
 */
#ifndef _GSTORED_H_
#define _GSTORED_H_

#ifdef __cplusplus
extern "C" {
#endif

/* A model vertex as the NV2A reads it (FVF XYZ | DIFFUSE | TEX1) */
typedef struct gl_vertex_f {
    float x, y, z;
    DWORD colour; /* the prelit colour, ARGB */
    float u, v;
} gl_vertex_f;

#define GL_VERTEX_FVF (D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1)

typedef struct gl_groupinfo {
    /*
     * Index count (a triangle list), and where they start in the model's indices
     */
    br_uint_32 count;
    br_uint_32 offset;

    /*
     * The group itself
     */
    struct v11group* group;

    /*
     * Stored renderer state for the group
     */
    br_renderer_state_stored* stored;

    /*
     * Stored default renderer state for the group
     */
    br_renderer_state_stored* default_state;
} gl_groupinfo;

#ifdef BR_GEOMETRY_STORED_PRIVATE

/*
 * Private state of geometry format
 */
typedef struct br_geometry_stored {
    /*
     * Dispatch table
     */
    const struct br_geometry_stored_dispatch* dispatch;

    /*
     * Standard object identifier
     */
    const char* identifier;

    /*
     * Pointer to owning device
     */
    struct br_device* device;

    struct br_geometry_v1_model* gv1model;

    br_boolean shared;
    struct v11model* model;

    IDirect3DVertexBuffer8* vb;
    int vb_class; /* its pool size class (VIDEO_VertexBufferGet) */
    IDirect3DVertexBuffer8* uv_vb; /* drawn from shared geometry: vb the positions, this the map coordinates */
    IDirect3DVertexBuffer8 share_hdr[2];
    DWORD share_colour; /* its vertices' one colour */
    br_uint_16* indices; /* all groups' triangles, each group's vertex numbers offset to its place in vb */
    br_uint_32 nvertices;
    struct br_renderer* renderer;

    gl_groupinfo* groups;
} br_geometry_stored;

#endif

#ifdef __cplusplus
};
#endif
#endif /* _GSTORED_H_ */
