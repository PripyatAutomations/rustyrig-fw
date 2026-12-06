// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
// Native FLAC and Ogg/Vorbis recording codec workers. GPL-2.0-only.
#include <rrclient/recordings.codec.h>
#include <FLAC/stream_encoder.h>
#include <FLAC/stream_decoder.h>
#include <FLAC/metadata.h>
#include <vorbis/vorbisenc.h>
#include <vorbis/vorbisfile.h>
#include <ogg/ogg.h>
#include <glib/gstdio.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <limits.h>
#ifdef _WIN32
#include <io.h>
#define rr_fdopen _fdopen
#define rr_close _close
#else
#include <unistd.h>
#define rr_fdopen fdopen
#define rr_close close
#endif
#ifndef O_BINARY
#define O_BINARY 0
#endif

#define RECORD_RATE 16000
#define RECORD_CHANNELS 2
#define READ_BLOCK 4096

static const struct {
   const char *name;
   size_t offset;
} tag_names[] = {{"TITLE", offsetof(rr_recording_tags, title)},
                 {"ARTIST", offsetof(rr_recording_tags, user)},
                 {"START_TIME", offsetof(rr_recording_tags, start_time)},
                 {"SITE", offsetof(rr_recording_tags, site)},
                 {"SERVER", offsetof(rr_recording_tags, server)},
                 {"RIG", offsetof(rr_recording_tags, rig)},
                 {"VFO", offsetof(rr_recording_tags, vfo)},
                 {"FREQUENCY_HZ", offsetof(rr_recording_tags, frequency)},
                 {"MODE", offsetof(rr_recording_tags, mode)},
                 {"GRID_SQUARE", offsetof(rr_recording_tags, grid)},
                 {"GPS_LATITUDE", offsetof(rr_recording_tags, latitude)},
                 {"GPS_LONGITUDE", offsetof(rr_recording_tags, longitude)},
                 {"LOCATION_SOURCE", offsetof(rr_recording_tags, location_source)},
                 {"SOURCES", offsetof(rr_recording_tags, sources)},
                 {"USER", offsetof(rr_recording_tags, user)}};

static const char *tag_value(const rr_recording_tags *tags, size_t offset) {
   return *(const char *const *)((const char *)tags + offset);
}

/* Match the former ffmpeg -n behavior: never replace an existing recording, including an independently created paired format. */
static FILE *exclusive_recording_file(const char *path) {
   int fd = g_open(path, O_CREAT | O_EXCL | O_RDWR | O_BINARY, 0600);

   if (fd < 0) {
      return NULL;
   }
   FILE *file = rr_fdopen(fd, "w+b");

   if (!file) {
      rr_close(fd);
      g_unlink(path);
   }

   return file;
}

struct rr_recording_encoder {
   FLAC__StreamEncoder *flac;
   FLAC__StreamMetadata *flac_comments;
   FILE *ogg_file;
   ogg_stream_state ogg;
   vorbis_info info;
   vorbis_dsp_state dsp;
   vorbis_block block;
   gboolean ogg_stream_ok, info_ok, dsp_ok, block_ok, flac_ok, failed;
   gboolean ogg_created, flac_created;
   unsigned rate, channels;
};

static gboolean ogg_pages(rr_recording_encoder *e, gboolean flush) {
   ogg_page page;
   int rc;
   while ((rc = flush ? ogg_stream_flush(&e->ogg, &page) : ogg_stream_pageout(&e->ogg, &page)) > 0) {
      if (fwrite(page.header, 1, (size_t)page.header_len, e->ogg_file) != (size_t)page.header_len ||
          fwrite(page.body, 1, (size_t)page.body_len, e->ogg_file) != (size_t)page.body_len) {
         return FALSE;
      }
   }
   return rc == 0;
}

static gboolean ogg_drain(rr_recording_encoder *e, gboolean flush) {
   while (vorbis_analysis_blockout(&e->dsp, &e->block) == 1) {
      if (vorbis_analysis(&e->block, NULL) || vorbis_bitrate_addblock(&e->block)) {
         return FALSE;
      }
      ogg_packet packet;
      while (vorbis_bitrate_flushpacket(&e->dsp, &packet)) {
         if (ogg_stream_packetin(&e->ogg, &packet) || !ogg_pages(e, FALSE)) {
            return FALSE;
         }
      }
   }
   return !flush || ogg_pages(e, TRUE);
}

