// SPDX-License-Identifier: GPL-2.0-only
/* Server-owned graph configuration editor. Uses the same validated neutral
 * graph snapshot as the client and the existing admin request transport.
 * Deliberately does not expose a GTK-thread path to physical PTT. */
#include "gtk.server-routing.h"
#include "gtk.confirm.h"
#include "gtk.admin.command.h"
#include "gtk.control-graph.h"
#include "gtk.graph.h"
#include <rrclient/connman.h>
#include <rrclient/control.graph.h>
#include <rrclient/audio.route.model.h>
#include <glib.h>
#include <string.h>

static GtkWidget *server_entry,*editor,*status,*revision_label,*save_button;
static GtkWidget *control_preview;
static const char *selected(void);
static gboolean pipeline_result(const char *action,dict *row,const char *profile);
/* These are a remote view of the server graph; no local audio route is
 * mutated by the checkboxes. Save sends a revision-checked server request. */
static GtkWidget *audio_remote_check,*audio_serial_check,*audio_canvas;
static GtkWidget *audio_remote_gain,*audio_serial_gain;
static GtkWidget *audio_status,*audio_revision_label,*audio_save_button;
static GtkWidget *audio_port_catalog;
static guint audio_port_count;
static gint64 audio_revision;
static gboolean audio_loaded,audio_editable;
static char audio_profile[128];
static gboolean audio_updating;
typedef struct {
   char id[64],alias[64];
   bool has_rx,has_tx;
   unsigned hq_rate;
   bool pulse;
} rr_server_audio_rig_view_t;
static GPtrArray *audio_rigs;
static void audio_rigs_clear(void) {
   if(!audio_rigs) { audio_rigs=g_ptr_array_new_with_free_func(g_free); }
   else { g_ptr_array_set_size(audio_rigs,0); }
   if(audio_canvas) {
      gtk_widget_set_size_request(audio_canvas,760,340);
      gtk_widget_queue_draw(audio_canvas);
   }
}
static void audio_rig_update(dict *row) {
   const char *id=dict_get(row,"id","");
   const char *alias=dict_get(row,"alias","");
   if(!*id || !*alias || strlen(id)>=64 || strlen(alias)>=64) { return; }
   if(!audio_rigs) { audio_rigs_clear(); }
   for(guint i=0;i<audio_rigs->len;i++) {
      rr_server_audio_rig_view_t *existing=g_ptr_array_index(audio_rigs,i);
      if(!strcmp(existing->id,id)) { return; }
   }
   rr_server_audio_rig_view_t *view=g_new0(rr_server_audio_rig_view_t,1);
   g_strlcpy(view->id,id,sizeof(view->id));
   g_strlcpy(view->alias,alias,sizeof(view->alias));
   view->has_rx=!strcmp(dict_get(row,"rx_configured","false"),"true");
   view->has_tx=!strcmp(dict_get(row,"tx_configured","false"),"true");
   const char *rate=dict_get(row,"device_rate_hz","0");
   view->hq_rate=(unsigned)g_ascii_strtoull(rate,NULL,10);
   if(view->hq_rate!=44100 && view->hq_rate!=48000) {
      view->hq_rate=0;
   }
   view->pulse=!strcmp(dict_get(row,"device_backend",""),"pulse");
   g_ptr_array_add(audio_rigs,view);
   if(audio_canvas) {
      /* Each rig occupies a full band: controls, codec endpoints and
       * ordinary capture/playback blocks. Reserve the actual canvas height
       * rather than clipping all but the first row. */
      gtk_widget_set_size_request(audio_canvas,760,
         MAX(340,400+(int)audio_rigs->len*330));
      gtk_widget_queue_draw(audio_canvas);
   }
}
/* The server patchbay shares the client renderer, typed pin geometry and
 * hit testing. Only supported paths are executable; all four editable
 * connections correspond to real rrserver PCM callback branches. */
