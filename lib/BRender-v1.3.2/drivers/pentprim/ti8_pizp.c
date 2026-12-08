/*
 * Dithered perspective z-buffered texture mapping scan lines for perspz.c (TriangleRenderPIZ2TPD*): a C version of
 * ScanLinePIZ2TPD in ti8_pizp.asm. The C port had them as BrAbort() stubs; the original game's materials never use
 * them, mods' do (C1 Special Edition).
 *
 * Per pixel: step u and v through the texture until u_numerator and v_numerator are proper fractions of the
 * denominator (perspective division by repeated subtraction), then add a share of the denominator to both, from a
 * 4x4 ordered dither (the pattern by y & 3, the step by x & 3), so neighbouring pixels sample slightly different
 * texels. Texel 0 is transparent. The texel index is kept as v * size + u, as perspzi.h keeps it.
 */
#include "brender.h"
#include "drv.h"

#include <stdint.h>

/* the asm's dither macro: a += b * frac / 16, made of arithmetic shifts as it does */
static inline int dither_share(int b, int frac) {
    int f = frac < 0 ? -frac : frac;
    int r;

    if (f == 16) {
        r = b;
    } else {
        r = 0;
        if (f & 8) {
            r += b >> 1;
        }
        if (f & 4) {
            r += b >> 2;
        }
        if (f & 2) {
            r += b >> 3;
        }
        if (f & 1) {
            r += b >> 4;
        }
    }
    return frac < 0 ? -r : r;
}

/* ScanLinePIZ2TPD's four patterns (d0..d3), by scan line */
static const int dither_rows[4][4] = {
    { 13, 1, 4, 16 },
    { 8, 12, 9, 5 },
    { 10, 6, 7, 11 },
    { 3, 15, 14, 2 },
};

static void ScanLinePIZ2TPD(int size) {
    const int* d = dither_rows[work.tsl.y & 3];
    br_uint_32 umask = (br_uint_32)size - 1;
    br_uint_32 vmask = (br_uint_32)size * (br_uint_32)size - 1;
    const unsigned char* texture = (const unsigned char*)work.texture.base;
    int u_num = work.pu.current;
    int v_num = work.pv.current;
    int du = work.pu.grad_x;
    int dv = work.pv.grad_x;
    int den = work.pq.current;
    int dden = work.pq.grad_x;
    br_uint_32 z = (br_uint_32)work.pz.current;
    br_uint_32 dz = (br_uint_32)work.pz.grad_x;
    br_uint_32 source = (br_uint_32)work.tsl.source;
    unsigned char* dest = (unsigned char*)work.tsl.start;
    unsigned char* end = (unsigned char*)work.tsl.end;
    unsigned short* zdest = (unsigned short*)work.tsl.zstart;
    int forward;
    int c;

    if (dest == end) {
        return;
    }
    forward = dest < end;
    c = (int)((br_uint_32)(uintptr_t)dest & 3);
    u_num += dither_share(den, d[c]);
    v_num += dither_share(den, d[c]);

    for (;;) {
        int next;

        /* perspective: bring u and v back to proper fractions, moving through the texture */
        if (u_num >= den) {
            u_num -= den;
            do {
                source = ((source + 1) & umask) | (source & ~umask);
                du += dden;
                u_num -= den;
            } while (u_num >= 0);
            u_num += den;
        } else if (u_num < 0) {
            do {
                source = ((source - 1) & umask) | (source & ~umask);
                du -= dden;
                u_num += den;
            } while (u_num < 0);
        }
        if (v_num < 0) {
            do {
                source = (source - (br_uint_32)size) & vmask;
                dv -= dden;
                v_num += den;
            } while (v_num < 0);
        } else if (v_num >= den) {
            v_num -= den;
            do {
                source = (source + (br_uint_32)size) & vmask;
                dv += dden;
                v_num -= den;
            } while (v_num >= 0);
            v_num += den;
        }

        /* on to the next pixel's numerators and denominator, and its share of the dither */
        if (forward) {
            u_num -= du;
            v_num -= dv;
            den += dden;
            next = (c + 1) & 3;
        } else {
            u_num += du;
            v_num += dv;
            den -= dden;
            next = (c + 3) & 3;
        }
        u_num += dither_share(den, d[next] - d[c]);
        v_num += dither_share(den, d[next] - d[c]);
        c = next;

        if (forward ? dest >= end : dest <= end) {
            break;
        }
        if ((unsigned short)(z >> 16) <= *zdest) {
            unsigned char texel = texture[source];
            if (texel != 0) {
                *dest = texel;
                *zdest = (unsigned short)(z >> 16);
            }
        }
        if (forward) {
            zdest++;
            z += dz;
            dest++;
            if (dest >= end) {
                break;
            }
        } else {
            zdest--;
            z -= dz;
            dest--;
            if (dest <= end) {
                break;
            }
        }
    }
    /* the texel index stepped here is the scan line's own (the asm's `source`): work.tsl.source is the triangle's */
}

void BR_ASM_CALL ScanLinePIZ2TPD64(void) {
    ScanLinePIZ2TPD(64);
}

void BR_ASM_CALL ScanLinePIZ2TPD128(void) {
    ScanLinePIZ2TPD(128);
}

void BR_ASM_CALL ScanLinePIZ2TPD256(void) {
    ScanLinePIZ2TPD(256);
}

void BR_ASM_CALL ScanLinePIZ2TPD1024(void) {
    ScanLinePIZ2TPD(1024);
}