static gboolean vorbis_open(rr_recording_encoder *e, const char *path, const rr_recording_tags *tags, const char *id) {
   e->ogg_file = exclusive_recording_file(path);

   if (!e->ogg_file) {
      return FALSE;
   }
   e->ogg_created = TRUE;
   vorbis_info_init(&e->info);
   e->info_ok = TRUE;

   if (vorbis_encode_init_vbr(&e->info, e->channels, e->rate, 0.4f)) {
      return FALSE;
   }

   if (vorbis_analysis_init(&e->dsp, &e->info)) {
      return FALSE;
   }
   e->dsp_ok = TRUE;

   if (vorbis_block_init(&e->dsp, &e->block)) {
      return FALSE;
   }
   e->block_ok = TRUE;

   if (ogg_stream_init(&e->ogg, (int)g_random_int())) {
      return FALSE;
   }
   e->ogg_stream_ok = TRUE;
   vorbis_comment vc;
   vorbis_comment_init(&vc);
   vorbis_comment_add_tag(&vc, "ENCODER", "RustyRig");
   vorbis_comment_add_tag(&vc, "RECORDING_ID", (char *)id);
   vorbis_comment_add_tag(&vc, "COMMENT", "Recorded by RustyRig client from monitor PCM");

   for (size_t i = 0; i < G_N_ELEMENTS(tag_names); ++i) {
      const char *value = tag_value(tags, tag_names[i].offset);

      if (value && *value) {
         vorbis_comment_add_tag(&vc, (char *)tag_names[i].name, (char *)value);
      }
   }

   ogg_packet header, comment, code;
   gboolean ok = !vorbis_analysis_headerout(&e->dsp, &vc, &header, &comment, &code) && !ogg_stream_packetin(&e->ogg, &header) &&
                 !ogg_stream_packetin(&e->ogg, &comment) && !ogg_stream_packetin(&e->ogg, &code) && ogg_pages(e, TRUE);
   vorbis_comment_clear(&vc);

   return ok;
}

static gboolean flac_open(rr_recording_encoder *e, const char *path, const rr_recording_tags *tags, const char *id) {
   e->flac = FLAC__stream_encoder_new();

   if (!e->flac) {
      return FALSE;
   }

   if (!FLAC__stream_encoder_set_channels(e->flac, e->channels) || !FLAC__stream_encoder_set_bits_per_sample(e->flac, 16) ||
       !FLAC__stream_encoder_set_sample_rate(e->flac, e->rate) || !FLAC__stream_encoder_set_compression_level(e->flac, 5)) {
      return FALSE;
   }
   e->flac_comments = FLAC__metadata_object_new(FLAC__METADATA_TYPE_VORBIS_COMMENT);

   if (!e->flac_comments) {
      return FALSE;
   }
   FLAC__StreamMetadata_VorbisComment_Entry entry;

   if (!FLAC__metadata_object_vorbiscomment_entry_from_name_value_pair(&entry, "RECORDING_ID", id) ||
       !FLAC__metadata_object_vorbiscomment_append_comment(e->flac_comments, entry, false)) {
      return FALSE;
   }

   for (size_t i = 0; i < G_N_ELEMENTS(tag_names); ++i) {
      const char *value = tag_value(tags, tag_names[i].offset);

      if (!value || !*value) {
         continue;
      }

      if (!FLAC__metadata_object_vorbiscomment_entry_from_name_value_pair(&entry, tag_names[i].name, value) ||
          !FLAC__metadata_object_vorbiscomment_append_comment(e->flac_comments, entry, false)) {
         return FALSE;
      }
   }

   FLAC__StreamMetadata *metadata[] = {e->flac_comments};

   if (!FLAC__stream_encoder_set_metadata(e->flac, metadata, 1)) {
      return FALSE;
   }
   FILE *file = exclusive_recording_file(path);

   if (!file) {
      return FALSE;
   }
   e->flac_created = TRUE;
   /* libFLAC takes ownership of the FILE* and closes it at finish. */
   e->flac_ok = FLAC__stream_encoder_init_FILE(e->flac, file, NULL, NULL) == FLAC__STREAM_ENCODER_INIT_STATUS_OK;

   return e->flac_ok;
}

