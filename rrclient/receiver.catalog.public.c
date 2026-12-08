// SPDX-License-Identifier: GPL-2.0-only
/* One paginated, SHA256-verified transfer implementation for the public
 * FM-DX, UberSDR and SDR List catalogs published by rrserver. */
#include <glib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <librustyaxe/core.h>
#include <librrprotocol/rrprotocol.h>
#include <rrclient/connman.h>
#include <rrclient/ui.h>
#include <rrclient/receiver.directory.h>
#include <rrclient/receiver.catalog.public.h>
#include <rrclient/receiver.catalog.h>
#include <rrclient/rrclient.h>

#define MAX_BYTES (8u * 1024u * 1024u)
#define CHUNK 12000u
typedef struct {
   const char *id;
   rrconn_t *connection;
   GPtrArray *chunks;
   guint total, received, page, retries, timer, serial;
   guint64 generation;
   char token[65], digest[65];
} Catalog;
static Catalog catalogs[]={{.id="fmdx"},{.id="ubersdr"},{.id="sdrlist"},{.id="receiverbook"},{.id="sdrx"},{.id="cqdx"},{.id="receiverbook-kiwi"}};
static rr_event_token_t token;

typedef struct {
   GPtrArray *chunks;
   guint total;
   guint64 generation;
   char digest[65], provider[16];
   GMainContext *context;
} VerifyJob;
typedef struct {
   char *body;
   size_t len;
   guint total;
   guint64 generation;
   char provider[16];
   bool verified;
} VerifyResult;
static void free_chunk(gpointer v) { if (v) g_bytes_unref(v); }
static void reset(Catalog *c) {
   if (c->timer) rrclient_core_source_cancel(&c->timer);
   c->timer=0;
   if (c->chunks) g_ptr_array_unref(c->chunks);
   c->chunks=NULL;
   c->connection=NULL;c->total=0;c->received=0;c->page=0;c->retries=0;
   c->digest[0]=0;c->token[0]=0;c->generation=0;
}
static gboolean apply(gpointer data) {
   VerifyResult *r=data;
   if (r->verified && receiver_directory_import_snapshot(r->body,r->len,r->provider))
      Log(LOG_INFO,"receiver.directory","Applied verified shared %s SDR catalog (%u chunks, generation %llu)",
          r->provider,r->total,(unsigned long long)r->generation);
   else Log(LOG_WARN,"receiver.directory","Rejected incomplete or invalid shared %s SDR catalog",r->provider);
   g_free(r->body);g_free(r);
   return G_SOURCE_REMOVE;
}
static gpointer verify(gpointer data) {
   VerifyJob *job=data;
   GString *data_str=g_string_sized_new(MIN(MAX_BYTES,(size_t)job->total*CHUNK));
   bool okay=true;
   for (guint i=0;i<job->total;++i) {
      GBytes *part=g_ptr_array_index(job->chunks,i);
      gsize count=0;
      const void *bytes=part?g_bytes_get_data(part,&count):NULL;
      if (!bytes || count>MAX_BYTES-data_str->len) {okay=false;break;}
      g_string_append_len(data_str,bytes,count);
   }
   char *hash=okay?g_compute_checksum_for_string(G_CHECKSUM_SHA256,data_str->str,data_str->len):NULL;
   VerifyResult *result=g_new0(VerifyResult,1);
   result->verified=hash && !strcmp(hash,job->digest);
   result->body=g_string_free(data_str,FALSE);
   result->len=strlen(result->body);
   result->total=job->total;
   result->generation=job->generation;
   g_strlcpy(result->provider,job->provider,sizeof(result->provider));
   /* Do not let g_main_context_invoke() run apply() immediately on the
    * verification worker if it happens to acquire an idle core context.
    * SQLite directory state belongs to the client core thread. */
   GSource *idle=g_idle_source_new();
   g_source_set_callback(idle,apply,result,NULL);
   g_source_attach(idle,job->context);
   g_source_unref(idle);
   g_main_context_unref(job->context);
   g_ptr_array_unref(job->chunks);
   g_free(hash);g_free(job);
   return NULL;
}
static bool catalog_send_request(Catalog *c,rrconn_t *conn,const char *cmd,guint page) {
   if (!conn || !conn->is_ws || !conn->authenticated) return false;
   dict *d=dict_new();
   if (!d) return false;
   dict_add(d,"msg.type","receiver-directory");
   dict_add(d,"directory.cmd",cmd);
   dict_add(d,"directory.provider",c->id);
   dict_add(d,"directory.request",c->token);
   if (!strcmp(cmd,"list")) dict_add_uint(d,"directory.page",page);
   bool sent=ws_send_dict(NULL,conn,d,WEBSOCKET_OP_TEXT);
   Log(sent ? LOG_INFO : LOG_WARN,"receiver.catalog","Directory request: provider=%s command=%s page=%u result=%s",c->id,cmd,page,sent?"sent":"send failed");
   dict_free(d);
   return sent;
}
static gboolean expired(gpointer user);
static void arm(Catalog *c) {
   if (c->timer) rrclient_core_source_cancel(&c->timer);
   GSource *timeout=g_timeout_source_new_seconds(3);
   g_source_set_callback(timeout,expired,c,NULL);
   c->timer=g_source_attach(timeout,rrclient_core_context());
   g_source_unref(timeout);
}
static gboolean expired(gpointer user) {
   Catalog *c=user;
   c->timer=0;
   if (!c->connection) return G_SOURCE_REMOVE;
   if (++c->retries<=5 && catalog_send_request(c,c->connection,"list",c->page)) {
      arm(c);
      return G_SOURCE_REMOVE;
   }
   Log(LOG_WARN,"receiver.directory","Server %s catalog unavailable; using cached receivers",c->id);
   reset(c);
   return G_SOURCE_REMOVE;
}
static bool request_one(Catalog *c,rrconn_t *conn,bool force) {
   reset(c);
   c->connection=conn;
   snprintf(c->token,sizeof(c->token),"%s-%u",c->id,++c->serial);
   if (force && !catalog_send_request(c,conn,"refresh",0)) {reset(c);return false;}
   if (!catalog_send_request(c,conn,"list",0)) {reset(c);return false;}
   arm(c);
   return true;
}
bool rrclient_public_catalog_request(bool force) {
   rrconn_t *conn=rrclient_receiver_catalog_connection();
   if (!conn || !conn->is_ws || !conn->authenticated) return false;
   bool any=false;
   for (guint i=0;i<G_N_ELEMENTS(catalogs);++i)
      any=request_one(&catalogs[i],conn,force)||any;
   return any;
}
static void received(const char *event,const char *data,rrconn_t *conn,void *unused) {
   (void)event;(void)unused;
   if (!data) return;
   dict *d=json2dict(data);
   if (!d) return;
   const char *provider=dict_get(d,"directory.provider","");
   Catalog *c=NULL;
   for (guint i=0;i<G_N_ELEMENTS(catalogs);++i)
      if (!strcmp(catalogs[i].id,provider)) {c=&catalogs[i];break;}
   if (!c || c->connection!=conn || strcmp(c->token,dict_get(d,"directory.request",""))) goto done;
   const char *cmd=dict_get(d,"directory.cmd","");
   if (!strcmp(cmd,"denied")) {
      Log(LOG_WARN,"receiver.directory","Server refused %s directory refresh: %s",
          c->id,dict_get(d,"directory.error","permission denied"));
   } else if (!strcmp(cmd,"status")) {
      const char *hash=dict_get(d,"directory.digest","");
      const gboolean cached=strlen(hash)==64;
      const gboolean fetching=dict_get_bool(d,"directory.fetching",false);
      Log(cached ? LOG_INFO : LOG_WARN,"receiver.catalog",
          "Cluster provider=%s cached=%s fetching=%s generation=%llu last_http=%lld next_refresh=%lld",
          c->id,cached?"yes":"no",fetching?"yes":"no",
          (unsigned long long)dict_get_ullong(d,"directory.generation",0),
          (long long)dict_get_llong(d,"directory.last-http",0),
          (long long)dict_get_llong(d,"directory.next-refresh",0));
      if (strlen(hash)==64 && !c->total) {
         g_strlcpy(c->digest,hash,sizeof(c->digest));
         c->generation=dict_get_ullong(d,"directory.generation",0);
      }
   } else if (!strcmp(cmd,"chunk")) {
      const char *hash=dict_get(d,"directory.digest","");
      const char *encoded=dict_get(d,"directory.data","");
      guint total=dict_get_uint(d,"directory.total",0);
      guint seq=dict_get_uint(d,"directory.sequence",G_MAXUINT);
      guint64 generation=dict_get_ullong(d,"directory.generation",0);
      if (strcmp(dict_get(d,"directory.encoding",""),"base64") ||
          strlen(hash)!=64 || !total || total>1024 || seq>=total ||
          strlen(encoded)>4*((CHUNK+2)/3)+4 ||
          (c->total && (c->total!=total || c->generation!=generation)) ||
          (c->digest[0] && strcmp(c->digest,hash))) goto done;
      if (!c->chunks) {
         c->chunks=g_ptr_array_new_with_free_func(free_chunk);
         g_ptr_array_set_size(c->chunks,total);
         c->total=total;c->generation=generation;
         g_strlcpy(c->digest,hash,sizeof(c->digest));
      }
      if (g_ptr_array_index(c->chunks,seq)) goto done;
      gsize bytes=0;guchar *chunk=g_base64_decode(encoded,&bytes);
      if (!chunk || !bytes || bytes>CHUNK || (size_t)c->received*CHUNK+bytes>MAX_BYTES) {
         g_free(chunk);goto done;
      }
      g_ptr_array_index(c->chunks,seq)=g_bytes_new_take(chunk,bytes);
      ++c->received;
      c->retries=0;
      if (c->timer) rrclient_core_source_cancel(&c->timer);
      c->timer=0;
      if (c->received==c->total) {
         VerifyJob *job=g_new0(VerifyJob,1);
         job->chunks=c->chunks;c->chunks=NULL;
         job->total=c->total;job->generation=c->generation;
         g_strlcpy(job->digest,c->digest,sizeof(job->digest));
         g_strlcpy(job->provider,c->id,sizeof(job->provider));
         job->context=g_main_context_ref(rrclient_core_context());
         reset(c);
         GThread *worker=g_thread_try_new("rr-catalog-verify",verify,job,NULL);
         if (worker) g_thread_unref(worker);
         else verify(job);
      } else if (c->received%8==0) {
         c->page=c->received/8;
         if (catalog_send_request(c,conn,"list",c->page)) arm(c);
      } else arm(c);
   }
done:
   dict_free(d);
}
static void disconnected(const char *event,const char *data,rrconn_t *conn,void *unused) {
   (void)event;(void)data;(void)unused;
   for (guint i=0;i<G_N_ELEMENTS(catalogs);++i)
      if (catalogs[i].connection==conn) reset(&catalogs[i]);
}
void rrclient_public_catalog_init(void) {
   if (token) return;
   token=event_on_token("ws.msg.receiver-directory",received,NULL);
   event_on("disconnected",disconnected,NULL);
}
void rrclient_public_catalog_shutdown(void) {
   for (guint i=0;i<G_N_ELEMENTS(catalogs);++i) reset(&catalogs[i]);
   if (token) {event_off_token(token);token=0;}
}
