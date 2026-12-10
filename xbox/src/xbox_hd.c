/* xbox_hd.c -- the SE / Meld pack's HD mode (its DATA/12X72X8 folder) on a 720p display.
 *
 * The pack lays the race out for 1280x720: the view from outside the car fills it, with its HUD at the edges
 * (12X72X8/HEADUP.TXT, the cars' outside instruments, GRAFDATA.TXT's Action Replay and APO places). What it keeps at
 * 640x480 stays a 640x480 picture: the menus, the cockpit (with its own HUD places) and the map. That picture is shown
 * as big as fits in the middle, with the pack's art on the sides, named at the end of GENERAL.TXT: FHDMENU.PIX (a
 * street, in the menus' palette) by the menus, BIGROK.PIX tiled (in the race's) by the cockpit and the map; black by
 * anything else (the logos, the cutscenes, loading).
 *
 * The device's buffers are made 1280x720 at the start and the 640x480 picture is their top left part
 * (XboxD3D_SetPicture), so the sub-pixelmaps and addresses the game keeps stay good across the change.
 *
 * On with the GPU renderer, the Widescreen option, a 720p display and the pack's folder; the option is read at
 * start, so a change takes a restart. */
#include "xbox_dethrace.h"

#include "brender.h"
#include "constants.h"
#include "dr_types.h"
#include "globvars.h"
#include "globvrbm.h"
#include "grafdata.h"
#include "graphics.h"
#include "harness/config.h"
#include "pd/sys.h"
#include "utility.h"

#include <xtl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void XboxD3D_SetPicture(br_pixelmap* back, int w, int h);

#define HD_W 1280
#define HD_H 720
#define LO_W 640
#define LO_H 480

int gXbx_hd;
static int sFull = -1; /* the picture is HD_W x HD_H now, else LO_W x LO_H; -1 until the screen is made */
static int sInRace;    /* between the start and the end of the race loop */
static int sInMenus;   /* from a menu screen's start to a cutscene or a race */

enum { ART_STREET, ART_TILE, ART_COUNT };
static char sArtName[ART_COUNT][32] = { "FHDMENU.PIX", "BIGROK.PIX" };
static const char* const kArtPalette[ART_COUNT] = { "DRACEFLC.PAL", "DRRENDER.PAL" };
static IDirect3DTexture8* sArtTex[ART_COUNT];
static int sArtW[ART_COUNT], sArtH[ART_COUNT];

static int file_exists(const char* path) {
    FILE* f = fopen(path, "rb");
    if (f == NULL) {
        return 0;
    }
    fclose(f);
    return 1;
}

/* the pack's layout: the second of the two in its GRAFDATA.TXT, one number a line in tGraf_data's order */
static int load_graf_data(const char* path) {
    int values[2 * sizeof(tGraf_data) / sizeof(int)];
    int count = 0;
    char line[128];
    FILE* f;

    if (sizeof(tGraf_data) != 286 * sizeof(int)) {
        return 0;
    }
    f = fopen(path, "rt");
    if (f == NULL) {
        return 0;
    }
    while (count < (int)(sizeof(values) / sizeof(values[0])) && fgets(line, sizeof(line), f) != NULL) {
        char* end;
        long v = strtol(line, &end, 10);
        if (end != line) {
            values[count++] = (int)v;
        }
    }
    fclose(f);
    if (count != (int)(sizeof(values) / sizeof(values[0])) || values[286] != HD_W || values[287] != HD_H) {
        return 0;
    }
    memcpy(&gGraf_data[1], &values[286], sizeof(tGraf_data));
    return 1;
}

/* the art's names: the last two lines of GENERAL.TXT with anything on them (tile, then menu background) */
static void read_art_names(void) {
    char lines[2][128] = { "", "" };
    char line[256];
    tPath_name path;
    int n = 0, i;
    FILE* f;

    PathCat(path, gApplication_path, "GENERAL.TXT");
    f = fopen(path, "rt");
    if (f == NULL) {
        return;
    }
    while (fgets(line, sizeof(line), f) != NULL) {
        char word[32];
        if (sscanf(line, "%31s", word) == 1 && strncmp(word, "//", 2) != 0) {
            strcpy(lines[0], lines[1]);
            strncpy(lines[1], word, sizeof(lines[1]) - 1);
            lines[1][sizeof(lines[1]) - 1] = '\0';
            n++;
        }
    }
    fclose(f);
    if (n < 2) {
        return;
    }
    for (i = 0; i < 2; i++) {
        size_t len = strlen(lines[i]);
        if (len < 5 || _stricmp(lines[i] + len - 4, ".PIX") != 0) {
            return;
        }
    }
    strcpy(sArtName[ART_TILE], lines[0]);
    strcpy(sArtName[ART_STREET], lines[1]);
}