rr_recording_encoder *rr_recording_encoder_open(const char *ogg_path, const char *flac_path, const rr_recording_tags *tags, const char *id) {
   return rr_recording_encoder_open_rate(ogg_path, flac_path, tags, id, RECORD_RATE);
}
rr_recording_encoder *rr_recording_encoder_open_rate(const char *ogg_path, const char *flac_path, const rr_recording_tags *tags, const char *id,
                                                     unsigned rate) {
   return rr_recording_encoder_open_format(ogg_path, flac_path, tags, id, rate, 2);
}
rr_recording_encoder *rr_recording_encoder_open_format(const char *ogg_path, const char *flac_path, const rr_recording_tags *tags, const char *id,
                                                       unsigned rate, unsigned channels) {
   if ((!ogg_path && !flac_path) || !tags || !id || (channels != 1 && channels != 2) || (rate != 16000 && rate != 44100 && rate != 48000)) {
      return NULL;
   }
   rr_recording_encoder *e = g_new0(rr_recording_encoder, 1);
   e->rate = rate;
   e->channels = channels;

   if ((ogg_path && !vorbis_open(e, ogg_path, tags, id)) || (flac_path && !flac_open(e, flac_path, tags, id))) {
      /* Never remove a pre-existing file if exclusive creation failed. */
      gboolean remove_ogg = e->ogg_created, remove_flac = e->flac_created;
      rr_recording_encoder_close(e);

      if (remove_ogg) {
         g_unlink(ogg_path);
      }

      if (remove_flac) {
         g_unlink(flac_path);
      }

      return NULL;
   }

   return e;
}

gboolean rr_recording_encoder_write(rr_recording_encoder *e, const int16_t *pcm, size_t frames) {
   if (!e || e->failed || !pcm) {
      return FALSE;
   }

   if (e->flac) {
      FLAC__int32 planar[READ_BLOCK * 2];
      size_t pos = 0;
      while (pos < frames) {
         size_t n = MIN(frames - pos, (size_t)READ_BLOCK);

         for (size_t i = 0; i < n; i++) {
            for (unsigned ch = 0; ch < e->channels; ch++) {
               planar[i * e->channels + ch] = pcm[(pos + i) * 2 + ch];
            }
         }

         if (!FLAC__stream_encoder_process_interleaved(e->flac, planar, (unsigned)n)) {
            return !(e->failed = TRUE);
         }
         pos += n;
      }
   }

   if (e->ogg_file) {
      size_t pos = 0;
      while (pos < frames) {
         int n = (int)MIN(frames - pos, (size_t)READ_BLOCK);
         float **buffer = vorbis_analysis_buffer(&e->dsp, n);

         if (!buffer) {
            return !(e->failed = TRUE);
         }

         for (int i = 0; i < n; i++) {
            buffer[0][i] = pcm[(pos + i) * 2] / 32768.0f;
            if (e->channels == 2) {
               buffer[1][i] = pcm[(pos + i) * 2 + 1] / 32768.0f;
            }
         }

         if (vorbis_analysis_wrote(&e->dsp, n) || !ogg_drain(e, FALSE)) {
            return !(e->failed = TRUE);
         }
         pos += n;
      }
   }

   return TRUE;
}

gboolean rr_recording_encoder_close(rr_recording_encoder *e) {
   if (!e) {
      return FALSE;
   }
   gboolean success = !e->failed;

   if (e->ogg_file && e->dsp_ok && e->ogg_stream_ok && !e->failed) {
      if (vorbis_analysis_wrote(&e->dsp, 0) || !ogg_drain(e, TRUE)) {
         success = FALSE;
      }
   }

   if (e->flac) {
      if (e->flac_ok && !FLAC__stream_encoder_finish(e->flac)) {
         success = FALSE;
      }
      FLAC__stream_encoder_delete(e->flac);
   }

   if (e->flac_comments) {
      FLAC__metadata_object_delete(e->flac_comments);
   }

   if (e->ogg_stream_ok) {
      ogg_stream_clear(&e->ogg);
   }

   if (e->block_ok) {
      vorbis_block_clear(&e->block);
   }

   if (e->dsp_ok) {
      vorbis_dsp_clear(&e->dsp);
   }

   if (e->info_ok) {
      vorbis_info_clear(&e->info);
   }

   if (e->ogg_file && fclose(e->ogg_file)) {
      success = FALSE;
   }
   g_free(e);

   return success;
}

struct rr_recording_decoder {
   gboolean flac, wav;
   FILE *wav_file;
   long wav_offset;
   guint64 wav_bytes;
   OggVorbis_File ogg;
   gboolean ogg_ok;
   FLAC__StreamDecoder *fd;
   gboolean fd_ok, error, eof;
   guint sample_rate;
   guint channels;
   guint64 total;
   /* Native source frames, consumed through a streaming resampler. */
   gint16 *chunk;
   size_t chunk_len, chunk_pos, chunk_capacity;
   guint64 source_pos;
   double fractional;
   gint16 left[2], right[2];
   gboolean have_left, have_right, exhausted;
};

