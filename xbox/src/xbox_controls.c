/* xbox_controls.c -- the driving actions and which pad inputs press them.
 *
 * Each action is one of the game's key map entries (gKey_mapping, KEYMAP_n.TXT): a pad input on it presses the key
 * the game's key map has for it, so a key map changed in the game's own options still works. The menu's Controls page
 * (xbox_menu.c) changes them; they are kept in T:\controls.txt, one line an action: <key map entry> <inputs> (hex),
 * then the Options page's settings: option <n> <value>.
 *
 * Every action the game has for a driver is here. The ones with no input by default (the rarely used toggles, and the
 * power-up buys, which the game allows only in network games) can be put on a free one (the left stick up and down and
 * the right stick up are free) from the Controls page. */
#include "xbox_dethrace.h"

#include <stdio.h>
#include <string.h>

#define IN(i) XBX_IN_BIT(XBX_IN_##i)
#define SAVE_PATH "T:\\controls.txt"

typedef struct {
    const char* name;
    int keymap;
    unsigned def;
} tControl;

static const tControl kControls[] = {
    { "Steer left", 46, IN(LS_LEFT) },
    { "Steer right", 47, IN(LS_RIGHT) },
    { "Accelerate", 48, IN(RT) },
    { "Brake / reverse", 49, IN(LT) },
    { "Handbrake", 53, IN(A) },
    { "Horn", 58, IN(B) },
    { "Repair", 44, IN(X) },
    { "Recover", 59, IN(Y) },
    { "Map", 56, IN(WHITE) },
    { "Cockpit view", 45, IN(BLACK) },
    { "Camera nearer", 30, IN(UP) },
    { "Camera further", 31, IN(DOWN) },
    { "Look left", 50, IN(RS_LEFT) },
    { "Look right", 52, IN(RS_RIGHT) },
    { "Look ahead", 51, IN(RS_DOWN) },
    { "Change down", 55, IN(LTHUMB) },
    { "Action replay", 57, IN(RTHUMB) },
    { "Pratcam", 35, IN(LEFT) },
    { "Mirror", 34, IN(RIGHT) },
    /* the game buys these with credits only in a network game (single player: "only available in net games") */
    { "Buy armour", 62, 0 },
    { "Buy power", 63, 0 },
    { "Buy offence", 64, 0 },
    { "Pedestrians", 54, 0 },
    { "Sound on / off", 36, 0 },
    /* not the PC's Screen smaller / larger (- and =): a smaller 3D view for slow PCs, nothing to gain here */
    { "Info", 26, 0 },
};
#define COUNT ((int)(sizeof(kControls) / sizeof(kControls[0])))

static unsigned sInputs[COUNT];

/* the Options page */
typedef struct {
    const char* name;
    int values;
    const char* value_names[4];
    int def;
} tOption;

static const tOption kOptions[XBX_OPT_COUNT] = {
    { "Widescreen", 2, { "Off", "On" }, 1 },
    /* a stick on the steering steers as far as it is pushed, a trigger on Accelerate as far as it is pulled */
    { "Analog steering", 2, { "Off", "On" }, 1 },
    /* widescreen: the pack's art beside the 4:3 cockpit, map and menus, or black */
    { "Side art", 2, { "Off", "On" }, 1 },
    /* not in the original: car windows lit by the track's sun */
    { "Window shading", 2, { "Off", "On" }, 0 },
    /* mipmapped textures from the nearest level, as the 3dfx version, or blended between the two nearest */
    { "Texture filtering", 2, { "Bilinear", "Trilinear" }, 0 },
    /* the 3dfx version's smoke, or as thick as the software renderer's in the middle */
    { "Smoke", 2, { "Original", "Dense" }, 0 },
    /* the career's races as the pack has them, or the original game's and Splat Pack's first */
    { "Race order", 2, { "Special Ed.", "Original" }, 0 },
};
static int sOptions[XBX_OPT_COUNT];
static int sLoaded; /* the file read (the pads start after the game has read its race list) */

static const char* const kInputNames[XBX_IN_COUNT] = {
    "A", "B", "X", "Y", "Black", "White", "Left trigger", "Right trigger",
    "Start", "Back", "D-pad up", "D-pad down", "D-pad left", "D-pad right", "Left stick click", "Right stick click",
    "Left stick up", "Left stick down", "Left stick left", "Left stick right",
    "Right stick up", "Right stick down", "Right stick left", "Right stick right",
};

int xbx_control_count(void) {
    return COUNT;
}

