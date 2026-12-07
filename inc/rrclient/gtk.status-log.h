// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_GTK_STATUS_LOG_H
#define RRCLIENT_GTK_STATUS_LOG_H
#include <gtk/gtk.h>
#include <librustyaxe/core.h>
#include <string.h>
/* Attach once when creating an actual message/status label. This observes
 * subsequent changes from every code path, including asynchronous callbacks.
 * Repeated redraws are deduplicated, and very fast telemetry uses the
 * caller's LOG_CRAZY or LOG_BLITZKREIG priority instead of filling logs. */
static void rr_gtk_status_label_changed(GObject *object, GParamSpec *property, gpointer unused) {
   (void)property; (void)unused;
   const char *message=gtk_label_get_text(GTK_LABEL(object));
   if (!message || !*message) return;
   const char *old=g_object_get_data(object,"rr-status-last");
   if (old && !strcmp(old,message)) return;
   g_object_set_data_full(object,"rr-status-last",g_strdup(message),g_free);
   const char *domain=g_object_get_data(object,"rr-status-domain");
   int priority=GPOINTER_TO_INT(g_object_get_data(object,"rr-status-priority"));
   /* Errors remain visible at WARN even when emitted from a high-rate
    * status widget. Normal telemetry retains its configured verbosity. */
   if (g_strrstr(message,"failed") || g_strrstr(message,"Failed") ||
       g_strrstr(message,"error") || g_strrstr(message,"Error") ||
       g_strrstr(message,"Unable") || g_strrstr(message,"Invalid") ||
       g_strrstr(message,"denied") || g_strrstr(message,"Denied") ||
       g_strrstr(message,"unavailable") || g_strrstr(message,"timeout") ||
       g_strrstr(message,"timed out") || g_strrstr(message,"Cannot") ||
       g_strrstr(message,"Could not"))
      priority=LOG_WARN;
   Log((logpriority_t)(priority?priority:LOG_INFO),domain?domain:"gtk.status","%s",message);
}
static inline void rr_gtk_status_watch(GtkWidget *label,const char *domain,logpriority_t priority) {
   if (!label || !GTK_IS_LABEL(label)) return;
   GObject *obj=G_OBJECT(label);
   g_object_set_data_full(obj,"rr-status-domain",g_strdup(domain?domain:"gtk.status"),g_free);
   g_object_set_data(obj,"rr-status-priority",GINT_TO_POINTER((int)priority));
   if (g_object_get_data(obj,"rr-status-watching")) return;
   g_object_set_data(obj,"rr-status-watching",GINT_TO_POINTER(1));
   g_signal_connect(obj,"notify::label",G_CALLBACK(rr_gtk_status_label_changed),NULL);
   rr_gtk_status_label_changed(obj,NULL,NULL);
}
#endif