/* At PDInitScreenVars: whether HD is on, and if so the hires mode made the pack's. */
void xbx_hd_init(void) {
    tPath_name dir, path;

    gXbx_hd = 0;
    if (!harness_game_config.opengl_3dfx_mode || gGraf_spec_index != 1 || !xbx_option(XBX_OPT_WIDESCREEN)
        || !xbx_video_hd_capable()) {
        return;
    }
    PathCat(dir, gApplication_path, "12X72X8");
    PathCat(path, dir, "HEADUP.TXT");
    if (!file_exists(path)) {
        return;
    }
    PathCat(path, dir, "GRAFDATA.TXT");
    if (!load_graf_data(path)) {
        xbx_log("dethrace-x: 12X72X8 found but its GRAFDATA.TXT isn't the pack's, no HD\n");
        return;
    }
    read_art_names();
    gGraf_specs[1].total_width = HD_W;
    gGraf_specs[1].total_height = HD_H;
    gGraf_specs[1].row_bytes = HD_W;
    gGraf_specs[1].data_dir_name = "12X72X8";
    gXbx_hd = 1;
    xbx_log("dethrace-x: HD mode (12X72X8, %s, %s)\n", sArtName[ART_STREET], sArtName[ART_TILE]);
}

static void set_picture(int full) {
    int w = full ? HD_W : LO_W, h = full ? HD_H : LO_H;

    sFull = full;
    gGraf_specs[1].total_width = w;
    gGraf_specs[1].total_height = h;
    gGraf_specs[1].phys_width = w;
    gGraf_specs[1].phys_height = h;
    gGraf_specs[1].row_bytes = w;
    XboxD3D_SetPicture(gReal_back_screen, w, h);
    /* the camera the pratcam and the HUD's dimmed boxes are drawn with (init.c Init2DStuff) is a pixel a unit */
    if (g2d_camera != NULL) {
        ((br_camera*)g2d_camera->type_data)->width = (br_scalar)w;
        ((br_camera*)g2d_camera->type_data)->height = (br_scalar)h;
    }
}

/* the art as a 565 texture, through its own palette (the 8-bit picture and the palette let go after) */
static void make_art(int which) {
    IDirect3DDevice8* dev = (IDirect3DDevice8*)xbx_video_device();
    tPath_name dir, path;
    br_pixelmap *pm, *pal;
    D3DLOCKED_RECT lr;
    unsigned short map[256];
    int x, y, i;

    PathCat(dir, gApplication_path, "PIXELMAP");
    PathCat(path, dir, sArtName[which]);
    pm = BrPixelmapLoad(path);
    PathCat(dir, gApplication_path, "REG");
    PathCat(path, dir, "PALETTES");
    PathCat(dir, path, kArtPalette[which]);
    pal = BrPixelmapLoad(dir);
    if (pm == NULL || pm->type != BR_PMT_INDEX_8 || pal == NULL || pal->width * pal->height < 256 || dev == NULL
        || FAILED(IDirect3DDevice8_CreateTexture(dev, pm->width, pm->height, 1, 0, D3DFMT_LIN_R5G6B5, 0,
            &sArtTex[which]))) {
        xbx_log("dethrace-x: no HD art %s (%s)\n", sArtName[which], kArtPalette[which]);
        sArtTex[which] = NULL;
    } else {
        for (i = 0; i < 256; i++) {
            br_colour c = ((const br_colour*)pal->pixels)[i];
            map[i] = (unsigned short)(((BR_RED(c) >> 3) << 11) | ((BR_GRN(c) >> 2) << 5) | (BR_BLU(c) >> 3));
        }
        IDirect3DTexture8_LockRect(sArtTex[which], 0, &lr, NULL, 0);
        for (y = 0; y < pm->height; y++) {
            const unsigned char* src = (const unsigned char*)pm->pixels + y * pm->row_bytes;
            unsigned short* d = (unsigned short*)((char*)lr.pBits + y * lr.Pitch);
            for (x = 0; x < pm->width; x++) {
                d[x] = map[src[x]];
            }
        }
        IDirect3DTexture8_UnlockRect(sArtTex[which], 0);
        sArtW[which] = pm->width;
        sArtH[which] = pm->height;
    }
    if (pm != NULL) {
        BrPixelmapFree(pm);
    }
    if (pal != NULL) {
        BrPixelmapFree(pal);
    }
}

