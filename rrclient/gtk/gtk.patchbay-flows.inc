/* Named, non-destructive patchbay flows. A flow owns no graph nodes or
 * cables: it groups stable IDs for navigation and draws behind its members.
 * Moving and rewiring nodes leave their membership unchanged. */
typedef struct {
   char id[48],name[96];
   GPtrArray *members; /* owned strings */
} routing_flow_t;
static GPtrArray *routing_flows;
static guint routing_flow_next;
static char routing_flow_edit_id[48];
static GtkWidget *routing_flow_stop_window;
static gboolean routing_flow_member_click(double x,double y);
static gboolean routing_flow_context(GdkEventButton *event,double x,double y);
static void routing_flow_free(gpointer data) {
   routing_flow_t *f=data;
   if(f->members)g_ptr_array_unref(f->members);
   g_free(f);
}
static void routing_flows_load(void) {
   if(routing_flows)return;
   routing_flows=g_ptr_array_new_with_free_func(routing_flow_free);
   gchar *text=rrclient_database_setting_get("audio.graph.flows.v1");
   if(!text)return;
   GKeyFile *k=g_key_file_new();
   if(g_key_file_load_from_data(k,text,-1,G_KEY_FILE_NONE,NULL)) {
      routing_flow_next=MAX(0,g_key_file_get_integer(k,"flows","serial",NULL));
      gint n=CLAMP(g_key_file_get_integer(k,"flows","count",NULL),0,96);
      for(gint i=0;i<n;i++) {
         char group[40];g_snprintf(group,sizeof(group),"flow.%d",i);
         gchar *id=g_key_file_get_string(k,group,"id",NULL);
         gchar *name=g_key_file_get_string(k,group,"name",NULL);
         if(id && name && *id && *name && strlen(id)<48 &&
            strlen(name)<96 && g_utf8_validate(name,-1,NULL)) {
            routing_flow_t *f=g_new0(routing_flow_t,1);
            g_strlcpy(f->id,id,sizeof(f->id));
            g_strlcpy(f->name,name,sizeof(f->name));
            f->members=g_ptr_array_new_with_free_func(g_free);
            gsize count=0;
            gchar **members=g_key_file_get_string_list(k,group,"members",&count,NULL);
            for(gsize m=0;members && m<MIN(count,256);m++)
               if(members[m] && *members[m] && strlen(members[m])<RR_CONTROL_NAME_LEN)
                  g_ptr_array_add(f->members,g_strdup(members[m]));
            g_strfreev(members);
            g_ptr_array_add(routing_flows,f);
         }
         g_free(id);g_free(name);
      }
   }
   g_key_file_unref(k);g_free(text);
}
static void routing_flows_save(void) {
   routing_flows_load();
   GKeyFile *k=g_key_file_new();
   g_key_file_set_integer(k,"flows","version",1);
   g_key_file_set_integer(k,"flows","serial",(gint)routing_flow_next);
   g_key_file_set_integer(k,"flows","count",(gint)routing_flows->len);
   for(guint i=0;i<routing_flows->len;i++) {
      routing_flow_t *f=g_ptr_array_index(routing_flows,i);
      char group[40];g_snprintf(group,sizeof(group),"flow.%u",i);
      g_key_file_set_string(k,group,"id",f->id);
      g_key_file_set_string(k,group,"name",f->name);
      g_key_file_set_string_list(k,group,"members",
         (const gchar *const *)f->members->pdata,f->members->len);
   }
   gchar *data=g_key_file_to_data(k,NULL,NULL);
   if(data)rrclient_database_setting_set("audio.graph.flows.v1",data);
   g_free(data);g_key_file_unref(k);
}
static routing_flow_t *routing_flow_find(const char *id) {
   routing_flows_load();
   for(guint i=0;i<routing_flows->len;i++) {
      routing_flow_t *f=g_ptr_array_index(routing_flows,i);
      if(!g_strcmp0(f->id,id))return f;
   }
   return NULL;
}
/* One geometry calculation for drawing and hit testing. Missing or hidden
 * nodes never widen the group; membership remains stored across reconnects. */
