// SPDX-License-Identifier: GPL-2.0-only
/* Local USB SDR acquisition is an rrsdr process, never rrbridge/rrserver.
 * One device owner -> typed IQ slices -> named client 16k PCM producers.
 * The final PCM graph retains control over speakers and other consumers.
 */
#include <rrclient/sdr.local.h>
#include <rrclient/audio.h>
#include <rrclient/ui.h>
#include <rrclient/audio.engine.h>
#include <librustyaxe/core.h>
#include <glib.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <fcntl.h>

#define SDR_SOURCE "local.rtlsdr.0"
typedef struct {
   GPid pid;
   int fd;
   guint timer;
   gboolean ready,tuned;
   gchar *directory;
   gchar *path;
   char serial[128],mode[8];
   uint32_t center,tune;
} client_sdr_t;
static client_sdr_t local={.fd=-1};

static void sdr_kill(void) {
   if(local.fd>=0) {
      close(local.fd);
      local.fd=-1;
   }
   if(local.pid>0) {
      int status=0;
      kill(local.pid,SIGTERM);
      gboolean reaped=FALSE;
      for(unsigned i=0;i<40;i++) {
         pid_t result=waitpid(local.pid,&status,WNOHANG);
         if(result==local.pid || (result<0 && errno==ECHILD)) {
            reaped=TRUE;
            break;
         }
         g_usleep(25000);
      }
      if(!reaped) {
         kill(local.pid,SIGKILL);
         (void)waitpid(local.pid,&status,0);
      }
      g_spawn_close_pid(local.pid);
      local.pid=0;
   }
   local.ready=local.tuned=FALSE;
}
void rrclient_sdr_local_stop(void) {
   if(local.timer) {
      g_source_remove(local.timer);
      local.timer=0;
   }
   sdr_kill();
   audio_local_rx_stop(SDR_SOURCE);
   if(local.path) {
      unlink(local.path);
      g_clear_pointer(&local.path,g_free);
   }
   if(local.directory) {
      rmdir(local.directory);
      g_clear_pointer(&local.directory,g_free);
   }
   local.serial[0]=0;
}
bool rrclient_sdr_local_running(void) { return local.pid>0 && local.tuned; }
const char *rrclient_sdr_local_serial(void) { return local.serial; }
const char *rrclient_sdr_local_source(void) { return SDR_SOURCE; }