/* At PDAllocateScreenAndBack, the HD_W x HD_H buffers made: the 640x480 picture to start with, and the art. */
void xbx_hd_screen_made(void) {
    int i;

    if (!gXbx_hd) {
        return;
    }
    set_picture(0);
    for (i = 0; i < ART_COUNT; i++) {
        make_art(i);
    }
}

/* the street goes while racing (450 KB at 640x360), as the race needs all it can have; the GPU done with it first */
static void drop_street(void) {
    if (sArtTex[ART_STREET] != NULL) {
        IDirect3DDevice8_BlockUntilIdle((IDirect3DDevice8*)xbx_video_device());
        IDirect3DTexture8_Release(sArtTex[ART_STREET]);
        sArtTex[ART_STREET] = NULL;
    }
}

/* a menu screen starting (DoInterfaceScreen): the street by it until a cutscene or a race */
void xbx_hd_menus(int on) {
    sInMenus = on;
    if (on && gXbx_hd && sArtTex[ART_STREET] == NULL) {
        make_art(ART_STREET);
    }
}

static int want_full(void) {
    return sInRace && !gInterface_within_race_mode && !gMap_mode
        && !(gProgram_state.cockpit_on && gProgram_state.cockpit_image_index >= 0);
}

/* the picture for what is being drawn; 1 if it changed */
static int set_mode(void) {
    int full;

    if (!gXbx_hd || sFull < 0) {
        return 0;
    }
    full = want_full();
    if (full == sFull) {
        return 0;
    }
    set_picture(full);
    return 1;
}

/* At the start of AdjustRenderScreenSize (the cockpit, the map, the view changing), before the views are sized. */
void xbx_hd_adjust(void) {
    set_mode();
}

/* After the menus in a race: back to the whole picture, the views sized for it. */
void xbx_hd_update(void) {
    if (set_mode() && sFull) {
        AdjustRenderScreenSize();
    }
    if (gXbx_hd && sInRace && !gInterface_within_race_mode) {
        drop_street();
    }
}

/* the race loop starting (1) or done (0) */
void xbx_hd_race(int on) {
    sInRace = on;
    sInMenus = 0;
    xbx_hd_update();
}

/* the map is shown on the 640x480 picture, with the cockpit's HUD places (the outside ones are for HD_W x HD_H) */
int xbx_hd_map_frame(void) {
    return gXbx_hd && gMap_mode;
}

/*
 * At the end of a car's HUD places (loading.c LoadCar). The pack's 12X72X8 car files move the outside view's
 * instruments, damage picture and dimmed boxes from their 640x480 places to the bottom of 1280x720: 240 down, and
 * those in the right half 640 across too. A file that was never moved (00BNT.TXT: its damage offset is still 0,0, all
 * the others' about 640,240) gets the same done here; the cockpit's places stay, the cockpit being 640x480.
 */
#define HUD_DOWN (HD_H - LO_H)
#define HUD_ACROSS (HD_W - LO_W)
static int hud_across(int x) {
    return x >= LO_W / 2 ? HUD_ACROSS : 0;
}

