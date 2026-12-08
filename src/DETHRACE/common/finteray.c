#include "finteray.h"
#include "brender.h"
#include "brucetrk.h"
#include "car.h"
#include "depth.h"
#include "formats.h"
#include "globvars.h"
#include "harness/trace.h"
#include "raycast.h"
#include "world.h"
#include <math.h>
#include <stdlib.h>
#ifdef _XBOX
#include <string.h>
#endif

#define RAY_FACE_TOLERANCE (1.0 / 0x400000)

#ifdef _XBOX
/*
 * Face grids. The pick functions below test a model face by face, and a mod's track is often a few models of
 * thousands of faces each: the cars' floor and wall boxes and the opponents' line-of-sight rays were most of a
 * race's CPU time. A model with many faces gets a grid of them (each face in the cells its bounds touch); a
 * query then runs the same tests on just the faces in the cells its own bounds touch, in the same order (group,
 * then face), so it finds exactly what it found before. The track's grids are made as it loads (so the memory
 * is taken before the race sizes its replay buffer) and dropped with it, or when BRender changes a model.
 */
#define GRID_MIN_FACES 96
#define GRID_MAX_CELLS_A_FACE 32 /* a face over more is tested by every query of its model */
#define GRID_MAX_DIM 128
#define GRID_TABLE 4096 /* a power of two */

typedef struct tFace_grid {
    br_model* model;
    struct v11model* prepared;
    int nfaces;
    int* base; /* ngroups + 1: each group's first face in one numbering of the model's faces */
    br_vector3 origin;
    br_vector3 inv; /* cells a unit */
    int n[3];
    tU32* start; /* cells + 1 */
    tU16* ids;   /* each cell's faces, ascending */
    int nbig;
    tU16* big;
    br_size_t bytes;
} tFace_grid;

static tFace_grid* gFace_grids[GRID_TABLE];
static tFace_grid gGrid_tombstone;
static int gFace_grid_count;
static int gFace_grid_used; /* entries and tombstones */
static tU32* gGrid_mark;
static tU16* gGrid_cand;
static int gGrid_scratch_faces;
static br_size_t gFace_grid_bytes;

extern void (*BrModelChangedHook)(br_model* model);

static unsigned GridHash(br_model* pModel) {
    return ((unsigned)(size_t)pModel >> 4) * 2654435761u >> 20 & (GRID_TABLE - 1);
}

static int GridSlot(br_model* pModel) {
    unsigned i = GridHash(pModel);
    int n;

    for (n = 0; n < GRID_TABLE; n++, i = (i + 1) & (GRID_TABLE - 1)) {
        if (gFace_grids[i] == NULL) {
            return -1;
        }
        if (gFace_grids[i] != &gGrid_tombstone && gFace_grids[i]->model == pModel) {
            return i;
        }
    }
    return -1;
}

static void FreeFaceGrid(tFace_grid* pGrid) {
    gFace_grid_bytes -= pGrid->bytes;
    free(pGrid->base);
    free(pGrid->start);
    free(pGrid->ids);
    free(pGrid->big);
    free(pGrid);
}

static int gFace_grids_dropped;

static void DropFaceGrid(br_model* pModel) {
    int i;

    if (gFace_grid_count == 0) {
        return;
    }
    i = GridSlot(pModel);
    if (i >= 0) {
        if (++gFace_grids_dropped <= 8) {
            xbx_log("dethrace-x: face grid of %s dropped (the model changed)\n", pModel->identifier ? pModel->identifier : "?");
        }
        FreeFaceGrid(gFace_grids[i]);
        gFace_grids[i] = &gGrid_tombstone;
        gFace_grid_count--;
    }
}

static void GridCellRange(tFace_grid* pGrid, br_vector3* pMin, br_vector3* pMax, int* pC0, int* pC1) {
    int i;
    float c;

    /* (x - origin) * inv never decreases as x grows, so a face's cells and a query's overlap whenever the two
       bounds do */
    for (i = 0; i < 3; i++) {
        c = (pMin->v[i] - pGrid->origin.v[i]) * pGrid->inv.v[i];
        if (!(c >= 0.f)) {
            c = 0.f;
        } else if (c > (float)(pGrid->n[i] - 1)) {
            c = (float)(pGrid->n[i] - 1);
        }
        pC0[i] = (int)c;
        c = (pMax->v[i] - pGrid->origin.v[i]) * pGrid->inv.v[i];
        if (!(c >= 0.f)) {
            c = 0.f;
        } else if (c > (float)(pGrid->n[i] - 1)) {
            c = (float)(pGrid->n[i] - 1);
        }
        pC1[i] = (int)c;
    }
}

static void FaceBounds(struct v11group* pGroup, int pF, br_vector3* pMin, br_vector3* pMax) {
    int i;
    br_vector3* p0 = &pGroup->position[pGroup->vertex_numbers[pF].v[0]];
    br_vector3* p1 = &pGroup->position[pGroup->vertex_numbers[pF].v[1]];
    br_vector3* p2 = &pGroup->position[pGroup->vertex_numbers[pF].v[2]];

    for (i = 0; i < 3; i++) {
        pMin->v[i] = MIN(p0->v[i], MIN(p1->v[i], p2->v[i]));
        pMax->v[i] = MAX(p0->v[i], MAX(p1->v[i], p2->v[i]));
    }
}

static tFace_grid* BuildFaceGrid(br_model* pModel, struct v11model* pPrepared, int pNfaces) {
    tFace_grid* grid;
    br_vector3 lo, hi, fmin, fmax, extent;
    int g, f, i, x, y, z, id, cells, entries, target;
    int c0[3], c1[3];
    tU32* fill;
    float s;

    grid = calloc(1, sizeof(tFace_grid));
    if (grid == NULL) {
        return NULL;
    }
    grid->model = pModel;
    grid->prepared = pPrepared;
    grid->nfaces = pNfaces;
    grid->base = malloc((pPrepared->ngroups + 1) * sizeof(int));
    if (grid->base == NULL) {
        free(grid);
        return NULL;
    }
    BrVector3Set(&lo, BR_SCALAR_MAX, BR_SCALAR_MAX, BR_SCALAR_MAX);
    BrVector3Set(&hi, -BR_SCALAR_MAX, -BR_SCALAR_MAX, -BR_SCALAR_MAX);
    id = 0;
    for (g = 0; g < pPrepared->ngroups; g++) {
        grid->base[g] = id;
        for (f = 0; f < pPrepared->groups[g].nfaces; f++) {
            FaceBounds(&pPrepared->groups[g], f, &fmin, &fmax);
            for (i = 0; i < 3; i++) {
                lo.v[i] = MIN(lo.v[i], fmin.v[i]);
                hi.v[i] = MAX(hi.v[i], fmax.v[i]);
            }
        }
        id += pPrepared->groups[g].nfaces;
    }
    grid->base[g] = id;

    /* about three faces a cell: the cell size grown from the finest until there are few enough cells */
    BrVector3Sub(&extent, &hi, &lo);
    target = pNfaces / 3;
    s = MAX(extent.v[0], MAX(extent.v[1], extent.v[2])) / GRID_MAX_DIM;
    if (!(s > 0.f)) {
        s = 1.f;
    }
    for (;;) {
        cells = 1;
        for (i = 0; i < 3; i++) {
            grid->n[i] = (int)ceilf(extent.v[i] / s);
            if (grid->n[i] < 1) {
                grid->n[i] = 1;
            } else if (grid->n[i] > GRID_MAX_DIM) {
                grid->n[i] = GRID_MAX_DIM;
            }
            cells *= grid->n[i];
        }
        if (cells <= target || cells == 1) {
            break;
        }
        s *= 1.2f;
    }
    grid->origin = lo;
    for (i = 0; i < 3; i++) {
        grid->inv.v[i] = extent.v[i] > 0.f ? grid->n[i] / extent.v[i] : 0.f;
    }

    grid->start = calloc(cells + 1, sizeof(tU32));
    if (grid->start == NULL) {
        free(grid->base);
        free(grid);
        return NULL;
    }
    entries = 0;
    for (g = 0; g < pPrepared->ngroups; g++) {
        for (f = 0; f < pPrepared->groups[g].nfaces; f++) {
            FaceBounds(&pPrepared->groups[g], f, &fmin, &fmax);
            GridCellRange(grid, &fmin, &fmax, c0, c1);
            if ((c1[0] - c0[0] + 1) * (c1[1] - c0[1] + 1) * (c1[2] - c0[2] + 1) > GRID_MAX_CELLS_A_FACE) {
                grid->nbig++;
                continue;
            }
            for (z = c0[2]; z <= c1[2]; z++) {
                for (y = c0[1]; y <= c1[1]; y++) {
                    for (x = c0[0]; x <= c1[0]; x++) {
                        grid->start[(z * grid->n[1] + y) * grid->n[0] + x + 1]++;
                        entries++;
                    }
                }
            }
        }
    }
    for (i = 0; i < cells; i++) {
        grid->start[i + 1] += grid->start[i];
    }
    grid->ids = malloc((entries ? entries : 1) * sizeof(tU16));
    grid->big = malloc((grid->nbig ? grid->nbig : 1) * sizeof(tU16));
    fill = malloc(cells * sizeof(tU32));
    if (grid->ids == NULL || grid->big == NULL || fill == NULL) {
        free(fill);
        free(grid->ids);
        free(grid->big);
        free(grid->start);
        free(grid->base);
        free(grid);
        return NULL;
    }
    memcpy(fill, grid->start, cells * sizeof(tU32));
    grid->nbig = 0;
    for (g = 0; g < pPrepared->ngroups; g++) {
        for (f = 0; f < pPrepared->groups[g].nfaces; f++) {
            id = grid->base[g] + f;
            FaceBounds(&pPrepared->groups[g], f, &fmin, &fmax);
            GridCellRange(grid, &fmin, &fmax, c0, c1);
            if ((c1[0] - c0[0] + 1) * (c1[1] - c0[1] + 1) * (c1[2] - c0[2] + 1) > GRID_MAX_CELLS_A_FACE) {
                grid->big[grid->nbig++] = (tU16)id;
                continue;
            }
            for (z = c0[2]; z <= c1[2]; z++) {
                for (y = c0[1]; y <= c1[1]; y++) {
                    for (x = c0[0]; x <= c1[0]; x++) {
                        grid->ids[fill[(z * grid->n[1] + y) * grid->n[0] + x]++] = (tU16)id;
                    }
                }
            }
        }
    }
    free(fill);
    grid->bytes = sizeof(tFace_grid) + (pPrepared->ngroups + 1) * sizeof(int) + (cells + 1) * sizeof(tU32)
        + entries * sizeof(tU16) + grid->nbig * sizeof(tU16);
    return grid;
}