enum {
   SB_RIG,SB_CAPTURE,SB_RX_HQ,SB_RX_SRC,SB_RX_16,SB_GAIN_CODEC,
   SB_TX_CODEC,SB_GAIN_SERIAL,SB_SERIAL,SB_RX_CODEC,SB_TX_16,
   SB_TX_SRC,SB_TX_HQ,SB_PLAYBACK,SB_COUNT
};
typedef struct {
   const char *name,*title;
   double x,y;
   rr_gtk_graph_io_t io;
} server_block_spec_t;
static const server_block_spec_t server_specs[SB_COUNT]={
   {"rig","Rig controls",40.,220.,RR_GTK_GRAPH_IO_BOTH},
   {"device.capture","Audio capture",40.,25.,RR_GTK_GRAPH_IO_SOURCE},
   {"mix.rx.hq","RX HQ mixer",230.,25.,RR_GTK_GRAPH_IO_BOTH},
   {"src.rx","HQ → 16k SRC",420.,25.,RR_GTK_GRAPH_IO_BOTH},
   {"mix.rx.16","RX 16k mixer",610.,25.,RR_GTK_GRAPH_IO_BOTH},
   {"gain.codec","Remote RX gain",800.,25.,RR_GTK_GRAPH_IO_BOTH},
   {"tx.codec","TX codec fan-out",990.,25.,RR_GTK_GRAPH_IO_SINK},
   {"gain.serial","Serial RX gain",800.,168.,RR_GTK_GRAPH_IO_BOTH},
   {"serial.rx","Serial decoder",990.,168.,RR_GTK_GRAPH_IO_SINK},
   {"rx.codec","RX codec decoder",40.,387.,RR_GTK_GRAPH_IO_SOURCE},
   {"mix.tx.16","TX 16k mixer",230.,387.,RR_GTK_GRAPH_IO_BOTH},
   {"src.tx","16k → HQ SRC",420.,387.,RR_GTK_GRAPH_IO_BOTH},
   {"mix.tx.hq","TX HQ mixer",610.,387.,RR_GTK_GRAPH_IO_BOTH},
   {"device.playback","Audio playback",800.,387.,RR_GTK_GRAPH_IO_SINK}
};
typedef struct {
   rr_gtk_graph_node_t *nodes;
   rr_gtk_graph_port_t *ports;
   rr_gtk_graph_edge_t *edges;
   gchar **ids,**details;
   guint count,edge_count;
} server_audio_view_t;
static rr_audio_route_document_t *audio_document;
static double audio_zoom=1.;
static gint audio_drag_node=-1,audio_drag_source=-1,audio_drag_target=-1;
static double audio_drag_offset_x,audio_drag_offset_y;
static double audio_drag_x,audio_drag_y;
static bool audio_dirty;
static const rr_audio_route_rig_t *audio_override(const char *uuid) {
   if(!audio_document || !uuid) { return NULL; }
   for(unsigned i=0;i<audio_document->rig_count;i++) {
      if(!g_ascii_strcasecmp(audio_document->rigs[i].uuid,uuid)) {
         return &audio_document->rigs[i];
      }
   }
   return NULL;
}
static rr_audio_route_rig_t *audio_edit_override(const char *uuid) {
   if(!audio_document) {
      audio_document=g_new0(rr_audio_route_document_t,1);
      rr_audio_route_document_init(audio_document);
   }
   return rr_audio_route_document_ensure(audio_document,uuid);
}
static rr_audio_route_state_t audio_rig_state(const char *uuid) {
   return rr_audio_route_document_state(audio_document,uuid);
}
static void audio_block_position(guint rig_index,guint slot,double *x,double *y) {
   const rr_server_audio_rig_view_t *rig=g_ptr_array_index(audio_rigs,rig_index);
   const rr_audio_route_rig_t *saved=audio_override(rig->id);
   if(saved && saved->placed[slot]) {
      *x=saved->x[slot];
      *y=saved->y[slot];
   } else {
      *x=server_specs[slot].x;
      *y=server_specs[slot].y+rig_index*575.;
   }
}
static gboolean audio_link_on(const rr_audio_route_state_t *r,
                              guint src,guint dst) {
   if(src==SB_CAPTURE && dst==SB_RX_HQ) { return r->capture_to_rx; }
   if(src==SB_RX_HQ && dst==SB_RX_SRC) { return TRUE; }
   if(src==SB_RX_SRC && dst==SB_RX_16) { return TRUE; }
   if(src==SB_RX_16 && dst==SB_GAIN_CODEC) { return r->remote_rx; }
   if(src==SB_GAIN_CODEC && dst==SB_TX_CODEC) { return TRUE; }
   if(src==SB_RX_16 && dst==SB_GAIN_SERIAL) { return r->serial_rx; }
   if(src==SB_GAIN_SERIAL && dst==SB_SERIAL) { return TRUE; }
   if(src==SB_RX_CODEC && dst==SB_TX_16) { return r->tx_playback; }
   if(src==SB_TX_16 && dst==SB_TX_SRC) { return TRUE; }
   if(src==SB_TX_SRC && dst==SB_TX_HQ) { return TRUE; }
   if(src==SB_TX_HQ && dst==SB_PLAYBACK) { return TRUE; }
   return FALSE;
}
static gboolean audio_link_supported(guint src,guint dst) {
   return (src==SB_CAPTURE && dst==SB_RX_HQ) ||
      (src==SB_RX_16 && (dst==SB_GAIN_CODEC || dst==SB_GAIN_SERIAL)) ||
      (src==SB_RX_CODEC && dst==SB_TX_16);
}
static gboolean audio_link_edit(guint rig_index,guint src,guint dst,
                                gboolean enable) {
   if(!audio_loaded || !audio_editable || !audio_rigs ||
      rig_index>=audio_rigs->len || !audio_link_supported(src,dst)) {
      return FALSE;
   }
   rr_server_audio_rig_view_t *view=g_ptr_array_index(audio_rigs,rig_index);
   rr_audio_route_rig_t *rig=audio_edit_override(view->id);
   if(!rig) { return FALSE; }
   if(src==SB_CAPTURE) {
      if(!view->has_rx) { return FALSE; }
      rig->state.capture_to_rx=enable;
   } else if(dst==SB_GAIN_CODEC) {
      rig->state.remote_rx=enable;
   } else if(dst==SB_GAIN_SERIAL) {
      rig->state.serial_rx=enable;
   } else if(src==SB_RX_CODEC) {
      if(!view->has_tx) { return FALSE; }
      rig->state.tx_playback=enable;
   }
   audio_dirty=TRUE;
   gtk_widget_queue_draw(audio_canvas);
   if(audio_status) {
      gtk_label_set_text(GTK_LABEL(audio_status),
         "PCM cable staged. Apply Routing to change the live server.");
   }
   return TRUE;
}
static void audio_size_canvas(void) {
   if(!audio_canvas) { return; }
   guint rigs=audio_rigs?audio_rigs->len:0;
   gtk_widget_set_size_request(audio_canvas,
      (int)ceil(1200.*audio_zoom),
      (int)ceil(MAX(580.,40.+rigs*575.)*audio_zoom));
   gtk_widget_queue_draw(audio_canvas);
}
static void server_audio_view_clear(server_audio_view_t *view) {
   if(!view) { return; }
   for(guint i=0;i<view->count;i++) {
      g_free(view->ids[i]);
      g_free(view->details[i]);
   }
   g_free(view->ids);g_free(view->details);g_free(view->nodes);
   g_free(view->ports);g_free(view->edges);
   memset(view,0,sizeof(*view));
}
static void server_audio_edge(server_audio_view_t *v,guint rig_index,
                               guint src,guint dst) {
   v->edges[v->edge_count++]=(rr_gtk_graph_edge_t){
      .from=rig_index*SB_COUNT+src,.to=rig_index*SB_COUNT+dst,
      .kind=RR_GTK_GRAPH_NORMAL
   };
}
static void server_audio_view_build(server_audio_view_t *v) {
   memset(v,0,sizeof(*v));
   guint rigs=audio_rigs?audio_rigs->len:0;
   v->count=rigs*SB_COUNT;
   v->nodes=g_new0(rr_gtk_graph_node_t,MAX(v->count,1u));
   v->ports=g_new0(rr_gtk_graph_port_t,MAX(v->count,1u)*4u);
   v->ids=g_new0(gchar *,MAX(v->count,1u));
   v->details=g_new0(gchar *,MAX(v->count,1u));
   v->edges=g_new0(rr_gtk_graph_edge_t,MAX(rigs,1u)*11u);
   static const guint topology[][2]={
      {SB_CAPTURE,SB_RX_HQ},{SB_RX_HQ,SB_RX_SRC},
      {SB_RX_SRC,SB_RX_16},{SB_RX_16,SB_GAIN_CODEC},
      {SB_GAIN_CODEC,SB_TX_CODEC},{SB_RX_16,SB_GAIN_SERIAL},
      {SB_GAIN_SERIAL,SB_SERIAL},{SB_RX_CODEC,SB_TX_16},
      {SB_TX_16,SB_TX_SRC},{SB_TX_SRC,SB_TX_HQ},
      {SB_TX_HQ,SB_PLAYBACK}
   };
   for(guint i=0;i<rigs;i++) {
      const rr_server_audio_rig_view_t *rig=g_ptr_array_index(audio_rigs,i);
      rr_audio_route_state_t state=audio_rig_state(rig->id);
      for(guint slot=0;slot<SB_COUNT;slot++) {
         guint n=i*SB_COUNT+slot;
         rr_gtk_graph_node_t *node=&v->nodes[n];
         rr_gtk_graph_port_t *pins=&v->ports[n*4u];
         const server_block_spec_t *spec=&server_specs[slot];
         double x,y;
         audio_block_position(i,slot,&x,&y);
         if(slot==SB_RIG) {
            v->ids[n]=g_strdup(rig->id);
         } else if(slot==SB_CAPTURE || slot==SB_PLAYBACK) {
            char endpoint[128];
            if(rr_audio_route_device_id(rig->id,slot==SB_CAPTURE,
                                        endpoint,sizeof(endpoint))) {
               v->ids[n]=g_strdup(endpoint);
            }
         } else if(slot==SB_TX_CODEC || slot==SB_RX_CODEC) {
            char endpoint[128];
            if(rr_audio_route_codec_id(rig->id,slot==SB_TX_CODEC,
                                       endpoint,sizeof(endpoint))) {
               v->ids[n]=g_strdup(endpoint);
            }
         } else {
            v->ids[n]=g_strdup_printf("%s.%s",rig->id,spec->name);
         }
         if(slot==SB_GAIN_CODEC || slot==SB_GAIN_SERIAL) {
            v->details[n]=g_strdup_printf("%u%% · server mixer",
               slot==SB_GAIN_CODEC?state.remote_gain_percent:
                                     state.serial_gain_percent);
         } else if(slot==SB_RX_SRC) {
            v->details[n]=g_strdup_printf("%u Hz → 16000 Hz",
                                           rig->hq_rate);
         } else if(slot==SB_TX_SRC) {
            v->details[n]=g_strdup_printf("16000 Hz → %u Hz",
                                           rig->hq_rate);
         } else if(slot==SB_CAPTURE || slot==SB_PLAYBACK) {
            v->details[n]=g_strdup_printf("%s · %u Hz",
               rig->pulse?"Pulse/PipeWire":"fwdsp endpoint",rig->hq_rate);
         } else if(slot==SB_RIG) {
            v->details[n]=g_strdup("CAT / VFO / PTT / COS · no implicit TX");
         } else if(slot==SB_TX_CODEC || slot==SB_RX_CODEC) {
            v->details[n]=g_strdup("Existing subscriber-aware fwdsp workers");
         } else {
            v->details[n]=g_strdup("Shared PCM engine");
         }
         *node=(rr_gtk_graph_node_t){
            .x=x,.y=y,
            .title=slot==SB_RIG?rig->alias:spec->title,
            .subtitle=v->ids[n],.detail=v->details[n],
            .io=spec->io,
            .shape=RR_GTK_GRAPH_SHAPE_UTILITY,
            .fwdsp=slot==SB_TX_CODEC || slot==SB_RX_CODEC ||
                   slot==SB_CAPTURE || slot==SB_PLAYBACK,
            .stale=(slot==SB_CAPTURE && !rig->has_rx) ||
                   (slot==SB_PLAYBACK && !rig->has_tx),
            .ports=pins
         };
         if(slot==SB_RIG) {
            node->port_count=rr_audio_route_rig_control_port_count();
            unsigned input=0,output=0;
            for(guint p=0;p<node->port_count;p++) {
               rr_audio_route_port_descriptor_t desc;
               if(!rr_audio_route_rig_port_at_rate(rig->id,p,
                  rig->has_rx,rig->has_tx,rig->hq_rate,&desc)) { continue; }
               guint ordinal=desc.output?output++:input++;
               pins[p]=(rr_gtk_graph_port_t){
                  .name=desc.pin_id,
                  .signal=desc.signal==RR_AUDIO_ROUTE_PORT_BOOLEAN?
                     RR_GTK_GRAPH_SIGNAL_BOOLEAN:RR_GTK_GRAPH_SIGNAL_NUMBER,
                  .output=desc.output,
                  .x=desc.output?145.6:14.4,
                  .y=25.+ordinal*24.
               };
            }
         } else {
            if(spec->io!=RR_GTK_GRAPH_IO_SOURCE) {
               pins[node->port_count++]=(rr_gtk_graph_port_t){
                  .name="PCM IN",.signal=RR_GTK_GRAPH_SIGNAL_AUDIO,
                  .output=FALSE,.x=14.4,.y=56.
               };
            }
            if(spec->io!=RR_GTK_GRAPH_IO_SINK) {
               pins[node->port_count++]=(rr_gtk_graph_port_t){
                  .name="PCM OUT",.signal=RR_GTK_GRAPH_SIGNAL_AUDIO,
                  .output=TRUE,.x=145.6,.y=56.
               };
            }
         }
      }
      for(guint link=0;link<G_N_ELEMENTS(topology);link++) {
         guint src=topology[link][0],dst=topology[link][1];
         if((src==SB_CAPTURE && !rig->has_rx) ||
            (dst==SB_PLAYBACK && !rig->has_tx)) { continue; }
         if(audio_link_on(&state,src,dst)) {
            server_audio_edge(v,i,src,dst);
         }
      }
   }
}
static gboolean audio_draw(GtkWidget *widget,cairo_t *cr,gpointer user) {
   (void)widget;(void)user;
   server_audio_view_t graph;
   server_audio_view_build(&graph);
   cairo_save(cr);
   cairo_scale(cr,audio_zoom,audio_zoom);
   rr_gtk_graph_draw(cr,graph.nodes,graph.count,graph.edges,graph.edge_count);
   if(audio_drag_source>=0 && audio_rigs &&
      (guint)audio_drag_source/ SB_COUNT<audio_rigs->len) {
      guint rig_index=(guint)audio_drag_source/SB_COUNT;
      guint slot=(guint)audio_drag_source%SB_COUNT;
      double x,y;
      audio_block_position(rig_index,slot,&x,&y);
      cairo_set_source_rgb(cr,.34,.78,.93);
      cairo_set_line_width(cr,2.);
      cairo_move_to(cr,x+145.6,y+56.);
      cairo_curve_to(cr,x+230.,y+56.,audio_drag_x-80.,
                     audio_drag_y,audio_drag_x,audio_drag_y);
      cairo_stroke(cr);
   }
   cairo_restore(cr);
   server_audio_view_clear(&graph);
   return FALSE;
}
static void audio_gain_dialog(guint rig_index,guint slot) {
   if(!audio_loaded || !audio_editable || !audio_rigs ||
      rig_index>=audio_rigs->len ||
      (slot!=SB_GAIN_CODEC && slot!=SB_GAIN_SERIAL)) { return; }
   const rr_server_audio_rig_view_t *view=g_ptr_array_index(audio_rigs,rig_index);
   rr_audio_route_state_t state=audio_rig_state(view->id);
   guint value=slot==SB_GAIN_CODEC?state.remote_gain_percent:
                                   state.serial_gain_percent;
   GtkWidget *dialog=gtk_dialog_new_with_buttons(
      slot==SB_GAIN_CODEC?"Remote RX gain":"Serial RX gain",NULL,
      GTK_DIALOG_MODAL,"_Cancel",GTK_RESPONSE_CANCEL,
      "_Apply",GTK_RESPONSE_ACCEPT,NULL);
   GtkWidget *scale=gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL,0,200,5);
   gtk_widget_set_size_request(scale,340,-1);
   gtk_range_set_value(GTK_RANGE(scale),value);
   gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(
      GTK_DIALOG(dialog))),scale);
   gtk_widget_show_all(dialog);
   if(gtk_dialog_run(GTK_DIALOG(dialog))==GTK_RESPONSE_ACCEPT) {
      rr_audio_route_rig_t *rig=audio_edit_override(view->id);
      if(rig) {
         guint adjusted=(guint)gtk_range_get_value(GTK_RANGE(scale));
         if(slot==SB_GAIN_CODEC) { rig->state.remote_gain_percent=adjusted; }
         else { rig->state.serial_gain_percent=adjusted; }
         audio_dirty=TRUE;
         gtk_widget_queue_draw(audio_canvas);
         gtk_label_set_text(GTK_LABEL(audio_status),
            "Gain staged; Apply Routing to update the server mixer.");
      }
   }
   gtk_widget_destroy(dialog);
}
static void audio_menu_gain(GtkMenuItem *item,gpointer user) {
   (void)user;
   guint rig_index=GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item),"rig"))-1;
   guint slot=GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item),"slot"))-1;
   audio_gain_dialog(rig_index,slot);
}
static void audio_menu_toggle(GtkMenuItem *item,gpointer user) {
   (void)user;
   guint rig_index=GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item),"rig"))-1;
   guint src=GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item),"src"))-1;
   guint dst=GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item),"dst"))-1;
   const rr_server_audio_rig_view_t *rig=g_ptr_array_index(audio_rigs,rig_index);
   rr_audio_route_state_t state=audio_rig_state(rig->id);
   audio_link_edit(rig_index,src,dst,!audio_link_on(&state,src,dst));
}
static void audio_menu_reset(GtkMenuItem *item,gpointer user) {
   (void)user;
   guint rig_index=GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item),"rig"))-1;
   guint slot=GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item),"slot"))-1;
   if(rig_index>=audio_rigs->len || slot>=SB_COUNT) { return; }
   const rr_server_audio_rig_view_t *view=g_ptr_array_index(audio_rigs,rig_index);
   rr_audio_route_rig_t *rig=audio_edit_override(view->id);
   if(!rig) { return; }
   rig->placed[slot]=false;
   audio_dirty=TRUE;
   audio_size_canvas();
}
static void audio_menu_item_data(GtkWidget *item,guint rig_index,guint slot) {
   g_object_set_data(G_OBJECT(item),"rig",GUINT_TO_POINTER(rig_index+1));
   g_object_set_data(G_OBJECT(item),"slot",GUINT_TO_POINTER(slot+1));
}
static void audio_block_menu(GdkEventButton *event,guint rig_index,guint slot) {
   if(!audio_editable || !audio_loaded || !audio_rigs ||
      rig_index>=audio_rigs->len || slot>=SB_COUNT) { return; }
   GtkWidget *menu=gtk_menu_new();
   guint src=SB_COUNT;
   if(slot==SB_RX_HQ) { src=SB_CAPTURE; }
   else if(slot==SB_GAIN_CODEC || slot==SB_GAIN_SERIAL) { src=SB_RX_16; }
   else if(slot==SB_TX_16) { src=SB_RX_CODEC; }
   if(src<SB_COUNT) {
      const rr_server_audio_rig_view_t *rig=g_ptr_array_index(audio_rigs,rig_index);
      rr_audio_route_state_t state=audio_rig_state(rig->id);
      GtkWidget *item=gtk_menu_item_new_with_label(
         audio_link_on(&state,src,slot)?"Disconnect live input":"Connect live input");
      audio_menu_item_data(item,rig_index,slot);
      g_object_set_data(G_OBJECT(item),"src",GUINT_TO_POINTER(src+1));
      g_object_set_data(G_OBJECT(item),"dst",GUINT_TO_POINTER(slot+1));
      g_signal_connect(item,"activate",G_CALLBACK(audio_menu_toggle),NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu),item);
   }
   if(slot==SB_GAIN_CODEC || slot==SB_GAIN_SERIAL) {
      GtkWidget *item=gtk_menu_item_new_with_label("Set gain…");
      audio_menu_item_data(item,rig_index,slot);
      g_signal_connect(item,"activate",G_CALLBACK(audio_menu_gain),NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu),item);
   }
   GtkWidget *reset=gtk_menu_item_new_with_label("Reset block position");
   audio_menu_item_data(reset,rig_index,slot);
   g_signal_connect(reset,"activate",G_CALLBACK(audio_menu_reset),NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu),reset);
   g_signal_connect_swapped(menu,"selection-done",
                            G_CALLBACK(gtk_widget_destroy),menu);
   gtk_widget_show_all(menu);
   gtk_menu_popup_at_pointer(GTK_MENU(menu),(GdkEvent *)event);
}
static gboolean audio_canvas_press(GtkWidget *widget,GdkEventButton *event,
                                    gpointer user) {
   (void)widget;(void)user;
   if(!audio_loaded || !audio_rigs || !audio_rigs->len) { return FALSE; }
   double x=event->x/audio_zoom,y=event->y/audio_zoom;
   server_audio_view_t v;
   server_audio_view_build(&v);
   rr_gtk_graph_hit_t hit;
   gboolean found=rr_gtk_graph_hit(v.nodes,v.count,x,y,13.,&hit);
   if(!found) {
      server_audio_view_clear(&v);
      return FALSE;
   }
   guint rig_index=hit.node/SB_COUNT,slot=hit.node%SB_COUNT;
   if(event->type==GDK_2BUTTON_PRESS &&
      event->button==GDK_BUTTON_PRIMARY &&
      (slot==SB_GAIN_CODEC || slot==SB_GAIN_SERIAL)) {
      server_audio_view_clear(&v);
      audio_gain_dialog(rig_index,slot);
      return TRUE;
   }
   if(event->button==GDK_BUTTON_SECONDARY) {
      server_audio_view_clear(&v);
      audio_block_menu(event,rig_index,slot);
      return TRUE;
   }
   if(event->button!=GDK_BUTTON_PRIMARY || !audio_editable ||
      event->type!=GDK_BUTTON_PRESS) {
      server_audio_view_clear(&v);
      return FALSE;
   }
   if(hit.on_port && slot!=SB_RIG) {
      const rr_gtk_graph_port_t *port=&v.nodes[hit.node].ports[hit.port];
      if(port->output) {
         audio_drag_source=(gint)hit.node;
      } else {
         audio_drag_target=(gint)hit.node;
      }
   } else if(!hit.on_port) {
      audio_drag_node=(gint)hit.node;
      audio_drag_offset_x=x-v.nodes[hit.node].x;
      audio_drag_offset_y=y-v.nodes[hit.node].y;
   }
   audio_drag_x=x;audio_drag_y=y;
   server_audio_view_clear(&v);
   return TRUE;
}
static gboolean audio_canvas_motion(GtkWidget *widget,GdkEventMotion *event,
                                     gpointer user) {
   (void)widget;(void)user;
   double x=event->x/audio_zoom,y=event->y/audio_zoom;
   if(audio_drag_node>=0) {
      guint index=(guint)audio_drag_node;
      guint rig_index=index/SB_COUNT,slot=index%SB_COUNT;
      if(audio_rigs && rig_index<audio_rigs->len) {
         const rr_server_audio_rig_view_t *view=g_ptr_array_index(audio_rigs,rig_index);
         rr_audio_route_rig_t *rig=audio_edit_override(view->id);
         if(rig) {
            rig->x[slot]=CLAMP(x-audio_drag_offset_x,0.,100000.);
            rig->y[slot]=CLAMP(y-audio_drag_offset_y,0.,100000.);
            rig->placed[slot]=true;
            audio_dirty=TRUE;
         }
      }
   }
   if(audio_drag_source>=0 || audio_drag_target>=0 || audio_drag_node>=0) {
      audio_drag_x=x;audio_drag_y=y;
      gtk_widget_queue_draw(audio_canvas);
      return TRUE;
   }
   return FALSE;
}
static gboolean audio_canvas_release(GtkWidget *widget,GdkEventButton *event,
                                      gpointer user) {
   (void)widget;(void)user;
   if(event->button!=GDK_BUTTON_PRIMARY) { return FALSE; }
   gboolean handled=audio_drag_node>=0 || audio_drag_source>=0 ||
                     audio_drag_target>=0;
   if(audio_drag_source>=0 || audio_drag_target>=0) {
      server_audio_view_t v;
      server_audio_view_build(&v);
      rr_gtk_graph_hit_t hit;
      double x=event->x/audio_zoom,y=event->y/audio_zoom;
      if(rr_gtk_graph_hit(v.nodes,v.count,x,y,15.,&hit) && hit.on_port) {
         gint from=audio_drag_source>=0?audio_drag_source:(gint)hit.node;
         gint to=audio_drag_target>=0?audio_drag_target:(gint)hit.node;
         const gboolean picked_output=
            v.nodes[hit.node].ports[hit.port].output;
         const gboolean compatible_direction=audio_drag_source>=0?
            !picked_output:picked_output;
         if(from>=0 && to>=0 && compatible_direction &&
            (guint)from/SB_COUNT==(guint)to/SB_COUNT) {
            guint rig_index=(guint)from/SB_COUNT;
            guint src=(guint)from%SB_COUNT,dst=(guint)to%SB_COUNT;
            gboolean enable=!(event->state&GDK_CONTROL_MASK);
            if(!audio_link_edit(rig_index,src,dst,enable) && audio_status) {
               gtk_label_set_text(GTK_LABEL(audio_status),
                  "Unsupported connection. Only declared live PCM paths are writable.");
            }
         }
      }
      server_audio_view_clear(&v);
   }
   if(audio_drag_node>=0) { audio_size_canvas(); }
   audio_drag_node=audio_drag_source=audio_drag_target=-1;
   if(handled) { gtk_widget_queue_draw(audio_canvas); }
   return handled;
}
static void audio_zoom_changed(GtkRange *range,gpointer user) {
   (void)user;
   audio_zoom=gtk_range_get_value(range);
   audio_size_canvas();
}
static void audio_changed(GtkToggleButton *button,gpointer unused) {
   (void)button;(void)unused;
   if(audio_canvas) { gtk_widget_queue_draw(audio_canvas); }
   if(!audio_updating && audio_status) {
      gtk_label_set_text(GTK_LABEL(audio_status),
         "Staged server routing changes; Save Audio to apply on server");
   }
}
static void audio_gain_changed(GtkSpinButton *button,gpointer unused) {
   (void)button;(void)unused;
   if(audio_canvas) { gtk_widget_queue_draw(audio_canvas); }
   if(!audio_updating && audio_status) {
      gtk_label_set_text(GTK_LABEL(audio_status),
         "Staged server routing gain change; Save Audio to apply on server");
   }
}
static void audio_fetch(GtkButton *button,gpointer unused) {
   (void)button;(void)unused;
   const char *profile=selected();
   if(!*profile) { return; }
   g_strlcpy(audio_profile,profile,sizeof(audio_profile));
   audio_loaded=FALSE;audio_editable=FALSE;audio_revision=0;
   audio_port_count=0;
   audio_rigs_clear();
   if(audio_port_catalog) {
      gtk_label_set_text(GTK_LABEL(audio_port_catalog),"Requesting server port descriptors…");
   }
   gtk_widget_set_sensitive(audio_save_button,FALSE);
   if(gtk_admin_command_event(audio_status,profile,"audio-routing-get","",NULL,NULL)) {
      gtk_label_set_text(GTK_LABEL(audio_status),"Requesting server routing graph…");
   } else {
      audio_profile[0]=0;
      gtk_label_set_text(GTK_LABEL(audio_status),"Audio graph request failed");
   }
}
static void audio_save(GtkButton *button,gpointer unused) {
   (void)button;(void)unused;
   if(!audio_loaded || !audio_editable || !*audio_profile ||
      g_strcmp0(selected(),audio_profile)) { return; }
   const gboolean remote=gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(audio_remote_check));
   const gboolean serial=gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(audio_serial_check));
   rrui_confirm_spec_t prompt={
      .title="Apply server audio routing",
      .summary="Change live server routing connections on the selected server",
      .impact="Active remote listeners or decoder inputs may lose audio. "
              "This does not change transmit permissions or key PTT.",
      .target=audio_profile,.required_role="owner or superadmin",
      .confirmation="APPLY",.severity=RRUI_CONFIRM_PRIVILEGED
   };
   if(!rr_gtk_confirm_operation(NULL,&prompt)) { return; }
   guint remote_gain=(guint)gtk_spin_button_get_value_as_int(
      GTK_SPIN_BUTTON(audio_remote_gain));
   guint serial_gain=(guint)gtk_spin_button_get_value_as_int(
      GTK_SPIN_BUTTON(audio_serial_gain));
   gchar *graph=g_strdup_printf("[audio-routing]\nversion=2\n"
      "rig_rx_remote_rx=%s\nrig_rx_serial_rx=%s\n"
      "remote_gain_percent=%u\nserial_gain_percent=%u\n",
      remote?"true":"false",serial?"true":"false",remote_gain,serial_gain);
   char revision[32];
   g_snprintf(revision,sizeof(revision),"%"G_GINT64_FORMAT,audio_revision);
   if(gtk_admin_command_event(audio_status,audio_profile,"audio-routing-put",
                               graph,revision,NULL)) {
      gtk_label_set_text(GTK_LABEL(audio_status),
         "Sending revision-checked routing graph to server…");
   }
   g_free(graph);
}
static gboolean audio_result(dict *row,const char *profile) {
   if(!row || !audio_remote_check || !*audio_profile ||
      g_strcmp0(profile,audio_profile) ||
      g_strcmp0(selected(),audio_profile)) { return TRUE; }
   const char *value=dict_get(row,"data","");
   const char *rev=dict_get(row,"revision","0");
   gchar *end=NULL;
   gint64 number=g_ascii_strtoll(rev,&end,10);
   if(!end || *end || number<0) { return TRUE; }
   rr_audio_route_state_t parsed={0};
   char error[256]={0};
   gboolean valid=rr_audio_route_parse(value,&parsed,error,sizeof(error));
   gboolean remote=parsed.remote_rx,serial=parsed.serial_rx;
   gint remote_gain=(gint)parsed.remote_gain_percent;
   gint serial_gain=(gint)parsed.serial_gain_percent;
   if(!valid) {
      gtk_label_set_text(GTK_LABEL(audio_status),
         "Server returned an unsupported audio graph version");
      return TRUE;
   }
   audio_revision=number;
   audio_editable=!g_strcmp0(dict_get(row,"writable","false"),"true");
   audio_loaded=TRUE;
   audio_updating=TRUE;
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(audio_remote_check),remote);
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(audio_serial_check),serial);
   gtk_spin_button_set_value(GTK_SPIN_BUTTON(audio_remote_gain),remote_gain);
   gtk_spin_button_set_value(GTK_SPIN_BUTTON(audio_serial_gain),serial_gain);
   audio_updating=FALSE;
   gtk_widget_queue_draw(audio_canvas);
   gtk_widget_set_sensitive(audio_remote_check,audio_editable);
   gtk_widget_set_sensitive(audio_serial_check,audio_editable);
   gtk_widget_set_sensitive(audio_remote_gain,audio_editable);
   gtk_widget_set_sensitive(audio_serial_gain,audio_editable);
   gtk_widget_set_sensitive(audio_save_button,audio_editable);
   gchar *label=g_strdup_printf("Audio revision: %"G_GINT64_FORMAT,audio_revision);
   gtk_label_set_text(GTK_LABEL(audio_revision_label),label);
   g_free(label);
   gtk_label_set_text(GTK_LABEL(audio_status),
      audio_editable?"RX fan-out policy active; general codec/device graph remains inventory-only":
         "RX fan-out policy loaded read-only");
   return TRUE;
}

