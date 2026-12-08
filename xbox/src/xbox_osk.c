/* xbox_osk.c -- an on-screen keyboard for the game's typing (driver names and the like).
 *
 * While the game is typing (gTyping in a menu screen: out of a race, or the in-race Save game) the pad works the
 * keyboard instead of the arrow keys:
 *   d-pad / left stick  move        A  press the key       B  delete       Y  space
 *   START  done (Enter)              BACK  cancel (Esc)
 * A key is sent to the game as its own key press: the scan code of the key whose entry in the game's ASCII tables
 * (gASCII_table / gASCII_shift_table, with Shift held for the second) gives that character.
 * The keyboard is drawn over the picture (xbox_platform.c present), in whichever half the typing isn't. */
#include "xbox_dethrace.h"

#include "dr_types.h"
#include "globvars.h"
#include "grafdata.h"
#include "dethrace_scancodes.h"

#include <xtl.h>

extern tU8 gScan_code[123][2];
extern int gASCII_table[128];
extern int gASCII_shift_table[128];
extern int gLetter_y_coords[15];

#define COLS 10
#define ROWS 5
#define HOLD_MS 70
#define GAP_MS 50
#define REPEAT_DELAY_MS 380
#define REPEAT_MS 110

static const char* const sRows[ROWS - 1] = { "ABCDEFGHIJ", "KLMNOPQRST", "UVWXYZ-.!'", "1234567890" };
static const char* const sSpecial[3] = { "SPACE", "DEL", "DONE" };
static const int sSpecialCol[3] = { 0, 4, 7 }; /* where each starts on the bottom row */
static const int sSpecialCols[3] = { 4, 3, 3 };

enum { K_CHAR, K_BACKSPACE, K_RETURN, K_ESCAPE };

static int sActive;
static int sRow, sCol; /* on the bottom row sCol is 0..2 */
static unsigned sPrev;
static DWORD sRepeatAt;
static unsigned sRepeatDir;

/* the presses waiting to be sent: a key index (or -1 for Esc) and whether Shift goes with it */
static struct {
    int key;
    int shift;
} sQueue[16];
static int sQueueHead, sQueueLen;
static DWORD sPhaseEnd;
static int sHolding;

static void queue_key(int key, int shift) {
    if (sQueueLen < (int)(sizeof(sQueue) / sizeof(sQueue[0]))) {
        int i = (sQueueHead + sQueueLen) % (int)(sizeof(sQueue) / sizeof(sQueue[0]));
        sQueue[i].key = key;
        sQueue[i].shift = shift;
        sQueueLen++;
    }
}

static void queue_char(int c) {
    int k;

    for (k = 0; k < 123; k++) {
        if (gASCII_table[k] == c) {
            queue_key(k, 0);
            return;
        }
    }
    for (k = 0; k < 123; k++) {
        if (gASCII_shift_table[k] == c) {
            queue_key(k, 1);
            return;
        }
    }
}

static void press_selected(void) {
    if (sRow < ROWS - 1) {
        queue_char(sRows[sRow][sCol]);
    } else if (sCol == 0) {
        queue_char(' ');
    } else if (sCol == 1) {
        queue_key(KEY_BACKSPACE, 0);
    } else {
        queue_key(KEY_RETURN, 0);
    }
}

static void move(unsigned dir) {
    if (dir & XBX_OSK_UP) {
        if (sRow == ROWS - 1) {
            sCol = sSpecialCol[sCol] + 1;
        }
        sRow = (sRow + ROWS - 1) % ROWS;
        if (sRow == ROWS - 1) {
            sCol = sCol < 4 ? 0 : sCol < 7 ? 1 : 2;
        }
    } else if (dir & XBX_OSK_DOWN) {
        if (sRow == ROWS - 1) {
            sCol = sSpecialCol[sCol] + 1;
        }
        sRow = (sRow + 1) % ROWS;
        if (sRow == ROWS - 1) {
            sCol = sCol < 4 ? 0 : sCol < 7 ? 1 : 2;
        }
    } else if (dir & XBX_OSK_LEFT) {
        int n = sRow == ROWS - 1 ? 3 : COLS;
        sCol = (sCol + n - 1) % n;
    } else if (dir & XBX_OSK_RIGHT) {
        int n = sRow == ROWS - 1 ? 3 : COLS;
        sCol = (sCol + 1) % n;
    }
}

