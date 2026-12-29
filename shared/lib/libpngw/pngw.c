// SPDX-License-Identifier: MIT
// Minimal PNG encoder: 8-bit RGB, filter 0, zlib stream made of stored DEFLATE blocks.
#include <lumen/pngw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t crc_table[256];

static void crc_init(void)
{
    for (uint32_t n = 0; n < 256; n++) {
        uint32_t c = n;
        for (int k = 0; k < 8; k++)
            c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crc_table[n] = c;
    }
}

static uint32_t crc_update(uint32_t crc, const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++)
        crc = crc_table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return crc;
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static int write_chunk(FILE *f, const char type[4], const uint8_t *data, size_t len)
{
    uint8_t hdr[8];
    put_be32(hdr, (uint32_t)len);
    memcpy(hdr + 4, type, 4);
    uint32_t crc = crc_update(0xFFFFFFFFu, (const uint8_t *)type, 4);
    crc = crc_update(crc, data, len) ^ 0xFFFFFFFFu;
    uint8_t tail[4];
    put_be32(tail, crc);
    return (fwrite(hdr, 1, 8, f) == 8 && (len == 0 || fwrite(data, 1, len, f) == len) &&
            fwrite(tail, 1, 4, f) == 4) ? 0 : -1;
}

int pngw_write_xrgb8888(const char *path, const uint32_t *pixels, uint32_t width, uint32_t height,
                        size_t stride_bytes)
{
    crc_init();
    const size_t row_len = 1 + (size_t)width * 3;
    const size_t raw_len = row_len * height;
    uint8_t *raw = malloc(raw_len);
    if (!raw)
        return -1;
    for (uint32_t y = 0; y < height; y++) {
        const uint32_t *src = (const uint32_t *)((const uint8_t *)pixels + y * stride_bytes);
        uint8_t *dst = raw + y * row_len;
        *dst++ = 0; // filter: none
        for (uint32_t x = 0; x < width; x++) {
            *dst++ = (uint8_t)(src[x] >> 16);
            *dst++ = (uint8_t)(src[x] >> 8);
            *dst++ = (uint8_t)src[x];
        }
    }

    // zlib: header, stored blocks of up to 65535 bytes, adler32
    const size_t nblocks = raw_len / 65535 + 1;
    const size_t z_len = 2 + raw_len + nblocks * 5 + 4;
    uint8_t *z = malloc(z_len);
    if (!z) {
        free(raw);
        return -1;
    }
    size_t zi = 0, pos = 0;
    z[zi++] = 0x78;
    z[zi++] = 0x01;
    do {
        size_t n = raw_len - pos > 65535 ? 65535 : raw_len - pos;
        z[zi++] = (pos + n == raw_len) ? 1 : 0; // BFINAL, BTYPE=00
        z[zi++] = (uint8_t)n;
        z[zi++] = (uint8_t)(n >> 8);
        z[zi++] = (uint8_t)~n;
        z[zi++] = (uint8_t)(~n >> 8);
        memcpy(z + zi, raw + pos, n);
        zi += n;
        pos += n;
    } while (pos < raw_len);
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < raw_len; i++) {
        a = (a + raw[i]) % 65521;
        b = (b + a) % 65521;
    }
    put_be32(z + zi, (b << 16) | a);
    zi += 4;

    uint8_t ihdr[13];
    put_be32(ihdr, width);
    put_be32(ihdr + 4, height);
    ihdr[8] = 8;  // bit depth
    ihdr[9] = 2;  // colour type: RGB
    ihdr[10] = 0; // compression
    ihdr[11] = 0; // filter
    ihdr[12] = 0; // interlace

    int rc = -1;
    FILE *f = fopen(path, "wb");
    if (f) {
        static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
        rc = (fwrite(sig, 1, 8, f) == 8 && write_chunk(f, "IHDR", ihdr, 13) == 0 &&
              write_chunk(f, "IDAT", z, zi) == 0 && write_chunk(f, "IEND", NULL, 0) == 0) ? 0 : -1;
        if (fclose(f) != 0)
            rc = -1;
    }
    free(raw);
    free(z);
    return rc;
}