static FLAC__StreamDecoderWriteStatus flac_write_cb(const FLAC__StreamDecoder *fd, const FLAC__Frame *frame, const FLAC__int32 *const samples[],
                                                    void *userdata) {
   (void)fd;
   rr_recording_decoder *d = userdata;
   size_t n = frame->header.blocksize;
   guint channels = frame->header.channels;
   guint bits = frame->header.bits_per_sample;

   if (!n || !channels || bits < 8 || bits > 32) {
      d->error = TRUE;

      return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
   }

   if (n > d->chunk_capacity) {
      d->chunk = g_realloc_n(d->chunk, n, sizeof(gint16) * 2);
      d->chunk_capacity = n;
   }
   unsigned shift = bits > 16 ? bits - 16 : 0;

   for (size_t i = 0; i < n; ++i) {
      for (int c = 0; c < 2; ++c) {
         FLAC__int32 v = samples[MIN((unsigned)c, channels - 1)][i];

         if (shift) {
            v >>= shift;
         } else if (bits < 16) {
            v <<= 16 - bits;
         }
         d->chunk[i * 2 + c] = (gint16)CLAMP(v, -32768, 32767);
      }
   }

   d->chunk_len = n;
   d->chunk_pos = 0;

   return FLAC__STREAM_DECODER_WRITE_STATUS_CONTINUE;
}

static void flac_metadata_cb(const FLAC__StreamDecoder *fd, const FLAC__StreamMetadata *metadata, void *userdata) {
   (void)fd;
   rr_recording_decoder *d = userdata;

   if (metadata->type == FLAC__METADATA_TYPE_STREAMINFO) {
      d->sample_rate = metadata->data.stream_info.sample_rate;
      d->channels = metadata->data.stream_info.channels;
      d->total = metadata->data.stream_info.total_samples;
   }
}

static void flac_error_cb(const FLAC__StreamDecoder *fd, FLAC__StreamDecoderErrorStatus status, void *userdata) {
   (void)fd;
   (void)status;
   ((rr_recording_decoder *)userdata)->error = TRUE;
}

/* RIFF PCM16 reader for 16/48 kHz test WAVs, without new dependencies. */
static guint16 wav_u16(const unsigned char *p) {
   return (guint16)((unsigned)p[0] | ((unsigned)p[1] << 8));
}
static guint32 wav_u32(const unsigned char *p) {
   return (guint32)p[0] | ((guint32)p[1] << 8) | ((guint32)p[2] << 16) | ((guint32)p[3] << 24);
}
static gboolean wav_open(rr_recording_decoder *d, const char *path) {
   d->wav_file = g_fopen(path, "rb");
   if (!d->wav_file) {
      return FALSE;
   }
   unsigned char header[12];
   if (fread(header, 1, 12, d->wav_file) != 12 || memcmp(header, "RIFF", 4) || memcmp(header + 8, "WAVE", 4)) {
      return FALSE;
   }
   gboolean fmt = FALSE, data = FALSE;
   guint16 format = 0, channels = 0, bits = 0;
   guint32 rate = 0;
   guint64 remaining = wav_u32(header + 4);
   if (remaining < 4) {
      return FALSE;
   }
   remaining -= 4;
   while (remaining >= 8) {
      unsigned char chunk[8];
      if (fread(chunk, 1, 8, d->wav_file) != 8) {
         return FALSE;
      }
      remaining -= 8;
      guint32 size = wav_u32(chunk + 4);
      guint64 padded = (guint64)size + (size & 1u);
      if (padded > remaining || padded > LONG_MAX) {
         return FALSE;
      }
      if (!memcmp(chunk, "fmt ", 4)) {
         if (size < 16 || size > 4096) {
            return FALSE;
         }
         unsigned char bytes[16];
         if (fread(bytes, 1, 16, d->wav_file) != 16) {
            return FALSE;
         }
         format = wav_u16(bytes);
         channels = wav_u16(bytes + 2);
         rate = wav_u32(bytes + 4);
         bits = wav_u16(bytes + 14);
         if (fseek(d->wav_file, (long)(padded - 16), SEEK_CUR)) {
            return FALSE;
         }
         fmt = TRUE;
      } else {
         if (!memcmp(chunk, "data", 4) && !data) {
            d->wav_offset = ftell(d->wav_file);
            d->wav_bytes = size;
            data = TRUE;
         }
         if (fseek(d->wav_file, (long)padded, SEEK_CUR)) {
            return FALSE;
         }
      }
      remaining -= padded;
   }
   if (!fmt || !data || format != 1 || (channels != 1 && channels != 2) || bits != 16 || rate < 8000 || rate > 192000 || d->wav_offset < 0 ||
       d->wav_bytes % ((guint64)channels * 2u)) {
      return FALSE;
   }
   /* A seek beyond EOF is allowed by stdio, so check the actual payload
    * length before advertising a decodable file. */
   if (fseek(d->wav_file, 0, SEEK_END)) {
      return FALSE;
   }
   long end = ftell(d->wav_file);
   if (end < 0 || d->wav_bytes > (guint64)(end - d->wav_offset)) {
      return FALSE;
   }
   d->sample_rate = rate;
   d->channels = channels;
   d->total = d->wav_bytes / ((guint64)channels * 2u);
   d->wav = TRUE;
   return fseek(d->wav_file, d->wav_offset, SEEK_SET) == 0;
}

