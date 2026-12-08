/* xbox_input.c -- the controllers as the keyboard the game reads.
 *
 * The game polls 256 key bits (DOS scan codes, allsys.c KeyDown) and is told of each change (KeyboardHandler). Every
 * plugged-in pad drives the same keys.
 *
 * While racing, the pad inputs on each driving action (xbox_controls.c, changed on the menu's Controls page) press the
 * key the game's own key map (KEYMAP_n.TXT, gKey_mapping) has for that action, so a key map changed in the game's
 * options still works. By default:
 *   left stick  steer               right trigger  accelerate       left trigger  brake / reverse
 *   A  handbrake        B  horn         X  repair          Y  recover
 *   white  map          black  cockpit view       d-pad up/down  camera nearer / further
 *   right stick left/right/down  look left / right / ahead
 *   left stick click  change down   right stick click  action replay
 *   d-pad left / right  pratcam / mirror
 *   START  the game's menu (Esc)    BACK  this port's menu (xbox_menu.c)
 * With the Options page's Analog steering on (the default), a stick on Steer left / right goes in as how far it is
 * pushed and a trigger on Accelerate as how far it is pulled (xbx_analog, read through the game's own joystick
 * driving), not as the key; buttons on them still press the key.
 * With the map open the d-pad scrolls it. In the action replay: A pause, X the other way, LT / RT rewind / fast
 * forward, d-pad left / right a frame, Y the camera, B back to the race.
 * Out of a race (menus, and the in-race menu): d-pad / left stick = arrow keys, A = Enter, B and START = Esc.
 * While the game is typing (a driver's name), the on-screen keyboard has the pad (xbox_osk.c). */
#include "xbox_dethrace.h"

#include "dr_types.h"
#include "globvars.h"
#include "input.h"
#include "utility.h"
#include "dethrace_scancodes.h"

#include <xtl.h>

extern tU8 gScan_code[123][2];

#define PORTS 4
#define STICK_DEAD 12000
#define TRIGGER_ON 30
/* the analog dead zones: the stick's centre (worn pads drift) and its rim, the trigger's last bit of travel */
#define ANALOG_STICK_DEAD 7000
#define ANALOG_STICK_RIM 1500
#define ANALOG_TRIGGER_TOP 10

/* the inputs that can be analog, and the actions that read them so (steer left / right, accelerate) */
#define ANALOG_INPUTS (XBX_IN_BIT(XBX_IN_LT) | XBX_IN_BIT(XBX_IN_RT) | XBX_IN_BIT(XBX_IN_LS_UP) | XBX_IN_BIT(XBX_IN_LS_DOWN) \
    | XBX_IN_BIT(XBX_IN_LS_LEFT) | XBX_IN_BIT(XBX_IN_LS_RIGHT) | XBX_IN_BIT(XBX_IN_RS_UP) | XBX_IN_BIT(XBX_IN_RS_DOWN)      \
    | XBX_IN_BIT(XBX_IN_RS_LEFT) | XBX_IN_BIT(XBX_IN_RS_RIGHT))
#define ANALOG_ACTION(keymap) ((keymap) == 46 || (keymap) == 47 || (keymap) == 48)

int gXbx_interface_depth;

static HANDLE sPad[PORTS];
/* how far each analog input is pushed, 0..0x10000, every pad's furthest (xbx_pads_read) */
static int sAnalog[XBX_IN_COUNT];
/* the game is getting the pads (not swallowed by this port's menu) */
static int sAnalogLive;
static int sInited;

void xbx_input_init(void) {
    DWORD present;
    int i;

    if (sInited) {
        return;
    }
    XInitDevices(0, NULL);
    /* the pads present at start come in through XGetDevices; enumeration takes a moment */
    Sleep(200);
    present = XGetDevices(XDEVICE_TYPE_GAMEPAD);
    for (i = 0; i < PORTS; i++) {
        if (present & (1u << i)) {
            sPad[i] = XInputOpen(XDEVICE_TYPE_GAMEPAD, i, XDEVICE_NO_SLOT, NULL);
        }
    }
    xbx_controls_load();
    sInited = 1;
}

static void pads_changed(void) {
    DWORD ins, rem;
    int i;

    if (!XGetDeviceChanges(XDEVICE_TYPE_GAMEPAD, &ins, &rem)) {
        return;
    }
    for (i = 0; i < PORTS; i++) {
        if ((rem & (1u << i)) && sPad[i] != NULL) {
            XInputClose(sPad[i]);
            sPad[i] = NULL;
        }
        if ((ins & (1u << i)) && sPad[i] == NULL) {
            sPad[i] = XInputOpen(XDEVICE_TYPE_GAMEPAD, i, XDEVICE_NO_SLOT, NULL);
        }
    }
}

