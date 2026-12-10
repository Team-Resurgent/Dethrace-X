/* xbox_menu.c -- the port's own menu, drawn over the game. Back, pressed and let go on its own, opens and closes it.
 * Its pages are the other ports' menus' (Ocarina-Of-Time-X's lusx_menu.cpp, Diddy-Kong-Racing-X's dkr_menu.c):
 * Controls, Options, and restarting the game or leaving it for the dashboard.
 *
 * While it is open the game does not run at all: the platform's Swap (xbox_platform.c) shows the frame the game had
 * just made, every video frame, with the menu over it, and only goes back to the game once the menu has closed. The
 * game's clock and the sound stop with it, so a race is frozen exactly where it was.
 *
 * The Controls page puts the driving actions on the pad's inputs (xbox_controls.c keeps them). The menu itself goes by
 * the pad's own buttons, before that mapping, so no mapping can lock anyone out of it: A chooses, B goes back, Back
 * closes it, and cancels a button being asked for. There is no Rumble row: the game has no force feedback. */
#include "xbox_dethrace.h"

#include "dr_types.h"
#include "globvars.h"

#include <stdio.h>
#include <string.h>

#include <xtl.h>

/* the layout, in the overlay's 960x720 */
#define PANEL_X0 150.0f
#define PANEL_X1 810.0f
#define PANEL_Y0 60.0f
#define PANEL_Y1 676.0f
#define BORDER 4.0f
#define RADIUS 30.0f
#define HEADER_Y1 154.0f
#define TITLE_Y 107.0f
#define ROWS_Y 208.0f
#define ROW_STEP 58.0f
#define ROW_HALF 24.0f
#define LIST_Y 192.0f
#define LIST_STEP 46.0f
#define LIST_HALF 20.0f
#define LIST_ROWS 9 /* of a page that scrolls, on screen at once */
#define ROW_X0 186.0f
#define ROW_X1 774.0f
#define LABEL_X 214.0f
#define VALUE_X 744.0f
#define ARROW_GAP 12.0f
#define ARROW_SIZE 9.0f
#define FOOTER_Y 634.0f
#define BADGE_RADIUS 15.0f
#define CENTRE_X ((PANEL_X0 + PANEL_X1) * 0.5f)

/* colours, 0xAARRGGBB: Carmageddon's reds, and the gold rim all the ports' menus have */
#define C_DIM 0xA8080000u
#define C_SHADOW 0x70000000u
#define C_GOLD_TOP 0xFFFFDA55u
#define C_GOLD_BOTTOM 0xFFE09A18u
#define C_PANEL_TOP 0xF55A0E0Cu
#define C_PANEL_BOTTOM 0xF51E0404u
#define C_HEADER_TOP 0xFFD8281Eu
#define C_HEADER_BOTTOM 0xFF801010u
#define C_HEADER_MIDDLE 0xFF9C1614u
#define C_ROW 0x16FFFFFFu
#define C_CHOSEN_TOP 0xF0FF5A40u
#define C_CHOSEN_BOTTOM 0xF0BC2018u
#define C_TEXT_SHADOW 0x90000000u
#define C_TITLE 0xFFFFFFFFu
#define C_LABEL 0xFFFFE8E0u
#define C_VALUE 0xFFFFB4A0u
#define C_CHOSEN 0xFFFFFFFFu
#define C_CHOSEN_VALUE 0xFFFFE060u
#define C_HINT 0xFFF2C8BAu
#define C_BADGE_A 0xFF3DB24Au
#define C_BADGE_B 0xFFD8443Cu
#define C_BADGE_X 0xFF3C78D8u
#define C_BADGE_Y 0xFFE8B820u

#define REPEAT_AFTER 24 /* frames a direction is held before it repeats */
#define REPEAT_EVERY 6

enum { PAGE_MAIN, PAGE_CONTROLS, PAGE_CAPTURE, PAGE_OPTIONS, PAGE_CONFIRM };
enum { ROW_RESUME, ROW_CONTROLS, ROW_OPTIONS, ROW_RESTART, ROW_EXIT, ROW_COUNT };