/* pBuild: made if it isn't there (only as the track loads: a model changed in the race just goes unaided) */
static tFace_grid* FaceGrid(br_model* pModel, struct v11model* pPrepared, int pBuild) {
    int g, i, nfaces;
    unsigned h;
    tFace_grid* grid;

    if (pPrepared == NULL) {
        return NULL;
    }
    if (gFace_grid_count != 0) {
        i = GridSlot(pModel);
        if (i >= 0) {
            if (gFace_grids[i]->prepared == pPrepared) {
                return gFace_grids[i];
            }
            DropFaceGrid(pModel);
        }
    }
    if (!pBuild) {
        return NULL;
    }
    nfaces = 0;
    for (g = 0; g < pPrepared->ngroups; g++) {
        nfaces += pPrepared->groups[g].nfaces;
    }
    if (nfaces < GRID_MIN_FACES || nfaces > 65535 || gFace_grid_used >= GRID_TABLE * 3 / 4) {
        return NULL;
    }
    if (nfaces > gGrid_scratch_faces) {
        tU32* mark = calloc((nfaces + 31) / 32, sizeof(tU32));
        tU16* cand = malloc(nfaces * sizeof(tU16));
        if (mark == NULL || cand == NULL) {
            free(mark);
            free(cand);
            return NULL;
        }
        free(gGrid_mark);
        free(gGrid_cand);
        gGrid_mark = mark;
        gGrid_cand = cand;
        gGrid_scratch_faces = nfaces;
    }
    grid = BuildFaceGrid(pModel, pPrepared, nfaces);
    if (grid == NULL) {
        return NULL;
    }
    BrModelChangedHook = DropFaceGrid;
    for (h = GridHash(pModel);; h = (h + 1) & (GRID_TABLE - 1)) {
        if (gFace_grids[h] == NULL) {
            gFace_grid_used++;
            break;
        }
        if (gFace_grids[h] == &gGrid_tombstone) {
            break;
        }
    }
    gFace_grids[h] = grid;
    gFace_grid_count++;
    gFace_grid_bytes += grid->bytes;
    return grid;
}

static int CmpFaceId(const void* a, const void* b) {
    return (int)*(const tU16*)a - (int)*(const tU16*)b;
}

/* The faces whose cells the bounds touch, ascending, in gGrid_cand; -1 if that is most of the model (test it all) */
static int GridGather(tFace_grid* pGrid, br_vector3* pMin, br_vector3* pMax) {
    int c0[3], c1[3];
    int x, y, z, n, total, cell, k, i, j;
    tU16 id, t;

    GridCellRange(pGrid, pMin, pMax, c0, c1);
    total = pGrid->nbig;
    for (z = c0[2]; z <= c1[2]; z++) {
        for (y = c0[1]; y <= c1[1]; y++) {
            cell = (z * pGrid->n[1] + y) * pGrid->n[0];
            total += pGrid->start[cell + c1[0] + 1] - pGrid->start[cell + c0[0]];
        }
    }
    if (total > pGrid->nfaces / 2) {
        return -1;
    }
    n = 0;
    for (k = 0; k < pGrid->nbig; k++) {
        id = pGrid->big[k];
        gGrid_mark[id >> 5] |= 1u << (id & 31);
        gGrid_cand[n++] = id;
    }
    for (z = c0[2]; z <= c1[2]; z++) {
        for (y = c0[1]; y <= c1[1]; y++) {
            cell = (z * pGrid->n[1] + y) * pGrid->n[0];
            for (k = pGrid->start[cell + c0[0]]; k < (int)pGrid->start[cell + c1[0] + 1]; k++) {
                id = pGrid->ids[k];
                if (!(gGrid_mark[id >> 5] & (1u << (id & 31)))) {
                    gGrid_mark[id >> 5] |= 1u << (id & 31);
                    gGrid_cand[n++] = id;
                }
            }
        }
    }
    for (k = 0; k < n; k++) {
        gGrid_mark[gGrid_cand[k] >> 5] = 0;
    }
    if (n <= 48) {
        for (i = 1; i < n; i++) {
            t = gGrid_cand[i];
            for (j = i; j > 0 && gGrid_cand[j - 1] > t; j--) {
                gGrid_cand[j] = gGrid_cand[j - 1];
            }
            gGrid_cand[j] = t;
        }
    } else {
        qsort(gGrid_cand, n, sizeof(tU16), CmpFaceId);
    }
    return n;
}

/* The track loaded: grids for its big models. */
void PrepareTrackFaceGrids(void) {
    int i, n = 0;

    {
        int faces = 0, most = 0, g;
        for (i = 0; i < gTrack_storage_space.models_count; i++) {
            br_model* m = gTrack_storage_space.models[i];
            int nf = 0;
            if (m == NULL || m->prepared == NULL) {
                continue;
            }
            for (g = 0; g < V11MODEL(m)->ngroups; g++) {
                nf += V11MODEL(m)->groups[g].nfaces;
            }
            faces += nf;
            most = MAX(most, nf);
        }
        xbx_log("dethrace-x: track: %d models, %d faces, most in one %d\n", gTrack_storage_space.models_count, faces, most);
    }
    for (i = 0; i < gTrack_storage_space.models_count; i++) {
        br_model* m = gTrack_storage_space.models[i];
        if (m != NULL && FaceGrid(m, m->prepared, 1) != NULL) {
            n++;
        }
    }
    xbx_log("dethrace-x: %d track models gridded for picking, %u KB\n", n, (unsigned)(gFace_grid_bytes / 1024));
}

/* The track goes: every grid with it (the models are freed in a block, not each by BrModelFree). */
void DisposeFaceGrids(void) {
    int i;

    for (i = 0; i < GRID_TABLE; i++) {
        if (gFace_grids[i] != NULL && gFace_grids[i] != &gGrid_tombstone) {
            FreeFaceGrid(gFace_grids[i]);
        }
        gFace_grids[i] = NULL;
    }
    gFace_grid_count = 0;
    gFace_grid_used = 0;
    free(gGrid_mark);
    free(gGrid_cand);
    gGrid_mark = NULL;
    gGrid_cand = NULL;
    gGrid_scratch_faces = 0;
}
#endif

// GLOBAL: CARM95 0x0051e8fc
int gPling_materials = 1;

// GLOBAL: CARM95 0x0051e900
br_material* gSub_material;

// GLOBAL: CARM95 0x0051e904
br_material* gReal_material;

// GLOBAL: CARM95 0x0051e908
int gNfaces;

// GLOBAL: CARM95 0x0053e558
br_matrix34 gPick_model_to_view__finteray; // suffix added to avoid duplicate symbol

// GLOBAL: CARM95 0x0053e588
int gTemp_group;

// GLOBAL: CARM95 0x0053e54c
br_model* gNearest_model;

// GLOBAL: CARM95 0x0053e58c
br_model* gSelected_model;

// GLOBAL: CARM95 0x0053e554
int gNearest_face_group;

// GLOBAL: CARM95 0x0053e548
int gNearest_face;

// GLOBAL: CARM95 0x0053e550
br_scalar gNearest_T;

// GLOBAL: CARM95 0x00550240
tFace_ref* gPling_face;

// IDA: int __cdecl BadDiv(br_scalar a, br_scalar b)
// Suffix added to avoid duplicate symbol
// FUNCTION: CARM95 0x004abe0c
int BadDiv__finteray(br_scalar a, br_scalar b) {
    //
    return (float)fabs(b) < 1.0f && (float)fabs(a) > (float)fabs(b) * BR_SCALAR_MAX;
}

// IDA: void __usercall DRVector2AccumulateScale(br_vector2 *a@<EAX>, br_vector2 *b@<EDX>, br_scalar s)
// Suffix added to avoid duplicate symbol
// FUNCTION: CARM95 0x004abe5b
void DRVector2AccumulateScale__finteray(br_vector2* a, br_vector2* b, br_scalar s) {

    a->v[0] = b->v[0] * s + a->v[0];
    a->v[1] = b->v[1] * s + a->v[1];
}

// IDA: int __usercall PickBoundsTestRay@<EAX>(br_bounds *b@<EAX>, br_vector3 *rp@<EDX>, br_vector3 *rd@<EBX>, br_scalar t_near, br_scalar t_far, br_scalar *new_t_near, br_scalar *new_t_far)
//  Suffix added to avoid duplicate symbol
// FUNCTION: CARM95 0x004ab244
int PickBoundsTestRay__finteray(br_bounds* b, br_vector3* rp, br_vector3* rd, br_scalar t_near, br_scalar t_far, br_scalar* new_t_near, br_scalar* new_t_far) {
    int i;
    float s;
    float t;

    for (i = 0; i < 3; i++) {
        if (rd->v[i] < -2 * BR_SCALAR_EPSILON) {
            s = -1.0f / rd->v[i];
            t = (rp->v[i] - b->max.v[i]) * s;
            if (t > BR_SCALAR_MAX) {
                t_near = BR_SCALAR_MAX;
            } else if (t > t_near) {
                t_near = t;
            }
            t = (rp->v[i] - b->min.v[i]) * s;
            if (t < BR_SCALAR_MIN) {
                t_far = BR_SCALAR_MIN;
            } else if (t < t_far) {
                t_far = t;
            }
        } else if (rd->v[i] > 2 * BR_SCALAR_EPSILON) {
            s = -1.0f / rd->v[i];
            t = (rp->v[i] - b->max.v[i]) * s;
            if (t < BR_SCALAR_MIN) {
                t_far = BR_SCALAR_MIN;
            } else if (t < t_far) {
                t_far = t;
            }
            t = (rp->v[i] - b->min.v[i]) * s;
            if (t > BR_SCALAR_MAX) {
                t_near = BR_SCALAR_MAX;
            } else if (t > t_near) {
                t_near = t;
            }
        } else if (rp->v[i] > b->max.v[i] || rp->v[i] < b->min.v[i]) {
            return 0;
        }
    }
    if (t_far >= t_near) {
        *new_t_near = t_near;
        *new_t_far = t_far;
        return 1;
    } else {
        return 0;
    }
}

