// SPDX-License-Identifier: GPL-2.0-only
#ifndef RR_MODEMS_HELL_PROTOCOL_H
#define RR_MODEMS_HELL_PROTOCOL_H

/* Shared on-air framing for receive now and a future, independently
 * authorized transmit encoder. This file contains no TX control, DSP
 * process spawning, CAT, rig access or PTT functionality.
 *
 * Feld Hell's logical dot clock is 122.5 elements/s. Each of the seven
 * columns in a glyph comprises seven timed elements; on-air order is
 * BOTTOM to TOP, then next column LEFT to RIGHT. The visible 7x14
 * ribbon doubles each logical row vertically when printed.
 *
 * There is no start bit, character framing, FEC or OCR. Reuse this exact
 * scan mapping when eventually emitting dot waveforms from glyphs.
 */
#define RR_HELL_BAUD 122.5
#define RR_HELL_ROWS 7u
#define RR_HELL_GLYPH_COLUMNS 7u
#define RR_HELL_PRINT_ROWS (RR_HELL_ROWS * 2u)
#define RR_HELL_PAGE_COLUMNS 700u
#define RR_HELL_DEFAULT_AUDIO_HZ 980u

static inline unsigned rr_hell_raster_row(unsigned scan_row) {
   return RR_HELL_ROWS - 1u - scan_row;
}
static inline unsigned rr_hell_scan_row(unsigned raster_row) {
   return RR_HELL_ROWS - 1u - raster_row;
}
static inline unsigned rr_hell_glyph_element(unsigned column, unsigned scan_row) {
   return column * RR_HELL_ROWS + scan_row;
}
#endif