static void set_key(br_uint_32 keys[8], int scancode) {
    if (scancode > 0 && scancode < 256) {
        keys[scancode >> 5] |= 1u << (scancode & 31);
    }
}

/* the key the game's key map has for an action (a key, not a joystick axis) */
static void set_action(br_uint_32 keys[8], int action) {
    int key = gKey_mapping[action];

    if (key >= 0 && key < 115 && key < (int)(sizeof(gScan_code) / sizeof(gScan_code[0]))) {
        set_key(keys, gScan_code[key][0]);
    }
}


static int stick_amount(int v) {
    int a = v < 0 ? -v : v;

    if (a <= ANALOG_STICK_DEAD) {
        return 0;
    }
    a = (int)((a - ANALOG_STICK_DEAD) * 65536LL / (32767 - ANALOG_STICK_RIM - ANALOG_STICK_DEAD));
    return a > 0x10000 ? 0x10000 : a;
}

static int trigger_amount(int v) {
    int a;

    if (v <= TRIGGER_ON) {
        return 0;
    }
    a = (v - TRIGGER_ON) * 65536 / (255 - ANALOG_TRIGGER_TOP - TRIGGER_ON);
    return a > 0x10000 ? 0x10000 : a;
}

static void analog_max(int input, int amount) {
    if (amount > sAnalog[input]) {
        sAnalog[input] = amount;
    }
}

static void analog_read(const XINPUT_GAMEPAD* g) {
    analog_max(XBX_IN_LT, trigger_amount(g->bAnalogButtons[XINPUT_GAMEPAD_LEFT_TRIGGER]));
    analog_max(XBX_IN_RT, trigger_amount(g->bAnalogButtons[XINPUT_GAMEPAD_RIGHT_TRIGGER]));
    analog_max(g->sThumbLX < 0 ? XBX_IN_LS_LEFT : XBX_IN_LS_RIGHT, stick_amount(g->sThumbLX));
    analog_max(g->sThumbLY < 0 ? XBX_IN_LS_DOWN : XBX_IN_LS_UP, stick_amount(g->sThumbLY));
    analog_max(g->sThumbRX < 0 ? XBX_IN_RS_LEFT : XBX_IN_RS_RIGHT, stick_amount(g->sThumbRX));
    analog_max(g->sThumbRY < 0 ? XBX_IN_RS_DOWN : XBX_IN_RS_UP, stick_amount(g->sThumbRY));
}

/* the inputs on a driving action that it reads as analog */
static unsigned analog_inputs(int keymap) {
    unsigned on = 0;
    int i;

    if (!ANALOG_ACTION(keymap) || !xbx_option(XBX_OPT_ANALOG)) {
        return 0;
    }
    for (i = 0; i < xbx_control_count(); i++) {
        if (xbx_control_keymap(i) == keymap) {
            on |= xbx_control(i);
        }
    }
    return on & ANALOG_INPUTS;
}

int xbx_analog(int keymap) {
    unsigned on = analog_inputs(keymap);
    int best = 0;
    int i;

    if (on == 0) {
        return -1;
    }
    if (!sAnalogLive) {
        return 0;
    }
    for (i = 0; i < XBX_IN_COUNT; i++) {
        if ((on & XBX_IN_BIT(i)) && sAnalog[i] > best) {
            best = sAnalog[i];
        }
    }
    return best;
}