#define IN(i) XBX_IN_BIT(XBX_IN_##i)
#define M_A IN(A)
#define M_B IN(B)
#define M_X IN(X)
#define M_Y IN(Y)
#define M_BACK IN(BACK)
#define M_UP (IN(UP) | IN(LS_UP))
#define M_DOWN (IN(DOWN) | IN(LS_DOWN))
#define M_LEFT (IN(LEFT) | IN(LS_LEFT))
#define M_RIGHT (IN(RIGHT) | IN(LS_RIGHT))
#define ALL_INPUTS ((1u << XBX_IN_COUNT) - 1)

static int sOpen;    /* drawn and taking the pads */
static int sClosing; /* closed, but the buttons that closed it are not yet let go */
static int sPage;
static int sCursor;
static int sTop;        /* a scrolling page's first row on screen */
static int sMainCursor; /* what the main page goes back to */
static int sAdd;        /* the input asked for goes on beside the ones there */
static int sConfirmRow; /* the main page's row being confirmed */
static int sHeldFor;    /* frames up or down has been held */
static int sBackDown, sBackAlone;
static int sChanged;     /* the controls changed: saved when the menu closes */
static unsigned sHeld;    /* last frame's inputs */
static unsigned sPressed; /* every input pressed since the menu opened */
static unsigned sSwallow; /* the game's pads off until these are up */

/* the Controls page: the actions, then these */
static int list_count(void) {
    return xbx_control_count() + 2;
}
#define LIST_RESET (xbx_control_count())
#define LIST_BACK (xbx_control_count() + 1)

void xbx_menu_swallow(void) {
    sSwallow = ALL_INPUTS;
}

int xbx_menu_swallowing(unsigned now) {
    if (sSwallow != 0 && (now & sSwallow) == 0) {
        sSwallow = 0;
    }
    return sSwallow != 0;
}

static void go_main(void) {
    sPage = PAGE_MAIN;
    sCursor = sMainCursor;
}

/* a scrolling page's first row on screen, with the chosen one on it */
static void scroll_to_cursor(void) {
    sTop = sCursor < sTop ? sCursor : sCursor >= sTop + LIST_ROWS ? sCursor - LIST_ROWS + 1 : sTop;
}

static void update_main(unsigned pressed, int step) {
    sCursor = (sCursor + step + ROW_COUNT) % ROW_COUNT;
    if (pressed & M_B) {
        sClosing = 1;
    }
    if (!(pressed & M_A)) {
        return;
    }
    sMainCursor = sCursor;
    switch (sCursor) {
    case ROW_RESUME:
        sClosing = 1;
        break;
    case ROW_CONTROLS:
        sPage = PAGE_CONTROLS;
        sCursor = sTop = 0;
        break;
    case ROW_OPTIONS:
        sPage = PAGE_OPTIONS;
        sCursor = sTop = 0;
        break;
    default:
        sPage = PAGE_CONFIRM;
        sConfirmRow = sCursor;
        sCursor = 0; /* No: the safe answer first */
        break;
    }
}

static void update_controls(unsigned pressed, int step) {
    sCursor = (sCursor + step + list_count()) % list_count();
    scroll_to_cursor();
    if (pressed & M_B) {
        go_main();
    } else if (sCursor >= xbx_control_count()) {
        if (pressed & M_A) {
            if (sCursor == LIST_RESET) {
                xbx_controls_reset();
                sChanged = 1;
            } else {
                go_main();
            }
        }
    } else if (pressed & M_Y) {
        /* Y takes every input off the action */
        xbx_control_set(sCursor, 0);
        sChanged = 1;
    } else if (pressed & (M_A | M_X)) {
        /* A puts the action on the next input pressed alone, X on it as well; either way only on it */
        sAdd = (pressed & M_A) == 0;
        sPage = PAGE_CAPTURE;
    }
}

