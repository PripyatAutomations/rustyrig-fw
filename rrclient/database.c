//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
/* Persistent client settings and network database. SQL lives in sql/. */
#include <rrclient/database.h>
#include <rrclient/channel.presets.h>
#include <rustyrig/sql.trace.h>
#include <rustyrig/db.vacuum.h>
#include <sqlite3.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#include <librustyaxe/core.h>
extern dict *cfg;

static sqlite3 *client_db;
static rr_db_vacuum_t client_vacuum;
static GMutex client_vacuum_lock;
static int client_vacuum_interval, client_vacuum_restarts;
static int startup_schema_version = -1;
static bool startup_db_existed;
/* SQLite's profile callback fires after execution without requiring callers
 * to sprinkle stopwatches through hundreds of prepared statements. SQL
 * tracing is opt-in; literals are masked by default, and bindings never expanded. */
static int client_sql_profile(unsigned type, void *user, void *statement, void *duration) {
   (void)user;
   if (type == SQLITE_TRACE_STMT && statement) {
      if (cfg_get_bool("debug.db.show-sql", false)) {
         char *sql = rr_sql_trace_statement(statement, cfg_get_bool("debug.db.show-sql-unredacted", false));
         Log(LOG_INFO, "debug.db", "Client SQL: %s", sql);
         g_free(sql);
      }
      return 0;
   }
   if (type != SQLITE_TRACE_PROFILE || !statement || !duration) {
      return 0;
   }
   sqlite3_uint64 ns = *(sqlite3_uint64 *)duration;
   if (ns < 20000000) {
      return 0;
   }
   static gint64 last_report;
   gint64 now = g_get_monotonic_time();
   if (now - last_report < 250000) {
      return 0;
   }
   last_report = now;
   sqlite3_stmt *stmt = statement;
   const char *sql = sqlite3_sql(stmt);
   while (sql && g_ascii_isspace(*sql)) {
      sql++;
   }
   char verb[20] = {0};
   unsigned n = 0;
   while (sql && *sql && n < sizeof(verb) - 1 && g_ascii_isalpha(*sql)) {
      verb[n++] = g_ascii_toupper(*sql++);
   }
   Log(LOG_WARN, "profile.db", "Slow client DB statement duration_ms=%" G_GUINT64_FORMAT " operation=%s readonly=%s busy_ms=2000 (SQL and parameters omitted)",
       (guint64)(ns / 1000000), n ? verb : "OTHER", sqlite3_stmt_readonly(stmt) ? "yes" : "no");
   return 0;
}

static int database_schema_version(void) {
   sqlite3_stmt *stmt = NULL;
   int version = -1;

   if (sqlite3_prepare_v2(client_db, "PRAGMA user_version", -1, &stmt, NULL) == SQLITE_OK && sqlite3_step(stmt) == SQLITE_ROW) {
      version = sqlite3_column_int(stmt, 0);
   }
   sqlite3_finalize(stmt);
   return version;
}

/* Called after the frontend logger is ready, including on initialization failure. */
void rrclient_database_log_startup(void) {
   if (startup_schema_version >= 0 && startup_schema_version < RRCLIENT_DB_SCHEMA_VERSION && startup_db_existed) {
      Log(LOG_WARN, "db.schema", "Existing client database schema version %d (expected %d): %s", startup_schema_version, RRCLIENT_DB_SCHEMA_VERSION,
          client_db ? "migration succeeded" : "migration failed; saved settings unavailable");
   }

   if (!client_db) {
      Log(LOG_WARN, "db.schema",
          "Client database initialization failed (initial schema version %d, expected %d); saved profiles and settings unavailable. Check startup diagnostics "
          "and SQL template.",
          startup_schema_version, RRCLIENT_DB_SCHEMA_VERSION);
   }
}
static bool backup_imported;
bool rrclient_database_restart_required(void) {
   return backup_imported;
}

/* Additive watchlist migration preserves existing exact rules. */
static bool watch_schema(void) {
   sqlite3_stmt *q = NULL;
   bool type = false, cq = false, comment = false;
   if (sqlite3_prepare_v2(client_db, "PRAGMA table_info(watched_calls)", -1, &q, NULL) != SQLITE_OK) {
      return false;
   }
   while (sqlite3_step(q) == SQLITE_ROW) {
      const char *name = (const char *)sqlite3_column_text(q, 1);
      if (name && !strcmp(name, "match_type")) {
         type = true;
      }
      if (name && !strcmp(name, "cq_only")) {
         cq = true;
      }
      if (name && !strcmp(name, "comment")) {
         comment = true;
      }
   }
   sqlite3_finalize(q);
   if (!type && sqlite3_exec(client_db, "ALTER TABLE watched_calls ADD COLUMN match_type TEXT NOT NULL DEFAULT 'Exact'", NULL, NULL, NULL) != SQLITE_OK) {
      return false;
   }
   if (!cq && sqlite3_exec(client_db, "ALTER TABLE watched_calls ADD COLUMN cq_only INTEGER NOT NULL DEFAULT 0 CHECK(cq_only IN (0,1))", NULL, NULL, NULL) !=
                 SQLITE_OK) {
      return false;
   }
   if (!comment && sqlite3_exec(client_db, "ALTER TABLE watched_calls ADD COLUMN comment TEXT NOT NULL DEFAULT ''", NULL, NULL, NULL) != SQLITE_OK) {
      return false;
   }
   return true;
}

static bool window_state_schema(void) {
   if (!client_db) {
      return false;
   }

   /* Window state is an additive migration, independent of older installed SQL schema files. Session id advances once per successful DB open. */
   if (sqlite3_exec(client_db,
                    "CREATE TABLE IF NOT EXISTS audio_profiles ("
                    "name TEXT PRIMARY KEY COLLATE NOCASE, updated INTEGER NOT NULL);"
                    "CREATE TABLE IF NOT EXISTS audio_profile_routes ("
                    "profile TEXT NOT NULL REFERENCES audio_profiles(name) ON DELETE CASCADE,"
                    "stream_id TEXT NOT NULL, route TEXT NOT NULL,"
                    "PRIMARY KEY(profile,stream_id));"
                    "CREATE TABLE IF NOT EXISTS watched_calls ("
                    "id INTEGER PRIMARY KEY, callsign TEXT NOT NULL COLLATE NOCASE,"
                    "mode TEXT NOT NULL COLLATE NOCASE DEFAULT 'Any',"
                    "band TEXT NOT NULL COLLATE NOCASE DEFAULT 'Any',"
                    "auto_mark_worked INTEGER NOT NULL DEFAULT 0 CHECK(auto_mark_worked IN (0,1)),"
                    "worked INTEGER NOT NULL DEFAULT 0 CHECK(worked IN (0,1)),"
                    "UNIQUE(callsign,mode,band));"
                    "CREATE TABLE IF NOT EXISTS window_states ("
                    "id TEXT PRIMARY KEY, x INTEGER NOT NULL, y INTEGER NOT NULL,"
                    "width INTEGER NOT NULL, height INTEGER NOT NULL, zoom INTEGER NOT NULL,"
                    "opacity INTEGER NOT NULL DEFAULT 100,"
                    "rolled INTEGER NOT NULL, minimized INTEGER NOT NULL, pinned INTEGER NOT NULL,"
                    "hidden INTEGER NOT NULL DEFAULT 0,"
                    "flag_mask INTEGER NOT NULL DEFAULT 0,"
                    "flag_values INTEGER NOT NULL DEFAULT 0,"
                    "last_used INTEGER NOT NULL DEFAULT (strftime('%s','now')),"
                    "last_session INTEGER NOT NULL DEFAULT 0);"
                    "INSERT OR IGNORE INTO client_settings(key,value) VALUES('window.session','0');"
                    "UPDATE client_settings SET value=CAST(value AS INTEGER)+1 WHERE key='window.session';"
                    "DELETE FROM window_states WHERE last_session < "
                    "(SELECT CAST(value AS INTEGER)-5 FROM client_settings WHERE key='window.session');",
                    NULL, NULL, NULL) != SQLITE_OK) {
      fprintf(stderr, "Window-state table initialization failed: %s\n", sqlite3_errmsg(client_db));

      return false;
   }

   if (!watch_schema()) {
      return false;
   }
   if (sqlite3_exec(client_db,
                    "CREATE TABLE IF NOT EXISTS channel_presets("
                    "group_name TEXT NOT NULL COLLATE NOCASE,"
                    "slot INTEGER NOT NULL CHECK(slot BETWEEN 0 AND 99999),"
                    "name TEXT NOT NULL, frequency_hz INTEGER NOT NULL,"
                    "mode TEXT NOT NULL, bandwidth_hz INTEGER NOT NULL DEFAULT 0,"
                    "tx_power INTEGER NOT NULL DEFAULT 0, notes TEXT NOT NULL DEFAULT '',"
                    "PRIMARY KEY(group_name,slot));"
                    "CREATE TABLE IF NOT EXISTS channel_preset_groups("
                    "name TEXT PRIMARY KEY COLLATE NOCASE);",
                    NULL, NULL, NULL) != SQLITE_OK) {
      return false;
   }

   /* Existing client DBs predate opacity: migrate without resetting geometry. */
   sqlite3_stmt *columns = NULL;
   bool has_opacity = false, has_hidden = false;
   bool has_flag_mask = false, has_flag_values = false;

   if (sqlite3_prepare_v2(client_db, "PRAGMA table_info(window_states)", -1, &columns, NULL) != SQLITE_OK) {
      return false;
   }
   while (sqlite3_step(columns) == SQLITE_ROW) {
      const char *name = (const char *)sqlite3_column_text(columns, 1);

      if (name && !strcmp(name, "opacity")) {
         has_opacity = true;
      }
      if (name && !strcmp(name, "hidden")) {
         has_hidden = true;
      }
      if (name && !strcmp(name, "flag_mask")) {
         has_flag_mask = true;
      }
      if (name && !strcmp(name, "flag_values")) {
         has_flag_values = true;
      }
   }
   sqlite3_finalize(columns);

   if (!has_opacity && sqlite3_exec(client_db, "ALTER TABLE window_states ADD COLUMN opacity INTEGER NOT NULL DEFAULT 100", NULL, NULL, NULL) != SQLITE_OK) {
      return false;
   }
   if (!has_hidden && sqlite3_exec(client_db, "ALTER TABLE window_states ADD COLUMN hidden INTEGER NOT NULL DEFAULT 0", NULL, NULL, NULL) != SQLITE_OK) {
      return false;
   }
   if (!has_flag_mask && sqlite3_exec(client_db, "ALTER TABLE window_states ADD COLUMN flag_mask INTEGER NOT NULL DEFAULT 0", NULL, NULL, NULL) != SQLITE_OK) {
      return false;
   }
   if (!has_flag_values &&
       sqlite3_exec(client_db, "ALTER TABLE window_states ADD COLUMN flag_values INTEGER NOT NULL DEFAULT 0", NULL, NULL, NULL) != SQLITE_OK) {
      return false;
   }

   return true;
}

/* Standalone maintenance action. Run before rrclient_database_init() and before opening any frontend. This intentionally does not touch certificates, user
 * configuration files, receiver caches, or other application state. */