// IDA: int __usercall ActorRayPick2D@<EAX>(br_actor *ap@<EAX>, br_vector3 *pPosition@<EDX>, br_vector3 *pDir@<EBX>, br_model *model@<ECX>, br_material *material, dr_pick2d_cbfn *callback)
// FUNCTION: CARM95 0x004aaf5a
int ActorRayPick2D(br_actor* ap, br_vector3* pPosition, br_vector3* pDir, br_model* model, br_material* material, dr_pick2d_cbfn* callback) {
    br_actor* a;
    br_model* this_model;
    br_material* this_material;
    br_scalar t_near;
    br_scalar t_far;
    int r;
    br_matrix34 mat;
    br_matrix34 invmat;
    br_vector3 pos;
    br_vector3 dir;
    void* arg;

    t_near = 0.0;
    t_far = 1.0;
    r = 0;
    arg = NULL;
    if (ap->model != NULL) {
        this_model = ap->model;
    } else {
        this_model = model;
    }
    if (ap->material != NULL) {
        this_material = ap->material;
    } else {
        this_material = material;
    }
    if (ap->render_style == BR_RSTYLE_NONE) {
        return 0;
    }
    if (ap->identifier != NULL && ap->identifier[0] == '&') {
        BrTransformToMatrix34(&mat, &ap->t);
        BrMatrix34Inverse(&invmat, &mat);
        BrMatrix34ApplyP(&pos, pPosition, &invmat);
        BrMatrix34ApplyV(&dir, pDir, &invmat);
        pPosition = &pos;
        pDir = &dir;
    }
    switch (ap->type) {
    case BR_ACTOR_MODEL:
        if (PickBoundsTestRay__finteray(&this_model->bounds, pPosition, pDir, t_near, t_far, &t_near, &t_far)) {
            t_near = 0.0;
            t_far = MIN(1.f, gNearest_T);
            r = callback(ap, this_model, this_material, pPosition, pDir, t_near, t_far, arg);
            if (r) {
                break;
            }
        }
        if (r) {
            break;
        }
        /* fall through */
    default:
        for (a = ap->children; a != NULL; a = a->next) {
            r = ActorRayPick2D(a, pPosition, pDir, this_model, this_material, callback);
            if (r) {
                break;
            }
        }
        break;
    case BR_ACTOR_BOUNDS:
    case BR_ACTOR_BOUNDS_CORRECT:
        if (PickBoundsTestRay__finteray((br_bounds*)ap->type_data, pPosition, pDir, t_near, t_far, &t_near, &t_far)) {
            for (a = ap->children; a != NULL; a = a->next) {
                r = ActorRayPick2D(a, pPosition, pDir, this_model, this_material, callback);
                if (r) {
                    break;
                }
            }
        }
        break;
    }
    return r;
}

// IDA: int __usercall DRSceneRayPick2D@<EAX>(br_actor *world@<EAX>, br_vector3 *pPosition@<EDX>, br_vector3 *pDir@<EBX>, dr_pick2d_cbfn *callback@<ECX>)
// FUNCTION: CARM95 0x004aaf10
int DRSceneRayPick2D(br_actor* world, br_vector3* pPosition, br_vector3* pDir, dr_pick2d_cbfn* callback) {

    BrMatrix34Inverse(&gPick_model_to_view__finteray, &world->t.t.mat);
    // LOG_WARN_ONCE("Missing material and model pointers to ActorRayPick2D");
    return ActorRayPick2D(world, pPosition, pDir, model_unk1, material_unk1, callback);
}

/* DRModelPick2D's test of one face (the original loop's body) */
static __attribute__((always_inline)) inline int DRModelPick2DFace(br_model* model, br_material* material, br_vector3* ray_pos, br_vector3* ray_dir, br_scalar t_near, br_scalar t_far, dr_modelpick2d_cbfn* callback, void* arg, int group, int f) {

    // DR_FACE* fp;
    int axis_m;
    int axis_0;
    int axis_1;
    br_scalar t;
    br_scalar n;
    br_scalar d;
    br_vector3 p;
    float u0;
    float u1;
    float u2;
    float v0;
    float v1;
    float v2;
    br_scalar v0i1;
    br_scalar v0i2;
    float alpha;
    float beta;
    float f_d;
    float f_n;
    br_scalar s_alpha;
    br_scalar s_beta;
    br_vector2 map;
    int v;
    int e;
    int r;
    br_material* this_material;
    br_scalar numerator;
    float f_numerator;

    struct v11group* grp_ptr;
    br_vector4* eqn;

    grp_ptr = &V11MODEL(model)->groups[group];
    eqn = &V11MODEL(model)->groups[group].eqn[f];
    if (V11MODEL(model)->groups[group].user) {
        this_material = V11MODEL(model)->groups[group].user;
    } else {
        this_material = material;
    }
    d = BrVector3Dot(eqn, ray_dir);
    if (fabs(d) >= 0.00000023841858 && (!this_material || !this_material->identifier || *this_material->identifier != '!' || !gPling_materials)
        && (!this_material || (this_material->flags & (BR_MATF_TWO_SIDED | BR_MATF_ALWAYS_VISIBLE)) != 0 || d <= 0.0)) {
        numerator = eqn->v[1] * ray_pos->v[1]
            + eqn->v[2] * ray_pos->v[2]
            + eqn->v[0] * ray_pos->v[0]
            - eqn->v[3];
        if (!BadDiv__finteray(numerator, d)) {
            t = -(numerator / d);
            if (t >= t_near && t <= t_far) {
                BrVector3Scale(&p, ray_dir, t);
                BrVector3Accumulate(&p, ray_pos);
                axis_m = fabs(eqn->v[0]) < fabs(eqn->v[1]);
                if (fabs(eqn->v[2]) > fabs(eqn->v[axis_m])) {
                    axis_m = 2;
                }
                if (axis_m) {
                    axis_0 = 0;
                    if (axis_m == 1) {
                        axis_1 = 2;
                    } else {
                        axis_1 = 1;
                    }
                } else {
                    axis_0 = 1;
                    axis_1 = 2;
                }

                v0 = grp_ptr->position[grp_ptr->vertex_numbers[f].v[0]].v[axis_0];
                u0 = grp_ptr->position[grp_ptr->vertex_numbers[f].v[0]].v[axis_1];
                v1 = grp_ptr->position[grp_ptr->vertex_numbers[f].v[1]].v[axis_0] - v0;
                u1 = grp_ptr->position[grp_ptr->vertex_numbers[f].v[1]].v[axis_1] - u0;
                v2 = grp_ptr->position[grp_ptr->vertex_numbers[f].v[2]].v[axis_0] - v0;
                u2 = grp_ptr->position[grp_ptr->vertex_numbers[f].v[2]].v[axis_1] - u0;

                v0i1 = p.v[axis_0] - v0;
                v0i2 = p.v[axis_1] - u0;
                if (fabs(v1) > 0.0000002384185791015625) {
                    f_n = u2 * v1 - u1 * v2;
                    f_d = v0i2 * v1 - u1 * v0i1;
                    if (fabs(f_n) < fabs(f_d)) {
                        return 0;
                    }
                    if (f_n == 0) {
                        return 0;
                    }
                    beta = f_d / f_n;
                    if (beta < 0.0 || beta > 1.0 || v1 == 0.0) {
                        return 0;
                    }
                    alpha = (v0i1 - beta * v2) / v1;
                } else {
                    if (fabs(v2) < fabs(v0i1)) {
                        return 0;
                    }
                    if (v2 == 0) {
                        return 0;
                    }

                    beta = v0i1 / v2;
                    if (beta < 0.0 || beta > 1.0 || u1 == 0.0) {
                        return 0;
                    }
                    alpha = (v0i2 - beta * u2) / u1;
                }

                if (alpha >= 0.0 && beta + alpha <= 1.0) {
                    s_alpha = alpha;
                    s_beta = beta;
                    BrVector2Scale(&map, &grp_ptr->map[grp_ptr->vertex_numbers[f].v[1]], s_alpha);
                    DRVector2AccumulateScale__finteray(
                        &map,
                        &grp_ptr->map[grp_ptr->vertex_numbers[f].v[2]],
                        s_beta);
                    DRVector2AccumulateScale__finteray(
                        &map,
                        &grp_ptr->map[grp_ptr->vertex_numbers[f].v[0]],
                        1.0 - (s_alpha + s_beta));
                    v = 0;
                    e = 1;
                    if (s_alpha <= s_beta) {
                        if (0.5 - s_beta / 2.0 > s_alpha) {
                            e = 0;
                        }
                        if (1.0 - s_beta * 2.0 < s_alpha) {
                            v = 1;
                        }
                    } else {
                        if (1.0 - s_beta * 2.0 > s_alpha) {
                            e = 2;
                        }
                        if (0.5 - s_beta / 2.0 < s_alpha) {
                            v = 2;
                        }
                    }
                    gTemp_group = group;
                    r = callback(model, this_material, ray_pos, ray_dir, t, f, e, v, &p, &map, arg);
                    if (r) {
                        return r;
                    }
                }
            }
        }
    }
    return 0;
}

static int FullModelPick2D(br_model* model, br_material* material, br_vector3* ray_pos, br_vector3* ray_dir, br_scalar t_near, br_scalar t_far, dr_modelpick2d_cbfn* callback, void* arg) {
    int f;
    int r;
    int group;

    for (group = 0; group < V11MODEL(model)->ngroups; group++) {
        for (f = 0; f < V11MODEL(model)->groups[group].nfaces; f++) {
            r = DRModelPick2DFace(model, material, ray_pos, ray_dir, t_near, t_far, callback, arg, group, f);
            if (r) {
                return r;
            }
        }
    }
    return 0;
}

#ifdef _XBOX
/* The faces near the ray (GridGather) tested as the full loop would, its result in *pR; 0: not done (test them all) */
static int GridRayGather(tFace_grid* grid, br_vector3* ray_pos, br_vector3* ray_dir, br_scalar t_near, br_scalar t_far) {
    br_vector3 lo, hi, p0, p1;
    float margin;
    int i;

    /* the ray's span; a hit is on the face and in the span, give or take rounding */
    BrVector3Scale(&p0, ray_dir, t_near);
    BrVector3Accumulate(&p0, ray_pos);
    BrVector3Scale(&p1, ray_dir, t_far);
    BrVector3Accumulate(&p1, ray_pos);
    margin = 0.f;
    for (i = 0; i < 3; i++) {
        lo.v[i] = MIN(p0.v[i], p1.v[i]);
        hi.v[i] = MAX(p0.v[i], p1.v[i]);
        margin = MAX(margin, MAX(fabsf(lo.v[i]), fabsf(hi.v[i])));
    }
    margin = 0.01f + margin * 0.0001f;
    for (i = 0; i < 3; i++) {
        lo.v[i] -= margin;
        hi.v[i] += margin;
    }
    return GridGather(grid, &lo, &hi);
}

