// SPDX-License-Identifier: GPL-2.0-only
/* Optional GTK responsiveness diagnostics. No GTK calls from watchdog thread.
 * profiling.gtk.* options control ~/rustyrig-gtk-profile-PID.log.
 * GTK progress is measured by its own main-context timeout; a worker samples
 * independently, even when the UI thread is blocked in a signal handler. */
#include "gtk.profile.h"
#include <librustyaxe/config.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <stdarg.h>
#include <librustyaxe/logger.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>
#include <errno.h>
#ifdef __linux__
#include <dirent.h>
#include <stdlib.h>
#endif

static volatile gint running, heartbeat;
static GThread *watchdog;
static guint heartbeat_timer;
static FILE *report;
static gboolean enabled, detailed, metric_records, thread_records, heartbeat_records;
static gboolean slow_records = TRUE, event_records = TRUE;
static gboolean write_stdout = TRUE, write_file = TRUE, write_logger = TRUE;
static gint64 stall_threshold_us = 500000, slow_threshold_us = 250000;
static GMutex output_lock;
/* An independent watchdog must not inspect GTK widgets or the event bus
 * while GTK is stuck. Capture only bounded names and timestamps here. */
typedef struct {
   char name[96];
   unsigned subscriber_id;
   gint64 started_us;
} GtkProfileEvent;
static GMutex event_lock;
static GtkProfileEvent active_events[16];
static unsigned active_depth;
void rr_gtk_profile_event_begin(const char *event, unsigned subscriber_id) {
   if (!enabled || !event_records) {
      return;
   }
   g_mutex_lock(&event_lock);
   if (active_depth < G_N_ELEMENTS(active_events)) {
      GtkProfileEvent *slot = &active_events[active_depth];
      g_strlcpy(slot->name, event ? event : "unattributed", sizeof(slot->name));
      slot->subscriber_id = subscriber_id;
      slot->started_us = g_get_monotonic_time();
   }
   if (active_depth < 1024) {
      active_depth++;
   }
   g_mutex_unlock(&event_lock);
}
void rr_gtk_profile_event_end(void) {
   if (!enabled || !event_records) {
      return;
   }
   g_mutex_lock(&event_lock);
   if (active_depth) {
      active_depth--;
   }
   g_mutex_unlock(&event_lock);
}

/* Emit one identical record to the easy-to-find file, stdout and Log().
 * Never call GTK APIs from the independent watchdog thread. */
static void profile_emit(const char *format, ...) {
   va_list args;
   va_start(args, format);
   char *line = g_strdup_vprintf(format, args);
   va_end(args);
   if (!line) {
      return;
   }
   g_mutex_lock(&output_lock);
   if (report) {
      fprintf(report, "%s\n", line);
      fflush(report);
   }
   if (write_stdout) {
      fprintf(stdout, "%s\n", line);
      fflush(stdout);
   }
   g_mutex_unlock(&output_lock);
   /* In lightweight mode avoid the potentially blocked core logger. */
   if (detailed && write_logger) {
      Log(LOG_INFO, "profiling.gtk", "%s", line);
   }
   g_free(line);
}