int rrclient_database_reset(void) {
   if (client_db) {
      fprintf(stderr, "--reset-db must run before opening the client database.\n");

      return EXIT_FAILURE;
   }

   gchar *dir = g_build_filename(g_get_user_state_dir(), "rustyrig", NULL);
   gchar *path = g_build_filename(dir, "client.db", NULL);
   g_free(dir);

   if (!path) {
      return EXIT_FAILURE;
   }

   struct stat st;

   if (g_lstat(path, &st) != 0) {
      int err = errno;

      if (err == ENOENT) {
         fprintf(stderr, "Database already absent: %s; nothing to reset.\n", path);
         g_free(path);

         return EXIT_SUCCESS;
      }
      fprintf(stderr, "Cannot inspect client database %s: %s\n", path, strerror(err));
      g_free(path);

      return EXIT_FAILURE;
   }

   if (!S_ISREG(st.st_mode)) {
      fprintf(stderr, "Refusing to reset non-regular client database %s\n", path);
      g_free(path);

      return EXIT_FAILURE;
   }

   FILE *tty = fopen("/dev/tty", "r+");

   if (!tty) {
      fprintf(stderr, "--reset-db requires an interactive terminal; no changes made.\n");
      g_free(path);

      return EXIT_FAILURE;
   }

   fprintf(tty,
           "\nDANGER: --reset-db\nTarget: %s\n"
           "Stop all rrclient instances and back up your data before continuing.\n"
           "This removes saved servers, networks, UI settings and configuration overrides.\n"
           "Enter exactly 'YES --reset-db' to proceed: ",
           path);
   fflush(tty);
   char answer[128];
   bool confirmed = fgets(answer, sizeof(answer), tty) != NULL;

   if (confirmed) {
      size_t len = strlen(answer);
      confirmed = len && answer[len - 1] == '\n';
      answer[strcspn(answer, "\r\n")] = '\0';
      confirmed = confirmed && !strcmp(answer, "YES --reset-db");
   }
   fclose(tty);

   if (!confirmed) {
      fprintf(stderr, "Cancelled; no changes made.\n");
      g_free(path);

      return EXIT_FAILURE;
   }

   /* Do not create a new database when the original disappeared. Opening READWRITE also fails closed for nonexistent DBs. */
   sqlite3 *db = NULL;

   if (sqlite3_open_v2(path, &db, SQLITE_OPEN_READWRITE, NULL) != SQLITE_OK) {
      fprintf(stderr, "Cannot open existing client database %s: %s\n", path, db ? sqlite3_errmsg(db) : "unknown error");

      if (db) {
         sqlite3_close(db);
      }
      g_free(path);

      return EXIT_FAILURE;
   }

   sqlite3_busy_timeout(db, 1000);
   bool ok = sqlite3_exec(db, "PRAGMA locking_mode=EXCLUSIVE;", NULL, NULL, NULL) == SQLITE_OK &&
             sqlite3_exec(db, "BEGIN EXCLUSIVE;", NULL, NULL, NULL) == SQLITE_OK && sqlite3_exec(db, "COMMIT;", NULL, NULL, NULL) == SQLITE_OK;

   /* sqlite3_exec(PRAGMA wal_checkpoint) may return OK even when its result reports SQLITE_BUSY. Use the checkpoint API and check the return code. */
   if (ok && sqlite3_wal_checkpoint_v2(db, NULL, SQLITE_CHECKPOINT_TRUNCATE, NULL, NULL) != SQLITE_OK) {
      ok = false;
   }

   if (!ok) {
      fprintf(stderr, "Cannot obtain exclusive client database access or checkpoint WAL: %s\n", sqlite3_errmsg(db));
   }

   if (sqlite3_close(db) != SQLITE_OK) {
      ok = false;
   }

   if (ok) {
      /* Recheck the inode to avoid replacing a path during confirmation. */
      struct stat current;

      if (g_lstat(path, &current) != 0 || !S_ISREG(current.st_mode) || st.st_dev != current.st_dev || st.st_ino != current.st_ino) {
         fprintf(stderr, "Client database changed during reset; aborting.\n");
         ok = false;
      }
   }

   if (ok) {
      gchar *wal = g_strconcat(path, "-wal", NULL);
      gchar *shm = g_strconcat(path, "-shm", NULL);
      gchar *journal = g_strconcat(path, "-journal", NULL);

      if (!wal || !shm || !journal) {
         ok = false;
      }

      if (ok && g_unlink(wal) != 0 && errno != ENOENT) {
         ok = false;
      }

      if (ok && g_unlink(shm) != 0 && errno != ENOENT) {
         ok = false;
      }

      if (ok && g_unlink(journal) != 0 && errno != ENOENT) {
         ok = false;
      }

      if (ok && g_unlink(path) != 0) {
         ok = false;
      }
      g_free(wal);
      g_free(shm);
      g_free(journal);
   }

   if (!ok) {
      fprintf(stderr, "Unable to reset client database %s: %s\n", path, strerror(errno));
   } else {
      fprintf(stderr, "Reset client database: %s\nThe next rrclient startup will create a fresh database.\n", path);
   }
   g_free(path);

   return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}