/* raycast.c's DRModelPick2D (its own sums): a big model's faces near the ray, ascending, as numbered from *pBase's
   groups; -1 with no grid or if that is most of the model */
int XBX_FaceGridRayFaces(br_model* pModel, br_vector3* pRay_pos, br_vector3* pRay_dir, br_scalar pT_near, br_scalar pT_far, const tU16** pCand, const int** pBase) {
    tFace_grid* grid = FaceGrid(pModel, V11MODEL(pModel), 0);
    int n;

    if (grid == NULL) {
        return -1;
    }
    n = GridRayGather(grid, pRay_pos, pRay_dir, pT_near, pT_far);
    *pCand = gGrid_cand;
    *pBase = grid->base;
    return n;
}

static int GridModelPick2D(tFace_grid* grid, br_model* model, br_material* material, br_vector3* ray_pos, br_vector3* ray_dir, br_scalar t_near, br_scalar t_far, dr_modelpick2d_cbfn* callback, void* arg, int* pR) {
    int k, n, r, group;

    n = GridRayGather(grid, ray_pos, ray_dir, t_near, t_far);
    if (n < 0) {
        return 0;
    }
    *pR = 0;
    group = 0;
    for (k = 0; k < n; k++) {
        while (gGrid_cand[k] >= grid->base[group + 1]) {
            group++;
        }
        r = DRModelPick2DFace(model, material, ray_pos, ray_dir, t_near, t_far, callback, arg, group, gGrid_cand[k] - grid->base[group]);
        if (r) {
            *pR = r;
            return 1;
        }
    }
    return 1;
}

#endif

// IDA: int __usercall DRModelPick2D@<EAX>(br_model *model@<EAX>, br_material *material@<EDX>, br_vector3 *ray_pos@<EBX>, br_vector3 *ray_dir@<ECX>, br_scalar t_near, br_scalar t_far, dr_modelpick2d_cbfn *callback, void *arg)
//  Suffix added to avoid duplicate symbol
// FUNCTION: CARM95 0x004ab5e4
int DRModelPick2D__finteray(br_model* model, br_material* material, br_vector3* ray_pos, br_vector3* ray_dir, br_scalar t_near, br_scalar t_far, dr_modelpick2d_cbfn* callback, void* arg) {

    t_near -= 0.00001f;
    t_far += 0.00001f;
#ifdef _XBOX
    {
        tFace_grid* grid = FaceGrid(model, V11MODEL(model), 0);
        int r;
        if (grid != NULL && GridModelPick2D(grid, model, material, ray_pos, ray_dir, t_near, t_far, callback, arg, &r)) {
            return r;
        }
    }
#endif
    return FullModelPick2D(model, material, ray_pos, ray_dir, t_near, t_far, callback, arg);
}

// IDA: int __cdecl FindHighestPolyCallBack(br_model *pModel, br_material *pMaterial, br_vector3 *pRay_pos, br_vector3 *pRay_dir, br_scalar pT, int pF, int pE, int pV, br_vector3 *pPoint, br_vector2 *pMap, void *pArg)
// Suffix added to avoid duplicate symbol
// FUNCTION: CARM95 0x004abe8d
int FindHighestPolyCallBack__finteray(br_model* pModel, br_material* pMaterial, br_vector3* pRay_pos, br_vector3* pRay_dir, br_scalar pT, int pF, int pE, int pV, br_vector3* pPoint, br_vector2* pMap, void* pArg) {

    if ((pT) < gNearest_T) {
        gNearest_T = pT;
        gNearest_model = pModel;
        gNearest_face = pF;
        gNearest_face_group = gTemp_group;
    }
    return 0;
}

// IDA: int __cdecl FindHighestCallBack(br_actor *pActor, br_model *pModel, br_material *pMaterial, br_vector3 *pRay_pos, br_vector3 *pRay_dir, br_scalar pT_near, br_scalar pT_far, void *pArg)
// Suffix added to avoid duplicate symbol
// FUNCTION: CARM95 0x004ab584
int FindHighestCallBack__finteray(br_actor* pActor, br_model* pModel, br_material* pMaterial, br_vector3* pRay_pos, br_vector3* pRay_dir, br_scalar pT_near, br_scalar pT_far, void* pArg) {

    if (gProgram_state.current_car.current_car_actor < 0
        || gProgram_state.current_car.car_model_actors[gProgram_state.current_car.current_car_actor].actor != pActor) {
        DRModelPick2D__finteray(pModel, pMaterial, pRay_pos, pRay_dir, pT_near, pT_far, FindHighestPolyCallBack__finteray, pArg);
    }
    return 0;
}

// IDA: void __usercall FindFace(br_vector3 *pPosition@<EAX>, br_vector3 *pDir@<EDX>, br_vector3 *nor@<EBX>, br_scalar *t@<ECX>, br_material **material)
// FUNCTION: CARM95 0x004ab47d
void FindFace(br_vector3* pPosition, br_vector3* pDir, br_vector3* nor, br_scalar* t, br_material** material) {
    int group;

    br_vector4* eqn;

    gNearest_T = 100.0f;
    DRSceneRayPick2D(gTrack_actor, pPosition, pDir, FindHighestCallBack__finteray);
    *t = gNearest_T;
    if (*t < 100.0f) {
        group = gNearest_face_group;
        eqn = &V11MODEL(gNearest_model)->groups[group].eqn[gNearest_face];
        nor->v[0] = eqn->v[0];
        nor->v[1] = eqn->v[1];
        nor->v[2] = eqn->v[2];
        *material = V11MODEL(gNearest_model)->groups[group].user;
    }
}

// IDA: void __cdecl EnablePlingMaterials()
// FUNCTION: CARM95 0x004abed5
void EnablePlingMaterials(void) {

    gPling_materials = 1;
}

// IDA: void __cdecl DisablePlingMaterials()
// FUNCTION: CARM95 0x004abeea
void DisablePlingMaterials(void) {

    gPling_materials = 0;
}

// IDA: void __usercall CheckSingleFace(tFace_ref *pFace@<EAX>, br_vector3 *ray_pos@<EDX>, br_vector3 *ray_dir@<EBX>, br_vector3 *normal@<ECX>, br_scalar *rt)
// FUNCTION: CARM95 0x004abeff
void CheckSingleFace(tFace_ref* pFace, br_vector3* ray_pos, br_vector3* ray_dir, br_vector3* normal, br_scalar* rt) {
    br_scalar t;
    br_scalar numerator;
    br_scalar d;
    br_vector3 p;
    br_vector3 tv;
    int axis_m;
    int axis_0;
    int axis_1;
    double u0;
    double u1;
    double u2;
    double v0;
    double v1;
    double v2;
    br_scalar v0i1;
    br_scalar v0i2;
    double alpha;
    double beta;
    double f_d;
    double f_n;
    double f_numerator;
    br_material* this_material;

    this_material = pFace->material;
    *rt = 100.0;

    d = pFace->normal.v[1] * ray_dir->v[1] + ray_dir->v[2] * pFace->normal.v[2] + ray_dir->v[0] * pFace->normal.v[0];
    if (this_material != NULL && (this_material->flags & (BR_MATF_TWO_SIDED | BR_MATF_ALWAYS_VISIBLE)) == 0 && d > 0.0f) {
        return;
    }
    if (this_material != NULL && this_material->identifier != NULL && *this_material->identifier == '!' && gPling_materials) {
        return;
    }
    if ((float)fabs(d) < 0.00000023841858f) {
        return;
    }

    BrVector3Sub(&tv, ray_pos, &pFace->v[0]);
    numerator = BrVector3Dot(&pFace->normal, &tv);
    if (BadDiv__finteray(numerator, d)) {
        return;
    }

    if (d <= 0.0f) {
        if (numerator < -0.001 || numerator > -d + 0.003) {
            return;
        }
    } else {
        if (-numerator < -0.001 || -numerator > d + 0.003) {
            return;
        }
    }
    t = -(numerator / d);
    if (t > 1.0f) {
        t = 1.0f;
    }

    BrVector3Scale(&p, ray_dir, t);
    BrVector3Accumulate(&p, ray_pos);

    axis_m = 0;
    if (fabs(pFace->normal.v[0]) < fabs(pFace->normal.v[1])) {
        axis_m = 1;
    }
    if (fabs(pFace->normal.v[2]) > fabs(pFace->normal.v[axis_m])) {
        axis_m = 2;
    }
    switch (axis_m) {
    case 0:
        axis_0 = 1;
        axis_1 = 2;
        break;
    case 1:
        axis_0 = 0;
        axis_1 = 2;
        break;
    case 2:
        axis_0 = 0;
        axis_1 = 1;
        break;
    }

    v0i1 = pFace->v[0].v[axis_0];
    v0i2 = pFace->v[0].v[axis_1];
    u1 = pFace->v[1].v[axis_0] - v0i1;
    v1 = pFace->v[1].v[axis_1] - v0i2;
    u2 = pFace->v[2].v[axis_0] - v0i1;
    v2 = pFace->v[2].v[axis_1] - v0i2;
    u0 = p.v[axis_0] - v0i1;
    v0 = p.v[axis_1] - v0i2;
    if (fabs(u1) <= 0.0000002384185791015625) {
        beta = u0 / u2;
        f_numerator = v0 - v2 * beta;
        alpha = f_numerator / v1;
    } else {
        f_n = v0 * u1 - u0 * v1;
        f_d = u1 * v2 - v1 * u2;
        if (f_d == 0) {
            return;
        }
        beta = f_n / f_d;
        f_numerator = u0 - beta * u2;
        alpha = f_numerator / u1;
    }
    if (alpha < -0.0001 || beta < -0.0001 || alpha + beta > 1.0001) {
        return;
    }
    *rt = t;
    BrVector3Copy(normal, &pFace->normal);
    if (d > 0.0f) {
        BrVector3Negate(normal, normal);
    }
}

