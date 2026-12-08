// SPDX-License-Identifier: GPL-2.0-only
// FM-DX Webserver native receive-only bridge. Its /audio WebSocket offers
// MP3 fallback, decoded by an optional ffmpeg subprocess into RustyRig PCM.
// The /text WebSocket carries the server's shared tuning state and commands.
#include <librrprotocol/bridge.sdr.h>
#include <librrprotocol/bridge.media.h>
#include <rrbridge/fmdx.sweep.h>
#include <curl/curl.h>
#include <librustyaxe/core.h>
#include <librustyaxe/module.h>
#include <librustyaxe/transport.wss.h>
#include <librustyaxe/transport.h>
#include <librustyaxe/json.h>
#include <stdint.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdbool.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
extern char **environ;

#define FMDX_RATE 16000u
#define FMDX_PCM_TICK 320u
#define FMDX_PCM_PREFILL (FMDX_RATE * 400u / 1000u)
#define FMDX_PCM_CAPACITY (FMDX_RATE * 3u)
#define FMDX_MIN_HZ UINT64_C(65000000)
#define FMDX_MAX_HZ UINT64_C(110000000)
#define FMDX_MAX_FRAME (256u * 1024u)
#define FMDX_PENDING_MAX (256u * 1024u)
#define FMDX_RETRY_MAX 4u
#define FMDX_WF_HTTP_MAX (128u * 1024u)
#define FMDX_WF_POLL_US UINT64_C(20000000)
#define FMDX_WF_RETRY_US UINT64_C(90000000)
typedef struct {
   rrp_sdr_host_t host;
   rr_transport_t *audio, *control;
   char audio_url[640], text_url[640], spectrum_url[640];
   CURLM *wf_multi;
   CURL *wf_easy;
   struct curl_slist *wf_headers;
   char wf_body[FMDX_WF_HTTP_MAX + 1u];
   size_t wf_length;
   uint64_t wf_due, wf_last_update;
   unsigned wf_antenna, wf_sequence;
   bool waterfall_enabled, waterfall_reported, waterfall_missing;
   bool started, stopping, online, audio_open, control_open, failed;
   unsigned attempts;
   uint64_t retry, deadline, last_audio, hz, wanted_hz, request, pcm_bytes;
   uint64_t last_control;
   bool reconnect_requested, terminal_reported;
   int decoder_in, decoder_out;
   pid_t decoder_pid;
   uint8_t pending[FMDX_PENDING_MAX];
   size_t pending_pos, pending_len;
   bool pcm_tail_valid;
   uint8_t pcm_tail;
   uint64_t dropped_packets, backpressure_warned;
   int16_t pcm_queue[FMDX_PCM_CAPACITY];
   size_t pcm_head, pcm_used;
   uint64_t pcm_due, pcm_report_at, pcm_emitted, pcm_dropped, pcm_underruns;
} fmdx_receiver;

static const char *setting(fmdx_receiver *r, const char *key) {
   return r->host.setting ? r->host.setting(r->host.user, key) : NULL;
}
static void report(fmdx_receiver *r, const char *message) {
   if (r->host.status) r->host.status(r->host.user, message);
}
/* Spectrum Graph scans are read-only cached RF samples, never native live
 * FFT. The plug-in endpoint returns cached sd="kHz=signal,..." pairs.
 * It must NEVER receive a scan or tuning command from this path. */
