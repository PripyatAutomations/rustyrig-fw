// SPDX-License-Identifier: GPL-2.0-only
/* Portable channel libraries; legacy server JSON imports without changing
 * its groups/numbered-channel structure. Frequency and width are in Hz. */
#include <rrclient/channel.presets.h>
#include <rrclient/database.h>
#include <librustyaxe/event-bus.h>
#include <rrclient/media.h>
#include <rrclient/local.bridge.h>
#include <rrclient/connman.h>
#include <rrclient/vfo.h>
#include <librrprotocol/rrprotocol.h>
#include <json-c/json.h>
#include <glib.h>
#include <stdio.h>
#include <string.h>
#include <limits.h>

extern bool ws_send_freq_cmd_in_room(rrconn_t *,const char *,long,const char *);
extern bool ws_send_mode_cmd_in_room(rrconn_t *,const char *,const char *,const char *);
extern bool ws_send_width_cmd_in_room(rrconn_t *,const char *,const char *,const char *);
extern rrconn_t *rrclient_active_connection(void);

static gboolean json_uint64(struct json_object *object,const char *key,
                            uint64_t *value) {
   struct json_object *field=NULL;
   if(!json_object_object_get_ex(object,key,&field))return FALSE;
   enum json_type type=json_object_get_type(field);
   const char *text=type==json_type_string?json_object_get_string(field):NULL;
   if(type==json_type_int) {
      int64_t n=json_object_get_int64(field);
      if(n<0)return FALSE;
      *value=(uint64_t)n;return TRUE;
   }
   if(!text || !*text)return FALSE;
   char *end=NULL;
   guint64 n=g_ascii_strtoull(text,&end,10);
   if(end==text || !end || *end)return FALSE;
   *value=n;return TRUE;
}
static gboolean preset_string(struct json_object *object,const char *key,
                              char *dst,size_t capacity,gboolean required) {
   struct json_object *field=NULL;
   if(!json_object_object_get_ex(object,key,&field))return !required;
   if(json_object_get_type(field)!=json_type_string)return FALSE;
   const char *s=json_object_get_string(field);
   if(!s || strlen(s)>=capacity || !g_utf8_validate(s,-1,NULL))return FALSE;
   g_strlcpy(dst,s,capacity);
   return TRUE;
}
static void set_error(char **error,const char *message) {
   if(error)*error=g_strdup(message);
}
bool rr_channel_preset_import(const char *filename,bool replace,char **error) {
   if(error)*error=NULL;
   if(!filename || !*filename) {set_error(error,"Missing filename");return false;}
   gchar *data=NULL;gsize len=0;GError *read_error=NULL;
   if(!g_file_get_contents(filename,&data,&len,&read_error)) {
      if(error)*error=g_strdup(read_error?read_error->message:"Unable to read file");
      g_clear_error(&read_error);return false;
   }
   if(len>4*1024*1024 || memchr(data,0,len) ||
      !g_utf8_validate(data,(gssize)len,NULL)) {
      set_error(error,"Invalid or oversized channel JSON");g_free(data);return false;
   }
   struct json_tokener *parser=json_tokener_new();
   struct json_object *root=json_tokener_parse_ex(parser,data,(int)len);
   enum json_tokener_error parse_error=json_tokener_get_error(parser);
   size_t consumed=json_tokener_get_parse_end(parser);
   bool trailing=false;
   for(size_t i=consumed;i<len;i++)
      if(!g_ascii_isspace(data[i])) {trailing=true;break;}
   json_tokener_free(parser);g_free(data);
   if(parse_error!=json_tokener_success || !root || trailing) {
      if(root)json_object_put(root);
      set_error(error,"Malformed channel JSON");return false;
   }
   struct json_object *groups=NULL;
   if(json_object_get_type(root)!=json_type_object ||
      !json_object_object_get_ex(root,"groups",&groups) ||
      json_object_get_type(groups)!=json_type_object ||
      consumed>len) {
      json_object_put(root);set_error(error,"Expected groups object");return false;
   }
   GArray *items=g_array_new(FALSE,FALSE,sizeof(rr_channel_preset_t));
   gboolean ok=TRUE;
   json_object_object_foreach(groups,group,slots) {
      if(!ok)break;
      if(!*group || strlen(group)>=sizeof(((rr_channel_preset_t *)0)->group) ||
         json_object_get_type(slots)!=json_type_object) {ok=FALSE;break;}
      json_object_object_foreach(slots,number,fields) {
         if(!ok)break;
         char *end=NULL;
         guint64 slot=g_ascii_strtoull(number,&end,10);
         if(!*number || !end || *end || slot>99999 ||
            json_object_get_type(fields)!=json_type_object) {ok=FALSE;break;}
         rr_channel_preset_t p={0};
         g_strlcpy(p.group,group,sizeof(p.group));p.slot=(unsigned)slot;
         uint64_t freq=0,width=0,power=0;
         ok=preset_string(fields,"name",p.name,sizeof(p.name),TRUE) &&
            preset_string(fields,"mode",p.mode,sizeof(p.mode),TRUE) &&
            preset_string(fields,"notes",p.notes,sizeof(p.notes),FALSE) &&
            json_uint64(fields,"freq",&freq);
         if(!ok)break;
         struct json_object *optional=NULL;
         if(json_object_object_get_ex(fields,"bandwidth",&optional) &&
            !json_uint64(fields,"bandwidth",&width)) {ok=FALSE;break;}
         if(json_object_object_get_ex(fields,"tx_power",&optional) &&
            !json_uint64(fields,"tx_power",&power)) {ok=FALSE;break;}
         if(width>UINT_MAX || power>UINT_MAX) {ok=FALSE;break;}
         p.frequency_hz=freq;p.bandwidth_hz=(unsigned)width;p.tx_power=(unsigned)power;
         if(!rr_channel_preset_valid(&p) || items->len>=10000) {ok=FALSE;break;}
         g_array_append_val(items,p);
      }
   }
   if(ok)ok=rr_channel_preset_replace_many(
      (const rr_channel_preset_t *)items->data,items->len,replace);
   if(!ok)set_error(error,"Invalid channel record or database write failed; no records imported");
   g_array_unref(items);json_object_put(root);
   return ok;
}
typedef struct {struct json_object *groups;gboolean ok;} Export;
static void export_one(const rr_channel_preset_t *p,void *user) {
   Export *export=user;
   struct json_object *slots=NULL;
   if(!json_object_object_get_ex(export->groups,p->group,&slots)) {
      slots=json_object_new_object();
      json_object_object_add(export->groups,p->group,slots);
   }
   struct json_object *channel=json_object_new_object();
   json_object_object_add(channel,"name",json_object_new_string(p->name));
   json_object_object_add(channel,"freq",json_object_new_int64((int64_t)p->frequency_hz));
   /* Server format uses a string for bandwidth; preserve it on export. */
   char width[32];g_snprintf(width,sizeof(width),"%u",p->bandwidth_hz);
   json_object_object_add(channel,"bandwidth",json_object_new_string(width));
   json_object_object_add(channel,"mode",json_object_new_string(p->mode));
   json_object_object_add(channel,"tx_power",json_object_new_int((int)p->tx_power));
   if(p->notes[0])
      json_object_object_add(channel,"notes",json_object_new_string(p->notes));
   char slot[32];g_snprintf(slot,sizeof(slot),"%u",p->slot);
   json_object_object_add(slots,slot,channel);
}
bool rr_channel_preset_export(const char *filename,char **error) {
   if(error)*error=NULL;
   if(!filename || !*filename){set_error(error,"Missing filename");return false;}
   struct json_object *root=json_object_new_object();
   struct json_object *groups=json_object_new_object();
   json_object_object_add(root,"groups",groups);
   Export state={.groups=groups,.ok=TRUE};
   rr_channel_preset_foreach(export_one,&state);
   const char *json=json_object_to_json_string_ext(root,
      JSON_C_TO_STRING_PRETTY|JSON_C_TO_STRING_NOSLASHESCAPE);
   GError *write_error=NULL;
   gboolean ok=json && g_file_set_contents(filename,json,-1,&write_error);
   if(!ok && error)*error=g_strdup(write_error?write_error->message:"Unable to export presets");
   g_clear_error(&write_error);json_object_put(root);
   return ok;
}
typedef struct {
   const rr_channel_preset_t *preset;
   const char *room,*vfo;
   rrconn_t *connection;
   bool success;
} ApplyContext;
static void apply_on_connection(void *user) {
   ApplyContext *ctx=user;
   const rr_channel_preset_t *p=ctx->preset;
   const char *room=ctx->room,*vfo=ctx->vfo;
   if(rrclient_media_sdr_vfo(room,NULL,0,NULL,NULL,NULL)) {
      if(p->frequency_hz>UINT32_MAX)return;
      ctx->success=rrclient_media_sdr_tune(room,(uint32_t)p->frequency_hz,p->mode);
      return;
   }
   if(!ctx->connection || p->frequency_hz>LONG_MAX)return;
   bool ok=ws_send_freq_cmd_in_room(ctx->connection,vfo,
      (long)p->frequency_hz,room);
   ok=ws_send_mode_cmd_in_room(ctx->connection,vfo,p->mode,room) && ok;
   if(p->bandwidth_hz) {
      char width[32];g_snprintf(width,sizeof(width),"%u",p->bandwidth_hz);
      ok=ws_send_width_cmd_in_room(ctx->connection,vfo,width,room) && ok;
   }
   ctx->success=ok;
}
bool rr_channel_preset_apply_profile(const rr_channel_preset_t *p,
                                    const char *profile,
                                    const char *room,const char *vfo) {
   if(!rr_channel_preset_valid(p) || !room || !*room)return false;
   if(vfo && *vfo && (vfo[1] || (vfo[0]!='A' && vfo[0]!='B')))return false;
   const char *target_vfo=vfo && *vfo?vfo:"A";
   /* No transmitter control: power is intentionally not applied. */
   if(!g_ascii_strcasecmp(room,"&local-sdr")) {
      bool ok=rrclient_local_bridge_request_tune(RR_LOCAL_TUNE_FREQUENCY,
         target_vfo[0],p->frequency_hz,NULL);
      ok=rrclient_local_bridge_request_tune(RR_LOCAL_TUNE_MODE,
         target_vfo[0],0,p->mode) && ok;
      if(p->bandwidth_hz) {
         char width[32];g_snprintf(width,sizeof(width),"%u",p->bandwidth_hz);
         ok=rrclient_local_bridge_request_tune(RR_LOCAL_TUNE_WIDTH,
             target_vfo[0],0,width) && ok;
      }
      return ok;
   }
   rrconn_t *connection=profile && *profile?
      rrclient_connection_find(profile):rrclient_active_connection();
   if(!connection)return false;
   ApplyContext ctx={.preset=p,.room=room,.vfo=target_vfo,.connection=connection};
   rrclient_connection_dispatch(connection,apply_on_connection,&ctx);
   return ctx.success;
}
bool rr_channel_preset_apply(const rr_channel_preset_t *p,
                             const char *room,const char *vfo) {
   return rr_channel_preset_apply_profile(p,NULL,room,vfo);
}

