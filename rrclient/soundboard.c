// SPDX-License-Identifier: GPL-2.0-only
/* Soundboards: two independently patchable PCM outputs per board.
 * Prepare each attached pad's decoded PCM on a bounded background pool.
 * A prepared pad replays from an immutable mapped clip on the core clock;
 * gst-launch is used on assignment, not on ordinary pad presses.
 * The GTK thread sends small immutable event requests. */
#include <rrclient/soundboard.h>
#include <rrclient/soundboard.mix.h>
#include <rrclient/audio.h>
#include <rrclient/database.h>
#include <rrclient/rrclient.h>
#include <librustyaxe/event-bus.h>
#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <errno.h>
#include <unistd.h>
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

typedef struct {
   char *path;
   guint64 revision;
   gboolean preparing, prepare_failed;
   GBytes *pcm;  /* Immutable, file-backed mmap; no decoder work on play. */
   unsigned channels;
   guint64 frames;
   gsize cached_bytes;
} rr_board_pad_t;
typedef struct {
   rr_soundboard_info_t info;
   char id[32], right_id[40];
   GSubprocess *player; /* Compatibility fallback while a clip is preparing. */
   GSource *cached_source; /* One 20-ms clock shared by all pad voices. */
   rr_soundboard_voices_t voices;
   GQueue stream_pending; /* Bounded legacy fallback PCM; mixed on same clock. */
   int16_t legacy_last_l, legacy_last_r, legacy_tail_l, legacy_tail_r;
   unsigned legacy_tail_frames;
   unsigned playing_pad; /* Current legacy fallback; not exclusive for cached clips. */
   rr_board_pad_t pads[RR_SOUNDBOARD_PADS];
   guint64 generation;
   bool trigger_high;
   guint fade_position;
   int16_t last_left, last_right;
   bool last_valid;
} rr_board_t;
static rr_board_t boards[RR_SOUNDBOARD_MAX];
/* A stalled core must not grow an unbounded queue of decoded sound samples. */
static volatile gint board_pending[RR_SOUNDBOARD_MAX];
static volatile gint board_play_epoch[RR_SOUNDBOARD_MAX];
#define RR_BOARD_MAX_PENDING 8
#define RR_BOARD_CACHE_FILE_LIMIT (256u * 1024u * 1024u)
#define RR_BOARD_CACHE_BUDGET (512u * 1024u * 1024u)
/* Decoding two files at a time avoids spawning dozens of GStreamer
 * pipelines when a large soundboard is restored after startup. */
static GThreadPool *board_prepare_pool;
static volatile gint board_prepare_shutdown;
static gsize board_cache_used; /* Core thread only. */
/* Ten milliseconds at the board's fixed 16-kHz PCM rate. */
#define RR_BOARD_FADE_FRAMES 160u
static rr_event_token_t board_request_token;
typedef struct {
   unsigned slot;
   guint64 generation;
   gint epoch; /* Atomic stop token; worker never reads mutable board state. */
   GSubprocess *player;
   guint64 decoded_frames;
   bool header_valid;
   bool read_error;
} rr_board_reader_t;
typedef struct {
   unsigned slot;
   guint64 generation;
   guint frames;
   unsigned channels;
   bool final;
   int16_t pcm[640];
} rr_board_pcm_t;
static void board_mixer_start(rr_board_t *board);
/* Streaming fallback readers deliver decoded chunks into the same core-owned
 * 20ms mixer as the prepared voices, rather than pushing competing writes
 * into the output's FIFO. The pending count is held until consumption. */
static gboolean board_pcm_core(gpointer data) {
   rr_board_pcm_t *chunk = data;
   rr_board_t *board = &boards[chunk->slot];
   if (board->info.board && board->generation == chunk->generation && chunk->frames) {
      g_queue_push_tail(&board->stream_pending, chunk);
      board_mixer_start(board);
   } else {
      g_atomic_int_add(&board_pending[chunk->slot], -1);
      g_free(chunk);
   }
   return G_SOURCE_REMOVE;
}
/* The original clip has already ended, but an interrupted clip may end
 * at any nonzero sample. Ramp from the last emitted stereo pair instead
 * of snapping either PCM source to zero. */
static void board_release(rr_board_t *board) {
   if (!board->last_valid) return;
   int16_t left[RR_BOARD_FADE_FRAMES], right[RR_BOARD_FADE_FRAMES];
   for (unsigned i = 0; i < RR_BOARD_FADE_FRAMES; i++) {
      const float gain = (float)(RR_BOARD_FADE_FRAMES - 1 - i) / RR_BOARD_FADE_FRAMES;
      left[i] = (int16_t)lrintf(board->last_left * gain);
      right[i] = (int16_t)lrintf(board->last_right * gain);
   }
   audio_soundboard_feed(board->id, left, RR_BOARD_FADE_FRAMES);
   audio_soundboard_feed(board->right_id, right, RR_BOARD_FADE_FRAMES);
   board->last_valid = false;
   board->fade_position = 0;
}
static gboolean board_done_core(gpointer data) {
   rr_board_reader_t *reader = data;
   rr_board_t *board = &boards[reader->slot];
   if (board->generation == reader->generation) {
      if (!g_subprocess_get_successful(reader->player)) {
         /* Do not inject a separate release buffer over simultaneously
          * playing voices. The combined mixer handles all fade boundaries. */
         /* A successfully decoded clip can still terminate with a
          * GStreamer/fdsink error. Report the real exit disposition and
          * amount of audio delivered; don't misdiagnose missing plugins. */
         if (g_subprocess_get_if_exited(reader->player)) {
            int code = g_subprocess_get_exit_status(reader->player);
            Log(LOG_WARN, "soundboard",
                "Soundboard %u decoder exit=%d after %" G_GUINT64_FORMAT " decoded PCM frames%s%s",
                reader->slot + 1, code, reader->decoded_frames,
                reader->header_valid ? "" : " (invalid/missing WAV header)",
                reader->read_error ? " (PCM read error)" : "");
         } else if (g_subprocess_get_if_signaled(reader->player)) {
            Log(LOG_WARN, "soundboard", "Soundboard %u decoder signal=%d after %" G_GUINT64_FORMAT " decoded PCM frames",
                reader->slot + 1, g_subprocess_get_term_sig(reader->player), reader->decoded_frames);
         } else {
            Log(LOG_WARN, "soundboard", "Soundboard %u decoder ended abnormally after %" G_GUINT64_FORMAT " decoded PCM frames",
                reader->slot + 1, reader->decoded_frames);
         }
      }
      board->playing_pad = 0;
      g_clear_object(&board->player);
      board->info.playing = rr_soundboard_voices_active(&board->voices) ||
                            !g_queue_is_empty(&board->stream_pending);
      event_emit("client.audio.route.changed", NULL, NULL);
   }
   g_object_unref(reader->player);
   g_free(reader);
   return G_SOURCE_REMOVE;
}
/* wavenc supplies the negotiated channel count without guessing whether
 * audioconvert duplicated a mono input. Pipe lengths may be placeholders. */
