/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <stdio.h>
#include <rustyrig/db.vacuum.h>
time_t now;
extern dict *cfg;
defconfig_t defcfg[] = {{0}};

static void sql(sqlite3 *db, const char *query) {
   assert(sqlite3_exec(db, query, NULL, NULL, NULL) == SQLITE_OK);
}
static bool due(sqlite3 *db, int interval, int restarts, time_t at) {
   bool result;
   assert(rr_db_vacuum_due(db, interval, restarts, at, &result));
   return result;
}
int main(int argc, char **argv) {
   assert(argc == 2);
   now = time(NULL);
   cfg = dict_new();
   const struct { const char *value; int seconds; } cases[] = {
      {"6h",21600}, {"3h",10800}, {"180",10800}, {"1d2h30m15s",95415},
      {"0",0}, {"15s",15}, {"3h30",3600}, {"-1",3600}, {"999999999999d",3600}
   };
   for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
      dict_add(cfg, "test.interval", cases[i].value);
      assert(rr_db_vacuum_interval("test.interval", "1h") == cases[i].seconds);
   }
   sqlite3 *db = NULL;
   assert(sqlite3_open(argv[1], &db) == SQLITE_OK);
   sql(db, "CREATE TABLE payload(id INTEGER PRIMARY KEY, data TEXT); INSERT INTO payload VALUES(1,'keep me')");
   assert(rr_db_vacuum_schema(db));
   assert(due(db, 21600, 0, now));
   assert(!due(db, 0, 0, now));
   assert(rr_db_vacuum_mark(db));
   rr_db_vacuum_startup(db, 0, 3, true);
   rr_db_vacuum_startup(db, 0, 3, true);
   assert(!due(db, 0, 3, now));
   rr_db_vacuum_startup(db, 0, 3, true);
   assert(!due(db, 0, 1, now));
   sql(db, "UPDATE rr_db_maintenance SET last_vacuum=1000,starts=2");
   assert(!due(db, 10800, 3, 11799));
   assert(due(db, 10800, 3, 11800));
   assert(!due(db, 0, 3, 1001));
   sql(db, "UPDATE rr_db_maintenance SET starts=3");
   assert(due(db, 0, 3, 1001));
   sql(db, "BEGIN");
   rr_db_vacuum_startup(db, 0, 3, false);
   sql(db, "ROLLBACK");
   assert(due(db, 0, 3, 1001));
   rr_db_vacuum_startup(db, 0, 3, false);
   assert(!due(db, 0, 3, now));
   sql(db, "UPDATE rr_db_maintenance SET last_vacuum=1");
   rr_db_vacuum_t worker = {0};
   rr_db_vacuum_poll(&worker, db, 1, 0, false);
   assert(!worker.thread);
   rr_db_vacuum_poll(&worker, db, 1, 0, true);
   assert(worker.thread);
   rr_db_vacuum_join(&worker);
   assert(!due(db, 3600, 0, time(NULL)));
   sqlite3_stmt *q = NULL;
   assert(sqlite3_prepare_v2(db, "SELECT data FROM payload WHERE id=1", -1, &q, NULL) == SQLITE_OK);
   assert(sqlite3_step(q) == SQLITE_ROW && !strcmp((const char *)sqlite3_column_text(q,0),"keep me"));
   sqlite3_finalize(q);
   assert(sqlite3_close(db) == SQLITE_OK);
   dict_free(cfg);
   cfg = NULL;
   puts("PASS: duration parsing, time/restart thresholds, failure retry and runtime VACUUM preserve records");
   return 0;
}