// IDA: void __usercall MultiRayCheckSingleFace(int pNum_rays@<EAX>, tFace_ref *pFace@<EDX>, br_vector3 *ray_pos@<EBX>, br_vector3 *ray_dir@<ECX>, br_vector3 *normal, br_scalar *rt)
// FUNCTION: CARM95 0x004ac3b7
void MultiRayCheckSingleFace(int pNum_rays, tFace_ref* pFace, br_vector3* ray_pos, br_vector3* ray_dir, br_vector3* normal, br_scalar* rt) {
    int i;
    br_scalar t[4];
    br_scalar numerator;
    br_scalar d;
    br_vector3 p[4];
    br_vector3 tv;
    int axis_m;
    int axis_0;
    int axis_1;
    double u0[4];
    double u1;
    double u2;
    double v0[4];
    double v1;
    double v2;
    br_scalar v0i1;
    br_scalar v0i2;
    double alpha;
    double beta;
    double f_d;
    double f_n;
    double f_numerator;
    br_material* this_material;

    this_material = pFace->material;
    d = pFace->normal.v[1] * ray_dir->v[1] + ray_dir->v[2] * pFace->normal.v[2] + ray_dir->v[0] * pFace->normal.v[0];
    for (i = 0; i < pNum_rays; ++i) {
        rt[i] = 100.0f;
    }
    if (this_material && (this_material->flags & (BR_MATF_TWO_SIDED | BR_MATF_ALWAYS_VISIBLE)) == 0 && d > 0.0f) {
        return;
    }
    if (this_material && this_material->identifier && *this_material->identifier == '!' && gPling_materials) {
        return;
    }
    if ((br_scalar)fabs(d) < (br_scalar)RAY_FACE_TOLERANCE) {
        return;
    }
    for (i = 0; i < pNum_rays; ++i) {
        BrVector3Sub(&tv, &ray_pos[i], &pFace->v[0]);
        numerator = BrVector3Dot(&pFace->normal, &tv);
        if (BadDiv__finteray(numerator, d)) {
            return;
        }
        if (d <= 0.0f) {
            if (numerator < -0.001 || -d + 0.003 < numerator) {
                t[i] = 100.0f;
                continue;
            }
        } else {
            if (-numerator < -0.001 || -numerator > d + 0.003) {
                t[i] = 100.0f;
                continue;
            }
        }
        t[i] = -(numerator / d);
        if (t[i] > 1.0f) {
            t[i] = 1.0f;
        }
        BrVector3Scale(&p[i], ray_dir, t[i]);
        BrVector3Accumulate(&p[i], &ray_pos[i]);
    }

    axis_m = 0;
    if (fabs(pFace->normal.v[0]) <= fabs(pFace->normal.v[1])) {
        axis_m = 1;
    }
    if (fabs(pFace->normal.v[2]) > fabs(pFace->normal.v[axis_m])) {
        axis_m = 2;
    }
    switch (axis_m) {
    case 0:
        axis_0 = 1;
        axis_1 = 2;
        break;
    case 1:
        axis_0 = 0;
        axis_1 = 2;
        break;
    case 2:
        axis_0 = 0;
        axis_1 = 1;
        break;
    }
    v0i1 = pFace->v[0].v[axis_0];
    v0i2 = pFace->v[0].v[axis_1];
    u1 = pFace->v[1].v[axis_0] - v0i1;
    v1 = pFace->v[1].v[axis_1] - v0i2;
    u2 = pFace->v[2].v[axis_0] - v0i1;
    v2 = pFace->v[2].v[axis_1] - v0i2;
    for (i = 0; i < pNum_rays; ++i) {
        if (t[i] == 100.0f) {
            continue;
        }
        u0[i] = p[i].v[axis_0] - v0i1;
        v0[i] = p[i].v[axis_1] - v0i2;
        if (fabs(u1) <= RAY_FACE_TOLERANCE) {
            beta = u0[i] / u2;
            f_numerator = v0[i] - beta * v2;
            alpha = f_numerator / v1;
        } else {
            f_n = v0[i] * u1 - u0[i] * v1;
            f_d = v2 * u1 - v1 * u2;
            if (f_d == 0) {
                continue;
            }
            beta = f_n / f_d;
            f_numerator = u0[i] - beta * u2;
            alpha = f_numerator / u1;
        }
        if (alpha < -0.0001 || beta < -0.0001 || alpha + beta > 1.0001) {
            continue;
        }
        rt[i] = t[i];
        BrVector3Copy(normal, &pFace->normal);
        if (d > 0.0f) {
            BrVector3Negate(normal, &pFace->normal);
        }
    }
}

// IDA: void __usercall GetNewBoundingBox(br_bounds *b2@<EAX>, br_bounds *b1@<EDX>, br_matrix34 *m@<EBX>)
// FUNCTION: CARM95 0x004acaa2
void GetNewBoundingBox(br_bounds* b2, br_bounds* b1, br_matrix34* m) {
    br_vector3 a;
    br_vector3 c[3];
    int j;

    BrMatrix34ApplyP(&b2->min, &b1->min, m);
    BrVector3Copy(&b2->max, &b2->min);
    BrVector3Sub(&a, &b1->max, &b1->min);
    for (j = 0; j < 3; j++) {
        BrVector3Scale(&c[j], (br_vector3*)m->m[j], a.v[j]);
    }
    for (j = 0; j < 3; ++j) {
        b2->min.v[j] = (float)(c[2].v[j] < 0.f) * c[2].v[j]
            + (float)(c[1].v[j] < 0.f) * c[1].v[j]
            + (float)(c[0].v[j] < 0.f) * c[0].v[j]
            + b2->min.v[j];
        b2->max.v[j] = (float)(c[0].v[j] > 0.f) * c[0].v[j]
            + (float)(c[2].v[j] > 0.f) * c[2].v[j]
            + (float)(c[1].v[j] > 0.f) * c[1].v[j]
            + b2->max.v[j];
    }
}

// IDA: int __usercall FindFacesInBox@<EAX>(tBounds *bnds@<EAX>, tFace_ref *face_list@<EDX>, int max_face@<EBX>)
// FUNCTION: CARM95 0x004accae
int FindFacesInBox(tBounds* bnds, tFace_ref* face_list, int max_face) {
    br_vector3 a;
    br_vector3 b;
    br_vector3 c[3];
    int i;
    int j;
    int x;
    int z;
    tU8 cx_min;
    tU8 cx_max;
    tU8 cz_min;
    tU8 cz_max;
    tTrack_spec* track_spec;

    i = 0;
    track_spec = &gProgram_state.track_spec;
    BrVector3Add(&b, &bnds->original_bounds.min, &bnds->original_bounds.max);
    BrVector3Scale(&a, &b, .5f);
    BrMatrix34ApplyP(&bnds->box_centre, &a, bnds->mat);
    BrVector3Sub(&a, &bnds->original_bounds.max, &bnds->original_bounds.min);
    bnds->radius = BrVector3Length(&a) / 2.f;
    BrMatrix34ApplyP(&bnds->real_bounds.min, &bnds->original_bounds.min, bnds->mat);
    BrVector3Copy(&bnds->real_bounds.max, &bnds->real_bounds.min);
    for (j = 0; j < 3; j++) {
        c[j].v[0] = a.v[j] * bnds->mat->m[j][0];
        c[j].v[1] = a.v[j] * bnds->mat->m[j][1];
        c[j].v[2] = a.v[j] * bnds->mat->m[j][2];
    }
    for (j = 0; j < 3; j++) {
        bnds->real_bounds.min.v[j] += ((float)(c[2].v[j] < 0.f) * c[2].v[j]
                                          + (float)(c[1].v[j] < 0.f) * c[1].v[j])
            + (float)(c[0].v[j] < 0.f) * c[0].v[j];
        bnds->real_bounds.max.v[j] += ((float)(c[2].v[j] > 0.f) * c[2].v[j]
                                          + (float)(c[1].v[j] > 0.f) * c[1].v[j])
            + (float)(c[0].v[j] > 0.f) * c[0].v[j];
    }
    XZToColumnXZ(&cx_min, &cz_min, bnds->real_bounds.min.v[0], bnds->real_bounds.min.v[2], track_spec);
    XZToColumnXZ(&cx_max, &cz_max, bnds->real_bounds.max.v[0], bnds->real_bounds.max.v[2], track_spec);
    if (cx_min > 0) {
        cx_min--;
    }
    if (cz_min > 0) {
        cz_min--;
    }
    if (cx_max + 1 < track_spec->ncolumns_x) {
        cx_max++;
    }
    if (cz_max + 1 < track_spec->ncolumns_z) {
        cz_max++;
    }
    for (x = cx_min; x <= cx_max; x++) {
        for (z = cz_min; z <= cz_max; z++) {
            if (track_spec->columns[z][x] != NULL) {
                if (track_spec->blends[z][x] != NULL) {
                    track_spec->blends[z][x]->render_style = BR_RSTYLE_FACES;
                }
                i = max_face - ActorBoxPick(bnds, track_spec->columns[z][x], model_unk1, material_unk1, &face_list[i], max_face - i, NULL);
                if (track_spec->blends[z][x] != NULL) {
                    track_spec->blends[z][x]->render_style = BR_RSTYLE_NONE;
                }
            }
            if (track_spec->lollipops[z][x] != NULL) {
                i = max_face - ActorBoxPick(bnds, track_spec->lollipops[z][x], model_unk1, material_unk1, &face_list[i], max_face - i, NULL);
            }
        }
    }
    return i;
}