static void count_preset(const rr_channel_preset_t *preset,void *data) {
   (void)preset;
   ++*(unsigned *)data;
}
bool rr_channel_preset_seed_defaults(void) {
   char *done=rrclient_database_setting_get("channel.presets.seeded");
   bool seeded=done && !strcmp(done,"true");
   g_free(done);
   if(seeded)return true;
   unsigned count=0;rr_channel_preset_foreach(count_preset,&count);
   if(count>0)
      return rrclient_database_setting_set("channel.presets.seeded","true");
   /* The installed copy is a reference library, not an operator-owned
    * config file. Source checkouts can seed from config/ as well. */
   const char *paths[]={"/usr/share/rustyrig/channels/radio.channels.json",
                         "config/radio.channels.json"};
   for(unsigned i=0;i<G_N_ELEMENTS(paths);i++) {
      if(!g_file_test(paths[i],G_FILE_TEST_IS_REGULAR))continue;
      char *error=NULL;
      bool ok=rr_channel_preset_import(paths[i],false,&error);
      if(!ok)g_warning("Unable to load default channel memories %s: %s",
         paths[i],error?error:"unknown error");
      g_free(error);
      if(ok)return rrclient_database_setting_set("channel.presets.seeded","true");
   }
   /* Retry on next startup if no reference asset is installed. */
   return false;
}

