// SPDX-License-Identifier: GPL-2.0-only
/* Passive FM-DX Spectrum Graph scan -> RustyRig RF spectrum row.
 * The upstream plugin performs a tuner sweep; NEVER request or initiate one.
 * Its sd field is a comma-separated list of kHz=signal pairs, not live IQ. */
#ifndef RRBRIDGE_FMDX_SWEEP_H
#define RRBRIDGE_FMDX_SWEEP_H
#include <rrbridge/spectrum.row.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <math.h>
#include <ctype.h>

#define RR_FMDX_SWEEP_MAX_POINTS 4096u
#define RR_FMDX_SWEEP_MAX_TEXT (128u * 1024u)

/* The optional plugin can scan LW/MW/SW and OIRT with supported hardware;
 * do not enforce the FM-only tuning range on its separately acquired data. */
/* Resample a completed, strictly increasing RF sweep. Relative signal
 * levels are visualization only, not calibrated dBm or dBFS. */
static inline bool rr_fmdx_sweep_row(const char *csv, rr_bridge_spectrum_row *out) {
   if (!csv || !out || strlen(csv) > RR_FMDX_SWEEP_MAX_TEXT) return false;
   uint64_t frequency[RR_FMDX_SWEEP_MAX_POINTS];
   double strength[RR_FMDX_SWEEP_MAX_POINTS];
   size_t count = 0;
   double lo = 0., hi = 0.;
   const char *p = csv;
   while (*p) {
      while (isspace((unsigned char)*p)) p++;
      if (!*p) break; /* Upstream sometimes ends in ', '. */
      if (count == RR_FMDX_SWEEP_MAX_POINTS || !isdigit((unsigned char)*p)) return false;
      char *end = NULL;
      errno = 0;
      unsigned long long khz = strtoull(p, &end, 10);
      if (errno || end == p || khz < 1u || khz > 110000u || *end != '=') return false;
      p = end + 1;
      errno = 0;
      double level = strtod(p, &end);
      if (errno || end == p || !isfinite(level) || level < -200. || level > 500.) return false;
      p = end;
      if (count && khz * 1000u <= frequency[count - 1]) return false;
      frequency[count] = khz * UINT64_C(1000);
      strength[count] = level;
      if (!count || level < lo) lo = level;
      if (!count || level > hi) hi = level;
      count++;
      while (isspace((unsigned char)*p)) p++;
      if (!*p) break;
      if (*p++ != ',') return false;
   }
   if (count < 2 || frequency[count - 1] - frequency[0] < 1000u) return false;
   rr_bridge_spectrum_row row = {
      .magic = RR_BRIDGE_SPECTRUM_MAGIC, .version = 1,
      .bins = RR_BRIDGE_SPECTRUM_BINS,
      .low_hz = frequency[0], .high_hz = frequency[count - 1]
   };
   /* Stabilize the relative scale when levels are nearly identical. */
   const double floor_level = lo - 5.;
   const double scale = 245. / ((hi - lo) + 10.);
   size_t j = 0;
   for (unsigned i = 0; i < RR_BRIDGE_SPECTRUM_BINS; i++) {
      uint64_t hz = row.low_hz + (row.high_hz - row.low_hz) * i /
                      (RR_BRIDGE_SPECTRUM_BINS - 1u);
      while (j + 2 < count && frequency[j + 1] < hz) j++;
      double portion = (double)(hz - frequency[j]) /
                       (double)(frequency[j + 1] - frequency[j]);
      double level = strength[j] + (strength[j + 1] - strength[j]) * portion;
      double value = (level - floor_level) * scale;
      if (value < 0.) value = 0.;
      if (value > 255.) value = 255.;
      row.power[i] = (uint8_t)(value + .5);
   }
   if (!rr_bridge_spectrum_valid(&row)) return false;
   *out = row;
   return true;
}
#endif
