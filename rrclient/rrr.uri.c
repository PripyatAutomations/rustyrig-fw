// SPDX-License-Identifier: GPL-2.0-only
/* Desktop URI parsing and one-instance delivery, without a GTK dependency. */
#include <rrclient/rrr.uri.h>
#include <rrclient/local.bridge.h>
#include <rrclient/rrclient.h>
#include <rrclient/ui.h>
#include <librustyaxe/core.h>
#include <glib.h>
#ifndef _WIN32
#include <glib-unix.h>
#endif
#include <string.h>
#include <math.h>
#ifndef _WIN32
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/file.h>
#include <errno.h>
#endif

typedef struct {
   guint64 hz;
   char mode[16];
} RRRRequest;
static gboolean parse_link(const char *raw, RRRRequest *request) {
   if (!raw || strlen(raw) > 2048 || !g_utf8_validate(raw, -1, NULL)) {
      return FALSE;
   }
   GUri *uri = g_uri_parse(raw, G_URI_FLAGS_NONE, NULL);
   if (!uri) {
      return FALSE;
   }
   const char *scheme = g_uri_get_scheme(uri), *host = g_uri_get_host(uri);
   gboolean ok = scheme && !g_ascii_strcasecmp(scheme, "rrr") && host && !g_ascii_strcasecmp(host, "tune-in") && !g_uri_get_userinfo(uri) &&
                 g_uri_get_port(uri) == -1 && !g_uri_get_fragment(uri);
   const char *path = g_uri_get_path(uri);
   const char *query = g_uri_get_query(uri);
   gchar *fields = g_strconcat(path ? path : "", query ? "&" : "", query ? query : "", NULL);
   gchar **parts = g_strsplit_set(fields, "/&", -1);
   guint seen = 0;
   memset(request, 0, sizeof(*request));
   g_strlcpy(request->mode, "USB", sizeof(request->mode));
   for (int i = 0; ok && parts[i]; i++) {
      if (!*parts[i]) {
         continue;
      }
      gchar **pair = g_strsplit(parts[i], "=", 2);
      gchar *value = pair[0] && pair[1] ? g_uri_unescape_string(pair[1], NULL) : NULL;
      guint field = 0;
      if (!g_strcmp0(pair[0], "freq")) {
         field = 1;
      } else if (!g_strcmp0(pair[0], "mode")) {
         field = 2;
      } else if (!g_strcmp0(pair[0], "type")) {
         field = 4;
      } else if (!g_strcmp0(pair[0], "hz")) {
         field = 8;
      }
      if (!field || !value || !*value || (seen & field)) {
         ok = FALSE;
      }
      seen |= field;
      if (ok && field == 1) {
         gchar *end = NULL;
         double khz = g_ascii_strtod(value, &end);
         if (!end || *end || !isfinite(khz) || khz < 1 || khz > 30000) {
            ok = FALSE;
         } else {
            request->hz = (guint64)llround(khz * 1000);
         }
      } else if (ok && field == 8) {
         gchar *end = NULL;
         guint64 hz = g_ascii_strtoull(value, &end, 10);
         if (!*value || !end || *end || hz < 1000 || hz > 30000000) {
            ok = FALSE;
         } else {
            request->hz = hz;
         }
      } else if (ok && field == 2) {
         static const char *const modes[] = {"usb", "usn", "lsb", "lsn", "am",  "amn",  "amw",  "sam", "sal",
                                             "sau", "sas", "qam", "cw",  "cwn", "nbfm", "nnfm", "iq"};
         gboolean valid = FALSE;
         for (guint m = 0; m < G_N_ELEMENTS(modes); m++) {
            if (!g_ascii_strcasecmp(value, modes[m])) {
               valid = TRUE;
               break;
            }
         }
         if (!valid) {
            ok = FALSE;
         } else {
            g_strlcpy(request->mode, value, sizeof(request->mode));
         }
      } else if (ok && field == 4) {
         if (g_ascii_strcasecmp(value, "kiwisdr") && g_ascii_strcasecmp(value, "kiwi")) {
            ok = FALSE;
         }
      }
      g_free(value);
      g_strfreev(pair);
   }
   ok = ok && request->hz && (seen & 4) && !(seen & 1 && seen & 8);
   g_strfreev(parts);
   g_free(fields);
   g_uri_unref(uri);
   return ok;
}
bool rrclient_rrr_validate(const char *uri) {
   RRRRequest request;
   return parse_link(uri, &request);
}
bool rrclient_rrr_open(const char *uri) {
   RRRRequest req;
   if (!parse_link(uri, &req)) {
      return FALSE;
   }
   return rrclient_local_bridge_kiwi_tune_or_random(req.hz, req.mode);
}
#ifndef _WIN32
static int receiver_fd = -1, claim_fd = -1;
static GSource *receiver_source;
static char *receiver_path;
static char *socket_path(void) {
   const char *runtime = g_getenv("XDG_RUNTIME_DIR");
   char *folder =
      runtime && *runtime ? g_build_filename(runtime, "rustyrig", "rrr-ipc", NULL) : g_build_filename(g_get_user_cache_dir(), "rustyrig", "rrr-ipc", NULL);
   if (g_mkdir_with_parents(folder, 0700) < 0) {
      g_free(folder);
      return NULL;
   }
   struct stat st;
   if (lstat(folder, &st) < 0 || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077)) {
      g_free(folder);
      return NULL;
   }
   char *path = g_build_filename(folder, "rrclient-rrr.sock", NULL);
   g_free(folder);
   if (strlen(path) >= sizeof(((struct sockaddr_un *)0)->sun_path)) {
      g_free(path);
      return NULL;
   }
   return path;
}
/* Claim before configuration/module startup, so simultaneous browser clicks
 * cannot both launch a GTK client while the socket is being initialized. */
