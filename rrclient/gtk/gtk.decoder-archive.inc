/* Receiver-side archive for reconstructed modem rasters.
 * Never accept an image filename from a worker or remote decoder. Only
 * locally reconstructed, completed GdkPixbufs may be written here. */
static void decoder_archive_token(const char *raw,char *out,size_t cap) {
   if(!cap)return;
   size_t j=0;
   for(const unsigned char *p=(const unsigned char *)(raw?raw:"");*p && j+1<cap;p++) {
      if(g_ascii_isalnum(*p) || *p=='-' || *p=='_')
         out[j++]=(char)*p;
      else if(j && out[j-1]!='_')out[j++]='_';
   }
   out[j]=0;
}
static void decoder_image_origin_capture(decode_image_origin_t *origin,
                                         const rr_local_modem_decode_t *d,
                                         const char *submode) {
   memset(origin,0,sizeof(*origin));
   if(!d)return;
   g_strlcpy(origin->source,d->source,sizeof(origin->source));
   g_strlcpy(origin->mode,submode?submode:d->mode,sizeof(origin->mode));
   origin->frequency_hz=d->frequency_hz;
   /* Read-only, bounded PCM lineage from the same core graph snapshot used
    * by RustyScript. Only a unique terminal RX source with an already
    * confirmed SDR room association can attach its URL. The grid comes
    * from that receiver's directory declaration, not geolocation or the
    * client's station setting. A physical rrprotocol site is still unknown. */
   rr_ag_origins_t candidates={0};
   if(decoder_graph_snapshot &&
      rr_audio_graph_snapshot_origins(decoder_graph_snapshot,origin->source,
         RR_AG_CHANNEL_STEREO,&candidates)) {
      origin->origin_status=candidates.status;
      origin->origin_candidates=candidates.candidate_count;
      if(candidates.status==RR_AG_ORIGIN_SINGLE_CANDIDATE) {
         const rr_ag_view_node_t *node=
            &decoder_graph_snapshot->nodes[candidates.nodes[0]];
         if(node->receiver_room_confirmed && node->receiver_url[0]) {
            g_strlcpy(origin->receiver_url,node->receiver_url,
                      sizeof(origin->receiver_url));
            if(node->receiver_grid[0])
               g_strlcpy(origin->grid,node->receiver_grid,
                         sizeof(origin->grid));
         }
      }
   }
}
static gboolean decoder_archive_write(const gchar *bytes,gsize n,
                                      GError **error,gpointer user) {
   int fd=GPOINTER_TO_INT(user);
   while(n) {
      ssize_t w=write(fd,bytes,n);
      if(w<0 && errno==EINTR)continue;
      if(w<=0) {
         g_set_error(error,G_FILE_ERROR,g_file_error_from_errno(errno),
            "Could not write decoded image: %s",g_strerror(errno));
         return FALSE;
      }
      bytes+=w;n-=w;
   }
   return TRUE;
}
/* The image and metadata are siblings with the same stem. Record only
 * proven information: a direct Flow member is known, a guessed site isn't. */
