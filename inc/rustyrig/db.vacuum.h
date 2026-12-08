/* SPDX-License-Identifier: GPL-2.0-only */
/* Shared native client/server SQLite maintenance. No record expiration.
 * Runtime VACUUM uses a dedicated connection; scheduler state belongs to the
 * main/core thread. Only cancellation and completion cross worker threads. */
#ifndef RR_DB_VACUUM_H
#define RR_DB_VACUUM_H
#include <sqlite3.h>
#include <glib.h>
#include <stdbool.h>
#include <time.h>
#include <limits.h>
#include <stddef.h>
#include <string.h>
#include <librustyaxe/core.h>
#include <librustyaxe/util.time.h>

typedef struct {
   GThread *thread;
   gint cancel, done;
   gint64 next_check;
   char *path, *error;
   int interval, restarts;
   bool compacted;
} rr_db_vacuum_t;

/* The existing RustyAxe parser uses int arithmetic for individual terms.
 * Validate its input and bound the total before calling it; bare values
 * default to minutes, including zero (disable). */
static inline int rr_db_vacuum_interval(const char *key, const char *fallback) {
   const char *value = cfg_get(key);
   if (!value) value = fallback;
   for (unsigned attempt = 0; attempt < 2; attempt++, value = fallback) {
      const char *p = value;
      guint64 total = 0;
      bool valid = p && g_ascii_isdigit(*p);
      bool bare = false;
      while (valid && *p) {
         if (!g_ascii_isdigit(*p)) { valid = false; break; }
         guint64 n = 0;
         while (g_ascii_isdigit(*p)) {
            unsigned digit = *p++ - '0';
            if (n > (INT_MAX - digit) / 10u) { valid = false; break; }
            n = n * 10 + digit;
         }
         if (!valid) break;
         unsigned scale;
         switch (*p) {
            case 'd': scale = 86400; break;
            case 'h': scale = 3600; break;
            case 'm': scale = 60; break;
            case 's': scale = 1; break;
            case 0:
               /* Only a completely bare number may omit its unit. */
               bare = p - value == (ptrdiff_t)strspn(value, "0123456789");
               scale = 60;
               if (!bare) valid = false;
               break;
            default: valid = false; scale = 1; break;
         }
         if (!valid || n > (INT_MAX - total) / scale) { valid = false; break; }
         total += n * scale;
         if (*p) p++;
      }
      if (valid) {
         char *normalized = bare ? g_strconcat(value, "m", NULL) : g_strdup(value);
         int seconds = (int)dhms2time_t(normalized);
         g_free(normalized);
         return seconds;
      }
      if (!attempt) Log(LOG_WARN, "db.vacuum", "Invalid %s; using %s (d/h/m/s or bare minutes)", key, fallback);
   }
   return 0;
}

static inline bool rr_db_vacuum_schema(sqlite3 *db) {
   return sqlite3_exec(db,
       "CREATE TABLE IF NOT EXISTS rr_db_maintenance("
       "id INTEGER PRIMARY KEY CHECK(id=1),last_vacuum INTEGER NOT NULL DEFAULT 0,"
       "starts INTEGER NOT NULL DEFAULT 0);"
       "INSERT OR IGNORE INTO rr_db_maintenance(id) VALUES(1)", NULL, NULL, NULL) == SQLITE_OK;
}
static inline bool rr_db_vacuum_due(sqlite3 *db, int interval, int restarts, time_t now, bool *due) {
   *due = false;
   if (interval <= 0 && restarts <= 0) return true;
   sqlite3_stmt *q = NULL;
   bool ok = sqlite3_prepare_v2(db, "SELECT last_vacuum,starts FROM rr_db_maintenance WHERE id=1", -1, &q, NULL) == SQLITE_OK &&
      sqlite3_step(q) == SQLITE_ROW;
   if (ok) {
      sqlite3_int64 last = sqlite3_column_int64(q, 0), starts = sqlite3_column_int64(q, 1);
      *due = last <= 0 || (interval > 0 && (last > now || now - last >= interval)) ||
             (restarts > 0 && starts >= restarts);
   }
   sqlite3_finalize(q);
   return ok;
}
static inline bool rr_db_vacuum_mark(sqlite3 *db) {
   return rr_db_vacuum_schema(db) &&
       sqlite3_exec(db, "UPDATE rr_db_maintenance SET last_vacuum=CAST(strftime('%s','now') AS INTEGER),starts=0 WHERE id=1",
                    NULL, NULL, NULL) == SQLITE_OK;
}

