// SPDX-License-Identifier: GPL-2.0-only
/* Configurable, persistent colored soundboard pads. GTK never decodes audio:
 * one core-domain request plays a file into the board's PCM source. */
#include "gtk.soundboard.h"
#include "gtk.floating-panel.h"
#include "gtk.core.h"
#include <rrclient/soundboard.h>
#include <rrclient/database.h>
#include <glib.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

typedef struct {
   unsigned board,columns,rows;
   GtkWidget *root,*grid,*columns_spin,*rows_spin,*route;
   RRFloatPanel *floating;
} gtk_soundboard_t;
static RRFloatPanel *open_boards[RR_SOUNDBOARD_MAX];
static gtk_soundboard_t *board_ui[RR_SOUNDBOARD_MAX];
extern GtkWidget *main_window,*main_notebook;

static char *board_setting(unsigned board,const char *field) {
   char key[112];
   g_snprintf(key,sizeof(key),"audio.soundboard.%u.%s",board,field);
   return rrclient_database_setting_get(key);
}
static gboolean board_is_enabled(unsigned board) {
   char *value=board_setting(board,"enabled");
   gboolean enabled=value && !g_ascii_strcasecmp(value,"true");
   g_free(value);
   return enabled;
}
static void board_request_simple(unsigned board,char action,unsigned pad) {
   rr_soundboard_request_t req={.board=(uint8_t)board,.action=action,
                                .pad=(uint8_t)pad};
   rr_soundboard_request(&req);
}
static void board_widget_destroy(gpointer data) {
   gtk_soundboard_t *panel=data;
   if(!panel) { return; }
   if(panel->board && panel->board<=RR_SOUNDBOARD_MAX) {
      if(board_ui[panel->board-1]==panel) {
         board_ui[panel->board-1]=NULL;
         /* The enclosing floating panel may be destroyed when the main
          * window is rebuilt. Never retain a dangling pointer. */
         open_boards[panel->board-1]=NULL;
      }
   }
   g_free(panel);
}
static void board_color(GtkWidget *button,unsigned board,unsigned index) {
   /* Golden-angle progression gives each pad a distinct default hue.
    * Users can override any pad individually; colors persist in client.db. */
   double hue=fmod((double)index*137.508,360.)/60.;
   double chroma=.38,x=chroma*(1.-fabs(fmod(hue,2.)-1.)),m=.27;
   double r=0.,g=0.,b=0.;
   switch((unsigned)hue) {
      case 0: r=chroma;g=x;break;
      case 1: r=x;g=chroma;break;
      case 2: g=chroma;b=x;break;
      case 3: g=x;b=chroma;break;
      case 4: r=x;b=chroma;break;
      default: r=chroma;b=x;break;
   }
   unsigned red=(unsigned)round((r+m)*255.);
   unsigned green=(unsigned)round((g+m)*255.);
   unsigned blue=(unsigned)round((b+m)*255.);
   char field[48];
   g_snprintf(field,sizeof(field),"pad.%u.color",index+1);
   char *saved=board_setting(board,field);
   unsigned sr=0,sg=0,sb=0;char extra=0;
   if(saved && sscanf(saved,"#%02x%02x%02x%c",
                      &sr,&sg,&sb,&extra)==3 &&
      strlen(saved)==7 && sr<=255 && sg<=255 && sb<=255) {
      red=sr;green=sg;blue=sb;
   }
   g_free(saved);
   char css[420];
   g_snprintf(css,sizeof(css),
      "button.rr-sound-pad {background-image:none;"
      "background-color:rgb(%u,%u,%u);color:#fff;font-weight:bold;"
      "border:1px solid rgba(255,255,255,.35);"
      "min-height:48px;min-width:64px;}"
      "button.rr-sound-pad:hover {background-image:none;"
      "background-color:rgb(%u,%u,%u);}"
      "button.rr-sound-pad:focus {outline:2px solid white;}",
      red,green,blue,red,green,blue);
   GtkStyleContext *context=gtk_widget_get_style_context(button);
   GtkCssProvider *old=g_object_get_data(G_OBJECT(button),"rr-pad-css");
   if(old) {
      gtk_style_context_remove_provider(context,GTK_STYLE_PROVIDER(old));
      g_object_set_data(G_OBJECT(button),"rr-pad-css",NULL);
   }
   GtkCssProvider *provider=gtk_css_provider_new();
   gtk_css_provider_load_from_data(provider,css,-1,NULL);
   gtk_style_context_add_provider(context,GTK_STYLE_PROVIDER(provider),
                                  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
   gtk_style_context_add_class(context,"rr-sound-pad");
   g_object_set_data_full(G_OBJECT(button),"rr-pad-css",provider,g_object_unref);
}
static void board_choose_color(gtk_soundboard_t *panel,GtkWidget *button,
                               unsigned pad) {
   GtkWidget *top=gtk_widget_get_toplevel(panel->root);
   GtkWidget *dialog=gtk_color_chooser_dialog_new("Soundboard pad color",
      GTK_IS_WINDOW(top)?GTK_WINDOW(top):NULL);
   char field[48];
   g_snprintf(field,sizeof(field),"pad.%u.color",pad);
   char *stored=board_setting(panel->board,field);
   GdkRGBA initial={.red=.35,.green=.42,.blue=.65,.alpha=1.};
   if(stored) { gdk_rgba_parse(&initial,stored); }
   gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(dialog),&initial);
   if(gtk_dialog_run(GTK_DIALOG(dialog))==GTK_RESPONSE_OK) {
      GdkRGBA choice;
      gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(dialog),&choice);
      char value[16];
      g_snprintf(value,sizeof(value),"#%02x%02x%02x",
         (unsigned)CLAMP(lround(choice.red*255.),0,255),
         (unsigned)CLAMP(lround(choice.green*255.),0,255),
         (unsigned)CLAMP(lround(choice.blue*255.),0,255));
      char key[112];
      g_snprintf(key,sizeof(key),"audio.soundboard.%u.%s",panel->board,field);
      rrclient_database_setting_set(key,value);
      board_color(button,panel->board,pad-1);
   }
   g_free(stored);
   gtk_widget_destroy(dialog);
}
static char *board_pad_label(unsigned pad,const char *path) {
   if(!path || !*path) {
      return g_strdup_printf("%u\n(empty)",pad);
   }
   char *base=g_path_get_basename(path);
   if(g_utf8_validate(base,-1,NULL) && g_utf8_strlen(base,-1)>14) {
      char *shortened=g_utf8_substring(base,0,13);
      char *label=g_strdup_printf("%u\n%s…",pad,shortened);
      g_free(shortened);
      g_free(base);
      return label;
   }
   char *label=g_strdup_printf("%u\n%s",pad,base);
   g_free(base);
   return label;
}
static void board_choose_file(gtk_soundboard_t *panel,unsigned pad) {
   GtkWidget *top=gtk_widget_get_toplevel(panel->root);
   GtkWidget *chooser=gtk_file_chooser_dialog_new("Choose sound for pad",
      GTK_IS_WINDOW(top)?GTK_WINDOW(top):NULL,GTK_FILE_CHOOSER_ACTION_OPEN,
      "_Cancel",GTK_RESPONSE_CANCEL,"_Use sound",GTK_RESPONSE_ACCEPT,NULL);
   GtkFileFilter *audio=gtk_file_filter_new();
   gtk_file_filter_set_name(audio,"Audio files (Ogg, WAV, MP3)");
   const char *patterns[]={"*.ogg","*.wav","*.mp3","*.OGG","*.WAV","*.MP3"};
   for(unsigned i=0;i<G_N_ELEMENTS(patterns);i++) {
      gtk_file_filter_add_pattern(audio,patterns[i]);
   }
   gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(chooser),audio);
   GtkFileFilter *all=gtk_file_filter_new();
   gtk_file_filter_set_name(all,"All files");
   gtk_file_filter_add_pattern(all,"*");
   gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(chooser),all);
   char field[48];
   g_snprintf(field,sizeof(field),"pad.%u.file",pad);
   char *existing=board_setting(panel->board,field);
   if(existing && *existing) {
      gtk_file_chooser_set_filename(GTK_FILE_CHOOSER(chooser),existing);
   } else {
      gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(chooser),
                                          g_get_user_special_dir(G_USER_DIRECTORY_MUSIC)?
                                          g_get_user_special_dir(G_USER_DIRECTORY_MUSIC):
                                          g_get_home_dir());
   }
   g_free(existing);
   /* The native GTK chooser provides filename search (Ctrl+F) in addition
    * to these extension filters; no shell-based file enumeration. */
   if(gtk_dialog_run(GTK_DIALOG(chooser))==GTK_RESPONSE_ACCEPT) {
      char *path=gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(chooser));
      if(path && strlen(path)<sizeof(((rr_soundboard_request_t *)0)->path)) {
         rr_soundboard_request_t req={.action='F',.board=panel->board,.pad=pad};
         g_strlcpy(req.path,path,sizeof(req.path));
         rr_soundboard_request(&req);
         /* UI lookup is persisted through the core; display immediately. */
         char key[112];
         g_snprintf(key,sizeof(key),"audio.soundboard.%u.%s",panel->board,field);
         rrclient_database_setting_set(key,path);
      }
      g_free(path);
   }
   gtk_widget_destroy(chooser);
}
static gboolean board_pad_press(GtkWidget *widget,GdkEventButton *event,
                                gpointer data) {
   gtk_soundboard_t *panel=data;
   unsigned pad=GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(widget),"rr-pad"));
   if(event->button==3) {
      board_choose_color(panel,widget,pad);
      return TRUE;
   }
   if(event->button==1 && (event->state&GDK_SHIFT_MASK)) {
      board_choose_file(panel,pad);
      /* Recreate pad labels without destroying widgets during this event. */
      char field[48];
      g_snprintf(field,sizeof(field),"pad.%u.file",pad);
      char *path=board_setting(panel->board,field);
      char *label=board_pad_label(pad,path);
      gtk_button_set_label(GTK_BUTTON(widget),label);
      gtk_widget_set_tooltip_text(widget,path?path:"Shift-click to assign audio");
      g_free(label);g_free(path);
      return TRUE;
   }
   return FALSE;
}
static void board_pad_clicked(GtkButton *button,gpointer data) {
   gtk_soundboard_t *panel=data;
   unsigned pad=GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button),"rr-pad"));
   /* SELECT first, then issue the core's independent one-shot trigger.
    * Unlike synthesizing T=true/T=false, P never resets a wired gate's
    * trigger_high state or suppresses a click while that gate is held. */
   rr_soundboard_request(&(rr_soundboard_request_t){
      .action='N',.board=(uint8_t)panel->board,.selector=(double)pad
   });
   board_request_simple(panel->board,'P',pad);
}
static void board_build_grid(gtk_soundboard_t *panel) {
   GList *children=gtk_container_get_children(GTK_CONTAINER(panel->grid));
   for(GList *item=children;item;item=item->next) {
      gtk_widget_destroy(GTK_WIDGET(item->data));
   }
   g_list_free(children);
   for(unsigned i=0;i<panel->columns*panel->rows;i++) {
      unsigned pad=i+1;
      GtkWidget *button=gtk_button_new();
      g_object_set_data(G_OBJECT(button),"rr-pad",GUINT_TO_POINTER(pad));
      char field[48];
      g_snprintf(field,sizeof(field),"pad.%u.file",pad);
      char *path=board_setting(panel->board,field);
      char *label=board_pad_label(pad,path);
      gtk_button_set_label(GTK_BUTTON(button),label);
      gtk_widget_set_tooltip_text(button,path && *path?path:
         "Click: play · Shift-click: assign sound · Right-click: choose color");
      gtk_widget_set_size_request(button,70,60);
      gtk_widget_set_hexpand(button,TRUE);
      gtk_widget_set_vexpand(button,TRUE);
      board_color(button,panel->board,i);
      gtk_grid_attach(GTK_GRID(panel->grid),button,i%panel->columns,
                      i/panel->columns,1,1);
      gtk_widget_add_events(button,GDK_BUTTON_PRESS_MASK);
      g_signal_connect(button,"button-press-event",G_CALLBACK(board_pad_press),panel);
      g_signal_connect(button,"clicked",G_CALLBACK(board_pad_clicked),panel);
      g_free(label);g_free(path);
   }
   gtk_widget_show_all(panel->grid);
}
static void board_apply_size(GtkButton *button,gpointer data) {
   (void)button;
   gtk_soundboard_t *panel=data;
   panel->columns=(unsigned)gtk_spin_button_get_value_as_int(
      GTK_SPIN_BUTTON(panel->columns_spin));
   panel->rows=(unsigned)gtk_spin_button_get_value_as_int(
      GTK_SPIN_BUTTON(panel->rows_spin));
   rr_soundboard_request_t req={.action='S',.board=panel->board,
      .columns=panel->columns,.rows=panel->rows};
   rr_soundboard_request(&req);
   board_build_grid(panel);
}
static void board_route_changed(GtkComboBox *combo,gpointer data) {
   gtk_soundboard_t *panel=data;
   const char *id=gtk_combo_box_get_active_id(combo);
   if(!id || !*id) { return; }
   rr_soundboard_request_t req={.action='R',.board=panel->board,.route=*id};
   rr_soundboard_request(&req);
}
static void board_remove(GtkButton *button,gpointer data) {
   (void)button;
   gtk_soundboard_t *panel=data;
   GtkWidget *top=gtk_widget_get_toplevel(panel->root);
   GtkWidget *dialog=gtk_message_dialog_new(
      GTK_IS_WINDOW(top)?GTK_WINDOW(top):NULL,
      GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,GTK_MESSAGE_WARNING,
      GTK_BUTTONS_YES_NO,"Remove Soundboard %u from routing?",panel->board);
   gboolean remove=gtk_dialog_run(GTK_DIALOG(dialog))==GTK_RESPONSE_YES;
   gtk_widget_destroy(dialog);
   if(remove) {
      board_request_simple(panel->board,'D',0);
      if(panel->floating) {
         rr_floating_panel_hide(panel->floating);
      }
   }
}
GtkWidget *gtk_soundboard_widget_new(unsigned slot) {
   if(!slot || slot>RR_SOUNDBOARD_MAX) { return NULL; }
   gtk_soundboard_t *panel=g_new0(gtk_soundboard_t,1);
   panel->board=slot;
   char *columns=board_setting(slot,"columns");
   char *rows=board_setting(slot,"rows");
   panel->columns=columns?CLAMP(atoi(columns),1,8):4;
   panel->rows=rows?CLAMP(atoi(rows),1,8):4;
   g_free(columns);
   g_free(rows);
   GtkWidget *outer=gtk_box_new(GTK_ORIENTATION_VERTICAL,6);
   panel->root=outer;
   gtk_container_set_border_width(GTK_CONTAINER(outer),10);
   g_object_set_data_full(G_OBJECT(outer),"rr-soundboard-ui",panel,
                          board_widget_destroy);
   GtkWidget *tools=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6);
   gtk_box_pack_start(GTK_BOX(outer),tools,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(tools),gtk_label_new("Columns"),FALSE,FALSE,0);
   panel->columns_spin=gtk_spin_button_new_with_range(1,8,1);
   gtk_spin_button_set_value(GTK_SPIN_BUTTON(panel->columns_spin),panel->columns);
   gtk_box_pack_start(GTK_BOX(tools),panel->columns_spin,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(tools),gtk_label_new("Rows"),FALSE,FALSE,0);
   panel->rows_spin=gtk_spin_button_new_with_range(1,8,1);
   gtk_spin_button_set_value(GTK_SPIN_BUTTON(panel->rows_spin),panel->rows);
   gtk_box_pack_start(GTK_BOX(tools),panel->rows_spin,FALSE,FALSE,0);
   GtkWidget *resize=gtk_button_new_with_label("Apply size");
   gtk_box_pack_start(GTK_BOX(tools),resize,FALSE,FALSE,0);
   g_signal_connect(resize,"clicked",G_CALLBACK(board_apply_size),panel);
   GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
      GTK_POLICY_AUTOMATIC,GTK_POLICY_AUTOMATIC);
   gtk_scrolled_window_set_propagate_natural_width(
      GTK_SCROLLED_WINDOW(scroll),FALSE);
   gtk_scrolled_window_set_propagate_natural_height(
      GTK_SCROLLED_WINDOW(scroll),FALSE);
   gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(scroll),120);
   gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll),100);
   gtk_box_pack_start(GTK_BOX(outer),scroll,TRUE,TRUE,0);
   panel->grid=gtk_grid_new();
   gtk_grid_set_row_spacing(GTK_GRID(panel->grid),4);
   gtk_grid_set_column_spacing(GTK_GRID(panel->grid),4);
   gtk_grid_set_row_homogeneous(GTK_GRID(panel->grid),TRUE);
   gtk_grid_set_column_homogeneous(GTK_GRID(panel->grid),TRUE);
   gtk_widget_set_hexpand(panel->grid,TRUE);
   gtk_widget_set_vexpand(panel->grid,TRUE);
   gtk_container_add(GTK_CONTAINER(scroll),panel->grid);
   GtkWidget *footer=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6);
   gtk_box_pack_start(GTK_BOX(outer),footer,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(footer),gtk_label_new("Output"),FALSE,FALSE,0);
   panel->route=gtk_combo_box_text_new();
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(panel->route),"M","Unconnected");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(panel->route),"L","RX left");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(panel->route),"R","RX right");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(panel->route),"S","RX stereo");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(panel->route),"T","TX mix (PTT interlocked)");
   char *saved_route=board_setting(slot,"route");
   gtk_combo_box_set_active_id(GTK_COMBO_BOX(panel->route),
      saved_route && strchr("LRSMT",*saved_route)?saved_route:"M");
   g_free(saved_route);
   g_signal_connect(panel->route,"changed",G_CALLBACK(board_route_changed),panel);
   gtk_box_pack_start(GTK_BOX(footer),panel->route,FALSE,FALSE,0);
   GtkWidget *remove=gtk_button_new_with_label("Remove board");
   gtk_box_pack_end(GTK_BOX(footer),remove,FALSE,FALSE,0);
   g_signal_connect(remove,"clicked",G_CALLBACK(board_remove),panel);
   GtkWidget *hint=gtk_label_new(
      "Click: play  ·  Shift-click: assign Ogg/WAV/MP3  ·  Right-click: pad color");
   gtk_label_set_xalign(GTK_LABEL(hint),0);
   gtk_box_pack_start(GTK_BOX(outer),hint,FALSE,FALSE,0);
   board_build_grid(panel);
   return outer;
}
void gtk_soundboard_open(unsigned slot,gboolean create) {
   if(!slot || slot>RR_SOUNDBOARD_MAX) { return; }
   if(!create && !board_is_enabled(slot)) { return; }
   if(create && !board_is_enabled(slot)) {
      char *columns=board_setting(slot,"columns");
      char *rows=board_setting(slot,"rows");
      rr_soundboard_request(&(rr_soundboard_request_t){
         .action='A',.board=(uint8_t)slot,
         .columns=columns?CLAMP(atoi(columns),1,8):4,
         .rows=rows?CLAMP(atoi(rows),1,8):4
      });
      char key[96];
      g_snprintf(key,sizeof(key),"audio.soundboard.%u.enabled",slot);
      rrclient_database_setting_set(key,"true");
      g_free(columns);
      g_free(rows);
   }
   if(open_boards[slot-1]) {
      rr_floating_panel_present(open_boards[slot-1]);
      return;
   }
   GtkWidget *overlay=main_window?
      gtk_bin_get_child(GTK_BIN(main_window)):NULL;
   if(!GTK_IS_OVERLAY(overlay) || !GTK_IS_NOTEBOOK(main_notebook)) {
      return;
   }
   char title[64];
   g_snprintf(title,sizeof(title),"Soundboard %u",slot);
   char id[64];
   g_snprintf(id,sizeof(id),"soundboard-controls-%u",slot);
   RRFloatPanel *floating=rr_floating_panel_new(GTK_OVERLAY(overlay),
      GTK_NOTEBOOK(main_notebook),id,title);
   if(!floating) { return; }
   open_boards[slot-1]=floating;
   rr_floating_panel_set_initial_centered(floating,TRUE);
   rr_floating_panel_set_resizable(floating,TRUE);
   rr_floating_panel_set_closable(floating,TRUE);
   rr_floating_panel_set_dimensions(floating,520,480);
   GtkWidget *controls=gtk_soundboard_widget_new(slot);
   if(!controls) {
      open_boards[slot-1]=NULL;
      rr_floating_panel_destroy(floating);
      return;
   }
   gtk_soundboard_t *panel=g_object_get_data(G_OBJECT(controls),"rr-soundboard-ui");
   panel->floating=floating;
   board_ui[slot-1]=panel;
   gtk_box_pack_start(GTK_BOX(rr_floating_panel_body(floating)),
                      controls,TRUE,TRUE,0);
   gtk_widget_show_all(controls);
   rr_floating_panel_present(floating);
}
void gtk_soundboard_add(void) {
   for(unsigned slot=1;slot<=RR_SOUNDBOARD_MAX;slot++) {
      if(!board_is_enabled(slot)) {
         gtk_soundboard_open(slot,TRUE);
         return;
      }
   }
   GtkWidget *dialog=gtk_message_dialog_new(NULL,0,GTK_MESSAGE_INFO,
      GTK_BUTTONS_CLOSE,"Maximum of %u soundboards reached",RR_SOUNDBOARD_MAX);
   gtk_dialog_run(GTK_DIALOG(dialog));
   gtk_widget_destroy(dialog);
}
