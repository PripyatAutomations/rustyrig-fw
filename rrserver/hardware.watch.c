// SPDX-License-Identifier: GPL-2.0-only
/* Read-only hardware monitoring. libudev reports USB/ALSA hotplug;
 * PulseAudio's subscription API reports PipeWire-Pulse cards, sinks, sources
 * and virtual endpoint changes. No systemd dependency and no device opened. */
#include "hardware.watch.h"
#include "sdr.local.h"
#include <rrserver/relay.internal.h>
#include <rrserver/relay.h>
#include <rrserver/srv.send.h>
#include <librrprotocol/rrprotocol.h>
#include <librrprotocol/http.h>
#include <librrprotocol/ws.mediachan.h>
#include <librustyaxe/core.h>
#include <librustyaxe/audio.host.h>
#ifndef RRSERVER_NO_HOST_AUDIO
#include <pulse/pulseaudio.h>
#include <alsa/asoundlib.h>
#endif
#include <glib.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <poll.h>
#ifdef __linux__
#include <libudev.h>
#endif

#ifdef __linux__
static struct udev *device_udev;
static struct udev_monitor *device_monitor;
#endif
static gint64 usb_scan_due;
#ifndef RRSERVER_NO_HOST_AUDIO
static gint64 audio_scan_due,audio_reconnect_at;
static pa_mainloop *audio_loop;
static pa_context *audio_context;
static GPtrArray *audio_devices,*audio_pending,*alsa_devices;
static gboolean alsa_dirty=TRUE;
static unsigned audio_requests;
static bool audio_failed;

static void hardware_notify(const char *what);
/* Read the ALSA PCM hint database, without opening a sound device.
 * Refresh on sound/USB uevents, or periodically when events are unavailable.
 * Use ALSA's actual PCM name as the stable, selectable identifier. */
static void alsa_refresh(void) {
   void **hints=NULL;
   if(snd_device_name_hint(-1,"pcm",&hints)<0) {
      Log(LOG_WARN,"hardware.watch","Unable to enumerate ALSA PCM devices");
      alsa_dirty=FALSE;
      return;
   }
   GPtrArray *next=g_ptr_array_new_with_free_func(g_free);
   if(hints) for(void **hint=hints;*hint && next->len<256;hint++) {
      char *name=snd_device_name_get_hint(*hint,"NAME");
      char *desc=snd_device_name_get_hint(*hint,"DESC");
      char *ioid=snd_device_name_get_hint(*hint,"IOID");
      if(name && *name && strlen(name)<256) {
         for(unsigned direction=0;direction<2;direction++) {
            const gboolean capture=direction==0;
            if(ioid && *ioid &&
               strcmp(ioid,capture?"Input":"Output")) { continue; }
            rrserver_audio_hardware_t *item=g_new0(rrserver_audio_hardware_t,1);
            g_strlcpy(item->kind,capture?"alsa-capture":"alsa-playback",
                      sizeof(item->kind));
            g_strlcpy(item->name,name,sizeof(item->name));
            g_strlcpy(item->description,desc&&*desc?desc:name,
                      sizeof(item->description));
            for(char *p=item->description;*p;p++) {
               if((unsigned char)*p==10 || (unsigned char)*p==13) { *p=' '; }
            }
            g_strlcpy(item->state,"available",sizeof(item->state));
            gboolean duplicate=FALSE;
            for(guint i=0;i<next->len;i++) {
               const rrserver_audio_hardware_t *other=g_ptr_array_index(next,i);
               if(!strcmp(other->kind,item->kind) &&
                  !strcmp(other->name,item->name)) {
                  duplicate=TRUE;break;
               }
            }
            if(duplicate) { g_free(item); } else { g_ptr_array_add(next,item); }
         }
      }
      free(name);free(desc);free(ioid);
   }
   if(hints) { snd_device_name_free_hint(hints); }
   gboolean changed=!alsa_devices || alsa_devices->len!=next->len;
   if(!changed) for(guint i=0;i<next->len;i++) {
      const rrserver_audio_hardware_t *a=g_ptr_array_index(next,i);
      gboolean found=FALSE;
      for(guint j=0;j<alsa_devices->len;j++) {
         const rrserver_audio_hardware_t *b=g_ptr_array_index(alsa_devices,j);
         if(!strcmp(a->kind,b->kind) && !strcmp(a->name,b->name) &&
            !strcmp(a->description,b->description)) { found=TRUE;break; }
      }
      if(!found) { changed=TRUE;break; }
   }
   if(alsa_devices) { g_ptr_array_unref(alsa_devices); }
   alsa_devices=next;
   alsa_dirty=FALSE;
   if(changed) { hardware_notify("audio"); }
}

