// SPDX-License-Identifier: GPL-2.0-only
/* Shared server-side cache for public FM-DX, UberSDR and SDR List feeds.
 * One bounded HTTPS fetch per source/TTL, never one per client or receiver.
 * Authenticated clients receive SHA256 verified, paged schema-1 snapshots.
 * This is catalog metadata, not an active SDR/room inventory. */
#include <glib.h>
#include <glib/gstdio.h>
#include <sqlite3.h>
#include <curl/curl.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <math.h>
#include <librustyaxe/core.h>
#include <librustyaxe/json.h>
#include <librrprotocol/rrprotocol.h>
#include <librrprotocol/server.events.h>
#include <rrclient/directory.sources.edit.h>
#include <rrserver/receiver.public.h>

#define MAX_BODY (8u * 1024u * 1024u)
#define CHUNK 12000u
#define TTL (24 * 3600)
#define RETRY (3600)
typedef struct {
   const char *provider, *default_url;
   char *source, *payload;
   char digest[65];
   time_t fetched, next, last_attempt;
   guint64 generation;
   long http;
   CURLcode curl;
   struct {
      GThread *thread;
      gint done;
      char *url, *bytes;
      size_t size;
      long http;
      CURLcode result;
   } job;
} PublicSource;
static PublicSource sources[] = {
   {.provider="fmdx", .default_url="https://servers.fmdx.org/api/"},
   {.provider="ubersdr", .default_url="https://instances.ubersdr.org/api/instances"},
   {.provider="sdrlist", .default_url="https://sdr-list.xyz/api/v1/receivers"},
   {.provider="receiverbook", .default_url="https://www.receiverbook.de/map?type=openwebrx"},
   {.provider="sdrx", .default_url="https://sdrx.io/stations.json"},
   {.provider="cqdx", .default_url="https://cqdx.io/api/v1/receivers/kiwisdr"},
   {.provider="rbkiwi", .default_url="https://www.receiverbook.de/map?type=kiwisdr"}
};
static sqlite3 *db;
static char *cache_path;

