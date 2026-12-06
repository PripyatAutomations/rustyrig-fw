//
// libfwdspmgr/fwdsp-mgr.h
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
#if !defined(__rr_fwdsp_mgr_h)
#define __rr_fwdsp_mgr_h

#include <librustyaxe/subproc.h>
#include <glib.h>
#include <stdint.h>
#include <stddef.h>
/* Call before starting fwdsp subprocesses; NULL restores default context. */
void fwdsp_set_reactor_context(GMainContext *context);

enum fwdsp_io_type {
   FW_IO_NONE = 0, // invalid
   FW_IO_STDIO,    // stdin/stdout
   FW_IO_SOCKET    // socket io
};

enum fwdsp_pipeline_role { FWDSP_ROLE_NONE = 0, FWDSP_ROLE_CODEC, FWDSP_ROLE_PROCESSOR };

enum fwdsp_processor_io { FWDSP_PROCESSOR_IO_BIDIRECTIONAL = 0, FWDSP_PROCESSOR_IO_CAPTURE, FWDSP_PROCESSOR_IO_PLAYBACK, FWDSP_PROCESSOR_IO_RESAMPLE };

typedef void (*fwdsp_processor_output_cb)(const char *name, const void *samples, size_t len, void *user_data);
/* Encoded frames from client-local TX encoders. The shared manager knows no rrclient connection; its owner forwards frames using negotiated media. */
typedef void (*fwdsp_encoded_output_cb)(const char codec[5], const void *data, size_t len, bool setup, void *user_data);
void fwdsp_set_encoded_output_callback(fwdsp_encoded_output_cb callback, void *user_data);
/* Named local TX encoders never emit through the legacy focus-selected callback. */
typedef void (*fwdsp_named_encoded_output_cb)(const char *identity, const char codec[5], const void *data, size_t len, bool setup, void *user);
void fwdsp_set_named_encoded_output_callback(fwdsp_named_encoded_output_cb callback, void *user);
/* Replay cached codec setup packets when a TX media channel becomes ready. */
void fwdsp_replay_client_tx_headers(const char codec[5]);

struct fwdsp_io_conn;

// Local child IPC: high length bit marks codec/container initialization data.
#define FWDSP_FRAME_STREAM_HEADER 0x80000000U

#define FWDSP_CTRL_MAGIC 0x46574453U
#define FWDSP_CTRL_SET_VOLUME 1           // set volume
#define FWDSP_CTRL_SHUTDOWN 2             // shut down process
#define FWDSP_CTRL_CONFIGURE 3            // Configure the pipeline
#define FWDSP_CTRL_PAUSE 4                // Pause the stream
#define FWDSP_CTRL_RESUME 5               // Resume the stream
#define FWDSP_CTRL_FLUSH 6                // Flush the buffer
#define FWDSP_CTRL_START_RECORD 7         // Start recording the raw audio
#define FWDSP_CTRL_SET_QUALITY 9          // normalized encoder quality hint, 25..100
#define FWDSP_CTRL_SET_PROPERTY 10        /* processor element control, finite numeric value */
#define FWDSP_CTRL_SET_PROPERTY_STRING 11 /* bounded string GObject property */
#define FWDSP_CTRL_STOP_RECORD 8          // Stop recording the raw audio
#define FWDSP_RECORD_USER_LEN 64
#define FWDSP_RECORD_ID_LEN 64
#define FWDSP_RECORD_FILE_LEN 512

struct fwdsp_control_msg {
   uint32_t magic;
   uint8_t type;
   uint8_t value;
   uint16_t reserved;
   // START_RECORD only: direction + 1 (0 means unspecified), and identity.
   // Local manager/child IPC; rebuild fwdsp and libfwdspmgr together.
   uint8_t record_direction;
   char record_user[FWDSP_RECORD_USER_LEN];
   char record_id[FWDSP_RECORD_ID_LEN];
   /* SET_PROPERTY reuses record_user for element, record_id for property, and the first sizeof(double) bytes of record_file for a finite value. Do not change
    * the packet size: deployed workers consume this fixed framing for volume, recording and quality control messages too. */
   char record_file[FWDSP_RECORD_FILE_LEN];
};