const char* xbx_control_name(int action) {
    return action >= 0 && action < COUNT ? kControls[action].name : "";
}

int xbx_control_keymap(int action) {
    return action >= 0 && action < COUNT ? kControls[action].keymap : -1;
}

unsigned xbx_control(int action) {
    return action >= 0 && action < COUNT ? sInputs[action] : 0;
}

/* Start and Back are never on an action: Start is the game's own menu, Back this port's */
#define NOT_BINDABLE (IN(START) | IN(BACK))

void xbx_control_set(int action, unsigned inputs) {
    if (action >= 0 && action < COUNT) {
        sInputs[action] = inputs & ~NOT_BINDABLE;
    }
}

/* One input put on an action (in place of its inputs, or beside them): taken off any other action, which gets this
 * one's old inputs if it is left with none (the two swap), so an input never does two things. */
void xbx_control_bind(int action, unsigned input, int add) {
    unsigned old;
    int i;

    if (action < 0 || action >= COUNT) {
        return;
    }
    input &= ~NOT_BINDABLE;
    old = sInputs[action];
    for (i = 0; i < COUNT; i++) {
        if (i != action && (sInputs[i] & input)) {
            sInputs[i] &= ~input;
            if (!add && sInputs[i] == 0) {
                sInputs[i] = old & ~input;
            }
        }
    }
    sInputs[action] = add ? (old | input) : input;
}

void xbx_controls_reset(void) {
    int i;

    for (i = 0; i < COUNT; i++) {
        sInputs[i] = kControls[i].def;
    }
}

int xbx_option_count(void) {
    return XBX_OPT_COUNT;
}

const char* xbx_option_name(int option) {
    return option >= 0 && option < XBX_OPT_COUNT ? kOptions[option].name : "";
}

int xbx_option(int option) {
    return option >= 0 && option < XBX_OPT_COUNT ? sOptions[option] : 0;
}

int xbx_option_values(int option) {
    return option >= 0 && option < XBX_OPT_COUNT ? kOptions[option].values : 1;
}

const char* xbx_option_value_name(int option, int value) {
    if (option < 0 || option >= XBX_OPT_COUNT || value < 0 || value >= kOptions[option].values) {
        return "";
    }
    return kOptions[option].value_names[value];
}

int xbx_dense_smoke(void) {
    return sOptions[XBX_OPT_SMOKE];
}

int xbx_original_race_order(void) {
    if (!sLoaded) {
        xbx_controls_load();
    }
    return sOptions[XBX_OPT_RACE_ORDER];
}

int xbx_trilinear(void) {
    return sOptions[XBX_OPT_TRILINEAR];
}

int xbx_window_shading(void) {
    return sOptions[XBX_OPT_WINDOW_SHADING];
}

void xbx_option_set(int option, int value) {
    if (option >= 0 && option < XBX_OPT_COUNT && value >= 0 && value < kOptions[option].values) {
        sOptions[option] = value;
    }
}

const char* xbx_input_name(int input) {
    return input >= 0 && input < XBX_IN_COUNT ? kInputNames[input] : "";
}

void xbx_controls_load(void) {
    FILE* f;
    char line[64];
    int keymap, i;
    unsigned inputs;

    sLoaded = 1;
    xbx_controls_reset();
    for (i = 0; i < XBX_OPT_COUNT; i++) {
        sOptions[i] = kOptions[i].def;
    }
    f = fopen(SAVE_PATH, "r");
    if (f == NULL) {
        return;
    }
    while (fgets(line, sizeof(line), f) != NULL) {
        int option, value;
        if (sscanf(line, "option %d %d", &option, &value) == 2) {
            xbx_option_set(option, value);
            continue;
        }
        if (sscanf(line, "%d %x", &keymap, &inputs) != 2) {
            continue;
        }
        for (i = 0; i < COUNT; i++) {
            if (kControls[i].keymap == keymap) {
                xbx_control_set(i, inputs);
                break;
            }
        }
    }
    fclose(f);
}

void xbx_controls_save(void) {
    FILE* f = fopen(SAVE_PATH, "w");
    int i;

    if (f == NULL) {
        xbx_log("dethrace-x: can't save the controls\n");
        return;
    }
    for (i = 0; i < COUNT; i++) {
        fprintf(f, "%d %x\n", kControls[i].keymap, sInputs[i]);
    }
    for (i = 0; i < XBX_OPT_COUNT; i++) {
        fprintf(f, "option %d %d\n", i, sOptions[i]);
    }
    fclose(f);
}