rr_recording_decoder *rr_recording_decoder_open(const char *path) {
   if (!path) {
      return NULL;
   }
   rr_recording_decoder *d = g_new0(rr_recording_decoder, 1);

   if (g_str_has_suffix(path, ".wav") || g_str_has_suffix(path, ".WAV")) {
      if (!wav_open(d, path)) {
         rr_recording_decoder_close(d);
         return NULL;
      }
   } else if (g_str_has_suffix(path, ".flac")) {
      d->flac = TRUE;
      d->fd = FLAC__stream_decoder_new();

      if (!d->fd || FLAC__stream_decoder_init_file(d->fd, path, flac_write_cb, flac_metadata_cb, flac_error_cb, d) != FLAC__STREAM_DECODER_INIT_STATUS_OK ||
          !FLAC__stream_decoder_process_until_end_of_metadata(d->fd)) {
         rr_recording_decoder_close(d);

         return NULL;
      }
      d->fd_ok = TRUE;
   } else if (g_str_has_suffix(path, ".ogg")) {
      FILE *file = g_fopen(path, "rb");

      if (!file) {
         g_free(d);

         return NULL;
      }

      if (ov_open(file, &d->ogg, NULL, 0) < 0) {
         fclose(file);
         g_free(d);

         return NULL;
      }
      d->ogg_ok = TRUE;
      vorbis_info *info = ov_info(&d->ogg, -1);

      if (info) {
         d->sample_rate = (unsigned)info->rate;
         d->channels = (unsigned)info->channels;
      }
      ogg_int64_t n = ov_pcm_total(&d->ogg, -1);
      d->total = n > 0 ? (guint64)n : 0;
   } else {
      g_free(d);

      return NULL;
   }

   if (!d->sample_rate || !d->channels) {
      rr_recording_decoder_close(d);

      return NULL;
   }

   return d;
}

static gboolean decoder_next(rr_recording_decoder *d, gint16 stereo[2]) {
   if (d->chunk_pos == d->chunk_len) {
      d->chunk_pos = d->chunk_len = 0;

      if (d->wav) {
         guint64 left = d->total - d->source_pos;
         size_t wanted = (size_t)MIN(left, (guint64)READ_BLOCK);
         if (wanted) {
            unsigned char bytes[READ_BLOCK * 4];
            size_t actual = fread(bytes, d->channels * 2u, wanted, d->wav_file);
            if (actual < wanted && ferror(d->wav_file)) {
               d->error = TRUE;
            }
            if (actual > d->chunk_capacity) {
               d->chunk = g_realloc_n(d->chunk, actual, sizeof(gint16) * 2);
               d->chunk_capacity = actual;
            }
            for (size_t i = 0; i < actual; i++) {
               gint16 l = (gint16)wav_u16(bytes + i * d->channels * 2u);
               gint16 r = d->channels == 2 ? (gint16)wav_u16(bytes + i * 4 + 2) : l;
               d->chunk[i * 2] = l;
               d->chunk[i * 2 + 1] = r;
            }
            d->chunk_len = actual;
         }
      } else if (d->flac) {
         while (!d->chunk_len && !d->error && FLAC__stream_decoder_get_state(d->fd) != FLAC__STREAM_DECODER_END_OF_STREAM) {
            if (!FLAC__stream_decoder_process_single(d->fd)) {
               d->error = TRUE;
               break;
            }
         }
      } else {
         float **pcm = NULL;
         int bitstream = 0;
         long n = ov_read_float(&d->ogg, &pcm, READ_BLOCK, &bitstream);

         if (n > 0) {
            if ((size_t)n > d->chunk_capacity) {
               d->chunk = g_realloc_n(d->chunk, n, sizeof(gint16) * 2);
               d->chunk_capacity = (size_t)n;
            }

            for (long i = 0; i < n; ++i) {
               for (int c = 0; c < 2; ++c) {
                  float x = pcm[MIN(c, d->channels - 1)][i];
                  d->chunk[i * 2 + c] = (gint16)CLAMP((int)lrintf(x * 32768.0f), -32768, 32767);
               }
            }

            d->chunk_len = (size_t)n;
         } else if (n < 0) {
            d->error = TRUE;
         }
      }
   }

   if (d->chunk_pos >= d->chunk_len) {
      return FALSE;
   }
   stereo[0] = d->chunk[d->chunk_pos * 2];
   stereo[1] = d->chunk[d->chunk_pos * 2 + 1];
   d->chunk_pos++;
   d->source_pos++;

   return TRUE;
}