void xbx_hd_car_hud(tCar_spec* car) {
    int dx, i;

    if (!gXbx_hd || gGraf_spec_index != 1 || car->damage_x_offset >= LO_W / 2) {
        return;
    }
    dx = hud_across(car->speedo_x[0]);
    car->speedo_x[0] += dx;
    car->speedo_y[0] += HUD_DOWN;
    car->speedo_centre_x[0] += dx;
    car->speedo_centre_y[0] += HUD_DOWN;
    dx = hud_across(car->tacho_x[0]);
    car->tacho_x[0] += dx;
    car->tacho_y[0] += HUD_DOWN;
    car->tacho_centre_x[0] += dx;
    car->tacho_centre_y[0] += HUD_DOWN;
    car->gear_x[0] += hud_across(car->gear_x[0]);
    car->gear_y[0] += HUD_DOWN;
    /* the damage units are placed from the offset, the picture behind them beside it */
    dx = hud_across(car->damage_background_x);
    car->damage_x_offset += dx;
    car->damage_y_offset += HUD_DOWN;
    car->damage_background_x += dx;
    car->damage_background_y += HUD_DOWN;
    for (i = 0; i < car->dim_count[0]; i++) {
        dx = hud_across(car->dim_left[0][i]);
        car->dim_left[0][i] += dx;
        car->dim_right[0][i] += dx;
        car->dim_top[0][i] += HUD_DOWN;
        car->dim_bottom[0][i] += HUD_DOWN;
    }
}

/*
 * An image a pack file names that isn't there, by the name of the one it means (loading.c LoadPixelmap tries it when
 * the name isn't found), or NULL. The pack's 12X72X8 DDR_23.TXT names its damage picture DDRTRANS2.PIX; the image
 * is DDRTRNS2.PIX, as the 640x480 file has it.
 */
const char* xbx_hd_pixelmap_alias(const char* name) {
    static const char* const aliases[][2] = {
        { "DDRTRANS2.PIX", "DDRTRNS2.PIX" },
    };
    size_t i;

    for (i = 0; i < sizeof(aliases) / sizeof(aliases[0]); i++) {
        if (strcasecmp(name, aliases[i][0]) == 0) {
            return aliases[i][1];
        }
    }
    return NULL;
}

/* ---------------------------------------------------------------- the Action Replay's controls */

/* While a replay is on outside the car: a 640x480 picture its controls are drawn on, of the back screen's kind (565
 * here, as the 3dfx renderer's), and the rows of it they took (cleared for the next frame). Let go at the next Swap
 * with no replay, or none outside the car. */
static br_pixelmap* sReplayLo;
static unsigned char sReplayRows[LO_H];

static int pixel_bytes(const br_pixelmap* pm) {
    return pm->type == BR_PMT_RGB_565 ? 2 : pm->type == BR_PMT_INDEX_8 ? 1 : 0;
}

br_pixelmap* xbx_hd_replay_begin(void) {
    int y, bytes;

    if (!gXbx_hd || sFull != 1 || gBack_screen == NULL || (bytes = pixel_bytes(gBack_screen)) == 0) {
        return NULL;
    }
    if (sReplayLo != NULL && sReplayLo->type != gBack_screen->type) {
        BrPixelmapFree(sReplayLo);
        sReplayLo = NULL;
    }
    if (sReplayLo == NULL) {
        sReplayLo = BrPixelmapAllocate(gBack_screen->type, LO_W, LO_H, NULL, BR_PMAF_NORMAL);
        if (sReplayLo == NULL) {
            return NULL;
        }
        memset(sReplayLo->pixels, 0, (size_t)sReplayLo->row_bytes * LO_H);
        memset(sReplayRows, 0, sizeof(sReplayRows));
    }
    for (y = 0; y < LO_H; y++) {
        if (sReplayRows[y]) {
            memset((unsigned char*)sReplayLo->pixels + y * sReplayLo->row_bytes, 0, (size_t)LO_W * bytes);
            sReplayRows[y] = 0;
        }
    }
    return sReplayLo;
}

/* its pixels but 0 put on the back screen half as big again, the middle 960x720 (where the cockpit's picture is
 * shown), each display pixel from the 640x480 one under it */
