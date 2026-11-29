// SPDX-License-Identifier: GPL-2.0-only
/* Soundboards: one independently patchable mono PCM source per board.
 * Decode in separate gst-launch processes; only the client core modifies
 * mixer state. The GTK thread sends small immutable event requests. */
#include <rrclient/soundboard.h>
#include <rrclient/audio.h>
#include <rrclient/database.h>
#include <rrclient/rrclient.h>
#include <librustyaxe/event-bus.h>
#include <gio/gio.h>
#include <glib.h>
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

typedef struct {
   rr_soundboard_info_t info;
   char id[32];
   GSubprocess *player;
   guint64 generation;
   bool trigger_high;
} rr_board_t;
static rr_board_t boards[RR_SOUNDBOARD_MAX];
/* A stalled core must not grow an unbounded queue of decoded sound samples. */
static volatile gint board_pending[RR_SOUNDBOARD_MAX];
#define RR_BOARD_MAX_PENDING 8
static rr_event_token_t board_request_token;
typedef struct {
   unsigned slot;
   guint64 generation;
   GSubprocess *player;
} rr_board_reader_t;
typedef struct {
   unsigned slot;
   guint64 generation;
   guint frames;
   int16_t pcm[320];
} rr_board_pcm_t;
static gboolean board_pcm_core(gpointer data) {
   rr_board_pcm_t *chunk=data;
   rr_board_t *board=&boards[chunk->slot];
   if(board->info.board && board->generation==chunk->generation &&
      chunk->frames) {
      if(board->info.route=='T') {
         audio_tx_source_push(board->id,chunk->pcm,chunk->frames);
      } else {
         audio_local_rx_push_pcm(board->id,chunk->pcm,chunk->frames);
      }
   }
   g_atomic_int_add(&board_pending[chunk->slot],-1);
   g_free(chunk);
   return G_SOURCE_REMOVE;
}
static gboolean board_done_core(gpointer data) {
   rr_board_reader_t *reader=data;
   rr_board_t *board=&boards[reader->slot];
   if(board->generation==reader->generation) {
      if(!g_subprocess_get_successful(reader->player)) {
         Log(LOG_WARN,"soundboard",
             "Soundboard %u decoder exited unsuccessfully; check installed GStreamer audio plugins",
             reader->slot+1);
      }
      board->info.playing=false;
      g_clear_object(&board->player);
      event_emit("client.audio.route.changed",NULL,NULL);
   }
   g_object_unref(reader->player);
   g_free(reader);
   return G_SOURCE_REMOVE;
}
static gpointer board_read_pcm(gpointer data) {
   rr_board_reader_t *reader=data;
   GInputStream *stream=g_subprocess_get_stdout_pipe(reader->player);
   for(;;) {
      rr_board_pcm_t *chunk=g_new0(rr_board_pcm_t,1);
      chunk->slot=reader->slot;
      chunk->generation=reader->generation;
      gsize bytes=0;
      GError *error=NULL;
      gboolean ok=g_input_stream_read_all(stream,chunk->pcm,sizeof(chunk->pcm),
                                           &bytes,NULL,&error);
      chunk->frames=(guint)(bytes/sizeof(int16_t));
      if(chunk->frames &&
         g_atomic_int_get(&board_pending[reader->slot])<RR_BOARD_MAX_PENDING) {
         g_atomic_int_inc(&board_pending[reader->slot]);
         g_main_context_invoke_full(rrclient_core_context(),G_PRIORITY_DEFAULT,
                                    board_pcm_core,chunk,NULL);
      } else {
         g_free(chunk);
      }
      /* Always consume at PCM clock speed, even when dropping an
       * overfull queue. Otherwise a stalled core could skip a whole file. */
      if(bytes>=sizeof(int16_t)) {
         g_usleep((gulong)(bytes/sizeof(int16_t))*G_USEC_PER_SEC/16000);
      }
      if(error) { g_error_free(error); }
      if(!ok || bytes!=sizeof(((rr_board_pcm_t *)0)->pcm)) { break; }
   }
   /* Reap the child before reporting completion/exit status on core. */
   g_subprocess_wait(reader->player,NULL,NULL);
   g_main_context_invoke_full(rrclient_core_context(),G_PRIORITY_DEFAULT,
                              board_done_core,reader,NULL);
   return NULL;
}
static void board_stop(rr_board_t *board) {
   board->generation++;
   if(board->player) {
      g_subprocess_force_exit(board->player);
      g_clear_object(&board->player);
   }
   board->info.playing=false;
}
static void board_key(char *key,size_t capacity,unsigned board,const char *field) {
   snprintf(key,capacity,"audio.soundboard.%u.%s",board,field);
}
static void board_persist(rr_board_t *board,const char *field,const char *value) {
   char key[96];
   board_key(key,sizeof(key),board->info.board,field);
   rrclient_database_setting_set(key,value);
}
static gboolean board_supported_audio(const char *path) {
   const char *dot=path?strrchr(path,'.'):NULL;
   return dot && (!g_ascii_strcasecmp(dot,".ogg") ||
                  !g_ascii_strcasecmp(dot,".wav") ||
                  !g_ascii_strcasecmp(dot,".mp3"));
}
static void board_play(rr_board_t *board,unsigned pad) {
   if(!pad || pad>(unsigned)board->info.columns*board->info.rows) { return; }
   char field[40],key[96];
   snprintf(field,sizeof(field),"pad.%u.file",pad);
   board_key(key,sizeof(key),board->info.board,field);
   char *path=rrclient_database_setting_get(key);
   if(!path || !g_path_is_absolute(path) ||
      !g_file_test(path,G_FILE_TEST_IS_REGULAR) ||
      !board_supported_audio(path)) {
      g_free(path);
      return;
   }
   board_stop(board);
   char *location=g_strdup_printf("location=%s",path);
   const char *args[]={"gst-launch-1.0","-q","filesrc",location,"!",
      "decodebin","!","audioconvert","!","audioresample","!",
      "audio/x-raw,format=S16LE,channels=1,rate=16000","!",
      "fdsink","fd=1",NULL};
   GError *error=NULL;
   board->player=g_subprocess_newv(args,
      G_SUBPROCESS_FLAGS_STDOUT_PIPE|G_SUBPROCESS_FLAGS_STDERR_SILENCE,&error);
   if(!board->player) {
      Log(LOG_WARN,"soundboard","Unable to decode %s: %s",path,
          error?error->message:"unknown error");
      g_clear_error(&error);
   } else {
      board->info.playing=true;
      rr_board_reader_t *reader=g_new0(rr_board_reader_t,1);
      reader->slot=(unsigned)(board-boards);
      reader->generation=board->generation;
      reader->player=g_object_ref(board->player);
      GThread *thread=g_thread_new("rr-soundboard",board_read_pcm,reader);
      g_thread_unref(thread);
   }
   g_free(location);
   g_free(path);
}
/* Notify scripted frontends only after the authoritative board state changes. */
static void board_notify(unsigned slot,const char *action) {
   rr_soundboard_info_t info={0};
   rr_soundboard_get(slot,&info);
   dict *details=dict_new();
   dict_add_uint(details,"slot",slot);
   dict_add(details,"action",(char *)action);
   dict_add_uint(details,"columns",info.columns);
   dict_add_uint(details,"rows",info.rows);
   event_emit_dict("soundboard.changed",NULL,details);
   dict_free(details);
}
static void board_apply(const rr_soundboard_request_t *req) {
   if(!req) { return; }
   if(req->action=='X' && req->board==0) {
      for(unsigned i=0;i<RR_SOUNDBOARD_MAX;i++) {
         if(boards[i].info.board) {
            board_stop(&boards[i]);
         }
      }
      event_emit("client.audio.route.changed",NULL,NULL);
      return;
   }
   if(!req->board || req->board>RR_SOUNDBOARD_MAX) { return; }
   rr_board_t *board=&boards[req->board-1];
   if(req->action=='A') {
      if(board->info.board) { return; }
      board->trigger_high=false;
      board->info=(rr_soundboard_info_t){
         .board=req->board,.columns=req->columns?CLAMP(req->columns,1,8):4,
         .rows=req->rows?CLAMP(req->rows,1,8):4,.selected=1,.route='M'};
      snprintf(board->id,sizeof(board->id),"soundboard.%u",req->board);
      if(!audio_local_rx_start(board->id)) {
         memset(&board->info,0,sizeof(board->info));
         return;
      }
      const rr_pcm_stream_format_t format={16000,1,RR_PCM_S16LE};
      audio_tx_source_register(board->id,&format);
      audio_soundboard_set_route(board->id,'M');
      board_persist(board,"enabled","true");
      char size[12];
      snprintf(size,sizeof(size),"%u",board->info.columns);
      board_persist(board,"columns",size);
      snprintf(size,sizeof(size),"%u",board->info.rows);
      board_persist(board,"rows",size);
      event_emit("client.audio.route.changed",NULL,NULL);
      board_notify(req->board,"add");
      return;
   }
   if(!board->info.board) { return; }
   if(req->action=='X') {
      board_stop(board);
      event_emit("client.audio.route.changed",NULL,NULL);
      return;
   }
   if(req->action=='D') {
      board_stop(board);
      audio_local_rx_stop(board->id);
      audio_soundboard_unregister(board->id);
      board_persist(board,"enabled","false");
      board_persist(board,"selector.source","");
      board_persist(board,"trigger.source","");
      board->trigger_high=false;
      memset(&board->info,0,sizeof(board->info));
      event_emit("client.audio.route.changed",NULL,NULL);
      board_notify(req->board,"remove");
   } else if(req->action=='S') {
      board->info.columns=CLAMP(req->columns,1,8);
      board->info.rows=CLAMP(req->rows,1,8);
      if(board->info.selected>board->info.columns*board->info.rows) {
         board->info.selected=1;
      }
      char value[12];
      snprintf(value,sizeof(value),"%u",board->info.columns);
      board_persist(board,"columns",value);
      snprintf(value,sizeof(value),"%u",board->info.rows);
      board_persist(board,"rows",value);
      event_emit("client.audio.route.changed",NULL,NULL);
      board_notify(req->board,"size");
   } else if(req->action=='F') {
      if(req->pad<1 || req->pad>RR_SOUNDBOARD_PADS) { return; }
      if(req->path[0] && (!memchr(req->path,0,sizeof(req->path)) ||
         !g_path_is_absolute(req->path) ||
         !board_supported_audio(req->path))) {
         return;
      }
      char field[40];
      snprintf(field,sizeof(field),"pad.%u.file",req->pad);
      board_persist(board,field,req->path);
   } else if(req->action=='N') {
      if(isfinite(req->selector) && req->selector>=1 &&
         req->selector<=board->info.columns*board->info.rows) {
         board->info.selected=(uint8_t)req->selector;
      }
   } else if(req->action=='B' || req->action=='U') {
      if(req->action=='B' &&
         (!g_str_has_prefix(req->source,"control.") ||
          !memchr(req->source,0,sizeof(req->source)))) {
         return;
      }
      if(req->action=='B') {
         g_strlcpy(board->info.numeric_source,req->source,
                   sizeof(board->info.numeric_source));
      } else {
         board->info.numeric_source[0]=0;
      }
      board_persist(board,"selector.source",board->info.numeric_source);
      if(board->info.numeric_source[0]) {
         double current=0.;
         if(audio_numeric_source_value(board->info.numeric_source,&current)) {
            rr_soundboard_numeric_source_changed(board->info.numeric_source,current);
         }
      }
      event_emit("client.audio.route.changed",NULL,NULL);
   } else if(req->action=='T') {
      /* Trigger inputs are edge-sensitive, so a sustained TRUE from a
       * control gate plays once rather than repeatedly retriggering. */
      if(req->trigger && !board->trigger_high) {
         board_play(board,board->info.selected);
      }
      board->trigger_high=req->trigger;
   } else if(req->action=='P') {
      unsigned pad=req->pad?req->pad:board->info.selected;
      if(pad>=1 && pad<=board->info.columns*board->info.rows) {
         board->info.selected=(uint8_t)pad;
         board_play(board,pad);
      }
   } else if(req->action=='R' && strchr("LRSMT",req->route)) {
      board->info.route=req->route;
      audio_soundboard_set_route(board->id,req->route);
      char value[2]={req->route,0};
      board_persist(board,"route",value);
      event_emit("client.audio.route.changed",NULL,NULL);
   }
}
static void board_request_core(const rr_event_message_t *message,void *unused) {
   (void)unused;
   if(message && message->payload &&
      message->length==sizeof(rr_soundboard_request_t)) {
      board_apply(message->payload);
   }
}
void rr_soundboard_request(const rr_soundboard_request_t *request) {
   if(!request) { return; }
   event_emit_message(&(rr_event_message_t){
      .name=RR_SOUNDBOARD_EVENT,.payload=request,.length=sizeof(*request)
   });
}
void rr_soundboard_numeric_source_changed(const char *source,double value) {
   if(!source || !isfinite(value)) { return; }
   for(unsigned i=0;i<RR_SOUNDBOARD_MAX;i++) {
      rr_board_t *board=&boards[i];
      if(!board->info.board ||
         strcmp(board->info.numeric_source,source)) { continue; }
      if(value>=1. && value<=board->info.columns*board->info.rows &&
         value==floor(value)) {
         board->info.selected=(uint8_t)value;
      }
   }
}
bool rr_soundboard_get(unsigned slot,rr_soundboard_info_t *info) {
   if(!slot || slot>RR_SOUNDBOARD_MAX || !info ||
      !boards[slot-1].info.board) { return false; }
   *info=boards[slot-1].info;
   return true;
}
void rr_soundboard_init(void) {
   if(!board_request_token) {
      board_request_token=event_on_message_domain_token(
         RR_SOUNDBOARD_EVENT,board_request_core,NULL,"core");
   }
   for(unsigned i=1;i<=RR_SOUNDBOARD_MAX;i++) {
      char key[96],*v;
      board_key(key,sizeof(key),i,"enabled");
      v=rrclient_database_setting_get(key);
      gboolean enabled=v && !g_ascii_strcasecmp(v,"true");
      g_free(v);
      if(!enabled) { continue; }
      rr_soundboard_request_t req={.action='A',.board=i,.columns=4,.rows=4};
      board_key(key,sizeof(key),i,"columns");
      v=rrclient_database_setting_get(key);
      if(v) { req.columns=(uint8_t)CLAMP(atoi(v),1,8); }
      g_free(v);
      board_key(key,sizeof(key),i,"rows");
      v=rrclient_database_setting_get(key);
      if(v) { req.rows=(uint8_t)CLAMP(atoi(v),1,8); }
      g_free(v);
      board_apply(&req);
      board_key(key,sizeof(key),i,"selector.source");
      v=rrclient_database_setting_get(key);
      if(v && g_str_has_prefix(v,"control.") && strlen(v)<64) {
         rr_soundboard_request_t bind={.action='B',.board=i};
         g_strlcpy(bind.source,v,sizeof(bind.source));
         board_apply(&bind);
      }
      g_free(v);
      board_key(key,sizeof(key),i,"route");
      v=rrclient_database_setting_get(key);
      if(v && strchr("LRSMT",v[0])) {
         board_apply(&(rr_soundboard_request_t){.action='R',.board=i,.route=v[0]});
      }
      g_free(v);
   }
}
void rr_soundboard_shutdown(void) {
   if(board_request_token) {
      event_off_token(board_request_token);
      board_request_token=0;
   }
   for(unsigned i=0;i<RR_SOUNDBOARD_MAX;i++) {
      board_stop(&boards[i]);
      boards[i].trigger_high=false;
      memset(&boards[i].info,0,sizeof(boards[i].info));
   }
}
