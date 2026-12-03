// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_MAP_STORE_H
#define RRCLIENT_MAP_STORE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sqlite3.h>

/* Separate, optional map geometry and station-spot stores. No writes to
 * the user's client.db; callers own the returned connections. */
typedef struct {
   sqlite3 *map;
   sqlite3 *spots;
   bool spatialite;
} rr_map_store_t;
bool rr_map_store_open(rr_map_store_t *store, const char *directory);
void rr_map_store_close(rr_map_store_t *store);

/* Maidenhead locator center and enclosing rectangle, geographic degrees.
 * 2/4/6/8-character precision; never an exact station location. */
typedef struct {
   double west,south,east,north,lat,lon;
} rr_map_bounds_t;
bool rr_map_grid_bounds(const char *grid, rr_map_bounds_t *out);

/* Optional offline geographical names for an approximate Maidenhead area.
 * Country/region require full-grid polygon containment; locality is the
 * nearest populated place to the grid center, with approximate distance. */
typedef struct {
   char place[128],region[128],country[128];
   double place_distance_km;
} rr_map_grid_place_t;
bool rr_map_grid_place_lookup(const char *grid,rr_map_grid_place_t *out);


/* Only spots explicitly located by a decoder's Maidenhead exchange are
 * persisted by default. Raw decode logging is opt-in, not an implicit side
 * effect of opening the map. */
/* Returns true only for a standalone CQ token, not substrings of callsigns. */
bool rr_map_message_is_cq(const char *message);
bool rr_map_spot_add(rr_map_store_t *store, const char *source,
   const char *mode, const char *callsign, const char *grid,
   uint64_t frequency_hz, const char *message, int64_t timestamp);
/* Parse an uncompressed APRS AX.25 position report from a Dire Wolf
 * text line (CALL>APRS,...:!DDMM.hhN/DDDMM.hhWsymbol). This is an actual
 * reported coordinate, unlike an approximate Maidenhead cell center.
 * Rejects malformed fields, ambiguous positions and non-position packets. */
typedef struct {
   char callsign[33];
   double lat,lon;
   char symbol_table,symbol;
} rr_map_aprs_position_t;
bool rr_map_aprs_position_parse(const char *line,rr_map_aprs_position_t *out);
/* Location is stored with an empty grid, keeping existing grid-based spots
 * intact and retaining source/frequency/decoded packet provenance. */
bool rr_map_aprs_position_add(rr_map_store_t *store,const char *source,
   uint64_t frequency_hz,const char *message,int64_t timestamp);

/* Retention bounds are intentionally separate from raw logging opt-in.
 * Maintenance uses a dedicated SQLite connection when run by GTK. */
typedef struct {
   unsigned spots_days,raw_days,spots_max_rows,raw_max_rows;
} rr_map_retention_t;
bool rr_map_retention_get(rr_map_store_t *store,rr_map_retention_t *out);
bool rr_map_retention_set(rr_map_store_t *store,const rr_map_retention_t *value);
bool rr_map_store_prune(rr_map_store_t *store,int64_t now);
bool rr_map_store_maintain_at(const char *directory,int64_t now);
bool rr_map_log_all_decodes(rr_map_store_t *store);
bool rr_map_set_log_all_decodes(rr_map_store_t *store, bool enabled);
bool rr_map_decode_add(rr_map_store_t *store,const char *source,
   const char *engine,uint64_t frequency_hz,const char *message,int64_t timestamp);
/* Small, bounded recent-decode feed; always records successful decoded text,
 * whether geographically located or not. Independent of raw logging opt-in.
 * snr is NULL when the decoder has not measured actual SNR. */
bool rr_map_spot_set_latest_snr(rr_map_store_t *store,double snr);
bool rr_map_observation_add(rr_map_store_t *store,const char *source,
   const char *engine,uint64_t frequency_hz,const char *message,
   int64_t timestamp,bool located,const double *snr);
#endif