/* Both server-facing tabs select a specific cluster node, independent of
 * the active chat/rig connection. Free-form entry still accepts a profile
 * that joins the cluster after the tab is opened. */
GtkWidget *gtk_server_routing_server_selector(void) {
   GtkWidget *combo=gtk_combo_box_text_new_with_entry();
   for(unsigned i=0;i<128;i++) {
      const char *profile=rrclient_connection_iter(i);
      if(!profile)break;
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo),profile,profile);
   }
   const char *active=gtk_admin_selected_profile();
   if(!active||!*active)active=rrclient_selected_server();
   GtkWidget *entry=gtk_bin_get_child(GTK_BIN(combo));
   if(active&&*active)gtk_entry_set_text(GTK_ENTRY(entry),active);
   gtk_entry_set_max_length(GTK_ENTRY(entry),127);
   gtk_widget_set_tooltip_text(combo,"Choose a connected cluster server profile");
   return combo;
}

static char requested_profile[128];
static gint64 current_revision;
static gboolean may_edit,loaded;
static const char *selected(void);

static gchar *editor_text(void) {
   GtkTextBuffer *buffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
   GtkTextIter start,end;
   gtk_text_buffer_get_bounds(buffer,&start,&end);
   return gtk_text_buffer_get_text(buffer,&start,&end,FALSE);
}
static void preview_text_changed(GtkTextBuffer *buffer,gpointer user) {
   (void)buffer;
   (void)user;
   if(control_preview) { gtk_widget_queue_draw(control_preview); }
}
static rr_gtk_graph_shape_t preview_shape(const char *kind) {
   if(!g_strcmp0(kind,"AND")) { return RR_GTK_GRAPH_SHAPE_AND; }
   if(!g_strcmp0(kind,"NAND")) { return RR_GTK_GRAPH_SHAPE_NAND; }
   if(!g_strcmp0(kind,"OR")) { return RR_GTK_GRAPH_SHAPE_OR; }
   if(!g_strcmp0(kind,"NOR")) { return RR_GTK_GRAPH_SHAPE_NOR; }
   if(!g_strcmp0(kind,"XOR")) { return RR_GTK_GRAPH_SHAPE_XOR; }
   if(!g_strcmp0(kind,"XNOR")) { return RR_GTK_GRAPH_SHAPE_XNOR; }
   if(!g_strcmp0(kind,"NOT")) { return RR_GTK_GRAPH_SHAPE_NOT; }
   return RR_GTK_GRAPH_SHAPE_UTILITY;
}
/* Server graph preview is deliberately stateless: importing into the
 * global client logic model here would change the user's local routes. */
