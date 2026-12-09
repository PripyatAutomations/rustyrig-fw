/* RustyScript core host adapter. No GTK or server database access.
 * SPDX-License-Identifier: GPL-2.0-only */
#include <rrscript/host.h>
#include <rrscript/sequence.h>
#include <rrscript/audio.h>
#include <rrclient/script.gui.h>
#ifdef __RRCLI
#include <rrclient/hotkeys.h>
#endif
#include <librustyscript/runtime.h>
/* Optional accessor: an installed older -dev header must not break the
 * compilation of rrclient. The new runtime is still required to load the
 * mandatory three-argument script() syntax. */
#if defined(__GNUC__)
extern const char *rrs_vm_binding_description(const rrs_vm_t *, size_t) __attribute__((weak));
#else
extern const char *rrs_vm_binding_description(const rrs_vm_t *, size_t);
#endif
#include <librustyaxe/core.h>
#include <librustyaxe/event-bus.h>
#include <librustyaxe/json.h>
#include <glib.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <glib/gstdio.h>
#include <sys/stat.h>
#include <math.h>
#include <curl/curl.h>

typedef struct script_file script_file_t;
typedef struct event_subscription {
   rr_event_token_t token;
   gpointer dispatch_key; /* Stable generation key, never a freed pointer. */
   script_file_t *owner;
   char *name;
   struct event_subscription *next;
} event_subscription_t;
struct script_file {
   rrs_vm_t *vm;
   char *filename;
   char *name;
   bool client;
   bool activated; /* Lifecycle events run only for an installed script. */
   bool borrowed_gui_owner; /* Wizard page shares controller widgets. */
   char gui_owner[32];
   GRecMutex mutex; /* Nested synchronous event emissions must not deadlock. */
   event_subscription_t *subscriptions;
   GHashTable *vars, *timers, *http_jobs;
   rrscript_sequence_t *sequence;
   rrscript_audio_t *audio;
   char *state_namespace;
   /* Repeated failing event invocations must not flood user logs. */
   char *last_error_key;
   gint64 last_error_at;
   unsigned suppressed_errors;
   struct rrscript_host *host;
};
struct rrscript_host {
   GPtrArray *scripts;
   bool client;
   char *root;
   rrscript_host_register_fn register_host;
   GHashTable *namespaces; /* named shared state tables; live for host lifetime */
   GRecMutex state_mutex;  /* shared tables can be touched by different script VMs */
   script_file_t *console;
};
/* Script identities are generation-scoped, opaque and independent of memory
 * addresses. No native frontend receives a VM or a GTK pointer. */
static GHashTable *script_vm_owners;
static GMutex script_vm_owners_mutex;
/* A queued bus delivery must never dereference a script subscription that
 * was unloaded while the event was in flight. Keys are never reused. */
static GRecMutex script_subscriptions_mutex;
static gsize script_subscriptions_ready;
static GHashTable *script_subscriptions;
static guintptr next_subscription_key;
static void script_subscriptions_lock(void) {
   if (g_once_init_enter(&script_subscriptions_ready)) {
      g_rec_mutex_init(&script_subscriptions_mutex);
      g_once_init_leave(&script_subscriptions_ready, 1);
   }
   g_rec_mutex_lock(&script_subscriptions_mutex);
}
static void script_subscriptions_unlock(void) {
   g_rec_mutex_unlock(&script_subscriptions_mutex);
}

static guint64 next_gui_owner;
/* Wizard pages are independently loaded ordinary scripts. They may join the
 * packaged wizard controller's GUI owner, but cannot select arbitrary owners.
 * The authoritative server still checks every administrative request. */
bool rrscript_host_wizard_attach(rrs_vm_t *vm) {
   bool ok = false;
   g_mutex_lock(&script_vm_owners_mutex);
   script_file_t *page = script_vm_owners ? g_hash_table_lookup(script_vm_owners, vm) : NULL;
   if (page && page->client && g_str_has_prefix(page->name, "cfgwizard/")) {
      for (guint i = 0; i < page->host->scripts->len; i++) {
         script_file_t *controller = g_ptr_array_index(page->host->scripts, i);
         if ((!strcmp(controller->name, "cfgwizard.rrs") ||
              !strcmp(controller->name, "autoload/cfgwizard.rrs")) && controller->activated) {
            g_strlcpy(page->gui_owner, controller->gui_owner, sizeof(page->gui_owner));
            page->borrowed_gui_owner = true;
            ok = true;
            break;
         }
      }
   }
   g_mutex_unlock(&script_vm_owners_mutex);
   return ok;
}
bool rrscript_host_vm_owner(rrs_vm_t *vm, char owner[32]) {
   g_mutex_lock(&script_vm_owners_mutex);
   script_file_t *script = script_vm_owners ? g_hash_table_lookup(script_vm_owners, vm) : NULL;
   if (script) {
      g_strlcpy(owner, script->gui_owner, 32);
   }
   g_mutex_unlock(&script_vm_owners_mutex);
   return script != NULL;
}
/* Runtime callback userdata is void*, so use writable-lifetime labels. */
static void script_diagnostic(const char *path, const char *handler, const char *message, unsigned severity);
static char script_log_info[] = "info";
static char script_log_warn[] = "warn";
static rrs_value_t *native_log(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *user) {
   const char *label = user;
   if (argc != 1 || rrs_value_type(argv[0]) != RRS_STRING) {
      rrs_vm_raise(vm, "log expects one char[] argument");
      return NULL;
   }
   unsigned line = 0, column = 0;
   rrs_vm_position(vm, &line, &column);
   char *path = NULL;
   g_mutex_lock(&script_vm_owners_mutex);
   script_file_t *owner = script_vm_owners ? g_hash_table_lookup(script_vm_owners, vm) : NULL;
   if (owner) {
      path = g_strdup(owner->filename);
   }
   g_mutex_unlock(&script_vm_owners_mutex);
   char *detail = line ? g_strdup_printf("line %u:%u: %s", line, column, rrs_value_string(argv[0])) : g_strdup(rrs_value_string(argv[0]));
   script_diagnostic(path ? path : "", label, detail, !strcmp(label, "warn") ? 2 : 1);
   Log(!strcmp(label, "warn") ? LOG_WARN : LOG_INFO, "scripting", "%s: %s", label, detail);
   g_free(detail);
   g_free(path);
   return rrs_null();
}

/* User-owned scripts have ordinary local file access. Read operations have a
 * bounded return value to avoid flooding the VM with multi-megabyte strings. */
static char file_op_read[] = "read";
static char file_op_write[] = "write";
static char file_op_append[] = "append";
static char file_op_exists[] = "exists";
static char file_op_list[] = "list";
static char file_op_rename[] = "rename";
static char file_op_remove[] = "remove";
static char file_op_mkdir[] = "mkdir";
static char file_op_rmdir[] = "rmdir";
static char file_op_copy[] = "copy";
static rrs_value_t *native_file(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *user) {
   const char *op = user;
   int wanted = (!strcmp(op, "write") || !strcmp(op, "append") || !strcmp(op, "rename") || !strcmp(op, "copy")) ? 2 : 1;
   if (argc != wanted) {
      rrs_vm_raise(vm, "file operation requires path[, contents/destination]");
      return NULL;
   }
   for (int i = 0; i < argc; i++) {
      if (rrs_value_type(argv[i]) != RRS_STRING) {
         rrs_vm_raise(vm, "file operation arguments must be strings");
         return NULL;
      }
   }
   const char *path = rrs_value_string(argv[0]);
   if (!path || !*path) {
      rrs_vm_raise(vm, "Empty file path");
      return NULL;
   }
   if (!strcmp(op, "exists")) {
      return rrs_boolean(g_file_test(path, G_FILE_TEST_EXISTS));
   }
   if (!strcmp(op, "read")) {
      GStatBuf st;
      if (g_stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > 1024 * 1024) {
         rrs_vm_raise(vm, "File missing, not regular, or exceeds 1 MiB");
         return NULL;
      }
      char *data = NULL;
      gsize len = 0;
      if (!g_file_get_contents(path, &data, &len, NULL) || !g_utf8_validate(data, len, NULL)) {
         g_free(data);
         rrs_vm_raise(vm, "Unable to read UTF-8 file");
         return NULL;
      }
      rrs_value_t *out = rrs_string(data);
      g_free(data);
      return out;
   }
   if (!strcmp(op, "list")) {
      GDir *dir = g_dir_open(path, 0, NULL);
      if (!dir) {
         rrs_vm_raise(vm, "Cannot list directory");
         return NULL;
      }
      GString *items = g_string_new("");
      const char *name;
      while ((name = g_dir_read_name(dir))) {
         if (items->len + strlen(name) + 2 > 65536) {
            break;
         }
         g_string_append(items, name);
         g_string_append_c(items, '\n');
      }
      g_dir_close(dir);
      rrs_value_t *out = rrs_string(items->str);
      g_string_free(items, TRUE);
      return out;
   }
   if (!strcmp(op, "mkdir")) {
      if (g_mkdir_with_parents(path, 0700) != 0) {
         rrs_vm_raise(vm, "Cannot create directory");
         return NULL;
      }
      return rrs_boolean(true);
   }
   if (!strcmp(op, "rmdir")) {
      if (g_rmdir(path) != 0) {
         rrs_vm_raise(vm, "Cannot remove directory");
         return NULL;
      }
      return rrs_boolean(true);
   }
   if (!strcmp(op, "copy")) {
      const char *dest = rrs_value_string(argv[1]);
      GStatBuf st;
      if (g_stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > 16 * 1024 * 1024) {
         rrs_vm_raise(vm, "Copy source must be a regular file (maximum 16 MiB)");
         return NULL;
      }
      char *bytes = NULL;
      gsize size = 0;
      bool ok = g_file_get_contents(path, &bytes, &size, NULL) && g_file_set_contents(dest, bytes, size, NULL);
      g_free(bytes);
      if (!ok) {
         rrs_vm_raise(vm, "Copy failed");
         return NULL;
      }
      return rrs_boolean(true);
   }
   if (!strcmp(op, "remove")) {
      if (g_remove(path) != 0) {
         rrs_vm_raise(vm, "Cannot remove file");
         return NULL;
      }
      return rrs_boolean(true);
   }
   if (!strcmp(op, "rename")) {
      if (g_rename(path, rrs_value_string(argv[1])) != 0) {
         rrs_vm_raise(vm, "Cannot rename/move file");
         return NULL;
      }
      return rrs_boolean(true);
   }
   const char *value = rrs_value_string(argv[1]);
   if (!strcmp(op, "write")) {
      if (!g_file_set_contents(path, value, -1, NULL)) {
         rrs_vm_raise(vm, "Cannot write file");
         return NULL;
      }
      return rrs_boolean(true);
   }
   if (!strcmp(op, "append")) {
      FILE *file = g_fopen(path, "ab");
      if (!file) {
         rrs_vm_raise(vm, "Cannot append file");
         return NULL;
      }
      size_t len = strlen(value);
      bool ok = fwrite(value, 1, len, file) == len;
      if (fclose(file) != 0) {
         ok = false;
      }
      if (!ok) {
         rrs_vm_raise(vm, "Append failed");
         return NULL;
      }
      return rrs_boolean(true);
   }
   rrs_vm_raise(vm, "Unknown file operation");
   return NULL;
}

