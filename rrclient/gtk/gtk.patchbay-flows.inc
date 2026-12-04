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
      /* Distinct header margin, independent of block body and sockets. */
      cairo_rectangle(cr,x+2.,y+2.,w-4.,28.);
      cairo_set_source_rgba(cr,.16,.32,.45,.23);cairo_fill(cr);
      cairo_set_source_rgba(cr,.83,.93,1.,.97);
      cairo_select_font_face(cr,"Sans",CAIRO_FONT_SLANT_NORMAL,CAIRO_FONT_WEIGHT_BOLD);
      cairo_set_font_size(cr,12.);
      cairo_move_to(cr,x+13.,y+20.);
      cairo_show_text(cr,f->name);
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
static void routing_flow_edit(GtkMenuItem *item,gpointer unused) {
   (void)unused;
   const char *id=g_object_get_data(G_OBJECT(item),"flow-id");
   routing_flow_t *f=routing_flow_find(id);
   if(!f)return;
   GtkWidget *top=graph_canvas?gtk_widget_get_toplevel(graph_canvas):NULL;
   GtkWidget *dlg=gtk_dialog_new_with_buttons("Flow Properties",
      GTK_IS_WINDOW(top)?GTK_WINDOW(top):NULL,GTK_DIALOG_MODAL,
      "_Cancel",GTK_RESPONSE_CANCEL,"_Delete",GTK_RESPONSE_REJECT,
      "_Save",GTK_RESPONSE_ACCEPT,NULL);
   GtkWidget *box=gtk_dialog_get_content_area(GTK_DIALOG(dlg));
   GtkWidget *entry=gtk_entry_new();
   gtk_entry_set_text(GTK_ENTRY(entry),f->name);
   gtk_box_pack_start(GTK_BOX(box),gtk_label_new(
      "Flow label (select blocks and choose Label Flow for a new grouping)"),FALSE,FALSE,7);
   gtk_box_pack_start(GTK_BOX(box),entry,FALSE,FALSE,7);
   gtk_widget_show_all(dlg);
   gint response=gtk_dialog_run(GTK_DIALOG(dlg));
   if(response==GTK_RESPONSE_ACCEPT) {
      const char *name=gtk_entry_get_text(GTK_ENTRY(entry));
      if(*name && strlen(name)<96 && g_utf8_validate(name,-1,NULL)) {
         g_strlcpy(f->name,name,sizeof(f->name));
         routing_flows_save();
      }
   } else if(response==GTK_RESPONSE_REJECT) {
      for(guint i=0;i<routing_flows->len;i++)
         if(g_ptr_array_index(routing_flows,i)==f) {
            g_ptr_array_remove_index(routing_flows,i);
            routing_flows_save();break;
         }
   }
   gtk_widget_destroy(dlg);
   if(graph_canvas)gtk_widget_queue_draw(graph_canvas);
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
         g_object_set_data_full(G_OBJECT(it),"flow-id",g_strdup(f->id),g_free);
         g_signal_connect(it,"activate",G_CALLBACK(routing_flow_edit),NULL);
         gtk_menu_shell_append(GTK_MENU_SHELL(submenu),it);
      }
      gtk_menu_item_set_submenu(GTK_MENU_ITEM(parent),submenu);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu),parent);
   }
}
