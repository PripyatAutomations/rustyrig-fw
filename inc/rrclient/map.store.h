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
bool rr_map_log_all_decodes(rr_map_store_t *store);
bool rr_map_set_log_all_decodes(rr_map_store_t *store, bool enabled);
bool rr_map_decode_add(rr_map_store_t *store,const char *source,
   const char *engine,uint64_t frequency_hz,const char *message,int64_t timestamp);
#endif