// IDA: int __usercall FindFacesInBox2@<EAX>(tBounds *bnds@<EAX>, tFace_ref *face_list@<EDX>, int max_face@<EBX>)
// FUNCTION: CARM95 0x004ad176
int FindFacesInBox2(tBounds* bnds, tFace_ref* face_list, int max_face) {
    br_vector3 a;
    br_vector3 b;
    br_vector3 c[3];
    int i;
    int j;

    BrVector3Add(&b, &bnds->original_bounds.min, &bnds->original_bounds.max);
    BrVector3Scale(&a, &b, 0.5f);
    BrMatrix34ApplyP(&bnds->box_centre, &a, bnds->mat);
    BrVector3Sub(&a, &bnds->original_bounds.max, &bnds->original_bounds.min);
    bnds->radius = BrVector3Length(&a) / 2.f;
    BrMatrix34ApplyP(&bnds->real_bounds.min, &bnds->original_bounds.min, bnds->mat);
    BrVector3Copy(&bnds->real_bounds.max, &bnds->real_bounds.min);
    for (j = 0; j < 3; j++) {
        BrVector3Scale(&c[j], (br_vector3*)bnds->mat->m[j], a.v[j]);
    }
    for (j = 0; j < 3; j++) {
        bnds->real_bounds.min.v[j] += ((float)(c[2].v[j] < 0.f) * c[2].v[j]
                                          + (float)(c[0].v[j] < 0.f) * c[0].v[j])
            + (float)(c[1].v[j] < 0.f) * c[1].v[j];
        bnds->real_bounds.max.v[j] += ((float)(c[2].v[j] > 0.f) * c[2].v[j]
                                          + (float)(c[0].v[j] > 0.f) * c[0].v[j])
            + (float)(c[1].v[j] > 0.f) * c[1].v[j];
    }
    i = ActorBoxPick(bnds, gTrack_actor, model_unk1, material_unk1, face_list, max_face, NULL);
    return max_face - i;
}

// IDA: int __usercall ActorBoxPick@<EAX>(tBounds *bnds@<EAX>, br_actor *ap@<EDX>, br_model *model@<EBX>, br_material *material@<ECX>, tFace_ref *face_list, int max_face, br_matrix34 *pMat)
// FUNCTION: CARM95 0x004ad45b
int ActorBoxPick(tBounds* bnds, br_actor* ap, br_model* model, br_material* material, tFace_ref* face_list, int max_face, br_matrix34* pMat) {
    br_model* this_model;
    br_material* this_material;
    int i;
    int n;
    int test_children;
    br_actor* a;
    br_actor* next_a;
    br_matrix34 mat;
    br_matrix34 mat2;
    br_matrix34 invmat;
    br_matrix34 box_to_actor;
    tBounds new_bounds;
    br_bounds br_bnds;

    i = 0;
    test_children = 1;
    if (ap->model != NULL) {
        this_model = ap->model;
    } else {
        this_model = model;
    }
    if (ap->material != NULL) {
        this_material = ap->material;
    } else {
        this_material = material;
    }
    if (ap->render_style == BR_RSTYLE_NONE) {
        return max_face;
    }
    if (ap->identifier != NULL && ap->identifier[0] == '&') {
        if (ap->children == NULL) {
            if (ap->type != BR_ACTOR_MODEL || !BoundsTransformTest(&this_model->bounds, &bnds->real_bounds, &ap->t.t.mat)) {
                return max_face;
            }
        }
        if (pMat == NULL) {
            pMat = &ap->t.t.mat;
        } else {
            BrMatrix34Mul(&mat2, &ap->t.t.mat, pMat);
            pMat = &mat2;
        }
        BrMatrix34LPInverse(&invmat, &ap->t.t.mat);
        BrMatrix34Mul(&box_to_actor, bnds->mat, &invmat);
        new_bounds.mat = &box_to_actor;
        BrVector3Copy(&new_bounds.original_bounds.min, &bnds->original_bounds.min);
        BrVector3Copy(&new_bounds.original_bounds.max, &bnds->original_bounds.max);
        BrMatrix34ApplyP(&new_bounds.box_centre, &bnds->box_centre, &invmat);
        new_bounds.radius = bnds->radius;
        GetNewBoundingBox(&new_bounds.real_bounds, &new_bounds.original_bounds, new_bounds.mat);
        if (ap->identifier[1] >= '0' && ap->identifier[1] <= '9') {
            if (BoundsOverlapTest__finteray(&new_bounds.real_bounds, &this_model->bounds)) {
                BrMatrix34LPInverse(&invmat, bnds->mat);
                BrMatrix34Mul(&mat, &ap->t.t.mat, &invmat);
                GetNewBoundingBox(&br_bnds, &ap->model->bounds, &mat);
                if (BoundsOverlapTest__finteray(&br_bnds, &bnds->original_bounds)) {
                    if (PullActorFromWorld(ap)) {
                        return max_face;
                    }
                } else {
                    return max_face;
                }
            } else {
                return max_face;
            }
        }
        bnds = &new_bounds;
    }
    switch (ap->type) {
    case BR_ACTOR_MODEL:
        if (BoundsOverlapTest__finteray(&bnds->real_bounds, &this_model->bounds)) {
            n = ModelPickBox(ap, bnds, this_model, this_material, &face_list[i], max_face, pMat);
            if (pMat) {
                if (max_face - n != 0) {
                    StopGroovidelic(ap);
                }
            }
            i += max_face - n;
            max_face = n;
        }
        break;
    case BR_ACTOR_BOUNDS:
    case BR_ACTOR_BOUNDS_CORRECT:
        test_children = BoundsOverlapTest__finteray(&bnds->real_bounds, (br_bounds*)ap->type_data);
        break;
    default:
        break;
    }
    if (test_children) {
        a = ap->children;
        while (a != NULL) {
            next_a = a->next;
            n = ActorBoxPick(bnds, a, this_model, this_material, &face_list[i], max_face, pMat);
            i += max_face - n;
            max_face = n;
            a = next_a;
        }
    }
    return max_face;
}

/* ModelPickBox's test of one face (the original loop's body): adds it to the list if it is in the box */
static __attribute__((always_inline)) inline void ModelPickBoxFace(tBounds* bnds, struct v11group* grp_ptr, int f, br_material* model_material, tFace_ref** pFace_list, int* pMax_face, br_matrix34* pMat) {

    int i;
    int n;
    // DR_FACE* fp;
    int v1;
    int v2;
    int v3;
    br_vector3 polygon[12];
    br_vector3 a;
    br_vector3 tv;
    br_scalar t;

    // fp = &prepared->groups[group].faces[f];
    v1 = grp_ptr->vertex_numbers[f].v[0]; // fp->vertices[0];
    // BrVector3Sub(&a, &prepared->groups[group].vertices[v1].p, &bnds->box_centre);
    BrVector3Sub(&a, &grp_ptr->position[v1], &bnds->box_centre);
    // t = BrVector3Dot((br_vector3*)&fp->eqn, &a);
    t = BrVector3Dot((br_vector3*)&grp_ptr->eqn[f], &a);
    if (fabs(t) > bnds->radius) {
        return;
    }
    // v2 = fp->vertices[1];
    // v3 = fp->vertices[2];
    v2 = grp_ptr->vertex_numbers[f].v[1];
    v3 = grp_ptr->vertex_numbers[f].v[2];

    t = bnds->real_bounds.min.v[0];
    if (t > grp_ptr->position[v1].v[0]
        && t > grp_ptr->position[v2].v[0]
        && t > grp_ptr->position[v3].v[0]) {
        return;
    }
    t = bnds->real_bounds.max.v[0];
    if (t < grp_ptr->position[v1].v[0]
        && t < grp_ptr->position[v2].v[0]
        && t < grp_ptr->position[v3].v[0]) {
        return;
    }
    t = bnds->real_bounds.min.v[1];
    if (t > grp_ptr->position[v1].v[1]
        && t > grp_ptr->position[v2].v[1]
        && t > grp_ptr->position[v3].v[1]) {
        return;
    }
    t = bnds->real_bounds.max.v[1];
    if (t < grp_ptr->position[v1].v[1]
        && t < grp_ptr->position[v2].v[1]
        && t < grp_ptr->position[v3].v[1]) {
        return;
    }
    t = bnds->real_bounds.min.v[2];
    if (t > grp_ptr->position[v1].v[2]
        && t > grp_ptr->position[v2].v[2]
        && t > grp_ptr->position[v3].v[2]) {
        return;
    }
    t = bnds->real_bounds.max.v[2];
    if (t < grp_ptr->position[v1].v[2]
        && t < grp_ptr->position[v2].v[2]
        && t < grp_ptr->position[v3].v[2]) {
        return;
    }
    BrVector3Sub(&polygon[1], &grp_ptr->position[v1], (br_vector3*)bnds->mat->m[3]);
    BrVector3Sub(&polygon[2], &grp_ptr->position[v2], (br_vector3*)bnds->mat->m[3]);
    BrVector3Sub(&polygon[3], &grp_ptr->position[v3], (br_vector3*)bnds->mat->m[3]);
    BrMatrix34TApplyV(&polygon[0], &polygon[1], bnds->mat);
    BrMatrix34TApplyV(&polygon[1], &polygon[2], bnds->mat);
    BrMatrix34TApplyV(&polygon[2], &polygon[3], bnds->mat);
    n = 3;
    for (i = 0; i < 3; i++) {
        ClipToPlaneGE(&polygon[0], &n, i, bnds->original_bounds.min.v[i]);
        if (n < 3) {
            break;
        }
        ClipToPlaneLE(&polygon[0], &n, i, bnds->original_bounds.max.v[i]);
        if (n < 3) {
            break;
        }
    }
    if (n >= 3) {
        if (pMat != NULL) {
            BrMatrix34ApplyP(&(*pFace_list)->v[0], &grp_ptr->position[v1], pMat);
            BrMatrix34ApplyP(&(*pFace_list)->v[1], &grp_ptr->position[v2], pMat);
            BrMatrix34ApplyP(&(*pFace_list)->v[2], &grp_ptr->position[v3], pMat);
            BrVector3Copy(&tv, (br_vector3*)&grp_ptr->eqn[f]);
            BrMatrix34ApplyV(&(*pFace_list)->normal, &tv, pMat);
        } else {
            BrVector3Copy(&(*pFace_list)->v[0], &grp_ptr->position[v1]);
            BrVector3Copy(&(*pFace_list)->v[1], &grp_ptr->position[v2]);
            BrVector3Copy(&(*pFace_list)->v[2], &grp_ptr->position[v3]);
            BrVector3Copy(&(*pFace_list)->normal, (br_vector3*)&grp_ptr->eqn[f]);
        }
        if (grp_ptr->user != NULL) {
            (*pFace_list)->material = grp_ptr->user;
        } else {
            (*pFace_list)->material = model_material;
        }
        (*pFace_list)->flags = 0;
        if ((*pFace_list)->material != NULL && ((*pFace_list)->material->flags & (BR_MATF_TWO_SIDED | BR_MATF_ALWAYS_VISIBLE)) == 0) {
            (*pFace_list)->flags |= (v1 < v2) | (v2 < v3) << 1 | (v3 < v1) << 2;
        }
        if (pMat != NULL) {
            (*pFace_list)->d = BrVector3LengthSquared(&(*pFace_list)->v[0]);
        } else {
            (*pFace_list)->d = grp_ptr->eqn[f].v[3];
        }
        (*pFace_list)->map[0] = &grp_ptr->map[v1];
        (*pFace_list)->map[1] = &grp_ptr->map[v2];
        (*pFace_list)->map[2] = &grp_ptr->map[v3];
        if ((*pFace_list)->material != NULL
            && (*pFace_list)->material->identifier != NULL
            && (*pFace_list)->material->identifier[0] == '!') {
            gPling_face = *pFace_list;
        }
        (*pFace_list)++;
        (*pMax_face)--;
    }
}