static size_t spectrum_recv(char *ptr, size_t size, size_t nmemb, void *opaque) {
   fmdx_receiver *r = opaque;
   if (!r || (size && nmemb > SIZE_MAX / size)) return 0;
   size_t len = size * nmemb;
   if (len > FMDX_WF_HTTP_MAX - r->wf_length) return 0;
   memcpy(r->wf_body + r->wf_length, ptr, len);
   r->wf_length += len;
   r->wf_body[r->wf_length] = 0;
   return len;
}
static void spectrum_close(fmdx_receiver *r) {
   if (r->wf_easy) {
      if (r->wf_multi) curl_multi_remove_handle(r->wf_multi, r->wf_easy);
      curl_easy_cleanup(r->wf_easy);
      r->wf_easy = NULL;
   }
   if (r->wf_multi) {
      curl_multi_cleanup(r->wf_multi);
      r->wf_multi = NULL;
   }
   curl_slist_free_all(r->wf_headers);
   r->wf_headers = NULL;
   r->wf_length = 0;
}
static bool spectrum_start(fmdx_receiver *r) {
   if (!r->waterfall_enabled || r->wf_easy || !r->spectrum_url[0]) return false;
   if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) return false;
   r->wf_multi = curl_multi_init();
   r->wf_easy = curl_easy_init();
   r->wf_headers = curl_slist_append(NULL, "X-Plugin-Name: SpectrumGraphPlugin");
   if (!r->wf_multi || !r->wf_easy || !r->wf_headers) {
      spectrum_close(r);
      return false;
   }
   r->wf_length = 0;
   r->wf_body[0] = 0;
   curl_easy_setopt(r->wf_easy, CURLOPT_URL, r->spectrum_url);
   curl_easy_setopt(r->wf_easy, CURLOPT_HTTPHEADER, r->wf_headers);
   curl_easy_setopt(r->wf_easy, CURLOPT_USERAGENT, "RustyRig/rrbridge-fmdx");
   curl_easy_setopt(r->wf_easy, CURLOPT_WRITEFUNCTION, spectrum_recv);
   curl_easy_setopt(r->wf_easy, CURLOPT_WRITEDATA, r);
   curl_easy_setopt(r->wf_easy, CURLOPT_NOSIGNAL, 1L);
   curl_easy_setopt(r->wf_easy, CURLOPT_FOLLOWLOCATION, 0L);
   curl_easy_setopt(r->wf_easy, CURLOPT_CONNECTTIMEOUT_MS, 3000L);
   curl_easy_setopt(r->wf_easy, CURLOPT_TIMEOUT_MS, 5000L);
   const char *proxy = setting(r, "proxy");
   if (proxy && *proxy) curl_easy_setopt(r->wf_easy, CURLOPT_PROXY, proxy);
   if (curl_multi_add_handle(r->wf_multi, r->wf_easy) != CURLM_OK) {
      spectrum_close(r);
      return false;
   }
   return true;
}
static void spectrum_poll(fmdx_receiver *r, uint64_t now) {
   if (!r->waterfall_enabled) {
      if (r->wf_easy || r->wf_multi) spectrum_close(r);
      return;
   }
   if (!r->wf_easy) {
      if (now < r->wf_due) return;
      r->wf_due = now + FMDX_WF_RETRY_US;
      (void)spectrum_start(r);
      return;
   }
   int running = 0;
   CURLMcode code = curl_multi_perform(r->wf_multi, &running);
   if (code == CURLM_OK && running) return;
   CURLMsg *message = NULL;
   int remaining = 0;
   CURLcode result = CURLE_FAILED_INIT;
   while (r->wf_multi && (message = curl_multi_info_read(r->wf_multi, &remaining))) {
      if (message->msg == CURLMSG_DONE && message->easy_handle == r->wf_easy)
         result = message->data.result;
   }
   long status = 0;
   if (code == CURLM_OK && result == CURLE_OK)
      curl_easy_getinfo(r->wf_easy, CURLINFO_RESPONSE_CODE, &status);
   if (status == 200 && r->wf_length) {
      dict *json = json2dict(r->wf_body);
      if (json) {
         long long update = dict_get_llong(json, "lastUpdate", 0);
         long long server = dict_get_llong(json, "serverTime", 0);
         unsigned antenna = (unsigned)dict_get_llong(json, "ad", 0);
         const char *csv = dict_get(json, "sd", "");
         char key[24];
         /* Spectrum Graph supports multiple antenna inventories. */
         if (antenna < 4u) {
            snprintf(key, sizeof(key), "sd%u", antenna);
            const char *per_antenna = dict_get(json, key, "");
            if (*per_antenna) {
               csv = per_antenna;
               snprintf(key, sizeof(key), "lastUpdate%u", antenna);
               update = dict_get_llong(json, key, update);
            }
         }
         /* Never represent a weeks-old cached band scan as a live waterfall.
          * Send a row once per new scan; do not synthesize fake updates. */
         if (server > 0 && update > 0 && server >= update &&
             server - update <= 900 && (r->wf_last_update != (uint64_t)update ||
                                         r->wf_antenna != antenna)) {
            rr_bridge_spectrum_row row = {0};
            if (rr_fmdx_sweep_row(csv, &row)) {
               row.sequence = ++r->wf_sequence;
               if (rr_bridge_spectrum_send(RR_BRIDGE_SPECTRUM_FD, &row) == 1) {
                  r->wf_last_update = (uint64_t)update;
                  r->wf_antenna = antenna;
                  if (!r->waterfall_reported) {
                     report(r, "FM-DX RF band-scan spectrum available (Spectrum Graph plugin; read-only snapshot, not continuous FFT)");
                     r->waterfall_reported = true;
                  }
               }
            }
         }
         dict_free(json);
      }
      r->wf_due = now + FMDX_WF_POLL_US;
   } else {
      r->wf_due = now + FMDX_WF_RETRY_US;
      if (!r->waterfall_missing && status == 404) {
         report(r, "FM-DX RF spectrum unavailable: optional Spectrum Graph plugin not installed on this receiver");
         r->waterfall_missing = true;
      }
   }
   spectrum_close(r);
}
static void mark_offline(fmdx_receiver *r, const char *why) {
   if (!r->failed) report(r, why);
   r->failed = true;
   if (r->online && r->host.state) r->host.state(r->host.user, false, 0, NULL);
   r->online = false;
   if (r->request && r->host.complete) r->host.complete(r->host.user, r->request, false);
   r->request = 0;
}
static void decoder_stop(fmdx_receiver *r) {
   r->pending_pos = r->pending_len = 0;
   r->pcm_tail_valid = false;
   r->pcm_head = r->pcm_used = 0;
   r->pcm_due = r->pcm_report_at = 0;
   r->pcm_emitted = r->pcm_dropped = r->pcm_underruns = 0;
   if (r->decoder_in >= 0) { close(r->decoder_in); r->decoder_in = -1; }
   if (r->decoder_out >= 0) { close(r->decoder_out); r->decoder_out = -1; }
   if (r->decoder_pid > 0) {
      int status = 0;
      if (waitpid(r->decoder_pid, &status, WNOHANG) == 0) {
         kill(r->decoder_pid, SIGTERM);
         /* Never block the bridge event loop while a decoder exits. */
         (void)waitpid(r->decoder_pid, &status, WNOHANG);
      }
      r->decoder_pid = 0;
   }
}
static bool decoder_start(fmdx_receiver *r) {
   int in[2] = {-1, -1}, out[2] = {-1, -1};
   if (pipe(in) || pipe(out)) {
      if (in[0] >= 0) {close(in[0]); close(in[1]);}
      if (out[0] >= 0) {close(out[0]); close(out[1]);}
      return false;
   }
   posix_spawn_file_actions_t actions;
   if (posix_spawn_file_actions_init(&actions)) {
      close(in[0]);close(in[1]);close(out[0]);close(out[1]);
      return false;
   }
   posix_spawn_file_actions_adddup2(&actions, in[0], STDIN_FILENO);
   posix_spawn_file_actions_adddup2(&actions, out[1], STDOUT_FILENO);
   posix_spawn_file_actions_addclose(&actions, in[1]);
   posix_spawn_file_actions_addclose(&actions, out[0]);
   /* posix_spawnp takes mutable argv pointers. Keep the argument text
    * writable instead of discarding string-literal const qualifiers. */
   char words[][16] = {"ffmpeg", "-hide_banner", "-loglevel", "error", "-nostdin",
      "-f", "mp3", "-i", "pipe:0", "-ac", "1", "-ar", "16000", "-f", "s16le", "pipe:1"};
   char *args[G_N_ELEMENTS(words) + 1u];
   for (size_t i = 0; i < G_N_ELEMENTS(words); i++) args[i] = words[i];
   args[G_N_ELEMENTS(words)] = NULL;
   pid_t pid = 0;
   int result = posix_spawnp(&pid, "ffmpeg", &actions, NULL, args, environ);
   posix_spawn_file_actions_destroy(&actions);
   close(in[0]); close(out[1]);
   if (result) {
      close(in[1]); close(out[0]);
      report(r, "FM-DX decoder could not start: install ffmpeg");
      return false;
   }
   r->decoder_in = in[1];
   r->decoder_out = out[0];
   r->decoder_pid = pid;
   fcntl(r->decoder_in, F_SETFL, fcntl(r->decoder_in, F_GETFL) | O_NONBLOCK);
   fcntl(r->decoder_out, F_SETFL, fcntl(r->decoder_out, F_GETFL) | O_NONBLOCK);
   return true;
}
/* Nonblocking FFmpeg input can accept only part of a frame.
 * Retain its remainder and retry on subsequent core ticks. */