static bool board_read_exact(GInputStream *stream, void *out, gsize n) {
   gsize bytes = 0;
   return g_input_stream_read_all(stream, out, n, &bytes, NULL, NULL) && bytes == n;
}
static unsigned board_wav_channels(GInputStream *stream) {
   uint8_t head[12];
   if (!board_read_exact(stream, head, sizeof(head)) || memcmp(head, "RIFF", 4) || memcmp(head + 8, "WAVE", 4)) {
      return 0;
   }
   unsigned channels = 0;
   for (unsigned i = 0; i < 64; i++) {
      uint8_t chunk[8];
      if (!board_read_exact(stream, chunk, sizeof(chunk))) {
         return 0;
      }
      uint32_t size = (uint32_t)chunk[4] | ((uint32_t)chunk[5] << 8) | ((uint32_t)chunk[6] << 16) | ((uint32_t)chunk[7] << 24);
      if (!memcmp(chunk, "data", 4)) {
         return channels;
      }
      if (size > 65536) {
         return 0;
      }
      uint8_t *body = g_malloc(size + (size & 1u) + 1);
      bool ok = board_read_exact(stream, body, size + (size & 1u));
      if (ok && !memcmp(chunk, "fmt ", 4)) {
         if (size < 16 || body[0] != 1 || body[1] || body[3] || (body[2] != 1 && body[2] != 2) || body[4] != 0x80 || body[5] != 0x3e || body[6] || body[7] ||
             body[14] != 16 || body[15]) {
            ok = false;
         } else {
            channels = body[2];
         }
      }
      g_free(body);
      if (!ok) {
         return 0;
      }
   }
   return 0;
}
/* Pad clips are decoded once on assignment/restore. Use an unlinked
 * temporary mapped PCM file: 64 pads do not require keeping every decoded
 * byte resident, and the playback path has no child-process startup. */
