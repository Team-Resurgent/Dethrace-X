/*
 * A small LZ77 in the LZ4 block layout, for data kept packed in memory and unpacked when used (the pratcam's flics):
 * each sequence is a token (literal count << 4 | match length - 4, 15 meaning more bytes follow, 255 at a time),
 * the literals, a 2-byte offset back and the rest of the match length; the last has literals only.
 * Packing looks back along hash chains (64 KB window); unpacking is a plain copy loop.
 */
#include <string.h>

#define LZ_HASH_BITS 15
#define LZ_WINDOW 65535u
#define LZ_CHAIN 16
#define LZ_MIN 4

unsigned long xbx_lz_bound(unsigned long n) {
    return n + n / 255 + 16;
}

unsigned long xbx_lz_work_bytes(void) {
    return ((1ul << LZ_HASH_BITS) + 65536ul) * sizeof(long);
}

static unsigned lz_hash(const unsigned char* p) {
    unsigned v = p[0] | p[1] << 8 | p[2] << 16 | (unsigned)p[3] << 24;
    return (v * 2654435761u) >> (32 - LZ_HASH_BITS);
}

static unsigned char* put_len(unsigned char* o, unsigned long n) {
    while (n >= 255) {
        *o++ = 255;
        n -= 255;
    }
    *o++ = (unsigned char)n;
    return o;
}

static unsigned char* put_sequence(unsigned char* o, const unsigned char* lit, unsigned long nlit, unsigned long off,
    unsigned long len) {
    unsigned char* tok = o++;
    unsigned long ml = len - LZ_MIN;

    *tok = (unsigned char)((nlit >= 15 ? 15 : nlit) << 4);
    if (nlit >= 15)
        o = put_len(o, nlit - 15);
    memcpy(o, lit, nlit);
    o += nlit;
    if (len == 0)
        return o;
    *tok |= (unsigned char)(ml >= 15 ? 15 : ml);
    *o++ = (unsigned char)off;
    *o++ = (unsigned char)(off >> 8);
    if (ml >= 15)
        o = put_len(o, ml - 15);
    return o;
}

static void chain_in(long* head, long* prev, const unsigned char* s, unsigned long i) {
    unsigned h = lz_hash(s + i);
    prev[i & 0xFFFF] = head[h];
    head[h] = (long)i;
}

/* packs n bytes into dst (xbx_lz_bound(n) of room); work is xbx_lz_work_bytes(); the packed size */
unsigned long xbx_lz_pack(const void* src, unsigned long n, void* dst, void* work) {
    const unsigned char* s = src;
    unsigned char* o = dst;
    long* head = work;
    long* prev = head + (1ul << LZ_HASH_BITS);
    unsigned long i = 0, anchor = 0;
    unsigned long k;

    for (k = 0; k < (1ul << LZ_HASH_BITS); k++)
        head[k] = -1;
    while (i + LZ_MIN <= n) {
        long j = head[lz_hash(s + i)];
        unsigned long best = 0, best_off = 0;
        int tries = LZ_CHAIN;

        while (j >= 0 && i - (unsigned long)j <= LZ_WINDOW && tries-- > 0) {
            long next;
            if (memcmp(s + j, s + i, LZ_MIN) == 0) {
                unsigned long l = LZ_MIN;
                while (i + l < n && s[j + l] == s[i + l])
                    l++;
                if (l > best) {
                    best = l;
                    best_off = i - (unsigned long)j;
                }
            }
            next = prev[j & 0xFFFF];
            if (next >= j) /* the ring has come round */
                break;
            j = next;
        }
        chain_in(head, prev, s, i);
        if (best >= LZ_MIN) {
            o = put_sequence(o, s + anchor, i - anchor, best_off, best);
            for (k = i + 1; k < i + best && k + LZ_MIN <= n; k++)
                chain_in(head, prev, s, k);
            i += best;
            anchor = i;
        } else {
            i++;
        }
    }
    o = put_sequence(o, s + anchor, n - anchor, 0, 0);
    return (unsigned long)(o - (unsigned char*)dst);
}

/* unpacks into dst (cap bytes of room): the unpacked size, 0 if the data is bad */
unsigned long xbx_lz_unpack(const void* src, unsigned long n, void* dst, unsigned long cap) {
    const unsigned char* ip = src;
    const unsigned char* iend = ip + n;
    unsigned char* op = dst;
    unsigned char* oend = op + cap;

    while (ip < iend) {
        unsigned tok = *ip++;
        unsigned long nlit = tok >> 4, len, off;
        const unsigned char* m;

        if (nlit == 15) {
            unsigned b;
            do {
                if (ip >= iend)
                    return 0;
                b = *ip++;
                nlit += b;
            } while (b == 255);
        }
        if ((unsigned long)(iend - ip) < nlit || (unsigned long)(oend - op) < nlit)
            return 0;
        memcpy(op, ip, nlit);
        ip += nlit;
        op += nlit;
        if (ip == iend)
            break;
        if (iend - ip < 2)
            return 0;
        off = ip[0] | (unsigned long)ip[1] << 8;
        ip += 2;
        len = (tok & 15) + LZ_MIN;
        if ((tok & 15) == 15) {
            unsigned b;
            do {
                if (ip >= iend)
                    return 0;
                b = *ip++;
                len += b;
            } while (b == 255);
        }
        if (off == 0 || off > (unsigned long)(op - (unsigned char*)dst) || (unsigned long)(oend - op) < len)
            return 0;
        m = op - off;
        if (off >= len) {
            memcpy(op, m, len);
            op += len;
        } else {
            while (len-- > 0)
                *op++ = *m++;
        }
    }
    return (unsigned long)(op - (unsigned char*)dst);
}