#endif /* RRSERVER_NO_HOST_AUDIO */
static void hardware_notify(const char *what) {
   /* Signed catalog reconciliation runs on the main loop, after callbacks. */
   rr_relay_catalog_dirty=true;
   dict *message=dict_new();
   if(!message) { return; }
   if(!strcmp(what,"sdr")) {
      dict_add(message,"msg.type","sdr");
      dict_add(message,"sdr.cmd","result");
      dict_add(message,"sdr.target","server-sdr-devices");
      dict_add(message,"sdr.action","changed");
      dict_add(message,"sdr.data","{}");
   } else {
      dict_add(message,"msg.type","talk");
      dict_add(message,"talk.cmd","admin");
      dict_add(message,"talk.target","audio-devices");
      dict_add(message,"talk.action","changed");
      dict_add(message,"talk.data","{}");
   }
   for(rrconn_t *client=http_client_list;client;client=client->next) {
      if(client->authenticated && client->is_ws) {
         ws_send_dict(NULL,client,message,WEBSOCKET_OP_TEXT);
      }
   }
   dict_free(message);
}
#ifndef RRSERVER_NO_HOST_AUDIO
static void audio_snapshot_complete(void) {
   if(audio_requests || !audio_pending) { return; }
   if(audio_failed) {
      g_clear_pointer(&audio_pending,g_ptr_array_unref);
      return;
   }
   GPtrArray *old=audio_devices;
   audio_devices=audio_pending;
   audio_pending=NULL;
   /* Only broadcast genuine changes: no update storm on periodic reconnect. */
   gboolean changed=!old || old->len!=audio_devices->len;
   if(!changed) {
      for(guint i=0;i<old->len;i++) {
         const rrserver_audio_hardware_t *a=g_ptr_array_index(old,i);
         gboolean found=FALSE;
         for(guint j=0;j<audio_devices->len;j++) {
            const rrserver_audio_hardware_t *b=g_ptr_array_index(
               audio_devices,j);
            if(!strcmp(a->kind,b->kind) && !strcmp(a->name,b->name) &&
               !strcmp(a->description,b->description) &&
               !strcmp(a->state,b->state)) {
               found=TRUE;
               break;
            }
         }
         if(!found) { changed=TRUE;break; }
      }
   }
   if(old) { g_ptr_array_unref(old); }
   if(changed) { hardware_notify("audio"); }
}
static void audio_info_add(const char *kind,const char *name,
                           const char *description,const char *state) {
   if(!audio_pending || !name || !*name ||
      strlen(name)>=256 || audio_pending->len>=256) { return; }
   rrserver_audio_hardware_t *item=g_new0(rrserver_audio_hardware_t,1);
   g_strlcpy(item->kind,kind,sizeof(item->kind));
   g_strlcpy(item->name,name,sizeof(item->name));
   g_strlcpy(item->description,description?description:"",
      sizeof(item->description));
   g_strlcpy(item->state,state?state:"available",sizeof(item->state));
   g_ptr_array_add(audio_pending,item);
}
static void audio_info_done(int eol) {
   if(eol<0) { audio_failed=true; }
   if(audio_requests) { audio_requests--; }
   if(!audio_requests) { audio_snapshot_complete(); }
}
static void audio_card_info(pa_context *ctx,const pa_card_info *info,
                            int eol,void *userdata) {
   (void)ctx;(void)userdata;
   if(eol) { audio_info_done(eol);return; }
   if(!info) { return; }
   const char *description=info->proplist?
      pa_proplist_gets(info->proplist,PA_PROP_DEVICE_DESCRIPTION):NULL;
   audio_info_add("audio-card",info->name,description,
      info->active_profile?info->active_profile->name:"available");
}
static void audio_source_info(pa_context *ctx,const pa_source_info *info,
                              int eol,void *userdata) {
   (void)ctx;(void)userdata;
   if(eol) { audio_info_done(eol);return; }
   if(!info || info->monitor_of_sink!=PA_INVALID_INDEX) { return; }
   audio_info_add("audio-source",info->name,info->description,
      info->state==PA_SOURCE_RUNNING?"running":
      info->state==PA_SOURCE_SUSPENDED?"suspended":"idle");
}
static void audio_sink_info(pa_context *ctx,const pa_sink_info *info,
                            int eol,void *userdata) {
   (void)ctx;(void)userdata;
   if(eol) { audio_info_done(eol);return; }
   if(!info) { return; }
   audio_info_add("audio-sink",info->name,info->description,
      info->state==PA_SINK_RUNNING?"running":
      info->state==PA_SINK_SUSPENDED?"suspended":"idle");
}
static void audio_refresh(void) {
   if(!audio_context || pa_context_get_state(audio_context)!=PA_CONTEXT_READY ||
      audio_pending) { return; }
   audio_pending=g_ptr_array_new_with_free_func(g_free);
   audio_requests=0;
   audio_failed=false;
   pa_operation *op=pa_context_get_card_info_list(
      audio_context,audio_card_info,NULL);
   if(op) { audio_requests++;pa_operation_unref(op); }
   else { audio_failed=true; }
   op=pa_context_get_source_info_list(audio_context,audio_source_info,NULL);
   if(op) { audio_requests++;pa_operation_unref(op); }
   else { audio_failed=true; }
   op=pa_context_get_sink_info_list(audio_context,audio_sink_info,NULL);
   if(op) { audio_requests++;pa_operation_unref(op); }
   else { audio_failed=true; }
   if(!audio_requests) { audio_snapshot_complete(); }
}
static void audio_subscription(pa_context *ctx,
                               pa_subscription_event_type_t type,
                               uint32_t index,void *userdata) {
   (void)ctx;(void)index;(void)userdata;
   const unsigned facility=type&PA_SUBSCRIPTION_EVENT_FACILITY_MASK;
   if(facility==PA_SUBSCRIPTION_EVENT_CARD ||
      facility==PA_SUBSCRIPTION_EVENT_SOURCE ||
      facility==PA_SUBSCRIPTION_EVENT_SINK ||
      facility==PA_SUBSCRIPTION_EVENT_SERVER) {
      audio_scan_due=g_get_monotonic_time()+300000;
   }
}
static void audio_state(pa_context *ctx,void *userdata) {
   (void)userdata;
   if(pa_context_get_state(ctx)!=PA_CONTEXT_READY) { return; }
   pa_context_set_subscribe_callback(ctx,audio_subscription,NULL);
   pa_operation *op=pa_context_subscribe(ctx,
      PA_SUBSCRIPTION_MASK_CARD|PA_SUBSCRIPTION_MASK_SOURCE|
      PA_SUBSCRIPTION_MASK_SINK|PA_SUBSCRIPTION_MASK_SERVER,
      NULL,NULL);
   if(op) { pa_operation_unref(op); }
#ifndef RRSERVER_NO_HOST_AUDIO
   audio_scan_due=g_get_monotonic_time();
#endif
}
static void audio_disconnect(void) {
   if(audio_context) {
      pa_context_set_state_callback(audio_context,NULL,NULL);
      pa_context_set_subscribe_callback(audio_context,NULL,NULL);
      pa_context_disconnect(audio_context);
      pa_context_unref(audio_context);
      audio_context=NULL;
   }
   if(audio_loop) { pa_mainloop_free(audio_loop);audio_loop=NULL; }
   g_clear_pointer(&audio_pending,g_ptr_array_unref);
   audio_requests=0;
   audio_reconnect_at=g_get_monotonic_time()+15000000;
   if(audio_devices && audio_devices->len) {
      g_ptr_array_set_size(audio_devices,0);
      hardware_notify("audio");
   }
}
static void audio_connect(void) {
   audio_loop=pa_mainloop_new();
   audio_context=audio_loop?
      pa_context_new(pa_mainloop_get_api(audio_loop),
         "RustyRig server hardware catalog"):NULL;
   if(!audio_context) {
      audio_disconnect();
      return;
   }
   pa_context_set_state_callback(audio_context,audio_state,NULL);
   /* Never spawn a hidden PulseAudio daemon as root or a service account. */
   if(pa_context_connect(audio_context,NULL,PA_CONTEXT_NOAUTOSPAWN,NULL)<0) {
      audio_disconnect();
   }
}
void rrserver_hardware_audio_foreach(rrserver_audio_hardware_visit_fn visit,
                                      void *user) {
   for(guint i=0;visit && audio_devices && i<audio_devices->len;i++) {
      visit(g_ptr_array_index(audio_devices,i),user);
   }
   for(guint i=0;visit && alsa_devices && i<alsa_devices->len;i++) {
      visit(g_ptr_array_index(alsa_devices,i),user);
   }
}
#else
typedef struct {
   rrserver_audio_hardware_visit_fn visit;
   void *user;
} rr_headless_audio_scan_t;
static void rr_headless_audio_device(const rr_audio_host_device_t *source,
                                    void *data) {
   rr_headless_audio_scan_t *scan=data;
   if(!scan->visit)return;
   rrserver_audio_hardware_t device={0};
   g_strlcpy(device.kind,source->direction,sizeof(device.kind));
   g_strlcpy(device.name,source->name,sizeof(device.name));
   g_strlcpy(device.description,source->description,sizeof(device.description));
   g_strlcpy(device.state,source->state,sizeof(device.state));
   /* Preserve the backend identity in the catalog kind. */
   if(!strcmp(source->backend,"alsa")) {
      g_strlcpy(device.kind,!strcmp(source->direction,"capture")?
         "alsa-capture":"alsa-playback",sizeof(device.kind));
   } else if(!strcmp(source->backend,"pulse")) {
      g_strlcpy(device.kind,!strcmp(source->direction,"capture")?
         "pulse-source":!strcmp(source->direction,"playback")?
         "pulse-sink":"pulse-card",sizeof(device.kind));
   }
   scan->visit(&device,scan->user);
}
void rrserver_hardware_audio_foreach(rrserver_audio_hardware_visit_fn visit,
                                    void *user) {
   if(!visit)return;
   rr_headless_audio_scan_t scan={.visit=visit,.user=user};
   rr_audio_host_enumerate(rr_headless_audio_device,&scan);
}
#endif /* RRSERVER_NO_HOST_AUDIO */
/* libudev enumerates currently attached kernel devices; libusb and ALSA
 * remain the authoritative sources of usable RTL-SDRs and audio PCMs. */