typedef struct {
   unsigned slot, pad;
   guint64 revision;
   char *path;
   GBytes *pcm;
   unsigned channels;
   guint64 frames;
   char failure_reason[256];
} rr_board_prepare_t;
static void board_pad_drop_pcm(rr_board_pad_t *pad) {
   if (pad->pcm) {
      g_bytes_unref(pad->pcm);
      pad->pcm = NULL;
      board_cache_used -= MIN(board_cache_used, pad->cached_bytes);
   }
   pad->cached_bytes = 0;
   pad->channels = 0;
   pad->frames = 0;
}
static void board_pad_clear(rr_board_pad_t *pad) {
   ++pad->revision;
   pad->preparing = FALSE;
   pad->prepare_failed = FALSE;
   board_pad_drop_pcm(pad);
   g_clear_pointer(&pad->path, g_free);
}
static gboolean board_prepare_done(gpointer data) {
   rr_board_prepare_t *job = data;
   rr_board_t *board = &boards[job->slot];
   rr_board_pad_t *pad = &board->pads[job->pad - 1];
   if (board->info.board && pad->revision == job->revision &&
       g_strcmp0(pad->path, job->path) == 0) {
      pad->preparing = FALSE;
      pad->prepare_failed = TRUE; /* Do not re-decode a failing clip on each click. */
      if (job->pcm) {
         const gsize bytes = g_bytes_get_size(job->pcm);
         if (bytes <= RR_BOARD_CACHE_BUDGET - MIN(board_cache_used, RR_BOARD_CACHE_BUDGET)) {
            board_pad_drop_pcm(pad);
            pad->pcm = g_bytes_ref(job->pcm);
            pad->cached_bytes = bytes;
            pad->channels = job->channels;
            pad->frames = job->frames;
            pad->prepare_failed = FALSE;
            board_cache_used += bytes;
            Log(LOG_INFO, "soundboard", "Soundboard %u pad %u prepared: %" G_GUINT64_FORMAT " frames, %u channel(s)",
                job->slot + 1, job->pad, job->frames, job->channels);
         } else {
            Log(LOG_WARN, "soundboard", "Pad %u on soundboard %u exceeds %u MiB clip-cache budget; retaining streaming fallback",
                job->pad, job->slot + 1, RR_BOARD_CACHE_BUDGET / (1024u * 1024u));
         }
      } else {
         Log(LOG_WARN, "soundboard", "Soundboard %u pad %u could not predecode %s: %s; using streaming fallback",
             job->slot + 1, job->pad, job->path,
             job->failure_reason[0] ? job->failure_reason : "decoder produced no usable PCM");
      }
   }
   g_clear_pointer(&job->pcm, g_bytes_unref);
   g_free(job->path);
   g_free(job);
   return G_SOURCE_REMOVE;
}
static gboolean board_write_all(int fd, const void *data, gsize bytes) {
   const guint8 *cursor = data;
   while (bytes) {
      ssize_t wrote = write(fd, cursor, bytes);
      if (wrote < 0 && errno == EINTR) continue;
      if (wrote <= 0) return FALSE;
      cursor += wrote;
      bytes -= (gsize)wrote;
   }
   return TRUE;
}
static void board_prepare_worker(gpointer data, gpointer unused) {
   (void)unused;
   rr_board_prepare_t *job = data;
   char *temporary = NULL;
   GError *error = NULL;
   int fd = -1;
   GSubprocess *decoder = NULL;
   guint64 total = 0;
   gboolean complete = FALSE;
   if (g_atomic_int_get(&board_prepare_shutdown)) goto done;
   fd = g_file_open_tmp("rr-soundboard-XXXXXX", &temporary, &error);
   if (fd < 0) goto done;
   char *location = g_strdup_printf("location=%s", job->path);
   const char *args[] = {
      "gst-launch-1.0", "-q", "filesrc", location,
      "!", "decodebin", "!", "audioconvert", "!", "audioresample",
      "!", "audio/x-raw,format=S16LE,channels=(int)[1,2],rate=16000",
      "!", "wavenc", "!", "fdsink", "fd=1", NULL
   };
   decoder = g_subprocess_newv(args, G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                G_SUBPROCESS_FLAGS_STDERR_SILENCE, &error);
   g_free(location);
   if (!decoder) goto done;
   GInputStream *stream = g_subprocess_get_stdout_pipe(decoder);
   job->channels = board_wav_channels(stream);
   if (job->channels) {
      guint8 buffer[16384];
      for (;;) {
         if (g_atomic_int_get(&board_prepare_shutdown)) break;
         gssize got = g_input_stream_read(stream, buffer, sizeof(buffer), NULL, &error);
         if (got == 0) {
            complete = TRUE;
            break;
         }
         if (got < 0 || total + (guint64)got > RR_BOARD_CACHE_FILE_LIMIT ||
             !board_write_all(fd, buffer, (gsize)got))
            break;
         total += (guint64)got;
      }
   }
   /* Incomplete reads MUST terminate the process before wait(): if the
    * stdout pipe is no longer drained, gst-launch could otherwise block
    * forever trying to write its remaining samples. */
   if (!complete || error || g_atomic_int_get(&board_prepare_shutdown) ||
       !job->channels || total < job->channels * sizeof(int16_t) ||
       total % (job->channels * sizeof(int16_t))) {
      g_subprocess_force_exit(decoder);
   }
   g_subprocess_wait(decoder, NULL, NULL);
   if (!error && complete && !g_atomic_int_get(&board_prepare_shutdown) &&
       job->channels && total >= job->channels * sizeof(int16_t) &&
       total <= RR_BOARD_CACHE_FILE_LIMIT &&
       total % (job->channels * sizeof(int16_t)) == 0 &&
       g_subprocess_get_successful(decoder)) {
      GMappedFile *mapped = g_mapped_file_new(temporary, FALSE, &error);
      if (mapped) {
         job->pcm = g_mapped_file_get_bytes(mapped);
         job->frames = total / (job->channels * sizeof(int16_t));
         g_mapped_file_unref(mapped);
      }
   }
done:
   if (!job->pcm && !g_atomic_int_get(&board_prepare_shutdown)) {
      if (error)
         g_snprintf(job->failure_reason,sizeof(job->failure_reason),"%s",error->message);
      else if (!decoder)
         g_snprintf(job->failure_reason,sizeof(job->failure_reason),"GStreamer decoder did not start (check gst-launch-1.0 and plugins)");
      else if (!job->channels)
         g_snprintf(job->failure_reason,sizeof(job->failure_reason),"GStreamer returned no valid 16 kHz PCM WAV header (check decoder plugins)");
      else if (total >= RR_BOARD_CACHE_FILE_LIMIT)
         g_snprintf(job->failure_reason,sizeof(job->failure_reason),"decoded clip exceeds %u MiB file limit",
             (unsigned)(RR_BOARD_CACHE_FILE_LIMIT/(1024u*1024u)));
      else if (!g_subprocess_get_successful(decoder))
         g_snprintf(job->failure_reason,sizeof(job->failure_reason),"GStreamer exited unsuccessfully (status=%d)",g_subprocess_get_exit_status(decoder));
      else
         g_snprintf(job->failure_reason,sizeof(job->failure_reason),"incomplete decoded PCM (bytes=%" G_GUINT64_FORMAT ", channels=%u)",total,job->channels);
   }
   if (fd >= 0) close(fd);
   if (temporary) {
      g_unlink(temporary);
      g_free(temporary);
   }
   if (decoder) g_object_unref(decoder);
   if (error) g_error_free(error);
   if (g_atomic_int_get(&board_prepare_shutdown)) {
      g_clear_pointer(&job->pcm, g_bytes_unref);
      g_free(job->path);
      g_free(job);
   } else {
      g_main_context_invoke_full(rrclient_core_context(), G_PRIORITY_DEFAULT,
                                 board_prepare_done, job, NULL);
   }
}
static void board_pad_prepare(rr_board_t *board, unsigned pad) {
   if (!board || !board->info.board || !pad || pad > RR_SOUNDBOARD_PADS) return;
   rr_board_pad_t *entry = &board->pads[pad - 1];
   if (!entry->path || !*entry->path || entry->preparing || entry->prepare_failed || entry->pcm ||
       !g_path_is_absolute(entry->path) || !g_file_test(entry->path, G_FILE_TEST_IS_REGULAR))
      return;
   if (!board_prepare_pool) {
      GError *error = NULL;
      board_prepare_pool = g_thread_pool_new(board_prepare_worker, NULL, 2, FALSE, &error);
      if (!board_prepare_pool) {
         Log(LOG_WARN, "soundboard", "Unable to start clip preparation pool: %s",
             error ? error->message : "unknown error");
         g_clear_error(&error);
         return;
      }
   }
   rr_board_prepare_t *job = g_new0(rr_board_prepare_t, 1);
   job->slot = (unsigned)(board - boards);
   job->pad = pad;
   job->revision = entry->revision;
   job->path = g_strdup(entry->path);
   GError *error = NULL;
   if (!g_thread_pool_push(board_prepare_pool, job, &error)) {
      Log(LOG_WARN, "soundboard", "Unable to queue pad %u preparation: %s",
          pad, error ? error->message : "unknown error");
      g_clear_error(&error);
      g_free(job->path);
      g_free(job);
   } else {
      entry->preparing = TRUE;
   }
}
static void board_pad_assign(rr_board_t *board, unsigned pad, const char *path) {
   if (!pad || pad > RR_SOUNDBOARD_PADS) return;
   rr_board_pad_t *entry = &board->pads[pad - 1];
   if (!g_strcmp0(entry->path, path) && (entry->pcm || entry->preparing))
      return;
   board_pad_clear(entry);
   if (path && *path && g_path_is_absolute(path)) {
      entry->path = g_strdup(path);
      board_pad_prepare(board, pad);
   }
}
static void board_queue_pcm(rr_board_reader_t *reader, rr_board_pcm_t *chunk) {
   if (!chunk) return;
   if (!chunk->frames) {
      g_free(chunk);
      return;
   }
   /* Bound the queue by applying backpressure rather than discarding
    * samples (especially the final faded buffer) under transient load. */
   while (g_atomic_int_get(&board_pending[reader->slot]) >= RR_BOARD_MAX_PENDING) {
      if (g_atomic_int_get(&board_play_epoch[reader->slot]) != reader->epoch ||
          g_atomic_int_get(&board_prepare_shutdown)) {
         g_free(chunk);
         return;
      }
      g_usleep(1000);
   }
   if (g_atomic_int_get(&board_play_epoch[reader->slot]) != reader->epoch ||
       g_atomic_int_get(&board_prepare_shutdown)) {
      g_free(chunk);
      return;
   }
   g_atomic_int_inc(&board_pending[reader->slot]);
   g_main_context_invoke_full(rrclient_core_context(), G_PRIORITY_DEFAULT, board_pcm_core, chunk, NULL);
}
static gpointer board_read_pcm(gpointer data) {
   rr_board_reader_t *reader = data;
   GInputStream *stream = g_subprocess_get_stdout_pipe(reader->player);
   unsigned channels = board_wav_channels(stream);
   reader->header_valid = channels != 0;
   if (!channels) {
      g_subprocess_force_exit(reader->player);
   }
   /* Hold one decoded buffer so EOF can fade its actual final samples.
    * No file-length probing, seek, or synthetic post-EOF clipping needed. */
   rr_board_pcm_t *previous = NULL;
   while (channels) {
      rr_board_pcm_t *chunk = g_new0(rr_board_pcm_t, 1);
      chunk->slot = reader->slot;
      chunk->generation = reader->generation;
      gsize bytes = 0;
      GError *error = NULL;
      chunk->channels = channels;
      gsize wanted = 320 * channels * sizeof(int16_t);
      gboolean ok = g_input_stream_read_all(stream, chunk->pcm, wanted, &bytes, NULL, &error);
      chunk->frames = (guint)(bytes / (channels * sizeof(int16_t)));
      reader->decoded_frames += chunk->frames;
      if (error) reader->read_error = true;
      for (unsigned i = 0; i < chunk->frames * channels; i++) {
         chunk->pcm[i] = GINT16_FROM_LE(chunk->pcm[i]);
      }
      if (chunk->frames) {
         board_queue_pcm(reader, previous);
         previous = chunk;
      } else {
         g_free(chunk);
      }
      /* Always consume at PCM clock speed, even when dropping an
       * overfull queue. Otherwise a stalled core could skip a whole file. */
      if (bytes >= sizeof(int16_t)) {
         g_usleep((gulong)(bytes / (channels * sizeof(int16_t))) * G_USEC_PER_SEC / 16000);
      }
      if (error) {
         g_error_free(error);
      }
      if (!ok || bytes != wanted) {
         break;
      }
   }
   if (previous) {
      previous->final = true;
      board_queue_pcm(reader, previous);
   }
   /* Reap the child before reporting completion/exit status on core. */
   g_subprocess_wait(reader->player, NULL, NULL);
   g_main_context_invoke_full(rrclient_core_context(), G_PRIORITY_DEFAULT, board_done_core, reader, NULL);
   return NULL;
}
static void board_stop(rr_board_t *board);
/* A single core-owned 20 ms mixer handles warmed voices AND compatibility
 * streaming PCM. Never push them independently into the output FIFO. */