/* Reusable script utilities: neither their state nor timers know about .mac files. */
enum {
   UTIL_REGEX = 1,
   UTIL_CAPTURE,
   UTIL_INT,
   UTIL_CHR,
   UTIL_SLUG,
   UTIL_LINE,
   UTIL_LINES,
   UTIL_NOW,
   UTIL_STAMP,
   UTIL_DATA,
   UTIL_STR,
   UTIL_HASH,
   UTIL_SLICE,
   UTIL_LENGTH,
   UTIL_GET,
   UTIL_SET,
   UTIL_USE,
   UTIL_NAMESPACE,
   UTIL_NAMESPACES,
   UTIL_KEYS,
   UTIL_EVERY,
   UTIL_AFTER,
   UTIL_CANCEL,
   UTIL_DAILY,
   UTIL_DAWN,
   UTIL_DUSK
};
static script_file_t *script_vm_lookup(rrs_vm_t *vm) {
   g_mutex_lock(&script_vm_owners_mutex);
   script_file_t *script = script_vm_owners ? g_hash_table_lookup(script_vm_owners, vm) : NULL;
   g_mutex_unlock(&script_vm_owners_mutex);
   return script;
}

/* Requests own all their data; workers never access a VM, script, or event bus. */
typedef struct {
   char *url, *post, *content_type;
   GString *body;
   char error[CURL_ERROR_SIZE];
   long status;
   gint done, cancelled;
   GThread *thread;
} script_http_job;

static size_t script_http_write(char *data, size_t size, size_t count, void *opaque) {
   script_http_job *j = opaque;
   if (size && count > G_MAXSIZE / size) {
      return 0;
   }
   size_t bytes = size * count;
   if (bytes > 1024 * 1024 - j->body->len) {
      return 0;
   }
   g_string_append_len(j->body, data, bytes);
   return bytes;
}

static int script_http_progress(void *opaque, curl_off_t a, curl_off_t b, curl_off_t c, curl_off_t d) {
   (void)a;
   (void)b;
   (void)c;
   (void)d;
   script_http_job *j = opaque;
   return g_atomic_int_get(&j->cancelled) != 0;
}

static gpointer script_http_worker(gpointer opaque) {
   script_http_job *j = opaque;
   CURL *curl = curl_easy_init();
   if (!curl) {
      g_strlcpy(j->error, "Unable to initialize HTTP request", sizeof(j->error));
   } else {
      struct curl_slist *headers = NULL;
      curl_easy_setopt(curl, CURLOPT_URL, j->url);
#if LIBCURL_VERSION_NUM >= 0x075500
      curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
      curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
#else
      curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
      curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
#endif
      curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
      curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 5000L);
      curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 15000L);
      curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
      curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
      /* Redirects are explicit to avoid leaking POST data across origins. */
      curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
      curl_easy_setopt(curl, CURLOPT_USERAGENT, "RustyScript/1");
      curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, script_http_write);
      curl_easy_setopt(curl, CURLOPT_WRITEDATA, j);
      curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, j->error);
      curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
      curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, script_http_progress);
      curl_easy_setopt(curl, CURLOPT_XFERINFODATA, j);
      if (j->post) {
         char *header = g_strdup_printf("Content-Type: %s", j->content_type);
         headers = curl_slist_append(NULL, header);
         g_free(header);
         curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
         curl_easy_setopt(curl, CURLOPT_POST, 1L);
         curl_easy_setopt(curl, CURLOPT_POSTFIELDS, j->post);
         curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)strlen(j->post));
      }
      CURLcode result = curl_easy_perform(curl);
      curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &j->status);
      if (result != CURLE_OK && !j->error[0]) {
         g_strlcpy(j->error, curl_easy_strerror(result), sizeof(j->error));
      }
      if (result == CURLE_OK && (memchr(j->body->str, 0, j->body->len) || !g_utf8_validate(j->body->str, j->body->len, NULL))) {
         g_strlcpy(j->error, "Response is not UTF-8 text", sizeof(j->error));
         g_string_truncate(j->body, 0);
      }
      curl_slist_free_all(headers);
      curl_easy_cleanup(curl);
   }
   g_atomic_int_set(&j->done, 1);
   return NULL;
}

static void script_http_free(gpointer opaque) {
   script_http_job *j = opaque;
   g_atomic_int_set(&j->cancelled, 1);
   if (j->thread) {
      g_thread_join(j->thread);
   }
   g_free(j->url);
   g_free(j->post);
   g_free(j->content_type);
   g_string_free(j->body, TRUE);
   g_free(j);
}

static bool script_http_put(rrs_value_t *d, const char *key, rrs_value_t *value) {
   bool ok = value && rrs_dict_put(d, key, value);
   rrs_value_free(value);
   return ok;
}

static rrs_value_t *native_script_http(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *user) {
   int op = GPOINTER_TO_INT(user);
   script_file_t *script = script_vm_lookup(vm);
   if (!script) {
      rrs_vm_raise(vm, "Script not active");
      return NULL;
   }
   if ((op == 1 ? (argc != 2 && argc != 3) : argc != 1)) {
      rrs_vm_raise(vm, "net.http.fetch(url), post(url,body[,content_type]), result(id)");
      return NULL;
   }
   for (int i = 0; i < argc; i++) {
      if (rrs_value_type(argv[i]) != RRS_STRING) {
         rrs_vm_raise(vm, "HTTP arguments must be strings");
         return NULL;
      }
   }
   const char *arg = rrs_value_string(argv[0]);
   if (op == 2) {
      script_http_job *j = script->http_jobs ? g_hash_table_lookup(script->http_jobs, arg) : NULL;
      if (!j) {
         rrs_vm_raise(vm, "Unknown HTTP request ID");
         return NULL;
      }
      if (!g_atomic_int_get(&j->done)) {
         return rrs_null();
      }
      rrs_value_t *d = rrs_dictionary();
      bool ok = d && script_http_put(d, "status", rrs_integer(j->status)) && script_http_put(d, "body", rrs_string(j->error[0] ? "" : j->body->str)) &&
                script_http_put(d, "error", j->error[0] ? rrs_string(j->error) : rrs_null());
      g_hash_table_remove(script->http_jobs, arg);
      if (!ok) {
         rrs_value_free(d);
         rrs_vm_raise(vm, "Unable to allocate HTTP result");
         return NULL;
      }
      return d;
   }
   const char *body = op == 1 ? rrs_value_string(argv[1]) : NULL;
   const char *type = argc == 3 ? rrs_value_string(argv[2]) : "application/json";
   if ((!g_str_has_prefix(arg, "http://") && !g_str_has_prefix(arg, "https://")) || strlen(arg) > 4096 || (body && strlen(body) > 1024 * 1024) || !*type ||
       strlen(type) > 256 || strpbrk(type, "\r\n")) {
      rrs_vm_raise(vm, "Invalid HTTP URL, body or content type");
      return NULL;
   }
   if (!script->http_jobs) {
      script->http_jobs = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, script_http_free);
   }
   if (g_hash_table_size(script->http_jobs) >= 4) {
      rrs_vm_raise(vm, "Maximum four outstanding HTTP requests per script; collect results first");
      return NULL;
   }
   static gsize curl_initialized;
   if (g_once_init_enter(&curl_initialized)) {
      CURLcode result = curl_global_init(CURL_GLOBAL_DEFAULT);
      g_once_init_leave(&curl_initialized, result == CURLE_OK ? 1 : 2);
   }
   if (curl_initialized != 1) {
      rrs_vm_raise(vm, "HTTP initialization failed");
      return NULL;
   }
   script_http_job *j = g_new0(script_http_job, 1);
   j->url = g_strdup(arg);
   j->post = g_strdup(body);
   j->content_type = g_strdup(type);
   j->body = g_string_new("");
   GError *error = NULL;
   j->thread = g_thread_try_new("script-http", script_http_worker, j, &error);
   if (!j->thread) {
      script_http_free(j);
      g_clear_error(&error);
      rrs_vm_raise(vm, "Unable to start HTTP worker");
      return NULL;
   }
   char *id = g_uuid_string_random();
   rrs_value_t *value = rrs_string(id);
   g_hash_table_insert(script->http_jobs, id, j);
   return value;
}

/* UTC civil dawn/dusk (sun 6 degrees below horizon) for the calendar date. Calculation is
 * intentionally independent of the host timezone; local wall-clock events
 * are handled separately by the timer graph. */
