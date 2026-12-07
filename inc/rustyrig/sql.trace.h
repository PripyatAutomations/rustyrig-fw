// SPDX-License-Identifier: GPL-2.0-only
#ifndef RUSTYRIG_SQL_TRACE_H
#define RUSTYRIG_SQL_TRACE_H
#include <glib.h>
#include <sqlite3.h>

/* Developer-only diagnostic: never expand bound parameters. SQL may embed
 * literal credentials without using an obvious password column name, so
 * conservatively mask ALL single-quoted SQL values, including escaped quotes
 * and BLOB literal bytes. Fixed-length masks do not disclose secret length.
 * This is best-effort redaction, NOT a security boundary: leave disabled in
 * production and never log sqlite3_expanded_sql(). */
static inline char *rr_sql_trace_safe_statement(sqlite3_stmt *stmt) {
   const char *sql = stmt ? sqlite3_sql(stmt) : NULL;
   if (!sql) return g_strdup("(SQL unavailable)");
   GString *out = g_string_sized_new(MIN(strlen(sql), (size_t)8192));
   for (const char *p = sql; *p && out->len < 8192;) {
      if (*p == '\'') {
         g_string_append(out, "'********'");
         p++;
         while (*p) {
            if (*p == '\'') {
               p++;
               if (*p == '\'') { p++; continue; }
               break;
            }
            p++;
         }
      } else {
         g_string_append_c(out, *p++);
      }
   }
   if (*sql && strlen(sql) > 8192) g_string_append(out, " [truncated]");
   return g_string_free(out, FALSE);
}
#endif