static gboolean board_cached_tick(gpointer data) {
   rr_board_t *board = data;
   const gboolean voices = rr_soundboard_voices_active(&board->voices);
   rr_board_pcm_t *stream = g_queue_pop_head(&board->stream_pending);
   if (!voices && !stream) {
      if (board->player) return G_SOURCE_CONTINUE;
      goto finished;
   }
   gboolean right_connected = audio_soundboard_has_consumer(board->right_id);
   for (unsigned bus = 0; bus < 3; bus++)
      right_connected |= board->info.mixer_mask[1][bus] != 0;
   gint16 left[320] = {0}, right[320] = {0};
   if (voices)
      rr_soundboard_voices_mix(&board->voices, left, right, G_N_ELEMENTS(left), right_connected);
   if (stream) {
      for (unsigned i = 0; i < stream->frames; i++) {
         const gint32 l = stream->pcm[i * stream->channels];
         const gint32 r = stream->channels == 2 ? stream->pcm[i * 2 + 1] : 0;
         const gint32 mono = stream->channels == 2 && !right_connected ? (l + r) / 2 : l;
         const unsigned elapsed = board->fade_position++;
         const unsigned remaining = stream->frames - i;
         const float attack = elapsed < RR_BOARD_FADE_FRAMES ?
            (float)elapsed / RR_BOARD_FADE_FRAMES : 1.f;
         const float release = stream->final && remaining <= RR_BOARD_FADE_FRAMES ?
            (float)(remaining - 1) / RR_BOARD_FADE_FRAMES : 1.f;
         const float gain = fminf(attack, release);
         left[i] = rr_soundboard_limit_sample((gint64)left[i] + lrintf(mono * gain));
         right[i] = rr_soundboard_limit_sample((gint64)right[i] + lrintf(r * gain));
      }
      if (stream->final) board->fade_position = 0;
      g_atomic_int_add(&board_pending[stream->slot], -1);
      g_free(stream);
   }
   audio_soundboard_feed(board->id, left, G_N_ELEMENTS(left));
   audio_soundboard_feed(board->right_id, right, G_N_ELEMENTS(right));
   board->last_left = left[G_N_ELEMENTS(left) - 1];
   board->last_right = right[G_N_ELEMENTS(right) - 1];
   board->last_valid = rr_soundboard_voices_active(&board->voices) ||
                       !g_queue_is_empty(&board->stream_pending) || board->player != NULL;
   if (board->last_valid) return G_SOURCE_CONTINUE;
finished:
   if (board->cached_source) {
      g_source_destroy(board->cached_source);
      g_source_unref(board->cached_source);
      board->cached_source = NULL;
   }
   board->last_valid = FALSE;
   board->info.playing = FALSE;
   event_emit("client.audio.route.changed", NULL, NULL);
   return G_SOURCE_REMOVE;
}
static void board_mixer_start(rr_board_t *board) {
   if (board->cached_source || !board->info.board) return;
   board->cached_source = g_timeout_source_new(20);
   g_source_set_priority(board->cached_source, G_PRIORITY_HIGH);
   g_source_set_callback(board->cached_source, board_cached_tick, board, NULL);
   g_source_attach(board->cached_source, rrclient_core_context());
   /* Pre-roll two buffers; a subsequent trigger never advances an already
    * running mixer clock. */
   board_cached_tick(board);
   if (board->cached_source) board_cached_tick(board);
}
static void board_start_cached(rr_board_t *board, unsigned pad, const rr_board_pad_t *clip) {
   if (!rr_soundboard_voices_start(&board->voices, pad, clip->pcm, clip->channels, clip->frames))
      return;
   board->info.playing = TRUE;
   board_mixer_start(board);
}
/* Retire only the single uncached fallback decoder. Prepared voices
 * continue uninterrupted, and old asynchronous chunks are invalidated. */