bool rrscript_timer_solar_altitude_utc(int64_t day_utc, double latitude, double longitude, bool sunrise, double altitude_degrees, int64_t *event_unix) {
   if (!event_unix || !isfinite(latitude) || !isfinite(longitude) || !isfinite(altitude_degrees) || altitude_degrees < -18. || altitude_degrees > 5. ||
       latitude < -90. || latitude > 90. || longitude < -180. || longitude > 180.) {
      return false;
   }
   const double radians = G_PI / 180.;
   int64_t midnight = day_utc - day_utc % 86400;
   if (day_utc < 0 && day_utc % 86400) {
      midnight -= 86400;
   }
   GDateTime *date = g_date_time_new_from_unix_utc(midnight);
   if (!date) {
      return false;
   }
   double n = (double)g_date_time_get_day_of_year(date);
   g_date_time_unref(date);
   double lng_hour = longitude / 15.;
   double t = n + ((sunrise ? 6. : 18.) - lng_hour) / 24.;
   double m = .9856 * t - 3.289;
   double l = fmod(m + 1.916 * sin(m * radians) + .020 * sin(2. * m * radians) + 282.634, 360.);
   if (l < 0.) {
      l += 360.;
   }
   double ra = fmod(atan(.91764 * tan(l * radians)) / radians + 360., 360.);
   ra += floor(l / 90.) * 90. - floor(ra / 90.) * 90.;
   ra /= 15.;
   double sin_dec = .39782 * sin(l * radians);
   double cos_dec = sqrt(1. - sin_dec * sin_dec);
   double denominator = cos_dec * cos(latitude * radians);
   if (fabs(denominator) < 1e-12) {
      return false;
   }
   double cos_h = (cos((90. - altitude_degrees) * radians) - sin_dec * sin(latitude * radians)) / denominator;
   if (cos_h > 1. || cos_h < -1.) {
      return false;
   }
   double h = (sunrise ? 360. - acos(cos_h) / radians : acos(cos_h) / radians) / 15.;
   double utc_hours = fmod(h + ra - .06571 * t - 6.622 - lng_hour, 24.);
   if (utc_hours < 0.) {
      utc_hours += 24.;
   }
   *event_unix = midnight + (int64_t)llround(utc_hours * 3600.);
   return true;
}
bool rrscript_timer_solar_utc(int64_t day_utc, double latitude, double longitude, bool sunrise, int64_t *event_unix) {
   return rrscript_timer_solar_altitude_utc(day_utc, latitude, longitude, sunrise, -6., event_unix);
}
guint rrscript_timer_schedule(guint milliseconds, bool repeat, GSourceFunc fire, gpointer user, GDestroyNotify destroy) {
   (void)repeat;
   if (milliseconds < 100u || milliseconds > 1209600000u || !fire) {
      return 0;
   }
   return g_timeout_add_full(G_PRIORITY_DEFAULT, milliseconds, fire, user, destroy);
}
typedef struct {
   script_file_t *script;
   char *id;
   gboolean repeat;
   unsigned mode; /* 0 interval, 1 daily, 2 dawn, 3 dusk */
   unsigned seconds_of_day;
   double latitude, longitude;
   gint offset_seconds;
   gint64 last_day, last_seen, last_solar;
} script_timer_t;
static void timer_free(gpointer data) {
   script_timer_t *t = data;
   g_free(t->id);
   g_free(t);
}
static gboolean timer_fire(gpointer data) {
   script_timer_t *t = data;
   if (t->mode == 1) {
      GDateTime *now = g_date_time_new_now_local();
      if (!now) {
         return G_SOURCE_CONTINUE;
      }
      gint64 day = (gint64)g_date_time_get_year(now) * 400 + g_date_time_get_day_of_year(now);
      guint seconds = (guint)g_date_time_get_hour(now) * 3600u + (guint)g_date_time_get_minute(now) * 60u + (guint)g_date_time_get_second(now);
      g_date_time_unref(now);
      if (day == t->last_day || seconds < t->seconds_of_day) {
         return G_SOURCE_CONTINUE;
      }
      t->last_day = day;
   } else if (t->mode == 2 || t->mode == 3) {
      gint64 now = g_get_real_time() / G_USEC_PER_SEC;
      gint64 previous = t->last_seen;
      t->last_seen = now;
      gint64 midnight = now - now % 86400;
      gboolean due = FALSE;
      for (int day = -1; day <= 1; day++) {
         gint64 event = 0;
         if (!rrscript_timer_solar_utc(midnight + (gint64)day * 86400, t->latitude, t->longitude, t->mode == 2, &event)) {
            continue;
         }
         gint64 deadline = event + t->offset_seconds;
         if (previous < deadline && deadline <= now && event != t->last_solar) {
            t->last_solar = event;
            due = TRUE;
            break;
         }
      }
      if (!due) {
         return G_SOURCE_CONTINUE;
      }
   }
   /* A handler can cancel its own timer. Capture everything needed first. */
   char *id = g_strdup(t->id);
   char *owner = g_strdup(t->script->gui_owner);
   gboolean repeat = t->repeat;
   if (!repeat && t->script->timers) {
      g_hash_table_remove(t->script->timers, id);
   }
   dict *d = dict_new();
   if (d) {
      dict_add(d, "owner", owner);
      dict_add(d, "id", id);
      event_emit_dict("ui.timer", NULL, d);
      dict_free(d);
   }
   g_free(owner);
   g_free(id);
   return repeat ? G_SOURCE_CONTINUE : G_SOURCE_REMOVE;
}
static rrs_value_t *native_script_util(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *user) {
   int op = GPOINTER_TO_INT(user);
   if (op == UTIL_NOW || op == UTIL_STAMP || op == UTIL_DATA) {
      if (argc) {
         rrs_vm_raise(vm, "Utility takes no arguments");
         return NULL;
      }
      if (op == UTIL_NOW) {
         return rrs_integer(g_get_real_time() / 1000);
      }
      if (op == UTIL_DATA) {
         return rrs_string(g_get_user_data_dir());
      }
      GDateTime *d = g_date_time_new_now_local();
      char *stamp = g_date_time_format(d, "%Y%m%d-%H%M%S");
      rrs_value_t *result = rrs_string(stamp);
      g_free(stamp);
      g_date_time_unref(d);
      return result;
   }
   if (op == UTIL_STR) {
      if (argc != 1) {
         rrs_vm_raise(vm, "string.str(value)");
         return NULL;
      }
      char number[G_ASCII_DTOSTR_BUF_SIZE];
      switch (rrs_value_type(argv[0])) {
         case RRS_STRING:
            return rrs_string(rrs_value_string(argv[0]));
         case RRS_INT: {
            char *digits = g_strdup_printf("%" G_GINT64_FORMAT, (gint64)rrs_value_int(argv[0]));
            rrs_value_t *v = rrs_string(digits);
            g_free(digits);
            return v;
         }
         case RRS_FLOAT:
            g_ascii_dtostr(number, sizeof(number), rrs_value_float(argv[0]));
            return rrs_string(number);
         case RRS_BOOL:
            return rrs_string(rrs_value_bool(argv[0]) ? "true" : "false");
         default:
            return rrs_string("");
      }
   }
   if (op == UTIL_CHR) {
      if (argc != 1 || rrs_value_type(argv[0]) != RRS_INT || rrs_value_int(argv[0]) < 1 || rrs_value_int(argv[0]) > 127) {
         rrs_vm_raise(vm, "string.chr requires ASCII code 1..127");
         return NULL;
      }
      char chars[2] = {(char)rrs_value_int(argv[0]), 0};
      return rrs_string(chars);
   }
   if (argc < 1 || rrs_value_type(argv[0]) != RRS_STRING) {
      rrs_vm_raise(vm, "Expected string argument");
      return NULL;
   }
   const char *value = rrs_value_string(argv[0]);
   if (op == UTIL_INT) {
      if (argc != 1) {
         rrs_vm_raise(vm, "string.int(text)");
         return NULL;
      }
      char *end = NULL;
      errno = 0;
      gint64 number = g_ascii_strtoll(value, &end, 10);
      if (errno == ERANGE || end == value || *end) {
         return rrs_null();
      }
      return rrs_integer(number);
   }
   if (op == UTIL_LENGTH) {
      if (argc != 1) {
         rrs_vm_raise(vm, "string.length(text)");
         return NULL;
      }
      return rrs_integer((int64_t)strlen(value));
   }
   if (op == UTIL_HASH) {
      if (argc != 1) {
         rrs_vm_raise(vm, "string.hash(text)");
         return NULL;
      }
      char *full = g_compute_checksum_for_string(G_CHECKSUM_SHA256, value, -1);
      char short_hash[33];
      memcpy(short_hash, full, 32);
      short_hash[32] = 0;
      g_free(full);
      return rrs_string(short_hash);
   }
   if (op == UTIL_SLICE) {
      if ((argc != 2 && argc != 3) || rrs_value_type(argv[1]) != RRS_INT || (argc == 3 && rrs_value_type(argv[2]) != RRS_INT)) {
         rrs_vm_raise(vm, "string.slice(text,start[,length])");
         return NULL;
      }
      gint64 start = rrs_value_int(argv[1]);
      gint64 count = argc == 3 ? rrs_value_int(argv[2]) : G_MAXINT;
      size_t length = strlen(value);
      if (start < 0 || count < 0 || (guint64)start > length) {
         return rrs_string("");
      }
      char *part = g_strndup(value + start, MIN((gsize)count, length - (gsize)start));
      rrs_value_t *result = rrs_string(part);
      g_free(part);
      return result;
   }
   if (op == UTIL_SLUG) {
      if (argc != 1) {
         rrs_vm_raise(vm, "string.slug(text)");
         return NULL;
      }
      GString *out = g_string_new("");
      for (const unsigned char *p = (const unsigned char *)value; *p && out->len < 48; p++) {
         g_string_append_c(out, g_ascii_isalnum(*p) || *p == '_' || *p == '-' ? (char)*p : '_');
      }
      if (!out->len) {
         g_string_append(out, "unknown");
      }
      rrs_value_t *result = rrs_string(out->str);
      g_string_free(out, TRUE);
      return result;
   }
   if (op == UTIL_REGEX || op == UTIL_CAPTURE) {
      if (argc != 2 || rrs_value_type(argv[1]) != RRS_STRING) {
         rrs_vm_raise(vm, "string.regex(text,pattern)");
         return NULL;
      }
      GError *error = NULL;
      GRegex *re = g_regex_new(rrs_value_string(argv[1]), 0, 0, &error);
      if (!re) {
         rrs_vm_raise(vm, error ? error->message : "Invalid regex");
         g_clear_error(&error);
         return NULL;
      }
      GMatchInfo *match = NULL;
      gboolean yes = g_regex_match(re, value, 0, &match);
      rrs_value_t *result;
      if (op == UTIL_CAPTURE) {
         char *capture = yes && g_match_info_get_match_count(match) > 1 ? g_match_info_fetch(match, 1) : NULL;
         result = capture ? rrs_string(capture) : rrs_null();
         g_free(capture);
      } else {
         result = rrs_boolean(yes);
      }
      g_match_info_free(match);
      g_regex_unref(re);
      return result;
   }
   if (op == UTIL_LINE || op == UTIL_LINES) {
      if ((op == UTIL_LINE && (argc != 2 || rrs_value_type(argv[1]) != RRS_INT)) || (op == UTIL_LINES && argc != 1)) {
         rrs_vm_raise(vm, "string.line(text,index) / string.lines(text)");
         return NULL;
      }
      gint64 index = op == UTIL_LINE ? rrs_value_int(argv[1]) : -1;
      if (op == UTIL_LINE && index < 0) {
         return rrs_null();
      }
      if (!*value) {
         return op == UTIL_LINES ? rrs_integer(0) : rrs_null();
      }
      guint count = 0;
      const char *p = value;
      while (*p) {
         const char *end = strchr(p, '\n');
         if (op == UTIL_LINE && (gint64)count == index) {
            gsize len = end ? (gsize)(end - p) : strlen(p);
            /* Treat CRLF as a line terminator, preserving artwork whitespace. */
            if (end && len && p[len - 1] == '\r') {
               len--;
            }
            char *line = g_strndup(p, len);
            rrs_value_t *ret = rrs_string(line);
            g_free(line);
            return ret;
         }
         count++;
         if (!end) {
            break;
         }
         p = end + 1;
      }
      return op == UTIL_LINES ? rrs_integer(count) : rrs_null();
   }
   rrs_vm_raise(vm, "Unknown string utility");
   return NULL;
}
/* Shared by default in global. Each VM still owns its callbacks, timers and
 * interpreter variables. state.use("") opts back into private state. */
/* RustyRig state names use lowercase dotted identifiers, matching subsystem
 * names throughout the project (e.g. station.audio.gain). Hyphens and
 * underscores are valid inside a component for compatibility with scripts. */