static gboolean routing_flow_bounds(const routing_flow_t *f,
   const rr_audio_graph_snapshot_t *graph,double *x,double *y,double *w,double *h) {
   double left=G_MAXDOUBLE,top=G_MAXDOUBLE,right=-G_MAXDOUBLE,bottom=-G_MAXDOUBLE;
   for(guint m=0;m<f->members->len;m++) {
      const char *id=g_ptr_array_index(f->members,m);
      gboolean found=FALSE;
      for(guint i=0;graph && i<graph->node_count;i++) {
         const rr_ag_view_node_t *node=&graph->nodes[i];
         if(strcmp(node->id,id) || !routing_pcm_node_visible(node))continue;
         double px=routing_node_x(node),py=routing_node_y(node);
         left=MIN(left,px);top=MIN(top,py);
         right=MAX(right,px+RR_GTK_GRAPH_NODE_W);
         bottom=MAX(bottom,py+RR_GTK_GRAPH_NODE_H);
         found=TRUE;break;
      }
      if(!found) {
         gate_view_t *b=rr_logic_find(id);
         if(b && routing_logic_visible &&
            rr_logic_page_of(id)==rr_logic_canvas_get_page()) {
            left=MIN(left,b->x);top=MIN(top,b->y);
            right=MAX(right,b->x+(b->note?b->width:RR_GTK_GRAPH_NODE_W));
            bottom=MAX(bottom,b->y+(b->note?b->height:RR_GTK_GRAPH_NODE_H));
         }
      }
   }
   if(right<left || bottom<top)return FALSE;
   *x=left-26.;*y=top-43.;
   *w=right-left+52.;*h=bottom-top+69.;
   return TRUE;
}
static routing_flow_t *routing_flow_at(double x,double y) {
   routing_flows_load();
   for(gint i=(gint)routing_flows->len-1;i>=0;i--) {
      routing_flow_t *f=g_ptr_array_index(routing_flows,i);
      double fx,fy,fw,fh;
      if(routing_flow_bounds(f,graph_snapshot,&fx,&fy,&fw,&fh) &&
         x>=fx && x<=fx+fw && y>=fy && y<=fy+fh)return f;
   }
   return NULL;
}
static void routing_flows_draw(cairo_t *cr,const rr_audio_graph_snapshot_t *graph) {
   routing_flows_load();
   for(guint fidx=0;fidx<routing_flows->len;fidx++) {
      routing_flow_t *f=g_ptr_array_index(routing_flows,fidx);
      double x,y,w,h;
      if(!routing_flow_bounds(f,graph,&x,&y,&w,&h))continue;
      cairo_save(cr);
      cairo_new_path(cr);
      const double rad=14.;
      cairo_arc(cr,x+w-rad,y+rad,rad,-G_PI/2.,0.);
      cairo_arc(cr,x+w-rad,y+h-rad,rad,0.,G_PI/2.);
      cairo_arc(cr,x+rad,y+h-rad,rad,G_PI/2.,G_PI);
      cairo_arc(cr,x+rad,y+rad,rad,G_PI,3.*G_PI/2.);
      cairo_close_path(cr);
      gboolean editing=!strcmp(routing_flow_edit_id,f->id);
      cairo_set_source_rgba(cr,.29,.58,.79,editing?.12:.065);
      cairo_fill_preserve(cr);
      cairo_set_source_rgba(cr,.42,.70,.88,editing?.77:.28);
      cairo_set_line_width(cr,editing?2.:1.2);
      const double dash[]={8.,5.};cairo_set_dash(cr,dash,2,0);
      cairo_stroke(cr);
      cairo_set_dash(cr,NULL,0,0);
      cairo_restore(cr);
   }
}
/* Header is painted after cables and blocks, so crossing wires never
 * obscure the group name. Its backdrop itself remains behind the graph. */