/* The GTK frontend has its own thread: never mutate the global connection
 * context from a click callback. The core owns server selection/tuning. */
#define RR_CHANNEL_APPLY_EVENT "client.channel.preset.apply"
typedef struct {
   rr_channel_preset_t preset;
   char profile[128],room[128],vfo[4];
} ChannelApplyRequest;
static rr_event_token_t channel_apply_token;
static void channel_apply_received(const rr_event_message_t *message,void *user) {
   (void)user;
   if(!message || !message->payload ||
      message->length!=sizeof(ChannelApplyRequest))return;
   const ChannelApplyRequest *req=message->payload;
   if(!memchr(req->room,0,sizeof(req->room)) ||
      !memchr(req->profile,0,sizeof(req->profile)) ||
      !memchr(req->vfo,0,sizeof(req->vfo)))return;
   rr_channel_preset_apply_profile(&req->preset,req->profile,
      req->room,req->vfo);
}
bool rr_channel_preset_request_apply(const rr_channel_preset_t *preset,
                                     const char *profile,
                                     const char *room,const char *vfo) {
   if(!rr_channel_preset_valid(preset) || !room || !*room ||
      strlen(room)>=sizeof(((ChannelApplyRequest *)0)->room) ||
      (profile && strlen(profile)>=sizeof(((ChannelApplyRequest *)0)->profile)) ||
      (vfo && (*vfo && (vfo[1] || (vfo[0]!='A' && vfo[0]!='B')))))
      return false;
   ChannelApplyRequest req={.preset=*preset};
   g_strlcpy(req.room,room,sizeof(req.room));
   if(profile)g_strlcpy(req.profile,profile,sizeof(req.profile));
   g_strlcpy(req.vfo,vfo&&*vfo?vfo:"A",sizeof(req.vfo));
   event_emit_message(&(rr_event_message_t){
      .name=RR_CHANNEL_APPLY_EVENT,.sender="gtk",.payload=&req,.length=sizeof(req)
   });
   return true;
}
void rr_channel_preset_events_init(void) {
   if(!channel_apply_token)
      channel_apply_token=event_on_message_domain_token(
         RR_CHANNEL_APPLY_EVENT,channel_apply_received,NULL,"core");
}
void rr_channel_preset_events_shutdown(void) {
   if(channel_apply_token)event_off_token(channel_apply_token);
   channel_apply_token=0;
}