static gboolean valid_state_name(const char *name, gsize maxlen) {
   if (!name || !*name || strlen(name) > maxlen) {
      return FALSE;
   }
   gboolean segment_start = TRUE;
   for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
      if (*p == '.') {
         if (segment_start) {
            return FALSE;
         }
         segment_start = TRUE;
      } else if (segment_start) {
         if (!g_ascii_islower(*p)) {
            return FALSE;
         }
         segment_start = FALSE;
      } else if (!g_ascii_islower(*p) && !g_ascii_isdigit(*p) && *p != '_' && *p != '-') {
         return FALSE;
      }
   }
   return !segment_start;
}
static GHashTable *namespace_table(script_file_t *script, gboolean create) {
   if (!script->state_namespace) {
      if (create && !script->vars) {
         script->vars = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)rrs_value_free);
      }
      return script->vars;
   }
   rrscript_host_t *host = script->host;
   if (!host) {
      return NULL;
   }
   if (create && !host->namespaces) {
      host->namespaces = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_hash_table_destroy);
   }
   if (!host->namespaces) {
      return NULL;
   }
   GHashTable *table = g_hash_table_lookup(host->namespaces, script->state_namespace);
   if (!table && create) {
      table = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)rrs_value_free);
      g_hash_table_insert(host->namespaces, g_strdup(script->state_namespace), table);
   }
   return table;
}
static rrs_value_t *namespace_keys(GHashTable *table) {
   GString *text = g_string_new("");
   if (table) {
      GList *keys = g_hash_table_get_keys(table);
      keys = g_list_sort(keys, (GCompareFunc)g_strcmp0);
      for (GList *it = keys; it; it = it->next) {
         if (text->len) {
            g_string_append_c(text, '\n');
         }
         g_string_append(text, it->data);
      }
      g_list_free(keys);
   }
   rrs_value_t *result = rrs_string(text->str);
   g_string_free(text, TRUE);
   return result;
}
static rrs_value_t *native_script_state(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *user) {
   int op = GPOINTER_TO_INT(user);
   script_file_t *script = script_vm_lookup(vm);
   if (!script) {
      rrs_vm_raise(vm, "Script is not active");
      return NULL;
   }
   if (op == UTIL_USE) {
      if (argc != 1 || rrs_value_type(argv[0]) != RRS_STRING) {
         rrs_vm_raise(vm, "state.use(namespace) requires a name or empty string");
         return NULL;
      }
      const char *name = rrs_value_string(argv[0]);
      if (*name && !valid_state_name(name, 64)) {
         rrs_vm_raise(vm, "Invalid namespace: use lowercase dotted names (e.g. station.audio)");
         return NULL;
      }
      g_free(script->state_namespace);
      script->state_namespace = *name ? g_strdup(name) : NULL;
      return rrs_boolean(true);
   }
   if (op == UTIL_NAMESPACE) {
      if (argc) {
         rrs_vm_raise(vm, "state.namespace() takes no arguments");
         return NULL;
      }
      return rrs_string(script->state_namespace ? script->state_namespace : "");
   }
   if (op == UTIL_NAMESPACES) {
      if (argc) {
         rrs_vm_raise(vm, "state.namespaces() takes no arguments");
         return NULL;
      }
      g_rec_mutex_lock(&script->host->state_mutex);
      rrs_value_t *result = namespace_keys(script->host->namespaces);
      g_rec_mutex_unlock(&script->host->state_mutex);
      return result;
   }
   if (op == UTIL_KEYS) {
      if (argc) {
         rrs_vm_raise(vm, "state.keys() takes no arguments");
         return NULL;
      }
      g_rec_mutex_lock(&script->host->state_mutex);
      rrs_value_t *result = namespace_keys(namespace_table(script, FALSE));
      g_rec_mutex_unlock(&script->host->state_mutex);
      return result;
   }
   if (argc != (op == UTIL_GET ? 1 : 2) || rrs_value_type(argv[0]) != RRS_STRING) {
      rrs_vm_raise(vm, "state.get(key) / state.set(key,value)");
      return NULL;
   }
   const char *key = rrs_value_string(argv[0]);
   if (!valid_state_name(key, 256)) {
      rrs_vm_raise(vm, "Invalid state key: use lowercase dotted names (e.g. station.audio.gain)");
      return NULL;
   }
   g_rec_mutex_lock(&script->host->state_mutex);
   GHashTable *table = namespace_table(script, op == UTIL_SET && rrs_value_type(argv[1]) != RRS_NULL);
   if (op == UTIL_GET) {
      const rrs_value_t *value = table ? g_hash_table_lookup(table, key) : NULL;
      rrs_value_t *result = value ? rrs_value_copy(value) : rrs_null();
      g_rec_mutex_unlock(&script->host->state_mutex);
      return result;
   }
   if (table) {
      if (rrs_value_type(argv[1]) == RRS_NULL) {
         g_hash_table_remove(table, key);
      } else {
         g_hash_table_replace(table, g_strdup(key), rrs_value_copy(argv[1]));
      }
   }
   g_rec_mutex_unlock(&script->host->state_mutex);
   return rrs_boolean(true);
}
static bool script_timer_number(const rrs_value_t *value, double *out) {
   if (!value || !out) {
      return false;
   }
   if (rrs_value_type(value) == RRS_INT) {
      *out = (double)rrs_value_int(value);
   } else if (rrs_value_type(value) == RRS_FLOAT) {
      *out = rrs_value_float(value);
   } else {
      return false;
   }
   return isfinite(*out);
}
static rrs_value_t *native_script_timer(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *user) {
   int op = GPOINTER_TO_INT(user);
   gboolean solar = op == UTIL_DAWN || op == UTIL_DUSK;
   int expected = op == UTIL_CANCEL ? 1 : solar ? 4 : 2;
   if (argc != expected || rrs_value_type(argv[0]) != RRS_STRING) {
      rrs_vm_raise(vm, "timer.after/every(id,ms), daily(id,seconds), dawn/dusk(id,lat,lon,offset), cancel(id)");
      return NULL;
   }
   script_file_t *script = script_vm_lookup(vm);
   if (!script) {
      rrs_vm_raise(vm, "Script is not active");
      return NULL;
   }
   const char *id = rrs_value_string(argv[0]);
   if (!*id || strlen(id) > 63) {
      rrs_vm_raise(vm, "Invalid timer ID");
      return NULL;
   }
   double first = 0., longitude = 0., offset = 0.;
   if (op != UTIL_CANCEL && !script_timer_number(argv[1], &first)) {
      rrs_vm_raise(vm, "Expected numeric timer interval, time, or latitude");
      return NULL;
   }
   if (solar && (!script_timer_number(argv[2], &longitude) || !script_timer_number(argv[3], &offset) || first < -90. || first > 90. || longitude < -180. ||
                 longitude > 180. || offset < -86400. || offset > 86400. || floor(offset) != offset)) {
      rrs_vm_raise(vm, "Solar timer requires lat -90..90, lon -180..180 and offset +/-86400 seconds");
      return NULL;
   }
   if (op == UTIL_DAILY && (first < 0 || first >= 86400 || floor(first) != first)) {
      rrs_vm_raise(vm, "timer.daily requires seconds since local midnight (0..86399)");
      return NULL;
   }
   if ((op == UTIL_EVERY || op == UTIL_AFTER) && (first < 100 || first > 86400000)) {
      rrs_vm_raise(vm, "Timer requires 100..86400000 milliseconds");
      return NULL;
   }
   if (!script->timers) {
      script->timers = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   }
   gpointer previous = g_hash_table_lookup(script->timers, id);
   if (previous) {
      g_source_remove(GPOINTER_TO_UINT(previous));
      g_hash_table_remove(script->timers, id);
   }
   if (op == UTIL_CANCEL) {
      return rrs_boolean(true);
   }
   script_timer_t *timer = g_new0(script_timer_t, 1);
   timer->script = script;
   timer->id = g_strdup(id);
   timer->repeat = op == UTIL_EVERY || op == UTIL_DAILY || solar;
   timer->mode = op == UTIL_DAILY ? 1u : op == UTIL_DAWN ? 2u : op == UTIL_DUSK ? 3u : 0u;
   timer->last_seen = g_get_real_time() / G_USEC_PER_SEC;
   timer->last_solar = G_MININT64;
   if (op == UTIL_DAILY) {
      timer->seconds_of_day = (unsigned)first;
      GDateTime *now = g_date_time_new_now_local();
      if (!now) {
         timer_free(timer);
         return rrs_boolean(false);
      }
      gint64 today = (gint64)g_date_time_get_year(now) * 400 + g_date_time_get_day_of_year(now);
      guint seconds = (guint)g_date_time_get_hour(now) * 3600u + (guint)g_date_time_get_minute(now) * 60u + (guint)g_date_time_get_second(now);
      timer->last_day = seconds < timer->seconds_of_day ? today - 1 : today;
      g_date_time_unref(now);
   } else if (solar) {
      timer->latitude = first;
      timer->longitude = longitude;
      timer->offset_seconds = (gint)offset;
   }
   guint ms = timer->mode ? 1000u : (guint)first;
   guint source = rrscript_timer_schedule(ms, timer->repeat, timer_fire, timer, timer_free);
   if (!source) {
      timer_free(timer);
      return rrs_boolean(false);
   }
   g_hash_table_insert(script->timers, g_strdup(id), GUINT_TO_POINTER(source));
   return rrs_boolean(true);
}
static bool register_util_api(rrs_vm_t *vm) {
#define REG(name, fn, id) rrs_vm_register_native(vm, name, fn, GINT_TO_POINTER(id))
   bool ok = REG("net.http.fetch", native_script_http, 0) && REG("net.http.post", native_script_http, 1) && REG("net.http.result", native_script_http, 2) &&
             REG("string.regex", native_script_util, UTIL_REGEX) && REG("string.capture", native_script_util, UTIL_CAPTURE) &&
             REG("string.chr", native_script_util, UTIL_CHR) && REG("string.slug", native_script_util, UTIL_SLUG) &&
             REG("string.hash", native_script_util, UTIL_HASH) && REG("string.length", native_script_util, UTIL_LENGTH) &&
             REG("string.slice", native_script_util, UTIL_SLICE) && REG("string.str", native_script_util, UTIL_STR) &&
             REG("string.int", native_script_util, UTIL_INT) && REG("string.line", native_script_util, UTIL_LINE) &&
             REG("string.lines", native_script_util, UTIL_LINES) && REG("time.now", native_script_util, UTIL_NOW) &&
             REG("time.stamp", native_script_util, UTIL_STAMP) && REG("env.data_dir", native_script_util, UTIL_DATA) &&
             REG("state.get", native_script_state, UTIL_GET) && REG("state.set", native_script_state, UTIL_SET) &&
             REG("state.use", native_script_state, UTIL_USE) && REG("state.namespace", native_script_state, UTIL_NAMESPACE) &&
             REG("state.namespaces", native_script_state, UTIL_NAMESPACES) && REG("state.keys", native_script_state, UTIL_KEYS) &&
             REG("timer.every", native_script_timer, UTIL_EVERY) && REG("timer.after", native_script_timer, UTIL_AFTER) &&
             REG("timer.cancel", native_script_timer, UTIL_CANCEL) && REG("timer.daily", native_script_timer, UTIL_DAILY) &&
             REG("timer.dawn", native_script_timer, UTIL_DAWN) && REG("timer.dusk", native_script_timer, UTIL_DUSK);
#undef REG
   return ok;
}

static rrs_value_t *from_scalar(val_type_t type, dict_value_t value) {
   switch (type) {
      case VAL_NULL:
         return rrs_null();
      case VAL_BOOL:
         return rrs_boolean(value.i != 0);
      case VAL_INT:
         return rrs_integer(value.i);
      case VAL_UINT:
         return rrs_integer(value.ui);
      case VAL_LONG:
         return rrs_integer(value.l);
      case VAL_ULONG:
         return rrs_integer((int64_t)value.ul);
      case VAL_LLONG:
         return rrs_integer(value.ll);
      case VAL_ULLONG:
         return rrs_integer((int64_t)value.ull);
      case VAL_FLOAT:
         return rrs_floating(value.f);
      case VAL_DOUBLE:
         return rrs_floating(value.d);
      case VAL_STR:
         return rrs_string(value.s);
      case VAL_CHAR: {
         char text[2] = {value.c, 0};
         return rrs_string(text);
      }
      default:
         return rrs_null();
   }
}
static rrs_value_t *from_dict(dict *d) {
   rrs_value_t *result = rrs_dictionary();
   if (!result) {
      return NULL;
   }
   int rank = 0;
   const char *key;
   dict_value_t raw;
   val_type_t type;
   while ((rank = dict_enumerate_typed(d, rank, &key, &raw, &type)) >= 0) {
      rrs_value_t *value = from_scalar(type, raw);
      if (!value || !rrs_dict_put(result, key, value)) {
         rrs_value_free(value);
         rrs_value_free(result);
         return NULL;
      }
      rrs_value_free(value);
   }
   return result;
}
/* Forward structured diagnostics to any frontend without coupling the VM
 * to GTK.  Existing logfile reporting remains in place. */