#ifdef __linux__
static unsigned udev_initial_count(const char *subsystem,const char *type) {
   struct udev_enumerate *enumeration=udev_enumerate_new(device_udev);
   if(!enumeration) { return 0; }
   udev_enumerate_add_match_subsystem(enumeration,subsystem);
   if(udev_enumerate_scan_devices(enumeration)<0) {
      udev_enumerate_unref(enumeration);
      return 0;
   }
   unsigned count=0;
   struct udev_list_entry *entry;
   udev_list_entry_foreach(entry,udev_enumerate_get_list_entry(enumeration)) {
      struct udev_device *device=udev_device_new_from_syspath(
         device_udev,udev_list_entry_get_name(entry));
      if(device) {
         const char *devtype=udev_device_get_devtype(device);
         if(!type || (devtype && !strcmp(type,devtype))) { count++; }
         udev_device_unref(device);
      }
   }
   udev_enumerate_unref(enumeration);
   return count;
}
#endif
void rrserver_hardware_watch_init(void) {
#ifdef __linux__
   device_udev=udev_new();
   if(device_udev) {
      const unsigned usb=udev_initial_count("usb","usb_device");
      const unsigned sound=udev_initial_count("sound",NULL);
      Log(LOG_INFO,"hardware.watch",
          "libudev startup inventory: %u USB device(s), %u sound node(s)",
          usb,sound);
      device_monitor=udev_monitor_new_from_netlink(device_udev,"udev");
      if(device_monitor) {
         if(udev_monitor_filter_add_match_subsystem_devtype(
               device_monitor,"usb","usb_device")<0 ||
            udev_monitor_filter_add_match_subsystem_devtype(
               device_monitor,"sound",NULL)<0 ||
            udev_monitor_enable_receiving(device_monitor)<0) {
            udev_monitor_unref(device_monitor);
            device_monitor=NULL;
         }
      }
   }
   if(!device_monitor) {
      Log(LOG_WARN,"hardware.watch",
          "libudev hotplug monitor unavailable; 30-second reconciliation enabled");
   }
#endif
#ifndef RRSERVER_NO_HOST_AUDIO
   audio_reconnect_at=g_get_monotonic_time();
   alsa_dirty=TRUE;
#endif
   /* sdr.local has already enumerated at startup. Do not run it again. */
   usb_scan_due=0;
#ifndef RRSERVER_NO_HOST_AUDIO
   audio_scan_due=g_get_monotonic_time();
#endif
}
#ifdef __linux__
/* The common RTL2832U/RTL2838 USB IDs, including non-Realtek rebrands.
 * Keep libusb/rrsdr authoritative: these IDs only select refresh events. */