static void set_scancode(br_uint_32 keys[8], int scancode) {
    if (scancode > 0 && scancode < 256) {
        keys[scancode >> 5] |= 1u << (scancode & 31);
    }
}

int xbx_osk_active(void) {
    return sActive;
}

void xbx_osk_input(int typing, unsigned buttons, br_uint_32 keys[8]) {
    unsigned pressed = buttons & ~sPrev;
    unsigned dirs = buttons & (XBX_OSK_UP | XBX_OSK_DOWN | XBX_OSK_LEFT | XBX_OSK_RIGHT);
    DWORD now = GetTickCount();

    sPrev = buttons;
    if (!typing) {
        sActive = 0;
        sQueueLen = 0;
        sHolding = 0;
        return;
    }
    if (!sActive) {
        sActive = 1;
        sRow = 0;
        sCol = 0;
        sRepeatDir = 0;
    }
    if (pressed & dirs) {
        move(pressed & dirs);
        sRepeatDir = pressed & dirs;
        sRepeatAt = now + REPEAT_DELAY_MS;
    } else if (sRepeatDir != 0 && (dirs & sRepeatDir) && (int)(now - sRepeatAt) >= 0) {
        move(sRepeatDir);
        sRepeatAt = now + REPEAT_MS;
    } else if (!(dirs & sRepeatDir)) {
        sRepeatDir = 0;
    }
    if (pressed & XBX_OSK_A) {
        press_selected();
    }
    if (pressed & XBX_OSK_B) {
        queue_key(KEY_BACKSPACE, 0);
    }
    if (pressed & XBX_OSK_Y) {
        queue_char(' ');
    }
    if (pressed & XBX_OSK_START) {
        queue_key(KEY_RETURN, 0);
    }
    if (pressed & XBX_OSK_BACK) {
        queue_key(-1, 0);
    }

    /* each press: held HOLD_MS (the game polls every frame here), then a gap so two of the same key are two */
    if ((int)(now - sPhaseEnd) >= 0) {
        if (sHolding) {
            sHolding = 0;
            sQueueHead = (sQueueHead + 1) % (int)(sizeof(sQueue) / sizeof(sQueue[0]));
            sQueueLen--;
            sPhaseEnd = now + GAP_MS;
        } else if (sQueueLen > 0) {
            sHolding = 1;
            sPhaseEnd = now + HOLD_MS;
        }
    }
    if (sHolding) {
        int key = sQueue[sQueueHead].key;
        if (key < 0) {
            set_scancode(keys, SCANCODE_ESCAPE);
        } else {
            set_scancode(keys, gScan_code[key][0]);
            if (sQueue[sQueueHead].shift) {
                set_scancode(keys, gScan_code[KEY_LSHIFT][0]);
            }
        }
    }
}

/* ---------------------------------------------------------------- drawing */