static void script_diagnostic(const char *path, const char *handler, const char *message, unsigned severity) {
   rr_script_diagnostic_t diagnostic = {.version = RR_SCRIPT_DIAGNOSTIC_VERSION, .severity = severity};
   g_strlcpy(diagnostic.path, path ? path : "", sizeof(diagnostic.path));
   g_strlcpy(diagnostic.handler, handler ? handler : "", sizeof(diagnostic.handler));
   g_strlcpy(diagnostic.message, message ? message : "", sizeof(diagnostic.message));
   if (message) {
      unsigned line = 0, column = 0;
      if (sscanf(message, "line %u:%u:", &line, &column) == 2) {
         diagnostic.line = line;
         diagnostic.column = column;
      }
   }
   rr_event_message_t event = {.name = RR_SCRIPT_DIAGNOSTIC_EVENT, .payload = &diagnostic, .length = sizeof(diagnostic)};
   event_emit_message(&event);
}
static void run(script_file_t *script, rrscript_binding_kind_t kind, const char *name, const rrs_value_t *event) {
   g_rec_mutex_lock(&script->mutex);
   if (!rrs_vm_invoke(script->vm, kind, name, event)) {
      const char *message = rrs_vm_error(script->vm);
      char *key = g_strdup_printf("%s: %s", name, message ? message : "unknown error");
      gint64 now = g_get_monotonic_time();
      bool duplicate = !g_strcmp0(key, script->last_error_key);
      if (!duplicate || now - script->last_error_at >= 60 * G_USEC_PER_SEC) {
         if (script->suppressed_errors) {
            Log(LOG_WARN, "scripting", "%s: suppressed %u repeated failures of %s",
                script->filename, script->suppressed_errors,
                script->last_error_key ? script->last_error_key : "(unknown)");
         }
         script->suppressed_errors = 0;
         script->last_error_at = now;
         g_free(script->last_error_key);
         script->last_error_key = key;
         script_diagnostic(script->filename, name, message, 3);
         Log(LOG_CRIT, "scripting", "%s: %s: %s", script->filename, name,
             message ? message : "unknown error");
      } else {
         script->suppressed_errors++;
         g_free(key);
      }
   }
   g_rec_mutex_unlock(&script->mutex);
}
/* Lifecycle hooks are VM-local, not event-bus broadcasts. Even scripts
 * subscribing to the same event names cannot observe another script's
 * load or teardown. Direct dispatch also works before the event loop runs. */
static bool script_lifecycle(script_file_t *script, const char *name) {
   if (!script || !script->vm) {
      return false;
   }
   bool present = false;
   for (size_t i = 0; i < rrs_vm_binding_count(script->vm); i++) {
      const rrscript_binding_t *b = rrs_vm_binding(script->vm, i);
      if (b && b->kind == RRSCRIPT_EVENT && strlen(name) == b->name_length &&
          !strncmp(name, b->name, b->name_length)) {
         present = true;
         break;
      }
   }
   if (!present) {
      return true;
   }
   rrs_value_t *context = rrs_dictionary();
   if (!context) {
      return false;
   }
   rrs_value_t *filename = rrs_string(script->name);
   if (filename) {
      rrs_dict_put(context, "script", filename);
      rrs_value_free(filename);
   }
   g_rec_mutex_lock(&script->mutex);
   bool ok = rrs_vm_invoke(script->vm, RRSCRIPT_EVENT, name, context);
   if (!ok) {
      const char *message = rrs_vm_error(script->vm);
      script_diagnostic(script->filename, name, message, 3);
      Log(LOG_CRIT, "scripting", "%s: %s: %s", script->filename, name,
          message ? message : "unknown error");
   }
   g_rec_mutex_unlock(&script->mutex);
   rrs_value_free(context);
   return ok;
}
/* Invoke page lifecycle synchronously. The ordinary core event bus queues
 * deliveries, which is unsuitable for validation immediately before Next. */
bool rrscript_host_wizard_signal(rrs_vm_t *vm, const char *page_name, const char *action) {
   if (!vm || !page_name || !action || (strcmp(action, "enter") &&
       strcmp(action, "leave") && strcmp(action, "validate")) ||
       !g_str_has_prefix(page_name, "cfgwizard/")) {
      return false;
   }
   script_file_t *controller = script_vm_lookup(vm);
   if (!controller || !controller->client ||
       (strcmp(controller->name, "autoload/cfgwizard.rrs") &&
        strcmp(controller->name, "cfgwizard.rrs"))) {
      return false;
   }
   for (guint i = 0; i < controller->host->scripts->len; i++) {
      script_file_t *page = g_ptr_array_index(controller->host->scripts, i);
      if (!page->activated || strcmp(page->name, page_name) ||
          !page->borrowed_gui_owner ||
          strcmp(page->gui_owner, controller->gui_owner)) continue;
      /* VM-local, page-scoped lifecycle events. Legacy 'page' remains
       * supported for user-installed scripts while alpha modules migrate. */
      char scoped[48];
      g_snprintf(scoped, sizeof(scoped), "ui.wizard.%s", action);
      const char *handler = scoped;
      bool present = false;
      for (size_t j = 0; j < rrs_vm_binding_count(page->vm); j++) {
         const rrscript_binding_t *binding = rrs_vm_binding(page->vm, j);
         if (binding && binding->kind == RRSCRIPT_EVENT &&
             binding->name_length == strlen(scoped) &&
             !strncmp(binding->name, scoped, binding->name_length)) {
            present = true;
            break;
         }
      }
      if (!present) {
         handler = "ui.wizard.page";
         for (size_t j = 0; j < rrs_vm_binding_count(page->vm); j++) {
            const rrscript_binding_t *binding = rrs_vm_binding(page->vm, j);
            if (binding && binding->kind == RRSCRIPT_EVENT &&
                binding->name_length == strlen(handler) &&
                !strncmp(binding->name, handler, binding->name_length)) {
               present = true;
               break;
            }
         }
      }
      if (!present) return true;
      rrs_value_t *ev = rrs_dictionary();
      if (!ev) return false;
      rrs_value_t *value = rrs_string(page_name);
      rrs_dict_put(ev, "page", value);
      rrs_value_free(value);
      value = rrs_string(action);
      rrs_dict_put(ev, "action", value);
      rrs_value_free(value);
      g_rec_mutex_lock(&page->mutex);
      bool ok = rrs_vm_invoke(page->vm, RRSCRIPT_EVENT, handler, ev);
      if (!ok) {
         const char *error = rrs_vm_error(page->vm);
         script_diagnostic(page->filename, handler, error, 3);
         Log(LOG_CRIT, "cfgwizard", "Page lifecycle failed in %s: %s",
             page->filename, error ? error : "unknown error");
      }
      g_rec_mutex_unlock(&page->mutex);
      rrs_value_free(ev);
      return ok;
   }
   return false;
}
static void event_received(const char *name, const char *payload, rrconn_t *connection, void *user) {
   (void)connection;
   script_subscriptions_lock();
   event_subscription_t *sub = script_subscriptions ?
      g_hash_table_lookup(script_subscriptions, user) : NULL;
   if (!sub || !sub->owner) {
      script_subscriptions_unlock();
      return;
   }
   dict *parsed = payload ? json2dict(payload) : NULL;
   /* Script-generated GUI events are visible only to their owning VM.
    * Cross-script subscriptions must not observe another script's widgets. */
   if (!strncmp(name, "gui.", 4) || !strncmp(name, "ui.", 3) || !strcmp(name, "hotkey.action")) {
      /* GUI owner is the stable per-script lifetime token, not a VM pointer. */
      if (!parsed || g_strcmp0(dict_get(parsed, "owner", ""), sub->owner->gui_owner)) {
         if (parsed) {
            dict_free(parsed);
         }
         script_subscriptions_unlock();
         return;
      }
   }
   rrs_value_t *ev = parsed ? from_dict(parsed) : rrs_dictionary();
   if (parsed) {
      dict_free(parsed);
   }
   if (!ev) {
      script_subscriptions_unlock();
      return;
   }
   /* For normalized IRC events expose human-friendly properties. */
   if (!strcmp(name, "irc.privmsg") || !strcmp(name, "talk.msg")) {
      const rrs_value_t *text = rrs_value_field(ev, "talk.data");
      const rrs_value_t *nick = rrs_value_field(ev, "talk.from");
      const rrs_value_t *room = rrs_value_field(ev, "talk.room");
      if (!room) {
         room = rrs_value_field(ev, "talk.target");
      }
      const rrs_value_t *kind = rrs_value_field(ev, "talk.msg_type");
      /* Normalized IRC fields are always present, including on unusual
       * PRIVMSG payloads. A missing field should not abort user scripts. */
      rrs_value_t *empty = rrs_string("");
      rrs_dict_put(ev, "text", text ? text : empty);
      rrs_dict_put(ev, "kind", kind ? kind : empty);
      rrs_dict_put(ev, "nick", nick ? nick : empty);
      rrs_dict_put(ev, "room", room ? room : empty);
      rrs_dict_put(ev, "target", room ? room : empty);
      const rrs_value_t *self = rrs_value_field(ev, "talk.self");
      rrs_value_t *own = rrs_boolean(self && rrs_value_bool(self));
      rrs_dict_put(ev, "self", own);
      rrs_value_free(own);
      rrs_value_free(empty);
   }
   run(sub->owner, RRSCRIPT_EVENT, sub->name, ev);
   rrs_value_free(ev);
   script_subscriptions_unlock();
}
static void release_script(gpointer data) {
   script_file_t *script = data;
   /* Still valid here: resources, owner mapping and native APIs are alive. */
   if (script->activated) {
      script->activated = false;
      script_lifecycle(script, "script.fini");
   }
   /* On unload/reload, retire all widgets this VM created. Opaque lifetime
    * token is used only for routing, never exposed as a script-side pointer. */
   if (script->gui_owner[0] && !script->borrowed_gui_owner) {
#ifdef __RRCLI
      if (script->client) rr_hotkey_unregister_owner(script->gui_owner);
#endif
      rr_script_gui_command_t command = {.version = RR_SCRIPT_GUI_PROTOCOL_VERSION, .action = RR_GUI_RELEASE};
      g_strlcpy(command.owner, script->gui_owner, sizeof(command.owner));
      rr_event_message_t message = {.name = RR_SCRIPT_GUI_COMMAND, .payload = &command, .length = sizeof(command)};
      event_emit_message(&message);
   }
   if (script->timers) {
      GHashTableIter iter;
      gpointer key, value;
      g_hash_table_iter_init(&iter, script->timers);
      while (g_hash_table_iter_next(&iter, &key, &value)) {
         g_source_remove(GPOINTER_TO_UINT(value));
      }
      g_clear_pointer(&script->timers, g_hash_table_destroy);
   }
   rrscript_sequence_free(script->sequence);
   script->sequence = NULL;
   rrscript_audio_free(script->audio);
   script->audio = NULL;
   g_clear_pointer(&script->http_jobs, g_hash_table_destroy);
   g_clear_pointer(&script->vars, g_hash_table_destroy);
   g_free(script->state_namespace);
   event_subscription_t *sub = script->subscriptions;
   while (sub) {
      event_subscription_t *next = sub->next;
      script_subscriptions_lock();
      if (script_subscriptions) {
         g_hash_table_remove(script_subscriptions, sub->dispatch_key);
      }
      event_off_token(sub->token);
      script_subscriptions_unlock();
      g_free(sub->name);
      g_free(sub);
      sub = next;
   }
   g_mutex_lock(&script_vm_owners_mutex);
   if (script_vm_owners && script->vm) {
      g_hash_table_remove(script_vm_owners, script->vm);
      if (!g_hash_table_size(script_vm_owners)) {
         g_clear_pointer(&script_vm_owners, g_hash_table_destroy);
      }
   }
   g_mutex_unlock(&script_vm_owners_mutex);
   rrs_vm_free(script->vm);
   g_rec_mutex_clear(&script->mutex);
   g_free(script->last_error_key);
   g_free(script->filename);
   g_free(script->name);
   g_free(script);
}
static bool install_event(script_file_t *script, const rrscript_binding_t *b) {
   /* Lifecycle events never join the global bus. */
   if ((b->name_length == 11 && !strncmp(b->name, "script.init", 11)) ||
       (b->name_length == 11 && !strncmp(b->name, "script.fini", 11)) ||
       (b->name_length == 14 && !strncmp(b->name, "ui.wizard.page", 14)) ||
       (b->name_length == 15 && !strncmp(b->name, "ui.wizard.enter", 15)) ||
       (b->name_length == 15 && !strncmp(b->name, "ui.wizard.leave", 15)) ||
       (b->name_length == 18 && !strncmp(b->name, "ui.wizard.validate", 18))) {
      return true;
   }
   /* One event-bus token per (script,event), even with several handlers. */
   for (event_subscription_t *existing = script->subscriptions; existing; existing = existing->next) {
      if (strlen(existing->name) == b->name_length && !strncmp(existing->name, b->name, b->name_length)) {
         return true;
      }
   }
   event_subscription_t *sub = g_new0(event_subscription_t, 1);
   sub->owner = script;
   sub->name = g_strndup(b->name, b->name_length);
   if (!sub->name) {
      g_free(sub);
      return false;
   }
   script_subscriptions_lock();
   if (!script_subscriptions) {
      script_subscriptions = g_hash_table_new(g_direct_hash, g_direct_equal);
   }
   sub->dispatch_key = (gpointer)(++next_subscription_key);
   if (!sub->dispatch_key) sub->dispatch_key = (gpointer)(++next_subscription_key);
   g_hash_table_insert(script_subscriptions, sub->dispatch_key, sub);
   sub->token = script->client ?
      event_on_domain_token(sub->name, event_received, sub->dispatch_key, "core") :
      event_on_token(sub->name, event_received, sub->dispatch_key);
   if (!sub->token) {
      g_hash_table_remove(script_subscriptions, sub->dispatch_key);
      script_subscriptions_unlock();
      g_free(sub->name);
      g_free(sub);
      return false;
   }
   script_subscriptions_unlock();
   sub->next = script->subscriptions;
   script->subscriptions = sub;
   return true;
}