static void decoder_archive_sidecar(const char *image,
                                    const char *family,
                                    const decode_image_origin_t *origin) {
   if(!image || !origin)return;
   gchar *txt=g_strdup(image);
   char *suffix=strrchr(txt,'.');
   if(suffix && !strcmp(suffix,".png"))g_strlcpy(suffix,".txt",5);
   else {
      gchar *new_name=g_strconcat(txt,".txt",NULL);
      g_free(txt);txt=new_name;
   }
   /* The same core snapshot traversal underpins routing.graph.upstream.
    * Mixed PCM buses can yield multiple possible origins; do not choose
    * one or invent site/grid identifiers from the client station. */
   rr_ag_trace_visit_t visited[RR_AUDIO_GRAPH_MAX_NODES];
   size_t count=decoder_graph_snapshot?
      rr_audio_graph_snapshot_walk(decoder_graph_snapshot,origin->source,
         TRUE,RR_AUDIO_GRAPH_MAX_NODES,
         (1u<<RR_AG_NORMAL)|(1u<<RR_AG_BYPASS),
         visited,G_N_ELEMENTS(visited)):0;
   GString *upstream_nodes=g_string_new("");
   for(size_t i=0;i<count;i++) {
      const char *id=decoder_graph_snapshot->nodes[visited[i].node].id;
      g_string_append_printf(upstream_nodes,"%s%s",upstream_nodes->len?", ":"",id);
   }
   gchar *saved=rrclient_database_setting_get("audio.graph.flows.v1");
   GString *direct=g_string_new(""),*upstream_flows=g_string_new("");
   if(saved) {
      GKeyFile *key=g_key_file_new();
      if(g_key_file_load_from_data(key,saved,-1,G_KEY_FILE_NONE,NULL)) {
         gint flow_count=CLAMP(g_key_file_get_integer(key,"flows","count",NULL),0,96);
         for(gint i=0;i<flow_count;i++) {
            char group[40];g_snprintf(group,sizeof(group),"flow.%d",i);
            gsize n=0;
            gchar **members=g_key_file_get_string_list(key,group,"members",&n,NULL);
            gboolean exact=FALSE,via_upstream=FALSE;
            for(gsize j=0;members && j<n;j++) {
               if(!g_strcmp0(members[j],origin->source))exact=TRUE;
               for(size_t k=1;k<count;k++)
                  if(!g_strcmp0(members[j],
                     decoder_graph_snapshot->nodes[visited[k].node].id))
                     via_upstream=TRUE;
            }
            if(exact || via_upstream) {
               gchar *id=g_key_file_get_string(key,group,"id",NULL);
               gchar *name=g_key_file_get_string(key,group,"name",NULL);
               if(exact)g_string_append_printf(direct,"%s%s (%s)",
                  direct->len?", ":"",name?name:"unnamed",id?id:"unknown");
               if(via_upstream)g_string_append_printf(upstream_flows,"%s%s (%s)",
                  upstream_flows->len?", ":"",name?name:"unnamed",id?id:"unknown");
               g_free(name);g_free(id);
            }
            g_strfreev(members);
         }
      }
      g_key_file_unref(key);
   }
   gchar *meta=g_strdup_printf(
      "RustyRig decoded image metadata\n"
      "mode=%s\n"
      "submode=%s\n"
      "utc=recorded in matching PNG filename\n"
      "frequency_hz=%" G_GUINT64_FORMAT "\n"
      "pcm_source=%s\n"
      "receiver_grid=%s\n"
      "receiver_grid_source=%s\n"
      "receiver_url=%s\n"
      "receiver_attachment=%s\n"
      "rrprotocol_site_id=%s\n"
      "pcm_origin_status=%s\n"
      "pcm_origin_candidates=%u\n"
      "flows_direct_membership=%s\n"
      "flows_possible_upstream=%s\n"
      "pcm_upstream_nodes=%s\n"
      "pcm_trace_status=%s\n"
      "provenance_status=receiver association can be confirmed; physical site and directory grid are not verified\n",
      family,origin->mode,origin->frequency_hz,
      *origin->source?origin->source:"unknown",
      *origin->grid?origin->grid:"unknown",
      *origin->grid?"receiver-directory-declared":"unknown",
      *origin->receiver_url?origin->receiver_url:"unknown",
      *origin->receiver_url?"confirmed-joined-sdr-room":"unknown",
      *origin->site?origin->site:"unknown",
      origin->origin_status==RR_AG_ORIGIN_SINGLE_CANDIDATE?
         "single_candidate":
      origin->origin_status==RR_AG_ORIGIN_AMBIGUOUS?
         "ambiguous_multiple_sources":"unknown",
      origin->origin_candidates,
      direct->len?direct->str:"none-known",
      upstream_flows->len?upstream_flows->str:"none-known",
      count?upstream_nodes->str:"unknown",
      count?"current-client-pcm-snapshot":"source-absent-or-no-pcm-snapshot");
   GError *error=NULL;
   if(!g_file_set_contents(txt,meta,-1,&error)) {
      g_warning("Could not save decoder metadata %s: %s",txt,
         error?error->message:"unknown error");
   }
   g_clear_error(&error);
   g_free(meta);
   g_string_free(direct,TRUE);
   g_string_free(upstream_flows,TRUE);
   g_string_free(upstream_nodes,TRUE);
   g_free(saved);g_free(txt);
}
static void decoder_archive_image(const char *mode,const GdkPixbuf *pix,
                                  const decode_image_origin_t *origin) {
   if(!pix || !mode || !*mode || !origin)return;
   const char *home=g_get_home_dir();
   if(!home || !g_path_is_absolute(home))return;
   char family[32],submode[40],source[80],grid[20],site[80];
   decoder_archive_token(mode,family,sizeof(family));
   decoder_archive_token(origin->mode,submode,sizeof(submode));
   decoder_archive_token(origin->source,source,sizeof(source));
   decoder_archive_token(origin->grid,grid,sizeof(grid));
   decoder_archive_token(origin->site,site,sizeof(site));
   if(!*family)return;
   gchar *directory=g_build_filename(home,"rrfiles","Downloads",family,NULL);
   if(g_mkdir_with_parents(directory,0700)!=0) {
      g_warning("Decoder image archive directory unavailable: %s",directory);
      g_free(directory);return;
   }
   GDateTime *date=g_date_time_new_now_utc();
   gchar *timestamp=date?g_date_time_format(date,"%Y%m%dT%H%M%SZ"):NULL;
   if(date)g_date_time_unref(date);
   gchar *uuid=g_uuid_string_random();
   gchar *filename=g_strdup_printf("%s_%lluHz_%s%s%s%s%s%s%s_%s.png",
      timestamp?timestamp:"unknown-time",
      (unsigned long long)origin->frequency_hz,
      submode[0]?submode:family,
      *source?"_source-":"",*source?source:"",
      *grid?"_grid-":"",*grid?grid:"",
      *site?"_site-":"",*site?site:"",
      uuid?uuid:"unique");
   gchar *path=g_build_filename(directory,filename,NULL);
   int fd=open(path,O_CREAT|O_EXCL|O_WRONLY|O_CLOEXEC|O_NOFOLLOW,0600);
   if(fd>=0) {
      GError *error=NULL;
      gboolean ok=gdk_pixbuf_save_to_callback((GdkPixbuf *)pix,
         decoder_archive_write,GINT_TO_POINTER(fd),"png",&error,NULL);
      if(close(fd)!=0)ok=FALSE;
      if(!ok) {
         unlink(path);
         g_warning("Decoder image not saved: %s",error?error->message:path);
      } else {
         decoder_archive_sidecar(path,family,origin);
         g_message("Saved %s image: %s (source %s; RF grid/site %s/%s)",
            family,path,*source?source:"unknown",
            *grid?grid:"unknown",*site?site:"unknown");
      }
      g_clear_error(&error);
   } else g_warning("Unable to create decoder image %s: %s",path,g_strerror(errno));
   g_free(path);g_free(filename);
   g_free(uuid);g_free(timestamp);g_free(directory);
}

