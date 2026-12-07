// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <string.h>
#include <sqlite3.h>
#include <rustyrig/sql.trace.h>

int main(void) {
   sqlite3 *db = NULL;
   sqlite3_stmt *stmt = NULL;
   assert(sqlite3_open(":memory:", &db) == SQLITE_OK);
   const char *sql = "SELECT 'secret''value' AS password, ?1 AS ordinary, 'visible' AS other";
   assert(sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK);
   assert(sqlite3_bind_text(stmt, 1, "bound-password", -1, SQLITE_STATIC) == SQLITE_OK);
   char *safe = rr_sql_trace_safe_statement(stmt);
   assert(safe);
   assert(strstr(safe, "'********' AS password"));
   assert(strstr(safe, "?1 AS ordinary"));
   assert(strstr(safe, "'********' AS other"));
   assert(!strstr(safe, "secret"));
   assert(!strstr(safe, "visible"));
   assert(!strstr(safe, "bound-password"));
   g_free(safe);
   sqlite3_finalize(stmt);
   sqlite3_close(db);
   return 0;
}