static void board_stream_stop(rr_board_t *board) {
   const unsigned slot = (unsigned)(board - boards);
   board->generation++;
   g_atomic_int_inc(&board_play_epoch[slot]);
   if (board->player) {
      g_subprocess_force_exit(board->player);
      g_clear_object(&board->player);
   }
   rr_board_pcm_t *chunk;
   while ((chunk = g_queue_pop_head(&board->stream_pending))) {
      g_atomic_int_add(&board_pending[chunk->slot], -1);
      g_free(chunk);
   }
   board->fade_position = 0;
   board->playing_pad = 0;
}
static void board_stop(rr_board_t *board) {
   board_release(board);
   board_stream_stop(board);
   if (board->cached_source) {
      g_source_destroy(board->cached_source);
      g_source_unref(board->cached_source);
      board->cached_source = NULL;
   }
   rr_soundboard_voices_clear(&board->voices);
   board->info.playing = FALSE;
}
static void board_key(char *key, size_t capacity, unsigned board, const char *field) {
   snprintf(key, capacity, "audio.soundboard.%u.%s", board, field);
}
static void board_persist(rr_board_t *board, const char *field, const char *value) {
   char key[96];
   board_key(key, sizeof(key), board->info.board, field);
   rrclient_database_setting_set(key, value);
}
static gboolean board_supported_audio(const char *path) {
   const char *dot = path ? strrchr(path, '.') : NULL;
   return dot && (!g_ascii_strcasecmp(dot, ".ogg") || !g_ascii_strcasecmp(dot, ".wav") || !g_ascii_strcasecmp(dot, ".mp3"));
}
static void board_play_live(rr_board_t *board, unsigned pad, const char *path) {
   if (!pad || pad > (unsigned)board->info.columns * board->info.rows) {
      return;
   }
   if (!path || !g_path_is_absolute(path) || !g_file_test(path, G_FILE_TEST_IS_REGULAR) || !board_supported_audio(path))
      return;
   board_stream_stop(board);
   board->playing_pad = pad;
   char *location = g_strdup_printf("location=%s", path);
   const char *args[] = {"gst-launch-1.0",
                         "-q",
                         "filesrc",
                         location,
                         "!",
                         "decodebin",
                         "!",
                         "audioconvert",
                         "!",
                         "audioresample",
                         "!",
                         "audio/x-raw,format=S16LE,channels=(int)[1,2],rate=16000",
                         "!",
                         "wavenc",
                         "!",
                         "fdsink",
                         "fd=1",
                         NULL};
   GError *error = NULL;
   board->player = g_subprocess_newv(args, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, &error);
   if (!board->player) {
      Log(LOG_WARN, "soundboard", "Unable to decode %s: %s", path, error ? error->message : "unknown error");
      g_clear_error(&error);
   } else {
      board->info.playing = true;
      board_mixer_start(board);
      rr_board_reader_t *reader = g_new0(rr_board_reader_t, 1);
      reader->slot = (unsigned)(board - boards);
      reader->generation = board->generation;
      reader->epoch = g_atomic_int_get(&board_play_epoch[reader->slot]);
      reader->player = g_object_ref(board->player);
      GThread *thread = g_thread_new("rr-soundboard", board_read_pcm, reader);
      g_thread_unref(thread);
   }
   g_free(location);
}
static void board_play(rr_board_t *board, unsigned pad) {
   if (!board || !pad || pad > (unsigned)board->info.columns * board->info.rows)
      return;
   rr_board_pad_t *clip = &board->pads[pad - 1];
   if (!clip->path || !*clip->path)
      return;
   if (clip->pcm && clip->channels && clip->frames) {
      board_start_cached(board, pad, clip);
      return;
   }
   /* First playback before asynchronous preparation completes (or an
    * uncachable large file) still works via the old streaming decoder. */
   board_pad_prepare(board, pad);
   board_play_live(board, pad, clip->path);
}
/* Notify scripted frontends only after the authoritative board state changes. */
static void board_notify(unsigned slot, const char *action) {
   rr_soundboard_info_t info = {0};
   rr_soundboard_get(slot, &info);
   dict *details = dict_new();
   dict_add_uint(details, "slot", slot);
   dict_add(details, "action", (char *)action);
   dict_add_uint(details, "columns", info.columns);
   dict_add_uint(details, "rows", info.rows);
   event_emit_dict("soundboard.changed", NULL, details);
   dict_free(details);
}
static bool board_patch(rr_board_t *board, unsigned port, unsigned bus, unsigned mask) {
   if (port > 1 || bus > 2 || mask > 3) {
      return false;
   }
   const char *id = port ? board->right_id : board->id;
   if (!audio_soundboard_patch(id, bus, mask)) {
      return false;
   }
   board->info.mixer_mask[port][bus] = (uint8_t)mask;
   char field[40], value[2] = {(char)('0' + mask), 0};
   snprintf(field, sizeof(field), "patch.%u.%u", port, bus);
   board_persist(board, field, value);
   return true;
}
static void board_apply(const rr_soundboard_request_t *req) {
   if (!req) {
      return;
   }
   if (req->action == 'X' && req->board == 0) {
      for (unsigned i = 0; i < RR_SOUNDBOARD_MAX; i++) {
         if (boards[i].info.board) {
            board_stop(&boards[i]);
         }
      }
      event_emit("client.audio.route.changed", NULL, NULL);
      return;
   }
   if (!req->board || req->board > RR_SOUNDBOARD_MAX) {
      return;
   }
   rr_board_t *board = &boards[req->board - 1];
   if (req->action == 'A') {
      if (board->info.board) {
         return;
      }
      board->trigger_high = false;
      char voices_key[96];
      board_key(voices_key, sizeof(voices_key), req->board, "voice-limit");
      char *voices_saved = rrclient_database_setting_get(voices_key);
      const unsigned limit = voices_saved && atoi(voices_saved) >= 1 ?
         CLAMP((unsigned)atoi(voices_saved), 1u, RR_SOUNDBOARD_VOICES_MAX) :
         RR_SOUNDBOARD_VOICES_DEFAULT;
      g_free(voices_saved);
      rr_soundboard_voices_set_limit(&board->voices, limit);
      board->info = (rr_soundboard_info_t){.board = req->board,
                                           .voice_limit = (uint8_t)limit,
                                           .columns = req->columns ? CLAMP(req->columns, 1, 8) : 4,
                                           .rows = req->rows ? CLAMP(req->rows, 1, 8) : 4,
                                           .selected = 1,
                                           .route = 'M'};
      snprintf(board->id, sizeof(board->id), "soundboard.%u", req->board);
      snprintf(board->right_id, sizeof(board->right_id), "soundboard.%u.R", req->board);
      if (!audio_local_rx_start(board->id) || !audio_local_rx_start(board->right_id)) {
         audio_local_rx_stop(board->id);
         audio_local_rx_stop(board->right_id);
         memset(&board->info, 0, sizeof(board->info));
         return;
      }
      const rr_pcm_stream_format_t format = {16000, 1, RR_PCM_S16LE};
      audio_tx_source_register(board->id, &format);
      audio_tx_source_register(board->right_id, &format);
      audio_soundboard_patch(board->id, 0, 0);
      audio_soundboard_patch(board->right_id, 0, 0);
      board_persist(board, "enabled", "true");
      char size[12];
      snprintf(size, sizeof(size), "%u", board->info.columns);
      board_persist(board, "columns", size);
      snprintf(size, sizeof(size), "%u", board->info.rows);
      board_persist(board, "rows", size);
      /* Warm every assigned pad, including pads currently outside the
       * visible grid. Preparation is capped at two concurrent decoders. */
      for (unsigned pad = 1; pad <= RR_SOUNDBOARD_PADS; pad++) {
         char field[40], key[96];
         snprintf(field, sizeof(field), "pad.%u.file", pad);
         board_key(key, sizeof(key), req->board, field);
         char *path = rrclient_database_setting_get(key);
         board_pad_assign(board, pad, path);
         g_free(path);
      }
      event_emit("client.audio.route.changed", NULL, NULL);
      board_notify(req->board, "add");
      return;
   }
   if (!board->info.board) {
      return;
   }
   if (req->action == 'X') {
      board_stop(board);
      event_emit("client.audio.route.changed", NULL, NULL);
      return;
   }
   if (req->action == 'Q') {
      if (req->pad >= 1 && req->pad <= RR_SOUNDBOARD_PADS) {
         rr_soundboard_voices_stop_pad(&board->voices, req->pad);
         if (board->player && board->playing_pad == req->pad)
            board_stream_stop(board);
      }
      return;
   }
   if (req->action == 'D') {
      board_stop(board);
      for (unsigned pad = 0; pad < RR_SOUNDBOARD_PADS; pad++)
         board_pad_clear(&board->pads[pad]);
      audio_local_rx_stop(board->id);
      audio_soundboard_unregister(board->id);
      audio_local_rx_stop(board->right_id);
      audio_soundboard_unregister(board->right_id);
      for (unsigned port = 0; port < 2; port++) {
         for (unsigned bus = 0; bus < 3; bus++) {
            char field[40];
            snprintf(field, sizeof(field), "patch.%u.%u", port, bus);
            board_persist(board, field, "0");
         }
      }
      board_persist(board, "route", "M");
      board_persist(board, "enabled", "false");
      board_persist(board, "selector.source", "");
      board_persist(board, "trigger.source", "");
      board->trigger_high = false;
      memset(&board->info, 0, sizeof(board->info));
      event_emit("client.audio.route.changed", NULL, NULL);
      board_notify(req->board, "remove");
   } else if (req->action == 'V') {
      if (req->voice_limit < 1 || req->voice_limit > RR_SOUNDBOARD_VOICES_MAX)
         return;
      board->info.voice_limit = req->voice_limit;
      rr_soundboard_voices_set_limit(&board->voices, req->voice_limit);
      char value[12];
      g_snprintf(value, sizeof(value), "%u", req->voice_limit);
      board_persist(board, "voice-limit", value);
      board_notify(req->board, "voices");
   } else if (req->action == 'S') {
      board->info.columns = CLAMP(req->columns, 1, 8);
      board->info.rows = CLAMP(req->rows, 1, 8);
      if (board->info.selected > board->info.columns * board->info.rows) {
         board->info.selected = 1;
      }
      char value[12];
      snprintf(value, sizeof(value), "%u", board->info.columns);
      board_persist(board, "columns", value);
      snprintf(value, sizeof(value), "%u", board->info.rows);
      board_persist(board, "rows", value);
      event_emit("client.audio.route.changed", NULL, NULL);
      board_notify(req->board, "size");
   } else if (req->action == 'F') {
      if (req->pad < 1 || req->pad > RR_SOUNDBOARD_PADS) {
         return;
      }
      if (req->path[0] && (!memchr(req->path, 0, sizeof(req->path)) || !g_path_is_absolute(req->path) || !board_supported_audio(req->path))) {
         return;
      }
      char field[40];
      snprintf(field, sizeof(field), "pad.%u.file", req->pad);
      /* Assigned-pad voices retain their own clip references. Fade just
       * the affected pad; other pads on this board keep playing. */
      rr_soundboard_voices_stop_pad(&board->voices, req->pad);
      if (board->player && board->playing_pad == req->pad) {
         /* The uncached compatibility decoder is the only single-player
          * source. The regular prepared pad voices are unaffected. */
         board_stream_stop(board);
      }
      board_persist(board, field, req->path);
      /* Reassigning the same file explicitly is a reload operation too:
       * a user may have updated its contents without changing its path. */
      board_pad_clear(&board->pads[req->pad - 1]);
      board_pad_assign(board, req->pad, req->path);
   } else if (req->action == 'N') {
      if (isfinite(req->selector) && req->selector >= 1 && req->selector <= board->info.columns * board->info.rows) {
         board->info.selected = (uint8_t)req->selector;
      }
   } else if (req->action == 'B' || req->action == 'U') {
      if (req->action == 'B' && (!g_str_has_prefix(req->source, "control.") || !memchr(req->source, 0, sizeof(req->source)))) {
         return;
      }
      if (req->action == 'B') {
         g_strlcpy(board->info.numeric_source, req->source, sizeof(board->info.numeric_source));
      } else {
         board->info.numeric_source[0] = 0;
      }
      board_persist(board, "selector.source", board->info.numeric_source);
      if (board->info.numeric_source[0]) {
         double current = 0.;
         if (audio_numeric_source_value(board->info.numeric_source, &current)) {
            rr_soundboard_numeric_source_changed(board->info.numeric_source, current);
         }
      }
      event_emit("client.audio.route.changed", NULL, NULL);
   } else if (req->action == 'T') {
      /* Trigger inputs are edge-sensitive, so a sustained TRUE from a
       * control gate plays once rather than repeatedly retriggering. */
      if (req->trigger && !board->trigger_high) {
         board_play(board, board->info.selected);
      }
      board->trigger_high = req->trigger;
   } else if (req->action == 'P') {
      unsigned pad = req->pad ? req->pad : board->info.selected;
      if (pad >= 1 && pad <= board->info.columns * board->info.rows) {
         board->info.selected = (uint8_t)pad;
         board_play(board, pad);
      }
   } else if ((req->action == 'C' || req->action == 'W') && req->port < 2 && req->destination < 2 && memchr(req->source, 0, sizeof(req->source))) {
      unsigned bus = !strcmp(req->source, "rx.mix") ? 0 : !strcmp(req->source, "hq.mix") ? 1 : !strcmp(req->source, "tx.mix") ? 2 : 3;
      if (bus < 3) {
         unsigned bit = 1u << req->destination;
         unsigned mask = board->info.mixer_mask[req->port][bus];
         if (board_patch(board, req->port, bus, req->action == 'C' ? mask | bit : mask & ~bit)) {
            event_emit("client.audio.route.changed", NULL, NULL);
         }
      }
   } else if (req->action == 'R' && req->route && strchr("LRSMT", req->route)) {
      board->info.route = req->route;
      unsigned mask = req->route == 'L' ? 1 : req->route == 'R' ? 2 : req->route == 'S' ? 3 : 0;
      board_patch(board, 0, 0, mask);
      board_patch(board, 0, 2, req->route == 'T' ? 3 : 0);
      char value[2] = {req->route, 0};
      board_persist(board, "route", value);
      event_emit("client.audio.route.changed", NULL, NULL);
   }
}
static void board_request_core(const rr_event_message_t *message, void *unused) {
   (void)unused;
   if (message && message->payload && message->length == sizeof(rr_soundboard_request_t)) {
      board_apply(message->payload);
   }
}
void rr_soundboard_request(const rr_soundboard_request_t *request) {
   if (!request) {
      return;
   }
   event_emit_message(&(rr_event_message_t){.name = RR_SOUNDBOARD_EVENT, .payload = request, .length = sizeof(*request)});
}
void rr_soundboard_numeric_source_changed(const char *source, double value) {
   if (!source || !isfinite(value)) {
      return;
   }
   for (unsigned i = 0; i < RR_SOUNDBOARD_MAX; i++) {
      rr_board_t *board = &boards[i];
      if (!board->info.board || strcmp(board->info.numeric_source, source)) {
         continue;
      }
      if (value >= 1. && value <= board->info.columns * board->info.rows && value == floor(value)) {
         board->info.selected = (uint8_t)value;
      }
   }
}
bool rr_soundboard_get(unsigned slot, rr_soundboard_info_t *info) {
   if (!slot || slot > RR_SOUNDBOARD_MAX || !info || !boards[slot - 1].info.board) {
      return false;
   }
   *info = boards[slot - 1].info;
   return true;
}
void rr_soundboard_init(void) {
   g_atomic_int_set(&board_prepare_shutdown, 0);
   if (!board_request_token) {
      board_request_token = event_on_message_domain_token(RR_SOUNDBOARD_EVENT, board_request_core, NULL, "core");
   }
   for (unsigned i = 1; i <= RR_SOUNDBOARD_MAX; i++) {
      char key[96], *v;
      board_key(key, sizeof(key), i, "enabled");
      v = rrclient_database_setting_get(key);
      gboolean enabled = v && !g_ascii_strcasecmp(v, "true");
      g_free(v);
      if (!enabled) {
         continue;
      }
      rr_soundboard_request_t req = {.action = 'A', .board = i, .columns = 4, .rows = 4};
      board_key(key, sizeof(key), i, "columns");
      v = rrclient_database_setting_get(key);
      if (v) {
         req.columns = (uint8_t)CLAMP(atoi(v), 1, 8);
      }
      g_free(v);
      board_key(key, sizeof(key), i, "rows");
      v = rrclient_database_setting_get(key);
      if (v) {
         req.rows = (uint8_t)CLAMP(atoi(v), 1, 8);
      }
      g_free(v);
      board_apply(&req);
      board_key(key, sizeof(key), i, "selector.source");
      v = rrclient_database_setting_get(key);
      if (v && g_str_has_prefix(v, "control.") && strlen(v) < 64) {
         rr_soundboard_request_t bind = {.action = 'B', .board = i};
         g_strlcpy(bind.source, v, sizeof(bind.source));
         board_apply(&bind);
      }
      g_free(v);
      board_key(key, sizeof(key), i, "route");
      v = rrclient_database_setting_get(key);
      char legacy = v && *v && strchr("LRSMT", v[0]) ? v[0] : 'M';
      g_free(v);
      bool have_patches = false;
      for (unsigned port = 0; port < 2; port++) {
         for (unsigned bus = 0; bus < 3; bus++) {
            char field[40];
            snprintf(field, sizeof(field), "patch.%u.%u", port, bus);
            board_key(key, sizeof(key), i, field);
            v = rrclient_database_setting_get(key);
            if (v && strlen(v) == 1 && v[0] >= '0' && v[0] <= '3') {
               have_patches = true;
               board_patch(&boards[i - 1], port, bus, (unsigned)(v[0] - '0'));
            }
            g_free(v);
         }
      }
      if (!have_patches) {
         board_apply(&(rr_soundboard_request_t){.action = 'R', .board = i, .route = legacy});
      }
   }
}
void rr_soundboard_shutdown(void) {
   /* Do not wait for long decoder files on application shutdown. Workers
    * check this flag, terminate their child, discard queued results, and
    * finish without touching the core graph. */
   g_atomic_int_set(&board_prepare_shutdown, 1);
   if (board_prepare_pool) {
      g_thread_pool_free(board_prepare_pool, FALSE, FALSE);
      board_prepare_pool = NULL;
   }
   if (board_request_token) {
      event_off_token(board_request_token);
      board_request_token = 0;
   }
   for (unsigned i = 0; i < RR_SOUNDBOARD_MAX; i++) {
      board_stop(&boards[i]);
      for (unsigned pad = 0; pad < RR_SOUNDBOARD_PADS; pad++)
         board_pad_clear(&boards[i].pads[pad]);
      boards[i].trigger_high = false;
      memset(&boards[i].info, 0, sizeof(boards[i].info));
   }
}
