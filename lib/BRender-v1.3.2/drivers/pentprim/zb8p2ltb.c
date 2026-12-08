#include "brender.h"
#include "priminfo.h"
#include "fpsetup.h"
#include <stdio.h>

void BR_ASM_CALL TriangleRender_ZTIB_I8_D16_POW2(brp_block *block, int pow2, int skip_setup, brp_vertex *v0, brp_vertex *v1,brp_vertex *v2); /* zb8p2lit.c */

// ;********************************
// ; Blended Lit Textured Power Of 2
// ;********************************

void BR_ASM_CALL TriangleRender_ZTIB_I8_D16_8(brp_block *block, brp_vertex *v0, brp_vertex *v1,brp_vertex *v2) {
    TriangleRender_ZTIB_I8_D16_POW2(block, 3, 0, v0, v1, v2);
}
void BR_ASM_CALL TriangleRender_ZTIB_I8_D16_16(brp_block *block, brp_vertex *v0, brp_vertex *v1,brp_vertex *v2) {
    TriangleRender_ZTIB_I8_D16_POW2(block, 4, 0, v0, v1, v2);
}
void BR_ASM_CALL TriangleRender_ZTIB_I8_D16_32(brp_block *block, brp_vertex *v0, brp_vertex *v1,brp_vertex *v2) {
    TriangleRender_ZTIB_I8_D16_POW2(block, 5, 0, v0, v1, v2);
}
void BR_ASM_CALL TriangleRender_ZTIB_I8_D16_64(brp_block *block, brp_vertex *v0, brp_vertex *v1,brp_vertex *v2) {
    TriangleRender_ZTIB_I8_D16_POW2(block, 6, 0, v0, v1, v2);
}
void BR_ASM_CALL TriangleRender_ZTIB_I8_D16_128(brp_block *block, brp_vertex *v0, brp_vertex *v1,brp_vertex *v2) {
    TriangleRender_ZTIB_I8_D16_POW2(block, 7, 0, v0, v1, v2);
}
void BR_ASM_CALL TriangleRender_ZTIB_I8_D16_256(brp_block *block, brp_vertex *v0, brp_vertex *v1,brp_vertex *v2) {
    TriangleRender_ZTIB_I8_D16_POW2(block, 8, 0, v0, v1, v2);
}
void BR_ASM_CALL TriangleRender_ZTIB_I8_D16_1024(brp_block *block, brp_vertex *v0, brp_vertex *v1,brp_vertex *v2) {
    TriangleRender_ZTIB_I8_D16_POW2(block, 10, 0, v0, v1, v2);
}