static bool source_allowed(const char *url) {
   if (!url || !g_str_has_prefix(url,"https://")) return false;
   GUri *uri = g_uri_parse(url,G_URI_FLAGS_NONE,NULL);
   if (!uri) return false;
   const char *host = g_uri_get_host(uri);
   bool okay = host && *host && !g_uri_get_userinfo(uri) && !g_uri_get_fragment(uri) &&
      !g_str_has_suffix(host,".kiwisdr.com") && strcmp(host,"kiwisdr.com");
   g_uri_unref(uri);
   return okay;
}
static bool receiver_url(const char *url) {
   if (!url || strlen(url)>511) return false;
   GUri *uri=g_uri_parse(url,G_URI_FLAGS_NONE,NULL);
   if (!uri) return false;
   const char *host=g_uri_get_host(uri),*scheme=g_uri_get_scheme(uri),*path=g_uri_get_path(uri);
   bool okay=host && *host && strlen(host)<=253 &&
      strspn(host,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-")==strlen(host) &&
      scheme && (!strcmp(scheme,"http") || !strcmp(scheme,"https")) &&
      !g_uri_get_userinfo(uri) && !g_uri_get_fragment(uri) && !g_uri_get_query(uri) &&
      (!path || !*path || !strcmp(path,"/"));
   g_uri_unref(uri);
   return okay;
}
static const char *field(dict *d,const char *prefix,const char *name,const char *fallback) {
   char key[128];
   g_snprintf(key,sizeof(key),"%s.%s",prefix,name);
   return dict_get(d,key,fallback);
}
static long long number(dict *d,const char *prefix,const char *name,long long fallback) {
   char key[128];
   g_snprintf(key,sizeof(key),"%s.%s",prefix,name);
   return dict_get_llong(d,key,fallback);
}
static bool present(dict *d,const char *prefix,const char *name) {
   char key[128];
   g_snprintf(key,sizeof(key),"%s.%s",prefix,name);
   return dict_get_type(d,key)!=VAL_END;
}
/* Receiverbook's open-source map.ejs embeds a single JSON array of the
 * online entries. One daily map request retrieves the whole list without
 * crawling pages or contacting any receiver. Reject unexpected HTML safely.
 * See github.com/jketterl/receiverbook/views/map.ejs. */
static char *receiverbook_json(const char *html) {
   const char *mark=strstr(html,"var receivers = ");
   if (!mark) return NULL;
   const char *p=mark+strlen("var receivers = ");
   while (g_ascii_isspace(*p)) ++p;
   if (*p!='[') return NULL;
   const char *start=p;
   unsigned depth=0;
   bool quoted=false,escape=false;
   for (;*p;++p) {
      if (quoted) {
         if (escape) escape=false;
         else if (*p=='\\') escape=true;
         else if (*p=='"') quoted=false;
      } else if (*p=='"') quoted=true;
      else if (*p=='[' || *p=='{') ++depth;
      else if (*p==']' || *p=='}') {
         if (!depth) return NULL;
         if (--depth==0) return g_strdup_printf("{\"items\":%.*s}",(int)(p+1-start),start);
      }
   }
   return NULL;
}
/* json_escape() includes surrounding JSON quotes. The legacy registry
 * formatters already supply those quotes around each %s placeholder.
 * Remove just the wrapper, keeping the JSON-escaped inner bytes. */
static char *directory_json_fragment(const char *value) {
   char *quoted = json_escape(value);
   if (!quoted) return NULL;
   size_t len = strlen(quoted);
   if (len < 2 || quoted[0] != '"' || quoted[len - 1] != '"') {
      free(quoted);
      return NULL;
   }
   memmove(quoted, quoted + 1, len - 2);
   quoted[len - 2] = '\0';
   return quoted;
}

static char *normalize_receiverbook(const char *html, bool kiwi) {
   char *json=receiverbook_json(html);
   if (!json) return NULL;
   dict *d=json2dict(json);
   g_free(json);
   if (!d || (!present(d,"items[0]","url") &&
              !present(d,"items[0].receivers[0]","url"))) {
      if (d) dict_free(d);
      return NULL;
   }
   GString *out=g_string_new(kiwi ? "{\"schema\":1,\"provider\":\"rbkiwi\",\"receivers\":[" : "{\"schema\":1,\"provider\":\"receiverbook\",\"receivers\":[");
   unsigned added=0;
   for (unsigned i=0;i<10000 && out->len<MAX_BODY;++i) {
      char base[48];
      g_snprintf(base,sizeof(base),"items[%u]",i);
      if (!present(d,base,"url") && !present(d,base,"receivers[0].url")) break;
      bool grouped=present(d,base,"receivers[0].url");
      const char *station=field(d,base,"label","OpenWebRX");
      for (unsigned j=0;j<(grouped?128u:1u);++j) {
         char prefix[96];
         if (grouped) g_snprintf(prefix,sizeof(prefix),"%s.receivers[%u]",base,j);
         else g_strlcpy(prefix,base,sizeof(prefix));
         if (!present(d,prefix,"url")) break;
         const char *url=field(d,prefix,"url","");
         if (!receiver_url(url)) continue;
         const char *label=field(d,prefix,"label",station);
         const char *version=field(d,prefix,"version","");
         if (strlen(label)>512 || strlen(version)>128) continue;
         char *u=directory_json_fragment(url),*n=directory_json_fragment(label),*v=directory_json_fragment(version);
         if (u && n && v) {
            g_string_append_printf(out,
               "%s{\"url\":\"%s\",\"driver\":\"%s\","
               "\"name\":\"%s\",\"description\":\"%s %s\","
               "\"ext_api\":1,\"offline\":false}",added?",":"",u,kiwi?"kiwi":"openwebrx",n,kiwi?"KiwiSDR":"OpenWebRX",v);
            ++added;
         }
         free(u);free(n);free(v);
      }
   }
   dict_free(d);
   g_string_append(out,"]}");
   if (!added || out->len>MAX_BODY) {g_string_free(out,TRUE);return NULL;}
   return g_string_free(out,FALSE);
}
/* CQDX's documented v1 envelope (https://cqdx.io/api/docs) republishes
 * the KiwiSDR public list every six hours.  Its user counts are snapshots.
 * Attribution is preserved in the provider, and duplicates merge by URL.
 * Do not query individual Kiwi stations or the protected origin directory. */
static char *normalize_cqdx(const char *raw) {
   dict *d=json2dict(raw);
   if (!d) return NULL;
   if (strcmp(dict_get(d,"source",""),"kiwisdr.com/public") ||
       dict_get_type(d,"updatedAt")==VAL_END ||
       !present(d,"receivers[0]","url")) {dict_free(d);return NULL;}
   long long updated= dict_get_llong(d,"updatedAt",0);
   if (updated<=0) {dict_free(d);return NULL;}
   GDateTime *asof_time=g_date_time_new_from_unix_utc(updated);
   char *asof=asof_time?g_date_time_format(asof_time,"%Y-%m-%d UTC"):NULL;
   if (asof_time)g_date_time_unref(asof_time);
   if (!asof) {dict_free(d);return NULL;}
   GString *out=g_string_new("{\"schema\":1,\"provider\":\"cqdx\",\"receivers\":[");
   unsigned added=0;
   for (unsigned i=0;i<10000 && out->len<MAX_BODY;i++) {
      char prefix[48];g_snprintf(prefix,sizeof(prefix),"receivers[%u]",i);
      if (!present(d,prefix,"url")) break;
      const char *url=field(d,prefix,"url","");
      const char *name=field(d,prefix,"name","");
      if (!receiver_url(url) || strlen(name)>512 || !*name) continue;
      long long low=number(d,prefix,"loKhz",-1),high=number(d,prefix,"hiKhz",-1);
      if (low<0 || high<=low || high>10000000) continue;
      double lat=0.,lon=0.;
      char key[80];
      g_snprintf(key,sizeof(key),"%s.lat",prefix);
      lat=dict_get_double(d,key,0.);
      g_snprintf(key,sizeof(key),"%s.lon",prefix);
      lon=dict_get_double(d,key,0.);
      if (!isfinite(lat)||!isfinite(lon)||lat < -90||lat > 90||lon < -180||lon > 180)continue;
      char *u=directory_json_fragment(url),*n=directory_json_fragment(name);
      if (u&&n) {
         g_string_append_printf(out,
            "%s{\"url\":\"%s\",\"name\":\"%s\",\"driver\":\"kiwi\","
            "\"description\":\"CQDX (cqdx.io) listing as of %s\","
            "\"bands\":[%lld,%lld],\"lat\":%.4f,\"lon\":%.4f,"
            "\"users\":%lld,\"users_max\":%lld,\"ext_api\":1,\"offline\":false}",
            added?",":"",u,n,asof,low*1000,high*1000,lat,lon,
            MAX(0,number(d,prefix,"users",0)),MAX(0,number(d,prefix,"usersMax",0)));
         added++;
      }
      free(u);free(n);
   }
   dict_free(d);g_free(asof);g_string_append(out,"]}");
   if (!added||out->len>MAX_BODY){g_string_free(out,TRUE);return NULL;}
   return g_string_free(out,FALSE);
}
/* Experimental SDRx.io listing. Accept only explicit supported protocols
 * and public endpoints; a broken/unavailable feed never replaces cache. */
static char *normalize_sdrx(const char *raw) {
   const char *p=raw;
   while (g_ascii_isspace(*p)) ++p;
   char *wrapped=*p=='['?g_strdup_printf("{\"stations\":%s}",p):g_strdup(p);
   dict *d=json2dict(wrapped);
   g_free(wrapped);
   if (!d) return NULL;
   if (!present(d,"stations[0]","url") && !present(d,"stations[0]","host") &&
       !present(d,"stations[0]","hostname")) {
      dict_free(d);return NULL;
   }
   GString *out=g_string_new("{\"schema\":1,\"provider\":\"sdrx\",\"receivers\":[");
   unsigned added=0;
   for (unsigned i=0;i<10000 && out->len<MAX_BODY;i++) {
      char prefix[64];
      g_snprintf(prefix,sizeof(prefix),"stations[%u]",i);
      if (!present(d,prefix,"url") && !present(d,prefix,"host") &&
          !present(d,prefix,"hostname")) break;
      const char *protocol=field(d,prefix,"protocol",field(d,prefix,"type",""));
      const char *driver=NULL;
      if (!g_ascii_strcasecmp(protocol,"rtl_tcp") || !g_ascii_strcasecmp(protocol,"rtl-tcp"))
         driver="rtl_tcp";
      else if (!g_ascii_strcasecmp(protocol,"spyserver")) driver="spyserver";
      else if (!g_ascii_strcasecmp(protocol,"openwebrx")) driver="openwebrx";
      if (!driver) continue;
      const char *url=field(d,prefix,"url","");
      char *constructed=NULL;
      if (!*url) {
         const char *host=field(d,prefix,"host",field(d,prefix,"hostname",""));
         long long port=number(d,prefix,"port",0);
         if (port<1 || port>65535 || strlen(host)>253 ||
             strspn(host,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-")!=strlen(host)) continue;
         constructed=g_strdup_printf("%s://%s:%lld",
            !strcmp(driver,"rtl_tcp")?"rtl_tcp":!strcmp(driver,"spyserver")?"spyserver":"http",host,port);
         url=constructed;
      }
      bool native=!strcmp(driver,"rtl_tcp") || !strcmp(driver,"spyserver");
      if (!(native?g_str_has_prefix(url,!strcmp(driver,"rtl_tcp")?"rtl_tcp://":"spyserver://"):
            receiver_url(url)) || strlen(url)>511) {
         g_free(constructed);continue;
      }
      const char *name=field(d,prefix,"name",field(d,prefix,"label","SDRx receiver"));
      if (strlen(name)>512) {g_free(constructed);continue;}
      char *u=directory_json_fragment(url),*n=directory_json_fragment(name);
      if (u && n) {
         g_string_append_printf(out,
            "%s{\"url\":\"%s\",\"driver\":\"%s\",\"name\":\"%s\","
            "\"description\":\"SDRx.io public listing\",\"ext_api\":%d}",
            added?",":"",u,driver,n,native?0:1);
         ++added;
      }
      free(u);free(n);g_free(constructed);
   }
   dict_free(d);
   g_string_append(out,"]}");
   if (!added || out->len>MAX_BODY) {g_string_free(out,TRUE);return NULL;}
   return g_string_free(out,FALSE);
}
static char *normalize(PublicSource *s,const char *raw) {
   if (!raw || strlen(raw)>MAX_BODY) return NULL;
   if (!strcmp(s->provider,"receiverbook")) return normalize_receiverbook(raw,false);
   if (!strcmp(s->provider,"rbkiwi")) return normalize_receiverbook(raw,true);
   if (!strcmp(s->provider,"cqdx")) return normalize_cqdx(raw);
   if (!strcmp(s->provider,"sdrx")) return normalize_sdrx(raw);
   bool list=!strcmp(s->provider,"sdrlist");
   bool fm=!strcmp(s->provider,"fmdx");
   char *wrapped=list ? g_strdup_printf("{\"items\":%s}",raw) : g_strdup(raw);
   dict *d=json2dict(wrapped);
   g_free(wrapped);
   if (!d) { Log(LOG_WARN, "receiver.public", "Directory normalization failed: provider=%s invalid JSON", s->provider); return NULL; }
   const char *root=list ? "items" : fm ? "dataset" : "instances";
   char first[128]; g_snprintf(first,sizeof(first),"%s[0].%s",root,list?"hostname":fm?"url":"host");
   if (dict_get_type(d,first)==VAL_END && !list && !fm) {
      g_snprintf(first,sizeof(first),"%s[0].public_url",root);
   }
   if (dict_get_type(d,first)==VAL_END) {
      Log(LOG_WARN, "receiver.public", "Directory normalization failed: provider=%s missing expected field %s (empty or changed upstream schema)", s->provider, first);
      dict_free(d);
      return NULL; /* Empty, malformed or unexpected feeds retain last good cache. */
   }
   GString *out=g_string_new(NULL);
   g_string_append_printf(out,"{\"schema\":1,\"provider\":\"%s\",\"receivers\":[",s->provider);
   unsigned added=0;
   for (unsigned i=0; i<10000; ++i) {
      char prefix[64];
      g_snprintf(prefix,sizeof(prefix),"%s[%u]",root,i);
      const char *identity=field(d,prefix,list?"hostname":fm?"url":"host","");
      const char *published=list?"hostname":fm?"url":"public_url";
      if (!present(d,prefix,published) && !present(d,prefix,"host")) break;
      if (fm && number(d,prefix,"status",0)!=1) continue;
      char *constructed=NULL;
      const char *url=field(d,prefix,fm?"url":list?"hostname":"public_url","");
      if (list) {
         const char *host=identity;
         long long port=number(d,prefix,"port",80);
         if (port<1 || port>65535 || strlen(host)>253 ||
             strspn(host,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-")!=strlen(host)) continue;
         constructed=g_strdup_printf("http://%s:%lld/",host,port);
         url=constructed;
      } else if (!*url) {
         const char *host=field(d,prefix,"host","");
         long long port=number(d,prefix,"port",0);
         bool secure=!strcmp(field(d,prefix,"tls","false"),"true");
         if (!*host || port<0 || port>65535 || strlen(host)>253 ||
             strspn(host,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-")!=strlen(host)) continue;
         constructed=port?g_strdup_printf("%s://%s:%lld",secure?"https":"http",host,port)
                         :g_strdup_printf("%s://%s",secure?"https":"http",host);
         url=constructed;
      }
      if (!receiver_url(url)) { g_free(constructed);continue; }
      const char *name=field(d,prefix,"name",fm?"FM-DX":list?"SDR":"UberSDR");
      const char *loc=field(d,prefix,list?"location_city":fm?"city":"location","");
      const char *country=field(d,prefix,list?"location_country":fm?"countryName":"country_code","");
      const char *desc=field(d,prefix,list?"software":fm?"tuner":"callsign","");
      const char *grid=list?field(d,prefix,"grid_locator",""):"";
      if (strlen(name)>512 || strlen(loc)>512 || strlen(country)>128 || strlen(desc)>512 || strlen(grid)>64) {
         g_free(constructed); continue;
      }
      char *u=directory_json_fragment(url),*n=directory_json_fragment(name),*l=directory_json_fragment(loc),
           *c=directory_json_fragment(country),*v=directory_json_fragment(desc),*g=directory_json_fragment(grid);
      if (u && n && l && c && v && g) {
         bool native_nova=list && !g_ascii_strncasecmp(desc,"NovaSDR",7);
         const char *driver=list?(native_nova?"novasdr":"sdrlist"):s->provider;
         const char *offline=(!fm && !list && !strcmp(field(d,prefix,"is_online","true"),"false"))?"true":"false";
         g_string_append_printf(out,
            "%s{\"url\":\"%s\",\"name\":\"%s\",\"driver\":\"%s\","
            "\"loc\":\"%s\",\"country\":\"%s\",\"description\":\"%s\",\"grid\":\"%s\","
            "\"ext_api\":%d,\"offline\":%s,\"users\":%lld,\"users_max\":%lld}",
            added?",":"",u,n,driver,l,c,v,g,list?(native_nova?1:0):1,offline,
            MAX(0,number(d,prefix,"users",0)),MAX(0,number(d,prefix,"max_users",0)));
         added++;
      }
      free(u);free(n);free(l);free(c);free(v);free(g);
      g_free(constructed);
      if (out->len>MAX_BODY) break;
   }
   dict_free(d);
   g_string_append(out,"]}");
   if (!added || out->len>MAX_BODY) { Log(LOG_WARN, "receiver.public", "Directory normalization failed: provider=%s accepted=%u bytes=%zu", s->provider, added, out->len); g_string_free(out,TRUE);return NULL; }
   return g_string_free(out,FALSE);
}
static bool valid_snapshot(const PublicSource *s,const char *json) {
   if (!json || strlen(json)>MAX_BODY) return false;
   dict *d=json2dict(json);
   if (!d) return false;
   bool valid=dict_get_llong(d,"schema",0)==1 &&
      !strcmp(dict_get(d,"provider",""),s->provider) &&
      strstr(json,"\"receivers\"")!=NULL;
   dict_free(d);
   return valid;
}
static void save(PublicSource *s) {
   sqlite3_stmt *stmt=NULL;
   if (sqlite3_prepare_v2(db,"INSERT INTO catalog(provider,source,payload,digest,generation,fetched,next)"
                           " VALUES(?,?,?,?,?,?,?) ON CONFLICT(provider) DO UPDATE SET "
                           "source=excluded.source,payload=excluded.payload,digest=excluded.digest,"
                           "generation=excluded.generation,fetched=excluded.fetched,next=excluded.next",
                           -1,&stmt,NULL)==SQLITE_OK) {
      sqlite3_bind_text(stmt,1,s->provider,-1,SQLITE_STATIC);
      sqlite3_bind_text(stmt,2,s->source?s->source:"",-1,SQLITE_TRANSIENT);
      sqlite3_bind_text(stmt,3,s->payload?s->payload:"",-1,SQLITE_TRANSIENT);
      sqlite3_bind_text(stmt,4,s->digest,-1,SQLITE_TRANSIENT);
      sqlite3_bind_int64(stmt,5,(sqlite3_int64)s->generation);
      sqlite3_bind_int64(stmt,6,s->fetched);
      sqlite3_bind_int64(stmt,7,s->next);
      if (sqlite3_step(stmt)!=SQLITE_DONE)
         Log(LOG_WARN,"receiver.public","Cannot persist %s SDR directory: %s",s->provider,sqlite3_errmsg(db));
   }
   sqlite3_finalize(stmt);
}
static size_t collect(char *ptr,size_t size,size_t count,void *user) {
   PublicSource *s=user;
   if (size && count>G_MAXSIZE/size) return 0;
   size_t n=size*count;
   if (n>MAX_BODY-s->job.size) return 0;
   s->job.bytes=g_realloc(s->job.bytes,s->job.size+n+1);
   memcpy(s->job.bytes+s->job.size,ptr,n);
   s->job.size+=n;
   s->job.bytes[s->job.size]=0;
   return n;
}
static gpointer fetch(gpointer user) {
   PublicSource *s=user;
   CURL *curl=curl_easy_init();
   if (curl) {
      curl_easy_setopt(curl,CURLOPT_URL,s->job.url);
      curl_easy_setopt(curl,CURLOPT_FOLLOWLOCATION,0L);
      curl_easy_setopt(curl,CURLOPT_PROXY,"");
      curl_easy_setopt(curl,CURLOPT_CONNECTTIMEOUT,8L);
      curl_easy_setopt(curl,CURLOPT_TIMEOUT,25L);
      curl_easy_setopt(curl,CURLOPT_NOSIGNAL,1L);
      curl_easy_setopt(curl,CURLOPT_ACCEPT_ENCODING,"");
      curl_easy_setopt(curl,CURLOPT_USERAGENT,"RustyRig Server SDR Catalog");
      curl_easy_setopt(curl,CURLOPT_WRITEFUNCTION,collect);
      curl_easy_setopt(curl,CURLOPT_WRITEDATA,s);
#if LIBCURL_VERSION_NUM >= 0x075500
      curl_easy_setopt(curl,CURLOPT_PROTOCOLS_STR,"https");
#else
      curl_easy_setopt(curl,CURLOPT_PROTOCOLS,CURLPROTO_HTTPS);
#endif
      s->job.result=curl_easy_perform(curl);
      curl_easy_getinfo(curl,CURLINFO_RESPONSE_CODE,&s->job.http);
      char *content_type = NULL;
      curl_easy_getinfo(curl,CURLINFO_CONTENT_TYPE,&content_type);
      Log(LOG_INFO,"receiver.public","Directory HTTP response: provider=%s HTTP=%ld bytes=%zu content-type=%.100s",s->provider,s->job.http,s->job.size,content_type?content_type:"(none)");
      curl_easy_cleanup(curl);
   } else s->job.result=CURLE_FAILED_INIT;
   if (s->job.result==CURLE_OK && s->job.http==200 && s->job.bytes) {
      /* Parse large upstream feeds off the real-time server event loop.
       * Only the finished, bounded schema-1 snapshot crosses threads. */
      char *converted=normalize(s,s->job.bytes);
      g_clear_pointer(&s->job.bytes,g_free);
      s->job.bytes=converted;
      s->job.size=converted?strlen(converted):0;
   }
   g_atomic_int_set(&s->job.done,1);
   return NULL;
}
/* Count entries in a validated normalized snapshot, not unique radios
 * across providers. URL deduplication happens downstream. */
static unsigned snapshot_entries(const char *json) {
   dict *d=json2dict(json);
   if (!d) return 0;
   unsigned count=0;
   for (; count<10000; ++count) {
      char key[64];
      g_snprintf(key,sizeof(key),"receivers[%u].url",count);
      if (dict_get_type(d,key)==VAL_END) break;
   }
   dict_free(d);
   return count;
}
static void collect_finished(PublicSource *s) {
   if (!s->job.thread || !g_atomic_int_get(&s->job.done)) return;
   g_thread_join(s->job.thread); s->job.thread=NULL;
   time_t now=time(NULL);
   s->last_attempt=now;s->http=s->job.http;s->curl=s->job.result;
   char *new_json=s->job.result==CURLE_OK && s->job.http==200 ?
      g_steal_pointer(&s->job.bytes) : NULL;
   if (new_json && valid_snapshot(s,new_json)) {
      g_free(s->payload);s->payload=new_json;
      g_free(s->source);s->source=g_strdup(s->job.url);
      char *hash=g_compute_checksum_for_string(G_CHECKSUM_SHA256,s->payload,-1);
      g_strlcpy(s->digest,hash?hash:"",sizeof(s->digest));g_free(hash);
      s->generation++;s->fetched=now;s->next=now+TTL;
      Log(LOG_INFO,"receiver.public","Directory fetch succeeded: provider=%s HTTP=200 generation=%llu entries=%u bytes=%zu next_refresh=%lld",s->provider,(unsigned long long)s->generation,snapshot_entries(s->payload),strlen(s->payload),(long long)s->next);
   } else {
      g_free(new_json);
      s->next=now+(!strcmp(s->provider,"sdrx")?TTL:RETRY);
      Log(LOG_WARN,"receiver.public","Directory fetch failed: provider=%s HTTP=%ld curl=%d (%s) cache=%s cached_entries=%u cache_age_sec=%lld%s",
          s->provider,s->job.http,s->job.result,curl_easy_strerror(s->job.result),
          s->payload?"retained":"absent",s->payload?snapshot_entries(s->payload):0,
          s->payload && s->fetched ? (long long)(now-s->fetched) : -1LL,
          s->job.result==CURLE_OK && s->job.http==200?" (invalid payload)":"");
   }
   save(s);
   g_clear_pointer(&s->job.url,g_free);
   g_clear_pointer(&s->job.bytes,g_free);
   s->job.size=0;
}
static void start_fetch(PublicSource *s,bool force) {
   if (!db || s->job.thread || (!force && time(NULL)<s->next)) return;
   g_autofree char *url=rr_directory_source_url(s->provider,s->default_url);
   if (!source_allowed(url)) { Log(LOG_WARN,"receiver.public","Directory fetch skipped: provider=%s disabled/invalid URL",s->provider); s->next=time(NULL)+RETRY;return; }
   static gsize ready;
   if (g_once_init_enter(&ready)) {
      CURLcode rc=curl_global_init(CURL_GLOBAL_DEFAULT);
      g_once_init_leave(&ready,rc==CURLE_OK?1:2);
   }
   if (ready!=1) { Log(LOG_WARN,"receiver.public","Directory fetch failed: provider=%s libcurl initialization failed",s->provider); s->next=time(NULL)+RETRY;return; }
   s->job.url=g_strdup(url);
   s->job.http=0;s->job.result=CURLE_FAILED_INIT;
   g_atomic_int_set(&s->job.done,0);
   Log(LOG_INFO,"receiver.public","Directory fetch start: provider=%s forced=%s",s->provider,force?"yes":"no");
   s->job.thread=g_thread_try_new("rr-public-sdr-catalog",fetch,s,NULL);
   if (!s->job.thread) {Log(LOG_WARN,"receiver.public","Directory fetch failed: provider=%s unable to start worker",s->provider);g_clear_pointer(&s->job.url,g_free);s->next=time(NULL)+RETRY;}
}
static void send_status(PublicSource *s,rrconn_t *client,const char *nonce,const char *cmd) {
   dict *d=dict_new();
   if (!d) return;
   dict_add(d,"msg.type","receiver-directory");
   dict_add(d,"directory.cmd",cmd);
   dict_add(d,"directory.provider",s->provider);
   dict_add(d,"directory.request",nonce);
   dict_add(d,"directory.digest",s->digest);
   dict_add(d,"directory.source",s->source?s->source:"");
   dict_add_ullong(d,"directory.generation",s->generation);
   dict_add_llong(d,"directory.fetched",s->fetched);
   dict_add_llong(d,"directory.published",s->fetched);
   dict_add_llong(d,"directory.published-age",s->fetched?time(NULL)-s->fetched:0);
   dict_add_llong(d,"directory.last-attempt",s->last_attempt);
   dict_add_llong(d,"directory.last-http",s->http);
   dict_add_llong(d,"directory.last-curl",s->curl);
   dict_add_llong(d,"directory.next-refresh",s->next);
   dict_add_bool(d,"directory.fetching",s->job.thread!=NULL);
   ws_send_dict(NULL,client,d,WEBSOCKET_OP_TEXT);
   dict_free(d);
}
static void on_request(const char *event,const void *data,size_t length,rrconn_t *client,void *user) {
   (void)event;(void)user;
   if (!client || !client->authenticated || length!=sizeof(rr_server_io_t)) return;
   rr_server_io_t *io=(rr_server_io_t *)data;
   if (strcmp(dict_get(io->message,"msg.type",""),"receiver-directory")) return;
   const char *provider=dict_get(io->message,"directory.provider","");
   PublicSource *s=NULL;
   for (guint i=0;i<G_N_ELEMENTS(sources);++i)
      if (!strcmp(provider,sources[i].provider)) {s=&sources[i];break;}
   if (!s) return;
   io->handled=true;io->result=true;
   const char *cmd=dict_get(io->message,"directory.cmd","");
   const char *nonce=dict_get(io->message,"directory.request","");
   if (strlen(nonce)>64) return;
   collect_finished(s);
   if (!strcmp(cmd,"status") || !strcmp(cmd,"list")) {
      start_fetch(s,false);
      send_status(s,client,nonce,"status");
      if (strcmp(cmd,"list") || !s->payload) return;
      size_t len=strlen(s->payload), chunks=(len+CHUNK-1)/CHUNK;
      if (!chunks || chunks>1024) return;
      unsigned page=dict_get_uint(io->message,"directory.page",0);
      if (page>127 || (size_t)page*8>=chunks) return;
      for (size_t i=(size_t)page*8;i<MIN((size_t)page*8+8,chunks);++i) {
         size_t offset=i*CHUNK;
         char *encoded=g_base64_encode((const guchar *)s->payload+offset,MIN(CHUNK,len-offset));
         dict *row=dict_new();
         if (!row) {g_free(encoded);break;}
         dict_add(row,"msg.type","receiver-directory");
         dict_add(row,"directory.cmd","chunk");
         dict_add(row,"directory.provider",s->provider);
         dict_add(row,"directory.request",nonce);
         dict_add(row,"directory.digest",s->digest);
         dict_add_ullong(row,"directory.generation",s->generation);
         dict_add_uint(row,"directory.sequence",(unsigned)i);
         dict_add_uint(row,"directory.total",(unsigned)chunks);
         dict_add_uint(row,"directory.page",page);
         dict_add(row,"directory.encoding","base64");
         dict_add(row,"directory.data",encoded);
         ws_send_dict(NULL,client,row,WEBSOCKET_OP_TEXT);
         dict_free(row);g_free(encoded);
      }
   } else if (!strcmp(cmd,"refresh")) {
      if (!client->user || !has_priv(client->user->uid,"owner|admin|kiwi.dir.refresh")) {
         dict *denied=dict_new();
         dict_add(denied,"msg.type","receiver-directory");
         dict_add(denied,"directory.cmd","denied");
         dict_add(denied,"directory.provider",s->provider);
         dict_add(denied,"directory.request",nonce);
         dict_add(denied,"directory.error","Owner, admin or kiwi.dir.refresh privilege required");
         ws_send_dict(NULL,client,denied,WEBSOCKET_OP_TEXT);
         dict_free(denied);
         return;
      }
      if (!s->job.thread && time(NULL)-s->last_attempt>=60) start_fetch(s,true);
      send_status(s,client,nonce,"status");
   }
}
static void on_poll(const char *event,const char *data,rrconn_t *client,void *user) {
   (void)event;(void)data;(void)client;(void)user;
   for (guint i=0;i<G_N_ELEMENTS(sources);++i) {
      PublicSource *s=&sources[i];
      collect_finished(s);
      start_fetch(s,false);
   }
}
bool rrserver_receiver_public_init(void) {
   cache_path=g_build_filename(g_get_user_cache_dir(),"rustyrig","server-public-sdrs.sqlite3",NULL);
   char *dir=g_path_get_dirname(cache_path);
   bool okay=!g_mkdir_with_parents(dir,0700) && sqlite3_open(cache_path,&db)==SQLITE_OK;
   g_free(dir);
   if (!okay) return false;
   g_chmod(cache_path,0600);
   if (sqlite3_exec(db,"CREATE TABLE IF NOT EXISTS catalog(provider TEXT PRIMARY KEY,"
          "source TEXT,payload TEXT,digest TEXT,generation INTEGER,fetched INTEGER,next INTEGER)",
          NULL,NULL,NULL)!=SQLITE_OK) return false;
   sqlite3_stmt *stmt=NULL;
   for (guint i=0;i<G_N_ELEMENTS(sources);++i) {
      PublicSource *s=&sources[i];
      if (sqlite3_prepare_v2(db,"SELECT source,payload,digest,generation,fetched,next FROM catalog WHERE provider=?",
            -1,&stmt,NULL)!=SQLITE_OK) continue;
      sqlite3_bind_text(stmt,1,s->provider,-1,SQLITE_STATIC);
      if (sqlite3_step(stmt)==SQLITE_ROW) {
         s->source=g_strdup((const char *)sqlite3_column_text(stmt,0));
         s->payload=g_strdup((const char *)sqlite3_column_text(stmt,1));
         s->generation=sqlite3_column_int64(stmt,3);
         s->fetched=sqlite3_column_int64(stmt,4);
         s->next=sqlite3_column_int64(stmt,5);
         char *sum=s->payload?g_compute_checksum_for_string(G_CHECKSUM_SHA256,s->payload,-1):NULL;
         if (!sum || !valid_snapshot(s,s->payload) ||
             g_strcmp0(sum,(const char *)sqlite3_column_text(stmt,2))) {
            g_clear_pointer(&s->payload,g_free);s->next=0;
         } else g_strlcpy(s->digest,sum,sizeof(s->digest));
         g_free(sum);
      }
      sqlite3_finalize(stmt);stmt=NULL;
      g_autofree char *configured=rr_directory_source_url(s->provider,s->default_url);
      if (g_strcmp0(s->source,configured)) s->next=0;
      Log(LOG_INFO,"receiver.public","%s cached generation %llu; next upstream check %lld",
          s->provider,(unsigned long long)s->generation,(long long)s->next);
   }
   event_on_binary(RR_SERVER_ROUTE_EVENT,on_request,NULL);
   event_on("server.poll",on_poll,NULL);
   return true;
}
void rrserver_receiver_public_shutdown(void) {
   for (guint i=0;i<G_N_ELEMENTS(sources);++i) {
      PublicSource *s=&sources[i];
      if (s->job.thread) g_thread_join(s->job.thread);
      s->job.thread=NULL;
      g_free(s->job.url);g_free(s->job.bytes);
      g_clear_pointer(&s->source,g_free);
      g_clear_pointer(&s->payload,g_free);
   }
   if (db) {sqlite3_close(db);db=NULL;}
   g_clear_pointer(&cache_path,g_free);
}