static gboolean control_preview_draw(GtkWidget *widget,cairo_t *cr,gpointer user) {
   (void)user;
   if(!editor) { return FALSE; }
   gchar *source=editor_text();
   if(!source || !rr_control_graph_text_validate(source,NULL)) {
      g_free(source);
      return FALSE;
   }
   GKeyFile *keyfile=g_key_file_new();
   if(!g_key_file_load_from_data(keyfile,source,-1,G_KEY_FILE_NONE,NULL)) {
      g_key_file_unref(keyfile);
      g_free(source);
      return FALSE;
   }
   guint count=(guint)CLAMP(g_key_file_get_integer(keyfile,"control","gates",NULL),
                            0,RR_CONTROL_MAX_GATES);
   guint wire_count=(guint)CLAMP(g_key_file_get_integer(keyfile,"control","wires",NULL),
                                 0,RR_CONTROL_MAX_WIRES);
   rr_gtk_graph_node_t *nodes=g_new0(rr_gtk_graph_node_t,MAX(1u,count));
   rr_gtk_graph_port_t *ports=g_new0(rr_gtk_graph_port_t,MAX(1u,count)*33u);
   rr_gtk_graph_edge_t *edges=g_new0(rr_gtk_graph_edge_t,MAX(1u,wire_count));
   gchar **ids=g_new0(gchar *,MAX(1u,count));
   gchar **kinds=g_new0(gchar *,MAX(1u,count));
   char (*port_names)[12]=g_malloc0_n(MAX(1u,count)*33u,12);
   double max_x=720.,max_y=280.;
   for(guint i=0;i<count;i++) {
      char section[32];
      g_snprintf(section,sizeof(section),"gate.%u",i);
      ids[i]=g_key_file_get_string(keyfile,section,"id",NULL);
      kinds[i]=g_key_file_get_string(keyfile,section,"kind",NULL);
      guint inputs=(guint)CLAMP(g_key_file_get_integer(keyfile,section,"inputs",NULL),
                                0,32);
      gboolean note=!g_strcmp0(kinds[i],"SIGN") &&
         g_key_file_get_boolean(keyfile,section,"note",NULL);
      gboolean src=!g_strcmp0(kinds[i],"TIMER") ||
         !g_strcmp0(kinds[i],"TRUE") || !g_strcmp0(kinds[i],"FALSE");
      guint pins=note?0:inputs+(src?1:!g_strcmp0(kinds[i],"SIGN")?0:1);
      rr_gtk_graph_port_t *visible=&ports[i*33u];
      for(guint p=0;p<inputs && p<pins;p++) {
         g_snprintf(port_names[i*33u+p],12,"IN%u",p+1);
         visible[p]=(rr_gtk_graph_port_t){
            .name=port_names[i*33u+p],
            .signal=RR_GTK_GRAPH_SIGNAL_BOOLEAN,
            .output=FALSE,
            .x=0.,.y=inputs==1?56.:20.+72.*p/(inputs-1)
         };
      }
      if(pins>inputs) {
         visible[inputs]=(rr_gtk_graph_port_t){
            .name="OUT",.signal=RR_GTK_GRAPH_SIGNAL_BOOLEAN,
            .output=TRUE,.x=RR_GTK_GRAPH_NODE_W,.y=56.
         };
      }
      double x=g_key_file_get_double(keyfile,section,"x",NULL);
      double y=g_key_file_get_double(keyfile,section,"y",NULL);
      nodes[i]=(rr_gtk_graph_node_t){
         .x=x,.y=y,.title=kinds[i],
         .subtitle=ids[i],.detail=src?"Control source":"Control logic",
         .io=src?RR_GTK_GRAPH_IO_SOURCE:RR_GTK_GRAPH_IO_BOTH,
         .shape=preview_shape(kinds[i]),
         .ports=visible,.port_count=pins
      };
      max_x=MAX(max_x,x+RR_GTK_GRAPH_NODE_W+32);
      max_y=MAX(max_y,y+RR_GTK_GRAPH_NODE_H+32);
   }
   guint links=0;
   for(guint w=0;w<wire_count;w++) {
      char section[32];
      g_snprintf(section,sizeof(section),"wire.%u",w);
      gchar *from=g_key_file_get_string(keyfile,section,"from",NULL);
      gchar *to=g_key_file_get_string(keyfile,section,"to",NULL);
      guint src=count,dst=count;
      for(guint i=0;i<count;i++) {
         if(!g_strcmp0(from,ids[i])) { src=i; }
         if(!g_strcmp0(to,ids[i])) { dst=i; }
      }
      if(src<count && dst<count) {
         edges[links++]=(rr_gtk_graph_edge_t){
            .from=src,.to=dst,.kind=RR_GTK_GRAPH_CONTROL
         };
      }
      g_free(from);
      g_free(to);
   }
   int width=(int)MIN(4096.,MAX(740.,max_x));
   int height=(int)MIN(4096.,MAX(280.,max_y));
   int requested_width=0,requested_height=0;
   gtk_widget_get_size_request(widget,&requested_width,&requested_height);
   if(requested_width!=width || requested_height!=height) {
      gtk_widget_set_size_request(widget,width,height);
   }
   rr_gtk_graph_draw(cr,nodes,count,edges,links);
   for(guint i=0;i<count;i++) {
      g_free(ids[i]);
      g_free(kinds[i]);
   }
   g_free(port_names);
   g_free(ids);
   g_free(kinds);
   g_free(nodes);
   g_free(ports);
   g_free(edges);
   g_key_file_unref(keyfile);
   g_free(source);
   return FALSE;
}