/* Child-produced totals, reported no more than once per second. Rates are derived by the host; this is not a GTK/UI API. */
typedef struct {
   uint64_t input_bytes, output_bytes;
   uint64_t input_frames, output_frames;
   uint64_t warnings, errors;
   uint64_t last_report_us;
} fwdsp_proc_stats_t;
typedef struct {
   char name[80];
   int pid;
   fwdsp_proc_stats_t counters;
} fwdsp_worker_stats_t;
/* Call on the manager/core thread. Frontends receive copied snapshots via core events, never by reading fwdsp instances directly. */
size_t fwdsp_stats_snapshot(fwdsp_worker_stats_t *out, size_t capacity);

struct fwdsp_subproc {
   subproc_t process;
   enum fwdsp_pipeline_role role;
   char pl_id[5];
   char processor_namespace[8];
   char processor_name[64];
   unsigned quality_hint; // last successfully queued hint; 0 means unset
   bool local_lifetime;   // caller owns lifetime, independent of server subscribers
   bool destroying;       // teardown is in progress; ignore re-entry
   char channel_uuid[64];
   char pipeline[1024];
   unsigned device_pcm_rate_hz; /* Explicit -T capture/playback hardware PCM clock, 0=legacy */
   bool is_tx;
   bool video_capture;
   bool is_video; // video (webcam etc) pipeline? passed
   // as -v so fwdsp sets FW_MEDIA_VIDEO
   uint8_t *stream_headers; // length-framed initialization packets
   size_t stream_headers_len;
   bool replay_headers;
   int refcount;
   time_t cleanup_deadline;
   time_t idle_since;
   time_t last_no_channel_warn;
   bool recording_active;
   int chan_id;
   enum fwdsp_io_type io_type;

   // stdio pipe FDs
   int fw_stdin;
   int fw_stdout;
   int fw_stderr;
   int fw_control;

   /* Reactor-owned, nonblocking child stdout/stderr readers. */
   struct fwdsp_io_conn *stdout_reader;
   struct fwdsp_io_conn *stderr_reader;
   enum fwdsp_processor_io processor_io;
   fwdsp_processor_output_cb processor_output;
   void *processor_output_data;
   fwdsp_proc_stats_t stats;
};

