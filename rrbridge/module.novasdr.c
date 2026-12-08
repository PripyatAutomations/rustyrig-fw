// SPDX-License-Identifier: GPL-2.0-only
/* NovaSDR/PhantomSDR+ native receive-only audio bridge.
 * NovaSDR /audio: JSON receiver settings, then NSDA v2 framed mono audio.
 * Supports bundled IMA ADPCM and optional libopus.so.0 via dlopen.
 * No browser, browser runtime, audio subprocess or TX interface required. */
#include <librrprotocol/bridge.sdr.h>
#include <librrprotocol/bridge.media.h>
#include <librustyaxe/core.h>
#include <librustyaxe/module.h>
#include <librustyaxe/transport.wss.h>
#include <librustyaxe/transport.h>
#include <librustyaxe/json.h>
#include <stdint.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdbool.h>
#include <dlfcn.h>

#define NS_MAX_FRAME (128u * 1024u)
#define NS_MAX_RATE 48000u
#define NS_MAX_RETRIES 5u
typedef struct {
   rrp_sdr_host_t host;
   rr_transport_t *ws;
   char url[640];
   char mode[16];
   bool started, online, stopping, configured, failed, socket_open, reconnect_requested, retry_exhausted;
   unsigned attempts, sample_rate;
   uint64_t retry, deadline, last_audio, hz, wanted_hz, request;
   char transport_error[192];
   int64_t base_hz, bandwidth;
   int bins, audio_max_fft;
   void *opus_library, *opus_decoder;
   void *(*opus_create)(int,int,int *);
   int (*opus_decode)(void *,const unsigned char *,int,short *,int,int);
   void (*opus_destroy)(void *);
} nova;
static uint16_t le16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static int16_t sle16(const uint8_t *p) { return (int16_t)le16(p); }
static void status(nova *r, const char *message) {
   if (r->host.status) r->host.status(r->host.user, message);
}
static const char *setting(nova *r, const char *key) {
   return r->host.setting ? r->host.setting(r->host.user, key) : NULL;
}
static void fail(nova *r, const char *reason) {
   if (!r->failed) {
      status(r, reason);
      /* Surface the same transport failure in directory dialogs and logs.
       * rrbridge's local host forwards this bounded metadata unchanged. */
      if (r->host.metadata) {
         char detail[240];
         snprintf(detail,sizeof(detail),"%.230s",reason?reason:"NovaSDR connection failed");
         r->host.metadata(r->host.user,"connection.failure",detail);
      }
   }
   r->failed = true;
   if (r->online && r->host.state) r->host.state(r->host.user, false, 0, NULL);
   r->online = false;
   if (r->request && r->host.complete) r->host.complete(r->host.user, r->request, false);
   r->request = 0;
}
static void opus_close(nova *r) {
   if (r->opus_decoder && r->opus_destroy) r->opus_destroy(r->opus_decoder);
   r->opus_decoder = NULL;
   if (r->opus_library) dlclose(r->opus_library);
   r->opus_library = NULL;
   r->opus_create = NULL; r->opus_decode = NULL; r->opus_destroy = NULL;
}
static bool opus_open(nova *r) {
   if (r->opus_decoder) return true;
   r->opus_library = dlopen("libopus.so.0", RTLD_NOW | RTLD_LOCAL);
   if (!r->opus_library) {
      status(r, "NovaSDR Opus stream requires libopus0; install it or use an ADPCM receiver");
      return false;
   }
   *(void **)(&r->opus_create) = dlsym(r->opus_library, "opus_decoder_create");
   *(void **)(&r->opus_decode) = dlsym(r->opus_library, "opus_decode");
   *(void **)(&r->opus_destroy) = dlsym(r->opus_library, "opus_decoder_destroy");
   if (!r->opus_create || !r->opus_decode || !r->opus_destroy) {
      opus_close(r);
      return false;
   }
   int err = -1;
   r->opus_decoder = r->opus_create((int)r->sample_rate, 1, &err);
   if (!r->opus_decoder || err) { opus_close(r); return false; }
   return true;
}
static const int steps[89] = {
   7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,
   80,88,97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,
   449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,
   1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,
   6484,7132,7845,8630,9493,10442,11487,12635,13899,15289,16818,18500,
   20350,22385,24623,27086,29794,32767
};
static const int index_changes[16] = {-1,-1,-1,-1,2,4,6,8,-1,-1,-1,-1,2,4,6,8};
static size_t adpcm_decode(const uint8_t *in, size_t len, int16_t *out, size_t capacity) {
   if (len < 6) return 0;
   int predictor = sle16(in), index = in[2];
   size_t samples = le16(in + 4);
   if (!samples || samples > capacity || index > 88 || (samples - 1 + 1) / 2 > len - 6) return 0;
   out[0] = (int16_t)predictor;
   for (size_t i = 1; i < samples; i++) {
      unsigned nib = (in[6 + (i - 1) / 2] >> (((i - 1) & 1u) * 4u)) & 15u;
      int step = steps[index];
      int diff = (step >> 3) + ((nib & 1u) ? step >> 2 : 0)
                            + ((nib & 2u) ? step >> 1 : 0)
                            + ((nib & 4u) ? step : 0);
      predictor += (nib & 8u) ? -diff : diff;
      if (predictor < -32768) predictor = -32768;
      if (predictor > 32767) predictor = 32767;
      index += index_changes[nib];
      if (index < 0) index = 0;
      if (index > 88) index = 88;
      out[i] = (int16_t)predictor;
   }
   return samples;
}
static bool send_json(nova *r, const char *message) {
   return r->ws && rr_transport_state(r->ws) == RR_TRANSPORT_OPEN &&
      rr_transport_queued_bytes(r->ws) < 65536 &&
      rr_transport_send_message(r->ws, message, strlen(message)) == RR_TRANSPORT_OK;
}
static bool mode_supported(const char *mode) {
   return mode && (!strcasecmp(mode,"USB") || !strcasecmp(mode,"LSB") ||
                   !strcasecmp(mode,"AM") || !strcasecmp(mode,"FM") ||
                   !strcasecmp(mode,"SAM") || !strcasecmp(mode,"FMC"));
}
static bool tune(nova *r, uint64_t hz, const char *mode) {
   if (!r->configured || !r->bins || r->bandwidth <= 0 || !mode_supported(mode) ||
       hz < (uint64_t)(r->base_hz < 0 ? 0 : r->base_hz) ||
       (double)hz >= (double)r->base_hz + (double)r->bandwidth) return false;
   double bin = ((double)hz - r->base_hz) * r->bins / r->bandwidth;
   double per_hz = (double)r->bins / r->bandwidth;
   int m = (int)llround(bin);
   int l = m + (int)llround((!strcasecmp(mode,"LSB") ? -2700. : 100.) * per_hz);
   int right = m + (int)llround((!strcasecmp(mode,"LSB") ? -100. : 2700.) * per_hz);
   if (!strcasecmp(mode, "AM") || !strcasecmp(mode, "SAM")) {
      l = m - (int)llround(4500. * per_hz);
      right = m + (int)llround(4500. * per_hz);
   }
   if (!strcasecmp(mode,"FM") || !strcasecmp(mode,"FMC")) {
      l = m - (int)llround(6000. * per_hz);
      right = m + (int)llround(6000. * per_hz);
   }
   if (l < 0 || right >= r->bins || l >= right) return false;
   if (r->audio_max_fft > 0 && right - l > r->audio_max_fft) return false;
   char json[160];
   snprintf(json, sizeof(json), "{\"cmd\":\"window\",\"l\":%d,\"r\":%d,\"m\":%.5f}", l,right,bin);
   if (!send_json(r, json)) return false;
   snprintf(json, sizeof(json), "{\"cmd\":\"demodulation\",\"demodulation\":\"%s\"}",mode);
   if (!send_json(r, json)) return false;
   r->hz = hz;
   snprintf(r->mode, sizeof(r->mode), "%s", mode);
   if (r->online && r->host.state) r->host.state(r->host.user,true,r->hz,r->mode);
   return true;
}
static void settings_message(nova *r, const uint8_t *data, size_t len) {
   if (len > 65536) return;
   char *text = malloc(len + 1);
   if (!text) return;
   memcpy(text,data,len); text[len] = 0;
   dict *d = json2dict(text);
   free(text);
   if (!d) return;
   int64_t base = dict_get_llong(d,"basefreq",0);
   int64_t bw = dict_get_llong(d,"total_bandwidth",0);
   int64_t bins = dict_get_llong(d,"fft_result_size",0);
   int64_t fft_max = dict_get_llong(d,"audio_max_fft",0);
   int64_t rate = dict_get_llong(d,"audio_max_sps",12000);
   if (bw > 0 && bins >= 128 && bins <= 262144 &&
       rate >= 8000 && rate <= NS_MAX_RATE &&
       (rate==8000 || rate==12000 || rate==16000 || rate==24000 || rate==48000)) {
      if (r->sample_rate != (unsigned)rate) opus_close(r);
      r->base_hz=base; r->bandwidth=bw; r->bins=(int)bins;
      r->audio_max_fft = fft_max > 0 && fft_max < 262144 ? (int)fft_max : 0;
      r->sample_rate=(unsigned)rate;
      r->configured=true;
      uint64_t initial = r->wanted_hz ? r->wanted_hz : (uint64_t)dict_get_llong(d,"defaults.frequency",0);
      const char *mode = *r->mode ? r->mode : dict_get(d,"defaults.modulation","USB");
      if (initial && !tune(r,initial,mode))
         status(r,"NovaSDR configured, but initial frequency is outside receiver's advertised bandwidth");
      else
         status(r,"NovaSDR audio socket configured; awaiting encoded PCM");
   } else {
      fail(r,"NovaSDR sent invalid sample rate or receiver frequency metadata");
   }
   dict_free(d);
}
/* Native Opus frames can represent up to 120 ms at 48 kHz (5760
 * samples), while rrbridge's PCM IPC only accepts bounded chunks. */
