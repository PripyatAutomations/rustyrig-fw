/* SPDX-License-Identifier: GPL-2.0-only
 * Server-owned GPIO device inventory/Properties editor.
 * No local libgpiod access: all operations use the selected profile. */
typedef struct {
   char path[256], label[128];
   unsigned lines;
} srvgpio_chip_t;
typedef struct {
   char chip[256], name[128], consumer[128];
   unsigned offset;
   gboolean used;
} srvgpio_line_t;
typedef struct {
   char id[72], chip[256], klass[24], source[24], owner[64];
   unsigned offset;
   double x,y;
   gboolean moved;
   gboolean output, active_low, safe, online, observed, fault;
   int value;
} srvgpio_block_t;
typedef struct {
   char source[72], target[72];
   unsigned pin;
} srvgpio_link_t;
static GPtrArray *srvgpio_chips, *srvgpio_lines, *srvgpio_blocks, *srvgpio_links;
static char srvgpio_profile[128];
static gboolean srvgpio_refreshing;
static gboolean srvgpio_send(const char *action,const char *text);
static guint srvgpio_status_timer;
static gboolean srvgpio_status_tick(gpointer unused) {
   (void)unused;
   if (audio_canvas && gtk_widget_get_mapped(audio_canvas) &&
       *audio_profile && !g_strcmp0(audio_profile,selected()) &&
       !srvgpio_refreshing && srvgpio_blocks && srvgpio_blocks->len)
      (void)srvgpio_send("gpio-status","");
   return G_SOURCE_CONTINUE;
}