static void set_status(const char *value) {
   if(status)gtk_label_set_text(GTK_LABEL(status),value);
}
static const char *selected(void) {
   GtkWidget *entry=gtk_bin_get_child(GTK_BIN(server_entry));
   const char *value=gtk_entry_get_text(GTK_ENTRY(entry));
   return value?value:"";
}
static void server_changed(GtkComboBox *combo,gpointer user) {
   (void)combo;(void)user;
   loaded=FALSE;
   may_edit=FALSE;
   audio_loaded=FALSE;
   audio_editable=FALSE;
   audio_profile[0]=0;
   audio_rigs_clear();
   if(audio_save_button) { gtk_widget_set_sensitive(audio_save_button,FALSE); }
   if(audio_remote_check) { gtk_widget_set_sensitive(audio_remote_check,FALSE); }
   if(audio_serial_check) { gtk_widget_set_sensitive(audio_serial_check,FALSE); }
   if(audio_remote_gain) { gtk_widget_set_sensitive(audio_remote_gain,FALSE); }
   if(audio_serial_gain) { gtk_widget_set_sensitive(audio_serial_gain,FALSE); }
   if(audio_revision_label) {
      gtk_label_set_text(GTK_LABEL(audio_revision_label),"Audio revision: —");
   }
   requested_profile[0]='\0';
   current_revision=0;
   if(save_button)gtk_widget_set_sensitive(save_button,FALSE);
   if(revision_label)gtk_label_set_text(GTK_LABEL(revision_label),"Revision: —");
   set_status("Server selection changed; Refresh before editing or saving");
}
static void fetch(GtkButton *button,gpointer user) {
   (void)button;(void)user;
   const char *profile=selected();
   if(!*profile) {
      set_status("Enter a connected server profile name");
      return;
   }
   g_strlcpy(requested_profile,profile,sizeof(requested_profile));
   loaded=FALSE;
   may_edit=FALSE;
   gtk_widget_set_sensitive(save_button,FALSE);
   if(revision_label)gtk_label_set_text(GTK_LABEL(revision_label),"Revision: —");
   if(gtk_admin_command_event(status,profile,"routing-get","",NULL,NULL))
      set_status("Requesting server-owned routing graph…");
   else
      requested_profile[0]='\0';
}
static void stage(GtkButton *button,gpointer user) {
   (void)button;(void)user;
   gchar *source=rr_logic_canvas_export();
   if(!source||!*source) {
      set_status("Client Routing graph has no saved configuration");
   } else {
      GtkTextBuffer *buffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
      gtk_text_buffer_set_text(buffer,source,-1);
      set_status("Client graph staged locally; validate and save explicitly");
   }
   g_free(source);
}
static gboolean validate_text(const char *text) {
   char *error=NULL;
   gboolean valid=rr_control_graph_text_validate(text,&error);
   set_status(valid ? "Graph topology valid; physical outputs stay disconnected" :
      (error?error:"Invalid graph"));
   g_free(error);
   return valid;
}
static void validate(GtkButton *button,gpointer user) {
   (void)button;(void)user;
   gchar *value=editor_text();
   validate_text(value);
   g_free(value);
}
static void store(GtkButton *button,gpointer user) {
   (void)button;(void)user;
   if(!loaded||!may_edit||!*requested_profile||
      g_strcmp0(selected(),requested_profile)) {
      set_status("Refresh the selected server first; owner/superadmin required to save");
      return;
   }
   gchar *value=editor_text();
   if(!validate_text(value)) {g_free(value);return;}
   char revision[32];
   g_snprintf(revision,sizeof(revision),"%"G_GINT64_FORMAT,current_revision);
   rrui_confirm_spec_t prompt={
      .title="Save server routing",
      .summary="Replace a stored server routing configuration",
      .impact="This saves a new server-owned topology revision. "
              "The legacy control graph remains inert.",
      .target=requested_profile,.required_role="owner or superadmin",
      .confirmation="SAVE",.severity=RRUI_CONFIRM_PRIVILEGED
   };
   if(rr_gtk_confirm_operation(NULL,&prompt) &&
      gtk_admin_command_event(status,requested_profile,"routing-put",
                              value,revision,NULL))
      set_status("Submitting version-checked server graph configuration…");
   g_free(value);
}
static void apply_client(GtkButton *button,gpointer user) {
   (void)button;(void)user;
   gchar *value=editor_text();
   if(!validate_text(value)) {
      g_free(value);
      return;
   }
   if(rr_logic_canvas_import(value))
      set_status("Graph applied to client canvas; no server or PTT state changed");
   else
      set_status("Client import failed; prior graph retained");
   g_free(value);
}
static void copy_graph(GtkButton *button,gpointer user) {
   (void)button;(void)user;
   gchar *value=editor_text();
   GtkClipboard *clip=gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
   gtk_clipboard_set_text(clip,value,-1);
   g_free(value);
   set_status("Graph snapshot copied; no server state changed");
}
GtkWidget *gtk_server_routing_page(void) {
   GtkWidget *page=gtk_box_new(GTK_ORIENTATION_VERTICAL,6);
   gtk_container_set_border_width(GTK_CONTAINER(page),8);
   GtkWidget *row=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6);
   GtkWidget *label=gtk_label_new("Server profile:");
   server_entry=gtk_server_routing_server_selector();
   gtk_entry_set_placeholder_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(server_entry))),
      "Select cluster server");
   gtk_widget_set_hexpand(server_entry,TRUE);

   GtkWidget *refresh=gtk_button_new_with_label("Refresh");
   GtkWidget *stage_button=gtk_button_new_with_label("Stage Client Graph");
   GtkWidget *check=gtk_button_new_with_label("Validate");
   save_button=gtk_button_new_with_label("Save to Server");
   GtkWidget *copy=gtk_button_new_with_label("Copy");
   GtkWidget *apply=gtk_button_new_with_label("Apply to Client");
   gtk_widget_set_sensitive(save_button,FALSE);
   gtk_box_pack_start(GTK_BOX(row),label,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(row),server_entry,TRUE,TRUE,0);
   gtk_box_pack_start(GTK_BOX(row),refresh,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(row),stage_button,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(row),check,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(row),save_button,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(row),copy,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(row),apply,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(page),row,FALSE,FALSE,0);
   /* Server-owned control graph is rendered independently of the local
    * client evaluator. Changes appear in this preview before Save to Server. */
   GtkWidget *control_frame=gtk_frame_new("General control routing — server snapshot preview (not executing)");
   GtkWidget *control_scroll=gtk_scrolled_window_new(NULL,NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(control_scroll),
                                  GTK_POLICY_AUTOMATIC,GTK_POLICY_AUTOMATIC);
   gtk_widget_set_size_request(control_scroll,-1,220);
   control_preview=gtk_drawing_area_new();
   gtk_widget_set_size_request(control_preview,740,280);
   gtk_container_add(GTK_CONTAINER(control_scroll),control_preview);
   gtk_container_add(GTK_CONTAINER(control_frame),control_scroll);
   gtk_box_pack_start(GTK_BOX(page),control_frame,FALSE,FALSE,0);
   g_signal_connect(control_preview,"draw",G_CALLBACK(control_preview_draw),NULL);
   GtkWidget *audio_frame=gtk_frame_new("Server audio — active RX policy and endpoint inventory");
   GtkWidget *audio_box=gtk_box_new(GTK_ORIENTATION_VERTICAL,5);
   gtk_container_set_border_width(GTK_CONTAINER(audio_box),8);
   gtk_container_add(GTK_CONTAINER(audio_frame),audio_box);
   GtkWidget *audio_controls=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
   GtkWidget *audio_refresh_button=gtk_button_new_with_label("Refresh Audio");
   audio_save_button=gtk_button_new_with_label("Apply RX Routing");
   audio_remote_check=gtk_check_button_new_with_label("Rig RX → remote listeners");
   audio_serial_check=gtk_check_button_new_with_label("Rig RX → serial decoders");
   audio_remote_gain=gtk_spin_button_new_with_range(0.,200.,5.);
   audio_serial_gain=gtk_spin_button_new_with_range(0.,200.,5.);
   gtk_spin_button_set_value(GTK_SPIN_BUTTON(audio_remote_gain),100.);
   gtk_spin_button_set_value(GTK_SPIN_BUTTON(audio_serial_gain),100.);
   audio_revision_label=gtk_label_new("Audio revision: —");
   gtk_widget_set_sensitive(audio_remote_check,FALSE);
   gtk_widget_set_sensitive(audio_serial_check,FALSE);
   gtk_widget_set_sensitive(audio_remote_gain,FALSE);
   gtk_widget_set_sensitive(audio_serial_gain,FALSE);
   gtk_widget_set_sensitive(audio_save_button,FALSE);
   gtk_box_pack_start(GTK_BOX(audio_controls),audio_refresh_button,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(audio_controls),audio_save_button,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(audio_controls),audio_remote_check,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(audio_controls),audio_serial_check,FALSE,FALSE,0);
   gtk_box_pack_end(GTK_BOX(audio_controls),audio_revision_label,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(audio_box),audio_controls,FALSE,FALSE,0);
   GtkWidget *gain_controls=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
   gtk_box_pack_start(GTK_BOX(gain_controls),
      gtk_label_new("Remote RX gain (%):"),FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(gain_controls),audio_remote_gain,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(gain_controls),
      gtk_label_new("Serial RX gain (%):"),FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(gain_controls),audio_serial_gain,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(audio_box),gain_controls,FALSE,FALSE,0);
   audio_canvas=gtk_drawing_area_new();
   gtk_widget_set_size_request(audio_canvas,760,340);
   /* Keep a tall multi-rig graph inside the page rather than forcing the
    * routing editor and footer below the bottom of the application window. */
   GtkWidget *audio_scroll=gtk_scrolled_window_new(NULL,NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(audio_scroll),
                                  GTK_POLICY_AUTOMATIC,GTK_POLICY_AUTOMATIC);
   gtk_widget_set_size_request(audio_scroll,-1,310);
   gtk_container_add(GTK_CONTAINER(audio_scroll),audio_canvas);
   gtk_box_pack_start(GTK_BOX(audio_box),audio_scroll,FALSE,FALSE,0);
   audio_port_catalog=gtk_label_new("Server ports: not loaded");
   gtk_label_set_xalign(GTK_LABEL(audio_port_catalog),0.);
   gtk_label_set_line_wrap(GTK_LABEL(audio_port_catalog),TRUE);
   gtk_box_pack_start(GTK_BOX(audio_box),audio_port_catalog,FALSE,FALSE,0);
   audio_status=gtk_label_new("Select a server, then Refresh Audio");
   gtk_label_set_xalign(GTK_LABEL(audio_status),0.);
   gtk_box_pack_start(GTK_BOX(audio_box),audio_status,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(page),audio_frame,FALSE,FALSE,0);
   g_signal_connect(audio_refresh_button,"clicked",G_CALLBACK(audio_fetch),NULL);
   g_signal_connect(audio_save_button,"clicked",G_CALLBACK(audio_save),NULL);
   g_signal_connect(audio_remote_check,"toggled",G_CALLBACK(audio_changed),NULL);
   g_signal_connect(audio_serial_check,"toggled",G_CALLBACK(audio_changed),NULL);
   g_signal_connect(audio_remote_gain,"value-changed",
      G_CALLBACK(audio_gain_changed),NULL);
   g_signal_connect(audio_serial_gain,"value-changed",
      G_CALLBACK(audio_gain_changed),NULL);
   g_signal_connect(audio_canvas,"draw",G_CALLBACK(audio_draw),NULL);
   GtkWidget *notice=gtk_label_new(
      "Server Routing (configuration stage): graph editing is versioned and "
      "server-authorized. Saving does NOT connect physical outputs or key PTT.");
   gtk_label_set_line_wrap(GTK_LABEL(notice),TRUE);
   gtk_label_set_xalign(GTK_LABEL(notice),0.f);
   gtk_box_pack_start(GTK_BOX(page),notice,FALSE,FALSE,0);
   GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL);
   editor=gtk_text_view_new();
   g_signal_connect(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)),
                    "changed",G_CALLBACK(preview_text_changed),NULL);
   gtk_text_view_set_monospace(GTK_TEXT_VIEW(editor),TRUE);
   gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(editor),GTK_WRAP_NONE);
   gtk_container_add(GTK_CONTAINER(scroll),editor);
   gtk_widget_set_hexpand(scroll,TRUE);
   gtk_widget_set_vexpand(scroll,TRUE);
   gtk_box_pack_start(GTK_BOX(page),scroll,TRUE,TRUE,0);
   GtkWidget *footer=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
   status=gtk_label_new("Choose a server and Refresh");
   gtk_label_set_xalign(GTK_LABEL(status),0.f);
   gtk_widget_set_hexpand(status,TRUE);
   revision_label=gtk_label_new("Revision: —");
   gtk_box_pack_start(GTK_BOX(footer),status,TRUE,TRUE,0);
   gtk_box_pack_end(GTK_BOX(footer),revision_label,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(page),footer,FALSE,FALSE,0);
   g_signal_connect(server_entry,"changed",G_CALLBACK(server_changed),NULL);
   g_signal_connect(refresh,"clicked",G_CALLBACK(fetch),NULL);
   g_signal_connect(stage_button,"clicked",G_CALLBACK(stage),NULL);
   g_signal_connect(check,"clicked",G_CALLBACK(validate),NULL);
   g_signal_connect(save_button,"clicked",G_CALLBACK(store),NULL);
   g_signal_connect(copy,"clicked",G_CALLBACK(copy_graph),NULL);
   g_signal_connect(apply,"clicked",G_CALLBACK(apply_client),NULL);
   return page;
}
gboolean gtk_server_routing_result(const char *table,const char *action,
                                   dict *row,const char *profile) {
   if(!g_strcmp0(table,"server-pipelines")) {
      return pipeline_result(action,row,profile);
   }
   if(!g_strcmp0(table,"server-audio-routing")) {
      if(!g_strcmp0(action,"snapshot")) { return audio_result(row,profile); }
      if(g_strcmp0(profile,audio_profile) ||
         g_strcmp0(selected(),audio_profile) || !row) { return TRUE; }
      if(!g_strcmp0(action,"rig")) {
         audio_rig_update(row);
         return TRUE;
      }
      if(!g_strcmp0(action,"port") && audio_port_catalog) {
         const char *block=dict_get(row,"block","");
         const char *pin=dict_get(row,"port","");
         const char *signal=dict_get(row,"signal","");
         const char *direction=dict_get(row,"direction","");
         if(!*block || !*pin || !*signal || !*direction) { return TRUE; }
         const char *before=audio_port_count?
            gtk_label_get_text(GTK_LABEL(audio_port_catalog)):"";
         const char *count=dict_get(row,"multiplicity","1");
         const gboolean unbounded=!strcmp(direction,"out") &&
            !strcmp(count,"0");
         gchar *label=g_strdup_printf("%s%s%s.%s (%s %s, %s%s, %s)",
            before,audio_port_count?"   ·   ":"",block,pin,
            direction,signal,unbounded?"fan-out ":"x",
            unbounded?"unlimited":count,dict_get(row,"unit",""));
         gtk_label_set_text(GTK_LABEL(audio_port_catalog),label);
         g_free(label);
         audio_port_count++;
         return TRUE;
      }
      return TRUE;
   }
   if(g_strcmp0(table,"server-routing"))return FALSE;
   if(!row||!editor||!*requested_profile||
      g_strcmp0(action,"snapshot")||g_strcmp0(profile,requested_profile)||
      g_strcmp0(selected(),requested_profile))return TRUE;
   const char *data=dict_get(row,"data","");
   const char *rev=dict_get(row,"revision","0");
   char *end=NULL;
   gint64 number=g_ascii_strtoll(rev,&end,10);
   if(!end||*end||number<0)return TRUE;
   current_revision=number;
   may_edit=!g_strcmp0(dict_get(row,"writable","false"),"true");
   loaded=TRUE;
   gtk_widget_set_sensitive(save_button,may_edit);
   GtkTextBuffer *buffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
   gtk_text_buffer_set_text(buffer,data,-1);
   gchar *title=g_strdup_printf("Revision: %"G_GINT64_FORMAT,current_revision);
   gtk_label_set_text(GTK_LABEL(revision_label),title);
   g_free(title);
   set_status(may_edit?
      "Server graph loaded (owner/superadmin; inactive until runtime integration)":
      "Server graph loaded read-only; owner/superadmin required to edit");
   return TRUE;
}