static void novasdr_pcm_emit(nova *r, const int16_t *pcm, size_t count) {
   if (!r->host.audio_pcm16 || !r->sample_rate) return;
   for (size_t offset=0; offset<count; ) {
      size_t n=count-offset;
      if (n>RRP_BRIDGE_MEDIA_SAMPLES) n=RRP_BRIDGE_MEDIA_SAMPLES;
      r->host.audio_pcm16(r->host.user, pcm+offset, n, r->sample_rate);
      offset+=n;
   }
}
static void audio_packet(nova *r,const uint8_t *data,size_t size) {
   if (size < 40 || size > NS_MAX_FRAME || memcmp(data,"NSDA",4) || data[4]!=2 ||
       (data[5]!=1 && data[5]!=2)) return;
   unsigned codec=data[5], frames=le16(data+36);
   if (!frames || frames>128 || !r->sample_rate) return;
   size_t offset=38;
   for (unsigned f=0;f<frames;f++) {
      if (offset+2 > size-2) return;
      size_t length=le16(data+offset);
      offset+=2;
      if (!length || length>size-offset-2) return;
      int16_t pcm[8192];
      size_t count=0;
      if (codec==1) count=adpcm_decode(data+offset,length,pcm,8192);
      else if (opus_open(r)) {
         int n=r->opus_decode(r->opus_decoder,data+offset,(int)length,pcm,8192,0);
         if (n>0) count=(size_t)n;
      } else {
         fail(r,"NovaSDR Opus stream cannot be decoded (libopus unavailable)");
         return;
      }
      if (count) {
         novasdr_pcm_emit(r,pcm,count);
         r->last_audio=mono_us();
         if (!r->online) {
            r->online=true;r->failed=false;
            r->attempts=0;r->retry_exhausted=false;
            if (r->host.state) r->host.state(r->host.user,true,r->hz,*r->mode?r->mode:"USB");
            status(r,"NovaSDR receiver online (native decoded mono audio)");
         }
         if (r->request) {
            if (r->host.complete) r->host.complete(r->host.user,r->request,true);
            r->request=0;
         }
      }
      offset+=length;
   }
   if (offset+2!=size || le16(data+offset)!=0xaabb) fail(r,"Malformed NovaSDR audio frame trailer");
}
static void websocket(rr_transport_t *transport,enum rr_transport_event event,
                      rr_transport_channel_t *channel,const uint8_t *data,size_t len,void *opaque) {
   (void)transport;(void)channel;
   nova *r=opaque;
   if (event==RR_TRANSPORT_EVENT_OPEN) {
      r->socket_open=true;
      r->transport_error[0]=0;
      status(r,"NovaSDR audio WebSocket upgraded; awaiting initial JSON settings");
   } else if (event==RR_TRANSPORT_EVENT_MESSAGE && data && len && data[0]=='{') {
      settings_message(r,data,len);
   } else if (event==RR_TRANSPORT_EVENT_BINARY_MESSAGE && data) {
      audio_packet(r,data,len);
   } else if (event==RR_TRANSPORT_EVENT_ERROR && !r->stopping) {
      /* librustyaxe supplies the HTTP/TLS/DNS failure as event payload.
       * Preserve it instead of reporting every failure as "disconnected". */
      size_t n=len<sizeof(r->transport_error)-1?len:sizeof(r->transport_error)-1;
      if (data && n) memcpy(r->transport_error,data,n);
      r->transport_error[n]=0;
      char reason[320];
      snprintf(reason,sizeof(reason),
               "NovaSDR audio WebSocket %.160s (%.100s, attempt %u/%u)",
               r->transport_error[0]?r->transport_error:"transport error",
               r->url,r->attempts,NS_MAX_RETRIES);
      fail(r,reason);
      r->reconnect_requested=true;
   } else if (event==RR_TRANSPORT_EVENT_CLOSE && !r->stopping) {
      if (!r->failed) {
         char reason[280];
         snprintf(reason,sizeof(reason),
                  "NovaSDR audio WebSocket closed %sinitial settings (%.120s, attempt %u/%u)",
                  r->configured?"after ":"before ",r->url,r->attempts,NS_MAX_RETRIES);
         fail(r,reason);
      }
      r->reconnect_requested=true;
   }
}
static void *create(const rrp_sdr_host_t *host) {
   nova *r=host ? calloc(1,sizeof(*r)) : NULL;
   if (r) r->host=*host;
   return r;
}
static void destroy(void *instance) {
   nova *r=instance;
   if (!r) return;
   r->stopping=true;
   if (r->ws) {
      rr_transport_close(r->ws);rr_transport_poll(r->ws,0);
      if (rr_transport_state(r->ws)==RR_TRANSPORT_CLOSED) rr_transport_wss_release(r->ws);
   }
   opus_close(r);
   free(r);
}
static bool capabilities(void *instance,rrp_sdr_capabilities_t *out) {
   nova *r=instance;
   if (!r || !out) return false;
   *out=(rrp_sdr_capabilities_t){.rx=true,.rx_audio=true,.rx_waterfall=false,
      .rx_min_hz=r->configured?(uint64_t)r->base_hz:0,
      .rx_max_hz=r->configured?(uint64_t)(r->base_hz+r->bandwidth):UINT64_C(10000000000),
      .rx_modes="USB LSB AM FM SAM"};
   return true;
}
static bool start(void *instance) {
   nova *r=instance;
   if (!r) return false;
   const char *host=setting(r,"host"),*port=setting(r,"port");
   const char *secure=setting(r,"secure"),*frequency=setting(r,"frequency");
   const char *mode=setting(r,"mode");
   if (!host || !*host || strlen(host)>253 ||
       strspn(host,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-")!=strlen(host)) return false;
   char *end=NULL;
   unsigned long p=port && *port ? strtoul(port,&end,10) : 0;
   if (port && *port && (end==port || *end || p==0 || p>65535)) return false;
   bool tls=secure && (!strcmp(secure,"1") || !strcasecmp(secure,"true"));
   if (!p) p=tls?443:80;
   int len=snprintf(r->url,sizeof(r->url),"%s://%s:%lu/audio",tls?"wss":"ws",host,p);
   if (len<0 || (size_t)len>=sizeof(r->url)) return false;
   if (frequency && *frequency) {
      r->wanted_hz=strtoull(frequency,&end,10);
      if (end==frequency || *end) return false;
   }
   if (mode && mode_supported(mode)) snprintf(r->mode,sizeof(r->mode),"%s",mode);
   r->started=true;
   return true;
}
static void poll_receiver(void *instance) {
   nova *r=instance;
   if (!r || !r->started || r->stopping) return;
   uint64_t now=mono_us();
   if (!r->ws && r->attempts<NS_MAX_RETRIES && now>=r->retry) {
      /* Opus prediction state belongs to one transport stream. */
      opus_close(r);
      r->attempts++;
      r->configured=false;r->online=false;r->failed=false;
      r->socket_open=false;r->reconnect_requested=false;r->transport_error[0]=0;
      const char *proxy=setting(r,"proxy");
      rr_wss_client_options_proxy_t options={.secure={.user_agent="RustyRig/rrbridge-novasdr"},.proxy_url=proxy};
      r->ws=proxy && *proxy ?
         rr_transport_wss_connect_proxy(r->url,&options,websocket,r) :
         rr_transport_wss_connect(r->url,(const rr_wss_client_options_t *)&options,websocket,r);
      r->deadline=now+UINT64_C(15000000);
      if (!r->ws) {
         char why[240];
         snprintf(why,sizeof(why),"NovaSDR WebSocket cannot start (%.140s, attempt %u/%u)",
                  r->url,r->attempts,NS_MAX_RETRIES);
         fail(r,why);
         r->retry=now+UINT64_C(3000000)*r->attempts;
      }
   }
   if (r->ws) {
      rr_transport_poll(r->ws,0);
      if (rr_transport_state(r->ws)==RR_TRANSPORT_CLOSED) {
         rr_transport_wss_release(r->ws);r->ws=NULL;
         r->retry=now+UINT64_C(3000000)*r->attempts;
      }
   }
   if (r->ws && !r->online && now>r->deadline) {
      fail(r,r->socket_open?
              "NovaSDR connected but no PCM within 15s (check advertised receiver, window, modulation)":
              "NovaSDR WebSocket handshake timed out (check URL, HTTP/HTTPS, proxy and station availability)");
      r->reconnect_requested=true;
   }
   if (r->online && r->last_audio && now-r->last_audio>UINT64_C(15000000)) {
      fail(r,"NovaSDR PCM stream stalled");
      r->reconnect_requested=true;
   }
   if (r->reconnect_requested && r->ws) {
      /* Failed handshakes and silent sockets must be torn down to retry. */
      rr_transport_close(r->ws);
      rr_transport_poll(r->ws,0);
      if (rr_transport_state(r->ws)==RR_TRANSPORT_CLOSED) {
         rr_transport_wss_release(r->ws);
         r->ws=NULL;
      }
      r->retry=now+UINT64_C(3000000)*r->attempts;
   }
   if (!r->ws && !r->online && r->attempts>=NS_MAX_RETRIES && !r->retry_exhausted) {
      r->retry_exhausted=true;
      status(r,"NovaSDR transport retries exhausted; see earlier HTTP/TLS/connection failure in Log");
      if (r->host.metadata)
         r->host.metadata(r->host.user,"connection.terminal",
                          "NovaSDR connection failed after 5 attempts");
   }
   if (r->request && now>r->deadline) {
      if (r->host.complete) r->host.complete(r->host.user,r->request,false);
      r->request=0;
   }
}
static bool tune_command(void *instance,uint64_t hz,const char *mode,char *command,size_t size) {
   if (!instance || !command || !size || !mode_supported(mode)) return false;
   int n=snprintf(command,size,"NovaSDR tune %" PRIu64 " %s",hz,mode);
   return n>0 && (size_t)n<size;
}
static bool set_receiver(void *instance,uint64_t request,uint64_t hz,const char *mode) {
   nova *r=instance;
   if (!r || !r->online || !request || r->request || !tune(r,hz,mode)) return false;
   r->wanted_hz=hz;r->request=request;r->deadline=mono_us()+UINT64_C(8000000);
   return true;
}
static const rrp_sdr_driver_t driver={
   .abi_version=RRP_SDR_ABI_VERSION,.name="novasdr",.create=create,.destroy=destroy,
   .capabilities=capabilities,.start=start,.poll=poll_receiver,
   .set_receiver=set_receiver,.tune=tune_command
};
rr_module_event_t modexports[]={{0}};
bool rr_module_init(void) {return rrp_sdr_register(&driver);}
void rr_module_shutdown(void) {rrp_sdr_unregister(&driver);}
