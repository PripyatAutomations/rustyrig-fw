//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
// Isolated SDR host; drivers own their external device transport.
#include <librrprotocol/bridge.sdr.h>
#include <librrprotocol/bridge.ipc.h>
#include <librrprotocol/bridge.media.h>
#include <librrprotocol/bridge.iq.h>
#include <time.h>
#include <librrprotocol/bridge.config.h>
#include <librustyaxe/core.h>
#include <poll.h>
#include <errno.h>
#include <unistd.h>
#include <stdio.h>
#include <stdarg.h>
#include <librustyaxe/logger.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <string.h>
#include <limits.h>

/* An installed bridge must use its installed driver; a bridge built in the
 * checkout should load its sibling bin/ driver, not an unrelated installed
 * ABI version. Never search the process working directory implicitly. */
static bool bridge_driver_exists(const char *directory, const char *driver) {
   char path[PATH_MAX];
   struct stat info;
   int n = snprintf(path, sizeof(path), "%s/rrbridge-%s.so", directory, driver);
   return n > 0 && (size_t)n < sizeof(path) && stat(path, &info) == 0 && S_ISREG(info.st_mode);
}

static const char *bridge_resolve_modules(const char *requested, const char *driver, const char *program, char *output, size_t capacity) {
   if (requested && *requested && strcmp(requested, "auto") && strcmp(requested, "bin")) {
      return requested; /* Existing explicit absolute directory validation below. */
   }
   char executable[PATH_MAX], resolved[PATH_MAX];
   ssize_t count = readlink("/proc/self/exe", executable, sizeof(executable) - 1);
   if (count > 0 && (size_t)count < sizeof(executable)) {
      executable[count] = 0;
   } else if (program && realpath(program, resolved)) {
      snprintf(executable, sizeof(executable), "%s", resolved);
   } else {
      executable[0] = 0;
   }
   if (executable[0]) {
      char *slash = strrchr(executable, '/');
      if (slash && slash != executable) {
         *slash = 0;
         /* The source checkout has a bin/rrbridge and bin/rrbridge-kiwi.so.
          * Avoid loading arbitrary sibling modules for installed binaries. */
         size_t len = strlen(executable);
         bool source_bin = len >= 4 && !strcmp(executable + len - 4, "/bin") &&
                           strncmp(executable, "/usr/", 5) && strncmp(executable, "/opt/", 5);
         if (source_bin && bridge_driver_exists(executable, driver) && strlen(executable) < capacity) {
            snprintf(output, capacity, "%s", executable);
            return output;
         }
      }
   }
   const char *installed = "/usr/lib/rustyrig/modules/rrbridge";
   if (bridge_driver_exists(installed, driver)) {
      return installed;
   }
   /* Let the existing error path report missing installed modules. */
   return installed;
}

time_t now;

struct bridge_host {
   const char *name, *driver;
   bool failed;
   uint64_t pending;
   bool metadata_online, state_seen, shutdown_requested;
   uint64_t online_transitions, offline_transitions;
   uint64_t media_ready_since, media_start_since, first_media_us;
   bool pcm_flowing, iq_flowing, media_timeout_reported;
   const rrp_sdr_driver_t *api;
   void *instance;
   rrp_bridge_ipc_message_t caps;
   uint64_t stats_ipc_in, stats_ipc_out, stats_pcm_bytes, stats_pcm_frames, stats_errors;
   uint64_t pcm_ipc_dropped_samples, pcm_ipc_drop_report_at;
   uint64_t iq_frames, iq_samples, iq_drops, iq_sequence;
};
static void message(struct bridge_host *host, rrp_bridge_ipc_message_t *m, uint32_t type) {
   rrp_bridge_ipc_init(m, type);
   snprintf(m->name, sizeof(m->name), "%s", host->name);
   snprintf(m->driver, sizeof(m->driver), "%s", host->driver);
}