/* Server pipeline topology is not exposed by rrserver yet. Keep the
 * second server tab and its cluster selector separate from the client
 * GStreamer pipeline model: displaying client elements here would imply
 * they belong to the selected server. */
/* Inventory is fetched from rrserver, not guessed from client GStreamer. */
static GtkWidget *pipeline_server,*pipeline_status,*pipeline_text;
static char pipeline_profile[128];
static GString *pipeline_buffer;
static void pipeline_fetch(GtkButton *button,gpointer user) {
   (void)button;(void)user;
   GtkWidget *entry=gtk_bin_get_child(GTK_BIN(pipeline_server));
   const char *profile=gtk_entry_get_text(GTK_ENTRY(entry));
   if(!profile || !*profile) { return; }
   g_strlcpy(pipeline_profile,profile,sizeof(pipeline_profile));
   if(!pipeline_buffer) { pipeline_buffer=g_string_new(""); }
   g_string_truncate(pipeline_buffer,0);
   gtk_label_set_text(GTK_LABEL(pipeline_text),"Requesting worker list…");
   if(gtk_admin_command_event(pipeline_status,profile,
      "pipeline-inventory","",NULL,NULL)) {
      gtk_label_set_text(GTK_LABEL(pipeline_status),
         "Request sent to the selected server");
   } else {
      pipeline_profile[0]=0;
      gtk_label_set_text(GTK_LABEL(pipeline_status),"Unable to request pipelines");
   }
}
static void pipeline_changed(GtkComboBox *combo,gpointer data) {
   (void)combo;(void)data;
   pipeline_profile[0]=0;
   if(pipeline_text) { gtk_label_set_text(GTK_LABEL(pipeline_text),"Refresh to inspect this server"); }
}
static gboolean pipeline_result(const char *action,dict *row,const char *profile) {
   if(!pipeline_server || !row || !*pipeline_profile ||
      g_strcmp0(profile,pipeline_profile)) { return TRUE; }
   GtkWidget *entry=gtk_bin_get_child(GTK_BIN(pipeline_server));
   if(g_strcmp0(gtk_entry_get_text(GTK_ENTRY(entry)),pipeline_profile)) {
      return TRUE;
   }
   if(!pipeline_buffer) { pipeline_buffer=g_string_new(""); }
   if(!strcmp(action,"row")) {
      g_string_append_printf(pipeline_buffer,
         "%s   PID %s   IN %s B   OUT %s B   WARN %s   ERR %s\n",
         dict_get(row,"name","?"),dict_get(row,"pid","?"),
         dict_get(row,"input_bytes","0"),dict_get(row,"output_bytes","0"),
         dict_get(row,"warnings","0"),dict_get(row,"errors","0"));
      gtk_label_set_text(GTK_LABEL(pipeline_text),pipeline_buffer->str);
   } else if(!strcmp(action,"end")) {
      if(!pipeline_buffer->len) {
         gtk_label_set_text(GTK_LABEL(pipeline_text),
            "No running fwdsp pipeline workers on this server.");
      }
      gtk_label_set_text(GTK_LABEL(pipeline_status),
         "Live server worker inventory received (read-only)");
   }
   return TRUE;
}
GtkWidget *gtk_server_pipelines_page(void) {
   GtkWidget *page=gtk_box_new(GTK_ORIENTATION_VERTICAL,8);
   gtk_container_set_border_width(GTK_CONTAINER(page),8);
   GtkWidget *row=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6);
   GtkWidget *label=gtk_label_new("Server:");
   pipeline_server=gtk_server_routing_server_selector();
   GtkWidget *refresh=gtk_button_new_with_label("Refresh Workers");
   gtk_widget_set_hexpand(pipeline_server,TRUE);
   gtk_box_pack_start(GTK_BOX(row),label,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(row),pipeline_server,TRUE,TRUE,0);
   gtk_box_pack_start(GTK_BOX(row),refresh,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(page),row,FALSE,FALSE,0);
   GtkWidget *note=gtk_label_new(
      "Running fwdsp processors on the selected server. "
      "This is live server state; editing and device selection will be added "
      "after the server publishes validated pipeline recipes.");
   gtk_label_set_line_wrap(GTK_LABEL(note),TRUE);
   gtk_label_set_xalign(GTK_LABEL(note),0.);
   gtk_box_pack_start(GTK_BOX(page),note,FALSE,FALSE,4);
   GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL);
   pipeline_text=gtk_label_new("Choose a server, then Refresh Workers");
   gtk_label_set_selectable(GTK_LABEL(pipeline_text),TRUE);
   gtk_label_set_xalign(GTK_LABEL(pipeline_text),0.);
   gtk_label_set_yalign(GTK_LABEL(pipeline_text),0.);
   gtk_container_add(GTK_CONTAINER(scroll),pipeline_text);
   gtk_widget_set_vexpand(scroll,TRUE);
   gtk_box_pack_start(GTK_BOX(page),scroll,TRUE,TRUE,0);
   pipeline_status=gtk_label_new("");
   gtk_label_set_xalign(GTK_LABEL(pipeline_status),0.);
   gtk_box_pack_start(GTK_BOX(page),pipeline_status,FALSE,FALSE,0);
   g_signal_connect(refresh,"clicked",G_CALLBACK(pipeline_fetch),NULL);
   g_signal_connect(pipeline_server,"changed",G_CALLBACK(pipeline_changed),NULL);
   return page;
}