static bool rtl_usb_device(const struct udev_device *device) {
   const char *vid=udev_device_get_sysattr_value((struct udev_device *)device,"idVendor");
   const char *pid=udev_device_get_sysattr_value((struct udev_device *)device,"idProduct");
   if(!vid) { vid=udev_device_get_property_value((struct udev_device *)device,"ID_VENDOR_ID"); }
   if(!pid) { pid=udev_device_get_property_value((struct udev_device *)device,"ID_MODEL_ID"); }
   if(!vid || !pid) { return false; }
   return (!g_ascii_strcasecmp(vid,"0bda") &&
              (!g_ascii_strcasecmp(pid,"2838") ||
               !g_ascii_strcasecmp(pid,"2832") ||
               !g_ascii_strcasecmp(pid,"2830"))) ||
          (!g_ascii_strcasecmp(vid,"1d19") &&
               !g_ascii_strcasecmp(pid,"1101")) ||
          (!g_ascii_strcasecmp(vid,"1b80") &&
               !g_ascii_strcasecmp(pid,"d393"));
}
static bool sdr_watch_count_row(const rrserver_sdr_device_t *device,
                                 void *user) {
   (void)device;
   ++*(unsigned *)user;
   return false;
}
#endif
static void usb_events(void) {
#ifdef __linux__
   if(!device_monitor) { return; }
   const int fd=udev_monitor_get_fd(device_monitor);
   if(fd<0) { return; }
   for(unsigned n=0;n<64;n++) {
      struct pollfd pfd={.fd=fd,.events=POLLIN};
      if(poll(&pfd,1,0)<=0 || !(pfd.revents&POLLIN)) { break; }
      struct udev_device *device=udev_monitor_receive_device(device_monitor);
      if(!device) { break; }
      const char *subsystem=udev_device_get_subsystem(device);
      const char *action=udev_device_get_action(device);
      const char *devtype=udev_device_get_devtype(device);
      const gboolean changed=action &&
         (!strcmp(action,"add") || !strcmp(action,"remove") ||
          !strcmp(action,"change") || !strcmp(action,"bind") ||
          !strcmp(action,"unbind"));
      if(changed && subsystem && !strcmp(subsystem,"usb") &&
         devtype && !strcmp(devtype,"usb_device")) {
         /* A removal may lose its sysattrs before userspace observes it.
          * Rescan removals when we previously had an RTL-SDR in inventory. */
         bool relevant=rtl_usb_device(device);
         if(!relevant && !strcmp(action,"remove")) {
            unsigned count=0;
            rrserver_sdr_local_devices_foreach(sdr_watch_count_row,
               &count,NULL,0);
            relevant=count>0;
         }
         if(relevant) { usb_scan_due=g_get_monotonic_time()+450000; }
#ifndef RRSERVER_NO_HOST_AUDIO
         alsa_dirty=TRUE;
#endif
      } else if(changed && subsystem && !strcmp(subsystem,"sound")) {
#ifndef RRSERVER_NO_HOST_AUDIO
         audio_scan_due=g_get_monotonic_time()+450000;
         alsa_dirty=TRUE;
#endif
      }
      udev_device_unref(device);
   }
#endif
}
static bool sdr_watch_fingerprint_row(const rrserver_sdr_device_t *device,
                                      void *user) {
   GString *inventory=user;
   g_string_append_printf(inventory,"%u:%s:%s:%s\n",
      device->index,device->serial,device->manufacturer,device->product);
   return false;
}
static char *sdr_watch_fingerprint(void) {
   GString *inventory=g_string_new(NULL);
   rrserver_sdr_local_devices_foreach(sdr_watch_fingerprint_row,
                                       inventory,NULL,0);
   return g_string_free(inventory,FALSE);
}
void rrserver_hardware_watch_poll(void) {
   usb_events();
   gint64 now=g_get_monotonic_time();
   static gint64 fallback_at;
   /* ALSA refresh remains periodic; SDR needs startup/hotplug/manual
    * scans only while the monitor is healthy. Without it, reconcile once
    * per minute as a fallback for missed USB devices. */
   if(now>=fallback_at) {
      fallback_at=now+60*G_USEC_PER_SEC;
#ifdef __linux__
      if(!device_monitor) { usb_scan_due=now; }
#else
      usb_scan_due=now;
#endif
#ifndef RRSERVER_NO_HOST_AUDIO
      audio_scan_due=now;
      alsa_dirty=TRUE;
#endif
   }
#ifndef RRSERVER_NO_HOST_AUDIO
   static gint64 alsa_refresh_at;
   if(alsa_dirty && now>=alsa_refresh_at) {
      alsa_refresh_at=now+500000;
      alsa_refresh();
   }
#endif /* RRSERVER_NO_HOST_AUDIO */
   if(usb_scan_due && now>=usb_scan_due) {
      usb_scan_due=0;
      char error[256]={0};
      char *before=sdr_watch_fingerprint();
      if(rrserver_sdr_local_devices_rescan(error,sizeof(error))) {
         char *after=sdr_watch_fingerprint();
         if(g_strcmp0(before,after)) {
            hardware_notify("sdr");
         }
         g_free(after);
      } else if(*error) {
         Log(LOG_WARN,"hardware.watch","USB RTL-SDR rescan: %s",error);
      }
      g_free(before);
   }
#ifndef RRSERVER_NO_HOST_AUDIO
   if(!audio_context && now>=audio_reconnect_at) {
      audio_connect();
   }
   if(audio_loop && audio_context) {
      for(unsigned i=0;i<4;i++) {
         int result=pa_mainloop_iterate(audio_loop,0,NULL);
         if(result<0) { break; }
         if(!result) { break; }
      }
      pa_context_state_t state=pa_context_get_state(audio_context);
      if(state==PA_CONTEXT_FAILED || state==PA_CONTEXT_TERMINATED) {
         audio_disconnect();
      }
   }
   if(audio_scan_due && now>=audio_scan_due &&
      audio_context &&
      pa_context_get_state(audio_context)==PA_CONTEXT_READY &&
      !audio_pending) {
      audio_scan_due=0;
      audio_refresh();
   }
#endif
}
void rrserver_hardware_watch_fini(void) {
#ifdef __linux__
   if(device_monitor) { udev_monitor_unref(device_monitor);device_monitor=NULL; }
   if(device_udev) { udev_unref(device_udev);device_udev=NULL; }
#endif
#ifndef RRSERVER_NO_HOST_AUDIO
   audio_disconnect();
   g_clear_pointer(&audio_devices,g_ptr_array_unref);
   g_clear_pointer(&alsa_devices,g_ptr_array_unref);
   alsa_dirty=TRUE;
   audio_reconnect_at=0;
   audio_scan_due=0;
#endif
   usb_scan_due=0;
}