static int FullModelPickBox(tBounds* bnds, struct v11model* prepared, br_material* model_material, tFace_ref* face_list, int max_face, br_matrix34* pMat) {
    int f;
    int group;

    for (group = 0; prepared->ngroups > group; group++) {
        for (f = 0; f < prepared->groups[group].nfaces; f++) {
            ModelPickBoxFace(bnds, &prepared->groups[group], f, model_material, &face_list, &max_face, pMat);
            if (max_face == 0) {
                break;
            }
        }
        if (max_face == 0) {
            break;
        }
    }
    return max_face;
}

#ifdef _XBOX
/* The faces near the box (GridGather) tested as the full loop would, what is left of max_face in *pLeft; 0: not
   done (test them all). The face test drops any face whose bounds miss the box's (real_bounds). */
static int GridModelPickBox(tFace_grid* grid, tBounds* bnds, struct v11model* prepared, br_material* model_material, tFace_ref* face_list, int max_face, br_matrix34* pMat, int* pLeft) {
    int k, group;
    int n = GridGather(grid, &bnds->real_bounds.min, &bnds->real_bounds.max);

    if (n < 0) {
        return 0;
    }
    group = 0;
    for (k = 0; k < n; k++) {
        while (gGrid_cand[k] >= grid->base[group + 1]) {
            group++;
        }
        ModelPickBoxFace(bnds, &prepared->groups[group], gGrid_cand[k] - grid->base[group], model_material, &face_list, &max_face, pMat);
        if (max_face == 0) {
            break;
        }
    }
    *pLeft = max_face;
    return 1;
}

#endif

// IDA: int __usercall ModelPickBox@<EAX>(br_actor *actor@<EAX>, tBounds *bnds@<EDX>, br_model *model@<EBX>, br_material *model_material@<ECX>, tFace_ref *face_list, int max_face, br_matrix34 *pMat)
// FUNCTION: CARM95 0x004ad8ce
int ModelPickBox(br_actor* actor, tBounds* bnds, br_model* model, br_material* model_material, tFace_ref* face_list, int max_face, br_matrix34* pMat) {
    struct v11model* prepared;

    prepared = model->prepared;
    if (max_face <= 0) {
        return 0;
    }
#ifdef _XBOX
    {
        tFace_grid* grid = FaceGrid(model, prepared, 0);
        if (grid != NULL) {
            int left;
            if (GridModelPickBox(grid, bnds, prepared, model_material, face_list, max_face, pMat, &left)) {
                return left;
            }
        }
    }
#endif
    return FullModelPickBox(bnds, prepared, model_material, face_list, max_face, pMat);
}

// IDA: void __usercall ClipToPlaneGE(br_vector3 *p@<EAX>, int *nv@<EDX>, int i@<EBX>, br_scalar limit)
// FUNCTION: CARM95 0x004ae5b5
void ClipToPlaneGE(br_vector3* p, int* nv, int i, br_scalar limit) {
    int last_vertex;
    int j;
    int vertex;
    int k;
    br_vector3 p2[12];

    last_vertex = *nv - 1;
    j = 0;
    for (vertex = 0; *nv > vertex; ++vertex) {
        if ((p[last_vertex].v[i] > limit) != (p[vertex].v[i] > limit)) {
            for (k = 0; k < 3; ++k) {
                if (k == i) {
                    continue;
                }
                p2[j].v[k] = (p[vertex].v[k] - p[last_vertex].v[k])
                        * (limit - p[last_vertex].v[i])
                        / (p[vertex].v[i] - p[last_vertex].v[i])
                    + p[last_vertex].v[k];
            }
            p2[j++].v[i] = limit;
        }
        if (p[vertex].v[i] >= limit) {
            BrVector3Copy(&p2[j], &p[vertex]);
            j++;
        }
        last_vertex = vertex;
    }
    *nv = j;
    for (k = 0; k < j; k++) {
        BrVector3Copy(&p[k], &p2[k]);
    }
}

// IDA: void __usercall ClipToPlaneLE(br_vector3 *p@<EAX>, int *nv@<EDX>, int i@<EBX>, br_scalar limit)
// FUNCTION: CARM95 0x004ae89f
void ClipToPlaneLE(br_vector3* p, int* nv, int i, br_scalar limit) {
    int last_vertex;
    int j;
    int vertex;
    int k;
    br_vector3 p2[12];

    last_vertex = *nv - 1;
    j = 0;
    for (vertex = 0; *nv > vertex; ++vertex) {
        if ((p[vertex].v[i] > limit) != (p[last_vertex].v[i] > limit)) {
            for (k = 0; k < 3; ++k) {
                if (k == i) {
                    continue;
                }
                p2[j].v[k] = (p[vertex].v[k] - p[last_vertex].v[k])
                        * (limit - p[last_vertex].v[i])
                        / (p[vertex].v[i] - p[last_vertex].v[i])
                    + p[last_vertex].v[k];
            }
            p2[j++].v[i] = limit;
        }
        if (p[vertex].v[i] <= limit) {
            BrVector3Copy(&p2[j], &p[vertex]);
            j++;
        }
        last_vertex = vertex;
    }
    *nv = j;
    for (k = 0; k < j; k++) {
        BrVector3Copy(&p[k], &p2[k]);
    }
}

// IDA: int __usercall BoundsOverlapTest@<EAX>(br_bounds *b1@<EAX>, br_bounds *b2@<EDX>)
// Suffix added to avoid duplicate symbol
// FUNCTION: CARM95 0x004aeb89
int BoundsOverlapTest__finteray(br_bounds* b1, br_bounds* b2) {
    if (b1[0].min.v[0] > b2->max.v[0]
        || b1->max.v[0] < b2->min.v[0]
        || b1[0].min.v[1] > b2->max.v[1]
        || b2[0].min.v[1] > b1->max.v[1]
        || b1[0].min.v[2] > b2->max.v[2]
        || b1->max.v[2] < b2->min.v[2]) {
        return 0;
    } else {
        return 1;
    }
}

// IDA: int __usercall BoundsTransformTest@<EAX>(br_bounds *b1@<EAX>, br_bounds *b2@<EDX>, br_matrix34 *M@<EBX>)
// FUNCTION: CARM95 0x004aec32
int BoundsTransformTest(br_bounds* b1, br_bounds* b2, br_matrix34* M) {
    br_scalar val;
    br_vector3 o;

    BrVector3Sub(&o, &b1->max, &b1->min);
    val = M->m[0][0] * b1->min.v[0] + M->m[1][0] * b1->min.v[1] + M->m[2][0] * b1->min.v[2] + M->m[3][0];

    if ((M->m[0][0] <= 0.0f ? 0.0f : M->m[0][0] * o.v[0])
            + (M->m[1][0] <= 0.0f ? 0.0f : M->m[1][0] * o.v[1])
            + (M->m[2][0] <= 0.0f ? 0.0f : M->m[2][0] * o.v[2])
            + val
        < b2->min.v[0]) {
        return 0;
    }
    if ((M->m[0][0] < 0.0f ? M->m[0][0] * o.v[0] : 0.0f)
            + (M->m[1][0] < 0.0f ? M->m[1][0] * o.v[1] : 0.0f)
            + (M->m[2][0] < 0.0f ? M->m[2][0] * o.v[2] : 0.0f)
            + val
        > b2->max.v[0]) {
        return 0;
    }

    val = M->m[0][2] * b1->min.v[0] + M->m[1][2] * b1->min.v[1] + M->m[2][2] * b1->min.v[2] + M->m[3][2];
    if ((M->m[0][2] <= 0.0f ? 0.0f : M->m[0][2] * o.v[0])
            + (M->m[1][2] <= 0.0f ? 0.0f : M->m[1][2] * o.v[1])
            + (M->m[2][2] <= 0.0f ? 0.0f : M->m[2][2] * o.v[2])
            + val
        < b2->min.v[2]) {
        return 0;
    }
    if ((M->m[0][2] < 0.0f ? M->m[0][2] * o.v[0] : 0.0f)
            + (M->m[1][2] < 0.0f ? M->m[1][2] * o.v[1] : 0.0f)
            + (M->m[2][2] < 0.0f ? M->m[2][2] * o.v[2] : 0.0f)
            + val
        > b2->max.v[2]) {
        return 0;
    }

    val = M->m[0][1] * b1->min.v[0] + M->m[1][1] * b1->min.v[1] + M->m[2][1] * b1->min.v[2] + M->m[3][1];
    if ((M->m[0][1] <= 0.0f ? 0.0f : M->m[0][1] * o.v[0])
            + (M->m[1][1] <= 0.0f ? 0.0f : M->m[1][1] * o.v[1])
            + (M->m[2][1] <= 0.0f ? 0.0f : M->m[2][1] * o.v[2])
            + val
        < b2->min.v[1]) {
        return 0;
    }
    if ((M->m[0][1] < 0.0f ? M->m[0][1] * o.v[0] : 0.0f)
            + (M->m[1][1] < 0.0f ? M->m[1][1] * o.v[1] : 0.0f)
            + (M->m[2][1] < 0.0f ? M->m[2][1] * o.v[2] : 0.0f)
            + val
        > b2->max.v[1]) {
        return 0;
    }

    return 1;
}

