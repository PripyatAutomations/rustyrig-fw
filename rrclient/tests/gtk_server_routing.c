// SPDX-License-Identifier: GPL-2.0-only
/* Server Routing request/selection isolation; no live cluster required. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <gtk/gtk.h>
#include <librustyaxe/core.h>
#include <librustyui/confirm.h>
#include <rrclient/gtk/gtk.graph.h>
static unsigned graph_draw_calls,graph_draw_nodes,graph_draw_edges;
void rr_gtk_graph_draw(cairo_t *cr,const rr_gtk_graph_node_t *nodes,
                       guint node_count,const rr_gtk_graph_edge_t *edges,
                       guint edge_count) {
   (void)cr;
   assert(nodes && edges && node_count>=5 && edge_count<=4);
   graph_draw_calls++;
   graph_draw_nodes=node_count;
   graph_draw_edges=edge_count;
}
static gboolean allow_confirmation=TRUE;
static gboolean test_confirm(GtkWindow *parent,const rrui_confirm_spec_t *spec) {
   (void)parent;
   assert(rrui_confirm_valid(spec));
   assert(spec->severity==RRUI_CONFIRM_PRIVILEGED);
   return allow_confirmation;
}
#define rr_gtk_confirm_operation test_confirm
#include <rrclient/gtk/gtk.server-routing.c>

static const char *last_profile, *last_action;
static char last_tail[2048];
static unsigned requests;
static gboolean allow_requests=TRUE;

const char *rrclient_connection_iter(unsigned index) {
   return index==0?"node-a":index==1?"node-b":NULL;
}
const char *gtk_admin_selected_profile(void) { return "node-a"; }
const char *rrclient_selected_server(void) { return "node-a"; }
bool gtk_admin_command_event(GtkWidget *label,const char *profile,
                             const char *action,const char *tail,
                             const char *target,dict *fields) {
   (void)label;(void)target;(void)fields;
   g_strlcpy(last_tail,tail?tail:"",sizeof(last_tail));
   last_profile=profile;
   last_action=action;
   requests++;
   return allow_requests;
}
gchar *rr_logic_canvas_export(void) { return g_strdup("graph"); }
gboolean rr_logic_canvas_import(const char *text) { (void)text;return TRUE; }
bool rr_control_graph_text_validate(const char *text,char **error) {
   (void)error;
   return text && *text;
}
static void reply(const char *profile,const char *revision,gboolean writable,
                  const char *data) {
   dict *row=dict_new();
   dict_add(row,"revision",revision);
   dict_add(row,"writable",writable?"true":"false");
   dict_add(row,"data",data);
   assert(gtk_server_routing_result("server-routing","snapshot",row,profile));
   dict_free(row);
}
static void audio_reply(const char *profile,const char *revision,
                        gboolean writable,gboolean remote,gboolean serial) {
   dict *row=dict_new();
   char data[256];
   g_snprintf(data,sizeof(data),
      "[audio-routing]\nversion=1\n"
      "rig_rx_remote_rx=%s\nrig_rx_serial_rx=%s\n",
      remote?"true":"false",serial?"true":"false");
   dict_add(row,"revision",revision);
   dict_add(row,"writable",writable?"true":"false");
   dict_add(row,"data",data);
   assert(gtk_server_routing_result("server-audio-routing","snapshot",row,profile));
   dict_free(row);
}
static void choose(const char *name) {
   gtk_entry_set_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(server_entry))),name);
   /* Exercise the real editable-combo changed signal; do not call handler. */
}
static void check_text(const char *want) {
   gchar *value=editor_text();
   assert(!strcmp(value,want));
   g_free(value);
}
int main(void) {
   if(!gtk_init_check(NULL,NULL)) {
      puts("SKIP: GTK display unavailable");
      return 0;
   }
   GtkWidget *page=gtk_server_routing_page();
   assert(page && save_button && !gtk_widget_get_sensitive(save_button));
   assert(!strcmp(selected(),"node-a"));
   assert(audio_remote_check && audio_serial_check && audio_save_button);
   assert(!audio_loaded && !gtk_widget_get_sensitive(audio_save_button));
   audio_fetch(NULL,NULL);
   assert(requests==1 && !strcmp(last_action,"audio-routing-get"));
   audio_reply("node-b","2",TRUE,FALSE,FALSE);
   assert(!audio_loaded);
   audio_reply("node-a","3",TRUE,TRUE,FALSE);
   assert(audio_loaded && audio_editable && audio_revision==3);
   cairo_surface_t *surface=cairo_image_surface_create(CAIRO_FORMAT_ARGB32,620,340);
   cairo_t *cr=cairo_create(surface);
   audio_draw(audio_canvas,cr,NULL);
   assert(graph_draw_calls==1 && graph_draw_nodes==5 && graph_draw_edges==2);
   dict *rig_row=dict_new();
   dict_add(rig_row,"id","a1234567-1234-1234-1234-123456789abc");
   dict_add(rig_row,"alias","rig0");
   dict_add(rig_row,"rx_configured","true");
   dict_add(rig_row,"tx_configured","true");
   assert(gtk_server_routing_result("server-audio-routing","rig",rig_row,"node-a"));
   dict_free(rig_row);
   audio_draw(audio_canvas,cr,NULL);
   assert(graph_draw_calls==2 && graph_draw_nodes==6);
   assert(audio_rigs && audio_rigs->len==1);
   assert(!strcmp(((rr_server_audio_rig_view_t *)g_ptr_array_index(
      audio_rigs,0))->alias,"rig0"));
   cairo_destroy(cr);
   cairo_surface_destroy(surface);
   assert(gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(audio_remote_gain))==100);
   assert(gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(audio_serial_gain))==100);
   assert(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(audio_remote_check)));
   assert(!gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(audio_serial_check)));
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(audio_serial_check),TRUE);
   gtk_spin_button_set_value(GTK_SPIN_BUTTON(audio_remote_gain),75);
   assert(gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(audio_remote_gain))==75);
   allow_confirmation=FALSE;
   audio_save(NULL,NULL);
   assert(requests==1);
   allow_confirmation=TRUE;
   audio_save(NULL,NULL);
   assert(requests==2 && !strcmp(last_action,"audio-routing-put"));
   assert(strstr(last_tail,"version=2"));
   assert(strstr(last_tail,"remote_gain_percent=75"));
   assert(strstr(last_tail,"serial_gain_percent=100"));
   choose("node-b");
   assert(!audio_loaded && !gtk_widget_get_sensitive(audio_save_button));
   assert(audio_rigs && audio_rigs->len==0);
   dict *stale_rig=dict_new();
   dict_add(stale_rig,"id","stale-rig");
   dict_add(stale_rig,"alias","old-rig");
   assert(gtk_server_routing_result("server-audio-routing","rig",
                                    stale_rig,"node-a"));
   assert(audio_rigs->len==0);
   dict_free(stale_rig);
   audio_reply("node-a","4",TRUE,TRUE,TRUE);
   assert(!audio_loaded);
   audio_fetch(NULL,NULL);
   assert(requests==3 && !strcmp(last_profile,"node-b"));
   audio_reply("node-b","5",FALSE,FALSE,TRUE);
   assert(audio_loaded && !audio_editable);
   assert(!gtk_widget_get_sensitive(audio_save_button));
   audio_save(NULL,NULL);
   assert(requests==3);
   choose("node-a");

   fetch(NULL,NULL);
   assert(requests==4 && !strcmp(last_profile,"node-a") &&
          !strcmp(last_action,"routing-get"));
   reply("node-a","7",TRUE,"first");
   assert(loaded && may_edit && current_revision==7);
   assert(gtk_widget_get_sensitive(save_button));
   check_text("first");

   choose("node-b");
   assert(!loaded && !may_edit && current_revision==0);
   assert(!gtk_widget_get_sensitive(save_button));
   reply("node-a","8",TRUE,"stale");
   assert(!loaded && !gtk_widget_get_sensitive(save_button));
   check_text("first");
   fetch(NULL,NULL);
   assert(requests==5 && !strcmp(last_profile,"node-b"));
   reply("node-a","9",TRUE,"stale");
   assert(!loaded);
   reply("node-b","10",FALSE,"readonly");
   assert(loaded && !may_edit && current_revision==10);
   assert(!gtk_widget_get_sensitive(save_button));
   check_text("readonly");

   store(NULL,NULL);
   assert(requests==5); /* read-only server cannot be saved */
   choose("node-a");
   reply("node-b","11",TRUE,"stale");
   assert(!loaded);
   allow_requests=FALSE;
   fetch(NULL,NULL);
   assert(requests==6 && !*requested_profile);
   reply("node-a","12",TRUE,"stale");
   assert(!loaded);
   allow_requests=TRUE;
   fetch(NULL,NULL);
   reply("node-a","13",TRUE,"final");
   assert(loaded && may_edit && current_revision==13);
   allow_confirmation=FALSE;
   store(NULL,NULL);
   assert(requests==7);
   allow_confirmation=TRUE;
   store(NULL,NULL);
   assert(requests==8 && !strcmp(last_action,"routing-put") &&
          !strcmp(last_profile,"node-a"));
   gtk_widget_destroy(page);
   puts("PASS: server Routing selection, stale replies, read-only and rejected refresh");
   return 0;
}