static void send_message(struct bridge_host *host, const rrp_bridge_ipc_message_t *m) {
   // No unbounded output queue. A stalled parent forces a clean reconnect.
   if (!rrp_bridge_ipc_send(RRP_BRIDGE_IPC_FD, m)) {
      const int saved_errno = errno;
      const bool valid = rrp_bridge_ipc_valid(m);
      /* Avoid Log(): its forwarding callback uses this exact IPC and
       * could recursively fail without exposing the first error. */
      fprintf(stderr, "rrbridge IPC send failed: driver=%s type=%u valid=%s errno=%d (%s)\n",
              host->driver, m->type, valid ? "yes" : "no",
              saved_errno, saved_errno ? strerror(saved_errno) : "validation failed");
      fflush(stderr);
      host->stats_errors++;
      host->failed = true;
   } else {
      host->stats_ipc_out++;
   }
}

/* Collect early configuration/module diagnostics until the HELLO handshake. The callback also forwards ordinary logger events after startup. */
#define BRIDGE_EARLY_LOGS 32
static char early_logs[BRIDGE_EARLY_LOGS][256];
static unsigned early_count;
static struct bridge_host *log_host;
static bool log_ready;
static void forward_log(const char *text) {
   if (!log_host || !log_ready || !text) {
      return;
   }
   rrp_bridge_ipc_message_t m;
   message(log_host, &m, RRP_BRIDGE_IPC_LOG);
   snprintf(m.metadata_value, sizeof(m.metadata_value), "%s", text);
   send_message(log_host, &m);
}

static bool bridge_log_cb(logpriority_t priority, const char *subsys, const char *fmt, va_list ap) {
   char message_text[192], text[256];
   vsnprintf(message_text, sizeof(message_text), fmt, ap);
   snprintf(text, sizeof(text), "[%.48s@%s] %s", subsys ? subsys : "log", log_priority_to_str(priority), message_text);

   if (log_ready) {
      forward_log(text);
   } else if (early_count < BRIDGE_EARLY_LOGS) {
      snprintf(early_logs[early_count++], sizeof(early_logs[0]), "%s", text);
   }

   return true;
}

/* A failed config/module/ABI check happens before HELLO; the normal IPC
 * logger cannot send those buffered messages yet. Write them to the
 * supervised stderr pipe so the client explains a zero-SYN failure. */
static void bridge_startup_error(const char *reason) {
   fprintf(stderr, "rrbridge: startup failed: %s\n", reason);
   for (unsigned i = 0; i < early_count; i++) {
      fprintf(stderr, "rrbridge: %s\n", early_logs[i]);
   }
   fflush(stderr);
}

static void bridge_flush_logs(void) {
   log_ready = true;

   for (unsigned i = 0; i < early_count; ++i) {
      forward_log(early_logs[i]);
   }

   early_count = 0;
}

/* All SDR drivers share this output boundary. The seqpacket PCM wire
 * accepts <=2048 samples per record; decoders such as FFmpeg, Opus and
 * OpenWebRX can legally hand us much bigger bursts. Packetize HERE so
 * oversized valid audio never becomes a fatal worker error. */