static void srvgpio_ensure(void) {
   if (!srvgpio_chips) srvgpio_chips=g_ptr_array_new_with_free_func(g_free);
   if (!srvgpio_lines) srvgpio_lines=g_ptr_array_new_with_free_func(g_free);
   if (!srvgpio_blocks) srvgpio_blocks=g_ptr_array_new_with_free_func(g_free);
   if (!srvgpio_links) srvgpio_links=g_ptr_array_new_with_free_func(g_free);
}
static gboolean srvgpio_send(const char *action,const char *text) {
   if (!*audio_profile || g_strcmp0(audio_profile,selected())) return FALSE;
   return routing_admin_command_event(audio_status,audio_profile,action,text?text:"",NULL,NULL);
}
static void srvgpio_refresh(void) {
   if (srvgpio_send("gpio-list",""))
      srvgpio_refreshing=TRUE;
}
static gboolean srvgpio_result(const char *action,dict *row,const char *profile) {
   if (g_strcmp0(profile,audio_profile) || g_strcmp0(selected(),audio_profile)) return TRUE;
   srvgpio_ensure();
   if (!g_strcmp0(action,"begin")) {
      g_ptr_array_set_size(srvgpio_chips,0);
      g_ptr_array_set_size(srvgpio_lines,0);
      g_ptr_array_set_size(srvgpio_blocks,0);
      g_ptr_array_set_size(srvgpio_links,0);
      g_strlcpy(srvgpio_profile,profile,sizeof(srvgpio_profile));
   } else if (!g_strcmp0(action,"chip") && row) {
      srvgpio_chip_t *item=g_new0(srvgpio_chip_t,1);
      g_strlcpy(item->path,dict_get(row,"path",""),sizeof(item->path));
      g_strlcpy(item->label,dict_get(row,"label",""),sizeof(item->label));
      item->lines=(unsigned)g_ascii_strtoull(dict_get(row,"lines","0"),NULL,10);
      g_ptr_array_add(srvgpio_chips,item);
   } else if (!g_strcmp0(action,"line") && row) {
      srvgpio_line_t *item=g_new0(srvgpio_line_t,1);
      g_strlcpy(item->chip,dict_get(row,"chip",""),sizeof(item->chip));
      g_strlcpy(item->name,dict_get(row,"name",""),sizeof(item->name));
      g_strlcpy(item->consumer,dict_get(row,"consumer",""),sizeof(item->consumer));
      item->offset=(unsigned)g_ascii_strtoull(dict_get(row,"offset","0"),NULL,10);
      item->used=dict_get_bool(row,"used",FALSE);
      g_ptr_array_add(srvgpio_lines,item);
   } else if (!g_strcmp0(action,"block") && row) {
      srvgpio_block_t *item=g_new0(srvgpio_block_t,1);
      g_strlcpy(item->id,dict_get(row,"id",""),sizeof(item->id));
      g_strlcpy(item->chip,dict_get(row,"chip",""),sizeof(item->chip));
      g_strlcpy(item->klass,dict_get(row,"device_class","gpio"),sizeof(item->klass));
      g_strlcpy(item->source,dict_get(row,"source",""),sizeof(item->source));
      g_strlcpy(item->owner,dict_get(row,"owner",""),sizeof(item->owner));
      item->offset=(unsigned)g_ascii_strtoull(dict_get(row,"offset","0"),NULL,10);
      item->x=g_ascii_strtod(dict_get(row,"x","120"),NULL);
      item->y=g_ascii_strtod(dict_get(row,"y","200"),NULL);
      if (!isfinite(item->x) || !isfinite(item->y)) {item->x=120.;item->y=200.;}
      item->output=dict_get_bool(row,"output",FALSE);
      item->active_low=dict_get_bool(row,"active_low",FALSE);
      item->safe=dict_get_bool(row,"safe",FALSE);
      item->online=dict_get_bool(row,"online",FALSE);
      item->observed=dict_get_bool(row,"observed",FALSE);
      item->fault=dict_get_bool(row,"fault",FALSE);
      item->value=atoi(dict_get(row,"value","-1"));
      g_ptr_array_add(srvgpio_blocks,item);
   } else if (!g_strcmp0(action,"state") && row) {
      const char *id=dict_get(row,"id","");
      for (guint i=0; i<srvgpio_blocks->len; i++) {
         srvgpio_block_t *b=g_ptr_array_index(srvgpio_blocks,i);
         if (strcmp(id,b->id)) continue;
         b->online=dict_get_bool(row,"online",FALSE);
         b->observed=dict_get_bool(row,"observed",FALSE);
         b->fault=dict_get_bool(row,"fault",FALSE);
         b->value=atoi(dict_get(row,"value","-1"));
         break;
      }
   } else if (!g_strcmp0(action,"status-end")) {
      if (audio_canvas) gtk_widget_queue_draw(audio_canvas);
   } else if (!g_strcmp0(action,"link") && row) {
      srvgpio_link_t *l=g_new0(srvgpio_link_t,1);
      g_strlcpy(l->source,dict_get(row,"source",""),sizeof(l->source));
      g_strlcpy(l->target,dict_get(row,"target",""),sizeof(l->target));
      l->pin=(unsigned)g_ascii_strtoull(dict_get(row,"source_pin","1"),NULL,10);
      g_ptr_array_add(srvgpio_links,l);
   } else if (!g_strcmp0(action,"end")) {
      srvgpio_refreshing=FALSE;
      if (audio_status && !dict_get_bool(row,"available",FALSE))
         audio_status_set("Server GPIO provider not installed or unavailable");
      audio_size_canvas();
   } else if (!g_strcmp0(action,"changed") || !g_strcmp0(action,"queued")) {
      srvgpio_refresh();
   }
   return TRUE;
}
static void srvgpio_fill_lines(GtkComboBox *box,gpointer lines_combo) {
   GtkComboBoxText *lines=GTK_COMBO_BOX_TEXT(lines_combo);
   gtk_combo_box_text_remove_all(lines);
   const gchar *chip=gtk_combo_box_get_active_id(box);
   if (!chip) return;
   for (guint i=0;srvgpio_lines && i<srvgpio_lines->len;i++) {
      const srvgpio_line_t *item=g_ptr_array_index(srvgpio_lines,i);
      if (strcmp(chip,item->chip)) continue;
      gchar *id=g_strdup_printf("%u",item->offset);
      gchar *label=g_strdup_printf("%u  %s%s%s",item->offset,item->name,
                   item->used?"  BUSY ":"",item->used?item->consumer:"");
      if (!item->used) gtk_combo_box_text_append(lines,id,label);
      g_free(label);g_free(id);
   }
   gtk_combo_box_set_active(GTK_COMBO_BOX(lines),0);
}
static void srvgpio_dialog(const char *klass,const srvgpio_block_t *existing) {
   if (!*audio_profile || g_strcmp0(audio_profile,selected())) return;
   if (!srvgpio_chips || !srvgpio_chips->len) {
      srvgpio_refresh();
      audio_status_set("Requesting server GPIO inventory. Reopen Add > External when refreshed.");
      return;
   }
   GtkWidget *dialog=gtk_dialog_new_with_buttons(existing?"GPIO Properties":"Add External GPIO",
                   NULL,GTK_DIALOG_MODAL,"Cancel",GTK_RESPONSE_CANCEL,
                   existing?"Close":"Create",GTK_RESPONSE_OK,NULL);
   GtkWidget *grid=gtk_grid_new();
   gtk_grid_set_row_spacing(GTK_GRID(grid),6);
   gtk_grid_set_column_spacing(GTK_GRID(grid),9);
   gtk_container_set_border_width(GTK_CONTAINER(grid),12);
   gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))),grid,TRUE,TRUE,0);
   GtkWidget *name=gtk_entry_new(),*chip=gtk_combo_box_text_new(),*line=gtk_combo_box_text_new();
   GtkWidget *output=gtk_check_button_new_with_label("Output (otherwise input)");
   GtkWidget *invert=gtk_check_button_new_with_label("Active-low");
   GtkWidget *safe=gtk_check_button_new_with_label("Safe value = 1");
   const char *labels[]={"Block name","Server GPIO chip","GPIO line"};
   GtkWidget *fields[]={name,chip,line};
   for (int i=0;i<3;i++) {
      GtkWidget *label=gtk_label_new(labels[i]);
      gtk_widget_set_halign(label,GTK_ALIGN_START);
      gtk_grid_attach(GTK_GRID(grid),label,0,i,1,1);
      gtk_grid_attach(GTK_GRID(grid),fields[i],1,i,1,1);
   }
   for (guint i=0;i<srvgpio_chips->len;i++) {
      const srvgpio_chip_t *c=g_ptr_array_index(srvgpio_chips,i);
      gchar *label=g_strdup_printf("%s — %s (%u lines)",c->path,c->label,c->lines);
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(chip),c->path,label);
      g_free(label);
   }
   g_signal_connect(chip,"changed",G_CALLBACK(srvgpio_fill_lines),line);
   gtk_combo_box_set_active(GTK_COMBO_BOX(chip),0);
   if (existing) {
      gtk_combo_box_set_active_id(GTK_COMBO_BOX(chip),existing->chip);
      /* A claimed line is intentionally hidden from the add dialog. Show
       * it explicitly in read-only Properties instead of displaying line 0. */
      gchar *offset=g_strdup_printf("%u",existing->offset);
      if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(line),offset)) {
         gchar *claim=g_strdup_printf("%u — owned by %s",existing->offset,
                                     existing->owner[0]?existing->owner:"server");
         gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(line),offset,claim);
         gtk_combo_box_set_active_id(GTK_COMBO_BOX(line),offset);
         g_free(claim);
      }
      g_free(offset);
   }
   gtk_grid_attach(GTK_GRID(grid),output,1,3,1,1);
   gtk_grid_attach(GTK_GRID(grid),invert,1,4,1,1);
   gtk_grid_attach(GTK_GRID(grid),safe,1,5,1,1);
   GtkWidget *note=gtk_label_new(existing?
      "Existing mappings are protected from accidental reassignment. Remove and recreate to change a line.":
      "Outputs start at the safe value. No hardware pin is changed until the server accepts this request.");
   gtk_label_set_line_wrap(GTK_LABEL(note),TRUE);
   gtk_grid_attach(GTK_GRID(grid),note,0,6,2,1);
   if (existing) {
      gtk_entry_set_text(GTK_ENTRY(name),existing->id);
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(output),existing->output);
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(invert),existing->active_low);
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(safe),existing->safe);
      GtkWidget *state=gtk_label_new(existing->fault?"FAULT":!existing->online?"OFFLINE":
                             !existing->observed?"Value unknown":existing->value?"HIGH":"LOW");
      gtk_grid_attach(GTK_GRID(grid),state,1,7,1,1);
      gtk_widget_set_sensitive(name,FALSE);
      gtk_widget_set_sensitive(chip,FALSE);
      gtk_widget_set_sensitive(line,FALSE);
      gtk_widget_set_sensitive(output,FALSE);
      gtk_widget_set_sensitive(invert,FALSE);
      gtk_widget_set_sensitive(safe,FALSE);
   }
   gtk_widget_show_all(dialog);
   if (gtk_dialog_run(GTK_DIALOG(dialog))==GTK_RESPONSE_OK && !existing) {
      const char *id=gtk_entry_get_text(GTK_ENTRY(name));
      const char *path=gtk_combo_box_get_active_id(GTK_COMBO_BOX(chip));
      const char *offset=gtk_combo_box_get_active_id(GTK_COMBO_BOX(line));
      if (id && *id && path && offset) {
         dict *arg=dict_new();
         dict_add(arg,"name",id);
         dict_add(arg,"chip",path);
         dict_add(arg,"offset",offset);
         dict_add(arg,"device_class",klass?klass:"gpio");
         dict_add_bool(arg,"output",gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(output)));
         dict_add_bool(arg,"active_low",gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(invert)));
         dict_add_bool(arg,"safe",gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(safe)));
         char *json=dict2json(arg);
         if (!srvgpio_send("gpio-configure",json))
            audio_status_set("Unable to send server GPIO configuration");
         free(json);
         dict_free(arg);
      }
   }
   gtk_widget_destroy(dialog);
}
static void srvgpio_add_menu(GtkMenuItem *item,gpointer kind) {
   (void)item;
   srvgpio_dialog((const char *)kind,NULL);
}
static void srvgpio_properties_menu(GtkMenuItem *item,gpointer data) {
   (void)item;
   srvgpio_dialog(NULL,(const srvgpio_block_t *)data);
}
static void srvgpio_remove_menu(GtkMenuItem *item,gpointer data) {
   (void)item;
   const srvgpio_block_t *b=data;
   if (b && !strcmp(b->source,"routing"))
      (void)srvgpio_send("gpio-remove",b->id);
}
static void srvgpio_toggle_menu(GtkMenuItem *item,gpointer data) {
   (void)item;
   const srvgpio_block_t *b=data;
   if (!b || !b->output || !b->online || strcmp(b->source,"routing")) return;
   dict *arg=dict_new();
   dict_add(arg,"name",b->id);
   dict_add_bool(arg,"value",b->value<=0);
   char *json=dict2json(arg);
   (void)srvgpio_send("gpio-set",json);
   free(json);dict_free(arg);
}
static void srvgpio_flush_positions(void) {
   for (guint i=0;srvgpio_blocks && i<srvgpio_blocks->len;i++) {
      srvgpio_block_t *b=g_ptr_array_index(srvgpio_blocks,i);
      if (!b->moved || strcmp(b->source,"routing")) continue;
      dict *data=dict_new();
      dict_add(data,"name",b->id);
      dict_add_double(data,"x",b->x);
      dict_add_double(data,"y",b->y);
      char *json=dict2json(data);
      if (srvgpio_send("gpio-move",json)) b->moved=FALSE;
      else audio_status_set("Unable to save GPIO graph position on server");
      free(json);dict_free(data);
   }
}
static gboolean srvgpio_link_edit(guint from,unsigned from_pin,guint to,unsigned to_pin,
                                    gboolean enable) {
   const guint base=audio_trunk_base()+
         (audio_document ? audio_document->trunk_count*2u : 0u);
   if (!srvgpio_blocks || from<base || to<base ||
       from>=base+srvgpio_blocks->len || to>=base+srvgpio_blocks->len ||
       to_pin!=0 || (from_pin!=1 && from_pin!=3 && from_pin!=4))
      return FALSE;
   const srvgpio_block_t *a=g_ptr_array_index(srvgpio_blocks,from-base);
   const srvgpio_block_t *b=g_ptr_array_index(srvgpio_blocks,to-base);
   if (!b->output || !strcmp(a->id,b->id) ||
       (from_pin>=3 && strcmp(a->klass,"relay"))) return FALSE;
   dict *data=dict_new();
   dict_add(data,"source",a->id);
   dict_add(data,"target",b->id);
   dict_add_int(data,"source_pin",from_pin);
   char *json=dict2json(data);
   gboolean queued=srvgpio_send(enable?"gpio-connect":"gpio-disconnect",json);
   free(json);dict_free(data);
   if (queued) audio_status_set("GPIO control connection requested; server confirmation pending.");
   return queued;
}
static void srvgpio_block_menu(GdkEventButton *event,guint index) {
   if (!srvgpio_blocks || index>=srvgpio_blocks->len) return;
   srvgpio_block_t *b=g_ptr_array_index(srvgpio_blocks,index);
   GtkWidget *menu=gtk_menu_new();
   GtkWidget *properties=gtk_menu_item_new_with_label("Properties…");
   g_signal_connect(properties,"activate",G_CALLBACK(srvgpio_properties_menu),b);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu),properties);
   if (!strcmp(b->source,"routing")) {
      if (b->output) {
         GtkWidget *toggle=gtk_menu_item_new_with_label("Toggle output");
         gtk_widget_set_sensitive(toggle,b->online && b->observed);
         g_signal_connect(toggle,"activate",G_CALLBACK(srvgpio_toggle_menu),b);
         gtk_menu_shell_append(GTK_MENU_SHELL(menu),toggle);
      }
      GtkWidget *remove=gtk_menu_item_new_with_label("Remove GPIO Block");
      g_signal_connect(remove,"activate",G_CALLBACK(srvgpio_remove_menu),b);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu),remove);
   }
   g_signal_connect_swapped(menu,"selection-done",G_CALLBACK(gtk_widget_destroy),menu);
   gtk_widget_show_all(menu);
   gtk_menu_popup_at_pointer(GTK_MENU(menu),(GdkEvent *)event);
}


