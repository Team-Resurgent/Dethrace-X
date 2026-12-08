/* xbox_brhost.c -- BRender's host image calls (core/host/himage.c has DOS, Win32, OS/2 and Unix versions): the Xbox
 * loads no driver DLLs; every BRender driver is linked in and added by _BrBeginHook (xbox_main.c). */
#include "brender.h"
#include "host.h"

void* BR_RESIDENT_ENTRY HostImageLoad(char* name) {
    (void)name;
    return NULL;
}

void BR_RESIDENT_ENTRY HostImageUnload(void* image) {
    (void)image;
}

void* BR_RESIDENT_ENTRY HostImageLookupName(void* img, char* name, br_uint_32 hint) {
    (void)img;
    (void)name;
    (void)hint;
    return NULL;
}

void* BR_RESIDENT_ENTRY HostImageLookupOrdinal(void* img, br_uint_32 ordinal) {
    (void)img;
    (void)ordinal;
    return NULL;
}