static void audio(void *user, const int16_t *samples, size_t count, unsigned rate) {
   struct bridge_host *host = user;
   if (!host || !samples || !count) return;
   if (rate < 8000 || rate > 48000) {
      host->stats_errors++;
      Log(LOG_WARN,"rrbridge.audio","driver=%s bridge=%s unsupported PCM rate=%u Hz",
          host->driver,host->name,rate);
      host->failed = true;
      return;
   }
   for (size_t offset = 0; offset < count; ) {
      const size_t length = count - offset > RRP_BRIDGE_MEDIA_SAMPLES ?
         RRP_BRIDGE_MEDIA_SAMPLES : count - offset;
      const int sent = rrp_bridge_media_send(RRP_BRIDGE_MEDIA_FD, samples + offset, length, rate);
      if (sent < 0) {
         const int saved_errno = errno;
         host->stats_errors++;
         Log(LOG_WARN,"rrbridge.audio",
             "driver=%s bridge=%s PCM IPC send failed rate=%u samples=%zu offset=%zu errno=%d (%s)",
             host->driver,host->name,rate,length,offset,saved_errno,
             saved_errno ? strerror(saved_errno) : "invalid bridge media frame");
         host->failed = true;
         return;
      }
      if (sent == 0) {
         /* Backpressure is an expected lossy-media condition, not a
          * closed worker. Do not falsely count dropped frames as sent. */
         host->pcm_ipc_dropped_samples += length;
         uint64_t now = mono_us();
         if (!host->pcm_ipc_drop_report_at || now - host->pcm_ipc_drop_report_at >= UINT64_C(5000000)) {
            Log(LOG_WARN, "rrbridge.audio", "driver=%s bridge=%s PCM IPC backpressure: cumulative dropped samples=%llu rate=%u",
                host->driver, host->name, (unsigned long long)host->pcm_ipc_dropped_samples, rate);
            host->pcm_ipc_drop_report_at = now;
         }
         offset += length;
         continue;
      }
      host->stats_pcm_frames++;
      host->stats_pcm_bytes += length * sizeof(*samples);
      if (!host->pcm_flowing) {
         host->pcm_flowing = true;
         host->first_media_us = mono_us();
         Log(LOG_INFO,"rrbridge.audio",
             "driver=%s bridge=%s PCM audio flow started rate=%u Hz samples=%zu first-frame-after-ready=%llums",
             host->driver,host->name,rate,length,
             (unsigned long long)(host->media_ready_since && host->first_media_us>=host->media_ready_since
                 ? (host->first_media_us-host->media_ready_since)/1000 : 0));
      }
      offset += length;
   }
}

/* FD6 is lossy RF data only. Never stall control or audio for a slow
 * consumer; a failed/closed channel is a worker lifecycle failure. */
static void iq(void *user, const void *samples, size_t complex_count, uint32_t rate, uint64_t center_hz, unsigned format) {
   struct bridge_host *host = user;
   int rc = rrp_bridge_iq_send(RRP_BRIDGE_IQ_FD, samples, complex_count, rate, center_hz, format, (uint32_t)++host->iq_sequence);
   if (rc < 0) {
      host->stats_errors++;
      host->failed = true;
   } else if (rc == 0) {
      host->iq_drops++;
   } else {
      host->iq_frames++;
      host->iq_samples += complex_count;
      if (!host->iq_flowing && complex_count) {
         host->iq_flowing=true;
         Log(LOG_INFO,"rrbridge.audio",
             "driver=%s bridge=%s IQ sample flow started rate=%u Hz complex_samples=%zu (audio requires downstream demodulation)",
             host->driver,host->name,rate,complex_count);
      }
   }
}

static void metadata(void *user, const char *key, const char *value) {
   struct bridge_host *host = user;

   if (!key || !value || !*value) {
      return;
   }
   rrp_bridge_ipc_message_t m;
   message(host, &m, RRP_BRIDGE_IPC_METADATA);
   snprintf(m.metadata_key, sizeof(m.metadata_key), "%s", key);
   snprintf(m.metadata_value, sizeof(m.metadata_value), "%s", value);

   /* Statistics are advisory; a full IPC socket must not stop a radio. Control, status and state messages retain strict delivery semantics. */
   if (!strcmp(key, "_rr_stats") || !strcmp(key, "traffic.rx") || !strcmp(key, "traffic.tx")) {
      if (rrp_bridge_ipc_send(RRP_BRIDGE_IPC_FD, &m)) {
         host->stats_ipc_out++;
      }

      return;
   }
   if (!rrp_bridge_ipc_valid(&m)) {
      /* Invalid metadata previously looked like a mysterious worker exit
       * because the normal IPC send silently failed before the Kiwi
       * connection could reach online. */
      fprintf(stderr, "rrbridge: invalid metadata key '%s' from driver '%s'\n", m.metadata_key, host->driver);
      fflush(stderr);
      host->stats_errors++;
      host->failed = true;
      return;
   }
   send_message(host, &m);
}