static void routing_flows_draw_labels(cairo_t *cr) {
   routing_flows_load();
   for(guint i=0;i<routing_flows->len;i++) {
      routing_flow_t *f=g_ptr_array_index(routing_flows,i);
      double x,y,w,h;
      if(!routing_flow_bounds(f,graph_snapshot,&x,&y,&w,&h))continue;
      cairo_save(cr);
      /* Distinct header margin, independent of block body and sockets. */
      cairo_rectangle(cr,x+2.,y+2.,w-4.,28.);
      cairo_set_source_rgba(cr,.16,.32,.45,.23);cairo_fill(cr);
      cairo_set_source_rgba(cr,.83,.93,1.,.97);
      /* Pango keeps long user labels legible and clipped to the margin,
       * instead of overflowing into unrelated blocks. */
      PangoLayout *layout=pango_cairo_create_layout(cr);
      PangoFontDescription *font=pango_font_description_from_string("Sans Bold 11");
      pango_layout_set_font_description(layout,font);
      pango_layout_set_text(layout,f->name,-1);
      pango_layout_set_width(layout,(int)MAX(1.,w-28.)*PANGO_SCALE);
      pango_layout_set_ellipsize(layout,PANGO_ELLIPSIZE_END);
      cairo_move_to(cr,x+13.,y+7.);
      pango_cairo_show_layout(cr,layout);
      pango_font_description_free(font);
      g_object_unref(layout);
      cairo_restore(cr);
   }
}
static void routing_flow_create_selected(GtkMenuItem *item,gpointer user) {
   (void)item;(void)user;
   routing_flows_load();
   if(!graph_selection || !g_hash_table_size(graph_selection) ||
      routing_flows->len>=96)return;
   GtkWidget *top=graph_canvas?gtk_widget_get_toplevel(graph_canvas):NULL;
   GtkWidget *dlg=gtk_dialog_new_with_buttons("Label Flow",
      GTK_IS_WINDOW(top)?GTK_WINDOW(top):NULL,GTK_DIALOG_MODAL,
      "_Cancel",GTK_RESPONSE_CANCEL,"_Label",GTK_RESPONSE_ACCEPT,NULL);
   GtkWidget *area=gtk_dialog_get_content_area(GTK_DIALOG(dlg));
   GtkWidget *label=gtk_label_new("A Flow organizes selected blocks and their wires. It does not change routing.");
   gtk_label_set_line_wrap(GTK_LABEL(label),TRUE);
   gtk_box_pack_start(GTK_BOX(area),label,FALSE,FALSE,8);
   GtkWidget *entry=gtk_entry_new();
   gtk_entry_set_placeholder_text(GTK_ENTRY(entry),"Flow name");
   gtk_entry_set_text(GTK_ENTRY(entry),"New Flow");
   gtk_box_pack_start(GTK_BOX(area),entry,FALSE,FALSE,8);
   gtk_widget_show_all(dlg);
   if(gtk_dialog_run(GTK_DIALOG(dlg))==GTK_RESPONSE_ACCEPT) {
      const char *name=gtk_entry_get_text(GTK_ENTRY(entry));
      if(name && *name && strlen(name)<96 && g_utf8_validate(name,-1,NULL)) {
         routing_flow_t *f=g_new0(routing_flow_t,1);
         g_snprintf(f->id,sizeof(f->id),"flow.%u",++routing_flow_next);
         g_strlcpy(f->name,name,sizeof(f->name));
         f->members=g_ptr_array_new_with_free_func(g_free);
         GHashTableIter it;gpointer key;
         g_hash_table_iter_init(&it,graph_selection);
         while(g_hash_table_iter_next(&it,&key,NULL))
            if(strlen((const char *)key)<RR_CONTROL_NAME_LEN)
               g_ptr_array_add(f->members,g_strdup(key));
         g_ptr_array_add(routing_flows,f);
         routing_flows_save();
         if(graph_canvas)gtk_widget_queue_draw(graph_canvas);
      }
   }
   gtk_widget_destroy(dlg);
}
/* Mode lifetime is explicit: clicking Stop editing destroys the floating
 * window, not merely hides it. No graph mutations occur while editing. */
