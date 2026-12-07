// SPDX-License-Identifier: GPL-2.0-only
// Shared GTK/TUI SDR Directory visibility preferences. This is display-only:
// disabling a source never removes its cached rows or favorites.
#ifndef RRCLIENT_RECEIVER_SOURCES_H
#define RRCLIENT_RECEIVER_SOURCES_H
#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>

enum {
   RR_SDR_SOURCE_KIWI = 1u,
   RR_SDR_SOURCE_OPENWEBRX = 2u,
   RR_SDR_SOURCE_MANUAL = 4u,
   RR_SDR_SOURCE_OTHER = 8u,
   RR_SDR_SOURCE_CLUSTER = 16u,
   RR_SDR_SOURCE_SPYSERVER = 32u,
   RR_SDR_SOURCE_ALL = 63u
};

static inline char *rr_sdr_source_prefs_path(void) {
   return g_build_filename(g_get_user_config_dir(), "rustyrig", "receiver-directories.ini", NULL);
}
static inline guint rr_sdr_sources_load(void) {
   char *path = rr_sdr_source_prefs_path();
   GKeyFile *file = g_key_file_new();
   guint mask = RR_SDR_SOURCE_ALL;
   if (g_key_file_load_from_file(file, path, G_KEY_FILE_NONE, NULL)) {
      GError *error = NULL;
      gint value = g_key_file_get_integer(file, "directory", "visible_sources", &error);
      if (!error && value >= 0 && value <= RR_SDR_SOURCE_ALL) {
         /* A saved pre-SpyServer "all" setting should still mean all. */
         mask = (guint)(value == 31 ? RR_SDR_SOURCE_ALL : value);
      }
      g_clear_error(&error);
   }
   g_key_file_unref(file);
   g_free(path);
   return mask;
}
static inline gboolean rr_sdr_sources_save(guint mask) {
   char *path = rr_sdr_source_prefs_path();
   char *parent = g_path_get_dirname(path);
   GKeyFile *file = g_key_file_new();
   g_key_file_set_integer(file, "directory", "visible_sources", (gint)(mask & RR_SDR_SOURCE_ALL));
   gsize length = 0;
   char *data = g_key_file_to_data(file, &length, NULL);
   gboolean ok = !g_mkdir_with_parents(parent, 0700) && g_file_set_contents(path, data, (gssize)length, NULL);
   g_free(data);
   g_key_file_unref(file);
   g_free(parent);
   g_free(path);
   return ok;
}
static inline const char *rr_sdr_platform_label(const char *driver) {
   if (!driver) {
      return "SDR";
   }
   if (!strcmp(driver, "kiwi")) {
      return "KiwiSDR";
   }
   if (!strcmp(driver, "openwebrx")) {
      return "OpenWebRX";
   }
   if (!strcmp(driver, "ubersdr")) {
      return "UberSDR";
   }
   if (!strcmp(driver, "fmdx") || !strcmp(driver, "fm-dx")) {
      return "FM-DX Webserver";
   }
   if (!strcmp(driver, "novasdr")) {
      return "NovaSDR (native audio)";
   }
   if (!strcmp(driver, "sdrlist")) {
      return "SDR List (PhantomSDR / NovaSDR / UberSDR)";
   }
   if (!strcmp(driver, "websdr")) {
      return "WebSDR (browser)";
   }
   if (!strcmp(driver, "phantomsdr")) {
      return "PhantomSDR";
   }
   if (!strcmp(driver, "novasdr")) {
      return "NovaSDR";
   }
   if (!strcmp(driver, "vertexsdr")) {
      return "VertexSDR";
   }
   if (!strcmp(driver, "web888") || !strcmp(driver, "web-888")) {
      return "Web-888";
   }
   if (!strcmp(driver, "cluster") || !strcmp(driver, "rtl_cluster")) {
      return "Cluster";
   }
   if (!strcmp(driver, "rtl_tcp")) {
      return "rtl_tcp";
   }
   if (!strcmp(driver, "spyserver") || !strcmp(driver, "airspy")) {
      return "Airspy / SpyServer";
   }
   if (!strcmp(driver, "sdrpp") || !strcmp(driver, "sdrpp_server")) {
      return "SDR++ Server";
   }
   if (!strcmp(driver, "soapyremote") || !strcmp(driver, "soapy_remote")) {
      return "SoapyRemote";
   }
   if (!strcmp(driver, "ka9q") || !strcmp(driver, "ka9q-radio")) {
      return "KA9Q-radio";
   }
   return driver;
}
static inline guint rr_sdr_source_for(const char *driver, gboolean manual) {
   if (driver && (!strcmp(driver, "cluster") || !strcmp(driver, "rtl_cluster"))) {
      return RR_SDR_SOURCE_CLUSTER;
   }
   if (manual) {
      return RR_SDR_SOURCE_MANUAL;
   }
   if (driver && !strcmp(driver, "kiwi")) {
      return RR_SDR_SOURCE_KIWI;
   }
   if (driver && !strcmp(driver, "openwebrx")) {
      return RR_SDR_SOURCE_OPENWEBRX;
   }
   if (driver && !strcmp(driver, "spyserver")) {
      return RR_SDR_SOURCE_SPYSERVER;
   }
   return RR_SDR_SOURCE_OTHER;
}
static inline gboolean rr_sdr_source_visible(const char *driver, gboolean manual, guint mask) {
   return (mask & rr_sdr_source_for(driver, manual)) != 0;
}
#endif