static void decoder_flush(fmdx_receiver *r) {
   if (r->decoder_in < 0) return;
   while (r->pending_pos < r->pending_len) {
      ssize_t n = write(r->decoder_in, r->pending + r->pending_pos,
                        r->pending_len - r->pending_pos);
      if (n > 0) r->pending_pos += (size_t)n;
      else if (n < 0 && errno == EINTR) continue;
      else if (n < 0 && (errno == EAGAIN
#if EWOULDBLOCK != EAGAIN
                         || errno == EWOULDBLOCK
#endif
                        )) return;
      else { mark_offline(r, "FM-DX MP3 decoder input closed or failed"); r->reconnect_requested = true; return; }
   }
   r->pending_pos = r->pending_len = 0;
}
static void decoder_queue(fmdx_receiver *r, const uint8_t *data, size_t len) {
   if (!len || len > FMDX_PENDING_MAX || r->decoder_in < 0) return;
   decoder_flush(r);
   if (r->pending_pos && r->pending_len + len > FMDX_PENDING_MAX) {
      size_t remain = r->pending_len - r->pending_pos;
      memmove(r->pending, r->pending + r->pending_pos, remain);
      r->pending_pos = 0; r->pending_len = remain;
   }
   if (len > FMDX_PENDING_MAX - r->pending_len) {
      r->dropped_packets++;
      uint64_t now = mono_us();
      if (!r->backpressure_warned || now - r->backpressure_warned >= UINT64_C(5000000)) {
         report(r, "FM-DX audio decoder backpressure: MP3 packet dropped");
         r->backpressure_warned = now;
      }
      return;
   }
   memcpy(r->pending + r->pending_len, data, len);
   r->pending_len += len;
   decoder_flush(r);
}
/* Keep the same transport packet size as every other rrbridge driver.
 * This helper is also exercised by rrbridge/tests/fmdx_audio.c. */
