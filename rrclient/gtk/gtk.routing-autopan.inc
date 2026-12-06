/* Smooth patchbay edge navigation. One GTK main-loop timer owns all
 * movement; never spin on raw motion events or move an audio graph worker.
 * Values are local UI preferences and can be changed without reconnecting. */
#define RR_PAN_PREFIX "ui.patchbay.panning."
typedef struct {
   gboolean enabled,hover,marquee;
   guint edge_px,hover_delay_ms;
   double speed_px_s,resistance;
   double pointer_x,pointer_y,velocity_x,velocity_y;
   guint modifiers;
   gint64 entered_us,last_frame_us;
   guint source;
   gboolean inside;
} routing_autopan_t;
static routing_autopan_t routing_autopan={
   .enabled=TRUE,.hover=FALSE,.marquee=TRUE,
   .edge_px=64,.hover_delay_ms=500,
   .speed_px_s=480.,.resistance=2.2
};
static void routing_autopan_save(const char *name,double value) {
   char key[96],text[40];
   g_snprintf(key,sizeof(key),RR_PAN_PREFIX "%s",name);
   g_ascii_dtostr(text,sizeof(text),value);
   rrclient_database_setting_set(key,text);
}
static void routing_autopan_load(void) {
   const struct {const char *key;double *unused;} keys[]={
      {"enabled",NULL},{"hover",NULL},{"marquee",NULL},
      {"edge",NULL},{"speed",NULL},{"resistance",NULL},{"hover-delay",NULL}
   };
   double vals[]={1.,0.,1.,64.,480.,2.2,500.};
   for(guint i=0;i<G_N_ELEMENTS(keys);i++) {
      char key[96];g_snprintf(key,sizeof(key),RR_PAN_PREFIX "%s",keys[i].key);
      gchar *stored=rrclient_database_setting_get(key);
      if(stored) {
         char *end=NULL;
         double v=g_ascii_strtod(stored,&end);
         if(end!=stored && !*end && isfinite(v))vals[i]=v;
      }
      g_free(stored);
   }
   routing_autopan.enabled=vals[0]!=0.;
   routing_autopan.hover=vals[1]!=0.;
   routing_autopan.marquee=vals[2]!=0.;
   routing_autopan.edge_px=(guint)CLAMP(vals[3],24.,180.);
   routing_autopan.speed_px_s=CLAMP(vals[4],80.,1200.);
   routing_autopan.resistance=CLAMP(vals[5],1.,5.);
   routing_autopan.hover_delay_ms=(guint)CLAMP(vals[6],0.,2000.);
   gchar *obstacle=rrclient_database_setting_get("ui.patchbay.panning.obstacle-mode");
   group_obstacle_mode=!obstacle || !strcmp(obstacle,"hybrid")?2:
      !strcmp(obstacle,"glide")?0:1;
   g_free(obstacle);
   char *pressure=rrclient_database_setting_get(
      "ui.patchbay.panning.push-threshold");
   if(pressure) {
      char *end=NULL;
      double amount=g_ascii_strtod(pressure,&end);
      if(end!=pressure && !*end && isfinite(amount))
         group_push_threshold=CLAMP(amount,8.,96.);
   }
   g_free(pressure);
}
static gboolean routing_autopan_dragging(void) {
   return group_dragging || graph_node_drag>=0 ||
      (graph_marquee_active && routing_autopan.marquee);
}
static double routing_autopan_axis(double pos,double size,double zone) {
   /* Nothing happens over the central area. Quadratic/cubic easing slows
    * deliberate movement inside the edge band before accelerating outside. */
   if(size<2.*zone+32.)return 0.;
   if(pos<zone)return -CLAMP((zone-pos)/zone,0.,1.);
   if(pos>size-zone)return CLAMP((pos-(size-zone))/zone,0.,1.);
   return 0.;
}
static gboolean routing_autopan_tick(gpointer unused) {
   (void)unused;
   if(!graph_canvas || !gtk_widget_get_mapped(graph_canvas) ||
      !routing_autopan.enabled || !routing_autopan.inside ||
      routing_flow_edit_id[0])goto stop;
   gboolean dragging=routing_autopan_dragging();
   if(graph_pan_dragging || (!dragging && !routing_autopan.hover))goto stop;
   gint64 now=g_get_monotonic_time();
   if(!dragging &&
      now-routing_autopan.entered_us<(gint64)routing_autopan.hover_delay_ms*1000)
      return G_SOURCE_CONTINUE;
   double vw=gtk_widget_get_allocated_width(graph_canvas);
   double vh=gtk_widget_get_allocated_height(graph_canvas);
   double zone=routing_autopan.edge_px;
   double ax=routing_autopan_axis(routing_autopan.pointer_x,vw,zone);
   double ay=routing_autopan_axis(routing_autopan.pointer_y,vh,zone);
   double dt=routing_autopan.last_frame_us?
      CLAMP((now-routing_autopan.last_frame_us)/1000000.,.001,.05):.016;
   routing_autopan.last_frame_us=now;
   double power=routing_autopan.resistance;
   double target_x=copysign(pow(fabs(ax),power),ax)*
      routing_autopan.speed_px_s;
   double target_y=copysign(pow(fabs(ay),power),ay)*
      routing_autopan.speed_px_s;
   /* Diagonal travel respects the same configured overall speed limit. */
   double magnitude=hypot(target_x,target_y);
   if(magnitude>routing_autopan.speed_px_s) {
      target_x*=routing_autopan.speed_px_s/magnitude;
      target_y*=routing_autopan.speed_px_s/magnitude;
   }
   /* Ease both entering and leaving the edge. No frame-to-frame jumps. */
   double alpha=1.-exp(-dt*10.);
   routing_autopan.velocity_x+=(target_x-routing_autopan.velocity_x)*alpha;
   routing_autopan.velocity_y+=(target_y-routing_autopan.velocity_y)*alpha;
   if(fabs(routing_autopan.velocity_x)<.25)routing_autopan.velocity_x=0.;
   if(fabs(routing_autopan.velocity_y)<.25)routing_autopan.velocity_y=0.;
   if(!ax && !ay && !routing_autopan.velocity_x && !routing_autopan.velocity_y)
      goto stop;
   double width=0.,height=0.;
   routing_graph_bounds(&width,&height);
   /* Bound navigation by occupied nodes, with a small workspace margin.
    * The drag limit is only meaningful during group movement; its initial
    * 100000 sentinel must never permit endless empty-canvas scrolling. */
   double limit_x=width+220.,limit_y=height+220.;
   if(group_dragging) {
      limit_x=MAX(limit_x,graph_drag_limit_x+RR_GTK_GRAPH_NODE_W);
      limit_y=MAX(limit_y,graph_drag_limit_y+RR_GTK_GRAPH_NODE_H);
   }
   double max_x=MAX(0.,limit_x*graph_scale-vw);
   double max_y=MAX(0.,limit_y*graph_scale-vh);
   /* Pointer on right => canvas slides left to reveal rightward nodes. */
   double next_x=CLAMP(graph_pan_x-routing_autopan.velocity_x*dt,-max_x,0.);
   double next_y=CLAMP(graph_pan_y-routing_autopan.velocity_y*dt,-max_y,0.);
   if(next_x!=graph_pan_x || next_y!=graph_pan_y) {
      graph_pan_x=graph_offset_x=next_x;
      graph_pan_y=graph_offset_y=next_y;
      if(group_dragging) {
         double x,y;
         if(graph_pointer(routing_autopan.pointer_x,routing_autopan.pointer_y,&x,&y))
            group_motion(x,y,routing_autopan.modifiers);
      } else if(graph_marquee_active) {
         graph_marquee_x1=(routing_autopan.pointer_x-graph_offset_x)/
            MAX(.01,graph_scale);
         graph_marquee_y1=(routing_autopan.pointer_y-graph_offset_y)/
            MAX(.01,graph_scale);
         routing_marquee_update();
      } else if(graph_node_drag>=0) {
         /* Existing single-node motion math keeps the block directly under
          * the stationary pointer while the canvas itself advances. */
         GdkEventMotion synthetic={0};
         synthetic.type=GDK_MOTION_NOTIFY;
         synthetic.x=routing_autopan.pointer_x;
         synthetic.y=routing_autopan.pointer_y;
         synthetic.state=routing_autopan.modifiers;
         routing_graph_motion(graph_canvas,&synthetic,NULL);
      }
      graph_canvas_update_size();
   }
   return G_SOURCE_CONTINUE;
stop:
   routing_autopan.source=0;
   routing_autopan.last_frame_us=0;
   routing_autopan.velocity_x=routing_autopan.velocity_y=0.;
   return G_SOURCE_REMOVE;
}
static void routing_autopan_pointer(double x,double y,guint modifiers) {
   if(!graph_canvas)return;
   routing_autopan.pointer_x=x;
   routing_autopan.pointer_y=y;
   routing_autopan.modifiers=modifiers;
   double vw=gtk_widget_get_allocated_width(graph_canvas);
   double vh=gtk_widget_get_allocated_height(graph_canvas);
   gboolean inside=x>=0. && y>=0. && x<=vw && y<=vh;
   gboolean near=inside &&
      (routing_autopan_axis(x,vw,routing_autopan.edge_px)!=0. ||
       routing_autopan_axis(y,vh,routing_autopan.edge_px)!=0.);
   gint64 now=g_get_monotonic_time();
   if(!near || !routing_autopan.inside)
      routing_autopan.entered_us=now;
   routing_autopan.inside=inside;
   if(near && routing_autopan.enabled &&
      (routing_autopan_dragging() || routing_autopan.hover) &&
      !graph_pan_dragging && !routing_autopan.source &&
      !routing_flow_edit_id[0]) {
      routing_autopan.last_frame_us=0;
      routing_autopan.source=g_timeout_add(16,routing_autopan_tick,NULL);
   }
}
static void routing_autopan_canvas_destroy(GtkWidget *widget,gpointer unused) {
   (void)widget;(void)unused;
   routing_autopan.inside=FALSE;
   if(routing_autopan.source) {
      g_source_remove(routing_autopan.source);
      routing_autopan.source=0;
   }
   routing_autopan.velocity_x=routing_autopan.velocity_y=0.;
}
static gboolean routing_autopan_leave(GtkWidget *widget,
    GdkEventCrossing *event,gpointer unused) {
   (void)widget;(void)event;(void)unused;
   routing_autopan.inside=FALSE;
   routing_autopan.velocity_x=routing_autopan.velocity_y=0.;
   return FALSE;
}
static void routing_autopan_toggle(GtkToggleButton *widget,gpointer key) {
   const char *name=key;
   gboolean enabled=gtk_toggle_button_get_active(widget);
   if(!strcmp(name,"enabled"))routing_autopan.enabled=enabled;
   else if(!strcmp(name,"hover"))routing_autopan.hover=enabled;
   else if(!strcmp(name,"marquee"))routing_autopan.marquee=enabled;
   routing_autopan_save(name,enabled?1.:0.);
}
static void routing_autopan_number(GtkSpinButton *widget,gpointer key) {
   const char *name=key;
   double value=gtk_spin_button_get_value(widget);
   if(!strcmp(name,"edge"))routing_autopan.edge_px=(guint)value;
   else if(!strcmp(name,"speed"))routing_autopan.speed_px_s=value;
   else if(!strcmp(name,"resistance"))routing_autopan.resistance=value;
   else if(!strcmp(name,"hover-delay"))routing_autopan.hover_delay_ms=(guint)value;
   routing_autopan_save(name,value);
}
static void routing_obstacle_changed(GtkComboBox *widget,gpointer unused) {
   (void)unused;
   const gchar *mode=gtk_combo_box_get_active_id(widget);
   group_obstacle_mode=mode && !strcmp(mode,"glide")?0:
      mode && !strcmp(mode,"shove")?1:2;
   rrclient_database_setting_set("ui.patchbay.panning.obstacle-mode",
      group_obstacle_mode==0?"glide":
      group_obstacle_mode==1?"shove":"hybrid");
}
static void routing_push_threshold_changed(GtkSpinButton *widget,
                                              gpointer unused) {
   (void)unused;
   group_push_threshold=gtk_spin_button_get_value(widget);
   char value[24];
   g_snprintf(value,sizeof(value),"%.0f",group_push_threshold);
   rrclient_database_setting_set("ui.patchbay.panning.push-threshold",value);
}
static void routing_autopan_center(GtkButton *button,gpointer unused) {
   (void)button;(void)unused;
   graph_pan_x=graph_pan_y=0.;
   graph_offset_x=graph_offset_y=0.;
   routing_autopan.velocity_x=routing_autopan.velocity_y=0.;
   graph_canvas_update_size();
}
static void routing_view_navigation_settings_ui(GtkWidget *parent) {
   routing_autopan_load();
   GtkWidget *button=gtk_menu_button_new();
   gtk_button_set_label(GTK_BUTTON(button),"View Navigation ▸");
   gtk_widget_set_tooltip_text(button,
      "Viewport panning, edge scrolling and navigation settings");
   GtkWidget *popover=gtk_popover_new(button);
   GtkWidget *box=gtk_box_new(GTK_ORIENTATION_VERTICAL,5);
   gtk_container_set_border_width(GTK_CONTAINER(box),8);
   const struct {const char *name,*label;gboolean value;} toggles[]={
      {"enabled","Auto-pan at canvas edges",routing_autopan.enabled},
      {"marquee","Auto-pan during area selection",routing_autopan.marquee},
      {"hover","Pan when hovering at edges (no drag)",routing_autopan.hover}
   };
   for(guint i=0;i<G_N_ELEMENTS(toggles);i++) {
      GtkWidget *cb=gtk_check_button_new_with_label(toggles[i].label);
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(cb),toggles[i].value);
      g_signal_connect(cb,"toggled",G_CALLBACK(routing_autopan_toggle),
         (gpointer)toggles[i].name);
      gtk_box_pack_start(GTK_BOX(box),cb,FALSE,FALSE,0);
   }
   GtkWidget *grid=gtk_grid_new();
   gtk_grid_set_row_spacing(GTK_GRID(grid),5);
   gtk_grid_set_column_spacing(GTK_GRID(grid),8);
   const struct {const char *key,*label;double min,max,step,value;} knobs[]={
      {"edge","Edge zone (px)",24.,180.,8.,routing_autopan.edge_px},
      {"speed","Maximum speed (px/s)",80.,1200.,40.,routing_autopan.speed_px_s},
      {"resistance","Edge resistance",1.,5.,.2,routing_autopan.resistance},
      {"hover-delay","Hover delay (ms)",0.,2000.,100.,routing_autopan.hover_delay_ms}
   };
   for(guint i=0;i<G_N_ELEMENTS(knobs);i++) {
      GtkWidget *label=gtk_label_new(knobs[i].label);
      gtk_widget_set_halign(label,GTK_ALIGN_START);
      GtkWidget *spin=gtk_spin_button_new_with_range(knobs[i].min,
         knobs[i].max,knobs[i].step);
      gtk_spin_button_set_digits(GTK_SPIN_BUTTON(spin),
         !strcmp(knobs[i].key,"resistance")?1:0);
      gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin),knobs[i].value);
      g_signal_connect(spin,"value-changed",G_CALLBACK(routing_autopan_number),
         (gpointer)knobs[i].key);
      gtk_grid_attach(GTK_GRID(grid),label,0,i,1,1);
      gtk_grid_attach(GTK_GRID(grid),spin,1,i,1,1);
   }
   gtk_box_pack_start(GTK_BOX(box),grid,FALSE,FALSE,3);
   GtkWidget *reset=gtk_button_new_with_label("Reset pan to origin");
   g_signal_connect(reset,"clicked",G_CALLBACK(routing_autopan_center),NULL);
   gtk_box_pack_start(GTK_BOX(box),reset,FALSE,FALSE,0);
   GtkWidget *help=gtk_label_new(
      "Default: smooth drag-only navigation. A wider edge zone\n"
      "starts earlier; higher resistance makes movement gentler.\n"
      "Reset viewport returns to the canvas origin.");
   gtk_label_set_xalign(GTK_LABEL(help),0.);
   gtk_box_pack_start(GTK_BOX(box),help,FALSE,FALSE,3);
   gtk_container_add(GTK_CONTAINER(popover),box);
   gtk_widget_show_all(box); /* Nested popovers are separate GTK toplevels. */
   gtk_menu_button_set_popover(GTK_MENU_BUTTON(button),popover);
   gtk_box_pack_start(GTK_BOX(parent),button,FALSE,FALSE,0);
}
static void routing_block_movement_settings_ui(GtkWidget *parent) {
   GtkWidget *button=gtk_menu_button_new();
   gtk_button_set_label(GTK_BUTTON(button),"Block Movement ▸");
   gtk_widget_set_tooltip_text(button,
      "Snap to grid, obstacle avoidance, shove mode and push resistance");
   GtkWidget *popover=gtk_popover_new(button);
   GtkWidget *box=gtk_box_new(GTK_ORIENTATION_VERTICAL,5);
   gtk_container_set_border_width(GTK_CONTAINER(box),8);
   GtkWidget *snap=gtk_check_button_new_with_label("Snap to grid");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(snap),
      graph_snap_enabled);
   gtk_widget_set_tooltip_text(snap,
      "20px grid; hold Shift while dragging for precise placement");
   g_signal_connect(snap,"toggled",
      G_CALLBACK(routing_snap_checkbox_toggled),NULL);
   gtk_box_pack_start(GTK_BOX(box),snap,FALSE,FALSE,0);
   GtkWidget *obstacle_row=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
   GtkWidget *obstacle_label=gtk_label_new("Block obstacles");
   GtkWidget *obstacle_mode=gtk_combo_box_text_new();
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(obstacle_mode),
      "glide","Glide past (gravity)");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(obstacle_mode),
      "shove","Shove neighbors");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(obstacle_mode),
      "hybrid","Avoid, then shove (default)");
   gtk_combo_box_set_active_id(GTK_COMBO_BOX(obstacle_mode),
      group_obstacle_mode==0?"glide":
      group_obstacle_mode==1?"shove":"hybrid");
   g_signal_connect(obstacle_mode,"changed",
      G_CALLBACK(routing_obstacle_changed),NULL);
   gtk_box_pack_start(GTK_BOX(obstacle_row),obstacle_label,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(obstacle_row),obstacle_mode,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(box),obstacle_row,FALSE,FALSE,3);
   GtkWidget *pressure_row=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
   GtkWidget *pressure_label=gtk_label_new("Push resistance (px)");
   GtkWidget *pressure=gtk_spin_button_new_with_range(8.,96.,4.);
   gtk_spin_button_set_value(GTK_SPIN_BUTTON(pressure),
      group_push_threshold);
   g_signal_connect(pressure,"value-changed",
      G_CALLBACK(routing_push_threshold_changed),NULL);
   gtk_box_pack_start(GTK_BOX(pressure_row),pressure_label,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(pressure_row),pressure,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(box),pressure_row,FALSE,FALSE,3);
   GtkWidget *help=gtk_label_new(
      "Hybrid glides around obstacles before shoving under pressure.\n"
      "Avoid never moves neighbors; Shove pushes after brief resistance.\n"
      "Edge scrolling is controlled in View Navigation.");
   gtk_label_set_xalign(GTK_LABEL(help),0.);
   gtk_box_pack_start(GTK_BOX(box),help,FALSE,FALSE,3);
   gtk_container_add(GTK_CONTAINER(popover),box);
   gtk_widget_show_all(box); /* Nested popovers are separate GTK toplevels. */
   gtk_menu_button_set_popover(GTK_MENU_BUTTON(button),popover);
   gtk_box_pack_start(GTK_BOX(parent),button,FALSE,FALSE,0);
}
static void routing_autopan_settings_ui(GtkWidget *parent) {
   routing_autopan_load();
   routing_view_navigation_settings_ui(parent);
   routing_block_movement_settings_ui(parent);
}