static gboolean sdr_poll(gpointer unused) {
   (void)unused;
   if(local.pid<=0) {
      local.timer=0;
      return G_SOURCE_REMOVE;
   }
   int status=0;
   pid_t rc=waitpid(local.pid,&status,WNOHANG);
   if(rc==local.pid || (rc<0 && errno==ECHILD)) {
      Log(LOG_WARN,"sdr.local","Local rrsdr exited; USB device or worker unavailable");
      local.timer=0;
      rrclient_sdr_local_stop();
      return G_SOURCE_REMOVE;
   }
   if(local.fd<0) {
      struct sockaddr_un address={.sun_family=AF_UNIX};
      if(!local.path || strlen(local.path)>=sizeof(address.sun_path)) {
         return G_SOURCE_CONTINUE;
      }
      g_strlcpy(address.sun_path,local.path,sizeof(address.sun_path));
      int fd=socket(AF_UNIX,SOCK_SEQPACKET|SOCK_NONBLOCK|SOCK_CLOEXEC,0);
      if(fd<0) { return G_SOURCE_CONTINUE; }
      if(connect(fd,(struct sockaddr *)&address,sizeof(address))<0) {
         close(fd);
         return G_SOURCE_CONTINUE;
      }
      local.fd=fd;
   }
   for(unsigned i=0;i<128;i++) {
      unsigned char buf[2048];
      ssize_t n=recv(local.fd,buf,sizeof(buf),MSG_DONTWAIT);
      if(n<0 && (errno==EAGAIN || errno==EINTR)) { break; }
      if(n<=0) {
         close(local.fd);
         local.fd=-1;
         local.ready=local.tuned=FALSE;
         break;
      }
      if(buf[0]=='R') {
         if(n>=7 && !memcmp(buf,"R READY",7)) {
            local.ready=TRUE;
            char command[64];
            int length=g_snprintf(command,sizeof(command),"TUNE %u %s",
                                  local.tune,local.mode);
            if(length>0 && (size_t)length<sizeof(command)) {
               (void)send(local.fd,command,(size_t)length,
                          MSG_DONTWAIT|MSG_NOSIGNAL);
            }
         } else if(n>=4 && !memcmp(buf,"R OK",4)) {
            local.tuned=TRUE;
            Log(LOG_INFO,"sdr.local",
                "RTL-SDR %s receiving %u Hz %s -> %s (16k mono)",
                local.serial,local.tune,local.mode,SDR_SOURCE);
         } else if(n>=9 && !memcmp(buf,"R INVALID",9)) {
            Log(LOG_WARN,"sdr.local","Local SDR slicer rejected tune request");
            local.tuned=FALSE;
         }
      } else if(buf[0]=='P' && local.tuned && n>1 && ((n-1)&1)==0) {
         /* The worker already performs DDC/AM or NFM at 16 kHz. The
          * graph's PCM source is independent of any connected server. */
         int16_t pcm[1024];
         size_t samples=((size_t)n-1)/2;
         if(samples>G_N_ELEMENTS(pcm)) { continue; }
         for(size_t j=0;j<samples;j++) {
            pcm[j]=(int16_t)((uint16_t)buf[1+j*2] |
                         ((uint16_t)buf[2+j*2]<<8));
         }
         audio_local_rx_push_pcm(SDR_SOURCE,pcm,samples);
      }
   }
   return G_SOURCE_CONTINUE;
}
bool rrclient_sdr_local_open(const char *serial,uint32_t center,
                             uint32_t tune,const char *mode) {
   if(!serial || !*serial || strlen(serial)>=sizeof(local.serial) ||
      strspn(serial,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")
         !=strlen(serial) ||
      center<1000000 || center>UINT32_MAX-1000000u ||
      tune<1000000 ||
      (int64_t)tune-(int64_t)center < -1000000 ||
      (int64_t)tune-(int64_t)center > 1000000 ||
      !mode || (strcmp(mode,"NFM") && strcmp(mode,"AM"))) {
      return false;
   }
   rrclient_sdr_local_stop();
   GError *error=NULL;
   local.directory=g_dir_make_tmp("rustyrig-client-sdr-XXXXXX",&error);
   if(!local.directory) {
      g_clear_error(&error);
      return false;
   }
   local.path=g_build_filename(local.directory,"receiver.sock",NULL);
   if(strlen(local.path)>=sizeof(((struct sockaddr_un *)0)->sun_path)) {
      rrclient_sdr_local_stop();
      return false;
   }
   char center_text[20];
   g_snprintf(center_text,sizeof(center_text),"%u",center);
   const char *program="rrsdr";
   if(g_file_test("bin/rrsdr",G_FILE_TEST_IS_EXECUTABLE)) {
      program="bin/rrsdr";
   }
   gchar *argv[]={(gchar *)program,local.path,(gchar *)serial,
                  center_text,NULL};
   gboolean spawned=g_spawn_async(NULL,argv,NULL,
      G_SPAWN_SEARCH_PATH|G_SPAWN_DO_NOT_REAP_CHILD,
      NULL,NULL,&local.pid,&error);
   if(!spawned) {
      Log(LOG_WARN,"sdr.local","Cannot start rrsdr: %s",
          error?error->message:"unknown");
      g_clear_error(&error);
      rrclient_sdr_local_stop();
      return false;
   }
   const rr_pcm_stream_format_t fmt={
      .sample_rate_hz=16000,.channels=1,.format=RR_PCM_S16LE
   };
   if(!audio_local_rx_start_format(SDR_SOURCE,&fmt)) {
      rrclient_sdr_local_stop();
      return false;
   }
   g_strlcpy(local.serial,serial,sizeof(local.serial));
   g_strlcpy(local.mode,mode,sizeof(local.mode));
   local.center=center;
   local.tune=tune;
   local.timer=g_timeout_add(10,sdr_poll,NULL);
   return TRUE;
}
static bool read_hz(const char *text,uint32_t *out) {
   char *end=NULL;
   errno=0;
   guint64 value=g_ascii_strtoull(text,&end,10);
   if(errno || end==text || *end || value>UINT32_MAX) { return false; }
   *out=(uint32_t)value;
   return true;
}
bool rrclient_sdr_local_cli(int argc,char **args) {
   const char *action=argc>1?args[1]:"status";
   if(!g_ascii_strcasecmp(action,"status") && argc<=2) {
      ui_print(ui_active_window_name(),
         "Local RTL-SDR: %s, serial %s, source %s",
         local.tuned?"receiving":local.pid>0?"connecting":"offline",
         *local.serial?local.serial:"-",SDR_SOURCE);
      return false;
   }
   if(!g_ascii_strcasecmp(action,"close") && argc==2) {
      rrclient_sdr_local_stop();
      ui_print(ui_active_window_name(),"Local RTL-SDR stopped");
      return false;
   }
   if(!g_ascii_strcasecmp(action,"open") && argc==6) {
      uint32_t center=0,tune=0;
      if(read_hz(args[3],&center) && read_hz(args[4],&tune) &&
         rrclient_sdr_local_open(args[2],center,tune,args[5])) {
         ui_print(ui_active_window_name(),
            "Local rrsdr starting; PCM source %s",SDR_SOURCE);
      } else {
         ui_print(ui_active_window_name(),
            "Cannot start local RTL-SDR; check serial, frequency, mode and rrsdr binary");
      }
      return false;
   }
   ui_print(ui_active_window_name(),
      "Usage: /sdr open SERIAL CENTER_HZ TUNE_HZ AM|NFM | /sdr status | /sdr close");
   return false;
}