static void status(void *user, const char *text) {
   struct bridge_host *host = user;
   now = time(NULL);

   if (!text || !*text) {
      return;
   }
   /* Keep connection/startup diagnostics visible for troubleshooting. Only suppress repetitive healthy 10-second waterfall counters. */
   static const char wf_stats[] = "Kiwi RF waterfall/10s received=";

   if (!strncmp(text, wf_stats, sizeof(wf_stats) - 1)) {
      return;
   }
   /* These are failures affecting real RX usability, not routine online
    * messages. Send warning severity through the supervised IPC logger. */
   bool bad = strstr(text, "stalled") || strstr(text, "timeout") ||
              strstr(text, "failed") || strstr(text, "denied") ||
              strstr(text, "disconnected") || strstr(text, "unsupported") ||
              strstr(text, "invalid") || strstr(text, "requires libopus") ||
              strstr(text, "rejected") || strstr(text, "transport error") ||
              strstr(text, "WebSocket closed");
   Log(bad ? LOG_WARN : LOG_INFO, "rrbridge",
       "driver=%s bridge=%s %s",
       host && host->driver ? host->driver : "unknown",
       host && host->name ? host->name : "unknown", text);
   /* The logger callback forwards this event with all other diagnostics. */
}

static const char *setting(void *user, const char *key) {
   struct bridge_host *host = user;
   const char *value = rrp_bridge_config_get(host->name, key);

   if (!value) {
      char name[96];
      snprintf(name, sizeof(name), "bridge.%s", key);
      value = cfg_get(name);
   }

   return value;
}

static bool capability_message(struct bridge_host *host, rrp_bridge_ipc_message_t *m) {
   rrp_sdr_capabilities_t caps = {0};

   if (!host->api || !host->instance || !host->api->capabilities(host->instance, &caps)) {
      return false;
   }
   message(host, m, RRP_BRIDGE_IPC_CAPABILITIES);
   m->flags = (caps.rx ? RRP_BRIDGE_RX : 0) | (caps.tx ? RRP_BRIDGE_TX : 0) | (caps.rx_audio ? RRP_BRIDGE_RX_AUDIO : 0) | (caps.rx_iq ? RRP_BRIDGE_RX_IQ : 0) |
              (caps.rx_waterfall ? RRP_BRIDGE_WATERFALL : 0) | (caps.tx_audio ? RRP_BRIDGE_TX_AUDIO : 0);
   m->waterfall_zoom_min = caps.waterfall_zoom ? caps.waterfall_zoom_min : 0;
   m->waterfall_zoom_max = caps.waterfall_zoom ? caps.waterfall_zoom_max : 0;
   m->rx_min_hz = caps.rx_min_hz;
   m->rx_max_hz = caps.rx_max_hz;
   m->tx_min_hz = caps.tx_min_hz;
   m->tx_max_hz = caps.tx_max_hz;

   if ((caps.rx_modes && strlen(caps.rx_modes) >= sizeof(m->rx_modes)) || (caps.tx_modes && strlen(caps.tx_modes) >= sizeof(m->tx_modes))) {
      return false;
   }
   snprintf(m->rx_modes, sizeof(m->rx_modes), "%s", caps.rx_modes ? caps.rx_modes : "");
   snprintf(m->tx_modes, sizeof(m->tx_modes), "%s", caps.tx_modes ? caps.tx_modes : "");

   return rrp_bridge_ipc_valid(m);
}