static void update_capture(unsigned pressed) {
    unsigned in = pressed & ~(IN(START) | IN(BACK));

    if (in == 0) {
        return;
    }
    in &= ~(in - 1); /* one, if two came at once */
    xbx_control_bind(sCursor, in, sAdd);
    sChanged = 1;
    sPage = PAGE_CONTROLS;
}

static void update_options(unsigned pressed, int step) {
    int count = xbx_option_count();

    sCursor = (sCursor + step + count + 1) % (count + 1);
    if (pressed & M_B) {
        go_main();
    } else if (sCursor == count) {
        if (pressed & M_A) {
            go_main();
        }
    } else if (pressed & (M_RIGHT | M_LEFT)) {
        int values = xbx_option_values(sCursor);
        int d = (pressed & M_LEFT) ? values - 1 : 1;
        xbx_option_set(sCursor, (xbx_option(sCursor) + d) % values);
        sChanged = 1;
    }
}

static void leave(int restart) {
    if (sChanged) {
        xbx_controls_save();
    }
    xbx_log(restart ? "dethrace-x: restarting\n" : "dethrace-x: to the dashboard from the menu\n");
    if (restart) {
        XLaunchNewImage("D:\\default.xbe", NULL);
    }
    XLaunchNewImage(NULL, NULL);
}

static void update_confirm(unsigned pressed, int step) {
    sCursor = (sCursor + step + 2) % 2;
    if (pressed & M_B) {
        go_main();
    } else if (pressed & M_A) {
        if (sCursor == 0) {
            go_main();
        } else {
            leave(sConfirmRow == ROW_RESTART);
        }
    }
}

int xbx_menu_update(void) {
    unsigned now = xbx_pads_read();
    unsigned pressed = now & ~sHeld;
    int step;

    sHeld = now;
    sPressed |= pressed;
    if (!sOpen) {
        /* Back, pressed and let go on its own; not while the on-screen keyboard has it (cancel) */
        if (now & M_BACK) {
            if (!sBackDown) {
                sBackDown = 1;
                sBackAlone = 1;
            }
            if (now & ~M_BACK) {
                sBackAlone = 0;
            }
        } else if (sBackDown) {
            sBackDown = 0;
            if (sBackAlone && !(gTyping && (!gProgram_state.racing || gXbx_interface_depth > 0))) {
                sOpen = 1;
                sClosing = 0;
                sPage = PAGE_MAIN;
                sCursor = sMainCursor = 0;
                sTop = 0;
                sPressed = 0;
                sHeldFor = 0;
                sChanged = 0;
                xbx_log("dethrace-x: menu\n");
            }
        }
        return sOpen;
    }
    if (sClosing) {
        /* Back to the game only once the buttons pressed in the menu are up: it would take one still held for a
           press of its own. A button held from before the menu opened (the accelerator) does not hold it up. */
        if ((now & sPressed) == 0) {
            sOpen = 0;
            sClosing = 0;
            if (sChanged) {
                xbx_controls_save();
                XbxApplyRaceOrder();
            }
        }
        return sOpen;
    }
    /* Back is the way out from anywhere, and all an input asked for can't be */
    if (pressed & M_BACK) {
        if (sPage == PAGE_CAPTURE) {
            sPage = PAGE_CONTROLS;
        } else {
            sClosing = 1;
        }
        return 1;
    }
    if (sPage == PAGE_CAPTURE) {
        update_capture(pressed);
        return 1;
    }
    step = (pressed & M_DOWN) ? 1 : (pressed & M_UP) ? -1 : 0;
    sHeldFor = (now & (M_UP | M_DOWN)) ? sHeldFor + 1 : 0;
    if (step == 0 && sHeldFor >= REPEAT_AFTER && (sHeldFor - REPEAT_AFTER) % REPEAT_EVERY == 0) {
        step = (now & M_DOWN) ? 1 : -1;
    }
    switch (sPage) {
    case PAGE_CONTROLS:
        update_controls(pressed, step);
        break;
    case PAGE_OPTIONS:
        update_options(pressed, step);
        break;
    case PAGE_CONFIRM:
        update_confirm(pressed, step);
        break;
    default:
        update_main(pressed, step);
        break;
    }
    return 1;
}

