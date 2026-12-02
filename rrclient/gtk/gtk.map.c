// SPDX-License-Identifier: GPL-2.0-only
/* Offline plate-carree world map. Geometry comes from optional Natural Earth
 * SpatiaLite packages; the geographic graticule works without map data. */
#include "gtk.map.h"
#include "gtk.floating-panel.h"
#include <rrclient/map.store.h>
#include <rrclient/local.modem.h>
#include <librustyaxe/event-bus.h>
#include <cairo.h>
#include <glib.h>
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

typedef struct {
   GtkWidget *page,*canvas;
   RRFloatPanel *panel;
   gboolean initialized;
   rr_map_store_t store;
   sqlite3 *data[2];
   gboolean enabled[2],grid,cq_only;
   guint aging_tick;
   gdouble zoom,pan_x,pan_y;
   gboolean dragging;
   gdouble drag_x,drag_y;
   rr_event_token_t token;
} MapView;
static MapView map_view;

typedef struct {const uint8_t *p;size_t len,pos;} Reader;
static gboolean read_u32(Reader *r,gboolean little,uint32_t *out) {
   if(r->len-r->pos<4)return FALSE;
   const uint8_t *p=r->p+r->pos;r->pos+=4;
   *out=little?((uint32_t)p[0]|(uint32_t)p[1]<<8|
       (uint32_t)p[2]<<16|(uint32_t)p[3]<<24):
       ((uint32_t)p[3]|(uint32_t)p[2]<<8|
       (uint32_t)p[1]<<16|(uint32_t)p[0]<<24);
   return TRUE;
}
static gboolean read_double(Reader *r,gboolean little,double *out) {
   if(r->len-r->pos<8)return FALSE;
   uint64_t v=0;
   for(unsigned i=0;i<8;i++) {
      unsigned j=little?7-i:i;
      v=(v<<8)|r->p[r->pos+j];
   }
   r->pos+=8;memcpy(out,&v,sizeof(v));return isfinite(*out);
}
static void project(MapView *v,double lon,double lat,int w,int h,
                    double *x,double *y) {
   *x=((lon+180.)/360.-.5)*w*v->zoom+w/2.+v->pan_x;
   *y=(.5-(lat+90.)/180.)*h*v->zoom+h/2.+v->pan_y;
}
static gboolean geometry(Reader *r,cairo_t *cr,MapView *v,int w,int h,
                         unsigned depth) {
   if(depth>8 || r->pos>=r->len)return FALSE;
   unsigned endian=r->p[r->pos++];if(endian>1)return FALSE;
   uint32_t type=0,count=0;
   if(!read_u32(r,endian==1,&type))return FALSE;
   /* Imported Natural Earth geometries are two-dimensional WKB. */
   if(type==1) {
      double lon,lat,x,y;
      if(!read_double(r,endian==1,&lon)||!read_double(r,endian==1,&lat))return FALSE;
      project(v,lon,lat,w,h,&x,&y);cairo_move_to(cr,x,y);cairo_arc(cr,x,y,1.5,0,2*M_PI);
      return TRUE;
   }
   if(type==2 || type==3) {
      uint32_t rings=1;
      if(type==3 && !read_u32(r,endian==1,&rings))return FALSE;
      if(rings>200000)return FALSE;
      for(uint32_t j=0;j<rings;j++) {
         if(!read_u32(r,endian==1,&count) || count>1000000)return FALSE;
         for(uint32_t i=0;i<count;i++) {
            double lon,lat,x,y;
            if(!read_double(r,endian==1,&lon)||!read_double(r,endian==1,&lat))return FALSE;
            project(v,lon,lat,w,h,&x,&y);
            if(!i)cairo_move_to(cr,x,y);else cairo_line_to(cr,x,y);
         }
         if(type==3)cairo_close_path(cr);
      }
      return TRUE;
   }
   if(type==4 || type==5 || type==6 || type==7) {
      if(!read_u32(r,endian==1,&count)||count>200000)return FALSE;
      for(uint32_t i=0;i<count;i++)
         if(!geometry(r,cr,v,w,h,depth+1))return FALSE;
      return TRUE;
   }
   return FALSE;
}
static void draw_layer(MapView *v,cairo_t *cr,int w,int h,
                       int index,const char *kind) {
   if(!v->enabled[index] || !v->data[index])return;
   char sql[150];
   g_snprintf(sql,sizeof(sql),"SELECT AsBinary(geometry) FROM ne%d_%s",
              index?50:110,kind);
   sqlite3_stmt *q=NULL;
   if(sqlite3_prepare_v2(v->data[index],sql,-1,&q,NULL)!=SQLITE_OK)return;
   while(sqlite3_step(q)==SQLITE_ROW) {
      const void *blob=sqlite3_column_blob(q,0);
      int n=sqlite3_column_bytes(q,0);
      if(!blob || n<=0)continue;
      Reader reader={(const uint8_t *)blob,(size_t)n,0};
      cairo_new_path(cr);
      if(!geometry(&reader,cr,v,w,h,0))continue;
      if(!strcmp(kind,"land")) {
         cairo_set_source_rgb(cr,.78,.80,.76);cairo_fill(cr);
      } else {
         cairo_set_source_rgba(cr,.24,.30,.29,index?.70:.35);
         cairo_set_line_width(cr,index?.6:.45);
         cairo_stroke(cr);
      }
   }
   sqlite3_finalize(q);
}
static void draw_places(MapView *v,cairo_t *cr,int w,int h,int index) {
   if(!v->enabled[index] || !v->data[index])return;
   char sql[180];
   g_snprintf(sql,sizeof(sql),
      "SELECT name,AsBinary(geometry) FROM ne%d_places "
      "ORDER BY scalerank LIMIT 1500",index?50:110);
   sqlite3_stmt *q=NULL;
   if(sqlite3_prepare_v2(v->data[index],sql,-1,&q,NULL)!=SQLITE_OK)return;
   cairo_set_source_rgba(cr,.16,.20,.19,.83);
   cairo_set_font_size(cr,10);
   unsigned count=0;
   while(sqlite3_step(q)==SQLITE_ROW && count<75) {
      const char *name=(const char *)sqlite3_column_text(q,0);
      const uint8_t *p=sqlite3_column_blob(q,1);
      int n=sqlite3_column_bytes(q,1);
      if(!name || !p || n<21 || p[0]>1)continue;
      Reader r={p,(size_t)n,1};uint32_t type;
      if(!read_u32(&r,p[0]==1,&type)||type!=1)continue;
      double lon,lat,x,y;
      if(!read_double(&r,p[0]==1,&lon)||!read_double(&r,p[0]==1,&lat))continue;
      project(v,lon,lat,w,h,&x,&y);
      if(x<0||y<0||x>w-60||y>h-8)continue;
      cairo_move_to(cr,x+3,y);cairo_show_text(cr,name);count++;
   }
   sqlite3_finalize(q);
}
static void draw_countries(MapView *v,cairo_t *cr,int w,int h,int index) {
   if(!v->enabled[index] || !v->data[index])return;
   char sql[256];
   g_snprintf(sql,sizeof(sql),
      "SELECT name, X(ST_PointOnSurface(geometry)), Y(ST_PointOnSurface(geometry)) "
      "FROM ne%d_countries ORDER BY labelrank LIMIT 300",index?50:110);
   sqlite3_stmt *q=NULL;
   if(sqlite3_prepare_v2(v->data[index],sql,-1,&q,NULL)!=SQLITE_OK)return;
   cairo_set_source_rgba(cr,.15,.20,.21,.73);
   cairo_set_font_size(cr,10.);
   while(sqlite3_step(q)==SQLITE_ROW) {
      const char *name=(const char *)sqlite3_column_text(q,0);
      if(!name || sqlite3_column_type(q,1)==SQLITE_NULL ||
         sqlite3_column_type(q,2)==SQLITE_NULL)continue;
      double x,y;
      project(v,sqlite3_column_double(q,1),sqlite3_column_double(q,2),
              w,h,&x,&y);
      if(x<2||y<12||x>w-60||y>h-8)continue;
      cairo_move_to(cr,x,y);
      cairo_show_text(cr,name);
   }
   sqlite3_finalize(q);
}
static gboolean draw(GtkWidget *widget,cairo_t *cr,gpointer unused) {
   (void)unused;
   MapView *v=&map_view;
   int w=gtk_widget_get_allocated_width(widget),h=gtk_widget_get_allocated_height(widget);
   cairo_set_source_rgb(cr,.85,.91,.96);cairo_paint(cr);
   draw_layer(v,cr,w,h,0,"land");
   draw_layer(v,cr,w,h,1,"land");
   if(v->grid) {
      double step=v->zoom>=4?2.:20.;
      cairo_set_source_rgba(cr,.18,.3,.48,.28);cairo_set_line_width(cr,.5);
      for(double lon=-180.;lon<=180.;lon+=step) {
         double x,y0,y1;project(v,lon,-90.,w,h,&x,&y0);
         project(v,lon,90.,w,h,&x,&y1);
         cairo_move_to(cr,x,y0);cairo_line_to(cr,x,y1);
      }
      for(double lat=-90.;lat<=90.;lat+=step/2.) {
         double x0,x1,y;project(v,-180.,lat,w,h,&x0,&y);
         project(v,180.,lat,w,h,&x1,&y);
         cairo_move_to(cr,x0,y);cairo_line_to(cr,x1,y);
      }
      cairo_stroke(cr);
      /* Label visible Maidenhead cells only when there is space to read
       * them. Use their geometric centers, not a callsign position. */
      double lon_step=step,lat_step=step/2.;
      if(w*v->zoom*lon_step/360.>=42. &&
         h*v->zoom*lat_step/180.>=18.) {
         cairo_set_source_rgba(cr,.12,.25,.37,.43);
         cairo_set_font_size(cr,9.);
         unsigned labels=0;
         for(unsigned row=0;row<(unsigned)(180./lat_step) && labels<180;row++)
            for(unsigned col=0;col<(unsigned)(360./lon_step) && labels<180;col++) {
               double lon=-180.+(col+.5)*lon_step;
               double lat=-90.+(row+.5)*lat_step,x,y;
               project(v,lon,lat,w,h,&x,&y);
               if(x<8||x>w-42||y<12||y>h-4)continue;
               unsigned f_lon=(unsigned)(col*lon_step/20.);
               unsigned f_lat=(unsigned)(row*lat_step/10.);
               char grid_name[5]={(char)('A'+f_lon),(char)('A'+f_lat),0,0,0};
               if(step==2.) {
                  grid_name[2]=(char)('0'+(col%10));
                  grid_name[3]=(char)('0'+(row%10));
               }
               cairo_move_to(cr,x-10,y);
               cairo_show_text(cr,grid_name);
               labels++;
            }
      }
   }
   draw_layer(v,cr,w,h,0,"countries");
   draw_layer(v,cr,w,h,1,"countries");
   /* Prefer detailed names at larger zoom, without stacking both
    * editions' identical labels over each other. */
   unsigned label_scale=v->zoom>=2. && v->enabled[1] && v->data[1]?1:
      (v->enabled[0] && v->data[0]?0:1);
   draw_countries(v,cr,w,h,label_scale);
   draw_places(v,cr,w,h,label_scale);
   if(v->store.spots) {
      sqlite3_stmt *q=NULL;
      const char *sql=v->cq_only?
         "SELECT lon,lat,callsign,grid,received_at FROM spots "
         "WHERE is_cq=1 ORDER BY received_at DESC LIMIT 300":
         "SELECT lon,lat,callsign,grid,received_at FROM spots "
         "ORDER BY received_at DESC LIMIT 300";
      const int64_t now=(int64_t)time(NULL);
      if(sqlite3_prepare_v2(v->store.spots,sql,-1,&q,NULL)==SQLITE_OK) {
         while(sqlite3_step(q)==SQLITE_ROW) {
            double lon=sqlite3_column_double(q,0),lat=sqlite3_column_double(q,1),x,y;
            project(v,lon,lat,w,h,&x,&y);
            if(x<0||x>w||y<0||y>h)continue;
            int64_t received=sqlite3_column_int64(q,4);
            double age=(double)MAX((int64_t)0,now-received);
            /* Keep marker/label sizes constant: aging changes opacity only.
             * 12-hour e-fold; old history stays faintly visible. */
            double opacity=.13+.87*exp(-age/(12.*3600.));
            cairo_set_source_rgba(cr,.86,.20,.13,opacity);
            cairo_arc(cr,x,y,2.8,0,2*M_PI);cairo_fill(cr);
            if(v->zoom>=2.0) {
               const char *call=(const char *)sqlite3_column_text(q,2);
               if(call) {
                  cairo_set_source_rgba(cr,.35,.10,.08,opacity);
                  cairo_move_to(cr,x+4,y-4);
                  cairo_set_font_size(cr,10);cairo_show_text(cr,call);
               }
            }
         }
      }
      sqlite3_finalize(q);
   }
   return FALSE;
}
static gboolean age_redraw(gpointer unused) {
   (void)unused;
   if(map_view.canvas && gtk_widget_get_mapped(map_view.canvas))
      gtk_widget_queue_draw(map_view.canvas);
   return G_SOURCE_CONTINUE;
}
static void cq_toggled(GtkToggleButton *button,gpointer unused) {
   (void)unused;
   map_view.cq_only=gtk_toggle_button_get_active(button);
   if(map_view.canvas)gtk_widget_queue_draw(map_view.canvas);
}
static void log_toggled(GtkToggleButton *button,gpointer unused) {
   (void)unused;
   rr_map_set_log_all_decodes(&map_view.store,
      gtk_toggle_button_get_active(button));
}
static void toggled(GtkToggleButton *button,gpointer data) {
   unsigned which=GPOINTER_TO_UINT(data);
   if(which<2)map_view.enabled[which]=gtk_toggle_button_get_active(button);
   else map_view.grid=gtk_toggle_button_get_active(button);
   gtk_widget_queue_draw(map_view.canvas);
}
static gboolean scroll_event(GtkWidget *widget,GdkEventScroll *event,gpointer unused) {
   (void)unused;
   if(event->direction==GDK_SCROLL_UP)map_view.zoom=MIN(16.,map_view.zoom*1.25);
   else if(event->direction==GDK_SCROLL_DOWN)map_view.zoom=MAX(1.,map_view.zoom/1.25);
   else return FALSE;
   gtk_widget_queue_draw(widget);return TRUE;
}
static gboolean press(GtkWidget *widget,GdkEventButton *event,gpointer unused) {
   (void)widget;(void)unused;
   if(event->button!=1)return FALSE;
   map_view.dragging=TRUE;map_view.drag_x=event->x;map_view.drag_y=event->y;
   return TRUE;
}
static gboolean motion(GtkWidget *widget,GdkEventMotion *event,gpointer unused) {
   (void)unused;
   if(!map_view.dragging)return FALSE;
   map_view.pan_x+=event->x-map_view.drag_x;
   map_view.pan_y+=event->y-map_view.drag_y;
   map_view.drag_x=event->x;map_view.drag_y=event->y;
   gtk_widget_queue_draw(widget);return TRUE;
}
static gboolean release(GtkWidget *widget,GdkEventButton *event,gpointer unused) {
   (void)widget;(void)unused;
   if(event->button!=1)return FALSE;
   map_view.dragging=FALSE;return TRUE;
}
static gboolean valid_call(const char *call) {
   if(!call || strlen(call)<3 || strlen(call)>24)return FALSE;
   gboolean letter=FALSE,digit=FALSE;
   for(const char *p=call;*p;p++) {
      if(g_ascii_isalpha(*p))letter=TRUE;
      else if(g_ascii_isdigit(*p))digit=TRUE;
      else if(*p!='/')return FALSE;
   }
   return letter && digit;
}
static void decoded(const rr_event_message_t *event,void *unused) {
   (void)unused;
   if(!event || !event->payload || event->length!=sizeof(rr_local_modem_decode_t))return;
   const rr_local_modem_decode_t *d=event->payload;
   if(!g_ascii_strcasecmp(d->engine,"sstv")||!g_ascii_strcasecmp(d->engine,"wefax"))return;
   /* Only explicit grids from the decoded message: never geolocate by
    * prefix or invent a station's exact location from a callsign. */
   rr_map_decode_add(&map_view.store,d->source,d->engine,d->frequency_hz,
      d->line,(int64_t)time(NULL));
   gchar **tokens=g_strsplit_set(d->line," \t\r\n",0);
   for(int i=1;tokens[i];i++) {
      rr_map_bounds_t bounds;
      /* Two-letter fields are too coarse and often resemble ordinary words. */
      if(strlen(tokens[i])<4 ||
         !rr_map_grid_bounds(tokens[i],&bounds) ||
         !valid_call(tokens[i-1]))continue;
      if(rr_map_spot_add(&map_view.store,d->source,d->engine,
           tokens[i-1],tokens[i],d->frequency_hz,d->line,(int64_t)time(NULL)) &&
         map_view.canvas)gtk_widget_queue_draw(map_view.canvas);
      break;
   }
   g_strfreev(tokens);
}
static void open_dataset(MapView *v,unsigned i) {
   const char *dir=g_getenv("RR_MAPDATA_DIR");
   if(!dir || !*dir)dir="/usr/share/rustyrig/maps";
   gchar *path=g_strdup_printf("%s/%um.sqlite3",dir,i?50u:110u);
   if(sqlite3_open_v2(path,&v->data[i],SQLITE_OPEN_READONLY,NULL)!=SQLITE_OK) {
      if(v->data[i])sqlite3_close(v->data[i]);
      v->data[i]=NULL;
   } else {
      sqlite3_enable_load_extension(v->data[i],1);
      char *error=NULL;
      int rc=sqlite3_load_extension(v->data[i],"mod_spatialite",NULL,&error);
      sqlite3_enable_load_extension(v->data[i],0);
      sqlite3_free(error);
      if(rc!=SQLITE_OK) {sqlite3_close(v->data[i]);v->data[i]=NULL;}
   }
   g_free(path);
}
void rr_gtk_map_init(void) {
   MapView *v=&map_view;
   if(v->initialized)return;
   v->initialized=TRUE;
   v->enabled[0]=v->enabled[1]=v->grid=TRUE;
   v->zoom=1.;
   rr_map_store_open(&v->store,NULL);
   open_dataset(v,0);open_dataset(v,1);
   v->token=event_on_message_domain_token(RR_LOCAL_MODEM_DECODE,decoded,NULL,"gtk");
   v->aging_tick=g_timeout_add_seconds(60,age_redraw,NULL);
}
void rr_gtk_map_show(void) {
   MapView *v=&map_view;
   rr_gtk_map_init();
   if(v->panel) {
      rr_floating_panel_present(v->panel);
      return;
   }
   extern GtkWidget *main_window,*main_notebook;
   GtkWidget *root=main_window && GTK_IS_BIN(main_window)?
      gtk_bin_get_child(GTK_BIN(main_window)):NULL;
   if(!GTK_IS_OVERLAY(root)||!GTK_IS_NOTEBOOK(main_notebook))return;
   v->panel=rr_floating_panel_new(GTK_OVERLAY(root),
      GTK_NOTEBOOK(main_notebook),"offline-map","Map / Decoder Spots");
   if(!v->panel)return;
   rr_floating_panel_set_default_dimensions(v->panel,900,560);
   rr_floating_panel_cap_restored_size(v->panel,85);
   v->page=gtk_box_new(GTK_ORIENTATION_VERTICAL,2);
   GtkWidget *options=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
   const char *labels[]={"110m basemap","50m detail","Maidenhead grid"};
   for(unsigned i=0;i<3;i++) {
      GtkWidget *cb=gtk_check_button_new_with_label(labels[i]);
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(cb),TRUE);
      g_signal_connect(cb,"toggled",G_CALLBACK(toggled),GUINT_TO_POINTER(i));
      gtk_box_pack_start(GTK_BOX(options),cb,FALSE,FALSE,2);
   }
   GtkWidget *cq=gtk_check_button_new_with_label("CQ only");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(cq),v->cq_only);
   gtk_widget_set_tooltip_text(cq,
      "Show only stations heard calling CQ; unchecked shows all located transmissions");
   g_signal_connect(cq,"toggled",G_CALLBACK(cq_toggled),NULL);
   gtk_box_pack_start(GTK_BOX(options),cq,FALSE,FALSE,2);
   GtkWidget *log=gtk_check_button_new_with_label("Log all decodes");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(log),
      rr_map_log_all_decodes(&v->store));
   gtk_widget_set_tooltip_text(log,
      "Off by default. WARNING: full logging grows spots.sqlite3; retention and quota controls are TODO.");
   g_signal_connect(log,"toggled",G_CALLBACK(log_toggled),NULL);
   gtk_box_pack_end(GTK_BOX(options),log,FALSE,FALSE,2);
   gtk_box_pack_start(GTK_BOX(v->page),options,FALSE,FALSE,0);
   v->canvas=gtk_drawing_area_new();
   gtk_widget_set_size_request(v->canvas,300,220);
   gtk_widget_add_events(v->canvas,GDK_SCROLL_MASK|GDK_BUTTON_PRESS_MASK|
      GDK_BUTTON_RELEASE_MASK|GDK_POINTER_MOTION_MASK);
   g_signal_connect(v->canvas,"draw",G_CALLBACK(draw),NULL);
   g_signal_connect(v->canvas,"scroll-event",G_CALLBACK(scroll_event),NULL);
   g_signal_connect(v->canvas,"button-press-event",G_CALLBACK(press),NULL);
   g_signal_connect(v->canvas,"button-release-event",G_CALLBACK(release),NULL);
   g_signal_connect(v->canvas,"motion-notify-event",G_CALLBACK(motion),NULL);
   gtk_box_pack_start(GTK_BOX(v->page),v->canvas,TRUE,TRUE,0);
   gtk_box_pack_start(GTK_BOX(rr_floating_panel_body(v->panel)),v->page,TRUE,TRUE,0);
   rr_floating_panel_present(v->panel);
}
void rr_gtk_map_shutdown(void) {
   MapView *v=&map_view;
   if(v->token)event_off_token(v->token);
   if(v->aging_tick)g_source_remove(v->aging_tick);
   if(v->panel)rr_floating_panel_destroy(v->panel);
   for(unsigned i=0;i<2;i++)if(v->data[i])sqlite3_close(v->data[i]);
   rr_map_store_close(&v->store);
   memset(v,0,sizeof(*v));
}