/* The pads' own inputs, every pad together: XBX_IN_BIT's. */
unsigned xbx_pads_read(void) {
    XINPUT_STATE st;
    unsigned b = 0;
    int i;

    if (!sInited) {
        return 0;
    }
    pads_changed();
    memset(sAnalog, 0, sizeof(sAnalog));
    for (i = 0; i < PORTS; i++) {
        const XINPUT_GAMEPAD* g;

        if (sPad[i] == NULL || XInputGetState(sPad[i], &st) != ERROR_SUCCESS) {
            continue;
        }
        g = &st.Gamepad;
        analog_read(g);
        b |= (g->bAnalogButtons[XINPUT_GAMEPAD_A] > TRIGGER_ON) ? XBX_IN_BIT(XBX_IN_A) : 0;
        b |= (g->bAnalogButtons[XINPUT_GAMEPAD_B] > TRIGGER_ON) ? XBX_IN_BIT(XBX_IN_B) : 0;
        b |= (g->bAnalogButtons[XINPUT_GAMEPAD_X] > TRIGGER_ON) ? XBX_IN_BIT(XBX_IN_X) : 0;
        b |= (g->bAnalogButtons[XINPUT_GAMEPAD_Y] > TRIGGER_ON) ? XBX_IN_BIT(XBX_IN_Y) : 0;
        b |= (g->bAnalogButtons[XINPUT_GAMEPAD_BLACK] > TRIGGER_ON) ? XBX_IN_BIT(XBX_IN_BLACK) : 0;
        b |= (g->bAnalogButtons[XINPUT_GAMEPAD_WHITE] > TRIGGER_ON) ? XBX_IN_BIT(XBX_IN_WHITE) : 0;
        b |= (g->bAnalogButtons[XINPUT_GAMEPAD_LEFT_TRIGGER] > TRIGGER_ON) ? XBX_IN_BIT(XBX_IN_LT) : 0;
        b |= (g->bAnalogButtons[XINPUT_GAMEPAD_RIGHT_TRIGGER] > TRIGGER_ON) ? XBX_IN_BIT(XBX_IN_RT) : 0;
        b |= (g->wButtons & XINPUT_GAMEPAD_START) ? XBX_IN_BIT(XBX_IN_START) : 0;
        b |= (g->wButtons & XINPUT_GAMEPAD_BACK) ? XBX_IN_BIT(XBX_IN_BACK) : 0;
        b |= (g->wButtons & XINPUT_GAMEPAD_DPAD_UP) ? XBX_IN_BIT(XBX_IN_UP) : 0;
        b |= (g->wButtons & XINPUT_GAMEPAD_DPAD_DOWN) ? XBX_IN_BIT(XBX_IN_DOWN) : 0;
        b |= (g->wButtons & XINPUT_GAMEPAD_DPAD_LEFT) ? XBX_IN_BIT(XBX_IN_LEFT) : 0;
        b |= (g->wButtons & XINPUT_GAMEPAD_DPAD_RIGHT) ? XBX_IN_BIT(XBX_IN_RIGHT) : 0;
        b |= (g->wButtons & XINPUT_GAMEPAD_LEFT_THUMB) ? XBX_IN_BIT(XBX_IN_LTHUMB) : 0;
        b |= (g->wButtons & XINPUT_GAMEPAD_RIGHT_THUMB) ? XBX_IN_BIT(XBX_IN_RTHUMB) : 0;
        b |= g->sThumbLY > STICK_DEAD ? XBX_IN_BIT(XBX_IN_LS_UP) : 0;
        b |= g->sThumbLY < -STICK_DEAD ? XBX_IN_BIT(XBX_IN_LS_DOWN) : 0;
        b |= g->sThumbLX < -STICK_DEAD ? XBX_IN_BIT(XBX_IN_LS_LEFT) : 0;
        b |= g->sThumbLX > STICK_DEAD ? XBX_IN_BIT(XBX_IN_LS_RIGHT) : 0;
        b |= g->sThumbRY > STICK_DEAD ? XBX_IN_BIT(XBX_IN_RS_UP) : 0;
        b |= g->sThumbRY < -STICK_DEAD ? XBX_IN_BIT(XBX_IN_RS_DOWN) : 0;
        b |= g->sThumbRX < -STICK_DEAD ? XBX_IN_BIT(XBX_IN_RS_LEFT) : 0;
        b |= g->sThumbRX > STICK_DEAD ? XBX_IN_BIT(XBX_IN_RS_RIGHT) : 0;
    }
    return b;
}

#define HAS(i) (in & XBX_IN_BIT(XBX_IN_##i))

/* a key by the game's key index (KEY_*: gScan_code's) */
static void set_key_index(br_uint_32 keys[8], int key) {
    set_key(keys, gScan_code[key][0]);
}

/* the action replay's own keys (replay.c, the keypad's), fixed */
static void replay_keys(br_uint_32 keys[8], unsigned in) {
    if (HAS(A)) {
        set_key_index(keys, KEY_KP_5); /* pause / play */
    } else if (HAS(X)) {
        set_key_index(keys, KEY_KP_0); /* the other way */
    } else if (HAS(LT)) {
        set_key_index(keys, KEY_KP_4); /* rewind, faster while held */
    } else if (HAS(RT)) {
        set_key_index(keys, KEY_KP_6); /* fast forward */
    } else if (HAS(LEFT) || HAS(LS_LEFT)) {
        set_key_index(keys, KEY_KP_1); /* a frame back */
    } else if (HAS(RIGHT) || HAS(LS_RIGHT)) {
        set_key_index(keys, KEY_KP_3); /* a frame on */
    } else if (HAS(Y)) {
        set_key_index(keys, KEY_KP_MULTIPLY); /* the camera */
    } else if (HAS(B)) {
        set_action(keys, KEYMAP_REPLAYMODE); /* back to the race */
    }
}