/* ---------------------------------------------------------------- drawing */

/* text with a soft drop shadow under it */
static void text(int font, float x, float y, const char* s, unsigned colour, int align) {
    ovl_text(font, x + 2.0f, y + 3.0f, s, C_TEXT_SHADOW, align);
    ovl_text(font, x, y, s, colour, align);
}

static void row_back(float y, float half, int chosen) {
    if (chosen) {
        ovl_round_rect(ROW_X0 - 3.0f, y - half - 3.0f, ROW_X1 + 3.0f, y + half + 3.0f, 17.0f, C_GOLD_TOP,
            C_GOLD_BOTTOM);
        ovl_round_rect(ROW_X0, y - half, ROW_X1, y + half, 14.0f, C_CHOSEN_TOP, C_CHOSEN_BOTTOM);
    } else {
        ovl_round_rect(ROW_X0, y - half, ROW_X1, y + half, 14.0f, C_ROW, C_ROW);
    }
}

/* a row of one centred label */
static void row(float y, float half, const char* label, int chosen) {
    row_back(y, half, chosen);
    text(OVL_FONT_BODY, CENTRE_X, y, label, chosen ? C_CHOSEN_VALUE : C_LABEL, OVL_ALIGN_CENTRE);
}

/* a row of a label and its value; `arrows`, chosen: left and right change it, and it says so */
static void value_row(float y, float half, const char* label, const char* value, int chosen, int arrows) {
    float l, r;

    row_back(y, half, chosen);
    text(OVL_FONT_BODY, LABEL_X, y, label, chosen ? C_CHOSEN : C_LABEL, OVL_ALIGN_LEFT);
    text(OVL_FONT_SMALL, VALUE_X, y, value, chosen ? C_CHOSEN_VALUE : C_VALUE, OVL_ALIGN_RIGHT);
    if (chosen && arrows) {
        l = VALUE_X - ovl_text_width(OVL_FONT_SMALL, value) - ARROW_GAP;
        r = VALUE_X + ARROW_GAP;
        ovl_tri(l, y - ARROW_SIZE, l, y + ARROW_SIZE, l - ARROW_SIZE * 1.2f, y, C_GOLD_TOP);
        ovl_tri(r, y - ARROW_SIZE, r + ARROW_SIZE * 1.2f, y, r, y + ARROW_SIZE, C_GOLD_TOP);
    }
}

/* a pad button as the pad has it, and what it does: returns the width used */
static float hint(float x, const char* badge, unsigned badge_colour, const char* what) {
    float w = BADGE_RADIUS * 2.0f + 8.0f;

    ovl_circle(x + BADGE_RADIUS, FOOTER_Y, BADGE_RADIUS, badge_colour);
    ovl_text(OVL_FONT_SMALL, x + BADGE_RADIUS, FOOTER_Y, badge, 0xFFFFFFFFu, OVL_ALIGN_CENTRE);
    ovl_text(OVL_FONT_SMALL, x + w, FOOTER_Y, what, C_HINT, OVL_ALIGN_LEFT);
    return w + ovl_text_width(OVL_FONT_SMALL, what);
}

static float hint_width(const char* what) {
    return BADGE_RADIUS * 2.0f + 8.0f + ovl_text_width(OVL_FONT_SMALL, what);
}

/* for a row left and right change: two arrows, and B */
static void footer_change(void) {
    static const float kGap = 28.0f, kArrows = 34.0f;
    float x = CENTRE_X - (kArrows + ovl_text_width(OVL_FONT_SMALL, "Change") + kGap + hint_width("Back")) * 0.5f;

    ovl_tri(x + 10.0f, FOOTER_Y - 8.0f, x + 10.0f, FOOTER_Y + 8.0f, x, FOOTER_Y, C_HINT);
    ovl_tri(x + 16.0f, FOOTER_Y - 8.0f, x + 26.0f, FOOTER_Y, x + 16.0f, FOOTER_Y + 8.0f, C_HINT);
    ovl_text(OVL_FONT_SMALL, x + kArrows, FOOTER_Y, "Change", C_HINT, OVL_ALIGN_LEFT);
    x += kArrows + ovl_text_width(OVL_FONT_SMALL, "Change") + kGap;
    hint(x, "B", C_BADGE_B, "Back");
}