static void state(void *user, bool available, uint64_t hz, const char *mode) {
   struct bridge_host *host = user;
   rrp_bridge_ipc_message_t m;
   /* Each plugin uses this callback, so the lifecycle is reported even
    * when its own status strings are incomplete or missing. */
   if (!host->state_seen || available != host->metadata_online) {
      Log(LOG_INFO, "rrbridge.lifecycle", "driver=%s bridge=%s state=%s%s%s frequency=%llu mode=%s",
          host->driver,host->name,available?"online":host->state_seen?"offline":"initializing",
          available?" (receiver ready)":"",!available&&host->state_seen?" (connection lost)":"",
          (unsigned long long)hz,mode?mode:"");
      if (host->state_seen) {
         if (available) host->online_transitions++;
         else host->offline_transitions++;
      }
   }
   host->state_seen=true;

   if (available) {
      if (!capability_message(host, &m)) {
         fprintf(stderr, "rrbridge capabilities invalid: driver=%s receiver state online\n", host->driver);
         fflush(stderr);
         host->stats_errors++;
         host->failed = true;
         return;
      }

      if (memcmp(&host->caps, &m, sizeof(m))) {
         send_message(host, &m);
         host->caps = m;
      }
   }

   if (available && !host->metadata_online) {
      char low[32], high[32];
      snprintf(low, sizeof(low), "%llu", (unsigned long long)host->caps.rx_min_hz);
      snprintf(high, sizeof(high), "%llu", (unsigned long long)host->caps.rx_max_hz);
      metadata(host, "driver", host->driver);
      metadata(host, "low_hz", low);
      metadata(host, "high_hz", high);
   }
   if (available && !host->metadata_online) {
      host->media_ready_since=mono_us();
      host->media_timeout_reported=false;
      /* Some drivers deliver a first PCM frame before signaling online.
       * Preserve that success; no timeout should be reported for such a stream. */
   } else if (!available && host->metadata_online) {
      host->media_ready_since=0;
      host->pcm_flowing=false;
      host->iq_flowing=false;
      host->media_timeout_reported=false;
   }
   host->metadata_online = available;
   message(host, &m, RRP_BRIDGE_IPC_STATE);
   m.available = available;
   m.frequency_hz = hz;
   snprintf(m.mode, sizeof(m.mode), "%s", mode ? mode : "");
   send_message(host, &m);
}

static void complete(void *user, uint64_t request, bool success) {
   struct bridge_host *host = user;

   if (!request || request != host->pending) {
      fprintf(stderr, "rrbridge completion mismatch: driver=%s request=%llu pending=%llu\n",
              host->driver,(unsigned long long)request,(unsigned long long)host->pending);
      fflush(stderr);
      host->stats_errors++;
      host->failed = true;
      return;
   }
   rrp_bridge_ipc_message_t m;
   message(host, &m, RRP_BRIDGE_IPC_RESULT);
   m.request = request;
   m.success = success;
   host->pending = 0;
   send_message(host, &m);
}

static void usage(const char *prog) {
   fprintf(stderr, "Usage: %s --config FILE --bridge NAME [--probe]\n", prog);
}