static void fmdx_pcm_emit(fmdx_receiver *r, const int16_t *pcm, size_t samples) {
   if (!r->host.audio_pcm16) return;
   for (size_t offset = 0; offset < samples; ) {
      const size_t count = MIN(samples - offset, (size_t)RRP_BRIDGE_MEDIA_SAMPLES);
      r->host.audio_pcm16(r->host.user, pcm + offset, count, FMDX_RATE);
      offset += count;
   }
}
/* Decoders and WebSockets deliver bursts, while the RX mixer consumes
 * fixed 20 ms blocks. Buffer on this side of IPC, not in the mixer. */
static void pcm_enqueue(fmdx_receiver *r, const int16_t *pcm, size_t count) {
   for (size_t i = 0; i < count; i++) {
      if (r->pcm_used == FMDX_PCM_CAPACITY) {
         r->pcm_head = (r->pcm_head + 1) % FMDX_PCM_CAPACITY;
         r->pcm_used--;
         r->pcm_dropped++;
      }
      r->pcm_queue[(r->pcm_head + r->pcm_used) % FMDX_PCM_CAPACITY] = pcm[i];
      r->pcm_used++;
   }
}
static void pcm_playout(fmdx_receiver *r, uint64_t now) {
   if (!r->online) return;
   if (!r->pcm_report_at) r->pcm_report_at = now;
   if (!r->pcm_due && r->pcm_used >= FMDX_PCM_PREFILL) r->pcm_due = now;
   for (unsigned n = 0; r->pcm_due && now >= r->pcm_due && n < 3; n++) {
      if (r->pcm_used < FMDX_PCM_TICK) {
         r->pcm_underruns++;
         r->pcm_due = 0;
         break;
      }
      int16_t block[FMDX_PCM_TICK];
      for (size_t i = 0; i < G_N_ELEMENTS(block); i++) {
         block[i] = r->pcm_queue[r->pcm_head];
         r->pcm_head = (r->pcm_head + 1) % FMDX_PCM_CAPACITY;
      }
      r->pcm_used -= FMDX_PCM_TICK;
      fmdx_pcm_emit(r, block, G_N_ELEMENTS(block));
      r->pcm_emitted += FMDX_PCM_TICK;
      r->pcm_due += UINT64_C(20000);
   }
   /* Do not send an unbounded catch-up burst after a stalled event loop. */
   if (r->pcm_due && now >= r->pcm_due && now - r->pcm_due > UINT64_C(60000))
      r->pcm_due = now + UINT64_C(20000);
   if (now - r->pcm_report_at >= UINT64_C(10000000)) {
      Log(r->pcm_dropped || r->pcm_underruns ? LOG_WARN : LOG_INFO, "rrbridge.fmdx.audio",
          "PCM interval_ms=%llu emitted=%llu queued=%zu dropped=%llu underruns=%llu MP3_dropped_total=%llu",
          (unsigned long long)((now - r->pcm_report_at) / 1000),
          (unsigned long long)r->pcm_emitted, r->pcm_used, (unsigned long long)r->pcm_dropped,
          (unsigned long long)r->pcm_underruns, (unsigned long long)r->dropped_packets);
      r->pcm_report_at = now;
      r->pcm_emitted = r->pcm_dropped = r->pcm_underruns = 0;
   }
}
static void pcm_poll(fmdx_receiver *r) {
   if (r->decoder_out < 0) return;
   int16_t pcm[4096];
   for (unsigned i = 0; i < 8; ++i) {
      ssize_t got = read(r->decoder_out, pcm, sizeof(pcm));
      if (got <= 0) {
         if (!got || (errno != EAGAIN && errno != EINTR)) {
            mark_offline(r, "FM-DX MP3 decoder exited or audio pipe closed");
            r->reconnect_requested = true;
         }
         return;
      }
      /* Pipe reads may split a 16-bit PCM sample on any byte boundary. */
      uint8_t *raw = (uint8_t *)pcm;
      size_t bytes = (size_t)got, start = 0;
      if (r->pcm_tail_valid) {
         int16_t sample = (int16_t)((unsigned)r->pcm_tail | ((unsigned)raw[0] << 8));
         pcm_enqueue(r, &sample, 1);
         r->pcm_tail_valid = false;
         start = 1;
      }
      size_t even = (bytes - start) & ~(size_t)1;
      if (even && r->host.audio_pcm16) {
         /* The local rrbridge PCM channel has a hard per-message ceiling.
          * FFmpeg's nonblocking pipe may return 4096+ samples at once.
          * Sending the whole read previously made bridge.media_send() fail
          * (count > RRP_BRIDGE_MEDIA_SAMPLES), terminating the receiver
          * immediately after its first successful audio frame. */
         if (start) memmove(pcm, raw + start, even);
         pcm_enqueue(r, pcm, even / sizeof(int16_t));
      }
      if (start + even < bytes) {
         r->pcm_tail = raw[start + even];
         r->pcm_tail_valid = true;
      }
      r->pcm_bytes += (uint64_t)got;
      r->last_audio = mono_us();
      if (!r->online) {
         r->online = true;
         r->failed = false;
         /* A successfully decoded session must replenish the retry budget. */
         r->attempts = 0;
         r->terminal_reported = false;
         if (r->host.state) r->host.state(r->host.user, true, r->hz, "WFM");
         report(r, "FM-DX receiver online (16 kHz mono decoded MP3)");
      }
   }
}
static bool send_text(fmdx_receiver *r, const char *value) {
   return r->control && rr_transport_state(r->control) == RR_TRANSPORT_OPEN &&
      rr_transport_queued_bytes(r->control) < 16384u &&
      rr_transport_send_message(r->control, value, strlen(value)) == RR_TRANSPORT_OK;
}
static void audio_callback(rr_transport_t *t, enum rr_transport_event event,
                           rr_transport_channel_t *channel, const uint8_t *data, size_t size, void *opaque) {
   (void)t; (void)channel;
   fmdx_receiver *r = opaque;
   if (event == RR_TRANSPORT_EVENT_OPEN) {
      r->audio_open = true;
      if (rr_transport_send_message(r->audio, "{\"type\":\"fallback\",\"data\":\"mp3\"}", 32) != RR_TRANSPORT_OK)
         mark_offline(r, "FM-DX audio fallback request failed");
   } else if (event == RR_TRANSPORT_EVENT_BINARY_MESSAGE) {
      if (!size || size > FMDX_MAX_FRAME || r->decoder_in < 0) return;
      decoder_queue(r, data, size);
   } else if ((event == RR_TRANSPORT_EVENT_CLOSE || event == RR_TRANSPORT_EVENT_ERROR) && !r->stopping) {
      mark_offline(r, "FM-DX audio WebSocket disconnected");
   }
}
static void text_callback(rr_transport_t *t, enum rr_transport_event event,
                          rr_transport_channel_t *channel, const uint8_t *data, size_t size, void *opaque) {
   (void)t; (void)channel;
   fmdx_receiver *r = opaque;
   if (event == RR_TRANSPORT_EVENT_OPEN) {
      r->control_open = true;
   } else if (event == RR_TRANSPORT_EVENT_MESSAGE && size && size < 65536u) {
      r->last_control = mono_us();
      char *body = malloc(size + 1);
      if (!body) return;
      memcpy(body, data, size); body[size] = 0;
      dict *json = json2dict(body);
      if (json) {
         const char *freq = dict_get(json, "freq", "");
         if (*freq) {
            char *end = NULL;
            double mhz = strtod(freq, &end);
            if (end != freq && !*end && mhz >= 50.0 && mhz <= 120.0) {
               r->hz = (uint64_t)(mhz * 1000000.0 + 0.5);
               if (r->online && r->host.state) r->host.state(r->host.user, true, r->hz, "WFM");
               uint64_t delta = r->hz > r->wanted_hz ? r->hz - r->wanted_hz : r->wanted_hz - r->hz;
               if (r->request && delta <= UINT64_C(2000)) {
                  if (r->host.complete) r->host.complete(r->host.user, r->request, true);
                  r->request = 0;
               }
            }
         }
         dict_free(json);
      }
      free(body);
   } else if ((event == RR_TRANSPORT_EVENT_ERROR || event == RR_TRANSPORT_EVENT_CLOSE) && !r->stopping) {
      r->control_open = false;
      report(r, "FM-DX tuning WebSocket disconnected; audio may continue");
   }
}
static void close_ws(rr_transport_t **ws) {
   if (!*ws) return;
   rr_transport_close(*ws);
   rr_transport_poll(*ws, 0);
   if (rr_transport_state(*ws) == RR_TRANSPORT_CLOSED) rr_transport_wss_release(*ws);
   *ws = NULL;
}
static void *fmdx_create(const rrp_sdr_host_t *host) {
   fmdx_receiver *r = host ? calloc(1, sizeof(*r)) : NULL;
   if (!r) return NULL;
   r->host = *host;
   r->decoder_in = r->decoder_out = -1;
   r->hz = UINT64_C(100000000);
   return r;
}
static void fmdx_destroy(void *instance) {
   fmdx_receiver *r = instance;
   if (!r) return;
   r->stopping = true;
   close_ws(&r->audio); close_ws(&r->control);
   spectrum_close(r);
   decoder_stop(r);
   free(r);
}
static bool fmdx_capabilities(void *instance, rrp_sdr_capabilities_t *out) {
   if (!instance || !out) return false;
   *out = (rrp_sdr_capabilities_t){.rx = true, .rx_audio = true, .rx_waterfall = true,
      .rx_min_hz = FMDX_MIN_HZ, .rx_max_hz = FMDX_MAX_HZ, .rx_modes = "WFM"};
   return true;
}
static bool fmdx_start(void *instance) {
   fmdx_receiver *r = instance;
   if (!r) return false;
   /* A crashed optional decoder must report an error, not terminate rrbridge. */
   signal(SIGPIPE, SIG_IGN);
   const char *host = setting(r, "host"), *port = setting(r, "port");
   const char *secure = setting(r, "secure"), *frequency = setting(r, "frequency");
   if (!host || !*host || strlen(host) > 253u ||
       strspn(host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != strlen(host)) return false;
   char *end = NULL;
   unsigned long p = port && *port ? strtoul(port, &end, 10) : 0;
   if (port && *port && (end == port || *end || p < 1 || p > 65535)) return false;
   bool tls = secure && (!strcasecmp(secure, "true") || !strcmp(secure, "1"));
   if (!p) p = tls ? 443u : 80u;
   int n = snprintf(r->audio_url, sizeof(r->audio_url), "%s://%s:%lu/audio", tls ? "wss" : "ws", host, p);
   if (n < 1 || (size_t)n >= sizeof(r->audio_url)) return false;
   n = snprintf(r->text_url, sizeof(r->text_url), "%s://%s:%lu/text", tls ? "wss" : "ws", host, p);
   if (n < 1 || (size_t)n >= sizeof(r->text_url)) return false;
   n = snprintf(r->spectrum_url, sizeof(r->spectrum_url),
                "%s://%s:%lu/spectrum-graph-plugin", tls ? "https" : "http", host, p);
   if (n < 1 || (size_t)n >= sizeof(r->spectrum_url)) return false;
   const char *waterfall = setting(r, "waterfall");
   r->waterfall_enabled = waterfall &&
      (!strcmp(waterfall, "1") || !strcasecmp(waterfall, "true") ||
       !strcasecmp(waterfall, "yes"));
   if (frequency && *frequency) {
      uint64_t hz = strtoull(frequency, &end, 10);
      if (end == frequency || *end || hz < FMDX_MIN_HZ || hz > FMDX_MAX_HZ) return false;
      r->hz = hz;
   }
   if (!decoder_start(r)) return false;
   r->started = true;
   return true;
}
static bool fmdx_audio_stalled(const fmdx_receiver *r, uint64_t now) {
   if (!r->audio) return false;
   if (!r->online) return now > r->deadline;
   return r->last_audio && now > r->last_audio &&
      now - r->last_audio > UINT64_C(15000000);
}
static void fmdx_poll(void *instance) {
   fmdx_receiver *r = instance;
   if (!r || !r->started || r->stopping) return;
   uint64_t now = mono_us();
   if (!r->audio && r->attempts < FMDX_RETRY_MAX && now >= r->retry) {
      /* Every WebSocket session gets a fresh MP3 decoder. FFmpeg keeps
       * inter-frame state; reusing it after a dropped stream can cause
       * silence or broken frames indefinitely. */
      if (r->control) { close_ws(&r->control); r->control_open = false; }
      /* start() already prepared the initial decoder; only restart it
       * after a failed or disconnected session. */
      if (r->decoder_in < 0 || r->decoder_out < 0) decoder_stop(r);
      if (r->decoder_in < 0 && !decoder_start(r)) {
         mark_offline(r, "FM-DX MP3 decoder cannot restart");
         return;
      }
      r->reconnect_requested = false;
      r->online = false;
      r->failed = false;
      r->last_audio = 0;
      r->attempts++;
      r->audio_open = r->control_open = false;
      const char *proxy = setting(r, "proxy");
      rr_wss_client_options_proxy_t options = {.secure = {.user_agent = "RustyRig/rrbridge-fmdx"}, .proxy_url = proxy};
      r->control = proxy && *proxy
         ? rr_transport_wss_connect_proxy(r->text_url, &options, text_callback, r)
         : rr_transport_wss_connect(r->text_url, (const rr_wss_client_options_t *)&options, text_callback, r);
      r->audio = proxy && *proxy
         ? rr_transport_wss_connect_proxy(r->audio_url, &options, audio_callback, r)
         : rr_transport_wss_connect(r->audio_url, (const rr_wss_client_options_t *)&options, audio_callback, r);
      r->deadline = now + UINT64_C(20000000);
      if (!r->audio || !r->control) mark_offline(r, "FM-DX WebSocket initialization failed");
   }
   if (r->control) {
      rr_transport_poll(r->control, 0);
      if (rr_transport_state(r->control) == RR_TRANSPORT_CLOSED) {
         rr_transport_wss_release(r->control); r->control = NULL; r->control_open = false;
      }
   }
   if (r->audio) {
      rr_transport_poll(r->audio, 0);
      if (rr_transport_state(r->audio) == RR_TRANSPORT_CLOSED) {
         rr_transport_wss_release(r->audio); r->audio = NULL; r->audio_open = false;
         decoder_stop(r);
         r->retry = now + UINT64_C(3000000) * r->attempts;
      }
   }
   pcm_poll(r);
   pcm_playout(r, mono_us());
   decoder_flush(r);
   spectrum_poll(r, now);
   /* A timeout must close the stale session, not merely update status:
    * otherwise r->audio stays non-NULL and no reconnect can ever occur. */
   if (!r->online && fmdx_audio_stalled(r, now)) {
      mark_offline(r, "FM-DX audio stream timeout; reconnecting");
      r->reconnect_requested = true;
   }
   if (r->online && fmdx_audio_stalled(r, now)) {
      mark_offline(r, "FM-DX PCM stream stalled; reconnecting");
      r->reconnect_requested = true;
   }
   if (r->reconnect_requested) {
      /* A decoder failure can occur without a WebSocket close event. */
      close_ws(&r->audio);
      close_ws(&r->control);
      decoder_stop(r);
      r->audio_open = r->control_open = false;
      r->retry = now + UINT64_C(3000000) * (r->attempts ? r->attempts : 1u);
      r->reconnect_requested = false;
   }
   if (r->attempts >= FMDX_RETRY_MAX && !r->online && !r->audio && !r->terminal_reported) {
      r->terminal_reported = true;
      mark_offline(r, "FM-DX connection retries exhausted; reconnect manually");
      if (r->host.metadata)
         r->host.metadata(r->host.user, "connection.terminal",
                          "FM-DX connection failed after 4 attempts");
   }
   if (r->request && now > r->deadline) {
      if (r->host.complete) r->host.complete(r->host.user, r->request, false);
      r->request = 0;
   }
}
static bool fmdx_tune(void *instance, uint64_t hz, const char *mode, char *command, size_t size) {
   if (!instance || !command || !size || hz < FMDX_MIN_HZ || hz > FMDX_MAX_HZ ||
       !mode || (strcasecmp(mode, "WFM") && strcasecmp(mode, "FM"))) return false;
   int n = snprintf(command, size, "FM-DX tune %" PRIu64 " WFM", hz);
   return n > 0 && (size_t)n < size;
}
static bool fmdx_set_receiver(void *instance, uint64_t request, uint64_t hz, const char *mode) {
   fmdx_receiver *r = instance;
   if (!r || !request || r->request || !r->control_open || !mode ||
       (strcasecmp(mode, "WFM") && strcasecmp(mode, "FM")) ||
       hz < FMDX_MIN_HZ || hz > FMDX_MAX_HZ) return false;
   char command[64];
   snprintf(command, sizeof(command), "T%" PRIu64, hz / UINT64_C(1000));
   if (!send_text(r, command)) return false;
   r->request = request;
   r->wanted_hz = hz;
   r->deadline = mono_us() + UINT64_C(7000000);
   return true;
}
static bool fmdx_set_waterfall(void *instance, bool enabled, unsigned zoom, uint64_t center_hz) {
   fmdx_receiver *r = instance;
   (void)zoom; (void)center_hz; /* Scan spans come from the upstream plugin. */
   if (!r) return false;
   r->waterfall_enabled = enabled;
   if (enabled) r->wf_due = 0;
   else spectrum_close(r);
   return true;
}
static const rrp_sdr_driver_t fmdx_driver = {
   .abi_version = RRP_SDR_ABI_VERSION, .name = "fmdx", .create = fmdx_create,
   .destroy = fmdx_destroy, .capabilities = fmdx_capabilities,
   .start = fmdx_start, .poll = fmdx_poll, .set_receiver = fmdx_set_receiver,
   .tune = fmdx_tune, .set_waterfall = fmdx_set_waterfall
};
rr_module_event_t modexports[] = {{0}};
bool rr_module_init(void) { return rrp_sdr_register(&fmdx_driver); }
void rr_module_shutdown(void) { rrp_sdr_unregister(&fmdx_driver); }