static void footer_y(const char* a, const char* x, const char* y, const char* b) {
    static const float kGap = 30.0f;
    /* measured first, to centre them */
    float at = CENTRE_X - (hint_width(a) + kGap + (x ? hint_width(x) + kGap : 0.0f) + (y ? hint_width(y) + kGap : 0.0f)
                              + hint_width(b)) * 0.5f;

    at += hint(at, "A", C_BADGE_A, a) + kGap;
    if (x != NULL) {
        at += hint(at, "X", C_BADGE_X, x) + kGap;
    }
    if (y != NULL) {
        at += hint(at, "Y", C_BADGE_Y, y) + kGap;
    }
    hint(at, "B", C_BADGE_B, b);
}

static void footer(const char* a, const char* x, const char* b) {
    footer_y(a, x, NULL, b);
}

static void panel(const char* title) {
    /* the game dimmed behind; the panel's shadow, gold rim and body */
    ovl_rect(0.0f, 0.0f, OVL_W, OVL_H, C_DIM, C_DIM);
    ovl_round_rect(PANEL_X0 + 8.0f, PANEL_Y0 + 12.0f, PANEL_X1 + 8.0f, PANEL_Y1 + 12.0f, RADIUS, C_SHADOW, C_SHADOW);
    ovl_round_rect(PANEL_X0, PANEL_Y0, PANEL_X1, PANEL_Y1, RADIUS, C_GOLD_TOP, C_GOLD_BOTTOM);
    ovl_round_rect(PANEL_X0 + BORDER, PANEL_Y0 + BORDER, PANEL_X1 - BORDER, PANEL_Y1 - BORDER, RADIUS - BORDER,
        C_PANEL_TOP, C_PANEL_BOTTOM);
    /* the title's band: rounded at the top, square where it meets the body */
    ovl_round_rect(PANEL_X0 + BORDER, PANEL_Y0 + BORDER, PANEL_X1 - BORDER, HEADER_Y1, RADIUS - BORDER,
        C_HEADER_TOP, C_HEADER_BOTTOM);
    ovl_rect(PANEL_X0 + BORDER, HEADER_Y1 - RADIUS, PANEL_X1 - BORDER, HEADER_Y1, C_HEADER_MIDDLE, C_HEADER_BOTTOM);
    ovl_rect(PANEL_X0 + BORDER, HEADER_Y1, PANEL_X1 - BORDER, HEADER_Y1 + 3.0f, C_GOLD_TOP, C_GOLD_BOTTOM);
    text(OVL_FONT_TITLE, CENTRE_X, TITLE_Y, title, C_TITLE, OVL_ALIGN_CENTRE);
}

/* more of a page above or below */
static void more_marks(int rows) {
    float y;

    if (sTop > 0) {
        y = 168.0f;
        ovl_tri(CENTRE_X - 12.0f, y, CENTRE_X, y - 10.0f, CENTRE_X + 12.0f, y, C_GOLD_TOP);
    }
    if (sTop + LIST_ROWS < rows) {
        y = LIST_Y + LIST_ROWS * LIST_STEP - 20.0f;
        ovl_tri(CENTRE_X - 12.0f, y, CENTRE_X + 12.0f, y, CENTRE_X, y + 10.0f, C_GOLD_TOP);
    }
}

static void draw_main(void) {
    static const char* const kRows[ROW_COUNT] = { "Back to the game", "Controls", "Options", "Restart game",
        "Exit to dashboard" };
    int i;

    panel("Dethrace-X");
    for (i = 0; i < ROW_COUNT; i++) {
        row(ROWS_Y + i * ROW_STEP, ROW_HALF, kRows[i], sCursor == i);
    }
    footer("Select", NULL, "Back");
}