int main(int argc, char **argv) {
   const char *file = NULL, *name = NULL;
   bool probe = false;

   for (int i = 1; i < argc; i++) {
      if (!strcmp(argv[i], "--config") && i + 1 < argc) {
         file = argv[++i];
      } else if (!strcmp(argv[i], "--bridge") && i + 1 < argc) {
         name = argv[++i];
      } else if (!strcmp(argv[i], "--probe")) {
         probe = true;
      } else {
         usage(argv[0]);

         return EXIT_FAILURE;
      }
   }

   if (!file || !name || strlen(name) >= 64) {
      usage(argv[0]);

      return EXIT_FAILURE;
   }
   // Keep connection diagnostics without logging every audio socket read/write.
   now = time(NULL);
   logger_init("-", false);

   if (!probe) {
      log_add_callback(bridge_log_cb, LOG_CALLBACK_FILTERED);
   }

   if (!rrp_bridge_config_init() || !(cfg = cfg_load(file))) {
      bridge_startup_error("cannot load bridge configuration (check [bridge] and [bridge:local])");
      return EXIT_FAILURE;
   }
   const char *driver_name = rrp_bridge_config_get(name, "driver");

   if (!driver_name || !*driver_name || strlen(driver_name) >= 64 ||
       strspn(driver_name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != strlen(driver_name)) {
      bridge_startup_error("missing or invalid driver in named bridge configuration");
      return EXIT_FAILURE;
   }
   char resolved_modules[PATH_MAX];
   const char *directory = bridge_resolve_modules(cfg_get("bridge.modules"), driver_name, argv[0], resolved_modules, sizeof(resolved_modules));

   struct stat module_stat;

   if (directory[0] != '/' || stat(directory, &module_stat) != 0 || !S_ISDIR(module_stat.st_mode)) {
      Log(LOG_CRIT, "bridge", "Invalid installed bridge module directory '%s'. Install rrbridge modules before starting.", directory);
      bridge_startup_error("bridge module directory missing or inaccessible (install rustyrig-rrbridge)");
      return EXIT_FAILURE;
   }

   if (dict_add(cfg, "path.modules", directory)) {
      bridge_startup_error("could not configure bridge module directory");
      return EXIT_FAILURE;
   }
   char module[128];
   snprintf(module, sizeof(module), "rrbridge-%s", driver_name);

   Log(LOG_INFO, "rrbridge.lifecycle", "bridge=%s driver=%s loading module=%s path=%s",name,driver_name,module,directory);
   if (!rr_load_module(module)) {
      fprintf(stderr, "rrbridge: cannot load %s.so from %s (check installed module, dependencies and librrprotocol ABI)\n", module, directory);
      bridge_startup_error("could not load SDR driver module (check module package and librrprotocol ABI)");
      return EXIT_FAILURE;
   }
   Log(LOG_INFO, "rrbridge.lifecycle", "bridge=%s driver=%s module load succeeded",name,driver_name);
   struct bridge_host host = {.name = name, .driver = driver_name};
   rrp_sdr_host_t callbacks = {
      .audio_pcm16 = audio, .iq = iq, .metadata = metadata, .status = status, .state = state, .complete = complete, .setting = setting, .user = &host};
   const rrp_sdr_driver_t *driver = rrp_sdr_find(driver_name);
   void *instance = driver ? driver->create(&callbacks) : NULL;
   host.api = driver;
   host.instance = instance;

   if (!probe) {
      log_host = &host;
   }
   rrp_bridge_ipc_message_t m = {0};
   bool ok = instance && capability_message(&host, &m);
   host.caps = m;
   rrp_sdr_capabilities_t caps = {0};

   if (ok) {
      ok = driver->capabilities(instance, &caps);
   }
   if (!ok) {
      Log(LOG_WARN, "rrbridge.lifecycle", "bridge=%s driver=%s initialization failed: driver=%s instance=%s capabilities=%s",
          name,driver_name,driver?"registered":"missing",instance?"created":"missing",instance?"invalid":"not checked");
      bridge_startup_error("SDR driver registration, instance creation or capabilities failed");
   }

   if (ok && probe) {
      printf("rrbridge [%s]: driver=%s rx=%d tx=%d rx_audio=%d\n", name, driver_name, caps.rx, caps.tx, caps.rx_audio);
   }

   if (ok && !probe) {
      rrp_bridge_ipc_message_t hello;
      message(&host, &hello, RRP_BRIDGE_IPC_HELLO);
      send_message(&host, &hello);
      bridge_flush_logs();
      Log(LOG_INFO, "rrbridge.lifecycle", "bridge=%s driver=%s initialized; rx=%s rx_audio=%s rx_iq=%s; starting transport",
          name,driver_name,caps.rx?"yes":"no",caps.rx_audio?"yes":"no",caps.rx_iq?"yes":"no");
      send_message(&host, &m);
      state(&host, false, 0, NULL);
      ok = !host.failed && driver->start(instance);
      if (ok && !host.failed) {
         host.media_start_since=mono_us();
         Log(LOG_INFO, "rrbridge.lifecycle", "bridge=%s driver=%s start accepted; waiting for receiver readiness and RX media",name,driver_name);
      } else {
         Log(LOG_WARN, "rrbridge.lifecycle", "bridge=%s driver=%s start failed; inspect preceding driver diagnostics",name,driver_name);
      }
      uint64_t heartbeat = mono_us();
      while (ok && !host.failed) {
         now = time(NULL);
         struct pollfd fd = {.fd = RRP_BRIDGE_IPC_FD, .events = POLLIN};
         /* Complex IQ is a high-rate source: ten milliseconds between
          * one 8 KiB TCP read per driver poll caps throughput below 1 MB/s.
          * Short polling keeps a 2.4 MS/s CU8 receiver drainable without
          * busy-spinning pure PCM-only/idle receivers. */
         int rc = poll(&fd, 1, (host.caps.flags & RRP_BRIDGE_RX_IQ) ? 1 : 10);

         if (rc < 0 && errno != EINTR) {
            ok = false;
            break;
         }

         if (fd.revents & (POLLHUP | POLLERR | POLLNVAL)) {
            break;
         }

         for (int i = 0; i < 8 && !host.failed; i++) {
            rrp_bridge_ipc_message_t command;
            int got = rrp_bridge_ipc_recv(RRP_BRIDGE_IPC_FD, &command);

            if (!got) {
               break;
            }

            if (got < 0 || strcmp(command.name, name) || strcmp(command.driver, driver_name)) {
               fprintf(stderr, "rrbridge IPC receive invalid: driver=%s recv=%d type=%u name=%s\n",
                       driver_name, got, got > 0 ? command.type : 0,
                       got > 0 ? command.name : "(unreadable)");
               fflush(stderr);
               host.stats_errors++;
               host.failed = true;
               break;
            }
            host.stats_ipc_in++;

            if (command.type == RRP_BRIDGE_IPC_SHUTDOWN) {
               host.shutdown_requested = true;
               Log(LOG_INFO, "rrbridge.lifecycle", "bridge=%s driver=%s shutdown requested by supervisor",name,driver_name);
               goto finished;
            }

            if (command.type == RRP_BRIDGE_IPC_CONTROL) {
               if (!driver->set_control || !driver->set_control(instance, command.metadata_key, command.metadata_value)) {
                  Log(LOG_WARN, "rrbridge", "Unsupported or rejected control %s", command.metadata_key);
               }
               continue;
            }

            if (command.type == RRP_BRIDGE_IPC_WATERFALL) {
               if (driver->set_waterfall) {
                  driver->set_waterfall(instance, command.available != 0, command.flags, command.frequency_hz);
               }
               continue;
            }

            if (command.type != RRP_BRIDGE_IPC_SET || host.pending) {
               fprintf(stderr, "rrbridge unexpected IPC command: driver=%s type=%u pending=%llu\n",
                       driver_name,command.type,(unsigned long long)host.pending);
               fflush(stderr);
               host.stats_errors++;
               host.failed = true;
               break;
            }
            host.pending = command.request;

            if (command.frequency_hz < host.caps.rx_min_hz || command.frequency_hz > host.caps.rx_max_hz ||
                !rrp_bridge_mode_valid(host.caps.rx_modes, command.mode) ||
                !driver->set_receiver(instance, command.request, command.frequency_hz, command.mode)) {
               complete(&host, command.request, false);
            }
         }

         driver->poll(instance);
         uint64_t current = mono_us();
         /* A few drivers signal online only AFTER their first audio frame.
          * Also cover a stalled startup which never reaches online at all. */
         if (!host.metadata_online && host.media_start_since &&
             !host.media_timeout_reported &&
             current - host.media_start_since >= UINT64_C(20000000) &&
             (host.caps.flags & (RRP_BRIDGE_RX_AUDIO | RRP_BRIDGE_RX_IQ)) &&
             !host.pcm_flowing && !host.iq_flowing) {
            host.media_timeout_reported=true;
            Log(LOG_WARN,"rrbridge.audio",
                "driver=%s bridge=%s no RX PCM/IQ flow 20s after plugin start (receiver not online); check connection/authentication and prior driver messages",
                host.driver,host.name);
         }
         /* A connected control channel is not evidence of a functioning RX
          * stream. Emit one warning per online interval, never every poll. */
         if (host.metadata_online && host.media_ready_since &&
             !host.media_timeout_reported &&
             current - host.media_ready_since >= UINT64_C(15000000) &&
             ((host.caps.flags & RRP_BRIDGE_RX_AUDIO && !host.pcm_flowing) ||
              (!(host.caps.flags & RRP_BRIDGE_RX_AUDIO) &&
               (host.caps.flags & RRP_BRIDGE_RX_IQ) && !host.iq_flowing))) {
            host.media_timeout_reported=true;
            Log(LOG_WARN,"rrbridge.audio",
                "driver=%s bridge=%s receiver online for 15s but no %s frames delivered (PCM=%llu IQ=%llu errors=%llu); inspect upstream transport and local routing",
                host.driver,host.name,
                host.caps.flags & RRP_BRIDGE_RX_AUDIO ? "PCM audio" : "IQ",
                (unsigned long long)host.stats_pcm_frames,
                (unsigned long long)host.iq_frames,
                (unsigned long long)host.stats_errors);
         }
         if (current - heartbeat >= 1000000) {
            /* Private supervisor counters: never exported as receiver catalog metadata. No per-packet logging or additional threads. */
            char counters[192];
            snprintf(counters, sizeof(counters), "v1 in=%llu out=%llu pcm_bytes=%llu pcm_frames=%llu errors=%llu", (unsigned long long)host.stats_ipc_in,
                     (unsigned long long)host.stats_ipc_out, (unsigned long long)host.stats_pcm_bytes, (unsigned long long)host.stats_pcm_frames,
                     (unsigned long long)host.stats_errors);
            metadata(&host, "_rr_stats", counters);
            message(&host, &m, RRP_BRIDGE_IPC_HEARTBEAT);
            send_message(&host, &m);
            heartbeat = current;
         }
      }
   }

finished:
   /* Log while the IPC channel and logger are still alive, before closing
    * driver resources; the client can then distinguish clean disconnects
    * from failed worker exits and transient upstream disconnections. */
   if (!probe) {
      Log(host.failed || !ok ? LOG_WARN : LOG_INFO,"rrbridge.lifecycle",
          "bridge=%s driver=%s shutdown begin reason=%s online=%s transitions=online:%llu/offline:%llu pcm_frames=%llu errors=%llu",
          name,driver_name,host.shutdown_requested?"requested":host.failed?"bridge error":!ok?"driver start/poll failure":"control channel closed",
          host.metadata_online?"yes":"no",
          (unsigned long long)host.online_transitions,(unsigned long long)host.offline_transitions,
          (unsigned long long)host.stats_pcm_frames,(unsigned long long)host.stats_errors);
   }
   if (instance) {
      driver->destroy(instance);
   }
   if (!probe) {
      Log(host.failed || !ok ? LOG_WARN : LOG_INFO,"rrbridge.lifecycle",
          "bridge=%s driver=%s shutdown complete result=%s",
          name,driver_name,host.failed || !ok?"failed":"success");
   }
   rr_unload_module(module);
   cfg_fini();

   return ok && !host.failed ? EXIT_SUCCESS : EXIT_FAILURE;
}