bool rrclient_rrr_claim(void) {
   if (claim_fd >= 0) {
      return TRUE;
   }
   char *sock = socket_path();
   if (!sock) {
      return FALSE;
   }
   char *lock = g_strconcat(sock, ".lock", NULL);
   int fd = open(lock, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
   g_free(lock);
   g_free(sock);
   if (fd < 0) {
      return FALSE;
   }
   struct stat st;
   if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077) || flock(fd, LOCK_EX | LOCK_NB) < 0) {
      close(fd);
      return FALSE;
   }
   claim_fd = fd;
   return TRUE;
}
bool rrclient_rrr_forward_retry(const char *uri) {
   if (!rrclient_rrr_validate(uri)) {
      return FALSE;
   }
   /* The owner may be loading its config before the socket is ready.
    * Wait in the short-lived launcher, never inside the existing GUI. */
   for (int i = 0; i < 40; i++) {
      if (rrclient_rrr_forward(uri)) {
         return TRUE;
      }
      g_usleep(100000);
   }
   return FALSE;
}
bool rrclient_rrr_forward(const char *uri) {
   if (!rrclient_rrr_validate(uri)) {
      return FALSE;
   }
   char *path = socket_path();
   if (!path) {
      return FALSE;
   }
   int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
   struct sockaddr_un addr = {.sun_family = AF_UNIX};
   g_strlcpy(addr.sun_path, path, sizeof(addr.sun_path));
   gboolean success = fd >= 0 && sendto(fd, uri, strlen(uri), 0, (struct sockaddr *)&addr, sizeof(addr)) == (ssize_t)strlen(uri);
   if (fd >= 0) {
      close(fd);
   }
   g_free(path);
   return success;
}
static gboolean receive_link(gint fd, GIOCondition cond, gpointer data) {
   (void)data;
   if (!(cond & G_IO_IN)) {
      return G_SOURCE_CONTINUE;
   }
   for (int n = 0; n < 8; n++) {
      char buf[2049];
      ssize_t length = recv(fd, buf, sizeof(buf) - 1, MSG_DONTWAIT);
      if (length < 0 && errno == EAGAIN) {
         break;
      }
#if EWOULDBLOCK != EAGAIN
      if (length < 0 && errno == EWOULDBLOCK) {
         break;
      }
#endif
      if (length <= 0) {
         break;
      }
      buf[length] = 0;
      if (memchr(buf, 0, length) || !rrclient_rrr_open(buf)) {
         ui_print(NULL, "Rejected invalid or unavailable rrr:// tune request");
      }
   }
   return G_SOURCE_CONTINUE;
}
void rrclient_rrr_listen(void) {
   if (receiver_fd >= 0 || claim_fd < 0) {
      return;
   }
   char *path = socket_path();
   if (!path) {
      return;
   }
   int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
   struct sockaddr_un addr = {.sun_family = AF_UNIX};
   g_strlcpy(addr.sun_path, path, sizeof(addr.sun_path));
   int bound = fd >= 0 ? bind(fd, (struct sockaddr *)&addr, sizeof(addr)) : -1;
   if (bound < 0 && errno == EADDRINUSE) {
      /* A crash can leave an inode. Never delete an active listener. */
      int probe = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
      if (probe >= 0 && connect(probe, (struct sockaddr *)&addr, sizeof(addr)) < 0 && errno == ECONNREFUSED) {
         struct stat st;
         if (lstat(path, &st) == 0 && S_ISSOCK(st.st_mode) && st.st_uid == geteuid()) {
            unlink(path);
         }
         bound = bind(fd, (struct sockaddr *)&addr, sizeof(addr));
      }
      if (probe >= 0) {
         close(probe);
      }
   }
   if (fd < 0 || bound < 0) {
      if (fd >= 0) {
         close(fd);
      }
      g_free(path);
      return;
   }
   /* fchmod on an unnamed socket is not portable; the pathname is protected
    * by the private 0700 directory. */
   struct stat st;
   if (lstat(path, &st) < 0 || !S_ISSOCK(st.st_mode)) {
      close(fd);
      g_free(path);
      return;
   }
   chmod(path, 0600);
   receiver_fd = fd;
   receiver_path = path;
   receiver_source = g_unix_fd_source_new(fd, G_IO_IN);
   g_source_set_callback(receiver_source, (GSourceFunc)receive_link, NULL, NULL);
   g_source_attach(receiver_source, rrclient_core_context());
}
void rrclient_rrr_shutdown(void) {
   if (receiver_source) {
      g_source_destroy(receiver_source);
      g_source_unref(receiver_source);
      receiver_source = NULL;
   }
   if (receiver_fd >= 0) {
      close(receiver_fd);
      receiver_fd = -1;
   }
   if (receiver_path) {
      unlink(receiver_path);
      g_clear_pointer(&receiver_path, g_free);
   }
   if (claim_fd >= 0) {
      flock(claim_fd, LOCK_UN);
      close(claim_fd);
      claim_fd = -1;
   }
}
#else
bool rrclient_rrr_claim(void) {
   return TRUE;
}
bool rrclient_rrr_forward_retry(const char *uri) {
   (void)uri;
   return FALSE;
}
bool rrclient_rrr_forward(const char *uri) {
   (void)uri;
   return FALSE;
}
void rrclient_rrr_listen(void) {
}
void rrclient_rrr_shutdown(void) {
}
#endif