/* the inputs an action is on, as much as fits in `width`, and how many more */
static void control_text(int action, char* out, int size, float width) {
    unsigned inputs = xbx_control(action);
    int len = 0, left, i, n;
    char more[16];

    out[0] = '\0';
    if (inputs == 0) {
        snprintf(out, size, "None");
        return;
    }
    for (left = 0, i = 0; i < XBX_IN_COUNT; i++) {
        left += (inputs >> i) & 1;
    }
    for (i = 0; i < XBX_IN_COUNT; i++) {
        if (!(inputs & XBX_IN_BIT(i))) {
            continue;
        }
        n = snprintf(out + len, size - len, "%s%s", len > 0 ? ", " : "", xbx_input_name(i));
        snprintf(more, sizeof(more), " +%d", left - 1);
        if (len > 0
            && (len + n >= size
                || ovl_text_width(OVL_FONT_SMALL, out) + (left > 1 ? ovl_text_width(OVL_FONT_SMALL, more) : 0.0f)
                    > width)) {
            snprintf(out + len, size - len, " +%d", left);
            return;
        }
        len += n;
        left--;
    }
}

static void draw_controls(void) {
    char value[96];
    float y;
    int i, at, chosen;

    panel("Controls");
    for (i = 0; i < LIST_ROWS && sTop + i < list_count(); i++) {
        at = sTop + i;
        y = LIST_Y + i * LIST_STEP;
        chosen = at == sCursor;
        if (at == LIST_RESET) {
            row(y, LIST_HALF, "Reset to defaults", chosen);
        } else if (at == LIST_BACK) {
            row(y, LIST_HALF, "Back", chosen);
        } else if (chosen && sPage == PAGE_CAPTURE) {
            value_row(y, LIST_HALF, xbx_control_name(at), "Press a button", 1, 0);
        } else {
            control_text(at, value, sizeof(value), VALUE_X - LABEL_X - 250.0f);
            value_row(y, LIST_HALF, xbx_control_name(at), value, chosen, 0);
        }
    }
    more_marks(list_count());
    if (sPage == PAGE_CAPTURE) {
        ovl_text(OVL_FONT_SMALL, CENTRE_X, FOOTER_Y,
            sAdd ? "Press the button to add. Back cancels." : "Press the new button. Back cancels.", C_HINT,
            OVL_ALIGN_CENTRE);
    } else if (sCursor < xbx_control_count()) {
        footer_y("Change", "Add", "Clear", "Back");
    } else {
        footer("Select", NULL, "Back");
    }
}