// IDA: int __usercall LineBoxColl@<EAX>(br_vector3 *o@<EAX>, br_vector3 *p@<EDX>, br_bounds *pB@<EBX>, br_vector3 *pHit_point@<ECX>)
// FUNCTION: CARM95 0x004af126
int LineBoxColl(br_vector3* o, br_vector3* p, br_bounds* pB, br_vector3* pHit_point) {
    br_vector3 dir;
    int inside;
    int quad[3];
    int i;
    int which_plane;
    br_scalar max_t[3];
    br_scalar cp[3];

    inside = 1;
    BrVector3Sub(&dir, p, o);
    for (i = 0; i < 3; ++i) {
        if (pB->min.v[i] > o->v[i]) {
            quad[i] = 1;
            cp[i] = pB->min.v[i];
            inside = 0;
        } else if (pB->max.v[i] < o->v[i]) {
            quad[i] = 0;
            cp[i] = pB->max.v[i];
            inside = 0;
        } else {
            quad[i] = 2;
        }
    }
    if (inside) {
        BrVector3Copy(pHit_point, o);
        return 8;
    }

    for (i = 0; i < 3; ++i) {
        if (quad[i] != 2 && dir.v[i] != 0.0f) {
            max_t[i] = (cp[i] - o->v[i]) / dir.v[i];
        } else {
            max_t[i] = -1.0f;
        }
    }
    which_plane = 0;
    for (i = 1; i < 3; ++i) {
        if (max_t[i] > max_t[which_plane]) {
            which_plane = i;
        }
    }
    if (max_t[which_plane] < 0.0f || max_t[which_plane] > 1.0f) {
        return 0;
    }
    for (i = 0; i < 3; ++i) {
        if (which_plane != i) {
            pHit_point->v[i] = dir.v[i] * max_t[which_plane] + o->v[i];
            if (pHit_point->v[i] < pB->min.v[i] || pB->max.v[i] < pHit_point->v[i]) {
                return 0;
            }
        } else {
            pHit_point->v[i] = cp[i];
        }
    }
    return which_plane + 4 * quad[which_plane] + 1;
}

// IDA: int __usercall SphereBoxIntersection@<EAX>(br_bounds *pB@<EAX>, br_vector3 *pC@<EDX>, br_scalar pR_squared, br_vector3 *pHit_point)
// FUNCTION: CARM95 0x004af3f0
int SphereBoxIntersection(br_bounds* pB, br_vector3* pC, br_scalar pR_squared, br_vector3* pHit_point) {
    int i;
    br_scalar d;
    br_vector3 hit_point;

    d = 0.f;
    for (i = 0; i < 3; i++) {
        if (pC->v[i] > pB->min.v[i]) {
            hit_point.v[i] = pB->max.v[i] < pC->v[i] ? pB->max.v[i] : pC->v[i];
        } else {
            hit_point.v[i] = pB->min.v[i];
        }
        d += (pC->v[i] - hit_point.v[i]) * (pC->v[i] - hit_point.v[i]);
    }
    BrVector3Copy(pHit_point, &hit_point);
    return (pR_squared + 0.f) >= d;
}

// IDA: int __usercall LineBoxCollWithSphere@<EAX>(br_vector3 *o@<EAX>, br_vector3 *p@<EDX>, br_bounds *pB@<EBX>, br_vector3 *pHit_point@<ECX>)
// FUNCTION: CARM95 0x004af4d2
int LineBoxCollWithSphere(br_vector3* o, br_vector3* p, br_bounds* pB, br_vector3* pHit_point) {
    int i;
    int plane;

    plane = LineBoxColl(o, p, pB, pHit_point);

    if (plane != 0) {
        return plane;
    }
    if (SphereBoxIntersection(pB, p, 2.5e-5f, pHit_point)) {
        for (i = 0; i < 3; i++) {
            if (pB->max.v[i] == pHit_point->v[i] && p->v[i] <= o->v[i]) {
                return i + 1;
            }
            if (pHit_point->v[i] == pB->min.v[i] && p->v[i] >= o->v[i]) {
                return i + 5;
            }
        }
        return 0;
    } else {
        return 0;
    }
}

// IDA: int __usercall CompVert@<EAX>(int v1@<EAX>, int v2@<EDX>)
// FUNCTION: CARM95 0x004af90e
int CompVert(int v1, int v2) {
    br_vertex* vl;
    br_vector3 tv;
    br_vector2 tv2;

    vl = gSelected_model->vertices;
    if (v1 == v2) {
        return 1;
    }
    BrVector3Sub(&tv, &vl[v1].p, &vl[v2].p);
    if (BrVector3LengthSquared(&tv) > 1e-5f) {
        return 0;
    }
    BrVector2Sub(&tv2, &vl[v1].map, &vl[v2].map);
    if (BrVector2LengthSquared(&tv2) > 1e-5f) {
        return 0;
    }
    return 1;
}

// IDA: void __usercall SetFacesGroup(int pFace@<EAX>)
// FUNCTION: CARM95 0x004af7d4
void SetFacesGroup(int pFace) {
    int f;
    int v;
    int i;

    gSelected_model->faces[pFace].material = gSub_material;
    for (f = 0; f < gSelected_model->nfaces; f++) {
        if (gSelected_model->faces[f].material != gReal_material) {
            continue;
        }
        for (i = 0; i < 3; i++) {
            v = gSelected_model->faces[pFace].vertices[i];
            if (CompVert(gSelected_model->faces[f].vertices[0], v)
                || CompVert(gSelected_model->faces[f].vertices[1], v)
                || CompVert(gSelected_model->faces[f].vertices[2], v)) {
                SetFacesGroup(f);
                break;
            }
        }
    }
}

// IDA: void __usercall SelectFace(br_vector3 *pDir@<EAX>)
// FUNCTION: CARM95 0x004af5e8
void SelectFace(br_vector3* pDir) {
    tCar_spec* c;
    br_vector3 dir;
    br_vector3 normal;
    br_scalar t;
    br_model* old_model;
    int i;

    c = &gProgram_state.current_car;
    old_model = gSelected_model;

    if (gSub_material == NULL) {
        gSub_material = BrMaterialAllocate("");
        if (gSub_material == NULL) {
            return;
        }
        gSub_material->index_shade = gAcid_shade_table;
        BrMaterialAdd(gSub_material);
    }

    if (gSelected_model != NULL && gSelected_model->nfaces == gNfaces) {
        for (i = 0; i < gSelected_model->nfaces; i++) {
            if (gSelected_model->faces[i * 1].material == gSub_material) {
                gSelected_model->faces[i * 1].material = gReal_material;
            }
        }
        BrModelUpdate(gSelected_model, BR_MODU_ALL);
    }

    gSelected_model = NULL;

    BrVector3Copy(&dir, pDir);

    FindFace(&c->pos, &dir, &normal, &t, &gReal_material);
    if (t > 1.f) {
        return;
    }

    if (gNearest_model == old_model) {
        return;
    }

    gSelected_model = gNearest_model;
    gNfaces = gSelected_model->nfaces;
    gSub_material->colour_map = gReal_material->colour_map;
    gSub_material->flags = gReal_material->flags | BR_MODF_GENERATE_TAGS | BR_MODF_DONT_WELD;
    BrMaterialUpdate(gSub_material, BR_MATU_ALL);
    SetFacesGroup(gNearest_face);
    BrModelUpdate(gSelected_model, BR_MODU_ALL);
}

// IDA: void __usercall GetTilingLimits(br_vector2 *min@<EAX>, br_vector2 *max@<EDX>)
// FUNCTION: CARM95 0x004afa2a
void GetTilingLimits(br_vector2* min, br_vector2* max) {
    int f;
    int i;
    int j;
    br_vertex* verts;
    br_face* faces;

    verts = gSelected_model->vertices;
    faces = gSelected_model->faces;
    BrVector2Set(min, 32000.f, 32000.f);
    BrVector2Set(max, -32000.f, -32000.f);
    for (f = 0; f < gSelected_model->nfaces; f++) {
        if (faces[f].material != gSub_material) {
            continue;
        }
        for (i = 0; i < 3; i++) {
            for (j = 0; j < 2; j++) {
                if (verts[faces[f].vertices[DR_FF(i)]].map.v[j] < min->v[j]) {
                    min->v[j] = verts[faces[f].vertices[DR_FF(i)]].map.v[j];
                }
                if (verts[faces[f].vertices[DR_FF(i)]].map.v[j] > max->v[j]) {
                    max->v[j] = verts[faces[f].vertices[DR_FF(i)]].map.v[j];
                }
            }
        }
    }
}

// IDA: void __usercall Scale(int pD@<EAX>, int factor@<EDX>)
// FUNCTION: CARM95 0x004afbf3
void Scale(int pD, int factor) {
    br_vector2 min;
    br_vector2 max;
    int f;
    int v;
    br_scalar d;
    br_vertex* verts;
    br_face* faces;

    if (gSelected_model == NULL || gSelected_model->nfaces != gNfaces) {
        return;
    }
    verts = gSelected_model->vertices;
    faces = gSelected_model->faces;
    GetTilingLimits(&min, &max);
    d = max.v[pD] - min.v[pD];
    if (d <= 0.f || factor + d <= 0.f) {
        return;
    }
    for (v = 0; v < gSelected_model->nvertices; v++) {
        for (f = 0; f < gSelected_model->nfaces; f++) {
            if (faces[f].material == gSub_material
                && (faces[f].vertices[0] == v || faces[f].vertices[1] == v || faces[f].vertices[2] == v)) {
                verts[v].map.v[pD] *= (factor + d) / d;
                break;
            }
        }
    }
    BrModelUpdate(gSelected_model, BR_MODU_ALL);
}

// IDA: void __cdecl ScaleUpX()
// FUNCTION: CARM95 0x004afbdc
void ScaleUpX(void) {

    Scale(0, 1);
}

// IDA: void __cdecl ScaleDnX()
// FUNCTION: CARM95 0x004afd9a
void ScaleDnX(void) {

    Scale(0, -1);
}

// IDA: void __cdecl ScaleUpY()
// FUNCTION: CARM95 0x004afdb1
void ScaleUpY(void) {

    Scale(1, 1);
}

// IDA: void __cdecl ScaleDnY()
// FUNCTION: CARM95 0x004afdc8
void ScaleDnY(void) {

    Scale(1, -1);
}

// IDA: void __cdecl SelectFaceForward()
// FUNCTION: CARM95 0x004afddf
void SelectFaceForward(void) {
    br_vector3 dir;

    BrVector3Scale(&dir, (br_vector3*)&gProgram_state.current_car.car_master_actor->t.t.mat.m[2], -2.f);
    SelectFace(&dir);
}

// IDA: void __cdecl SelectFaceDown()
// FUNCTION: CARM95 0x004afe2c
void SelectFaceDown(void) {
    br_vector3 dir;

    BrVector3Scale(&dir, (br_vector3*)&gProgram_state.current_car.car_master_actor->t.t.look_up.up, -2.f);
    SelectFace(&dir);
}