static gint script_name_compare(gconstpointer a, gconstpointer b) {
   const char *const *left = a;
   const char *const *right = b;
   return g_strcmp0(*left, *right);
}
static bool valid_name(const char *name) {
   if (!name || !*name || strstr(name, "..") || name[0] == '/' || strchr(name, '\\')) {
      return false;
   }
   const char *p = name;
   if (g_str_has_prefix(p, "autoload/")) {
      p += strlen("autoload/");
   } else if (g_str_has_prefix(p, "rackbay/")) {
      p += strlen("rackbay/");
   } else if (g_str_has_prefix(p, "cfgwizard/")) {
      p += strlen("cfgwizard/");
   }
   if (!*p || strchr(p, '/') || !g_str_has_suffix(p, ".rrs") || strlen(p) <= 4) {
      return false;
   }
   for (const char *q = p; *q; q++) {
      if (!g_ascii_isalnum(*q) && *q != '_' && *q != '-' && *q != '.') {
         return false;
      }
   }
   return true;
}
static script_file_t *find_script(rrscript_host_t *host, const char *name, guint *index) {
   for (guint i = 0; i < host->scripts->len; i++) {
      script_file_t *script = g_ptr_array_index(host->scripts, i);
      if (!strcmp(script->name, name)) {
         if (index) {
            *index = i;
         }
         return script;
      }
   }
   return NULL;
}
/* Read-only debugger helpers. They inspect another script's state without
 * executing its handlers or changing its interpreter variables. */
static rrs_value_t *native_debug_namespaces(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *userdata) {
   (void)argv;
   rrscript_host_t *host = userdata;
   if (argc) {
      rrs_vm_raise(vm, "debug.namespaces() takes no arguments");
      return NULL;
   }
   g_rec_mutex_lock(&host->state_mutex);
   rrs_value_t *result = namespace_keys(host->namespaces);
   g_rec_mutex_unlock(&host->state_mutex);
   return result;
}
static rrs_value_t *native_debug_inspect(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *userdata) {
   rrscript_host_t *host = userdata;
   if (argc > 2) {
      rrs_vm_raise(vm, "debug helpers accept at most two strings");
      return NULL;
   }
   for (int i = 0; i < argc; i++) {
      if (rrs_value_type(argv[i]) != RRS_STRING) {
         rrs_vm_raise(vm, "debug helper arguments must be strings");
         return NULL;
      }
   }
   if (argc == 0) {
      GString *names = g_string_new("");
      for (guint i = 0; i < host->scripts->len; i++) {
         script_file_t *script = g_ptr_array_index(host->scripts, i);
         if (names->len) {
            g_string_append_c(names, '\n');
         }
         g_string_append(names, script->name);
      }
      rrs_value_t *ret = rrs_string(names->str);
      g_string_free(names, TRUE);
      return ret;
   }
   const char *name = rrs_value_string(argv[0]);
   if (!strcmp(name, "@namespaces")) {
      g_rec_mutex_lock(&host->state_mutex);
      rrs_value_t *result = namespace_keys(host->namespaces);
      g_rec_mutex_unlock(&host->state_mutex);
      return result;
   }
   GHashTable *vars = NULL;
   g_rec_mutex_lock(&host->state_mutex);
   if (g_str_has_prefix(name, "@")) {
      vars = host->namespaces ? g_hash_table_lookup(host->namespaces, name + 1) : NULL;
      if (!vars) {
         g_rec_mutex_unlock(&host->state_mutex);
         rrs_vm_raise(vm, "Unknown shared namespace");
         return NULL;
      }
   } else {
      script_file_t *script = find_script(host, name, NULL);
      if (!script) {
         g_rec_mutex_unlock(&host->state_mutex);
         rrs_vm_raise(vm, "Script not loaded; inspect debug.scripts()");
         return NULL;
      }
      vars = namespace_table(script, FALSE);
   }
   rrs_value_t *result = NULL;
   if (argc == 1) {
      result = namespace_keys(vars);
   } else {
      const rrs_value_t *value = vars ? g_hash_table_lookup(vars, rrs_value_string(argv[1])) : NULL;
      result = value ? rrs_value_copy(value) : rrs_null();
   }
   g_rec_mutex_unlock(&host->state_mutex);
   return result;
}
/* An explicit breakpoint is inert until a debugger attaches to the VM.
 * The attached hook decides whether to continue or stop this invocation.
 * Actual pause/resume must be hosted on an isolated execution worker. */
static rrs_value_t *native_breakpoint(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *unused) {
   (void)unused;
   if (argc > 1 || (argc == 1 && rrs_value_type(argv[0]) != RRS_STRING)) {
      rrs_vm_raise(vm, "breakpoint([message]) expects an optional string");
      return NULL;
   }
   if (!rrs_vm_debug_trigger(vm, argc ? rrs_value_string(argv[0]) : "")) {
      return NULL;
   }
   return rrs_null();
}
/* Console-only call trace: no script can inspect or control another VM.
 * Operations execute under the target VM mutex just like host dispatch. */
static rrs_value_t *native_debug_trace(rrs_vm_t *vm, int argc, const rrs_value_t *const argv[], void *userdata) {
   rrscript_host_t *host = userdata;
   if (argc < 1 || argc > 2 || rrs_value_type(argv[0]) != RRS_STRING || (argc == 2 && rrs_value_type(argv[1]) != RRS_STRING)) {
      rrs_vm_raise(vm, "debug.trace(script[, on|off|clear]) expects strings");
      return NULL;
   }
   script_file_t *script = find_script(host, rrs_value_string(argv[0]), NULL);
   if (!script) {
      rrs_vm_raise(vm, "Script not loaded; inspect debug.scripts()");
      return NULL;
   }
   const char *action = argc == 2 ? rrs_value_string(argv[1]) : "show";
   g_rec_mutex_lock(&script->mutex);
   if (!strcmp(action, "on")) {
      rrs_vm_debug_trace_enable(script->vm, true);
   } else if (!strcmp(action, "off")) {
      rrs_vm_debug_trace_enable(script->vm, false);
   } else if (!strcmp(action, "clear")) {
      rrs_vm_debug_trace_clear(script->vm);
   } else if (strcmp(action, "show")) {
      g_rec_mutex_unlock(&script->mutex);
      rrs_vm_raise(vm, "Trace action must be on, off, clear or show");
      return NULL;
   }
   GString *lines = g_string_new("");
   size_t count = rrs_vm_debug_trace_count(script->vm);
   for (size_t i = 0; i < count; i++) {
      rrs_debug_trace_t entry;
      if (!rrs_vm_debug_trace_get(script->vm, i, &entry)) {
         continue;
      }
      if (lines->len) {
         g_string_append_c(lines, '\n');
      }
      g_string_append_printf(lines, "%u:%u depth=%u %s", entry.line, entry.column, entry.depth, entry.name);
   }
   if (!count) {
      g_string_append(lines, "No recorded calls");
   }
   rrs_value_t *out = rrs_string(lines->str);
   g_string_free(lines, TRUE);
   g_rec_mutex_unlock(&script->mutex);
   return out;
}
/* Ordinary client scripts use the same layered policy as layout scripts.
 * Server scripts remain restricted to the administrator's configured root. */