static void routing_flow_stop_edit(GtkWidget *widget,gpointer user) {
   (void)widget;(void)user;
   routing_flow_edit_id[0]=0;
   GtkWidget *window=routing_flow_stop_window;
   routing_flow_stop_window=NULL;
   if(window)gtk_widget_destroy(window);
   if(graph_canvas)gtk_widget_queue_draw(graph_canvas);
}
static void routing_flow_edit_window_gone(GtkWidget *widget,gpointer user) {
   (void)user;
   if(routing_flow_stop_window==widget)routing_flow_stop_window=NULL;
   routing_flow_edit_id[0]=0;
   if(graph_canvas)gtk_widget_queue_draw(graph_canvas);
}
static void routing_flow_begin_edit(GtkMenuItem *item,gpointer user) {
   (void)user;
   const char *id=g_object_get_data(G_OBJECT(item),"flow-id");
   if(!routing_flow_find(id))return;
   if(routing_flow_stop_window)routing_flow_stop_edit(NULL,NULL);
   g_strlcpy(routing_flow_edit_id,id,sizeof(routing_flow_edit_id));
   GtkWidget *top=graph_canvas?gtk_widget_get_toplevel(graph_canvas):NULL;
   GtkWidget *win=gtk_window_new(GTK_WINDOW_TOPLEVEL);
   routing_flow_stop_window=win;
   gtk_window_set_title(GTK_WINDOW(win),"Editing Flow");
   gtk_window_set_decorated(GTK_WINDOW(win),FALSE);
   gtk_window_set_type_hint(GTK_WINDOW(win),GDK_WINDOW_TYPE_HINT_UTILITY);
   gtk_window_set_skip_taskbar_hint(GTK_WINDOW(win),TRUE);
   gtk_window_set_keep_above(GTK_WINDOW(win),TRUE);
   if(GTK_IS_WINDOW(top))
      gtk_window_set_transient_for(GTK_WINDOW(win),GTK_WINDOW(top));
   GtkWidget *button=gtk_button_new_with_label("Stop editing");
   gtk_widget_set_tooltip_text(button,
      "Finish editing Flow membership; click blocks to add or remove them");
   gtk_container_add(GTK_CONTAINER(win),button);
   gtk_container_set_border_width(GTK_CONTAINER(win),7);
   g_signal_connect(button,"clicked",G_CALLBACK(routing_flow_stop_edit),NULL);
   g_signal_connect(win,"destroy",G_CALLBACK(routing_flow_edit_window_gone),NULL);
   /* If the canvas goes away, the temporary edit window must go too. */
   if(graph_canvas)
      g_signal_connect_object(graph_canvas,"destroy",
         G_CALLBACK(gtk_widget_destroy),win,G_CONNECT_SWAPPED);
   gtk_widget_show_all(win);
   if(graph_canvas && gtk_widget_get_window(graph_canvas)) {
      gint x=0,y=0;
      gdk_window_get_origin(gtk_widget_get_window(graph_canvas),&x,&y);
      gtk_window_move(GTK_WINDOW(win),x+24,y+24);
   }
   if(graph_canvas)gtk_widget_queue_draw(graph_canvas);
}
static void routing_flow_label(GtkMenuItem *item,gpointer user) {
   (void)user;
   routing_flow_t *f=routing_flow_find(
      g_object_get_data(G_OBJECT(item),"flow-id"));
   if(!f)return;
   GtkWidget *top=graph_canvas?gtk_widget_get_toplevel(graph_canvas):NULL;
   GtkWidget *dlg=gtk_dialog_new_with_buttons("Edit Flow Label",
      GTK_IS_WINDOW(top)?GTK_WINDOW(top):NULL,
      GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,
      "_Cancel",GTK_RESPONSE_CANCEL,"_Save",GTK_RESPONSE_ACCEPT,NULL);
   GtkWidget *box=gtk_dialog_get_content_area(GTK_DIALOG(dlg));
   GtkWidget *entry=gtk_entry_new();
   gtk_entry_set_max_length(GTK_ENTRY(entry),95);
   gtk_entry_set_text(GTK_ENTRY(entry),f->name);
   gtk_box_pack_start(GTK_BOX(box),
      gtk_label_new("Label displayed above the Flow blocks"),FALSE,FALSE,7);
   gtk_box_pack_start(GTK_BOX(box),entry,FALSE,FALSE,7);
   gtk_widget_show_all(dlg);
   if(gtk_dialog_run(GTK_DIALOG(dlg))==GTK_RESPONSE_ACCEPT) {
      const char *name=gtk_entry_get_text(GTK_ENTRY(entry));
      if(*name && strlen(name)<sizeof(f->name) &&
         g_utf8_validate(name,-1,NULL)) {
         g_strlcpy(f->name,name,sizeof(f->name));
         routing_flows_save();
         if(graph_canvas)gtk_widget_queue_draw(graph_canvas);
      }
   }
   gtk_widget_destroy(dlg);
}
static void routing_flow_delete(GtkMenuItem *item,gpointer user) {
   (void)user;
   const char *id=g_object_get_data(G_OBJECT(item),"flow-id");
   routing_flow_t *f=routing_flow_find(id);
   if(!f)return;
   GtkWidget *top=graph_canvas?gtk_widget_get_toplevel(graph_canvas):NULL;
   GtkWidget *dlg=gtk_message_dialog_new(
      GTK_IS_WINDOW(top)?GTK_WINDOW(top):NULL,
      GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,
      GTK_MESSAGE_WARNING,GTK_BUTTONS_NONE,
      "Delete Flow marking “%s”?",f->name);
   gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dlg),
      "Only the translucent region, label and group membership will be deleted. "
      "The blocks and all their wires are unchanged.");
   gtk_dialog_add_buttons(GTK_DIALOG(dlg),"_Cancel",GTK_RESPONSE_CANCEL,
      "_Delete Flow",GTK_RESPONSE_ACCEPT,NULL);
   gboolean confirmed=gtk_dialog_run(GTK_DIALOG(dlg))==GTK_RESPONSE_ACCEPT;
   gtk_widget_destroy(dlg);
   if(!confirmed)return;
   if(!strcmp(routing_flow_edit_id,id))
      routing_flow_stop_edit(NULL,NULL);
   for(guint i=0;i<routing_flows->len;i++) {
      if(g_ptr_array_index(routing_flows,i)==f) {
         g_ptr_array_remove_index(routing_flows,i);
         routing_flows_save();
         if(graph_canvas)gtk_widget_queue_draw(graph_canvas);
         break;
      }
   }
}
static void routing_flow_menu_item(GtkWidget *menu,const char *label,
      const char *id,GCallback callback) {
   GtkWidget *item=gtk_menu_item_new_with_label(label);
   g_object_set_data_full(G_OBJECT(item),"flow-id",g_strdup(id),g_free);
   g_signal_connect(item,"activate",callback,NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu),item);
}
/* Only used after higher-priority block/pin/wire menus have declined the
 * event. Consequently a right-click on a block never steals its own menu. */