/* 5x7 capitals, digits and the few signs the keyboard and its help need */
static const struct {
    char c;
    const char* bits; /* 7 rows of 5 */
} sFont[] = {
    { 'A', " ### " "#   #" "#   #" "#####" "#   #" "#   #" "#   #" },
    { 'B', "#### " "#   #" "#   #" "#### " "#   #" "#   #" "#### " },
    { 'C', " ### " "#   #" "#    " "#    " "#    " "#   #" " ### " },
    { 'D', "#### " "#   #" "#   #" "#   #" "#   #" "#   #" "#### " },
    { 'E', "#####" "#    " "#    " "#### " "#    " "#    " "#####" },
    { 'F', "#####" "#    " "#    " "#### " "#    " "#    " "#    " },
    { 'G', " ### " "#   #" "#    " "# ###" "#   #" "#   #" " ####" },
    { 'H', "#   #" "#   #" "#   #" "#####" "#   #" "#   #" "#   #" },
    { 'I', " ### " "  #  " "  #  " "  #  " "  #  " "  #  " " ### " },
    { 'J', "  ###" "   # " "   # " "   # " "   # " "#  # " " ##  " },
    { 'K', "#   #" "#  # " "# #  " "##   " "# #  " "#  # " "#   #" },
    { 'L', "#    " "#    " "#    " "#    " "#    " "#    " "#####" },
    { 'M', "#   #" "## ##" "# # #" "# # #" "#   #" "#   #" "#   #" },
    { 'N', "#   #" "#   #" "##  #" "# # #" "#  ##" "#   #" "#   #" },
    { 'O', " ### " "#   #" "#   #" "#   #" "#   #" "#   #" " ### " },
    { 'P', "#### " "#   #" "#   #" "#### " "#    " "#    " "#    " },
    { 'Q', " ### " "#   #" "#   #" "#   #" "# # #" "#  # " " ## #" },
    { 'R', "#### " "#   #" "#   #" "#### " "# #  " "#  # " "#   #" },
    { 'S', " ####" "#    " "#    " " ### " "    #" "    #" "#### " },
    { 'T', "#####" "  #  " "  #  " "  #  " "  #  " "  #  " "  #  " },
    { 'U', "#   #" "#   #" "#   #" "#   #" "#   #" "#   #" " ### " },
    { 'V', "#   #" "#   #" "#   #" "#   #" "#   #" " # # " "  #  " },
    { 'W', "#   #" "#   #" "#   #" "# # #" "# # #" "# # #" " # # " },
    { 'X', "#   #" "#   #" " # # " "  #  " " # # " "#   #" "#   #" },
    { 'Y', "#   #" "#   #" " # # " "  #  " "  #  " "  #  " "  #  " },
    { 'Z', "#####" "    #" "   # " "  #  " " #   " "#    " "#####" },
    { '0', " ### " "#   #" "#  ##" "# # #" "##  #" "#   #" " ### " },
    { '1', "  #  " " ##  " "  #  " "  #  " "  #  " "  #  " " ### " },
    { '2', " ### " "#   #" "    #" "   # " "  #  " " #   " "#####" },
    { '3', "#####" "   # " "  #  " "   # " "    #" "#   #" " ### " },
    { '4', "   # " "  ## " " # # " "#  # " "#####" "   # " "   # " },
    { '5', "#####" "#    " "#### " "    #" "    #" "#   #" " ### " },
    { '6', "  ## " " #   " "#    " "#### " "#   #" "#   #" " ### " },
    { '7', "#####" "    #" "   # " "  #  " " #   " " #   " " #   " },
    { '8', " ### " "#   #" "#   #" " ### " "#   #" "#   #" " ### " },
    { '9', " ### " "#   #" "#   #" " ####" "    #" "   # " " ##  " },
    { '-', "     " "     " "     " " ### " "     " "     " "     " },
    { '.', "     " "     " "     " "     " "     " " ##  " " ##  " },
    { '!', "  #  " "  #  " "  #  " "  #  " "  #  " "     " "  #  " },
    { '\'', "  #  " "  #  " " #   " "     " "     " "     " "     " },
};

static const char* glyph(char c) {
    int i;

    for (i = 0; i < (int)(sizeof(sFont) / sizeof(sFont[0])); i++) {
        if (sFont[i].c == c) {
            return sFont[i].bits;
        }
    }
    return NULL;
}

typedef struct {
    DWORD* bits;
    int pitch; /* in pixels */
    int w, h;
} tSurface;

static void fill(const tSurface* s, int x, int y, int w, int h, DWORD colour) {
    int i, j;

    if (x < 0) {
        w += x;
        x = 0;
    }
    if (y < 0) {
        h += y;
        y = 0;
    }
    if (x + w > s->w) {
        w = s->w - x;
    }
    if (y + h > s->h) {
        h = s->h - y;
    }
    for (j = 0; j < h; j++) {
        DWORD* p = s->bits + (y + j) * s->pitch + x;
        for (i = 0; i < w; i++) {
            p[i] = colour;
        }
    }
}

static int text_width(const char* t, int scale) {
    int n = (int)strlen(t);
    return n > 0 ? n * 6 * scale - scale : 0;
}