void xbx_hd_replay_end(br_pixelmap* back) {
    static short src_x[LO_W * 3 / 2];
    static int made;
    const int out_w = LO_W * 3 / 2, out_x = (HD_W - out_w) / 2;
    int x, y, bytes;

    if (back == NULL || gBack_screen == NULL || gBack_screen->type != back->type || gBack_screen->width < HD_W
        || gBack_screen->height < HD_H || (bytes = pixel_bytes(back)) == 0) {
        return;
    }
    if (!made) {
        for (x = 0; x < out_w; x++) {
            src_x[x] = (short)(x * 2 / 3);
        }
        made = 1;
    }
    for (y = 0; y < LO_H; y++) {
        const unsigned int* w = (const unsigned int*)((const unsigned char*)back->pixels + y * back->row_bytes);
        int words = LO_W * bytes / 4;
        for (x = 0; x < words && w[x] == 0; x++) {
        }
        sReplayRows[y] = x < words;
    }
    for (y = 0; y < HD_H; y++) {
        int sy = y * 2 / 3;
        const unsigned char* row;
        unsigned char* d;

        if (!sReplayRows[sy]) {
            continue;
        }
        row = (const unsigned char*)back->pixels + sy * back->row_bytes;
        d = (unsigned char*)gBack_screen->pixels + y * gBack_screen->row_bytes + out_x * bytes;
        if (bytes == 2) {
            const unsigned short* s16 = (const unsigned short*)row;
            unsigned short* d16 = (unsigned short*)d;
            for (x = 0; x < out_w; x++) {
                unsigned short c = s16[src_x[x]];
                if (c != 0) {
                    d16[x] = c;
                }
            }
        } else {
            for (x = 0; x < out_w; x++) {
                unsigned char c = row[src_x[x]];
                if (c != 0) {
                    d[x] = c;
                }
            }
        }
    }
}

/* ---------------------------------------------------------------- the art beside the 640x480 picture */

typedef struct {
    float x, y, z, rhw;
    float u, v;
} tSide_vertex;

static int sQuads;
static tSide_vertex sVerts[4 * 64];

static void add_quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1) {
    tSide_vertex* v;

    if (sQuads >= 64) {
        return;
    }
    v = &sVerts[sQuads * 4];
    v[0].x = x0 - 0.5f;
    v[0].y = y0 - 0.5f;
    v[0].u = u0;
    v[0].v = v0;
    v[1].x = x1 - 0.5f;
    v[1].y = y0 - 0.5f;
    v[1].u = u1;
    v[1].v = v0;
    v[2].x = x1 - 0.5f;
    v[2].y = y1 - 0.5f;
    v[2].u = u1;
    v[2].v = v1;
    v[3].x = x0 - 0.5f;
    v[3].y = y1 - 0.5f;
    v[3].u = u0;
    v[3].v = v1;
    v[0].z = v[1].z = v[2].z = v[3].z = 0.0f;
    v[0].rhw = v[1].rhw = v[2].rhw = v[3].rhw = 1.0f;
    sQuads++;
}

/* the tile over x0..x1 x y0..y1 of the display, laid from its top left corner, size display pixels a tile */
static void add_tiles(int x0, int y0, int x1, int y1, float size, int tw, int th) {
    int tx, ty;

    for (ty = (int)(y0 / size); ty * size < y1; ty++) {
        for (tx = (int)(x0 / size); tx * size < x1; tx++) {
            float l = tx * size, t = ty * size, r = l + size, b = t + size;
            float cl = l < x0 ? (float)x0 : l, ct = t < y0 ? (float)y0 : t;
            float cr = r > x1 ? (float)x1 : r, cb = b > y1 ? (float)y1 : b;
            if (cl >= cr || ct >= cb) {
                continue;
            }
            add_quad(cl, ct, cr, cb, (cl - l) / size * tw, (ct - t) / size * th, (cr - l) / size * tw,
                (cb - t) / size * th);
        }
    }
}