static void draw_options(void) {
    int i, count = xbx_option_count();

    panel("Options");
    for (i = 0; i < count; i++) {
        value_row(LIST_Y + i * LIST_STEP, LIST_HALF, xbx_option_name(i), xbx_option_value_name(i, xbx_option(i)),
            sCursor == i, 1);
    }
    row(LIST_Y + count * LIST_STEP, LIST_HALF, "Back", sCursor == count);
    if (sCursor == XBX_OPT_ANALOG) {
        text(OVL_FONT_SMALL, CENTRE_X, LIST_Y + (count + 1) * LIST_STEP,
            "Analog steering: sticks and triggers bound to steer or", C_LABEL, OVL_ALIGN_CENTRE);
        text(OVL_FONT_SMALL, CENTRE_X, LIST_Y + (count + 1) * LIST_STEP + 30.0f,
            "accelerate act by how far they are pushed. Applies at once.", C_LABEL, OVL_ALIGN_CENTRE);
    } else if (sCursor == XBX_OPT_SIDE_ART) {
        text(OVL_FONT_SMALL, CENTRE_X, LIST_Y + (count + 1) * LIST_STEP,
            "Side art: the pack's art beside the 4:3 cockpit, map and", C_LABEL, OVL_ALIGN_CENTRE);
        text(OVL_FONT_SMALL, CENTRE_X, LIST_Y + (count + 1) * LIST_STEP + 30.0f,
            "menus in widescreen, or black. Applies at once.", C_LABEL, OVL_ALIGN_CENTRE);
    } else if (sCursor == XBX_OPT_SMOKE) {
        text(OVL_FONT_SMALL, CENTRE_X, LIST_Y + (count + 1) * LIST_STEP,
            "Smoke: Dense is as thick as the DOS version's at", C_LABEL, OVL_ALIGN_CENTRE);
        text(OVL_FONT_SMALL, CENTRE_X, LIST_Y + (count + 1) * LIST_STEP + 30.0f,
            "its middle. Original is the 3dfx version's.", C_LABEL, OVL_ALIGN_CENTRE);
    } else if (sCursor == XBX_OPT_RACE_ORDER) {
        text(OVL_FONT_SMALL, CENTRE_X, LIST_Y + (count + 1) * LIST_STEP,
            "Race order: Original puts Carmageddon's and the Splat", C_LABEL, OVL_ALIGN_CENTRE);
        text(OVL_FONT_SMALL, CENTRE_X, LIST_Y + (count + 1) * LIST_STEP + 30.0f,
            "Pack's races first, in their order. Saves keep working.", C_LABEL, OVL_ALIGN_CENTRE);
    } else if (sCursor == XBX_OPT_TRILINEAR) {
        text(OVL_FONT_SMALL, CENTRE_X, LIST_Y + (count + 1) * LIST_STEP,
            "Texture filtering: trilinear blends between mipmap", C_LABEL, OVL_ALIGN_CENTRE);
        text(OVL_FONT_SMALL, CENTRE_X, LIST_Y + (count + 1) * LIST_STEP + 30.0f,
            "levels, with no seams in the distance. Applies at once.", C_LABEL, OVL_ALIGN_CENTRE);
    } else if (sCursor == XBX_OPT_WINDOW_SHADING) {
        text(OVL_FONT_SMALL, CENTRE_X, LIST_Y + (count + 1) * LIST_STEP,
            "Window shading: car windows lit by the sun, darker away", C_LABEL, OVL_ALIGN_CENTRE);
        text(OVL_FONT_SMALL, CENTRE_X, LIST_Y + (count + 1) * LIST_STEP + 30.0f,
            "from it. Not in the original game. Applies at once.", C_LABEL, OVL_ALIGN_CENTRE);
    } else {
        text(OVL_FONT_SMALL, CENTRE_X, LIST_Y + (count + 1) * LIST_STEP,
            "Widescreen: the SE pack's 1280x720 layout, on a 720p TV.", C_LABEL, OVL_ALIGN_CENTRE);
        text(OVL_FONT_SMALL, CENTRE_X, LIST_Y + (count + 1) * LIST_STEP + 30.0f, "A change takes effect after Restart.",
            C_LABEL, OVL_ALIGN_CENTRE);
    }
    if (sCursor < count) {
        footer_change();
    } else {
        footer("Select", NULL, "Back");
    }
}

static void draw_confirm(void) {
    int restart = sConfirmRow == ROW_RESTART;

    panel(restart ? "Restart game?" : "Exit to dashboard?");
    text(OVL_FONT_BODY, CENTRE_X, ROWS_Y + 20.0f, "Anything not saved will be lost.", C_LABEL, OVL_ALIGN_CENTRE);
    row(ROWS_Y + ROW_STEP * 2.0f, ROW_HALF, "No, go back", sCursor == 0);
    row(ROWS_Y + ROW_STEP * 3.0f, ROW_HALF, restart ? "Yes, restart" : "Yes, exit", sCursor == 1);
    footer("Select", NULL, "Back");
}

void xbx_menu_draw(void) {
    if (!sOpen || sClosing) {
        return;
    }
    switch (sPage) {
    case PAGE_CONTROLS:
    case PAGE_CAPTURE:
        draw_controls();
        break;
    case PAGE_OPTIONS:
        draw_options();
        break;
    case PAGE_CONFIRM:
        draw_confirm();
        break;
    default:
        draw_main();
        break;
    }
}