extern void fwdsp_reap_children(void);
extern void fwdsp_send_stream_headers(const char *uuid, rrconn_t *cptr);
extern bool fwdsp_init(void);
extern bool fwdsp_fini(void);
// extern int fwdsp_find_offset(const char *id);
// extern struct fwdsp_subproc *fwdsp_find_instance(const char *id);
// extern struct fwdsp_subproc *fwdsp_create(const char *id, enum fwdsp_io_type io_type, bool is_tx);
extern struct fwdsp_subproc *fwdsp_find_or_create(const char *id, enum fwdsp_io_type io_type, bool is_tx);
// extern bool fwdsp_destroy(struct fwdsp_subproc *instance);
// extern bool fwdsp_spawn(struct fwdsp_subproc *sp, const char *path);
typedef void (*fwdsp_exit_cb_t)(struct fwdsp_subproc *sp, int status);
// extern void fwdsp_set_exit_cb(fwdsp_exit_cb_t cb);
extern bool fwdsp_spawn(struct fwdsp_subproc *sp);
extern int fwdsp_get_chan_id(const char *magic, bool is_tx);
extern void fwdsp_sweep_expired(void);
extern struct fwdsp_subproc *fwdsp_start_stdio_from_list(const char *codec_list, bool tx_mode);
extern int fwdsp_codec_start(const char codec_id[5], bool is_tx, const char *channel_uuid);
/* Feed a decoder, preserving complete encoded chunks and flagging gaps. true = accepted. */
extern bool fwdsp_write_audio_samples(const char codec[5], const char *channel_uuid, const void *data, size_t len, bool discontinuity);
extern bool fwdsp_write_samples(const char codec_id[5], bool is_tx, const void *data, size_t len);
// Write framed payload to the instance bound to a specific media channel.
// Returns true when all bytes are accepted by the child pipe.
extern bool fwdsp_write_channel_samples(const char codec_id[5], bool is_tx, const char *channel_uuid, const void *data, size_t len);
// Receive the decoded PCM tap from one active RX decoder.
extern bool fwdsp_codec_set_pcm_callback(const char codec_id[5], const char *channel_uuid, fwdsp_processor_output_cb output_cb, void *user_data);
extern bool fwdsp_cmd_setvol(const char codec_id[5], bool is_tx, int percent);
extern bool fwdsp_cmd_shutdown(const char codec_id[5], bool is_tx, int unused1);
extern struct fwdsp_subproc *fwdsp_find_or_create_video(const char *id, bool is_tx);
extern int fwdsp_video_pipeline_start(const char codec[5], const char *identity, bool capture, fwdsp_processor_output_cb output, void *user);
extern int fwdsp_video_start(const char codec_id[5], bool is_tx);
extern int fwdsp_codec_start_local(const char codec_id[5], bool is_tx, const char *identity);
extern int fwdsp_codec_stop(const char *codec, bool is_tx);
extern int fwdsp_codec_stop_channel(const char *codec, bool is_tx, const char *channel_uuid);
extern int fwdsp_codec_switch(const char *old_codec, const char *new_codec, bool is_tx, const char *channel_uuid);
extern struct fwdsp_subproc *fwdsp_find_channel_instance(const char *id, bool is_tx, const char *channel_uuid);
extern bool fwdsp_cmd_start_record_channel(const char codec_id[5], bool is_tx, const char *channel_uuid);
extern bool fwdsp_cmd_stop_record_channel(const char codec_id[5], bool is_tx, const char *channel_uuid);
extern struct fwdsp_subproc *fwdsp_find_instance(const char *id, bool is_tx);
extern int fwdsp_codec_stop_immediate(const char *codec, bool is_tx);
extern int fwdsp_codec_stop_channel_immediate(const char *codec, bool is_tx, const char *channel_uuid);
// -T legacy processor/codec pipelines exchange mono S16LE PCM at 16 kHz using the fwdsp framed
// stdin/stdout protocol. They may expose appsrc name=processor-src, appsink
// name=processor-sink, or both. If pipeline is NULL, use pipeline:proc.<name>.
// Capture and playback endpoints resolve to pipeline:src.<name> and
// pipeline:sink.<name>. fwdsp also accepts pipeline:recode.<name> for recoders.
// Output buffers are borrowed during the callback;
// callbacks run on the manager/event-loop thread and should return promptly.
extern bool fwdsp_processor_start(const char *name, const char *pipeline, fwdsp_processor_output_cb output_cb, void *user_data);
extern bool fwdsp_audio_capture_start(const char *name, const char *pipeline, fwdsp_processor_output_cb output_cb, void *user_data);
extern bool fwdsp_audio_playback_start(const char *name, const char *pipeline);
/* The rate applies to the physical device boundary. Playback's framed processor-src PCM uses the same rate; capture's framed appsink remains legacy 16 kHz mono
 * for radio codecs. Explicit rates: 44100 or 48000. */
extern bool fwdsp_audio_playback_start_rate(const char *name, const char *pipeline, unsigned device_rate_hz);
extern bool fwdsp_audio_capture_start_rate(const char *name, const char *pipeline, unsigned device_rate_hz, fwdsp_processor_output_cb output_cb,
                                           void *user_data);
// Write one even-length PCM frame to a processor or playback endpoint. true
// means the complete framed sample data was accepted by the child pipe.
/* Native GStreamer audioresample worker. Callback PCM is S16LE mono at output_rate_hz; no conversion occurs on the caller's audio thread. */
extern bool fwdsp_audio_resampler_start_to(const char *name, unsigned input_rate_hz, unsigned output_rate_hz, fwdsp_processor_output_cb output_cb, void *user);
/* Backward-compatible 16 kHz output for existing radio/bridge pipelines. */
extern bool fwdsp_audio_resampler_start(const char *name, unsigned rate, fwdsp_processor_output_cb output_cb, void *user);
extern bool fwdsp_processor_write(const char *name, const void *samples, size_t len);
// Set the named processor's processor-vol element to 0..100 percent.
extern bool fwdsp_processor_setvol(const char *name, int percent);
/* Returns false when the named child is unavailable or the command cannot be queued. The child validates property types and published ranges. */
extern bool fwdsp_processor_set_property(const char *name, const char *element, const char *property, double value);
extern bool fwdsp_processor_set_property_string(const char *name, const char *element, const char *property, const char *value);
// Stop a named endpoint. Pass a qualified name (src.rig0, sink.rig0,
// proc.effect-name, or recode.codec-name) when names may overlap.
extern int fwdsp_processor_dup_input(const char *name);
bool fwdsp_pcm_write_fd(int fd, const void *pcm, size_t bytes);
bool fwdsp_processor_stop(const char *name);

#endif // !defined(__rr_fwdsp_mgr_h)