bool rrclient_database_init(void) {
   if (client_db) {
      return true;
   }
   gchar *dir = g_build_filename(g_get_user_state_dir(), "rustyrig", NULL);
   gchar *path = g_build_filename(dir, "client.db", NULL);
   startup_db_existed = g_file_test(path, G_FILE_TEST_EXISTS);
   bool ok = g_mkdir_with_parents(dir, 0700) == 0;

   if (ok) {
      ok = sqlite3_open_v2(path, &client_db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, NULL) == SQLITE_OK;
   }

   if (!ok) {
      fprintf(stderr, "Client database %s: %s\n", path, client_db ? sqlite3_errmsg(client_db) : "cannot create directory");
      goto fail;
   }
   g_chmod(path, 0600);
   sqlite3_busy_timeout(client_db, 2000);
   sqlite3_trace_v2(client_db, SQLITE_TRACE_STMT | SQLITE_TRACE_PROFILE, client_sql_profile, NULL);

   /* Migrates existing v4 databases without changing their user_version. */
   if (sqlite3_exec(client_db, "CREATE TABLE IF NOT EXISTS config_overrides (key TEXT PRIMARY KEY, value TEXT NOT NULL)", NULL, NULL, NULL) != SQLITE_OK) {
      goto fail;
   }

   if (sqlite3_exec(client_db, "PRAGMA foreign_keys=ON", NULL, NULL, NULL) != SQLITE_OK) {
      goto fail;
   }
   int version = database_schema_version();
   startup_schema_version = version;

   if (startup_db_existed && version >= 0 && version < RRCLIENT_DB_SCHEMA_VERSION) {
      fprintf(stderr, "WARNING: Existing client database schema version %d (expected %d); attempting migration.\n", version, RRCLIENT_DB_SCHEMA_VERSION);
   }

   if (version == 2 || version == 3 || version == RRCLIENT_DB_SCHEMA_VERSION) {
      if (sqlite3_exec(client_db,
                       "CREATE TABLE IF NOT EXISTS proxies (name TEXT PRIMARY KEY COLLATE NOCASE, url TEXT NOT NULL); CREATE TABLE IF NOT EXISTS themes (name "
                       "TEXT NOT NULL COLLATE NOCASE, property TEXT NOT NULL, value TEXT NOT NULL, PRIMARY KEY(name,property)); PRAGMA user_version=4",
                       NULL, NULL, NULL) != SQLITE_OK) {
         goto fail;
      }

      if (database_schema_version() != RRCLIENT_DB_SCHEMA_VERSION || !window_state_schema()) {
         goto fail;
      }
      g_free(path);
      g_free(dir);

      return true;
   }

   if (version != 0 && version != 1) {
      fprintf(stderr, "Unsupported client database schema version %d\n", version);
      goto fail;
   }
   /* Installed schema is preferred; source checkout works without make install. */
   const char *sources[] = {"/var/lib/rustyrig/sql/sqlite.client.sql", "sql/sqlite.client.sql"};
   gchar *sql = NULL;

   for (unsigned i = 0; i < G_N_ELEMENTS(sources) && !sql; i++) {
      g_file_get_contents(sources[i], &sql, NULL, NULL);
   }

   if (!sql) {
      fprintf(stderr, "Client SQL schema not found (sql/sqlite.client.sql)\n");
      goto fail;
   }
   char *error = NULL;
   ok = sqlite3_exec(client_db, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK && sqlite3_exec(client_db, sql, NULL, NULL, &error) == SQLITE_OK &&
        sqlite3_exec(client_db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;

   if (!ok) {
      sqlite3_exec(client_db, "ROLLBACK", NULL, NULL, NULL);
      fprintf(stderr, "Client SQL initialization failed: %s\n", error ? error : sqlite3_errmsg(client_db));
   }
   sqlite3_free(error);
   g_free(sql);

   if (!ok) {
      goto fail;
   }

   if (database_schema_version() != RRCLIENT_DB_SCHEMA_VERSION || !window_state_schema()) {
      goto fail;
   }
   g_free(path);
   g_free(dir);

   return true;
fail:

   fprintf(stderr, "WARNING: Client database initialization failed (initial schema version %d, expected %d); saved settings unavailable.\n",
           startup_schema_version, RRCLIENT_DB_SCHEMA_VERSION);
   if (client_db) {
      sqlite3_close(client_db);
   }
   client_db = NULL;
   g_free(path);
   g_free(dir);

   return false;
}

/* Export a consistent SQLite snapshot as SQL. Running the serialization against an in-memory backup keeps concurrent WAL writers out of the dump. */
char *rrclient_database_dump_sql(size_t *length) {
   if (length) {
      *length = 0;
   }

   if (!client_db) {
      return NULL;
   }
   sqlite3 *snapshot = NULL;

   if (sqlite3_open(":memory:", &snapshot) != SQLITE_OK) {
      if (snapshot) {
         sqlite3_close(snapshot);
      }

      return NULL;
   }
   sqlite3_backup *backup = sqlite3_backup_init(snapshot, "main", client_db, "main");

   if (!backup) {
      sqlite3_close(snapshot);

      return NULL;
   }
   int rc = sqlite3_backup_step(backup, -1);
   int finish = sqlite3_backup_finish(backup);

   if (rc != SQLITE_DONE || finish != SQLITE_OK) {
      sqlite3_close(snapshot);

      return NULL;
   }
   GString *out = g_string_new("BEGIN TRANSACTION;\n");
   sqlite3_stmt *schema = NULL;
   bool ok = sqlite3_prepare_v2(snapshot,
                                "SELECT type,name,sql FROM sqlite_master "
                                "WHERE name NOT LIKE 'sqlite_%' AND sql IS NOT NULL "
                                "ORDER BY CASE type WHEN 'table' THEN 0 ELSE 1 END,name",
                                -1, &schema, NULL) == SQLITE_OK;
   int schema_step = SQLITE_DONE;
   while (ok && (schema_step = sqlite3_step(schema)) == SQLITE_ROW) {
      const char *type = (const char *)sqlite3_column_text(schema, 0);
      const char *name = (const char *)sqlite3_column_text(schema, 1);
      const char *sql = (const char *)sqlite3_column_text(schema, 2);

      if (!type || !name || !sql) {
         ok = false;
         break;
      }
      g_string_append_printf(out, "%s;\n", sql);

      if (strcmp(type, "table")) {
         continue;
      }
      char *quoted = sqlite3_mprintf("\"%w\"", name);
      char *query = quoted ? sqlite3_mprintf("SELECT * FROM %s", quoted) : NULL;
      sqlite3_stmt *rows = NULL;

      if (!query || sqlite3_prepare_v2(snapshot, query, -1, &rows, NULL) != SQLITE_OK) {
         ok = false;
      }

      if (ok) {
         int step;
         while ((step = sqlite3_step(rows)) == SQLITE_ROW) {
            g_string_append_printf(out, "INSERT INTO %s VALUES(", quoted);
            int count = sqlite3_column_count(rows);

            for (int i = 0; i < count; i++) {
               if (i) {
                  g_string_append_c(out, ',');
               }

               switch (sqlite3_column_type(rows, i)) {
                  case SQLITE_NULL: {
                     g_string_append(out, "NULL");
                     break;
                  }
                  case SQLITE_INTEGER: {
                     g_string_append_printf(out, "%lld", (long long)sqlite3_column_int64(rows, i));
                     break;
                  }
                  case SQLITE_FLOAT: {
                     char *number = sqlite3_mprintf("%!.17g", sqlite3_column_double(rows, i));

                     if (!number) {
                        ok = false;
                     } else {
                        g_string_append(out, number);
                        sqlite3_free(number);
                     }
                     break;
                  }
                  case SQLITE_BLOB: {
                     const unsigned char *bytes = sqlite3_column_blob(rows, i);
                     int n = sqlite3_column_bytes(rows, i);
                     g_string_append(out, "X'");

                     for (int j = 0; j < n; j++) {
                        g_string_append_printf(out, "%02X", bytes[j]);
                     }

                     g_string_append_c(out, '\'');
                     break;
                  }
                  default: {
                     char *value = sqlite3_mprintf("%Q", sqlite3_column_text(rows, i));

                     if (!value) {
                        ok = false;
                     } else {
                        g_string_append(out, value);
                        sqlite3_free(value);
                     }
                     break;
                  }
               }
            }

            g_string_append(out, ");\n");

            if (!ok || out->len > 256u * 1024u * 1024u) {
               ok = false;
               break;
            }
         }

         if (step != SQLITE_DONE) {
            ok = false;
         }
      }
      sqlite3_finalize(rows);
      sqlite3_free(query);
      sqlite3_free(quoted);
   }

   if (schema_step != SQLITE_DONE) {
      ok = false;
   }
   sqlite3_finalize(schema);
   sqlite3_close(snapshot);

   if (!ok) {
      g_string_free(out, TRUE);

      return NULL;
   }
   /* Preserve the schema migration version across SQL restores. */
   sqlite3_stmt *version_stmt = NULL;
   int version = 0;

   if (sqlite3_prepare_v2(client_db, "PRAGMA user_version", -1, &version_stmt, NULL) == SQLITE_OK && sqlite3_step(version_stmt) == SQLITE_ROW) {
      version = sqlite3_column_int(version_stmt, 0);
   }
   sqlite3_finalize(version_stmt);
   g_string_append_printf(out, "PRAGMA user_version=%d;\n", version);
   g_string_append(out, "COMMIT;\n");

   if (length) {
      *length = out->len;
   }

   return g_string_free(out, FALSE);
}

/* SQL imports are executed only against a disposable in-memory database. Deny filesystem access and potentially dangerous SQL extensions. */
static int backup_sql_authorizer(void *user, int op, const char *a, const char *b, const char *db, const char *trigger) {
   (void)user;
   (void)a;
   (void)b;
   (void)db;
   (void)trigger;

   switch (op) {
      case SQLITE_CREATE_TABLE:
      case SQLITE_CREATE_INDEX:
      case SQLITE_CREATE_VIEW:
      case SQLITE_CREATE_TRIGGER:
      case SQLITE_INSERT:
      case SQLITE_SELECT:
      case SQLITE_READ:
      case SQLITE_TRANSACTION:
      case SQLITE_FUNCTION: {
         return SQLITE_OK;
      }
      case SQLITE_PRAGMA: {
         return a && !strcmp(a, "user_version") ? SQLITE_OK : SQLITE_DENY;
      }
      default: {
         return SQLITE_DENY;
      }
   }
}

bool rrclient_database_restore_sql(const char *sql, size_t length) {
   if (!client_db || !sql || length > 256u * 1024u * 1024u || memchr(sql, 0, length) || strlen(sql) != length) {
      return false;
   }
   sqlite3 *incoming = NULL;

   if (sqlite3_open(":memory:", &incoming) != SQLITE_OK) {
      if (incoming) {
         sqlite3_close(incoming);
      }

      return false;
   }
   sqlite3_db_config(incoming, SQLITE_DBCONFIG_ENABLE_LOAD_EXTENSION, 0, NULL);
   sqlite3_set_authorizer(incoming, backup_sql_authorizer, NULL);
   bool ok = sqlite3_exec(incoming, sql, NULL, NULL, NULL) == SQLITE_OK;
   sqlite3_set_authorizer(incoming, NULL, NULL);
   sqlite3_stmt *integrity = NULL;

   if (ok) {
      ok = sqlite3_prepare_v2(incoming, "PRAGMA integrity_check", -1, &integrity, NULL) == SQLITE_OK && sqlite3_step(integrity) == SQLITE_ROW &&
           !strcmp((const char *)sqlite3_column_text(integrity, 0), "ok");
   }
   sqlite3_finalize(integrity);

   if (ok) {
      /* A backup must include the recognized client schema. */
      sqlite3_stmt *check = NULL;
      ok = sqlite3_prepare_v2(incoming,
                              "SELECT count(*) FROM sqlite_master WHERE type='table' AND "
                              "name IN ('servers','client_settings','config_overrides')",
                              -1, &check, NULL) == SQLITE_OK &&
           sqlite3_step(check) == SQLITE_ROW && sqlite3_column_int(check, 0) == 3;
      sqlite3_finalize(check);
   }

   g_mutex_lock(&client_vacuum_lock);
   rr_db_vacuum_stop(&client_vacuum);
   if (ok) {
      sqlite3_backup *restore = sqlite3_backup_init(client_db, "main", incoming, "main");
      ok = restore != NULL;

      if (restore) {
         int step = sqlite3_backup_step(restore, -1);
         int done = sqlite3_backup_finish(restore);
         ok = step == SQLITE_DONE && done == SQLITE_OK;
      }
   }
   sqlite3_close(incoming);

   if (ok) {
      /* Prevent stale in-memory client state from writing over the imported DB. */
      ok = sqlite3_exec(client_db, "PRAGMA query_only=ON", NULL, NULL, NULL) == SQLITE_OK;

      if (ok) {
         backup_imported = true;
      }
   }
   g_mutex_unlock(&client_vacuum_lock);

   return ok;
}

/* GUI-owned deferred geometry snapshots; copied by ID, never retain widgets. */
static GHashTable *window_pending, *geometry_pending;
/* Prevent still-open GTK panels from recreating deleted states on exit.
 * Cleared on process restart, when new default layouts can be saved. */
static GHashTable *window_reset_ids;
static guint window_save_timer;
static bool database_window_write(const char *id, const rrclient_window_state_t *state);
static gboolean database_window_flush(gpointer unused) {
   (void)unused;
   window_save_timer = 0;
   if (geometry_pending) {
      GHashTable *pending = geometry_pending;
      geometry_pending = NULL;
      GHashTableIter settings;
      gpointer key, value;
      g_hash_table_iter_init(&settings, pending);
      while (g_hash_table_iter_next(&settings, &key, &value)) {
         if (!rrclient_database_setting_set(key, value)) {
            g_warning("Unable to persist geometry: %s", (char *)key);
         }
      }
      g_hash_table_destroy(pending);
   }
   if (!window_pending) {
      return G_SOURCE_REMOVE;
   }
   GHashTableIter iter;
   gpointer key, value;
   g_hash_table_iter_init(&iter, window_pending);
   while (g_hash_table_iter_next(&iter, &key, &value)) {
      if (database_window_write(key, value)) {
         g_hash_table_iter_remove(&iter);
      } else {
         g_warning("Unable to persist window state: %s", (char *)key);
      }
   }
   if (g_hash_table_size(window_pending) == 0) {
      g_hash_table_destroy(window_pending);
      window_pending = NULL;
   }
   return G_SOURCE_REMOVE;
}
bool rrclient_database_compact_selected(unsigned flags, gint64 *before, gint64 *after, char **reason) {
   const unsigned allowed =
      RR_DB_CLEAN_UI_WINDOWS | RR_DB_CLEAN_UI_LAYOUT | RR_DB_CLEAN_AUDIO_PRESETS | RR_DB_CLEAN_AUDIO_ROUTES | RR_DB_CLEAN_SDR_STATUS | RR_DB_CLEAN_SDR_HISTORY;
   if (reason) {
      *reason = NULL;
   }
   if (flags & ~allowed) {
      if (reason) {
         *reason = g_strdup("Invalid cleanup categories");
      }
      return false;
   }
   if (!client_db || backup_imported) {
      if (reason) {
         *reason = g_strdup("Client database unavailable or import requires restart");
      }
      return false;
   }
   if (!flags) {
      return rrclient_database_compact(before, after, reason);
   }
   if (window_save_timer) {
      g_source_remove(window_save_timer);
      window_save_timer = 0;
   }
   database_window_flush(NULL);
   /* Explicit selections only. Missing device IDs are NOT stale: USB,
    * Bluetooth and network sinks may legitimately reappear months later. */
   static const struct {
      unsigned flag;
      const char *sql;
   } jobs[] = {{RR_DB_CLEAN_UI_WINDOWS, "DELETE FROM window_states"},
               {RR_DB_CLEAN_UI_LAYOUT, "DELETE FROM client_settings WHERE key LIKE 'audio.graph.layout.%'"},
               {RR_DB_CLEAN_AUDIO_PRESETS, "DELETE FROM audio_profiles"},
               {RR_DB_CLEAN_AUDIO_ROUTES, "DELETE FROM client_settings WHERE key LIKE 'audio.graph.device.%' OR key LIKE 'audio.graph.port.mix.sink.client.%'"},
               {RR_DB_CLEAN_SDR_STATUS, "DELETE FROM receiver_state WHERE state IN ('unknown','unreachable') AND updated_at < strftime('%s','now')-90*86400"},
               {RR_DB_CLEAN_SDR_HISTORY, "DELETE FROM receiver_connections WHERE last_connected < strftime('%s','now')-180*86400"}};
   if (sqlite3_exec(client_db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) {
      if (reason) {
         *reason = g_strdup(sqlite3_errmsg(client_db));
      }
      return false;
   }
   bool ok = true;
   for (unsigned i = 0; i < G_N_ELEMENTS(jobs); i++) {
      if (!(flags & jobs[i].flag)) {
         continue;
      }
      if (sqlite3_exec(client_db, jobs[i].sql, NULL, NULL, NULL) != SQLITE_OK) {
         ok = false;
         break;
      }
   }
   if (ok) {
      ok = sqlite3_exec(client_db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
   }
   if (!ok) {
      if (reason) {
         *reason = g_strdup(sqlite3_errmsg(client_db));
      }
      sqlite3_exec(client_db, "ROLLBACK", NULL, NULL, NULL);
      return false;
   }
   bool compacted = rrclient_database_compact(before, after, reason);
   if (!compacted && reason) {
      char *detail = *reason;
      *reason = g_strdup_printf("Selected cleanup was committed, but SQLite VACUUM failed: %s", detail ? detail : "unknown error");
      g_free(detail);
   }
   return compacted;
}
bool rrclient_database_compact(gint64 *bytes_before, gint64 *bytes_after, char **reason) {
   if (reason) {
      *reason = NULL;
   }
   if (!client_db || backup_imported) {
      if (reason) {
         *reason = g_strdup("Client database is unavailable or awaiting restart after import.");
      }
      return false;
   }
   if (window_save_timer) {
      g_source_remove(window_save_timer);
      window_save_timer = 0;
   }
   database_window_flush(NULL);
   sqlite3_int64 before = 0, after = 0;
   sqlite3_stmt *stmt = NULL;
   if (sqlite3_prepare_v2(client_db, "PRAGMA page_count", -1, &stmt, NULL) == SQLITE_OK && sqlite3_step(stmt) == SQLITE_ROW) {
      before = sqlite3_column_int64(stmt, 0);
   }
   sqlite3_finalize(stmt);
   stmt = NULL;
   if (sqlite3_prepare_v2(client_db, "PRAGMA page_size", -1, &stmt, NULL) == SQLITE_OK && sqlite3_step(stmt) == SQLITE_ROW) {
      before *= sqlite3_column_int64(stmt, 0);
   }
   sqlite3_finalize(stmt);
   /* VACUUM compacts the main database without throwing away unplugged
    * devices, saved connections, or historical user preferences. */
   g_mutex_lock(&client_vacuum_lock);
   rr_db_vacuum_stop(&client_vacuum);
   int rc = sqlite3_exec(client_db, "VACUUM", NULL, NULL, NULL);
   if (rc != SQLITE_OK) {
      if (reason) {
         *reason = g_strdup(sqlite3_errmsg(client_db));
      }
      g_mutex_unlock(&client_vacuum_lock);
      return false;
   }
   if (!rr_db_vacuum_mark(client_db))
      Log(LOG_WARN, "db.vacuum", "Manual VACUUM succeeded but maintenance timestamp could not be saved");
   g_mutex_unlock(&client_vacuum_lock);
   if (sqlite3_prepare_v2(client_db, "PRAGMA page_count", -1, &stmt, NULL) == SQLITE_OK && sqlite3_step(stmt) == SQLITE_ROW) {
      after = sqlite3_column_int64(stmt, 0);
   }
   sqlite3_finalize(stmt);
   stmt = NULL;
   if (sqlite3_prepare_v2(client_db, "PRAGMA page_size", -1, &stmt, NULL) == SQLITE_OK && sqlite3_step(stmt) == SQLITE_ROW) {
      after *= sqlite3_column_int64(stmt, 0);
   }
   sqlite3_finalize(stmt);
   if (bytes_before) {
      *bytes_before = before;
   }
   if (bytes_after) {
      *bytes_after = after;
   }
   return true;
}
void rrclient_database_vacuum_configure(void) {
   g_mutex_lock(&client_vacuum_lock);
   client_vacuum_interval = rr_db_vacuum_interval("db.vacuum.interval", "3h");
   client_vacuum_restarts = MAX(0, cfg_get_int("db.vacuum.restarts", 3));
   client_vacuum.next_check = 0;
   g_mutex_unlock(&client_vacuum_lock);
}
void rrclient_database_vacuum_startup(void) {
   rrclient_database_vacuum_configure();
   rr_db_vacuum_startup(client_db, client_vacuum_interval, client_vacuum_restarts, true);
}
void rrclient_database_vacuum_poll(bool allowed) {
   /* Explicit compact/import may own the scheduler; don't block transport
    * servicing while a user-requested maintenance operation runs. */
   if (!g_mutex_trylock(&client_vacuum_lock)) return;
   rr_db_vacuum_poll(&client_vacuum, client_db, client_vacuum_interval,
                     client_vacuum_restarts, allowed && !backup_imported);
   g_mutex_unlock(&client_vacuum_lock);
}
void rrclient_database_vacuum_stop(void) {
   g_mutex_lock(&client_vacuum_lock);
   rr_db_vacuum_stop(&client_vacuum);
   g_mutex_unlock(&client_vacuum_lock);
}
void rrclient_database_shutdown(void) {
   rrclient_database_vacuum_stop();
   if (window_save_timer) {
      g_source_remove(window_save_timer);
   }
   database_window_flush(NULL);
   if (window_pending) {
      g_hash_table_destroy(window_pending);
      window_pending = NULL;
   }
   if (client_db) {
      sqlite3_close(client_db);
   }
   client_db = NULL;
   backup_imported = false;
}

static bool db_exec3(const char *sql, const char *a, const char *b, const char *c) {
   sqlite3_stmt *stmt = NULL;

   if (!client_db || sqlite3_prepare_v2(client_db, sql, -1, &stmt, NULL) != SQLITE_OK) {
      return false;
   }

   if (a) {
      sqlite3_bind_text(stmt, 1, a, -1, SQLITE_TRANSIENT);
   }

   if (b) {
      sqlite3_bind_text(stmt, 2, b, -1, SQLITE_TRANSIENT);
   }

   if (c) {
      sqlite3_bind_text(stmt, 3, c, -1, SQLITE_TRANSIENT);
   }
   bool ok = sqlite3_step(stmt) == SQLITE_DONE;
   sqlite3_finalize(stmt);

   return ok;
}

/* WebSocket URLs with no explicit path use the RustyRig client endpoint. */
char *rrclient_database_normalize_url(const char *url) {
   if (!url) {
      return NULL;
   }

   if (!g_str_has_prefix(url, "ws://") && !g_str_has_prefix(url, "wss://")) {
      return g_strdup(url);
   }
   const char *authority = strstr(url, "://") + 3;
   const char *end = strpbrk(authority, "/?#");

   if (!end) {
      return g_strconcat(url, "/ws/", NULL);
   }

   return g_strdup(url);
}

bool rrclient_database_server_set(const char *name, const char *property, const char *value) {
   if (!client_db || !cfg || !name || !*name || !property || !value) {
      Log(LOG_WARN, "db.profile", "Cannot save profile: database/configuration unavailable or invalid arguments");
      return false;
   }
   char *normalized = !strcmp(property, "server.url") ? rrclient_database_normalize_url(value) : NULL;

   if (normalized) {
      value = normalized;
   }

   /* One statement is already atomic in SQLite. Avoid sharing a named
    * savepoint between GUI and core threads. */
   sqlite3_mutex *mutex = sqlite3_db_mutex(client_db);
   sqlite3_mutex_enter(mutex);
   bool ok = false;

   if (!strcmp(property, "server.url")) {
      ok = db_exec3("INSERT INTO servers(name,url) VALUES(?1,?2) "
                    "ON CONFLICT(name) DO UPDATE SET url=excluded.url",
                    name, value, NULL);
   } else if (!strcmp(property, "server.user") || !strcmp(property, "server.proxy")) {
      ok = db_exec3(!strcmp(property, "server.user") ? "UPDATE servers SET username=?2 WHERE name=?1" : "UPDATE servers SET proxy=?2 WHERE name=?1", name,
                    value, NULL);
   } else {
      ok = db_exec3("INSERT INTO server_properties(server_id,property,value) "
                    "SELECT id,?2,?3 FROM servers WHERE name=?1 "
                    "ON CONFLICT(server_id,property) DO UPDATE SET value=excluded.value",
                    name, property, value);
   }

   int code = sqlite3_extended_errcode(client_db);
   char *error = ok ? NULL : g_strdup(sqlite3_errmsg(client_db));
   if (ok && sqlite3_changes(client_db) == 0) {
      ok = false;
      error = g_strdup("Profile does not exist");
   }
   sqlite3_mutex_leave(mutex);
   if (!ok) {
      Log(LOG_WARN, "db.profile", "Save profile %s property %s failed (SQLite %d): %s", name, property, code, error ? error : "unknown error");
   }
   g_free(error);

   if (ok) {
      char *key = g_strdup_printf("server:%s.%s", name, property);
      dict_add(cfg, key, value);
      g_free(key);
   }
   g_free(normalized);

   return ok;
}

bool rrclient_database_network_set(const char *name, const char *members) {
   if (!name || !*name || !members || !client_db) {
      return false;
   }

   sqlite3_mutex *mutex = sqlite3_db_mutex(client_db);
   sqlite3_mutex_enter(mutex);
   if (sqlite3_exec(client_db, "SAVEPOINT network_write", NULL, NULL, NULL) != SQLITE_OK) {
      sqlite3_mutex_leave(mutex);
      return false;
   }
   bool ok = db_exec3("INSERT OR IGNORE INTO networks(name) VALUES(?1)", name, NULL, NULL);

   if (ok) {
      ok = db_exec3("DELETE FROM network_memberships WHERE network_id="
                    "(SELECT id FROM networks WHERE name=?1)",
                    name, NULL, NULL);
   }
   gchar **tokens = g_strsplit_set(members, ", \t\r\n", -1);

   for (gsize i = 0; ok && tokens[i]; i++) {
      if (!*tokens[i]) {
         continue;
      }
      ok = db_exec3("INSERT OR IGNORE INTO network_memberships(network_id,server_id) "
                    "SELECT n.id,s.id FROM networks n JOIN servers s ON s.name=?2 WHERE n.name=?1",
                    name, tokens[i], NULL);
   }

   g_strfreev(tokens);

   if (ok) {
      ok = sqlite3_exec(client_db, "RELEASE network_write", NULL, NULL, NULL) == SQLITE_OK;
   }
   if (!ok) {
      sqlite3_exec(client_db, "ROLLBACK TO network_write; RELEASE network_write", NULL, NULL, NULL);
   }
   sqlite3_mutex_leave(mutex);

   if (ok) {
      char *key = g_strdup_printf("network:%s.servers", name);
      dict_add(cfg, key, members);
      g_free(key);
   }

   return ok;
}

/* Ungrouped is represented by absence of memberships; never delete servers. Perform both deletes atomically, regardless of foreign-key PRAGMA state. */
bool rrclient_database_network_delete(const char *name) {
   if (!client_db || !name || !*name || !g_ascii_strcasecmp(name, "Ungrouped")) {
      return false;
   }

   sqlite3_mutex *mutex = sqlite3_db_mutex(client_db);
   sqlite3_mutex_enter(mutex);
   if (sqlite3_exec(client_db, "SAVEPOINT network_delete", NULL, NULL, NULL) != SQLITE_OK) {
      sqlite3_mutex_leave(mutex);
      return false;
   }
   bool ok = db_exec3("DELETE FROM network_memberships WHERE network_id="
                      "(SELECT id FROM networks WHERE name=?1)",
                      name, NULL, NULL);

   if (ok) {
      ok = db_exec3("DELETE FROM networks WHERE name=?1", name, NULL, NULL);
   }

   if (ok) {
      ok = sqlite3_exec(client_db, "RELEASE network_delete", NULL, NULL, NULL) == SQLITE_OK;
   }
   if (!ok) {
      sqlite3_exec(client_db, "ROLLBACK TO network_delete; RELEASE network_delete", NULL, NULL, NULL);
   }
   sqlite3_mutex_leave(mutex);

   return ok && rrclient_database_load_profiles();
}

/* Changes are committed before the compatibility config view is rebuilt. */
bool rrclient_database_server_delete(const char *name) {
   if (!client_db || !name || !*name) {
      return false;
   }

   if (!db_exec3("DELETE FROM servers WHERE name=?1", name, NULL, NULL)) {
      return false;
   }

   return rrclient_database_load_profiles();
}

bool rrclient_database_server_move(const char *name, const char *network) {
   if (!client_db || !name || !*name) {
      return false;
   }

   sqlite3_mutex *mutex = sqlite3_db_mutex(client_db);
   sqlite3_mutex_enter(mutex);
   if (sqlite3_exec(client_db, "SAVEPOINT server_move", NULL, NULL, NULL) != SQLITE_OK) {
      sqlite3_mutex_leave(mutex);
      return false;
   }
   bool ok = db_exec3("DELETE FROM network_memberships WHERE server_id=(SELECT id FROM servers WHERE name=?1)", name, NULL, NULL);

   if (ok && network && *network) {
      ok = db_exec3("INSERT INTO network_memberships(network_id,server_id) "
                    "SELECT n.id,s.id FROM networks n JOIN servers s ON s.name=?1 WHERE n.name=?2",
                    name, network, NULL);
   }

   if (ok) {
      ok = sqlite3_exec(client_db, "RELEASE server_move", NULL, NULL, NULL) == SQLITE_OK;
   }
   if (!ok) {
      sqlite3_exec(client_db, "ROLLBACK TO server_move; RELEASE server_move", NULL, NULL, NULL);
   }
   sqlite3_mutex_leave(mutex);

   return ok && rrclient_database_load_profiles();
}

bool rrclient_database_load_profiles(void) {
   if (!client_db || !cfg) {
      return false;
   }
   /* Discard legacy config-file profiles; SQLite is the sole source. */
   GPtrArray *legacy = g_ptr_array_new_with_free_func(g_free);
   int rank = 0;
   const char *key;
   char *value;
   while ((rank = dict_enumerate(cfg, rank, &key, &value)) >= 0) {
      if (g_str_has_prefix(key, "server:") || g_str_has_prefix(key, "network:")) {
         g_ptr_array_add(legacy, g_strdup(key));
      }
   }

   for (gsize i = 0; i < legacy->len; i++) {
      dict_del(cfg, g_ptr_array_index(legacy, i));
   }

   g_ptr_array_free(legacy, TRUE);
   sqlite3_stmt *q = NULL;

   if (sqlite3_prepare_v2(client_db, "SELECT name,url,username,proxy FROM servers", -1, &q, NULL) != SQLITE_OK) {
      return false;
   }
   while (sqlite3_step(q) == SQLITE_ROW) {
      const char *name = (const char *)sqlite3_column_text(q, 0);
      const char *props[] = {"server.url", "server.user", "server.proxy"};

      for (int i = 0; i < 3; i++) {
         const char *value = (const char *)sqlite3_column_text(q, i + 1);
         char *key = g_strdup_printf("server:%s.%s", name, props[i]);
         dict_add(cfg, key, value ? value : "");
         g_free(key);
      }
   }
   sqlite3_finalize(q);

   if (sqlite3_prepare_v2(client_db,
                          "SELECT s.name,p.property,p.value FROM server_properties p "
                          "JOIN servers s ON s.id=p.server_id",
                          -1, &q, NULL) != SQLITE_OK) {
      return false;
   }
   while (sqlite3_step(q) == SQLITE_ROW) {
      const char *name = (const char *)sqlite3_column_text(q, 0);
      const char *property = (const char *)sqlite3_column_text(q, 1);
      const char *value = (const char *)sqlite3_column_text(q, 2);
      char *key = g_strdup_printf("server:%s.%s", name, property);
      dict_add(cfg, key, value);
      g_free(key);
   }
   sqlite3_finalize(q);

   if (sqlite3_prepare_v2(client_db,
                          "SELECT n.name,group_concat(s.name,',') FROM networks n "
                          "LEFT JOIN network_memberships m ON m.network_id=n.id "
                          "LEFT JOIN servers s ON s.id=m.server_id GROUP BY n.id",
                          -1, &q, NULL) != SQLITE_OK) {
      return false;
   }
   while (sqlite3_step(q) == SQLITE_ROW) {
      const char *name = (const char *)sqlite3_column_text(q, 0);
      const char *members = (const char *)sqlite3_column_text(q, 1);
      char *key = g_strdup_printf("network:%s.servers", name);
      dict_add(cfg, key, members ? members : "");
      g_free(key);
   }
   sqlite3_finalize(q);

   return true;
}

/* Effective configuration is saved as one atomic override snapshot. Server profiles, networks and named themes are already stored in dedicated tables. */
bool rrclient_database_config_store(void) {
   if (!client_db || !cfg) {
      return false;
   }
   sqlite3_mutex *mutex = sqlite3_db_mutex(client_db);
   sqlite3_mutex_enter(mutex);
   if (sqlite3_exec(client_db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) {
      sqlite3_mutex_leave(mutex);
      return false;
   }
   bool ok = sqlite3_exec(client_db, "DELETE FROM config_overrides", NULL, NULL, NULL) == SQLITE_OK;
   sqlite3_stmt *stmt = NULL;

   if (ok) {
      ok = sqlite3_prepare_v2(client_db, "INSERT INTO config_overrides(key,value) VALUES(?1,?2)", -1, &stmt, NULL) == SQLITE_OK;
   }
   const char *key;
   char *value;
   int rank = 0;

   while (ok && (rank = dict_enumerate(cfg, rank, &key, &value)) >= 0) {
      if (g_str_has_prefix(key, "server:") || g_str_has_prefix(key, "network:") || g_str_has_prefix(key, "theme:")) {
         continue;
      }
      sqlite3_bind_text(stmt, 1, key, -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(stmt, 2, value ? value : "", -1, SQLITE_TRANSIENT);
      ok = sqlite3_step(stmt) == SQLITE_DONE;
      sqlite3_reset(stmt);
      sqlite3_clear_bindings(stmt);
   }
   sqlite3_finalize(stmt);

   if (ok) {
      ok = sqlite3_exec(client_db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
   }

   if (!ok) {
      sqlite3_exec(client_db, "ROLLBACK", NULL, NULL, NULL);
   }

   sqlite3_mutex_leave(mutex);
   return ok;
}

/* A user-driven UI preference should survive restart without saving every
 * unrelated in-memory setting. Use the same table and precedence as Save Config. */
bool rrclient_database_config_override_set(const char *key, const char *value) {
   if (!client_db || !key || !*key || !value || rrclient_database_restart_required()) {
      return false;
   }
   sqlite3_stmt *stmt = NULL;
   bool ok = false;
   if (sqlite3_prepare_v2(client_db,
                          "INSERT INTO config_overrides(key,value) VALUES(?1,?2) "
                          "ON CONFLICT(key) DO UPDATE SET value=excluded.value",
                          -1, &stmt, NULL) == SQLITE_OK) {
      sqlite3_bind_text(stmt, 1, key, -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(stmt, 2, value, -1, SQLITE_TRANSIENT);
      ok = sqlite3_step(stmt) == SQLITE_DONE;
   }
   sqlite3_finalize(stmt);
   return ok;
}

bool rrclient_database_config_overlay_into(dict *target) {
   if (!client_db || !target) {
      return false;
   }
   /* Stage the whole snapshot so a corrupt/unreadable DB cannot apply only half the settings before falling back to rrclient.cfg. */
   dict *pending = dict_new();
   sqlite3_stmt *stmt = NULL;

   if (!pending) {
      return false;
   }

   if (sqlite3_prepare_v2(client_db, "SELECT key,value FROM config_overrides ORDER BY key", -1, &stmt, NULL) != SQLITE_OK) {
      dict_free(pending);

      return false;
   }
   int step;

   while ((step = sqlite3_step(stmt)) == SQLITE_ROW) {
      const char *key = (const char *)sqlite3_column_text(stmt, 0);
      const char *value = (const char *)sqlite3_column_text(stmt, 1);

      if (key && !g_str_has_prefix(key, "server:") && !g_str_has_prefix(key, "network:") && !g_str_has_prefix(key, "theme:")) {
         dict_add(pending, key, value ? value : "");
      }
   }
   sqlite3_finalize(stmt);
   bool ok = step == SQLITE_DONE;

   if (ok) {
      ok = !dict_merge(target, pending);
   }
   dict_free(pending);

   return ok;
}

bool rrclient_database_config_overlay(void) {
   return rrclient_database_config_overlay_into(cfg);
}

/* Small persistent preferences; values are owned by the caller. */
bool rrclient_database_setting_defer(const char *key, const char *value) {
   if (!client_db || !key || !*key || !value) {
      return false;
   }
   if (!geometry_pending) {
      geometry_pending = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   }
   const char *old = g_hash_table_lookup(geometry_pending, key);
   if (old && !strcmp(old, value)) {
      return true;
   }
   g_hash_table_replace(geometry_pending, g_strdup(key), g_strdup(value));
   if (window_save_timer) {
      g_source_remove(window_save_timer);
   }
   window_save_timer = g_timeout_add(750, database_window_flush, NULL);
   return true;
}

char *rrclient_database_setting_get(const char *key) {
   if (!client_db || !key || !*key) {
      return NULL;
   }
   const char *pending = geometry_pending ? g_hash_table_lookup(geometry_pending, key) : NULL;
   if (pending) {
      return g_strdup(pending);
   }
   sqlite3_stmt *stmt = NULL;
   char *value = NULL;

   if (sqlite3_prepare_v2(client_db, "SELECT value FROM client_settings WHERE key=?1", -1, &stmt, NULL) == SQLITE_OK) {
      sqlite3_bind_text(stmt, 1, key, -1, SQLITE_TRANSIENT);

      if (sqlite3_step(stmt) == SQLITE_ROW) {
         const char *text = (const char *)sqlite3_column_text(stmt, 0);

         if (text) {
            value = g_strdup(text);
         }
      }
   }
   sqlite3_finalize(stmt);

   return value;
}

void rrclient_database_setting_foreach_prefix(const char *prefix, void (*callback)(const char *, const char *, void *), void *user) {
   if (!client_db || !prefix || !*prefix || !callback) {
      return;
   }
   sqlite3_stmt *stmt = NULL;
   if (sqlite3_prepare_v2(client_db, "SELECT key,value FROM client_settings WHERE substr(key,1,length(?1))=?1 ORDER BY key", -1, &stmt, NULL) != SQLITE_OK) {
      return;
   }
   sqlite3_bind_text(stmt, 1, prefix, -1, SQLITE_TRANSIENT);
   while (sqlite3_step(stmt) == SQLITE_ROW) {
      const char *key = (const char *)sqlite3_column_text(stmt, 0);
      const char *value = (const char *)sqlite3_column_text(stmt, 1);
      if (key && value) {
         callback(key, value, user);
      }
   }
   sqlite3_finalize(stmt);
}
bool rrclient_database_setting_delete(const char *key) {
   if (!client_db || !key || !*key) {
      return false;
   }
   if (geometry_pending) {
      g_hash_table_remove(geometry_pending, key);
   }
   sqlite3_stmt *stmt = NULL;
   if (sqlite3_prepare_v2(client_db, "DELETE FROM client_settings WHERE key=?1", -1, &stmt, NULL) != SQLITE_OK) {
      return false;
   }
   sqlite3_bind_text(stmt, 1, key, -1, SQLITE_TRANSIENT);
   bool ok = sqlite3_step(stmt) == SQLITE_DONE;
   sqlite3_finalize(stmt);
   return ok;
}
bool rrclient_database_setting_set(const char *key, const char *value) {
   if (!client_db || !key || !*key || !value) {
      return false;
   }
   sqlite3_stmt *stmt = NULL;
   bool ok = false;

   if (sqlite3_prepare_v2(client_db, "INSERT INTO client_settings(key,value) VALUES(?1,?2) ON CONFLICT(key) DO UPDATE SET value=excluded.value", -1, &stmt,
                          NULL) == SQLITE_OK) {
      sqlite3_bind_text(stmt, 1, key, -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(stmt, 2, value, -1, SQLITE_TRANSIENT);
      ok = sqlite3_step(stmt) == SQLITE_DONE;
   }
   sqlite3_finalize(stmt);

   return ok;
}

/* Never write the DB-backed compatibility view back into rrclient.cfg. */
bool rrclient_database_config_save(const char *path) {
   if (!cfg || !path) {
      return false;
   }
   dict *copy = dict_new();

   if (!copy || dict_merge(copy, cfg)) {
      dict_free(copy);

      return false;
   }
   GPtrArray *keys = g_ptr_array_new_with_free_func(g_free);
   int rank = 0;
   const char *key;
   char *value;
   while ((rank = dict_enumerate(copy, rank, &key, &value)) >= 0) {
      if (g_str_has_prefix(key, "server:") || g_str_has_prefix(key, "network:")) {
         g_ptr_array_add(keys, g_strdup(key));
      }
   }

   for (gsize i = 0; i < keys->len; i++) {
      dict_del(copy, g_ptr_array_index(keys, i));
   }

   g_ptr_array_free(keys, TRUE);
   bool ok = cfg_save(copy, path);
   dict_free(copy);

   return ok;
}

/* Named proxies are stored alongside server profiles in client.db. */
bool rrclient_database_proxy_set(const char *name, const char *url) {
   if (!client_db || !name || !*name || !url) {
      return false;
   }

   return db_exec3("INSERT INTO proxies(name,url) VALUES(?1,?2) ON CONFLICT(name) DO UPDATE SET url=excluded.url", name, url, NULL);
}

bool rrclient_database_proxy_delete(const char *name) {
   if (!client_db || !name) {
      return false;
   }

   return db_exec3("DELETE FROM proxies WHERE name=?1", name, NULL, NULL);
}

void rrclient_database_proxy_foreach(void (*cb)(const char *, const char *, void *), void *data) {
   if (!client_db || !cb) {
      return;
   }
   sqlite3_stmt *q = NULL;

   if (sqlite3_prepare_v2(client_db, "SELECT name,url FROM proxies ORDER BY name COLLATE NOCASE", -1, &q, NULL) != SQLITE_OK) {
      return;
   }
   while (sqlite3_step(q) == SQLITE_ROW) {
      cb((const char *)sqlite3_column_text(q, 0), (const char *)sqlite3_column_text(q, 1), data);
   }
   sqlite3_finalize(q);
}

typedef struct { const char *name; char *url; } rr_proxy_lookup_t;
static void rr_proxy_lookup(const char *name, const char *url, void *opaque) {
   rr_proxy_lookup_t *ctx=opaque;
   if (!strcmp(name,ctx->name)) ctx->url=g_strdup(url);
}
char *rrclient_database_proxy_url(const char *name) {
   if (!name || !*name || !strcmp(name,"@none")) return NULL;
   rr_proxy_lookup_t lookup={.name=name};
   rrclient_database_proxy_foreach(rr_proxy_lookup,&lookup);
   return lookup.url;
}
/* Database theme definitions override file definitions of the same name/key. */
bool rrclient_database_load_themes(void) {
   if (!client_db || !cfg) {
      return false;
   }
   sqlite3_stmt *q = NULL;

   if (sqlite3_prepare_v2(client_db, "SELECT name,property,value FROM themes ORDER BY name,property", -1, &q, NULL) != SQLITE_OK) {
      return false;
   }
   while (sqlite3_step(q) == SQLITE_ROW) {
      const char *name = (const char *)sqlite3_column_text(q, 0);
      const char *property = (const char *)sqlite3_column_text(q, 1);
      const char *value = (const char *)sqlite3_column_text(q, 2);
      char *key = g_strdup_printf("theme:%s.%s", name, property);
      dict_add(cfg, key, value ? value : "");
      g_free(key);
   }
   sqlite3_finalize(q);

   return true;
}

bool rrclient_database_theme_set(const char *name, const char *property, const char *value) {
   if (!client_db || !name || !*name || !property || !*property || !value || strchr(name, '.') || strchr(name, '\n') || strchr(property, '\n')) {
      return false;
   }

   return db_exec3("INSERT INTO themes(name,property,value) VALUES(?1,?2,?3) "
                   "ON CONFLICT(name,property) DO UPDATE SET value=excluded.value",
                   name, property, value);
}

bool rrclient_database_window_load(const char *id, rrclient_window_state_t *out) {
   if (!client_db || !id || !*id || !out) {
      return false;
   }
   const rrclient_window_state_t *pending = window_pending ? g_hash_table_lookup(window_pending, id) : NULL;
   if (pending) {
      *out = *pending;
      return true;
   }
   sqlite3_stmt *q = NULL;
   bool found = false;
   const char *sql = "SELECT x,y,width,height,zoom,rolled,minimized,pinned,opacity,hidden,flag_mask,flag_values FROM window_states WHERE id=?1";

   if (sqlite3_prepare_v2(client_db, sql, -1, &q, NULL) == SQLITE_OK) {
      sqlite3_bind_text(q, 1, id, -1, SQLITE_TRANSIENT);

      if (sqlite3_step(q) == SQLITE_ROW) {
         *out = (rrclient_window_state_t){.x = sqlite3_column_int(q, 0),
                                          .y = sqlite3_column_int(q, 1),
                                          .width = sqlite3_column_int(q, 2),
                                          .height = sqlite3_column_int(q, 3),
                                          .zoom = sqlite3_column_int(q, 4),
                                          .rolled = sqlite3_column_int(q, 5) != 0,
                                          .minimized = sqlite3_column_int(q, 6) != 0,
                                          .pinned = sqlite3_column_int(q, 7) != 0,
                                          .opacity = sqlite3_column_int(q, 8),
                                          .hidden = sqlite3_column_int(q, 9) != 0,
                                          .flag_mask = (unsigned)sqlite3_column_int(q, 10),
                                          .flag_values = (unsigned)sqlite3_column_int(q, 11)};
         found = true;
      }
   }
   sqlite3_finalize(q);

   return found;
}

bool rrclient_database_window_save(const char *id, const rrclient_window_state_t *state) {
   if (!client_db || !id || !*id || !state) {
      return false;
   }
   if (window_reset_ids && g_hash_table_contains(window_reset_ids, id)) {
      return true;
   }
   if (!window_pending) {
      window_pending = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   }
   rrclient_window_state_t *copy = g_new(rrclient_window_state_t, 1);
   *copy = *state;
   g_hash_table_replace(window_pending, g_strdup(id), copy);
   if (window_save_timer) {
      g_source_remove(window_save_timer);
   }
   window_save_timer = g_timeout_add(750, database_window_flush, NULL);
   return true;
}

/* List includes deferred geometry: flush before enumerating. */
void rrclient_database_window_foreach(void (*callback)(const char *, const rrclient_window_state_t *, void *), void *user) {
   if (!client_db || !callback) {
      return;
   }
   if (window_save_timer) {
      g_source_remove(window_save_timer);
      window_save_timer = 0;
   }
   database_window_flush(NULL);
   sqlite3_stmt *q = NULL;
   if (sqlite3_prepare_v2(client_db,
                          "SELECT id,x,y,width,height,zoom,opacity,rolled,minimized,pinned,hidden,flag_mask,flag_values "
                          "FROM window_states ORDER BY id COLLATE NOCASE",
                          -1, &q, NULL) != SQLITE_OK) {
      return;
   }
   while (sqlite3_step(q) == SQLITE_ROW) {
      const char *id = (const char *)sqlite3_column_text(q, 0);
      rrclient_window_state_t state = {.x = sqlite3_column_int(q, 1),
                                       .y = sqlite3_column_int(q, 2),
                                       .width = sqlite3_column_int(q, 3),
                                       .height = sqlite3_column_int(q, 4),
                                       .zoom = sqlite3_column_int(q, 5),
                                       .opacity = sqlite3_column_int(q, 6),
                                       .rolled = sqlite3_column_int(q, 7) != 0,
                                       .minimized = sqlite3_column_int(q, 8) != 0,
                                       .pinned = sqlite3_column_int(q, 9) != 0,
                                       .hidden = sqlite3_column_int(q, 10) != 0,
                                       .flag_mask = (unsigned)sqlite3_column_int(q, 11),
                                       .flag_values = (unsigned)sqlite3_column_int(q, 12)};
      if (id) {
         callback(id, &state, user);
      }
   }
   sqlite3_finalize(q);
}

bool rrclient_database_window_delete_selected(const char *const *ids, size_t count, char **error) {
   if (error) {
      *error = NULL;
   }
   if (!client_db || backup_imported || (!ids && count)) {
      if (error) {
         *error = g_strdup("Client database unavailable or awaiting restart");
      }
      return false;
   }
   if (!count) {
      return true;
   }
   if (window_save_timer) {
      g_source_remove(window_save_timer);
      window_save_timer = 0;
   }
   database_window_flush(NULL);
   if (sqlite3_exec(client_db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) {
      if (error) {
         *error = g_strdup(sqlite3_errmsg(client_db));
      }
      return false;
   }
   sqlite3_stmt *q = NULL;
   bool ok = sqlite3_prepare_v2(client_db, "DELETE FROM window_states WHERE id=?1", -1, &q, NULL) == SQLITE_OK;
   for (size_t i = 0; ok && i < count; i++) {
      if (!ids[i] || !*ids[i]) {
         ok = false;
         break;
      }
      sqlite3_reset(q);
      sqlite3_clear_bindings(q);
      sqlite3_bind_text(q, 1, ids[i], -1, SQLITE_TRANSIENT);
      ok = sqlite3_step(q) == SQLITE_DONE;
   }
   sqlite3_finalize(q);
   if (ok) {
      ok = sqlite3_exec(client_db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
   }
   if (!ok) {
      if (error) {
         *error = g_strdup(sqlite3_errmsg(client_db));
      }
      sqlite3_exec(client_db, "ROLLBACK", NULL, NULL, NULL);
      return false;
   }
   if (!window_reset_ids) {
      window_reset_ids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   }
   for (size_t i = 0; i < count; i++) {
      g_hash_table_add(window_reset_ids, g_strdup(ids[i]));
      if (window_pending) {
         g_hash_table_remove(window_pending, ids[i]);
      }
   }
   return true;
}

static bool database_window_write(const char *id, const rrclient_window_state_t *state) {
   if (!client_db || !id || !*id || !state) {
      return false;
   }
   sqlite3_stmt *q = NULL;
   const char *sql = "INSERT INTO window_states"
                     "(id,x,y,width,height,zoom,rolled,minimized,pinned,opacity,hidden,flag_mask,flag_values,last_used,last_session) "
                     "VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,strftime('%s','now'),"
                     "(SELECT CAST(value AS INTEGER) FROM client_settings WHERE key='window.session')) "
                     "ON CONFLICT(id) DO UPDATE SET "
                     "x=excluded.x,y=excluded.y,width=excluded.width,height=excluded.height,"
                     "zoom=excluded.zoom,rolled=excluded.rolled,minimized=excluded.minimized,"
                     "pinned=excluded.pinned,opacity=excluded.opacity,hidden=excluded.hidden,"
                     "flag_mask=excluded.flag_mask,flag_values=excluded.flag_values,"
                     "last_used=excluded.last_used,last_session=excluded.last_session";

   if (sqlite3_prepare_v2(client_db, sql, -1, &q, NULL) != SQLITE_OK) {
      return false;
   }
   sqlite3_bind_text(q, 1, id, -1, SQLITE_TRANSIENT);
   sqlite3_bind_int(q, 2, state->x);
   sqlite3_bind_int(q, 3, state->y);
   sqlite3_bind_int(q, 4, state->width);
   sqlite3_bind_int(q, 5, state->height);
   sqlite3_bind_int(q, 6, state->zoom);
   sqlite3_bind_int(q, 7, state->rolled);
   sqlite3_bind_int(q, 8, state->minimized);
   sqlite3_bind_int(q, 9, state->pinned);
   sqlite3_bind_int(q, 10, state->opacity ? state->opacity : 100);
   sqlite3_bind_int(q, 11, state->hidden);
   sqlite3_bind_int(q, 12, (int)(state->flag_mask & RR_WINDOW_FLAG_ALL));
   sqlite3_bind_int(q, 13, (int)(state->flag_values & RR_WINDOW_FLAG_ALL));
   bool ok = sqlite3_step(q) == SQLITE_DONE;
   sqlite3_finalize(q);

   return ok;
}

bool rrclient_database_window_update_selected(const char *const *ids, const rrclient_window_state_t *states, size_t count, char **error) {
   if (error) {
      *error = NULL;
   }
   if (!client_db || backup_imported || (!ids && count) || (!states && count)) {
      if (error) {
         *error = g_strdup("Client database unavailable or awaiting restart");
      }
      return false;
   }
   if (!count) {
      return true;
   }
   if (window_save_timer) {
      g_source_remove(window_save_timer);
      window_save_timer = 0;
   }
   database_window_flush(NULL);
   if (sqlite3_exec(client_db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) {
      if (error) {
         *error = g_strdup(sqlite3_errmsg(client_db));
      }
      return false;
   }
   bool ok = true;
   for (size_t i = 0; i < count && ok; i++) {
      const rrclient_window_state_t *s = &states[i];
      if (!ids[i] || !*ids[i] || s->width < 0 || s->height < 0 || s->width > 32768 || s->height > 32768 || s->zoom < -100 || s->zoom > 200 || s->opacity < 30 ||
          s->opacity > 100 || (s->flag_mask & ~RR_WINDOW_FLAG_ALL) || (s->flag_values & ~RR_WINDOW_FLAG_ALL)) {
         ok = false;
         if (error) {
            *error = g_strdup("Invalid saved window geometry or ID");
         }
         break;
      }
      ok = database_window_write(ids[i], s);
   }
   if (ok) {
      ok = sqlite3_exec(client_db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
   }
   if (!ok) {
      if (error && !*error) {
         *error = g_strdup(sqlite3_errmsg(client_db));
      }
      sqlite3_exec(client_db, "ROLLBACK", NULL, NULL, NULL);
      return false;
   }
   /* A live panel must not overwrite the edited row during shutdown.
    * The edited values become authoritative when a new client starts. */
   if (!window_reset_ids) {
      window_reset_ids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   }
   for (size_t i = 0; i < count; i++) {
      g_hash_table_add(window_reset_ids, g_strdup(ids[i]));
      if (window_pending) {
         g_hash_table_remove(window_pending, ids[i]);
      }
   }
   return true;
}

void rrclient_database_watched_calls_foreach(void (*callback)(const rrclient_watched_call_t *, void *), void *user) {
   if (!client_db || !callback) {
      return;
   }
   sqlite3_stmt *q = NULL;

   if (sqlite3_prepare_v2(client_db,
                          "SELECT id,callsign,mode,band,auto_mark_worked,worked,match_type,cq_only,comment FROM watched_calls "
                          "ORDER BY callsign COLLATE NOCASE,mode COLLATE NOCASE,band COLLATE NOCASE",
                          -1, &q, NULL) != SQLITE_OK) {
      g_warning("Unable to list watched calls: %s", sqlite3_errmsg(client_db));

      return;
   }
   while (sqlite3_step(q) == SQLITE_ROW) {
      rrclient_watched_call_t entry = {.id = sqlite3_column_int(q, 0),
                                       .callsign = (const char *)sqlite3_column_text(q, 1),
                                       .mode = (const char *)sqlite3_column_text(q, 2),
                                       .band = (const char *)sqlite3_column_text(q, 3),
                                       .auto_mark_worked = sqlite3_column_int(q, 4) != 0,
                                       .worked = sqlite3_column_int(q, 5) != 0,
                                       .match_type = (const char *)sqlite3_column_text(q, 6),
                                       .cq_only = sqlite3_column_int(q, 7) != 0,
                                       .comment = (const char *)sqlite3_column_text(q, 8)};
      callback(&entry, user); /* String pointers valid only during callback. */
   }
   sqlite3_finalize(q);
}

bool rrclient_database_watched_call_save(int id, const char *callsign, const char *mode, const char *band, bool auto_mark_worked, bool worked,
                                         const char *match_type, bool cq_only) {
   return rrclient_database_watched_call_save_comment(id, callsign, mode, band, auto_mark_worked, worked, match_type, cq_only, NULL);
}

bool rrclient_database_watched_call_save_comment(int id, const char *callsign, const char *mode, const char *band, bool auto_mark_worked, bool worked,
                                                 const char *match_type, bool cq_only, const char *comment) {
   if (!client_db || id < 0 || !callsign || !*callsign || !mode || !*mode || !band || !*band) {
      return false;
   }
   sqlite3_stmt *q = NULL;
   const char *sql =
      id ? "UPDATE watched_calls SET callsign=?1,mode=?2,band=?3,"
           "auto_mark_worked=?4,worked=?5,match_type=?6,cq_only=?7,comment=COALESCE(?8,comment) WHERE id=?9"
         : "INSERT INTO watched_calls(callsign,mode,band,auto_mark_worked,worked,match_type,cq_only,comment) VALUES(?1,?2,?3,?4,?5,?6,?7,COALESCE(?8,''))";

   if (sqlite3_prepare_v2(client_db, sql, -1, &q, NULL) != SQLITE_OK) {
      g_warning("Unable to prepare watched call: %s", sqlite3_errmsg(client_db));

      return false;
   }
   sqlite3_bind_text(q, 1, callsign, -1, SQLITE_TRANSIENT);
   sqlite3_bind_text(q, 2, mode, -1, SQLITE_TRANSIENT);
   sqlite3_bind_text(q, 3, band, -1, SQLITE_TRANSIENT);
   sqlite3_bind_int(q, 4, auto_mark_worked);
   sqlite3_bind_int(q, 5, worked);
   sqlite3_bind_text(q, 6, match_type ? match_type : "Exact", -1, SQLITE_TRANSIENT);
   sqlite3_bind_int(q, 7, cq_only);
   if (comment) {
      sqlite3_bind_text(q, 8, comment, -1, SQLITE_TRANSIENT);
   } else {
      sqlite3_bind_null(q, 8);
   }
   if (id) {
      sqlite3_bind_int(q, 9, id);
   }
   bool ok = sqlite3_step(q) == SQLITE_DONE && (!id || sqlite3_changes(client_db) == 1);

   if (!ok) {
      g_warning("Unable to save watched call %s: %s", callsign, sqlite3_errmsg(client_db));
   }
   sqlite3_finalize(q);

   return ok;
}

bool rrclient_database_watched_call_delete(int id) {
   if (!client_db || id <= 0) {
      return false;
   }
   sqlite3_stmt *q = NULL;

   if (sqlite3_prepare_v2(client_db, "DELETE FROM watched_calls WHERE id=?1", -1, &q, NULL) != SQLITE_OK) {
      return false;
   }
   sqlite3_bind_int(q, 1, id);
   bool ok = sqlite3_step(q) == SQLITE_DONE && sqlite3_changes(client_db) == 1;

   if (!ok) {
      g_warning("Unable to delete watched call: %s", sqlite3_errmsg(client_db));
   }
   sqlite3_finalize(q);

   return ok;
}

bool rrclient_database_audio_profile_save(const char *name, const char *const *ids, const char *routes, size_t count) {
   /* Keep preset names unique case-insensitively. Explicit Save replacement is confirmed in GTK before calling this transactional upsert. */
   if (!client_db || !name || !*name || !g_ascii_strcasecmp(name, "***AUTO***") || !g_ascii_strcasecmp(name, "New Preset") || !ids || !routes || count > 128) {
      return false;
   }

   sqlite3_mutex *mutex = sqlite3_db_mutex(client_db);
   sqlite3_mutex_enter(mutex);
   if (sqlite3_exec(client_db, "SAVEPOINT audio_profile_save", NULL, NULL, NULL) != SQLITE_OK) {
      sqlite3_mutex_leave(mutex);
      return false;
   }
   sqlite3_stmt *q = NULL;
   bool ok = false;
   const char *stage = "prepare profile";

   if (sqlite3_prepare_v2(client_db,
                          "INSERT INTO audio_profiles(name,updated) VALUES(?1,strftime('%s','now'))"
                          " ON CONFLICT(name) DO UPDATE SET updated=excluded.updated",
                          -1, &q, NULL) != SQLITE_OK) {
      goto done;
   }
   sqlite3_bind_text(q, 1, name, -1, SQLITE_TRANSIENT);
   ok = sqlite3_step(q) == SQLITE_DONE;
   sqlite3_finalize(q);
   q = NULL;

   stage = "replace existing routes";

   if (!ok || sqlite3_prepare_v2(client_db, "DELETE FROM audio_profile_routes WHERE profile=?1 COLLATE NOCASE", -1, &q, NULL) != SQLITE_OK) {
      goto done;
   }
   sqlite3_bind_text(q, 1, name, -1, SQLITE_TRANSIENT);
   ok = sqlite3_step(q) == SQLITE_DONE;
   sqlite3_finalize(q);
   q = NULL;

   stage = "insert routes";

   if (!ok || sqlite3_prepare_v2(client_db, "INSERT INTO audio_profile_routes(profile,stream_id,route) VALUES(?1,?2,?3)", -1, &q, NULL) != SQLITE_OK) {
      goto done;
   }

   for (size_t i = 0; i < count; i++) {
      if (!ids[i] || !*ids[i] || routes[i] == '\0' || !strchr("SLRM", routes[i])) {
         g_warning("Audio preset '%s' contains invalid routing entry %zu (id=%s, route=%u)", name, i, ids[i] ? ids[i] : "(null)", (unsigned char)routes[i]);
         ok = false;
         break;
      }
      char route[2] = {routes[i], 0};
      sqlite3_reset(q);
      sqlite3_clear_bindings(q);
      sqlite3_bind_text(q, 1, name, -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(q, 2, ids[i], -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(q, 3, route, -1, SQLITE_TRANSIENT);

      if (sqlite3_step(q) != SQLITE_DONE) {
         ok = false;
         break;
      }
   }

done:
   sqlite3_finalize(q);

   if (ok) {
      stage = "commit";
      ok = sqlite3_exec(client_db, "RELEASE audio_profile_save", NULL, NULL, NULL) == SQLITE_OK;
   }

   if (!ok) {
      g_warning("Audio preset '%s' SQLite %s failed: %s (code %d)", name, stage, sqlite3_errmsg(client_db), sqlite3_errcode(client_db));
      sqlite3_exec(client_db, "ROLLBACK TO audio_profile_save; RELEASE audio_profile_save", NULL, NULL, NULL);
   }

   sqlite3_mutex_leave(mutex);
   return ok;
}

char *rrclient_database_vfo_layout_load(void) {
   if (!client_db) {
      return NULL;
   }
   sqlite3_stmt *q = NULL;
   char *order = NULL;

   if (sqlite3_prepare_v2(client_db, "SELECT value FROM client_settings WHERE key='ui.vfo.dock-order'", -1, &q, NULL) == SQLITE_OK &&
       sqlite3_step(q) == SQLITE_ROW) {
      const char *value = (const char *)sqlite3_column_text(q, 0);

      if (value) {
         order = g_strdup(value);
      }
   }
   sqlite3_finalize(q);

   return order;
}

bool rrclient_database_vfo_layout_save(const char *order) {
   if (!client_db || !order) {
      return false;
   }
   sqlite3_stmt *q = NULL;

   if (sqlite3_prepare_v2(client_db,
                          "INSERT INTO client_settings(key,value) VALUES('ui.vfo.dock-order',?1)"
                          " ON CONFLICT(key) DO UPDATE SET value=excluded.value",
                          -1, &q, NULL) != SQLITE_OK) {
      return false;
   }
   sqlite3_bind_text(q, 1, order, -1, SQLITE_TRANSIENT);
   bool ok = sqlite3_step(q) == SQLITE_DONE;
   sqlite3_finalize(q);

   return ok;
}

bool rrclient_database_audio_profile_delete(const char *name) {
   if (!client_db || !name || !*name) {
      return false;
   }
   sqlite3_stmt *q = NULL;

   if (sqlite3_prepare_v2(client_db, "DELETE FROM audio_profiles WHERE name=?1", -1, &q, NULL) != SQLITE_OK) {
      return false;
   }
   sqlite3_bind_text(q, 1, name, -1, SQLITE_TRANSIENT);
   bool ok = sqlite3_step(q) == SQLITE_DONE && sqlite3_changes(client_db) > 0;
   sqlite3_finalize(q);

   return ok;
}

void rrclient_database_audio_profile_list(void (*cb)(const char *, void *), void *user) {
   if (!client_db || !cb) {
      return;
   }
   sqlite3_stmt *q = NULL;

   if (sqlite3_prepare_v2(client_db, "SELECT name FROM audio_profiles ORDER BY name COLLATE NOCASE", -1, &q, NULL) != SQLITE_OK) {
      return;
   }
   while (sqlite3_step(q) == SQLITE_ROW) {
      cb((const char *)sqlite3_column_text(q, 0), user);
   }
   sqlite3_finalize(q);
}

void rrclient_database_audio_profile_load(const char *name, void (*cb)(const char *, char, void *), void *user) {
   if (!client_db || !name || !cb) {
      return;
   }
   sqlite3_stmt *q = NULL;

   if (sqlite3_prepare_v2(client_db, "SELECT stream_id,route FROM audio_profile_routes WHERE profile=?1 COLLATE NOCASE ORDER BY stream_id", -1, &q, NULL) !=
       SQLITE_OK) {
      return;
   }
   sqlite3_bind_text(q, 1, name, -1, SQLITE_TRANSIENT);
   while (sqlite3_step(q) == SQLITE_ROW) {
      const char *id = (const char *)sqlite3_column_text(q, 0);
      const char *route = (const char *)sqlite3_column_text(q, 1);

      if (id && route && route[0] && strchr("SLRM", route[0])) {
         cb(id, route[0], user);
      }
   }
   sqlite3_finalize(q);
}

/* Portable receiver-independent memories stored in the client's own SQLite
 * database; no server or VFO is associated with the saved preset. */
bool rr_channel_preset_valid(const rr_channel_preset_t *p) {
   if (!p || !p->group[0] || !p->name[0] || !p->mode[0] || p->slot > 99999 || p->frequency_hz == 0 || p->frequency_hz > 99999999999ULL ||
       p->bandwidth_hz > 10000000 || p->tx_power > 10000 || !g_utf8_validate(p->group, -1, NULL) || !g_utf8_validate(p->name, -1, NULL) ||
       !g_utf8_validate(p->mode, -1, NULL) || !g_utf8_validate(p->notes, -1, NULL)) {
      return false;
   }
   return true;
}
static void channel_bind(sqlite3_stmt *q, const rr_channel_preset_t *p) {
   sqlite3_bind_text(q, 1, p->group, -1, SQLITE_TRANSIENT);
   sqlite3_bind_int(q, 2, (int)p->slot);
   sqlite3_bind_text(q, 3, p->name, -1, SQLITE_TRANSIENT);
   sqlite3_bind_int64(q, 4, (sqlite3_int64)p->frequency_hz);
   sqlite3_bind_text(q, 5, p->mode, -1, SQLITE_TRANSIENT);
   sqlite3_bind_int(q, 6, (int)p->bandwidth_hz);
   sqlite3_bind_int(q, 7, (int)p->tx_power);
   sqlite3_bind_text(q, 8, p->notes, -1, SQLITE_TRANSIENT);
}
static bool channel_save_unlocked(const rr_channel_preset_t *p) {
   sqlite3_stmt *q = NULL;
   if (sqlite3_prepare_v2(client_db,
                          "INSERT INTO channel_presets(group_name,slot,name,frequency_hz,mode,"
                          "bandwidth_hz,tx_power,notes) VALUES(?1,?2,?3,?4,?5,?6,?7,?8)"
                          " ON CONFLICT(group_name,slot) DO UPDATE SET name=excluded.name,"
                          "frequency_hz=excluded.frequency_hz,mode=excluded.mode,"
                          "bandwidth_hz=excluded.bandwidth_hz,tx_power=excluded.tx_power,"
                          "notes=excluded.notes",
                          -1, &q, NULL) != SQLITE_OK) {
      return false;
   }
   channel_bind(q, p);
   bool ok = sqlite3_step(q) == SQLITE_DONE;
   sqlite3_finalize(q);
   return ok;
}
bool rr_channel_preset_save(const rr_channel_preset_t *p) {
   return client_db && !backup_imported && rr_channel_preset_valid(p) && channel_save_unlocked(p);
}
static void channel_read(sqlite3_stmt *q, int offset, rr_channel_preset_t *p) {
   memset(p, 0, sizeof(*p));
   g_strlcpy(p->group, (const char *)sqlite3_column_text(q, offset), sizeof(p->group));
   p->slot = (unsigned)sqlite3_column_int(q, offset + 1);
   g_strlcpy(p->name, (const char *)sqlite3_column_text(q, offset + 2), sizeof(p->name));
   p->frequency_hz = (uint64_t)sqlite3_column_int64(q, offset + 3);
   g_strlcpy(p->mode, (const char *)sqlite3_column_text(q, offset + 4), sizeof(p->mode));
   p->bandwidth_hz = (unsigned)sqlite3_column_int(q, offset + 5);
   p->tx_power = (unsigned)sqlite3_column_int(q, offset + 6);
   const char *notes = (const char *)sqlite3_column_text(q, offset + 7);
   if (notes) {
      g_strlcpy(p->notes, notes, sizeof(p->notes));
   }
}
bool rr_channel_preset_load(const char *group, unsigned slot, rr_channel_preset_t *out) {
   if (!client_db || !group || !out) {
      return false;
   }
   sqlite3_stmt *q = NULL;
   bool found = false;
   if (sqlite3_prepare_v2(client_db,
                          "SELECT group_name,slot,name,frequency_hz,mode,bandwidth_hz,tx_power,notes"
                          " FROM channel_presets WHERE group_name=?1 AND slot=?2",
                          -1, &q, NULL) == SQLITE_OK) {
      sqlite3_bind_text(q, 1, group, -1, SQLITE_TRANSIENT);
      sqlite3_bind_int(q, 2, (int)slot);
      if (sqlite3_step(q) == SQLITE_ROW) {
         channel_read(q, 0, out);
         found = true;
      }
   }
   sqlite3_finalize(q);
   return found;
}
bool rr_channel_preset_delete(const char *group, unsigned slot) {
   if (!client_db || backup_imported || !group) {
      return false;
   }
   sqlite3_stmt *q = NULL;
   bool ok = false;
   if (sqlite3_prepare_v2(client_db, "DELETE FROM channel_presets WHERE group_name=?1 AND slot=?2", -1, &q, NULL) == SQLITE_OK) {
      sqlite3_bind_text(q, 1, group, -1, SQLITE_TRANSIENT);
      sqlite3_bind_int(q, 2, (int)slot);
      ok = sqlite3_step(q) == SQLITE_DONE;
   }
   sqlite3_finalize(q);
   return ok;
}
/* Move a single stored memory, never replacing a destination row. SQLite
 * holds the entire operation in one transaction so both group and slot
 * remain unchanged on failure, including a full destination group. */
static bool channel_group_valid(const char *name);
bool rr_channel_preset_move(const char *group, unsigned slot,
                            const char *destination_group, unsigned *new_slot) {
   if (!client_db || backup_imported || !group || !*group ||
       !channel_group_valid(destination_group) || slot > 99999 ||
       !g_ascii_strcasecmp(group, destination_group)) return false;
   if (sqlite3_exec(client_db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK)
      return false;
   sqlite3_stmt *q = NULL;
   bool ok = sqlite3_prepare_v2(client_db,
      "SELECT 1 FROM channel_presets WHERE group_name=?1 AND slot=?2",
      -1, &q, NULL) == SQLITE_OK;
   if (ok) {
      sqlite3_bind_text(q, 1, group, -1, SQLITE_TRANSIENT);
      sqlite3_bind_int(q, 2, (int)slot);
      ok = sqlite3_step(q) == SQLITE_ROW;
   }
   sqlite3_finalize(q); q = NULL;
   /* The destination must already exist, except for built-in Ungrouped. */
   if (ok && g_ascii_strcasecmp(destination_group, "Ungrouped")) {
      ok = sqlite3_prepare_v2(client_db,
         "SELECT 1 FROM channel_preset_groups WHERE name=?1 UNION "
         "SELECT 1 FROM channel_presets WHERE group_name=?1 LIMIT 1",
         -1, &q, NULL) == SQLITE_OK;
      if (ok) {
         sqlite3_bind_text(q, 1, destination_group, -1, SQLITE_TRANSIENT);
         ok = sqlite3_step(q) == SQLITE_ROW;
      }
      sqlite3_finalize(q); q = NULL;
   }
   gboolean *used = g_new0(gboolean, 100000);
   if (ok) {
      ok = sqlite3_prepare_v2(client_db,
         "SELECT slot FROM channel_presets WHERE group_name=?1",
         -1, &q, NULL) == SQLITE_OK;
      if (ok) {
         sqlite3_bind_text(q, 1, destination_group, -1, SQLITE_TRANSIENT);
         int rc;
         while ((rc = sqlite3_step(q)) == SQLITE_ROW) {
            int occupied = sqlite3_column_int(q, 0);
            if (occupied >= 0 && occupied < 100000) used[occupied] = TRUE;
         }
         ok = rc == SQLITE_DONE;
      }
      sqlite3_finalize(q); q = NULL;
   }
   unsigned destination_slot = slot;
   if (ok && used[destination_slot]) {
      destination_slot = 0;
      while (destination_slot < 100000 && used[destination_slot])
         destination_slot++;
      if (destination_slot == 100000) ok = false;
   }
   g_free(used);
   if (ok) {
      ok = sqlite3_prepare_v2(client_db,
         "UPDATE channel_presets SET group_name=?1, slot=?2 "
         "WHERE group_name=?3 AND slot=?4", -1, &q, NULL) == SQLITE_OK;
      if (ok) {
         sqlite3_bind_text(q, 1, destination_group, -1, SQLITE_TRANSIENT);
         sqlite3_bind_int(q, 2, (int)destination_slot);
         sqlite3_bind_text(q, 3, group, -1, SQLITE_TRANSIENT);
         sqlite3_bind_int(q, 4, (int)slot);
         ok = sqlite3_step(q) == SQLITE_DONE &&
              sqlite3_changes(client_db) == 1;
      }
      sqlite3_finalize(q);
   }
   if (ok) ok = sqlite3_exec(client_db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
   if (!ok) sqlite3_exec(client_db, "ROLLBACK", NULL, NULL, NULL);
   if (ok && new_slot) *new_slot = destination_slot;
   return ok;
}
void rr_channel_preset_foreach(rr_channel_preset_visitor visitor, void *user) {
   if (!client_db || !visitor) {
      return;
   }
   sqlite3_stmt *q = NULL;
   if (sqlite3_prepare_v2(client_db,
                          "SELECT group_name,slot,name,frequency_hz,mode,bandwidth_hz,tx_power,notes"
                          " FROM channel_presets ORDER BY group_name COLLATE NOCASE,slot",
                          -1, &q, NULL) != SQLITE_OK) {
      return;
   }
   while (sqlite3_step(q) == SQLITE_ROW) {
      rr_channel_preset_t p;
      channel_read(q, 0, &p);
      visitor(&p, user);
   }
   sqlite3_finalize(q);
}
/* Seed packaged templates without treating their slot numbers as identity.
 * Match complete memory content within a group, ignoring the JSON slot.
 * If the desired slot is occupied, place a new memory in the next free slot.
 * All checks and additions share one transaction, including in-file duplicates. */
bool rr_channel_preset_seed_many(const rr_channel_preset_t *items, size_t count) {
   if (!client_db || backup_imported || (!items && count) || count > 10000) return false;
   for (size_t i = 0; i < count; i++)
      if (!rr_channel_preset_valid(&items[i])) return false;
   if (sqlite3_exec(client_db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) return false;
   sqlite3_stmt *match = NULL, *occupied = NULL, *insert = NULL;
   bool ok =
      sqlite3_prepare_v2(client_db,
         "SELECT 1 FROM channel_presets WHERE group_name=?1 AND name=?2 AND "
         "frequency_hz=?3 AND mode=?4 AND bandwidth_hz=?5 AND tx_power=?6 "
         "AND notes=?7 LIMIT 1", -1, &match, NULL) == SQLITE_OK &&
      sqlite3_prepare_v2(client_db,
         "SELECT 1 FROM channel_presets WHERE group_name=?1 AND slot=?2 LIMIT 1",
         -1, &occupied, NULL) == SQLITE_OK &&
      sqlite3_prepare_v2(client_db,
         "INSERT INTO channel_presets(group_name,slot,name,frequency_hz,mode,"
         "bandwidth_hz,tx_power,notes) VALUES(?1,?2,?3,?4,?5,?6,?7,?8)",
         -1, &insert, NULL) == SQLITE_OK;
   for (size_t i = 0; i < count && ok; i++) {
      const rr_channel_preset_t *p = &items[i];
      sqlite3_reset(match);
      sqlite3_clear_bindings(match);
      sqlite3_bind_text(match, 1, p->group, -1, SQLITE_TRANSIENT);
      sqlite3_bind_text(match, 2, p->name, -1, SQLITE_TRANSIENT);
      sqlite3_bind_int64(match, 3, (sqlite3_int64)p->frequency_hz);
      sqlite3_bind_text(match, 4, p->mode, -1, SQLITE_TRANSIENT);
      sqlite3_bind_int(match, 5, (int)p->bandwidth_hz);
      sqlite3_bind_int(match, 6, (int)p->tx_power);
      sqlite3_bind_text(match, 7, p->notes, -1, SQLITE_TRANSIENT);
      int result = sqlite3_step(match);
      if (result == SQLITE_ROW) continue;
      if (result != SQLITE_DONE) { ok = false; break; }

      /* Preserve the template slot if available; otherwise find an unused
       * slot in the same group, never overwriting a user's existing row. */
      unsigned slot = p->slot;
      for (unsigned tries = 0; tries < 100000; tries++) {
         sqlite3_reset(occupied);
         sqlite3_clear_bindings(occupied);
         sqlite3_bind_text(occupied, 1, p->group, -1, SQLITE_TRANSIENT);
         sqlite3_bind_int(occupied, 2, (int)slot);
         result = sqlite3_step(occupied);
         if (result == SQLITE_DONE) break;
         if (result != SQLITE_ROW) { ok = false; break; }
         slot = (slot + 1) % 100000;
      }
      if (!ok) break;
      sqlite3_reset(occupied);
      sqlite3_clear_bindings(occupied);
      sqlite3_bind_text(occupied, 1, p->group, -1, SQLITE_TRANSIENT);
      sqlite3_bind_int(occupied, 2, (int)slot);
      if (sqlite3_step(occupied) != SQLITE_DONE) { ok = false; break; }
      rr_channel_preset_t copy = *p;
      copy.slot = slot;
      sqlite3_reset(insert);
      sqlite3_clear_bindings(insert);
      channel_bind(insert, &copy);
      ok = sqlite3_step(insert) == SQLITE_DONE;
   }
   sqlite3_finalize(match);
   sqlite3_finalize(occupied);
   sqlite3_finalize(insert);
   if (ok) ok = sqlite3_exec(client_db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
   if (!ok) sqlite3_exec(client_db, "ROLLBACK", NULL, NULL, NULL);
   return ok;
}

/* Empty groups persist independently from their memory rows.
 * Existing installations may have rows without entries in this table. */
static bool channel_group_valid(const char *name) {
   if (!name || !*name || strlen(name) >= sizeof(((rr_channel_preset_t *)0)->group) ||
       !g_utf8_validate(name, -1, NULL) || g_ascii_isspace(name[0]) ||
       g_ascii_isspace(name[strlen(name)-1])) return false;
   for (const unsigned char *p = (const unsigned char *)name; *p; p++)
      if (*p < 32 || *p == 127) return false;
   return true;
}
void rr_channel_group_foreach(rr_channel_group_visitor visitor, void *user) {
   if (!client_db || !visitor) return;
   sqlite3_stmt *q = NULL;
   if (sqlite3_prepare_v2(client_db,
        "SELECT name FROM channel_preset_groups UNION "
        "SELECT group_name FROM channel_presets ORDER BY 1 COLLATE NOCASE",
        -1, &q, NULL) != SQLITE_OK) return;
   while (sqlite3_step(q) == SQLITE_ROW)
      visitor((const char *)sqlite3_column_text(q, 0), user);
   sqlite3_finalize(q);
}
bool rr_channel_group_create(const char *name) {
   if (!client_db || backup_imported || !channel_group_valid(name)) return false;
   sqlite3_stmt *q = NULL, *check = NULL;
   bool exists = true;
   if (sqlite3_prepare_v2(client_db,
       "SELECT 1 FROM channel_preset_groups WHERE name=?1 UNION "
       "SELECT 1 FROM channel_presets WHERE group_name=?1 LIMIT 1",
       -1, &check, NULL) == SQLITE_OK) {
      sqlite3_bind_text(check, 1, name, -1, SQLITE_TRANSIENT);
      exists = sqlite3_step(check) != SQLITE_DONE;
   }
   sqlite3_finalize(check);
   if (exists) return false;
   bool ok = sqlite3_prepare_v2(client_db,
       "INSERT INTO channel_preset_groups(name) VALUES(?1)", -1, &q, NULL) == SQLITE_OK;
   if (ok) {
      sqlite3_bind_text(q, 1, name, -1, SQLITE_TRANSIENT);
      ok = sqlite3_step(q) == SQLITE_DONE;
   }
   sqlite3_finalize(q);
   return ok;
}
bool rr_channel_group_rename(const char *old_name, const char *new_name) {
   if (!client_db || backup_imported || !channel_group_valid(old_name) ||
       !channel_group_valid(new_name) || !g_ascii_strcasecmp(old_name, new_name)) return false;
   if (sqlite3_exec(client_db,"BEGIN IMMEDIATE",NULL,NULL,NULL) != SQLITE_OK) return false;
   sqlite3_stmt *q=NULL;
   bool ok=sqlite3_prepare_v2(client_db,
      "INSERT INTO channel_preset_groups(name) "
      "SELECT ?1 WHERE EXISTS(SELECT 1 FROM channel_preset_groups WHERE name=?2 "
      "UNION SELECT 1 FROM channel_presets WHERE group_name=?2) "
      "AND NOT EXISTS(SELECT 1 FROM channel_preset_groups WHERE name=?1 "
      "UNION SELECT 1 FROM channel_presets WHERE group_name=?1)",
      -1,&q,NULL)==SQLITE_OK;
   if (ok) {
      sqlite3_bind_text(q,1,new_name,-1,SQLITE_TRANSIENT);
      sqlite3_bind_text(q,2,old_name,-1,SQLITE_TRANSIENT);
      ok=sqlite3_step(q)==SQLITE_DONE && sqlite3_changes(client_db)==1;
   }
   sqlite3_finalize(q); q=NULL;
   if(ok) {
      ok=sqlite3_prepare_v2(client_db,"UPDATE channel_presets SET group_name=?1 WHERE group_name=?2",-1,&q,NULL)==SQLITE_OK;
      if(ok) {
         sqlite3_bind_text(q,1,new_name,-1,SQLITE_TRANSIENT);
         sqlite3_bind_text(q,2,old_name,-1,SQLITE_TRANSIENT);
         ok=sqlite3_step(q)==SQLITE_DONE;
      }
      sqlite3_finalize(q); q=NULL;
   }
   if(ok) {
      ok=sqlite3_prepare_v2(client_db,"DELETE FROM channel_preset_groups WHERE name=?1",-1,&q,NULL)==SQLITE_OK;
      if(ok) {
         sqlite3_bind_text(q,1,old_name,-1,SQLITE_TRANSIENT);
         ok=sqlite3_step(q)==SQLITE_DONE;
      }
      sqlite3_finalize(q);
   }
   if(ok) ok=sqlite3_exec(client_db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK;
   if(!ok) sqlite3_exec(client_db,"ROLLBACK",NULL,NULL,NULL);
   return ok;
}
/* Ungrouped is a permanent destination; deleting a group moves its memories,
 * allocating free destination slots to avoid overwriting existing entries.
 * All changes succeed together or roll back together. */
bool rr_channel_group_delete(const char *name) {
   if (!client_db || backup_imported || !channel_group_valid(name) ||
       !g_ascii_strcasecmp(name, "Ungrouped")) return false;
   if (sqlite3_exec(client_db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) return false;
   sqlite3_stmt *q = NULL;
   gboolean *used = g_new0(gboolean, 100000);
   bool ok = sqlite3_prepare_v2(client_db,
       "INSERT OR IGNORE INTO channel_preset_groups(name) VALUES('Ungrouped')",
       -1, &q, NULL) == SQLITE_OK;
   if (ok) ok = sqlite3_step(q) == SQLITE_DONE;
   sqlite3_finalize(q); q = NULL;
   if (ok) ok = sqlite3_prepare_v2(client_db,
       "SELECT slot FROM channel_presets WHERE group_name='Ungrouped'",
       -1, &q, NULL) == SQLITE_OK;
   if (ok) {
      int rc;
      while ((rc = sqlite3_step(q)) == SQLITE_ROW) {
         int slot = sqlite3_column_int(q, 0);
         if (slot >= 0 && slot < 100000) used[slot] = TRUE;
      }
      ok = rc == SQLITE_DONE;
   }
   sqlite3_finalize(q); q = NULL;
   if (ok) ok = sqlite3_prepare_v2(client_db,
       "SELECT slot FROM channel_presets WHERE group_name=?1 ORDER BY slot",
       -1, &q, NULL) == SQLITE_OK;
   GArray *slots = g_array_new(FALSE, FALSE, sizeof(int));
   if (ok) {
      sqlite3_bind_text(q, 1, name, -1, SQLITE_TRANSIENT);
      int rc;
      while ((rc = sqlite3_step(q)) == SQLITE_ROW) {
         int slot = sqlite3_column_int(q, 0);
         g_array_append_val(slots, slot);
      }
      ok = rc == SQLITE_DONE;
   }
   sqlite3_finalize(q); q = NULL;
   if (ok) ok = sqlite3_prepare_v2(client_db,
       "UPDATE channel_presets SET group_name='Ungrouped', slot=?1 "
       "WHERE group_name=?2 AND slot=?3", -1, &q, NULL) == SQLITE_OK;
   unsigned next = 0;
   for (guint i = 0; i < slots->len && ok; i++) {
      int old_slot = g_array_index(slots, int, i);
      int dest = old_slot;
      if (dest < 0 || dest >= 100000 || used[dest]) {
         while (next < 100000 && used[next]) next++;
         if (next == 100000) { ok = false; break; }
         dest = (int)next;
      }
      used[dest] = TRUE;
      sqlite3_reset(q);
      sqlite3_clear_bindings(q);
      sqlite3_bind_int(q, 1, dest);
      sqlite3_bind_text(q, 2, name, -1, SQLITE_TRANSIENT);
      sqlite3_bind_int(q, 3, old_slot);
      ok = sqlite3_step(q) == SQLITE_DONE && sqlite3_changes(client_db) == 1;
   }
   sqlite3_finalize(q); q = NULL;
   g_array_unref(slots);
   g_free(used);
   if (ok) {
      ok = sqlite3_prepare_v2(client_db,
           "DELETE FROM channel_preset_groups WHERE name=?1",
           -1, &q, NULL) == SQLITE_OK;
      if (ok) {
         sqlite3_bind_text(q, 1, name, -1, SQLITE_TRANSIENT);
         ok = sqlite3_step(q) == SQLITE_DONE;
      }
      sqlite3_finalize(q);
   }
   if (ok) ok = sqlite3_exec(client_db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
   if (!ok) sqlite3_exec(client_db, "ROLLBACK", NULL, NULL, NULL);
   return ok;
}

/* Import all records atomically, including replacement of the prior library. */
bool rr_channel_preset_replace_many(const rr_channel_preset_t *items, size_t count, bool replace) {
   if (!client_db || backup_imported || (!items && count) || count > 10000) {
      return false;
   }
   for (size_t i = 0; i < count; i++) {
      if (!rr_channel_preset_valid(&items[i])) {
         return false;
      }
   }
   if (sqlite3_exec(client_db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) {
      return false;
   }
   /* Import never deletes unrelated memories. Without replace, keep existing
    * group/slot values; with replace, update only matching group/slot rows. */
   bool ok = true;
   sqlite3_stmt *insert = NULL;
   if (!replace) {
      ok = sqlite3_prepare_v2(client_db,
                              "INSERT OR IGNORE INTO channel_presets(group_name,slot,name,frequency_hz,"
                              "mode,bandwidth_hz,tx_power,notes) VALUES(?1,?2,?3,?4,?5,?6,?7,?8)",
                              -1, &insert, NULL) == SQLITE_OK;
   }
   for (size_t i = 0; i < count && ok; i++) {
      if (replace) {
         ok = channel_save_unlocked(&items[i]);
      } else {
         sqlite3_reset(insert);
         sqlite3_clear_bindings(insert);
         channel_bind(insert, &items[i]);
         ok = sqlite3_step(insert) == SQLITE_DONE;
      }
   }
   sqlite3_finalize(insert);
   if (ok) {
      ok = sqlite3_exec(client_db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
   }
   if (!ok) {
      sqlite3_exec(client_db, "ROLLBACK", NULL, NULL, NULL);
   }
   return ok;
}