gboolean rr_gtk_profile_enabled(void) {
   return enabled && detailed;
}
static gboolean profile_heartbeat(gpointer unused) {
   (void)unused;
   g_atomic_int_inc(&heartbeat);
   return G_SOURCE_CONTINUE;
}
void rr_gtk_profile_slow(const char *name, gint64 started_us) {
   if (!enabled || !slow_records || !name) {
      return;
   }
   gint64 elapsed = g_get_monotonic_time() - started_us;
   if (elapsed >= slow_threshold_us) {
      profile_emit("GTK SLOW CALLBACK name=%s duration_ms=%.1f", name, elapsed / 1000.);
   }
}
void rr_gtk_profile_metric(const char *name, const char *message) {
   if (!enabled || !metric_records || !name || !message) {
      return;
   }
   profile_emit("GTK METRIC %s %s", name, message);
}
static double cpu_ms(void) {
   struct rusage usage;
   if (getrusage(RUSAGE_SELF, &usage)) {
      return 0.;
   }
   return usage.ru_utime.tv_sec * 1000. + usage.ru_utime.tv_usec / 1000. + usage.ru_stime.tv_sec * 1000. + usage.ru_stime.tv_usec / 1000.;
}
#ifdef __linux__
static void profile_threads(void) {
   DIR *dir = opendir("/proc/self/task");
   if (!dir) {
      return;
   }
   struct dirent *entry;
   while ((entry = readdir(dir))) {
      if (entry->d_name[0] == '.') {
         continue;
      }
      char path[128], name[80] = "?", wait[80] = "?";
      g_snprintf(path, sizeof(path), "/proc/self/task/%s/comm", entry->d_name);
      FILE *f = fopen(path, "r");
      if (f) {
         if (fgets(name, sizeof(name), f)) {
            g_strchomp(name);
         }
         fclose(f);
      }
      g_snprintf(path, sizeof(path), "/proc/self/task/%s/wchan", entry->d_name);
      f = fopen(path, "r");
      if (f) {
         if (fgets(wait, sizeof(wait), f)) {
            g_strchomp(wait);
         }
         fclose(f);
      }
      double thread_cpu = -1.;
      g_snprintf(path, sizeof(path), "/proc/self/task/%s/stat", entry->d_name);
      f = fopen(path, "r");
      if (f) {
         char statline[4096];
         if (fgets(statline, sizeof(statline), f)) {
            char *end = strrchr(statline, ')');
            if (end && end[1] == ' ') {
               char **fields = g_strsplit(end + 2, " ", -1);
               if (g_strv_length(fields) > 12) {
                  guint64 ticks = g_ascii_strtoull(fields[11], NULL, 10) + g_ascii_strtoull(fields[12], NULL, 10);
                  long hz = sysconf(_SC_CLK_TCK);
                  if (hz > 0) {
                     thread_cpu = (double)ticks * 1000. / hz;
                  }
               }
               g_strfreev(fields);
            }
         }
         fclose(f);
      }
      profile_emit("  thread tid=%s name=%s wait=%s cpu_total_ms=%.1f", entry->d_name, name, wait, thread_cpu);
   }
   closedir(dir);
}
#endif
static gpointer profile_watch(gpointer unused) {
   (void)unused;
   gint last_beat = g_atomic_int_get(&heartbeat);
   gint64 last_advance = g_get_monotonic_time(), last_report = 0;
   gint64 last_cpu_time = last_advance;
   double last_cpu = cpu_ms();
   while (g_atomic_int_get(&running)) {
      g_usleep(200000);
      gint64 now = g_get_monotonic_time();
      gint count = g_atomic_int_get(&heartbeat);
      if (count != last_beat) {
         last_beat = count;
         last_advance = now;
      }
      gint64 stalled = now - last_advance;
      if (stalled >= stall_threshold_us && now - last_report >= 2000000) {
         double cpu = cpu_ms();
         double interval_ms = (now - last_cpu_time) / 1000.;
         double percent = interval_ms > 0 ? 100. * (cpu - last_cpu) / interval_ms : 0.;
         GtkProfileEvent active = {0};
         g_mutex_lock(&event_lock);
         if (active_depth) {
            unsigned index = MIN(active_depth, (unsigned)G_N_ELEMENTS(active_events)) - 1;
            active = active_events[index];
         }
         g_mutex_unlock(&event_lock);
         profile_emit("GTK STALL duration_ms=%.0f process_cpu_pct=%.1f"
                      " heartbeat=%d event=%s subscriber_id=%08x active_ms=%" G_GINT64_FORMAT,
                      stalled / 1000., percent, count, active.name[0] ? active.name : "other-gtk-source", active.subscriber_id,
                      active.started_us ? (now - active.started_us) / 1000 : 0);
#ifdef __linux__
         if (thread_records) {
            profile_threads();
         }
#endif
         last_report = now;
      } else if (heartbeat_records && now - last_report >= 5000000) {
         double cpu = cpu_ms();
         double interval_ms = (now - last_cpu_time) / 1000.;
         profile_emit("GTK HEARTBEAT count=%d process_cpu_pct=%.1f", count, interval_ms > 0 ? 100. * (cpu - last_cpu) / interval_ms : 0.);
         last_report = now;
      }
      if (now - last_cpu_time >= 1000000) {
         last_cpu = cpu_ms();
         last_cpu_time = now;
      }
   }
   return NULL;
}
void rr_gtk_profile_start(void) {
   if (enabled) {
      return;
   }
   /* Snapshot all settings on the GTK owner thread; the watchdog only
    * reads these immutable values and never touches configuration/GTK. */
   detailed = cfg_get_bool("profiling.gtk.detailed", false);
   if (!cfg_get_bool("profiling.gtk.watchdog", true) && !detailed) {
      return;
   }
   metric_records = detailed && cfg_get_bool("profiling.gtk.metrics", true);
   slow_records = cfg_get_bool("profiling.gtk.slow-callbacks", true);
   event_records = cfg_get_bool("profiling.gtk.events", true);
   thread_records = detailed && cfg_get_bool("profiling.gtk.threads", true);
   heartbeat_records = detailed && cfg_get_bool("profiling.gtk.heartbeat", true);
   write_stdout = cfg_get_bool("profiling.gtk.stdout", true);
   write_file = cfg_get_bool("profiling.gtk.file", true);
   write_logger = cfg_get_bool("profiling.gtk.log", true);
   stall_threshold_us = (gint64)CLAMP(cfg_get_int("profiling.gtk.stall-ms", 500), 100, 60000) * 1000;
   slow_threshold_us = (gint64)CLAMP(cfg_get_int("profiling.gtk.slow-ms", 250), 10, 60000) * 1000;
   char *path = g_strdup_printf("%s/rustyrig-gtk-profile-%ld.log", g_get_home_dir(), (long)getpid());
   if (write_file) {
      report = g_fopen(path, "a");
   }
   if (report) {
      setvbuf(report, NULL, _IOLBF, 0);
   }
   enabled = TRUE;
   if (detailed) {
      profile_emit("PROFILE START pid=%ld file=%s", (long)getpid(), path);
   }
   g_free(path);
   g_atomic_int_set(&running, 1);
   heartbeat_timer = g_timeout_add(50, profile_heartbeat, NULL);
   watchdog = g_thread_new("rr-gtk-watchdog", profile_watch, NULL);
}
void rr_gtk_profile_stop(void) {
   if (!enabled) {
      return;
   }
   g_atomic_int_set(&running, 0);
   if (watchdog) {
      g_thread_join(watchdog);
      watchdog = NULL;
   }
   if (heartbeat_timer) {
      g_source_remove(heartbeat_timer);
      heartbeat_timer = 0;
   }
   g_mutex_lock(&output_lock);
   if (report) {
      fclose(report);
      report = NULL;
   }
   g_mutex_unlock(&output_lock);
   enabled = FALSE;
   detailed = FALSE;
   metric_records = thread_records = heartbeat_records = FALSE;
}