/* External device front-panel symbols are presentation only. LED readings
 * indicate logical commanded/observed state, never guaranteed contact
 * continuity without a separate physical feedback input. */
static void srvgpio_led(cairo_t *cr,double x,double y,gboolean active,gboolean known,gboolean fault) {
   cairo_save(cr);
   if (fault) cairo_set_source_rgb(cr,.91,.22,.18);
   else if (!known) cairo_set_source_rgb(cr,.83,.68,.2);
   else if (active) cairo_set_source_rgb(cr,.20,.90,.35);
   else cairo_set_source_rgb(cr,.17,.22,.19);
   cairo_arc(cr,x,y,5.,0.,2.*G_PI);
   cairo_fill_preserve(cr);
   cairo_set_source_rgba(cr,1.,1.,1.,.55);
   cairo_set_line_width(cr,1.);
   cairo_stroke(cr);
   cairo_restore(cr);
}
static void srvgpio_symbols_draw(cairo_t *cr,const server_audio_view_t *graph) {
   guint count=srvgpio_blocks?srvgpio_blocks->len:0;
   if (!graph || !count) return;
   guint base=audio_trunk_base()+(audio_document?audio_document->trunk_count*2u:0);
   for (guint i=0;i<count && base+i<graph->count;i++) {
      const srvgpio_block_t *b=g_ptr_array_index(srvgpio_blocks,i);
      const rr_gtk_graph_node_t *node=&graph->nodes[base+i];
      if (node->hidden) continue;
      const double x=node->x+100.,y=node->y+110.;
      const gboolean known=b->online && b->observed && !b->fault;
      const gboolean high=known && b->value>0;
      cairo_save(cr);
      cairo_set_source_rgba(cr,.75,.85,.91,.9);
      cairo_set_line_width(cr,2.);
      cairo_set_line_cap(cr,CAIRO_LINE_CAP_ROUND);
      if (!strcmp(b->klass,"relay")) {
         /* Coil and changeover contact, commanded position not feedback. */
         cairo_arc(cr,x-18.,y,12.,0.,2.*G_PI);
         cairo_move_to(cr,x-6.,y);cairo_line_to(cr,x+8.,y);
         cairo_move_to(cr,x+8.,y);cairo_line_to(cr,x+32.,y+(high?-10.:10.));
         cairo_move_to(cr,x+36.,y-10.);cairo_line_to(cr,x+46.,y-10.);
         cairo_move_to(cr,x+36.,y+10.);cairo_line_to(cr,x+46.,y+10.);
      } else if (!strcmp(b->klass,"led")) {
         cairo_move_to(cr,x-18.,y-13.);cairo_line_to(cr,x+9.,y);
         cairo_line_to(cr,x-18.,y+13.);cairo_close_path(cr);
         cairo_move_to(cr,x+9.,y-15.);cairo_line_to(cr,x+9.,y+15.);
         for (int j=0;j<2;j++) {
            double shift=j*13.;
            cairo_move_to(cr,x+13.+shift,y-9.);
            cairo_line_to(cr,x+24.+shift,y-21.);
         }
      } else if (!strcmp(b->klass,"transistor") || !strcmp(b->klass,"mosfet")) {
         cairo_move_to(cr,x-18.,y);cairo_line_to(cr,x-4.,y);
         cairo_move_to(cr,x+1.,y-20.);cairo_line_to(cr,x+1.,y+20.);
         cairo_move_to(cr,x+1.,y-12.);cairo_line_to(cr,x+19.,y-24.);
         cairo_move_to(cr,x+1.,y+12.);cairo_line_to(cr,x+19.,y+24.);
         if (!strcmp(b->klass,"mosfet")) {
            cairo_move_to(cr,x-6.,y-18.);cairo_line_to(cr,x-6.,y+18.);
         } else {
            cairo_move_to(cr,x+12.,y+21.);cairo_line_to(cr,x+7.,y+13.);
            cairo_line_to(cr,x+17.,y+14.);
         }
      } else if (!strcmp(b->klass,"buzzer")) {
         cairo_rectangle(cr,x-21.,y-13.,23.,26.);
         cairo_arc(cr,x+2.,y,17.,-G_PI/3.,G_PI/3.);
         cairo_new_sub_path(cr);
         cairo_arc(cr,x+2.,y,26.,-G_PI/3.,G_PI/3.);
      } else {
         cairo_rectangle(cr,x-17.,y-15.,34.,30.);
      }
      cairo_stroke(cr);
      /* Small status LEDs near the output sockets, not large color blocks. */
      for (guint j=1;j<node->port_count;j++) {
         const rr_gtk_graph_port_t *pin=&node->ports[j];
         gboolean active=j==2?b->fault:j==4?!high:high;
         srvgpio_led(cr,node->x+RR_GTK_GRAPH_NODE_W-18.,node->y+pin->y,
                     active,j==2?TRUE:known,b->fault && j!=2);
      }
      cairo_restore(cr);
   }
}