static gboolean routing_flow_context(GdkEventButton *event,double x,double y) {
   routing_flow_t *f=routing_flow_at(x,y);
   if(!f)return FALSE;
   GtkWidget *menu=gtk_menu_new();
   routing_flow_menu_item(menu,"Edit Flow",f->id,
      G_CALLBACK(routing_flow_begin_edit));
   routing_flow_menu_item(menu,"Edit Label…",f->id,
      G_CALLBACK(routing_flow_label));
   routing_flow_menu_item(menu,"Delete Flow…",f->id,
      G_CALLBACK(routing_flow_delete));
   g_signal_connect_swapped(menu,"selection-done",
      G_CALLBACK(gtk_widget_destroy),menu);
   gtk_widget_show_all(menu);
   gtk_menu_popup_at_pointer(GTK_MENU(menu),(GdkEvent *)event);
   return TRUE;
}
static void routing_flows_append_menu(GtkWidget *menu) {
   routing_flows_load();
   GtkWidget *create=gtk_menu_item_new_with_label("Label Flow…");
   gtk_widget_set_sensitive(create,graph_selection &&
      g_hash_table_size(graph_selection)>0);
   g_signal_connect(create,"activate",G_CALLBACK(routing_flow_create_selected),NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu),create);
   if(routing_flows->len) {
      GtkWidget *parent=gtk_menu_item_new_with_label("Flows");
      GtkWidget *submenu=gtk_menu_new();
      for(guint i=0;i<routing_flows->len;i++) {
         routing_flow_t *f=g_ptr_array_index(routing_flows,i);
         GtkWidget *it=gtk_menu_item_new_with_label(f->name);
         GtkWidget *actions=gtk_menu_new();
         gtk_menu_item_set_submenu(GTK_MENU_ITEM(it),actions);
         routing_flow_menu_item(actions,"Edit Flow",f->id,
            G_CALLBACK(routing_flow_begin_edit));
         routing_flow_menu_item(actions,"Edit Label…",f->id,
            G_CALLBACK(routing_flow_label));
         routing_flow_menu_item(actions,"Delete Flow…",f->id,
            G_CALLBACK(routing_flow_delete));
         gtk_menu_shell_append(GTK_MENU_SHELL(submenu),it);
      }
      gtk_menu_item_set_submenu(GTK_MENU_ITEM(parent),submenu);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu),parent);
   }
}