static char *script_path(rrscript_host_t *host, const char *name) {
   if (host->client && g_str_has_prefix(name, "cfgwizard/")) {
      /* Match rrclient_ui_wizard_pages' user/system/package paths exactly. */
      char *local = g_build_filename(g_get_user_config_dir(), "rustyrig",
         "scripts", "client", "ui", name, NULL);
      if (g_file_test(local, G_FILE_TEST_IS_REGULAR)) return local;
      g_free(local);
      const char *roots[] = {"/etc/rustyrig/scripts/client/ui",
                              "/usr/share/rustyrig/scripts/client/ui"};
      for (unsigned i = 0; i < G_N_ELEMENTS(roots); i++) {
         char *path = g_build_filename(roots[i], name, NULL);
         if (g_file_test(path, G_FILE_TEST_IS_REGULAR)) return path;
         g_free(path);
      }
      return g_build_filename(g_get_user_config_dir(), "rustyrig",
         "scripts", "client", "ui", name, NULL);
   }
   char *local = g_build_filename(host->root, name, NULL);
   if (!host->client || g_file_test(local, G_FILE_TEST_EXISTS)) {
      return local;
   }
   const char *roots[] = {"/etc/rustyrig/scripts/client", "/usr/share/rustyrig/scripts/client"};
   for (unsigned i = 0; i < G_N_ELEMENTS(roots); i++) {
      char *path = g_build_filename(roots[i], name, NULL);
      if (g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
         g_free(local);
         return path;
      }
      g_free(path);
   }
   return local;
}
static char *resolve_name(rrscript_host_t *host, const char *requested) {
   if (!valid_name(requested)) {
      return NULL;
   }
   if (g_str_has_prefix(requested, "autoload/") || (host->client && (g_str_has_prefix(requested, "rackbay/") || g_str_has_prefix(requested, "cfgwizard/")))) {
      return g_strdup(requested);
   }
   if (!host->client && (g_str_has_prefix(requested, "rackbay/") || g_str_has_prefix(requested, "cfgwizard/"))) {
      return NULL;
   }
   char *path = script_path(host, requested);
   bool at_root = g_file_test(path, G_FILE_TEST_IS_REGULAR);
   g_free(path);
   return at_root ? g_strdup(requested) : g_strconcat("autoload/", requested, NULL);
}
static void report_error(char **error, const char *message) {
   if (error) {
      *error = g_strdup(message);
   }
}
static bool activate_script(rrscript_host_t *host, const char *name, bool replacing, char **error) {
   if (error) {
      *error = NULL;
   }
   if (!host || !host->root) {
      report_error(error, "Script host unavailable");
      return false;
   }
   char *relative = resolve_name(host, name);
   if (!relative) {
      report_error(error, "Expected name.rrs or autoload/name.rrs");
      return false;
   }
   guint old_index = 0;
   script_file_t *old = find_script(host, relative, &old_index);
   if (replacing && !old) {
      report_error(error, "Script is not loaded");
      g_free(relative);
      return false;
   }
   if (!replacing && old) {
      report_error(error, "Script already loaded");
      g_free(relative);
      return false;
   }
   char *path = script_path(host, relative);
   GError *ioerr = NULL;
   char *source = NULL;
   gsize length = 0;
   if (!g_file_get_contents(path, &source, &length, &ioerr)) {
      report_error(error, ioerr ? ioerr->message : "Unable to read script");
      g_clear_error(&ioerr);
      g_free(path);
      g_free(relative);
      return false;
   }
   if (length > 1024 * 1024) {
      report_error(error, "Script exceeds 1 MiB");
      g_free(source);
      g_free(path);
      g_free(relative);
      return false;
   }
   script_file_t *script = g_new0(script_file_t, 1);
   script->filename = path;
   script->name = relative;
   script->client = host->client;
   script->host = host;
   script->state_namespace = g_strdup("global");
   g_rec_mutex_init(&script->mutex);
   script->vm = rrs_vm_new();
   if (!script->vm || !rrs_vm_load(script->vm, source)) {
      const char *reason = script->vm ? rrs_vm_error(script->vm) : "Out of memory";
      script_diagnostic(path, "load", reason, 3);
      report_error(error, reason);
      g_free(source);
      release_script(script);
      return false;
   }
   /* Event-only scripts must remain compatible with older runtimes,
    * but never activate undocumented command hooks from an old parser. */
   if (!rrs_vm_binding_description) {
      for (size_t i = 0; i < rrs_vm_binding_count(script->vm); i++) {
         const rrscript_binding_t *binding = rrs_vm_binding(script->vm, i);
         if (binding->kind == RRSCRIPT_COMMAND) {
            report_error(error, "Installed librustyscript is outdated; rebuild/install librustyaxe before loading slash-command scripts");
            g_free(source);
            release_script(script);
            return false;
         }
      }
   }
   g_free(source);
   g_mutex_lock(&script_vm_owners_mutex);
   if (!script_vm_owners) {
      script_vm_owners = g_hash_table_new(g_direct_hash, g_direct_equal);
   }
   g_snprintf(script->gui_owner, sizeof(script->gui_owner), "s%016llx", (unsigned long long)++next_gui_owner);
   g_hash_table_insert(script_vm_owners, script->vm, script);
   g_mutex_unlock(&script_vm_owners_mutex);
   script->sequence = rrscript_sequence_new();
   script->audio = rrscript_audio_new();
   if (!script->sequence || !script->audio || !rrscript_audio_register(script->audio, script->vm) ||
       !rrscript_sequence_register(script->sequence, script->vm) || !rrs_vm_register_native(script->vm, "log.info", native_log, script_log_info) ||
       !rrs_vm_register_native(script->vm, "log.warn", native_log, script_log_warn) ||
       !rrs_vm_register_native(script->vm, "breakpoint", native_breakpoint, NULL) ||
       !rrs_vm_register_native(script->vm, "file.read", native_file, file_op_read) ||
       !rrs_vm_register_native(script->vm, "file.write", native_file, file_op_write) ||
       !rrs_vm_register_native(script->vm, "file.append", native_file, file_op_append) ||
       !rrs_vm_register_native(script->vm, "file.exists", native_file, file_op_exists) ||
       !rrs_vm_register_native(script->vm, "file.list", native_file, file_op_list) ||
       !rrs_vm_register_native(script->vm, "file.rename", native_file, file_op_rename) ||
       !rrs_vm_register_native(script->vm, "file.remove", native_file, file_op_remove) ||
       !rrs_vm_register_native(script->vm, "file.mkdir", native_file, file_op_mkdir) ||
       !rrs_vm_register_native(script->vm, "file.rmdir", native_file, file_op_rmdir) ||
       !rrs_vm_register_native(script->vm, "file.copy", native_file, file_op_copy) || !register_util_api(script->vm) ||
       (host->register_host && !host->register_host(script->vm))) {
      report_error(error, "Unable to register script log bindings");
      release_script(script);
      return false;
   }
   /* Validate and compile the replacement BEFORE detaching the old script. */
   if (old) {
      g_ptr_array_remove_index(host->scripts, old_index);
   }
   for (size_t i = 0; i < rrs_vm_binding_count(script->vm); i++) {
      const rrscript_binding_t *b = rrs_vm_binding(script->vm, i);
      if (b->kind == RRSCRIPT_EVENT && !install_event(script, b)) {
         Log(LOG_CRIT, "scripting", "%s: cannot subscribe %.*s", path, (int)b->name_length, b->name);
      }
      if (b->kind == RRSCRIPT_HOTKEY && !host->client) {
         Log(LOG_INFO, "scripting", "%s: hotkey %.*s unavailable on server", path, (int)b->name_length, b->name);
      }
   }
   g_ptr_array_add(host->scripts, script);
   script->activated = true;
   bool initialized = script_lifecycle(script, "script.init");
   if (!initialized && g_str_has_prefix(relative, "cfgwizard/")) {
      const char *detail = rrs_vm_error(script->vm);
      report_error(error, detail && *detail ? detail : "Page initialization failed");
      g_ptr_array_remove(host->scripts, script);
      return false;
   }
   Log(LOG_INFO, "scripting", "%s %s (%zu bindings)", replacing ? "Reloaded" : "Loaded", relative, rrs_vm_binding_count(script->vm));
   return true;
}
bool rrscript_host_load(rrscript_host_t *host, const char *name, char **error) {
   char *detail = NULL;
   bool ok = activate_script(host, name, false, &detail);
   if (!ok) {
      Log(LOG_CRIT, "scripting", "Script load failed: %s%s%s: %s", host && host->root ? host->root : "", host && host->root ? "/" : "",
          name ? name : "(unknown)", detail ? detail : "unknown error");
   }
   if (error) {
      *error = detail;
   } else {
      g_free(detail);
   }
   return ok;
}
bool rrscript_host_reload(rrscript_host_t *host, const char *name, char **error) {
   /* Use the loaded script's actual identity rather than shadowed paths. */
   if (!host || !name) {
      report_error(error, "Script host unavailable");
      return false;
   }
   guint i = 0;
   script_file_t *script = find_script(host, name, &i);
   if (!script) {
      char *resolved = resolve_name(host, name);
      if (resolved) {
         script = find_script(host, resolved, &i);
         g_free(resolved);
      }
   }
   if (!script) {
      report_error(error, "Script is not loaded");
      return false;
   }
   char *copy = g_strdup(script->name);
   char *detail = NULL;
   bool result = activate_script(host, copy, true, &detail);
   if (!result) {
      Log(LOG_CRIT, "scripting", "Script reload failed: %s/%s: %s", host->root ? host->root : "", copy, detail ? detail : "unknown error");
   }
   if (error) {
      *error = detail;
   } else {
      g_free(detail);
   }
   g_free(copy);
   return result;
}
bool rrscript_host_unload(rrscript_host_t *host, const char *name, char **error) {
   if (error) {
      *error = NULL;
   }
   if (!host || !name) {
      report_error(error, "Script host unavailable");
      return false;
   }
   guint index = 0;
   script_file_t *script = find_script(host, name, &index);
   if (!script) {
      char *resolved = resolve_name(host, name);
      if (resolved) {
         script = find_script(host, resolved, &index);
         g_free(resolved);
      }
   }
   if (!script) {
      report_error(error, "Script is not loaded");
      return false;
   }
   Log(LOG_INFO, "scripting", "Unloaded %s", script->name);
   g_ptr_array_remove_index(host->scripts, index);
   return true;
}
static void collect_script_names(const char *root, const char *prefix, GHashTable *seen) {
   char *directory = g_build_filename(root, prefix, NULL);
   GDir *dir = g_dir_open(directory, 0, NULL);
   if (dir) {
      const char *entry;
      while ((entry = g_dir_read_name(dir))) {
         char *name = g_strconcat(prefix, entry, NULL);
         char *path = g_build_filename(root, name, NULL);
         if (valid_name(name) && g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
            g_hash_table_add(seen, name);
         } else {
            g_free(name);
         }
         g_free(path);
      }
      g_dir_close(dir);
   }
   g_free(directory);
}
static GPtrArray *script_names(rrscript_host_t *host, bool autoload_only) {
   GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   const char *roots[] = {host->root, "/etc/rustyrig/scripts/client", "/usr/share/rustyrig/scripts/client"};
   for (unsigned i = 0; i < (host->client ? G_N_ELEMENTS(roots) : 1); i++) {
      if (!autoload_only) {
         collect_script_names(roots[i], "", seen);
      }
      collect_script_names(roots[i], "autoload/", seen);
      if (host->client) {
         collect_script_names(roots[i], "rackbay/", seen);
         /* Wizard pages are separately listed by UI discovery. */
      }
   }
   GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
   GHashTableIter iter;
   gpointer key;
   g_hash_table_iter_init(&iter, seen);
   while (g_hash_table_iter_next(&iter, &key, NULL)) {
      g_ptr_array_add(names, g_strdup(key));
   }
   g_hash_table_destroy(seen);
   g_ptr_array_sort(names, script_name_compare);
   return names;
}
void rrscript_host_list(rrscript_host_t *host, void (*visit)(const char *, bool, void *), void *user) {
   if (!host || !host->root || !visit) {
      return;
   }
   GPtrArray *names = script_names(host, false);
   for (guint i = 0; i < names->len; i++) {
      const char *name = g_ptr_array_index(names, i);
      visit(name, find_script(host, name, NULL) != NULL, user);
   }
   g_ptr_array_unref(names);
}
/* Emit one startup report so the frontend does not open a dialog for each
 * bad autoload script. Event bus copies this payload for cross-domain use. */
