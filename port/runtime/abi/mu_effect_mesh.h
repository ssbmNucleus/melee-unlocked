/* Renderer-only batches. No game objects, offsets into a mod or GX commands.
 * All numbers are big endian. The host and game check the same format.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef MU_EFFECT_MESH_H
#define MU_EFFECT_MESH_H

static inline unsigned mu_mesh_word(const unsigned char* p)
{
    return ((unsigned)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
}

/* A pose is a signed 16.16 3x4 transform and 2x3 UV matrix, RGBA,
 * image index and visibility, padded for aligned texture loads. */
#define MU_POSE_BYTES 96u

/* Additional rigid attachments use 48 bytes each, then GX padding. */
static inline unsigned mu_pose_stride(unsigned extra)
{
    return MU_POSE_BYTES + ((48 * extra + 31) & ~31u);
}

/* A 32-byte header, then material batches aligned for GX texture loads.
 * Each primitive consists of a type/count and 16-byte vertices (XYZ in
 * 1/32, ST in 1/1024, two reserved bytes and RGBA). */
static inline int mu_mesh_valid(const unsigned char* p, unsigned size)
{
    unsigned at = 32, batches = 0, vertices = 0, sprites = 0;
    if (size < 32 || p[4] > 1 || size > 1024 * 1024 || mu_mesh_word(p) != size) return 0;
    while (at < size) {
        if (++batches > 128 || size - at < 32) return 0;
        unsigned side = mu_mesh_word(p + at), bytes = mu_mesh_word(p + at + 4);
        if (side && (side < 4 || side > 128 || (side & (side - 1)))) return 0;
        unsigned frames = p[at + 9];
        unsigned extra = p[at+8];
        if (extra > 9 || frames > 8 || (frames && !side)) return 0;
        unsigned flags = p[at + 11], wrap = p[at + 12];
        if (p[at+15] > 2 || (p[at+15] == 1 && (flags || frames || p[at+8])) ||
            (p[at+15] == 2 && (!side || !(flags & 1) || (flags & 16)))) return 0;
        if (p[at+14]) {
            if (p[at+14] > 4 || flags || !frames) return 0;
            if (p[at+14] >= 3 && (wrap < 4 || wrap > 128 || (wrap & (wrap-1)))) return 0;
            for (unsigned i = 0; i < 16; ++i)
                if (p[at+16+i] >= frames) return 0;
        }
        if ((p[43] ^ flags) & 1 || p[at+13] > 3) return 0;
        if (flags & 1) {
            unsigned poses = p[at + 10] + 1, stride = mu_pose_stride(extra);
            if (p[at+16] && (p[at+16] & 0xc0) != 0x80) return 0;
            if (flags > 31 || (wrap & 3) > 2 || (wrap >> 2) > 2 ||
                (extra && ((flags & 16) || p[at+15])) || poses * stride > size - at - 32) return 0;
            for (unsigned i = 0; i < poses; ++i) {
                const unsigned char* s = p + at + 32 + i * stride;
                if (flags & 16) {
                    sprites = 1;
                    unsigned first = mu_mesh_word(s+80), count = mu_mesh_word(s+84);
                    if ((poses & 1) || first > 32768 || count > 32768 || first % 3 || count % 3 ||
                        (s[77] && !count) || 4 + (first+count)*16 > bytes) return 0;
                }
                if (s[79] > 1 || (!(flags & 16) && (s[80] > 1 || s[81] > 1))) return 0;
                if (s[76] >= (frames ? frames : 1) || s[77] > 1) return 0;
                for (unsigned k = 0; k < 72; k += 4)
                    if (mu_mesh_word(s+k) + 0x10000000u > 0x20000000u) return 0;
                for (unsigned k = 0; k < extra*48; k += 4)
                    if (mu_mesh_word(s+MU_POSE_BYTES+k) + 0x10000000u > 0x20000000u) return 0;
            }
            at += poses * stride;
        } else if (extra > 1 || flags || (wrap && p[at+14] < 3) || p[at + 10]) return 0;
        else if (p[at+14] >= 3) at += 4 * wrap * wrap;
        at += 32 + 4 * side * side * (frames ? frames : 1);
        if (at > size || bytes > size - at || !bytes) return 0;
        unsigned end = at + bytes;
        if (end - at < 4) return 0;
        unsigned cmd = mu_mesh_word(p + at), n = cmd & 65535;
        if ((cmd >> 16) != 0x90 || n < 3 || n % 3 || bytes != 4 + n * 16 ||
            (vertices += n) > 32768) return 0;
        if ((flags & 1) && extra) {
            for (unsigned i = 0; i < n; ++i) {
                unsigned index = p[at+4+i*16+10];
                if (index % 3 || index > 3*extra) return 0;
            }
        }
        at = end;
        at = (at + 31) & ~31u;
    }
    return at == size && sprites == p[4];
}
#endif
