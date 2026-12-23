/* XXH64, seed 0 (public algorithm by Yann Collet): the hash in Dolphin's texture file names */
#include <stdint.h>
#include <string.h>
#include <stddef.h>
static uint64_t xxh64(const uint8_t* p, size_t n) {
    const uint64_t P1 = 0x9E3779B185EBCA87u, P2 = 0xC2B2AE3D27D4EB4Fu, P3 = 0x165667B19E3779F9u, P4 = 0x85EBCA77C2B2AE63u, P5 = 0x27D4EB2F165667C5u;
    #define XROT(x, r) ((x) << (r) | (x) >> (64 - (r)))
    const uint8_t* end = p + n;
    uint64_t h, w;
    uint32_t k;
    if (n >= 32) {
        uint64_t v[4] = {P1 + P2, P2, 0, 0 - P1};
        for (; end - p >= 32; p += 32)
            for (int i = 0; i < 4; i++) { memcpy(&w, p + 8 * i, 8); v[i] += w * P2; v[i] = XROT(v[i], 31) * P1; }
        h = XROT(v[0], 1) + XROT(v[1], 7) + XROT(v[2], 12) + XROT(v[3], 18);
        for (int i = 0; i < 4; i++) { w = v[i] * P2; h = (h ^ XROT(w, 31) * P1) * P1 + P4; }
    } else h = P5;
    h += n;
    for (; end - p >= 8; p += 8) { memcpy(&w, p, 8); w *= P2; h ^= XROT(w, 31) * P1; h = XROT(h, 27) * P1 + P4; }
    if (end - p >= 4) { memcpy(&k, p, 4); h ^= k * P1; h = XROT(h, 23) * P2 + P3; p += 4; }
    for (; p < end; p++) { h ^= *p * P5; h = XROT(h, 11) * P1; }
    h ^= h >> 33; h *= P2; h ^= h >> 29; h *= P3; h ^= h >> 32;
    #undef XROT
    return h;
}