gboolean rr_recording_decoder_seek(rr_recording_decoder *d, double seconds) {
   if (!d || !isfinite(seconds)) {
      return FALSE;
   }
   double sample = MAX(0.0, seconds) * d->sample_rate;
   guint64 frame = sample >= (double)d->total && d->total ? d->total : (guint64)sample;
   d->chunk_len = d->chunk_pos = 0;
   d->error = FALSE;
   d->have_left = d->have_right = d->exhausted = FALSE;
   d->fractional = sample - floor(sample);
   d->source_pos = frame;

   if (d->wav) {
      if (frame > LONG_MAX / (d->channels * 2u) || d->wav_offset > LONG_MAX - (long)(frame * d->channels * 2u)) {
         return FALSE;
      }
      return fseek(d->wav_file, d->wav_offset + (long)(frame * d->channels * 2u), SEEK_SET) == 0;
   }
   if (d->flac) {
      if (frame >= d->total && d->total) {
         return TRUE;
      }

      return FLAC__stream_decoder_seek_absolute(d->fd, frame);
   }

   return ov_pcm_seek(&d->ogg, (ogg_int64_t)frame) == 0;
}

gssize rr_recording_decoder_read(rr_recording_decoder *d, int16_t *pcm, size_t frames) {
   if (!d || !pcm) {
      return -1;
   }
   size_t done = 0;
   double step = (double)d->sample_rate / RECORD_RATE;
   while (done < frames) {
      if (!d->have_left) {
         if (!decoder_next(d, d->left)) {
            break;
         }
         d->have_left = TRUE;
      }

      if (!d->have_right) {
         if (!decoder_next(d, d->right)) {
            if (d->exhausted) {
               break;
            }
            d->exhausted = TRUE;
            d->right[0] = d->left[0];
            d->right[1] = d->left[1];
         }
         d->have_right = TRUE;
      }

      for (int c = 0; c < 2; ++c) {
         double value = d->left[c] + (d->right[c] - d->left[c]) * d->fractional;
         pcm[done * 2 + c] = (gint16)CLAMP((int)lrint(value), -32768, 32767);
      }

      done++;
      d->fractional += step;
      while (d->fractional >= 1.0) {
         d->fractional -= 1.0;
         d->left[0] = d->right[0];
         d->left[1] = d->right[1];

         if (d->exhausted) {
            /* No source frame beyond this one; stop, don't repeat EOF. */
            d->have_left = d->have_right = FALSE;
            break;
         }

         if (!decoder_next(d, d->right)) {
            d->exhausted = TRUE;
            d->right[0] = d->left[0];
            d->right[1] = d->left[1];
         }
         d->have_right = TRUE;
      }
   }
   return done ? (gssize)done : d->error ? -1 : 0;
}

double rr_recording_decoder_duration(rr_recording_decoder *d) {
   return d && d->sample_rate ? (double)d->total / d->sample_rate : 0.0;
}

void rr_recording_decoder_close(rr_recording_decoder *d) {
   if (!d) {
      return;
   }

   if (d->fd) {
      if (d->fd_ok) {
         FLAC__stream_decoder_finish(d->fd);
      }
      FLAC__stream_decoder_delete(d->fd);
   }

   if (d->ogg_ok) {
      ov_clear(&d->ogg);
   }
   if (d->wav_file) {
      fclose(d->wav_file);
   }
   g_free(d->chunk);
   g_free(d);
}