static inline void rr_db_vacuum_startup(sqlite3 *db, int interval, int restarts, bool count_start) {
   if (!db) return;
   bool due = false;
   if (!rr_db_vacuum_schema(db) ||
       (count_start && sqlite3_exec(db, "UPDATE rr_db_maintenance SET starts=min(starts+1,2147483647) WHERE id=1", NULL, NULL, NULL) != SQLITE_OK) ||
       !rr_db_vacuum_due(db, interval, restarts, time(NULL), &due)) {
      Log(LOG_WARN, "db.vacuum", "Unable to initialize maintenance state: %s", sqlite3_errmsg(db));
      return;
   }
   if (due) {
      Log(LOG_INFO, "db.vacuum", "Startup database VACUUM due");
      if (sqlite3_exec(db, "VACUUM", NULL, NULL, NULL) == SQLITE_OK && rr_db_vacuum_mark(db))
         Log(LOG_INFO, "db.vacuum", "Startup database VACUUM completed");
      else
         Log(LOG_WARN, "db.vacuum", "Startup database VACUUM failed; will retry: %s", sqlite3_errmsg(db));
   }
}
static inline int rr_db_vacuum_progress(void *user) {
   rr_db_vacuum_t *v = user;
   return g_atomic_int_get(&v->cancel);
}
static inline gpointer rr_db_vacuum_worker(gpointer user) {
   rr_db_vacuum_t *v = user;
   sqlite3 *db = NULL;
   bool due = false;
   int rc = sqlite3_open_v2(v->path, &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX, NULL);
   if (rc == SQLITE_OK) {
      sqlite3_busy_timeout(db, 50);
      sqlite3_progress_handler(db, 1000, rr_db_vacuum_progress, v);
      if (!rr_db_vacuum_due(db, v->interval, v->restarts, time(NULL), &due))
         v->error = g_strdup(sqlite3_errmsg(db));
      else if (due && !g_atomic_int_get(&v->cancel)) {
         rc = sqlite3_exec(db, "VACUUM", NULL, NULL, NULL);
         /* Once VACUUM committed, record success even if shutdown arrived. */
         sqlite3_progress_handler(db, 0, NULL, NULL);
         if (rc == SQLITE_OK && rr_db_vacuum_mark(db))
            v->compacted = true;
         else
            v->error = g_strdup(sqlite3_errmsg(db));
      }
   } else v->error = g_strdup(db ? sqlite3_errmsg(db) : "cannot open database");
   if (db) sqlite3_close(db);
   g_atomic_int_set(&v->done, 1);
   return NULL;
}
static inline void rr_db_vacuum_join(rr_db_vacuum_t *v) {
   if (!v->thread) return;
   g_thread_join(v->thread);
   v->thread = NULL;
   if (v->compacted) Log(LOG_INFO, "db.vacuum", "Scheduled database VACUUM completed");
   else if (v->error && !g_atomic_int_get(&v->cancel))
      Log(LOG_WARN, "db.vacuum", "Scheduled database VACUUM deferred/failed; will retry: %s", v->error);
   g_clear_pointer(&v->error, g_free);
   g_clear_pointer(&v->path, g_free);
   v->compacted = false;
}
static inline void rr_db_vacuum_stop(rr_db_vacuum_t *v) {
   if (v->thread) {
      g_atomic_int_set(&v->cancel, 1);
      rr_db_vacuum_join(v);
   }
}
/* Check at most once per minute (shorter configured intervals are respected).
 * Busy or interrupted VACUUM never resets the durable due state. */
static inline void rr_db_vacuum_poll(rr_db_vacuum_t *v, sqlite3 *db, int interval, int restarts, bool allowed) {
   if (v->thread) {
      if (!allowed || (!interval && !restarts)) g_atomic_int_set(&v->cancel, 1);
      if (g_atomic_int_get(&v->done)) rr_db_vacuum_join(v);
      return;
   }
   if (!db || !allowed || (interval <= 0 && restarts <= 0)) return;
   gint64 mono = g_get_monotonic_time();
   if (mono < v->next_check) return;
   v->next_check = mono + (gint64)(interval > 0 ? MIN(interval, 60) : 60) * G_USEC_PER_SEC;
   bool due = false;
   if (!sqlite3_get_autocommit(db)) return;
   if (!rr_db_vacuum_due(db, interval, restarts, time(NULL), &due)) {
      /* Also recover if a legacy backup replaced the maintenance table. */
      if (!rr_db_vacuum_schema(db)) return;
      if (!rr_db_vacuum_due(db, interval, restarts, time(NULL), &due)) return;
   }
   if (!due) return;
   const char *path = sqlite3_db_filename(db, "main");
   if (!path || !*path) return;
   v->path = g_strdup(path);
   v->interval = interval;
   v->restarts = restarts;
   g_atomic_int_set(&v->cancel, 0);
   g_atomic_int_set(&v->done, 0);
   GError *error = NULL;
   v->thread = g_thread_try_new("db-vacuum", rr_db_vacuum_worker, v, &error);
   if (!v->thread) {
      Log(LOG_WARN, "db.vacuum", "Unable to start maintenance worker: %s", error ? error->message : "unknown error");
      g_clear_error(&error);
      g_clear_pointer(&v->path, g_free);
   } else Log(LOG_INFO, "db.vacuum", "Scheduled database VACUUM started");
}
#endif
