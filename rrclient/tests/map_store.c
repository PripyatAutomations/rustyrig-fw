// SPDX-License-Identifier: GPL-2.0-only
#include <rrclient/map.store.h>
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <string.h>
static int count(sqlite3 *db, const char *sql) {
   sqlite3_stmt *q = NULL;
   assert(sqlite3_prepare_v2(db, sql, -1, &q, NULL) == SQLITE_OK);
   assert(sqlite3_step(q) == SQLITE_ROW);
   int n = sqlite3_column_int(q, 0);
   sqlite3_finalize(q);
   return n;
}
int main(int argc, char **argv) {
   assert(argc == 2);
   rr_map_bounds_t a;
   assert(rr_map_grid_bounds("FN31", &a));
   assert(fabs(a.west - (-74.)) < 1e-9 && fabs(a.south - 41.) < 1e-9);
   assert(fabs(a.east - (-72.)) < 1e-9 && fabs(a.north - 42.) < 1e-9);
   assert(rr_map_grid_bounds("FN31pr", &a));
   assert(a.lat > 41 && a.lat < 42);
   assert(!rr_map_grid_bounds("ZZ99", &a));
   assert(!rr_map_grid_bounds("FN3", &a));
   assert(!rr_map_grid_bounds("FN31p!", &a));
   rr_map_grid_place_t named = {0};
   assert(!rr_map_grid_place_lookup("INVALID", &named));
   assert(!named.country[0] && !named.region[0] && !named.place[0]);
   assert(rr_map_message_is_cq("CQ K1ABC FN31"));
   assert(rr_map_message_is_cq("cq dx K1ABC FN31"));
   assert(!rr_map_message_is_cq("K1ABC W1XYZ FN31"));
   assert(!rr_map_message_is_cq("KCQ1ABC FN31"));
   rr_map_aprs_position_t pos = {0};
   /* APRS position fixes are coordinates, not Maidenhead estimates. */
   assert(rr_map_aprs_position_parse("N0CALL-9>APRS,WIDE1-1:!4903.50N/07201.75W-Test", &pos));
   assert(!strcmp(pos.callsign, "N0CALL-9"));
   assert(fabs(pos.lat - (49. + 3.5 / 60.)) < 1e-8);
   assert(fabs(pos.lon - (-72. - 1.75 / 60.)) < 1e-8);
   assert(pos.symbol == '-' && pos.symbol_table == '/');
   assert(rr_map_aprs_position_parse("ch 0 K1ABC>APRS: =bad", &pos) == false);
   assert(rr_map_aprs_position_parse("K1ABC>APRS,WIDE2-1:@092345z3745.12N/12225.34W>Test", &pos));
   assert(fabs(pos.lat - (37. + 45.12 / 60.)) < 1e-8);
   assert(fabs(pos.lon - (-122. - 25.34 / 60.)) < 1e-8);
   /* Native compressed APRS position: four base91 digits per axis. */
   assert(rr_map_aprs_position_parse("K1ABC>APRS:!/:m(S;#2?>Test", &pos));
   assert(fabs(pos.lat - 38.8895) < 0.00001);
   assert(fabs(pos.lon - (-77.0352)) < 0.00001);
   assert(pos.symbol == '>');
   assert(!rr_map_aprs_position_parse("K1ABC>APRS:!9960.00N/07201.75W-Test", &pos));
   assert(!rr_map_aprs_position_parse("K1ABC>APRS:!4903.50N/18100.00W-Test", &pos));
   assert(!rr_map_aprs_position_parse("K1ABC>APRS:>Status report, no position", &pos));
   assert(!rr_map_aprs_position_parse("K1ABC>APRS:!4903.50X/07201.75W-Test", &pos));
   rr_map_store_t map = {0};
   assert(rr_map_store_open(&map, argv[1]));
   assert(map.map && map.spots && map.map != map.spots);
   assert(!rr_map_log_all_decodes(&map));
   rr_map_retention_t policy = {0};
   assert(rr_map_retention_get(&map, &policy));
   assert(policy.spots_days == 90 && policy.raw_days == 14);
   assert(policy.spots_max_rows == 50000 && policy.raw_max_rows == 25000);
   rr_map_retention_t invalid = policy;
   invalid.spots_days = 0;
   assert(!rr_map_retention_set(&map, &invalid));
   assert(!rr_map_decode_add(&map, "test", "ft8", 14074000, "CQ K1ABC FN31", 1733000000));
   assert(count(map.spots, "SELECT count(*) FROM raw_decodes") == 0);
   /* All decoded text appears in a bounded recent map feed by default,
    * without enabling optional full worker-output retention. */
   assert(rr_map_observation_add(&map, "rx0", "ft8", 14074000, "CQ K1ABC FN31", 1733000000, true, NULL));
   double measured_snr = -12.5;
   assert(rr_map_observation_add(&map, "rx0", "ft8", 14074000, "K1ABC W1XYZ -12", 1733000001, false, &measured_snr));
   assert(count(map.spots, "SELECT count(*) FROM observations") == 2);
   assert(count(map.spots, "SELECT count(*) FROM observations WHERE is_cq=1") == 1);
   assert(count(map.spots, "SELECT count(*) FROM observations WHERE is_cq=0") == 1);
   assert(count(map.spots, "SELECT count(*) FROM observations WHERE snr IS NULL") == 1);
   assert(count(map.spots, "SELECT count(*) FROM observations WHERE snr=-12.5") == 1);
   /* These are independent view filters, not destructive log options. */
   assert(count(map.spots, "SELECT count(*) FROM observations "
                           "WHERE is_cq=1 AND located=1") == 1);
   assert(count(map.spots, "SELECT count(*) FROM observations "
                           "WHERE is_cq=0 AND located=1") == 0);
   assert(count(map.spots, "SELECT count(*) FROM observations "
                           "WHERE is_cq=0 AND located=0") == 1);
   assert(rr_map_set_log_all_decodes(&map, true));
   assert(rr_map_log_all_decodes(&map));
   assert(rr_map_decode_add(&map, "test", "ft8", 14074000, "CQ K1ABC FN31", 1733000000));
   assert(count(map.spots, "SELECT count(*) FROM raw_decodes") == 1);
   assert(rr_map_set_log_all_decodes(&map, false));
   assert(rr_map_spot_add(&map, "server/ttyMODEM0", "ft8", "K1ABC", "FN31", 14074000, "CQ K1ABC FN31", 1733000000));
   assert(rr_map_spot_set_latest_snr(&map, -12.5));
   assert(count(map.spots, "SELECT count(*) FROM spots WHERE snr=-12.5") == 1);
   assert(!rr_map_spot_add(&map, "server", "ft8", "K1ABC", "NOT-A-GRID", 0, "", 1733000000));
   assert(rr_map_spot_add(&map, "server/ttyMODEM0", "ft8", "W1XYZ", "FN31", 14074000, "K1ABC W1XYZ FN31", 1733000030));
   assert(rr_map_aprs_position_add(&map, "rtl0", 144390000, "N0CALL-9>APRS,WIDE1-1:!4903.50N/07201.75W-Test", 1733000040));
   assert(!rr_map_aprs_position_add(&map, "rtl0", 144390000, "N0CALL-9>APRS:>Status-only", 1733000040));
   assert(count(map.spots, "SELECT count(*) FROM spots WHERE mode='aprs' AND grid=''") == 1);
   sqlite3_stmt *aprs_q = NULL;
   assert(sqlite3_prepare_v2(map.spots, "SELECT lat,lon,callsign FROM spots WHERE mode='aprs'", -1, &aprs_q, NULL) == SQLITE_OK);
   assert(sqlite3_step(aprs_q) == SQLITE_ROW);
   assert(fabs(sqlite3_column_double(aprs_q, 0) - (49. + 3.5 / 60.)) < 1e-8);
   assert(fabs(sqlite3_column_double(aprs_q, 1) - (-72. - 1.75 / 60.)) < 1e-8);
   assert(!strcmp((const char *)sqlite3_column_text(aprs_q, 2), "N0CALL-9"));
   sqlite3_finalize(aprs_q);
   assert(count(map.spots, "SELECT count(*) FROM spots") == 3);
   assert(count(map.spots, "SELECT count(*) FROM spots WHERE is_cq=1") == 1);
   assert(count(map.spots, "SELECT count(*) FROM spots WHERE is_cq=0") == 2);
   /* Age pruning is independent of the raw logging checkbox and
    * preserves recent grids + APRS fixes. */
   assert(rr_map_spot_add(&map, "old", "ft8", "N1OLD", "FN31", 7074000, "CQ N1OLD FN31", 1700000000));
   assert(sqlite3_exec(map.spots,
                       "INSERT INTO raw_decodes(received_at,source,engine,frequency_hz,message)"
                       " VALUES(1700000000,'old','ft8',7074000,'old decode')",
                       NULL, NULL, NULL) == SQLITE_OK);
   policy.spots_days = policy.raw_days = 1;
   policy.spots_max_rows = policy.raw_max_rows = 100;
   assert(rr_map_retention_set(&map, &policy));
   assert(rr_map_store_prune(&map, 1733000100));
   assert(count(map.spots, "SELECT count(*) FROM spots") == 3);
   assert(count(map.spots, "SELECT count(*) FROM raw_decodes") == 1);
   assert(count(map.spots, "SELECT count(*) FROM observations") == 2);
   assert(count(map.map, "SELECT count(*) FROM rr_map_layers") == 0);
   rr_map_store_close(&map);
   /* Neither located spots nor unlocated observations survive reopening. */
   char file[1100];
   snprintf(file, sizeof(file), "%s/spots.sqlite3", argv[1]);
   struct stat disk;
   assert(stat(file, &disk) != 0);
   assert(rr_map_store_open(&map, argv[1]));
   assert(count(map.spots, "SELECT count(*) FROM spots") == 0);
   assert(count(map.spots, "SELECT count(*) FROM observations") == 0);
   assert(count(map.spots, "SELECT count(*) FROM raw_decodes") == 0);
   assert(!rr_map_log_all_decodes(&map));
   rr_map_store_close(&map);
   /* Ignore old persistent spot data rather than resurrecting old spots. */
   sqlite3 *legacy = NULL;
   assert(sqlite3_open(file, &legacy) == SQLITE_OK);
   assert(sqlite3_exec(legacy,
                       "CREATE TABLE legacy_spots(note TEXT);"
                       "INSERT INTO legacy_spots VALUES('old session');",
                       NULL, NULL, NULL) == SQLITE_OK);
   sqlite3_close(legacy);
   assert(rr_map_store_open(&map, argv[1]));
   assert(count(map.spots, "SELECT count(*) FROM spots") == 0);
   assert(count(map.spots, "SELECT count(*) FROM observations") == 0);
   assert(count(map.spots, "SELECT count(*) FROM raw_decodes") == 0);
   rr_map_store_close(&map);
   /* Retention caps still bound each session. */
   assert(rr_map_store_open(&map, argv[1]));
   /* Count cap keeps the most recent rows, not the first inserted ones. */
   assert(sqlite3_exec(map.spots,
                       "WITH RECURSIVE n(x) AS (SELECT 1 UNION ALL SELECT x+1 FROM n WHERE x<125) "
                       "INSERT INTO raw_decodes(received_at,source,engine,frequency_hz,message)"
                       " SELECT 1733000000+x,'test','aprs',144390000,'packet' FROM n",
                       NULL, NULL, NULL) == SQLITE_OK);
   policy.spots_days = policy.raw_days = 1;
   policy.spots_max_rows = policy.raw_max_rows = 100;
   assert(rr_map_retention_set(&map, &policy));
   assert(rr_map_store_prune(&map, 1733000300));
   assert(count(map.spots, "SELECT count(*) FROM raw_decodes") == 100);
   rr_map_store_close(&map);
   puts("PASS: offline Maidenhead/APRS coordinates, session isolation and row caps");
   return 0;
}
