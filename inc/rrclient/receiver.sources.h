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
   RR_SDR_SOURCE_CLUSTER = 16u,
   RR_SDR_SOURCE_SPYSERVER = 32u,
   RR_SDR_SOURCE_UBERSDR = 1u << 6,
   RR_SDR_SOURCE_FMDX = 1u << 7,
   RR_SDR_SOURCE_SDRLIST = 1u << 8,
   RR_SDR_SOURCE_SDRX = 1u << 9,
   RR_SDR_SOURCE_RECEIVERBOOK = 1u << 10,
   RR_SDR_SOURCE_NOVASDR = 1u << 11,
   RR_SDR_SOURCE_PHANTOMSDR = 1u << 12,
   RR_SDR_SOURCE_WEB888 = 1u << 13,
   RR_SDR_SOURCE_WEBSDR = 1u << 14,
   RR_SDR_SOURCE_VERTEXSDR = 1u << 15,
   RR_SDR_SOURCE_RTL_TCP = 1u << 16,
   RR_SDR_SOURCE_SDRPP = 1u << 17,
   RR_SDR_SOURCE_SOAPYREMOTE = 1u << 18,
   RR_SDR_SOURCE_KA9Q = 1u << 19,
   RR_SDR_SOURCE_CQDX = 1u << 20,
   RR_SDR_SOURCE_RECEIVERBOOK_KIWI = 1u << 21,
   RR_SDR_SOURCE_ALL = ((1u << 22) - 1u) & ~8u
};
typedef struct {
   const char *id, *label;
   guint flag;
} rr_sdr_source_option_t;
/* Shared presentation and save bit definitions: GTK and TUI consume this list. */
static const rr_sdr_source_option_t rr_sdr_source_options[] = {
   {"kiwi", "KiwiSDR / AetherSDR", RR_SDR_SOURCE_KIWI},
   {"openwebrx", "OpenWebRX / OpenWebRX+", RR_SDR_SOURCE_OPENWEBRX},
   {"spyserver", "SpyServer / Airspy", RR_SDR_SOURCE_SPYSERVER},
   {"fmdx", "FM-DX Webserver", RR_SDR_SOURCE_FMDX},
   {"ubersdr", "UberSDR", RR_SDR_SOURCE_UBERSDR},
   {"sdrlist", "SDR List", RR_SDR_SOURCE_SDRLIST},
   {"sdrx", "SDRx", RR_SDR_SOURCE_SDRX},
   {"receiverbook", "Receiverbook OpenWebRX", RR_SDR_SOURCE_RECEIVERBOOK},
   {"receiverbook-kiwi", "Receiverbook KiwiSDR", RR_SDR_SOURCE_RECEIVERBOOK_KIWI},
   {"cqdx", "CQDX KiwiSDR", RR_SDR_SOURCE_CQDX},
   {"novasdr", "NovaSDR", RR_SDR_SOURCE_NOVASDR},
   {"phantomsdr", "PhantomSDR", RR_SDR_SOURCE_PHANTOMSDR},
   {"web888", "Web-888", RR_SDR_SOURCE_WEB888},
   {"websdr", "WebSDR", RR_SDR_SOURCE_WEBSDR},
   {"vertexsdr", "VertexSDR", RR_SDR_SOURCE_VERTEXSDR},
   {"rtl_tcp", "rtl_tcp", RR_SDR_SOURCE_RTL_TCP},
   {"sdrpp", "SDR++ Server", RR_SDR_SOURCE_SDRPP},
   {"soapyremote", "SoapyRemote", RR_SDR_SOURCE_SOAPYREMOTE},
   {"ka9q", "KA9Q-radio", RR_SDR_SOURCE_KA9Q},
   {"manual", "Manual / Local", RR_SDR_SOURCE_MANUAL},
   {"cluster", "Cluster (shared receivers)", RR_SDR_SOURCE_CLUSTER}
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
      gint value = g_key_file_get_integer(file,"directory","visible_sources_v3",&error);
      if (error) {
         g_clear_error(&error);
         value = g_key_file_get_integer(file,"directory","visible_sources_v2",&error);
         if (!error && value >= 0)
            mask = ((guint)value & RR_SDR_SOURCE_ALL) |
                   RR_SDR_SOURCE_CQDX | RR_SDR_SOURCE_RECEIVERBOOK_KIWI;
      } else if (value >= 0 && (guint)value <= RR_SDR_SOURCE_ALL)
         mask = (guint)value & RR_SDR_SOURCE_ALL;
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
   /* New, independently selectable provider bits deliberately replace the old
    * "Other providers" aggregate; unrelated settings in this file survive. */
   g_key_file_load_from_file(file, path, G_KEY_FILE_NONE, NULL);
   g_key_file_set_integer(file, "directory", "visible_sources_v2", (gint)(mask & RR_SDR_SOURCE_ALL));
   g_key_file_set_integer(file, "directory", "visible_sources_v3", (gint)(mask & RR_SDR_SOURCE_ALL));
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
   if (driver && (!strcmp(driver, "cluster") || !strcmp(driver, "rtl_cluster"))) return RR_SDR_SOURCE_CLUSTER;
   if (manual) return RR_SDR_SOURCE_MANUAL;
   if (!driver) return 0;
   if (!strcmp(driver, "kiwi")) return RR_SDR_SOURCE_KIWI;
   if (!strcmp(driver, "openwebrx")) return RR_SDR_SOURCE_OPENWEBRX;
   if (!strcmp(driver, "spyserver") || !strcmp(driver, "airspy")) return RR_SDR_SOURCE_SPYSERVER;
   if (!strcmp(driver, "fmdx") || !strcmp(driver, "fm-dx")) return RR_SDR_SOURCE_FMDX;
   if (!strcmp(driver, "ubersdr")) return RR_SDR_SOURCE_UBERSDR;
   if (!strcmp(driver, "sdrlist")) return RR_SDR_SOURCE_SDRLIST;
   if (!strcmp(driver, "sdrx")) return RR_SDR_SOURCE_SDRX;
   if (!strcmp(driver, "receiverbook")) return RR_SDR_SOURCE_RECEIVERBOOK;
   if (!strcmp(driver, "receiverbook-kiwi")) return RR_SDR_SOURCE_RECEIVERBOOK_KIWI;
   if (!strcmp(driver, "cqdx")) return RR_SDR_SOURCE_CQDX;
   if (!strcmp(driver, "novasdr")) return RR_SDR_SOURCE_NOVASDR;
   if (!strcmp(driver, "phantomsdr")) return RR_SDR_SOURCE_PHANTOMSDR;
   if (!strcmp(driver, "web888") || !strcmp(driver, "web-888")) return RR_SDR_SOURCE_WEB888;
   if (!strcmp(driver, "websdr")) return RR_SDR_SOURCE_WEBSDR;
   if (!strcmp(driver, "vertexsdr")) return RR_SDR_SOURCE_VERTEXSDR;
   if (!strcmp(driver, "rtl_tcp")) return RR_SDR_SOURCE_RTL_TCP;
   if (!strcmp(driver, "sdrpp") || !strcmp(driver, "sdrpp_server")) return RR_SDR_SOURCE_SDRPP;
   if (!strcmp(driver, "soapyremote") || !strcmp(driver, "soapy_remote")) return RR_SDR_SOURCE_SOAPYREMOTE;
   if (!strcmp(driver, "ka9q") || !strcmp(driver, "ka9q-radio")) return RR_SDR_SOURCE_KA9Q;
   return 0; /* No guessed category for an unknown provider. */
}
/* Both the source-directory and actual receiver type may be independently
 * hidden: SDRx lists SpyServer devices, Receiverbook lists OpenWebRX devices,
 * and SDR List can contain several receiver protocols. */
static inline gboolean rr_sdr_source_visible(const char *driver, const char *catalog, gboolean manual, guint mask) {
   guint type = rr_sdr_source_for(driver, manual);
   if (type && !(mask & type))
      return FALSE;
   if (!manual && catalog && *catalog) {
      guint origin = rr_sdr_source_for(catalog, FALSE);
      if (origin && !(mask & origin))
         return FALSE;
   }
   return TRUE;
}

#endif
