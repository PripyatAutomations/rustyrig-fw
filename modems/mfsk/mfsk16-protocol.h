// SPDX-License-Identifier: GPL-2.0-only
#ifndef RR_MFSK16_PROTOCOL_H
#define RR_MFSK16_PROTOCOL_H
#include <stdint.h>
#include <stddef.h>

/* MFSK16 interoperable on-air parameters (IZ8BLY/standard MFSK Varicode).
 * Protocol constants only, no fldigi source code or external library.
 * Default: 16 tones, 15.625 Bd, 15.625 Hz spacing; convolutional
 * K=7 rate 1/2, polynomials 0x6d/0x4f; 4-bit x depth-10 interleaver.
 * Receiver uses FD4 16/44.1/48k audio. Future TX can reuse these
 * constants / codewords without needing permission to key the radio.
 */
#define RR_MFSK16_TONES 16u
#define RR_MFSK16_BAUD 15.625
#define RR_MFSK16_SPACING 15.625
#define RR_MFSK16_CENTER_HZ 1500u
#define RR_MFSK16_CONV_K 7u
#define RR_MFSK16_POLY1 0x6du
#define RR_MFSK16_POLY2 0x4fu
#define RR_MFSK16_INTERLEAVE_DEPTH 10u
#define RR_MFSK16_SYMBOL_BITS 4u

static inline unsigned rr_mfsk_gray_encode(unsigned n) {
   n &= 15u;
   return (n ^ (n >> 1)) & 15u;
}
static inline unsigned rr_mfsk_gray_decode(unsigned g) {
   g &= 15u;
   g ^= g >> 1;
   g ^= g >> 2;
   return g & 15u;
}
static inline unsigned rr_mfsk_parity(unsigned x) {
   x ^= x >> 4;
   x ^= x >> 2;
   x ^= x >> 1;
   return x & 1u;
}
typedef struct {
   uint16_t bits;
   uint8_t length;
} rr_mfsk_varicode_t;
/* Official MFSK Varicode octet -> codeword bits, MSB first, including
 * two trailing zero bits. ASCII 0..127. No invented ASCII framing:
 * decoder recognizes codeword boundary by a subsequent 001 transition.
 * Character values above ASCII 127 are not emitted by this worker.
 */
static const rr_mfsk_varicode_t rr_mfsk_codes[128] = {
   {0x75c, 11}, {0x760, 11}, {0x768, 11}, {0x76c, 11}, {0x770, 11}, {0x774, 11}, {0x778, 11}, {0x77c, 11}, {0xa8, 8},   {0x780, 11}, {0x7a0, 11}, {0x7a8, 11},
   {0x7ac, 11}, {0xac, 8},   {0x7b0, 11}, {0x7b4, 11}, {0x7b8, 11}, {0x7bc, 11}, {0x7c0, 11}, {0x7d0, 11}, {0x7d4, 11}, {0x7d8, 11}, {0x7dc, 11}, {0x7e0, 11},
   {0x7e8, 11}, {0x7ec, 11}, {0x7f0, 11}, {0x7f4, 11}, {0x7f8, 11}, {0x7fc, 11}, {0x800, 12}, {0xa00, 12}, {0x4, 3},    {0x1c0, 9},  {0x1fc, 9},  {0x2d8, 10},
   {0x2a8, 10}, {0x2a0, 10}, {0x200, 10}, {0x1bc, 9},  {0x1f4, 9},  {0x1f0, 9},  {0x2b4, 10}, {0x1e0, 9},  {0xa0, 8},   {0x1d8, 9},  {0x1d4, 9},  {0x1e8, 9},
   {0xe0, 8},   {0xf0, 8},   {0x140, 9},  {0x154, 9},  {0x174, 9},  {0x160, 9},  {0x16c, 9},  {0x1a0, 9},  {0x180, 9},  {0x1ac, 9},  {0x1ec, 9},  {0x1f8, 9},
   {0x2c0, 10}, {0x1dc, 9},  {0x2bc, 10}, {0x1d0, 9},  {0x280, 10}, {0xbc, 8},   {0x100, 9},  {0xd4, 8},   {0xdc, 8},   {0xb8, 8},   {0xf8, 8},   {0x150, 9},
   {0x158, 9},  {0xc0, 8},   {0x1b4, 9},  {0x17c, 9},  {0xf4, 8},   {0xe8, 8},   {0xfc, 8},   {0xd0, 8},   {0xec, 8},   {0x1b0, 9},  {0xd8, 8},   {0xb4, 8},
   {0xb0, 8},   {0x15c, 9},  {0x1a8, 9},  {0x168, 9},  {0x170, 9},  {0x178, 9},  {0x1b8, 9},  {0x2e8, 10}, {0x2d0, 10}, {0x2ec, 10}, {0x2d4, 10}, {0x2b0, 10},
   {0x2ac, 10}, {0x14, 5},   {0x60, 7},   {0x38, 6},   {0x34, 6},   {0x8, 4},    {0x50, 7},   {0x58, 7},   {0x30, 6},   {0x18, 5},   {0x80, 8},   {0x70, 7},
   {0x2c, 6},   {0x40, 7},   {0x1c, 5},   {0x10, 5},   {0x54, 7},   {0x78, 7},   {0x20, 6},   {0x28, 6},   {0xc, 4},    {0x3c, 6},   {0x6c, 7},   {0x68, 7},
   {0x74, 7},   {0x5c, 7},   {0x7c, 7},   {0x2dc, 10}, {0x2b8, 10}, {0x2e0, 10}, {0x2f0, 10}, {0xa80, 12},
};
static inline int rr_mfsk_varidec(unsigned bits) {
   for (unsigned i = 32; i < 127u; i++) {
      if (bits == rr_mfsk_codes[i].bits) {
         return (int)i;
      }
   }
   if (bits == rr_mfsk_codes[10].bits) {
      return 10; /* LF */
   }
   if (bits == rr_mfsk_codes[13].bits) {
      return 13; /* CR */
   }
   return -1;
}
#endif