/* All ordinary text decodes are appended to one CSV per UTC day, organized
 * by decoder mode and YYYY-MM. Filenames and directories are never taken
 * directly from untrusted worker text. */
static void decoder_csv_cell(GString *row,const char *value) {
   if(!value)value="";
   g_string_append_c(row,'"');
   /* Avoid formula interpretation when operators inspect logs in spreadsheet
    * programs; preserve the original text in the separate raw_json field. */
   if(strchr("=+-@",value[0]) && value[0])
      g_string_append_c(row,'\'');
   for(const char *p=value;*p;p++) {
      if(*p=='"')g_string_append_c(row,'"');
      if(*p=='\r' || *p=='\n')g_string_append_c(row,' ');
      else g_string_append_c(row,*p);
   }
   g_string_append_c(row,'"');
}
static void decoder_archive_text_event(const rr_local_modem_decode_t *d,
                                       const char *decoded_text) {
   if(!d || !decoded_text || !*decoded_text)return;
   char folder[32];
   decoder_archive_token(d->engine,folder,sizeof(folder));
   if(!*folder || !g_ascii_strcasecmp(folder,"wefax") ||
      !g_ascii_strcasecmp(folder,"sstv") ||
      !g_ascii_strcasecmp(folder,"hell"))return;
   gchar *type=decode_field(d->line,"type");
   if(type && !g_str_has_suffix(type,".decode") &&
      !g_str_has_suffix(type,".message")) {
      g_free(type);return;
   }
   GDateTime *now=g_date_time_new_now_utc();
   if(!now){g_free(type);return;}
   gchar *month=g_date_time_format(now,"%Y-%m");
   gchar *day=g_date_time_format(now,"%Y-%m-%d");
   gchar *clock=g_date_time_format(now,"%Y-%m-%dT%H:%M:%SZ");
   g_date_time_unref(now);
   gchar *directory=g_build_filename(g_get_home_dir(),"rrfiles",
      "Decodes",folder,month,NULL);
   if(g_mkdir_with_parents(directory,0700)!=0)goto done;
   gchar *name=g_strconcat(day,".csv",NULL);
   gchar *path=g_build_filename(directory,name,NULL);
   g_free(name);
   int fd=open(path,O_CREAT|O_APPEND|O_WRONLY|O_CLOEXEC|O_NOFOLLOW,0600);
   if(fd<0) {
      g_warning("Cannot append decode CSV %s: %s",path,g_strerror(errno));
      g_free(path);goto done;
   }
   struct stat st={0};
   gboolean empty=fstat(fd,&st)==0 && st.st_size==0;
   GString *line=g_string_new(empty?
      "utc,engine,mode,frequency_hz,pcm_source,event_type,text,raw_event\n":"");
   const char *fields[]={clock,d->engine,d->mode,NULL,d->source,
      type?type:"text.decode",decoded_text,d->line};
   char frequency[32];
   g_snprintf(frequency,sizeof(frequency),"%" G_GUINT64_FORMAT,d->frequency_hz);
   fields[3]=frequency;
   for(guint i=0;i<G_N_ELEMENTS(fields);i++) {
      if(i)g_string_append_c(line,',');
      decoder_csv_cell(line,fields[i]);
   }
   g_string_append_c(line,'\n');
   const char *bytes=line->str;
   gsize remaining=line->len;
   while(remaining) {
      ssize_t written=write(fd,bytes,remaining);
      if(written<0 && errno==EINTR)continue;
      if(written<=0) {
         g_warning("Could not write decoder CSV: %s",path);
         break;
      }
      bytes+=written;remaining-=(gsize)written;
   }
   g_string_free(line,TRUE);
   close(fd);
   g_free(path);
done:
   g_free(directory);
   g_free(clock);g_free(month);g_free(day);g_free(type);
}