void xbx_input_poll(br_uint_32 key_state[8], void (*handler)(void)) {
    br_uint_32 keys[8];
    unsigned in, osk;
    int i, typing;

    if (!sInited) {
        return;
    }
    in = xbx_pads_read();
    memset(keys, 0, sizeof(keys));
    typing = gTyping && (!gProgram_state.racing || gXbx_interface_depth > 0);
    sAnalogLive = 1;
    if (xbx_menu_swallowing(in)) {
        in = 0;
        sAnalogLive = 0;
    }
    osk = (HAS(UP) || HAS(LS_UP) ? XBX_OSK_UP : 0) | (HAS(DOWN) || HAS(LS_DOWN) ? XBX_OSK_DOWN : 0)
        | (HAS(LEFT) || HAS(LS_LEFT) ? XBX_OSK_LEFT : 0) | (HAS(RIGHT) || HAS(LS_RIGHT) ? XBX_OSK_RIGHT : 0)
        | (HAS(A) ? XBX_OSK_A : 0) | (HAS(B) ? XBX_OSK_B : 0) | (HAS(Y) ? XBX_OSK_Y : 0)
        | (HAS(START) ? XBX_OSK_START : 0) | (HAS(BACK) ? XBX_OSK_BACK : 0);
    if (!typing) {
        if (HAS(START)) {
            set_key(keys, SCANCODE_ESCAPE);
        }
        /* one of the game's menu screens, in a race too (its Options), gets the menus' keys */
        int driving = gProgram_state.racing && !gIn_check_quit && gXbx_interface_depth == 0;

        if (driving && gAction_replay_mode) {
            replay_keys(keys, in);
            /* and whatever starts it stops it */
            for (i = 0; i < xbx_control_count(); i++) {
                if (xbx_control_keymap(i) == KEYMAP_REPLAYMODE && (xbx_control(i) & in)) {
                    set_action(keys, KEYMAP_REPLAYMODE);
                }
            }
        } else if (driving) {
            unsigned bound = in;
            if (gMap_mode) {
                /* the map open: the d-pad scrolls it */
                bound &= ~(XBX_IN_BIT(XBX_IN_UP) | XBX_IN_BIT(XBX_IN_DOWN) | XBX_IN_BIT(XBX_IN_LEFT)
                    | XBX_IN_BIT(XBX_IN_RIGHT));
                if (HAS(UP)) {
                    set_action(keys, KEYMAP_MOVE_UP);
                }
                if (HAS(DOWN)) {
                    set_action(keys, KEYMAP_MOVE_DOWN);
                }
                if (HAS(LEFT)) {
                    set_action(keys, KEYMAP_MOVE_LEFT);
                }
                if (HAS(RIGHT)) {
                    set_action(keys, KEYMAP_MOVE_RIGHT);
                }
            }
            for (i = 0; i < xbx_control_count(); i++) {
                /* an analog input on steering or accelerate goes in as how far it's pushed (xbx_analog) */
                if (xbx_control(i) & bound & ~analog_inputs(xbx_control_keymap(i))) {
                    set_action(keys, xbx_control_keymap(i));
                }
            }
        } else {
            /* the menus: arrows, Enter and Esc */
            if (HAS(LEFT) || HAS(LS_LEFT)) {
                set_key(keys, SCANCODE_LEFT);
            }
            if (HAS(RIGHT) || HAS(LS_RIGHT)) {
                set_key(keys, SCANCODE_RIGHT);
            }
            if (HAS(UP) || HAS(LS_UP)) {
                set_key(keys, SCANCODE_UP);
            }
            if (HAS(DOWN) || HAS(LS_DOWN)) {
                set_key(keys, SCANCODE_DOWN);
            }
            if (HAS(A)) {
                set_key(keys, SCANCODE_RETURN);
            }
            if (HAS(B)) {
                set_key(keys, SCANCODE_ESCAPE);
            }
        }
    }
    xbx_osk_input(typing, osk, keys);
    if (memcmp(keys, key_state, sizeof(keys)) != 0) {
        /* A new press while the game isn't polling every frame (WaitForAKey and the like only poll
         * every 500 ms): make its next CheckKeysForMouldiness poll now, or a quick tap goes unseen. */
        for (i = 0; i < 8; i++) {
            if ((keys[i] & ~key_state[i]) && GetTickCount() - gLast_poll_keys > 50) {
                gLast_poll_keys = 0;
                break;
            }
        }
        memcpy(key_state, keys, sizeof(keys));
        if (handler != NULL) {
            handler();
        }
    }
}