/* At each Swap of the GPU renderer, before presenting: the sides of the 640x480 picture. */
void xbx_hd_draw_sides(void) {
    IDirect3DDevice8* dev;
    IDirect3DTexture8* tex;
    D3DVIEWPORT8 vp;
    int disp_w, disp_h, pic_x, pic_w, which;
    float s;

    if (sReplayLo != NULL && (!gAction_replay_mode || sFull != 1)) {
        BrPixelmapFree(sReplayLo);
        sReplayLo = NULL;
    }
    if (!gXbx_hd || sFull != 0 || !xbx_option(XBX_OPT_SIDE_ART)) {
        return;
    }
    dev = (IDirect3DDevice8*)xbx_video_device();
    xbx_video_size(&disp_w, &disp_h);
    s = (float)disp_w / LO_W < (float)disp_h / LO_H ? (float)disp_w / LO_W : (float)disp_h / LO_H;
    pic_w = (int)(LO_W * s);
    pic_x = (disp_w - pic_w) / 2;
    if (pic_x <= 0) {
        return;
    }
    if (sInRace && !gInterface_within_race_mode) {
        which = ART_TILE;
    } else if (sInMenus) {
        which = ART_STREET;
    } else {
        return;
    }
    tex = sArtTex[which];
    if (tex == NULL) {
        return;
    }

    sQuads = 0;
    if (which == ART_STREET) {
        /* The street is the menus' 320x200 background carried on outwards: its middle 320x200 is a hole the menu
           picture goes in. So it is drawn at the menus' own scale (each of their pixels 2 x s on the display), its
           hole on the menu picture (320x200 doubled, 40 rows down: graphics.c ReallyCopyBackScreen), around it:
           beside the picture and over its black bands above and below. */
        float k = 2.0f * s;
        float pic_y = (disp_h - LO_H * s) * 0.5f;
        float top = pic_y + HIRES_Y_OFFSET * s, bottom = pic_y + (LO_H - HIRES_Y_OFFSET) * s;
        float l = (float)pic_x, r = (float)(pic_x + pic_w);
        float hole_u = (sArtW[which] - 320) * 0.5f, hole_v = (sArtH[which] - 200) * 0.5f;
#define STREET_U(x) (hole_u + ((x) - l) / k)
#define STREET_V(y) (hole_v + ((y) - top) / k)
        add_quad(0.0f, 0.0f, l, (float)disp_h, STREET_U(0.0f), STREET_V(0.0f), STREET_U(l), STREET_V((float)disp_h));
        add_quad(r, 0.0f, (float)disp_w, (float)disp_h, STREET_U(r), STREET_V(0.0f), STREET_U((float)disp_w),
            STREET_V((float)disp_h));
        add_quad(l, 0.0f, r, top, STREET_U(l), STREET_V(0.0f), STREET_U(r), STREET_V(top));
        add_quad(l, bottom, r, (float)disp_h, STREET_U(l), STREET_V(bottom), STREET_U(r), STREET_V((float)disp_h));
#undef STREET_U
#undef STREET_V
    } else {
        /* the tile at its own size on a HD_W x HD_H display */
        float size = sArtW[which] * (float)disp_w / HD_W;
        add_tiles(0, 0, pic_x, disp_h, size, sArtW[which], sArtH[which]);
        add_tiles(pic_x + pic_w, 0, disp_w, disp_h, size, sArtW[which], sArtH[which]);
    }

    vp.X = 0;
    vp.Y = 0;
    vp.Width = (DWORD)disp_w;
    vp.Height = (DWORD)disp_h;
    vp.MinZ = 0.0f;
    vp.MaxZ = 1.0f;
    IDirect3DDevice8_SetViewport(dev, &vp);
    IDirect3DDevice8_SetVertexShader(dev, D3DFVF_XYZRHW | D3DFVF_TEX1);
    IDirect3DDevice8_SetRenderState(dev, D3DRS_ZENABLE, D3DZB_FALSE);
    IDirect3DDevice8_SetRenderState(dev, D3DRS_ZWRITEENABLE, FALSE);
    IDirect3DDevice8_SetRenderState(dev, D3DRS_ALPHABLENDENABLE, FALSE);
    IDirect3DDevice8_SetRenderState(dev, D3DRS_ALPHATESTENABLE, FALSE);
    IDirect3DDevice8_SetRenderState(dev, D3DRS_FOGENABLE, FALSE);
    IDirect3DDevice8_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE);
    IDirect3DDevice8_SetRenderState(dev, D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_ALL);
    IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP);
    IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP);
    IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_MAGFILTER, D3DTEXF_LINEAR);
    IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_MINFILTER, D3DTEXF_LINEAR);
    IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_MIPFILTER, D3DTEXF_NONE);
    IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
    IDirect3DDevice8_SetTextureStageState(dev, 0, D3DTSS_COLORKEYOP, D3DTCOLORKEYOP_DISABLE);
    IDirect3DDevice8_SetTextureStageState(dev, 1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    IDirect3DDevice8_SetTextureStageState(dev, 1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    IDirect3DDevice8_SetTexture(dev, 0, (IDirect3DBaseTexture8*)tex);
    IDirect3DDevice8_DrawPrimitiveUP(dev, D3DPT_QUADLIST, sQuads, sVerts, sizeof(tSide_vertex));
    IDirect3DDevice8_SetTexture(dev, 0, NULL);
}