static void publish_startup_errors(const rrscript_host_t *host, GString *errors) {
   if (host->client && errors && errors->len) {
      rr_event_message_t message = {.name = RR_SCRIPT_STARTUP_ERRORS_EVENT, .payload = errors->str, .length = errors->len + 1};
      event_emit_message(&message);
   }
   if (errors) {
      g_string_free(errors, TRUE);
   }
}
rrscript_host_t *rrscript_host_open(const char *directory, bool client, rrscript_host_register_fn register_host) {
   rrscript_host_t *host = g_new0(rrscript_host_t, 1);
   host->client = client;
   g_rec_mutex_init(&host->state_mutex);
   host->register_host = register_host;
   host->root = g_strdup(directory ? directory : "");
   host->scripts = g_ptr_array_new_with_free_func(release_script);
   host->namespaces = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_hash_table_destroy);
   g_hash_table_insert(host->namespaces, g_strdup("global"), g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)rrs_value_free));
   if (!directory || !*directory) {
      return host;
   }
   GString *startup_errors = g_string_new(NULL);
   char *autoload = g_build_filename(directory, "autoload", NULL);
   /* Create only missing directories; never chmod an existing installation.
    * Local-user client scripts default to private permissions. Server-side
    * scripts are managed by an administrator, not through remote uploads. */
   const int permissions = client ? 0700 : 0750;
   if (g_mkdir_with_parents(autoload, permissions) != 0) {
      char *detail = g_strdup_printf("Cannot create script directories under %s: %s", directory, g_strerror(errno));
      Log(LOG_CRIT, "scripting", "%s", detail);
      g_string_append_printf(startup_errors, "%s\n", detail);
      g_free(detail);
      g_free(autoload);
      publish_startup_errors(host, startup_errors);
      return host;
   }
   if (client) {
      char *rackbay = g_build_filename(directory, "rackbay", NULL);
      if (g_mkdir_with_parents(rackbay, permissions) != 0) {
         g_string_append_printf(startup_errors, "Cannot create rackbay directory %s: %s\\n", rackbay, g_strerror(errno));
      }
      g_free(rackbay);
   }
   GPtrArray *names = script_names(host, true);
   for (guint i = 0; i < names->len; i++) {
      const char *name = g_ptr_array_index(names, i);
      char *error = NULL;
      if (!rrscript_host_load(host, name, &error)) {
         g_string_append_printf(startup_errors, "%s: %s\n", name, error ? error : "load failed");
      }
      g_free(error);
   }
   g_ptr_array_unref(names);
   g_free(autoload);
   publish_startup_errors(host, startup_errors);
   return host;
}
void rrscript_host_close(rrscript_host_t *host) {
   if (!host) {
      return;
   }
   if (host->console) {
      release_script(host->console);
   }
   g_ptr_array_unref(host->scripts);
   g_clear_pointer(&host->namespaces, g_hash_table_destroy);
   g_rec_mutex_clear(&host->state_mutex);
   g_free(host->root);
   g_free(host);
}
static bool invoke_named(rrscript_host_t *host, rrscript_binding_kind_t kind, const char *name, const rrs_value_t *context) {
   if (!host) {
      return false;
   }
   for (guint i = 0; i < host->scripts->len; i++) {
      script_file_t *script = g_ptr_array_index(host->scripts, i);
      for (size_t j = 0; j < rrs_vm_binding_count(script->vm); j++) {
         const rrscript_binding_t *b = rrs_vm_binding(script->vm, j);
         if (b->kind == kind && !g_ascii_strcasecmp(b->name, name)) {
            run(script, kind, b->name, context);
            return true; /* First registered command/hotkey wins. */
         }
      }
   }
   return false;
}
void rrscript_host_commands(rrscript_host_t *host, void (*visit)(const char *command, const char *description, const char *script, void *user), void *user) {
   if (!host || !visit) {
      return;
   }
   for (guint i = 0; i < host->scripts->len; i++) {
      const script_file_t *file = g_ptr_array_index(host->scripts, i);
      for (size_t j = 0; j < rrs_vm_binding_count(file->vm); j++) {
         const rrscript_binding_t *b = rrs_vm_binding(file->vm, j);
         if (b->kind != RRSCRIPT_COMMAND || !rrs_vm_binding_description) {
            continue;
         }
         const char *description = rrs_vm_binding_description(file->vm, j);
         if (!description || !*description) {
            continue;
         }
         /* A duplicate name is unreachable: the first registered binding
          * always wins. Display that same winner, not a misleading second. */
         bool shadowed = false;
         for (guint x = 0; x <= i && !shadowed; x++) {
            const script_file_t *prior = g_ptr_array_index(host->scripts, x);
            size_t stop = x == i ? j : rrs_vm_binding_count(prior->vm);
            for (size_t y = 0; y < stop; y++) {
               const rrscript_binding_t *previous = rrs_vm_binding(prior->vm, y);
               if (previous->kind == RRSCRIPT_COMMAND && !g_ascii_strcasecmp(previous->name, b->name)) {
                  shadowed = true;
                  break;
               }
            }
         }
         if (!shadowed) {
            visit(b->name, description, file->name, user);
         }
      }
   }
}
bool rrscript_host_has_command(rrscript_host_t *host, const char *line) {
   if (!host || !line || line[0] != '/') {
      return false;
   }
   size_t length = strcspn(line, " \t\r\n");
   for (guint i = 0; i < host->scripts->len; i++) {
      script_file_t *script = g_ptr_array_index(host->scripts, i);
      for (size_t j = 0; j < rrs_vm_binding_count(script->vm); j++) {
         const rrscript_binding_t *b = rrs_vm_binding(script->vm, j);
         if (b->kind == RRSCRIPT_COMMAND && strlen(b->name) == length && !g_ascii_strncasecmp(b->name, line, length)) {
            return true;
         }
      }
   }
   return false;
}
bool rrscript_host_command(rrscript_host_t *host, const char *line) {
   if (!host || !line || *line != '/') {
      return false;
   }
   const char *p = line;
   while (*p && !g_ascii_isspace(*p)) {
      p++;
   }
   char *name = g_strndup(line, p - line);
   rrs_value_t *context = rrs_dictionary();
   rrs_value_t *value = rrs_string(line);
   rrs_dict_put(context, "line", value);
   rrs_value_free(value);
   value = rrs_string(*p ? p + 1 : "");
   rrs_dict_put(context, "args", value);
   rrs_value_free(value);
   bool result = invoke_named(host, RRSCRIPT_COMMAND, name, context);
   rrs_value_free(context);
   g_free(name);
   return result;
}
/* The console keeps its own VM and variables, while explicitly named
 * state namespaces are shared through the same host as loaded scripts. */
bool rrscript_host_console_eval(rrscript_host_t *host, const char *source, char **output, char **error) {
   if (output) {
      *output = NULL;
   }
   if (error) {
      *error = NULL;
   }
   if (!host || !host->client || !source || strlen(source) > 65536) {
      if (error) {
         *error = g_strdup("Console unavailable or snippet exceeds 64 KiB");
      }
      return false;
   }
   if (!host->console) {
      script_file_t *script = g_new0(script_file_t, 1);
      script->host = host;
      script->state_namespace = g_strdup("global");
      script->client = true;
      script->name = g_strdup("<console>");
      script->filename = g_strdup("<console>");
      g_rec_mutex_init(&script->mutex);
      script->vm = rrs_vm_new();
      if (!script->vm) {
         release_script(script);
         if (error) {
            *error = g_strdup("Out of memory");
         }
         return false;
      }
      g_snprintf(script->gui_owner, sizeof(script->gui_owner), "s%016llx", (unsigned long long)++next_gui_owner);
      g_mutex_lock(&script_vm_owners_mutex);
      if (!script_vm_owners) {
         script_vm_owners = g_hash_table_new(g_direct_hash, g_direct_equal);
      }
      g_hash_table_insert(script_vm_owners, script->vm, script);
      g_mutex_unlock(&script_vm_owners_mutex);
      bool ok = rrs_vm_register_native(script->vm, "log.info", native_log, script_log_info) &&
                rrs_vm_register_native(script->vm, "log.warn", native_log, script_log_warn) &&
                rrs_vm_register_native(script->vm, "file.read", native_file, file_op_read) &&
                rrs_vm_register_native(script->vm, "file.write", native_file, file_op_write) &&
                rrs_vm_register_native(script->vm, "file.append", native_file, file_op_append) &&
                rrs_vm_register_native(script->vm, "file.exists", native_file, file_op_exists) &&
                rrs_vm_register_native(script->vm, "file.list", native_file, file_op_list) &&
                rrs_vm_register_native(script->vm, "file.rename", native_file, file_op_rename) &&
                rrs_vm_register_native(script->vm, "file.remove", native_file, file_op_remove) &&
                rrs_vm_register_native(script->vm, "file.mkdir", native_file, file_op_mkdir) &&
                rrs_vm_register_native(script->vm, "file.rmdir", native_file, file_op_rmdir) &&
                rrs_vm_register_native(script->vm, "file.copy", native_file, file_op_copy) && register_util_api(script->vm) &&
                rrs_vm_register_native(script->vm, "debug.scripts", native_debug_inspect, host) &&
                rrs_vm_register_native(script->vm, "debug.keys", native_debug_inspect, host) &&
                rrs_vm_register_native(script->vm, "debug.state", native_debug_inspect, host) &&
                rrs_vm_register_native(script->vm, "debug.namespaces", native_debug_namespaces, host) &&
                rrs_vm_register_native(script->vm, "debug.trace", native_debug_trace, host) && (!host->register_host || host->register_host(script->vm));
      if (!ok) {
         release_script(script);
         if (error) {
            *error = g_strdup("Unable to register console APIs");
         }
         return false;
      }
      host->console = script;
   }
   script_file_t *script = host->console;
   rrs_value_t *result = NULL;
   g_rec_mutex_lock(&script->mutex);
   bool ok = rrs_vm_eval(script->vm, source, &result);
   if (ok) {
      if (output) {
         *output = rrs_value_repr(result);
      }
   } else if (error) {
      *error = g_strdup(rrs_vm_error(script->vm));
   }
   rrs_value_free(result);
   g_rec_mutex_unlock(&script->mutex);
   return ok;
}
bool rrscript_host_hotkey(rrscript_host_t *host, const char *sequence) {
   if (!host || !host->client || !sequence) {
      return false;
   }
   return invoke_named(host, RRSCRIPT_HOTKEY, sequence, NULL);
}