static void text(const tSurface* s, int x, int y, const char* t, int scale, DWORD colour) {
    for (; *t; t++, x += 6 * scale) {
        const char* g = glyph(*t);
        int r, c;
        if (g == NULL) {
            continue;
        }
        for (r = 0; r < 7; r++) {
            for (c = 0; c < 5; c++) {
                if (g[r * 5 + c] == '#') {
                    fill(s, x + c * scale, y + r * scale, scale, scale, colour);
                }
            }
        }
    }
}

static void key(const tSurface* s, int x, int y, int w, int h, const char* label, int scale, int selected) {
    int border = scale > 1 ? scale / 2 : 1;

    fill(s, x, y, w, h, selected ? 0xFFFFD040 : 0xFF505050);
    fill(s, x + border, y + border, w - 2 * border, h - 2 * border, selected ? 0xFFC01818 : 0xFF202020);
    text(s, x + (w - text_width(label, scale)) / 2, y + (h - 7 * scale) / 2, label, scale, selected ? 0xFFFFFFFF : 0xFFD8D8D8);
}

void xbx_osk_draw(DWORD* bits, int pitch_bytes, int w, int h) {
    tSurface s;
    int cell, scale, small, pad, gap, panel_w, panel_h, px, py, r, c, slot_y, line_h;
    char label[2];
    static const char* const help[2] = { "A TYPE   B DELETE   Y SPACE", "START DONE   BACK CANCEL" };

    if (!sActive) {
        return;
    }
    s.bits = bits;
    s.pitch = pitch_bytes / 4;
    s.w = w;
    s.h = h;
    cell = w / 20;
    scale = cell / 10 > 0 ? cell / 10 : 1;
    small = (scale + 1) / 2;
    pad = cell / 4;
    gap = cell / 10 > 0 ? cell / 10 : 1;
    panel_w = COLS * cell + 2 * pad;
    panel_h = ROWS * cell + 2 * pad + 2 * 9 * small + pad;
    px = (w - panel_w) / 2;
    /* right above the line being typed (or below it, when that's in the top half). The line's place is the game's
     * screen's: a 320x200 menu on the 640x480 screen (the SE pack's 720p layout) is shown doubled, 40 rows down
     * (allsys.c ReallyCopyBackScreen), so it is moved the same way to this picture's rows */
    if (gTyping_slot >= 0 && gTyping_slot < 15) {
        if (gReal_graf_data_index != gGraf_data_index) {
            slot_y = (40 + 2 * gLetter_y_coords[gTyping_slot]) * h / 480;
            line_h = 2 * 10 * h / 480;
        } else {
            slot_y = gLetter_y_coords[gTyping_slot];
            if (gBack_screen != NULL && gBack_screen->height > 0) {
                slot_y = slot_y * h / gBack_screen->height;
            }
            line_h = h / 12;
        }
    } else {
        slot_y = h;
        line_h = 0;
    }
    py = slot_y > h / 2 ? slot_y - panel_h - h / 40 : slot_y + line_h + h / 40;
    if (py + panel_h > h - h / 60) {
        py = h - h / 60 - panel_h;
    }
    if (py < h / 60) {
        py = h / 60;
    }
    fill(&s, px, py, panel_w, panel_h, 0xFFC01818);
    fill(&s, px + gap, py + gap, panel_w - 2 * gap, panel_h - 2 * gap, 0xFF0C0C0C);
    label[1] = 0;
    for (r = 0; r < ROWS - 1; r++) {
        for (c = 0; c < COLS; c++) {
            label[0] = sRows[r][c];
            key(&s, px + pad + c * cell + gap, py + pad + r * cell + gap, cell - 2 * gap, cell - 2 * gap, label, scale,
                sRow == r && sCol == c);
        }
    }
    for (c = 0; c < 3; c++) {
        key(&s, px + pad + sSpecialCol[c] * cell + gap, py + pad + (ROWS - 1) * cell + gap,
            sSpecialCols[c] * cell - 2 * gap, cell - 2 * gap, sSpecial[c], scale, sRow == ROWS - 1 && sCol == c);
    }
    for (r = 0; r < 2; r++) {
        text(&s, px + (panel_w - text_width(help[r], small)) / 2, py + pad + ROWS * cell + pad / 2 + r * 9 * small,
            help[r], small, 0xFFFFD040);
    }
}
